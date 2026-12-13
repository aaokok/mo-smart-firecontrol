#include "sim_arena.h"

#include "offline_ares_stub.h"
#include "sim_unit_db.h"

#include "control/fire_control_state.h"
#include "solver/damage_matrix_cache.h"
#include "solver/solver_context.h"
#include "solver/solver_pipeline.h"
#include "solver/target_scoring.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace sfc::sim {
namespace {

constexpr int kMaxSimUnits = 256;
constexpr int kMaxBullets = 1024;
constexpr int kMaxFrames = 3600; // 120 seconds at 30 FPS
constexpr int kSolveInterval = 4;

struct SimUnit {
    uint32_t UniqueId = 0;
    UnitKind Kind = kUnitPanther;
    int      Team = 0; // 0 = Blue (Player), 1 = Red (Enemy)
    int      OriginalTeam = 0;
    double   X = 0.0;
    double   Y = 0.0;
    int8_t   CellLevel = 0;
    double   Hp = 100.0;
    double   MaxHp = 100.0;
    int      Rearm = 0;
    int      TargetIdx = -1; // Index in g_units
    int8_t   TargetWpnIdx = 0;
    int      MasterUnitIdx = -1; // Mind controller index in g_units
    int      ControlledCount = 0;
    int      ArmorDebuffFrames = 0;
    double   ArmorMult = 1.0;
    int      SpeedDebuffFrames = 0;
    double   SpeedMult = 1.0;
    int      WarpRemaining = 0;
    bool     BeingWarped = false;
    bool     Alive = false;
};

struct SimBullet {
    int      Team = 0;
    int      ShooterIdx = -1;
    int      TargetIdx = -1;
    uint32_t WarheadId = kWhNone;
    double   Damage = 0.0;
    int32_t  SplashRadius = 0;
    float    PercentAtMax = 1.0f;
    bool     AffectsAllies = false;
    int      FramesLeft = 0;
    bool     Active = false;
};

struct CliffWall {
    bool   Enabled = false;
    double X = 0.0;
    double YMin = 0.0;
    double YMax = 0.0;
};

struct ArenaWorld {
    SimUnit       Units[kMaxSimUnits]{};
    int           UnitCount = 0;
    SimBullet     Bullets[kMaxBullets]{};
    CliffWall     Cliff{};
    SolverContext Ctx{};
    uint32_t      RngState = 1337u;

    // Telemetry
    double   BlueTotalDmg = 0.0;
    double   BlueOverkillDmg = 0.0;
    double   BlueFfDmg = 0.0;
    uint64_t BlueRetargets = 0;
    uint64_t BlueCeaseFires = 0;
    uint64_t BlueLosBlocked = 0;
    uint64_t BlueLosMemoSkips = 0;
    uint64_t SolveCycles = 0;
    double   TotalSolveUs = 0.0;

    uint32_t NextRand() noexcept {
        uint32_t x = RngState;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        RngState = x;
        return x;
    }

    double RandUnit() noexcept {
        return static_cast<double>(NextRand() & 0xFFFFu) / 65535.0;
    }

    int AddUnit(int team, UnitKind kind, double x, double y, int8_t cellLevel = 0) noexcept {
        if (UnitCount >= kMaxSimUnits) {
            return -1;
        }
        const auto& a = GetArchetype(kind);
        const int idx = UnitCount++;
        SimUnit& u = Units[idx];
        u = SimUnit{};
        u.UniqueId = static_cast<uint32_t>(1000 + idx);
        u.Kind = kind;
        u.Team = team;
        u.OriginalTeam = team;
        u.X = x;
        u.Y = y;
        u.CellLevel = cellLevel;
        u.MaxHp = a.MaxHp;
        u.Hp = a.MaxHp;
        u.WarpRemaining = static_cast<int>(a.MaxHp * 10.0);
        u.Alive = true;
        return idx;
    }
};

ArenaWorld g_world{};

double Dist2D(double x0, double y0, double x1, double y1) noexcept {
    const double dx = x1 - x0;
    const double dy = y1 - y0;
    return std::sqrt(dx * dx + dy * dy);
}

bool SegmentHitsCliff(const CliffWall& c, double x0, double y0, double x1, double y1) noexcept {
    if (!c.Enabled) {
        return false;
    }
    if ((x0 < c.X && x1 < c.X) || (x0 > c.X && x1 > c.X)) {
        return false;
    }
    const double dx = x1 - x0;
    if (std::fabs(dx) < 1e-6) {
        return false;
    }
    const double t = (c.X - x0) / dx;
    if (t < 0.0 || t > 1.0) {
        return false;
    }
    const double yHit = y0 + t * (y1 - y0);
    return (yHit >= c.YMin && yHit <= c.YMax);
}

double QueryVersesScalar(uint32_t whId, uint32_t armorIdx) noexcept {
    const CachedVerses cv = DamageMatrixCache::Query(MakeWarheadHandle(whId), armorIdx);
    return (cv.Valid && cv.Verses > 0.0f) ? static_cast<double>(cv.Verses) : 0.0;
}

int PickWeaponForSimUnit(const SimUnit& shooter, const SimUnit& target) noexcept {
    const auto& sa = GetArchetype(shooter.Kind);
    const auto& ta = GetArchetype(target.Kind);
    if (sa.WeaponCount <= 1) {
        return 0;
    }
    const double v0 = QueryVersesScalar(sa.Weapons[0].WarheadId, ta.ArmorIdx);
    if (v0 <= 0.0001) {
        return 1;
    }
    const double v1 = QueryVersesScalar(sa.Weapons[1].WarheadId, ta.ArmorIdx);
    if (v1 <= 0.0001) {
        return 0;
    }
    return 0;
}

void ReleaseMindControlVictims(ArenaWorld& w, int masterIdx) noexcept {
    for (int i = 0; i < w.UnitCount; ++i) {
        SimUnit& u = w.Units[i];
        if (u.Alive && u.MasterUnitIdx == masterIdx) {
            u.Team = u.OriginalTeam;
            u.MasterUnitIdx = -1;
            u.TargetIdx = -1;
        }
    }
}

void KillUnit(ArenaWorld& w, int idx) noexcept {
    SimUnit& u = w.Units[idx];
    if (!u.Alive) {
        return;
    }
    u.Alive = false;
    u.Hp = 0.0;
    u.TargetIdx = -1;
    if (u.MasterUnitIdx >= 0 && u.MasterUnitIdx < w.UnitCount) {
        if (w.Units[u.MasterUnitIdx].ControlledCount > 0) {
            --w.Units[u.MasterUnitIdx].ControlledCount;
        }
        u.MasterUnitIdx = -1;
    }
    if (u.ControlledCount > 0) {
        ReleaseMindControlVictims(w, idx);
        u.ControlledCount = 0;
    }
}

void ApplyDamageToUnit(
    ArenaWorld& w,
    int attackerTeam,
    int victimIdx,
    uint32_t whId,
    double rawDmg) noexcept {
    SimUnit& v = w.Units[victimIdx];
    if (!v.Alive || rawDmg <= 0.0) {
        return;
    }
    const auto& va = GetArchetype(v.Kind);
    const double verses = QueryVersesScalar(whId, va.ArmorIdx);
    if (verses <= 0.0001) {
        return;
    }
    const double effDmg = (rawDmg * verses) / (v.ArmorMult > 0.05 ? v.ArmorMult : 0.05);
    if (effDmg <= 0.0) {
        return;
    }

    if (attackerTeam == 0) {
        if (v.Team == 0) {
            w.BlueFfDmg += (effDmg < v.Hp) ? effDmg : v.Hp;
        } else {
            w.BlueTotalDmg += effDmg;
            if (effDmg > v.Hp) {
                w.BlueOverkillDmg += (effDmg - v.Hp);
            }
        }
    }

    v.Hp -= effDmg;
    if (v.Hp <= 0.0) {
        KillUnit(w, victimIdx);
    }
}

void DetonatePayload(
    ArenaWorld& w,
    int attackerTeam,
    int shooterIdx,
    int centerIdx,
    uint32_t whId,
    double dmg,
    int32_t splashRadius,
    float pctAtMax,
    bool affectsAllies) noexcept {
    const double cx = w.Units[centerIdx].X;
    const double cy = w.Units[centerIdx].Y;

    // Direct hit on center unit
    if (w.Units[centerIdx].Alive) {
        ApplyDamageToUnit(w, attackerTeam, centerIdx, whId, dmg);
    }

    // AOE splash to nearby units
    if (splashRadius >= 32) {
        const double invR = 1.0 / static_cast<double>(splashRadius);
        const double falloffSpan = 1.0 - static_cast<double>(pctAtMax);
        for (int i = 0; i < w.UnitCount; ++i) {
            if (i == centerIdx || !w.Units[i].Alive) {
                continue;
            }
            if (w.Units[i].Team == attackerTeam && !affectsAllies) {
                continue;
            }
            if (i == shooterIdx && !GetArchetype(w.Units[i].Kind).DamageSelf) {
                continue;
            }
            const double d = Dist2D(cx, cy, w.Units[i].X, w.Units[i].Y);
            if (d <= static_cast<double>(splashRadius)) {
                const double falloff = 1.0 - falloffSpan * (d * invR);
                ApplyDamageToUnit(w, attackerTeam, i, whId, dmg * falloff);
            }
        }
    }
}

void SpawnBulletOrInstantFire(ArenaWorld& w, int shooterIdx, int targetIdx, int8_t wpnIdx) noexcept {
    SimUnit& s = w.Units[shooterIdx];
    SimUnit& t = w.Units[targetIdx];
    const auto& sa = GetArchetype(s.Kind);
    const auto& wp = sa.Weapons[wpnIdx];

    s.Rearm = wp.ROF;

    // Suicide unit explodes on attack
    if (sa.IsSuicide) {
        DetonatePayload(w, s.Team, shooterIdx, targetIdx, wp.WarheadId, wp.Damage,
                        wp.SplashRadius, wp.PercentAtMax, wp.AffectsAllies);
        KillUnit(w, shooterIdx);
        return;
    }

    // Mind Control channel
    if (wp.IsMindControl) {
        const auto& ta = GetArchetype(t.Kind);
        if (ta.IsMindControllable && t.MasterUnitIdx < 0 && t.Team != s.Team) {
            t.Team = s.Team;
            t.MasterUnitIdx = shooterIdx;
            t.TargetIdx = -1;
            ++s.ControlledCount;
            // Mastermind overload self-damage if exceeding safe node count (3)
            if (sa.InfiniteMindControl && s.ControlledCount > sa.MaxControlNodes) {
                s.Hp -= 110.0;
                if (s.Hp <= 0.0) {
                    KillUnit(w, shooterIdx);
                }
            }
        }
        return;
    }

    // Temporal channel
    if (wp.IsTemporal) {
        const auto& ta = GetArchetype(t.Kind);
        if (ta.IsWarpable) {
            const double v = QueryVersesScalar(wp.WarheadId, ta.ArmorIdx);
            const int step = static_cast<int>(wp.Damage * v * 2.5);
            t.BeingWarped = true;
            t.WarpRemaining -= (step > 10 ? step : 10);
            if (t.WarpRemaining <= 0) {
                KillUnit(w, targetIdx);
            }
        }
        return;
    }

    // Control debuff channel (CRYO armor shred + speed slow)
    if (wp.DebuffDuration > 0) {
        t.ArmorDebuffFrames = wp.DebuffDuration;
        t.ArmorMult = wp.DebuffArmorMult;
        t.SpeedDebuffFrames = wp.DebuffDuration;
        t.SpeedMult = 0.50;
    }

    if (wp.ProjectileSpeed <= 0) {
        DetonatePayload(w, s.Team, shooterIdx, targetIdx, wp.WarheadId, wp.Damage,
                        wp.SplashRadius, wp.PercentAtMax, wp.AffectsAllies);
    } else {
        const double dist = Dist2D(s.X, s.Y, t.X, t.Y);
        const int flightFrames = std::max(1, static_cast<int>(std::ceil(dist / static_cast<double>(wp.ProjectileSpeed))));
        for (int bi = 0; bi < kMaxBullets; ++bi) {
            if (!w.Bullets[bi].Active) {
                SimBullet& b = w.Bullets[bi];
                b.Team = s.Team;
                b.ShooterIdx = shooterIdx;
                b.TargetIdx = targetIdx;
                b.WarheadId = wp.WarheadId;
                b.Damage = wp.Damage;
                b.SplashRadius = wp.SplashRadius;
                b.PercentAtMax = wp.PercentAtMax;
                b.AffectsAllies = wp.AffectsAllies;
                b.FramesLeft = flightFrames;
                b.Active = true;
                break;
            }
        }
    }
}

// Vanilla-like baseline AI (used for Red team always, and for Blue team under VanillaNearest policy)
void RunVanillaNearestAI(ArenaWorld& w, int team) noexcept {
    for (int i = 0; i < w.UnitCount; ++i) {
        SimUnit& u = w.Units[i];
        if (!u.Alive || u.Team != team) {
            continue;
        }
        const auto& ua = GetArchetype(u.Kind);
        // Keep current target if still alive and enemy (vanilla sticky targeting!)
        if (u.TargetIdx >= 0 && u.TargetIdx < w.UnitCount &&
            w.Units[u.TargetIdx].Alive && w.Units[u.TargetIdx].Team != team) {
            const auto& tw = ua.Weapons[u.TargetWpnIdx];
            const double d = Dist2D(u.X, u.Y, w.Units[u.TargetIdx].X, w.Units[u.TargetIdx].Y);
            if (d <= static_cast<double>(tw.Range) + 256.0 &&
                (!tw.SubjectToObstacles || !SegmentHitsCliff(w.Cliff, u.X, u.Y, w.Units[u.TargetIdx].X, w.Units[u.TargetIdx].Y))) {
                continue;
            }
        }

        int bestIdx = -1;
        int8_t bestWpn = 0;
        double bestDist = 1e18;
        for (int j = 0; j < w.UnitCount; ++j) {
            const SimUnit& e = w.Units[j];
            if (!e.Alive || e.Team == team) {
                continue;
            }
            const int wi = PickWeaponForSimUnit(u, e);
            const auto& wp = ua.Weapons[wi];
            const auto& ea = GetArchetype(e.Kind);
            if (wp.IsMindControl && (!ea.IsMindControllable || e.MasterUnitIdx >= 0)) {
                continue;
            }
            if (wp.IsTemporal && !ea.IsWarpable) {
                continue;
            }
            const double v = QueryVersesScalar(wp.WarheadId, ea.ArmorIdx);
            if (v <= 0.001) {
                continue;
            }
            const double d = Dist2D(u.X, u.Y, e.X, e.Y);
            if (d < bestDist) {
                bestDist = d;
                bestIdx = j;
                bestWpn = static_cast<int8_t>(wi);
            }
        }
        if (bestIdx != u.TargetIdx && team == 0 && bestIdx >= 0) {
            ++w.BlueRetargets;
        }
        u.TargetIdx = bestIdx;
        u.TargetWpnIdx = bestWpn;
    }
}

// Production Step 4C V2 SmartFireControl Bridge for Blue team
struct ArenaEngineOps {
    ArenaWorld* W = nullptr;
    const int* EnemyToUnit = nullptr;
    const int* FriendToUnit = nullptr;

    int FindUnitFromFriend(const FriendSnap& f) const noexcept {
        return static_cast<int>(f.UniqueId - 1000u);
    }
    int FindUnitFromEnemy(const EnemySnap& e) const noexcept {
        return static_cast<int>(e.UniqueId - 1000u);
    }

    int SelectWeapon(const FriendSnap& f, const EnemySnap& e) const noexcept {
        const SimUnit& su = W->Units[FindUnitFromFriend(f)];
        const SimUnit& eu = W->Units[FindUnitFromEnemy(e)];
        return PickWeaponForSimUnit(su, eu);
    }

    FireError GetFireError(const FriendSnap& f, const EnemySnap& e, int nativeSlot) const noexcept {
        const SimUnit& su = W->Units[FindUnitFromFriend(f)];
        const SimUnit& eu = W->Units[FindUnitFromEnemy(e)];
        const auto& sa = GetArchetype(su.Kind);
        if (nativeSlot < 0 || nativeSlot >= sa.WeaponCount) {
            return FireError::ILLEGAL;
        }
        const auto& wp = sa.Weapons[nativeSlot];
        const double d = Dist2D(su.X, su.Y, eu.X, eu.Y);
        const int elevDiff = (su.CellLevel > eu.CellLevel) ? (su.CellLevel - eu.CellLevel) : 0;
        const int elevBonus = (elevDiff > 0 && elevDiff < solver_cfg::kElevLutSize)
            ? (wp.IsArcing ? W->Ctx.RangeParams.ElevBonusArcing[elevDiff] : W->Ctx.RangeParams.ElevBonusDirect[elevDiff])
            : 0;
        if (d > static_cast<double>(wp.Range + elevBonus) || d < static_cast<double>(wp.MinRange)) {
            return FireError::RANGE;
        }
        if (wp.SubjectToObstacles && SegmentHitsCliff(W->Cliff, su.X, su.Y, eu.X, eu.Y)) {
            return FireError::RANGE;
        }
        if (su.Rearm > 0) {
            return FireError::REARM;
        }
        return FireError::OK;
    }

    bool IsCloseEnough(const FriendSnap& f, const EnemySnap& e, int nativeSlot) const noexcept {
        const SimUnit& su = W->Units[FindUnitFromFriend(f)];
        const SimUnit& eu = W->Units[FindUnitFromEnemy(e)];
        const auto& sa = GetArchetype(su.Kind);
        if (nativeSlot < 0 || nativeSlot >= sa.WeaponCount) {
            return false;
        }
        const auto& wp = sa.Weapons[nativeSlot];
        const double d = Dist2D(su.X, su.Y, eu.X, eu.Y);
        const int elevDiff = (su.CellLevel > eu.CellLevel) ? (su.CellLevel - eu.CellLevel) : 0;
        const int elevBonus = (elevDiff > 0 && elevDiff < solver_cfg::kElevLutSize)
            ? (wp.IsArcing ? W->Ctx.RangeParams.ElevBonusArcing[elevDiff] : W->Ctx.RangeParams.ElevBonusDirect[elevDiff])
            : 0;
        if (d > static_cast<double>(wp.Range + elevBonus) || d < static_cast<double>(wp.MinRange)) {
            return false;
        }
        if (wp.SubjectToObstacles && SegmentHitsCliff(W->Cliff, su.X, su.Y, eu.X, eu.Y)) {
            return false;
        }
        return true;
    }

    bool VerifySpecialGate(const FriendSnap& f, const EnemySnap& e) const noexcept {
        const SimUnit& eu = W->Units[FindUnitFromEnemy(e)];
        const auto& ea = GetArchetype(eu.Kind);
        if (f.ActiveChannel == ChannelBits::MindControl) {
            return ea.IsMindControllable && eu.MasterUnitIdx < 0;
        }
        if (f.ActiveChannel == ChannelBits::Temporal) {
            return ea.IsWarpable;
        }
        return true;
    }

    bool AssignTarget(const FriendSnap& f, const EnemySnap& /*e*/, int enemyIdx, int8_t weaponIdx) const noexcept {
        const int uIdx = FindUnitFromFriend(f);
        const int tgtUnitIdx = EnemyToUnit[enemyIdx];
        W->Units[uIdx].TargetIdx = tgtUnitIdx;
        W->Units[uIdx].TargetWpnIdx = weaponIdx;
        return true;
    }

    void CeaseFire(const FriendSnap& f) const noexcept {
        const int uIdx = FindUnitFromFriend(f);
        W->Units[uIdx].TargetIdx = -1;
    }
};

void RunSmartFireV2ForBlue(ArenaWorld& w, int frame) noexcept {
    const auto t0 = std::chrono::steady_clock::now();

    SolverContext& ctx = w.Ctx;
    InitDefaultRulesRangeParams(ctx.RangeParams);
    ctx.EnemyCount = 0;
    ctx.AllyCount = 0;
    ctx.FriendCount = 0;
    ctx.MaxBuildingRangeBonus = 0;
    ctx.LowestGroundZ = 0;
    ctx.EnemyGrid.Clear();
    ctx.AllyGrid.Clear();
    ctx.ClearEnemyPtrMap();

    int unitToEnemyIdx[kMaxSimUnits];
    int enemyToUnitIdx[kMaxSimUnits];
    int friendToUnitIdx[kMaxSimUnits];
    for (int i = 0; i < kMaxSimUnits; ++i) {
        unitToEnemyIdx[i] = -1;
        enemyToUnitIdx[i] = -1;
        friendToUnitIdx[i] = -1;
    }

    // Step 0: Snapshot allies & enemies
    for (int i = 0; i < w.UnitCount; ++i) {
        const SimUnit& u = w.Units[i];
        if (!u.Alive) {
            continue;
        }
        const auto& a = GetArchetype(u.Kind);
        if (u.Team == 0) {
            const int aIdx = ctx.AllyCount++;
            AllySnap& al = ctx.Allies[aIdx];
            al = AllySnap{};
            al.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x20000u + u.UniqueId * 16u));
            al.Coord = CoordStruct{ static_cast<int32_t>(u.X), static_cast<int32_t>(u.Y), u.CellLevel * 104 };
            al.ArmorIdx = a.ArmorIdx;
            al.MaxRawHp = u.MaxHp * u.ArmorMult;
            al.RealRawHp = u.Hp * u.ArmorMult;
            al.TargetValue = a.Cost * 0.01 + a.StaticThreatDps * 0.35;
            al.IsArmedPlayerUnit = (a.StaticThreatDps > 0.0);
            ctx.AllyGrid.Insert(static_cast<int16_t>(aIdx), al.Coord.X, al.Coord.Y);
        } else {
            const int eIdx = ctx.EnemyCount++;
            unitToEnemyIdx[i] = eIdx;
            enemyToUnitIdx[eIdx] = i;
            EnemySnap& e = ctx.Enemies[eIdx];
            e = EnemySnap{};
            e.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x10000u + u.UniqueId * 16u));
            e.Coord = CoordStruct{ static_cast<int32_t>(u.X), static_cast<int32_t>(u.Y), u.CellLevel * 104 };
            e.UniqueId = u.UniqueId;
            e.ArmorIdx = a.ArmorIdx;
            e.CellLevel = u.CellLevel;
            e.EffectiveArmorMult = u.ArmorMult;
            e.RealRawHp = std::max(1.0, u.Hp * u.ArmorMult);
            e.EstRawHp = e.RealRawHp;
            e.HealthRatio = static_cast<float>(std::clamp(u.Hp / u.MaxHp, 0.0, 1.0));
            e.BaseCost = a.Cost;
            e.LiveThreat = a.StaticThreatDps;
            e.IsBuilding = a.IsBuilding;
            e.IsArmed = (a.StaticThreatDps > 0.0);
            e.IsSuicide = a.IsSuicide;
            e.IsHostage = (u.OriginalTeam == 0 && u.MasterUnitIdx >= 0);
            e.IsMindControllable = a.IsMindControllable && (u.MasterUnitIdx < 0);
            e.IsWarpable = a.IsWarpable;
            e.IsBeingWarped = u.BeingWarped;
            e.WarpRemaining = std::max(1, u.WarpRemaining);
            if (u.ArmorDebuffFrames > 0) e.ControlStatusMask |= ControlBits::ArmorShred;
            if (u.SpeedDebuffFrames > 0) e.ControlStatusMask |= ControlBits::SpeedDown;
            ctx.EnemyGrid.Insert(static_cast<int16_t>(eIdx), e.Coord.X, e.Coord.Y);
        }
    }

    if (ctx.EnemyCount == 0) {
        return;
    }

    // Resolve hostage MasterIdx
    for (int ei = 0; ei < ctx.EnemyCount; ++ei) {
        const SimUnit& u = w.Units[enemyToUnitIdx[ei]];
        if (u.MasterUnitIdx >= 0 && u.MasterUnitIdx < w.UnitCount) {
            ctx.Enemies[ei].MasterIdx = static_cast<int16_t>(unitToEnemyIdx[u.MasterUnitIdx]);
        }
    }

    // Step 0b: In-flight bullet ledger
    for (int bi = 0; bi < kMaxBullets; ++bi) {
        const SimBullet& b = w.Bullets[bi];
        if (!b.Active || b.TargetIdx < 0 || b.TargetIdx >= w.UnitCount) {
            continue;
        }
        const int eIdx = unitToEnemyIdx[b.TargetIdx];
        if (eIdx < 0) {
            continue;
        }
        const double v = QueryVersesScalar(b.WarheadId, ctx.Enemies[eIdx].ArmorIdx);
        if (v > 0.0) {
            ctx.Enemies[eIdx].IncomingRawDmg += b.Damage * v;
        }
    }

    // Step 1: Production pure-data semantic preprocessing
    RunEnemySemanticPreprocess(ctx);

    // Step 2: Build Blue shooters & resolve 2-slot LosMemo
    for (int i = 0; i < w.UnitCount; ++i) {
        const SimUnit& u = w.Units[i];
        if (!u.Alive || u.Team != 0) {
            continue;
        }
        const auto& a = GetArchetype(u.Kind);
        if (a.IsSuicide) {
            continue;
        }
        const int fIdx = ctx.FriendCount++;
        friendToUnitIdx[fIdx] = i;
        FriendSnap& f = ctx.Friends[fIdx];
        f = FriendSnap{};
        f.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x20000u + u.UniqueId * 16u));
        f.Coord = CoordStruct{ static_cast<int32_t>(u.X), static_cast<int32_t>(u.Y), u.CellLevel * 104 };
        f.UniqueId = u.UniqueId;
        f.CellLevel = u.CellLevel;
        f.RearmLeft = static_cast<int16_t>(u.Rearm);
        f.IsReadySoon = (u.Rearm <= 10);
        f.CurEnemyIdx = (u.TargetIdx >= 0 && u.TargetIdx < w.UnitCount)
            ? static_cast<int16_t>(unitToEnemyIdx[u.TargetIdx])
            : static_cast<int16_t>(-1);
        f.HasCurrentTarget = (u.TargetIdx >= 0);
        f.ActiveChannel = a.Channel;
        f.HasTurret = a.HasTurret;
        f.DamageSelf = a.DamageSelf;
        f.CurControlNodes = static_cast<int16_t>(u.ControlledCount);
        f.MaxControlNodes = a.MaxControlNodes;
        f.SelfHealthRatio = static_cast<float>(std::clamp(u.Hp / u.MaxHp, 0.0, 1.0));
        f.InfiniteMindControl = a.InfiniteMindControl;
        f.WeaponCount = a.WeaponCount;
        for (uint8_t wi = 0; wi < a.WeaponCount; ++wi) {
            f.Weapons[wi] = BuildResolvedWeapon(a.Weapons[wi], static_cast<int8_t>(wi));
            if (f.Weapons[wi].EffMaxRange > f.MaxQueryRadius) {
                f.MaxQueryRadius = f.Weapons[wi].EffMaxRange;
            }
            if (f.Weapons[wi].BaseVolleyDmg > f.PeakShotDmg) {
                f.PeakShotDmg = f.Weapons[wi].BaseVolleyDmg;
            }
            if (f.Weapons[wi].IsAoe) {
                f.HasAoeWeapon = true;
            }
            if (f.Weapons[wi].SubjectToObstacles) {
                f.NeedsObstacleFallback = true;
            }
            f.ProfileControlMask |= f.Weapons[wi].ControlMask;
        }
        ctx.ResolveLosBlockedForShooter(f.UniqueId, f.Coord, frame, f.LosBlockedEnemyIdx);
        if (f.CurEnemyIdx >= 0 && f.IsEnemyLosMemoBlocked(f.CurEnemyIdx)) {
            f.CurTargetLosBlocked = true;
        }
        ctx.FriendOrder[fIdx] = static_cast<int16_t>(fIdx);
    }

    SortFriendShooters(ctx);

    // Step 3 & Step 4: Production pure-data scoring + budgeted dispatch
    ArenaEngineOps ops{ &w, enemyToUnitIdx, friendToUnitIdx };
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(ctx, frame, 64, ops, tel);

    const auto t1 = std::chrono::steady_clock::now();
    const double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
    ++w.SolveCycles;
    w.TotalSolveUs += us;
    w.BlueRetargets += static_cast<uint64_t>(tel.Retargets);
    w.BlueCeaseFires += static_cast<uint64_t>(tel.CeaseFires);
    w.BlueLosBlocked += static_cast<uint64_t>(tel.LosBlocked);
    w.BlueLosMemoSkips += static_cast<uint64_t>(tel.LosMemoSkips);
}

// ============================================================================
// Scenario Definitions (5 tactical MO 3.3.6 testbeds)
// ============================================================================

void SetupScenario(ArenaWorld& w, int scenarioIdx) noexcept {
    auto jitter = [&]() { return (w.RandUnit() - 0.5) * 32.0; };

    switch (scenarioIdx) {
    case 0: { // S1_ArmorSkirmish: 12 Panther + 6 Mammoth symmetric battle
        for (int i = 0; i < 12; ++i) {
            const double y = 1000.0 + (i % 6) * 140.0 + jitter();
            const double dx = (i / 6) * 160.0;
            w.AddUnit(0, kUnitPanther, 1200.0 - dx + jitter(), y);
            w.AddUnit(1, kUnitPanther, 2650.0 + dx + jitter(), y);
        }
        for (int i = 0; i < 6; ++i) {
            const double y = 1050.0 + i * 140.0 + jitter();
            w.AddUnit(0, kUnitMammoth, 1380.0 + jitter(), y);
            w.AddUnit(1, kUnitMammoth, 2470.0 + jitter(), y);
        }
        break;
    }
    case 1: { // S2_MixedArms_AOE: Conscripts + Shock + Panther + Artillery (tests counter-armor & FF avoidance)
        for (int i = 0; i < 14; ++i) {
            const double y = 950.0 + (i % 7) * 110.0 + jitter();
            const double dx = (i / 7) * 90.0;
            w.AddUnit(0, kUnitE2, 1650.0 - dx + jitter(), y);
            w.AddUnit(1, kUnitE2, 2250.0 + dx + jitter(), y);
        }
        for (int i = 0; i < 8; ++i) {
            const double y = 1000.0 + i * 110.0 + jitter();
            w.AddUnit(0, kUnitShock, 1480.0 + jitter(), y);
            w.AddUnit(1, kUnitShock, 2420.0 + jitter(), y);
        }
        for (int i = 0; i < 8; ++i) {
            const double y = 1000.0 + i * 110.0 + jitter();
            w.AddUnit(0, kUnitPanther, 1320.0 + jitter(), y);
            w.AddUnit(1, kUnitPanther, 2580.0 + jitter(), y);
        }
        for (int i = 0; i < 3; ++i) {
            const double y = 1150.0 + i * 240.0 + jitter();
            w.AddUnit(0, kUnitArty, 850.0 + jitter(), y);
            w.AddUnit(1, kUnitArty, 3050.0 + jitter(), y);
        }
        break;
    }
    case 2: { // S3_SuicideRush: Red sends 5 Demo Trucks + 10 Panthers vs Blue 12 Panthers + 6 Shocks
        for (int i = 0; i < 12; ++i) {
            const double y = 1000.0 + (i % 6) * 140.0 + jitter();
            const double dx = (i / 6) * 140.0;
            w.AddUnit(0, kUnitPanther, 1200.0 - dx + jitter(), y);
        }
        for (int i = 0; i < 6; ++i) {
            w.AddUnit(0, kUnitShock, 1350.0 + jitter(), 1050.0 + i * 130.0 + jitter());
        }
        // Red escorting panthers closer + fast DEMO trucks charging through
        for (int i = 0; i < 10; ++i) {
            const double y = 1020.0 + (i % 5) * 160.0 + jitter();
            const double dx = (i / 5) * 150.0;
            w.AddUnit(1, kUnitPanther, 2350.0 + dx + jitter(), y);
        }
        for (int i = 0; i < 5; ++i) {
            w.AddUnit(1, kUnitDemo, 2650.0 + jitter(), 1050.0 + i * 155.0 + jitter());
        }
        break;
    }
    case 3: { // S4_SpecialSynergy: Blue combines CRYO + MIND + CLEG + Panthers vs heavy Red Mammoth/Panther force
        for (int i = 0; i < 8; ++i) {
            w.AddUnit(0, kUnitPanther, 1250.0 + jitter(), 1000.0 + i * 110.0 + jitter());
        }
        w.AddUnit(0, kUnitCryo, 1120.0, 1200.0);
        w.AddUnit(0, kUnitCryo, 1120.0, 1550.0);
        w.AddUnit(0, kUnitMind, 1080.0, 1320.0);
        w.AddUnit(0, kUnitMind, 1080.0, 1460.0);
        w.AddUnit(0, kUnitCleg, 1150.0, 1100.0);
        w.AddUnit(0, kUnitCleg, 1150.0, 1650.0);

        for (int i = 0; i < 6; ++i) {
            w.AddUnit(1, kUnitMammoth, 2450.0 + jitter(), 1020.0 + i * 145.0 + jitter());
        }
        for (int i = 0; i < 8; ++i) {
            w.AddUnit(1, kUnitPanther, 2620.0 + jitter(), 1000.0 + i * 110.0 + jitter());
        }
        break;
    }
    case 4:
    default: { // S5_CliffStandoff: Midfield cliff blocks center LOS; forces flanking & LosMemo skip
        w.Cliff = CliffWall{ true, 1950.0, 1150.0, 1650.0 };
        for (int i = 0; i < 10; ++i) {
            const double y = 920.0 + i * 105.0 + jitter();
            w.AddUnit(0, kUnitPanther, 1320.0 + jitter(), y, 2);
            w.AddUnit(1, kUnitPanther, 2580.0 + jitter(), y, 0);
        }
        for (int i = 0; i < 4; ++i) {
            const double y = 1000.0 + i * 250.0 + jitter();
            w.AddUnit(0, kUnitMammoth, 1180.0 + jitter(), y, 2);
            w.AddUnit(1, kUnitMammoth, 2720.0 + jitter(), y, 0);
        }
        break;
    }
    }
}

const char* kScenarioNames[] = {
    "S1_ArmorSkirmish",
    "S2_MixedArms_AOE",
    "S3_SuicideRush",
    "S4_SpecialSynergy",
    "S5_CliffStandoff"
};

} // namespace

int GetScenarioCount() noexcept {
    return static_cast<int>(sizeof(kScenarioNames) / sizeof(kScenarioNames[0]));
}

const char* GetScenarioName(int index) noexcept {
    if (index < 0 || index >= GetScenarioCount()) {
        return "UNKNOWN";
    }
    return kScenarioNames[index];
}

ArenaResult RunArenaScenario(int scenarioIdx, BluePolicy policy, uint32_t seed) noexcept {
    g_world = ArenaWorld{};
    g_world.RngState = (seed != 0u) ? seed : 1337u;
    g_world.Ctx.ResetAll();
    InitDefaultRulesRangeParams(g_world.Ctx.RangeParams);
    InitDefaultMoVersesTable();
    DamageMatrixCache::Reset();
    FireControlState::ResetMatch();

    SetupScenario(g_world, scenarioIdx);

    ArenaResult res{};
    res.ScenarioName = GetScenarioName(scenarioIdx);
    res.Policy = policy;
    for (int i = 0; i < g_world.UnitCount; ++i) {
        const auto& a = GetArchetype(g_world.Units[i].Kind);
        if (g_world.Units[i].Team == 0) {
            ++res.BlueInitialCount;
            res.BlueInitialCost += a.Cost;
        } else {
            ++res.RedInitialCount;
            res.RedInitialCost += a.Cost;
        }
    }

    int finalFrame = kMaxFrames;
    for (int frame = 0; frame < kMaxFrames; ++frame) {
        // 1. Update timers & debuffs
        int blueAlive = 0;
        int redAlive = 0;
        for (int i = 0; i < g_world.UnitCount; ++i) {
            SimUnit& u = g_world.Units[i];
            if (!u.Alive) continue;
            if (u.Team == 0) ++blueAlive;
            else ++redAlive;

            if (u.Rearm > 0) --u.Rearm;
            if (u.ArmorDebuffFrames > 0) {
                --u.ArmorDebuffFrames;
                if (u.ArmorDebuffFrames == 0) u.ArmorMult = 1.0;
            }
            if (u.SpeedDebuffFrames > 0) {
                --u.SpeedDebuffFrames;
                if (u.SpeedDebuffFrames == 0) u.SpeedMult = 1.0;
            }
            u.BeingWarped = false;
        }

        if (blueAlive == 0 || redAlive == 0) {
            finalFrame = frame;
            break;
        }

        // 2. Step in-flight bullets
        for (int bi = 0; bi < kMaxBullets; ++bi) {
            SimBullet& b = g_world.Bullets[bi];
            if (!b.Active) continue;
            --b.FramesLeft;
            if (b.FramesLeft <= 0) {
                b.Active = false;
                if (b.TargetIdx >= 0 && b.TargetIdx < g_world.UnitCount) {
                    DetonatePayload(g_world, b.Team, b.ShooterIdx, b.TargetIdx,
                                    b.WarheadId, b.Damage, b.SplashRadius, b.PercentAtMax, b.AffectsAllies);
                }
            }
        }

        // 3. Target acquisition (every 4 frames, matching production kSolveIntervalFrames)
        if ((frame % kSolveInterval) == 0) {
            if (policy == BluePolicy::SmartFireV2) {
                // Ensure idle Blue units that have no enemy in range advance toward nearest enemy (Attack-Move)
                for (int i = 0; i < g_world.UnitCount; ++i) {
                    SimUnit& u = g_world.Units[i];
                    if (!u.Alive || u.Team != 0) continue;
                    if (u.TargetIdx >= 0 && (!g_world.Units[u.TargetIdx].Alive || g_world.Units[u.TargetIdx].Team == 0)) {
                        u.TargetIdx = -1;
                    }
                }
                RunSmartFireV2ForBlue(g_world, frame);
            } else {
                RunVanillaNearestAI(g_world, 0);
            }
            RunVanillaNearestAI(g_world, 1);
        }

        // 4. Movement (Attack-Move) & Firing execution
        for (int i = 0; i < g_world.UnitCount; ++i) {
            SimUnit& u = g_world.Units[i];
            if (!u.Alive) continue;
            const auto& ua = GetArchetype(u.Kind);

            // If no valid target assigned (e.g. out of range), advance toward nearest living enemy
            int moveGoalIdx = u.TargetIdx;
            if (moveGoalIdx < 0 || !g_world.Units[moveGoalIdx].Alive || g_world.Units[moveGoalIdx].Team == u.Team) {
                u.TargetIdx = -1;
                double bestD = 1e18;
                for (int j = 0; j < g_world.UnitCount; ++j) {
                    if (g_world.Units[j].Alive && g_world.Units[j].Team != u.Team) {
                        const double d = Dist2D(u.X, u.Y, g_world.Units[j].X, g_world.Units[j].Y);
                        if (d < bestD) {
                            bestD = d;
                            moveGoalIdx = j;
                        }
                    }
                }
            }

            if (moveGoalIdx < 0) continue;

            const SimUnit& goal = g_world.Units[moveGoalIdx];
            const int8_t wi = (u.TargetIdx >= 0) ? u.TargetWpnIdx : static_cast<int8_t>(PickWeaponForSimUnit(u, goal));
            const auto& wp = ua.Weapons[wi];
            const double dist = Dist2D(u.X, u.Y, goal.X, goal.Y);
            const int elevDiff = (u.CellLevel > goal.CellLevel) ? (u.CellLevel - goal.CellLevel) : 0;
            const int elevBonus = (elevDiff > 0 && elevDiff < solver_cfg::kElevLutSize)
                ? (wp.IsArcing ? g_world.Ctx.RangeParams.ElevBonusArcing[elevDiff]
                               : g_world.Ctx.RangeParams.ElevBonusDirect[elevDiff])
                : 0;
            const double effMaxRange = static_cast<double>(wp.Range + elevBonus);
            const bool blocked = wp.SubjectToObstacles && SegmentHitsCliff(g_world.Cliff, u.X, u.Y, goal.X, goal.Y);

            const bool canFireNow =
                (u.TargetIdx >= 0) &&
                (dist <= effMaxRange) &&
                (dist >= static_cast<double>(wp.MinRange)) &&
                !blocked;

            if (canFireNow) {
                if (u.Rearm <= 0) {
                    SpawnBulletOrInstantFire(g_world, i, u.TargetIdx, wi);
                }
            } else if (ua.SpeedLeptonsPerFrame > 0.0) {
                // Move toward goal (if cliff blocks, sidestep around cliff gap)
                double tx = goal.X;
                double ty = goal.Y;
                if (blocked && g_world.Cliff.Enabled) {
                    const double midY = 0.5 * (g_world.Cliff.YMin + g_world.Cliff.YMax);
                    ty = (u.Y < midY) ? (g_world.Cliff.YMin - 96.0) : (g_world.Cliff.YMax + 96.0);
                    tx = g_world.Cliff.X + ((u.Team == 0) ? -64.0 : 64.0);
                }
                const double dx = tx - u.X;
                const double dy = ty - u.Y;
                const double d = std::sqrt(dx * dx + dy * dy);
                if (d > 1.0) {
                    const double step = ua.SpeedLeptonsPerFrame * u.SpeedMult;
                    u.X += (dx / d) * std::min(step, d);
                    u.Y += (dy / d) * std::min(step, d);
                }
            }
        }
    }

    res.DurationFrames = finalFrame;
    for (int i = 0; i < g_world.UnitCount; ++i) {
        const SimUnit& u = g_world.Units[i];
        if (!u.Alive) continue;
        const auto& a = GetArchetype(u.Kind);
        if (u.Team == 0) {
            ++res.BlueAliveCount;
            res.BlueRemainingCost += a.Cost;
        } else {
            ++res.RedAliveCount;
            res.RedRemainingCost += a.Cost;
        }
    }
    res.BlueWon = (res.BlueAliveCount > 0 && res.RedAliveCount == 0);
    res.Draw = (res.BlueAliveCount > 0 && res.RedAliveCount > 0) || (res.BlueAliveCount == 0 && res.RedAliveCount == 0);
    res.BlueTotalDmgDealt = g_world.BlueTotalDmg;
    res.BlueOverkillDmg = g_world.BlueOverkillDmg;
    res.BlueFriendlyFireDmg = g_world.BlueFfDmg;
    res.BlueRetargets = g_world.BlueRetargets;
    res.BlueCeaseFires = g_world.BlueCeaseFires;
    res.BlueLosBlocked = g_world.BlueLosBlocked;
    res.BlueLosMemoSkips = g_world.BlueLosMemoSkips;
    res.AvgSolveUs = (g_world.SolveCycles > 0)
        ? (g_world.TotalSolveUs / static_cast<double>(g_world.SolveCycles))
        : 0.0;
    return res;
}

bool RunAllArenaComparisons(const char* filterName, uint32_t seed) noexcept {
    std::printf("====================================================================\n");
    std::printf(" [LEVEL 2] 30 FPS Offline Combat Arena (Vanilla vs SmartFire V2)\n");
    std::printf("====================================================================\n");

    double totalCostDelta = 0.0;
    double totalOverkillBase = 0.0;
    double totalOverkillV2 = 0.0;
    double totalDmgBase = 0.0;
    double totalDmgV2 = 0.0;
    int scenariosRun = 0;
    int baseWins = 0;
    int v2Wins = 0;

    for (int si = 0; si < GetScenarioCount(); ++si) {
        const char* name = GetScenarioName(si);
        if (filterName && filterName[0] != '\0' && std::strstr(name, filterName) == nullptr) {
            continue;
        }
        ++scenariosRun;

        const ArenaResult base = RunArenaScenario(si, BluePolicy::VanillaNearest, seed);
        const ArenaResult v2   = RunArenaScenario(si, BluePolicy::SmartFireV2, seed);

        if (base.BlueWon) ++baseWins;
        if (v2.BlueWon) ++v2Wins;

        const double baseNetWorth = base.BlueRemainingCost - base.RedRemainingCost;
        const double v2NetWorth   = v2.BlueRemainingCost - v2.RedRemainingCost;
        const double worthGain    = v2NetWorth - baseNetWorth;
        totalCostDelta += worthGain;

        const double baseOverkillPct = (base.BlueTotalDmgDealt > 1.0)
            ? (100.0 * base.BlueOverkillDmg / base.BlueTotalDmgDealt) : 0.0;
        const double v2OverkillPct = (v2.BlueTotalDmgDealt > 1.0)
            ? (100.0 * v2.BlueOverkillDmg / v2.BlueTotalDmgDealt) : 0.0;
        totalOverkillBase += base.BlueOverkillDmg;
        totalOverkillV2   += v2.BlueOverkillDmg;
        totalDmgBase      += base.BlueTotalDmgDealt;
        totalDmgV2        += v2.BlueTotalDmgDealt;

        auto outcomeStr = [](const ArenaResult& r) {
            if (r.BlueWon) return "WIN ";
            if (r.Draw)    return "DRAW";
            return "LOSS";
        };

        std::printf("\nScenario: %s (seed=%u)\n", name, seed);
        std::printf("  %-14s | %-4s | Time | BlueAlive  | RedAlive  | NetCostDelta | Overkill%% | FF_Dmg | Retgt | SolveUs\n",
                    "Policy", "Res");
        std::printf("  ---------------+------+------+------------+-----------+--------------+-----------+--------+-------+--------\n");
        std::printf("  %-14s | %s | %3ds | %2d/$%6.0f | %2d/$%5.0f | %+11.0f |   %5.1f%%  | %6.0f | %5llu |   N/A\n",
                    "VanillaNearest", outcomeStr(base), base.DurationFrames / 30,
                    base.BlueAliveCount, base.BlueRemainingCost,
                    base.RedAliveCount, base.RedRemainingCost,
                    baseNetWorth, baseOverkillPct, base.BlueFriendlyFireDmg,
                    static_cast<unsigned long long>(base.BlueRetargets));
        std::printf("  %-14s | %s | %3ds | %2d/$%6.0f | %2d/$%5.0f | %+11.0f |   %5.1f%%  | %6.0f | %5llu | %6.1f\n",
                    "SmartFire_V2", outcomeStr(v2), v2.DurationFrames / 30,
                    v2.BlueAliveCount, v2.BlueRemainingCost,
                    v2.RedAliveCount, v2.RedRemainingCost,
                    v2NetWorth, v2OverkillPct, v2.BlueFriendlyFireDmg,
                    static_cast<unsigned long long>(v2.BlueRetargets),
                    v2.AvgSolveUs);
        std::printf("  => Delta vs Vanilla: NetEconomy %+.0f | Overkill %+.1f%% | FF %+.0f | LosMemoSkips=%llu\n",
                    worthGain, (v2OverkillPct - baseOverkillPct),
                    (v2.BlueFriendlyFireDmg - base.BlueFriendlyFireDmg),
                    static_cast<unsigned long long>(v2.BlueLosMemoSkips));
    }

    if (scenariosRun > 0) {
        const double avgOkBase = (totalDmgBase > 1.0) ? (100.0 * totalOverkillBase / totalDmgBase) : 0.0;
        const double avgOkV2   = (totalDmgV2 > 1.0) ? (100.0 * totalOverkillV2 / totalDmgV2) : 0.0;
        std::printf("\n====================================================================\n");
        std::printf(" [OVERALL A/B SUMMARY] Scenarios=%d | Wins: Vanilla %d/%d vs SmartFireV2 %d/%d\n",
                    scenariosRun, baseWins, scenariosRun, v2Wins, scenariosRun);
        std::printf("   Total Net Economy Gain : %+.0f credits\n", totalCostDelta);
        std::printf("   Aggregate Overkill Rate: Vanilla %.1f%% -> SmartFireV2 %.1f%% (%+.1f%%)\n",
                    avgOkBase, avgOkV2, avgOkV2 - avgOkBase);
        std::printf("====================================================================\n");
    }
    return scenariosRun > 0;
}

} // namespace sfc::sim
