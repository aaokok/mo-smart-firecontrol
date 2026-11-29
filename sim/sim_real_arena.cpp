#include "sim_real_arena.h"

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

constexpr int kRealMaxUnits = 256;
constexpr int kRealMaxBullets = 1536;
constexpr int kRealMaxFrames = 4500; // 150 seconds at 30 FPS
constexpr int kRealSolveInterval = 4;

struct RealSimUnit {
    uint32_t           UniqueId = 0;
    const RealUnitDef* Def = nullptr;
    int                Team = 0; // 0 = Blue, 1 = Red
    int                OriginalTeam = 0;
    double             X = 0.0;
    double             Y = 0.0;
    int8_t             CellLevel = 0;
    double             Hp = 100.0;
    double             MaxHp = 100.0;
    int                Rearm = 0;
    int                Ammo = -1;
    int                ReloadTimer = 0;
    int                TargetIdx = -1;
    int8_t             TargetWpnIdx = 0;
    int                MasterUnitIdx = -1;
    int                ControlledCount = 0;

    // Live Ares debuff / control states
    int                EmpFrames = 0;
    int                DisableWeaponFrames = 0;
    int                AttachEffectFrames = 0;
    double             ArmorMult = 1.0;
    double             FirepowerMult = 1.0;
    double             SpeedMult = 1.0;
    int                WarpRemaining = 0;
    bool               BeingWarped = false;
    bool               Alive = false;
};

struct RealSimBullet {
    int                  Team = 0;
    int                  ShooterIdx = -1;
    int                  TargetIdx = -1;
    const RealWeaponDef* Wpn = nullptr;
    double               FirepowerMult = 1.0;
    int                  FramesLeft = 0;
    bool                 Active = false;
};

struct RealCliffWall {
    bool   Enabled = false;
    double X = 0.0;
    double YMin = 0.0;
    double YMax = 0.0;
};

struct RealArenaWorld {
    RulesMoDb*       Db = nullptr;
    RealSimUnit      Units[kRealMaxUnits]{};
    int              UnitCount = 0;
    RealSimBullet    Bullets[kRealMaxBullets]{};
    RealCliffWall    Cliff{};
    SolverContext    Ctx{};
    uint32_t         RngState = 1337u;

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

    int AddUnit(int team, const char* unitId, double x, double y, int8_t cellLevel = 0) noexcept {
        if (UnitCount >= kRealMaxUnits || !Db) return -1;
        const RealUnitDef* def = Db->ResolveUnit(unitId);
        if (!def) return -1;
        const int idx = UnitCount++;
        RealSimUnit& u = Units[idx];
        u = RealSimUnit{};
        u.UniqueId = static_cast<uint32_t>(2000 + idx);
        u.Def = def;
        u.Team = team;
        u.OriginalTeam = team;
        u.X = x;
        u.Y = y;
        u.CellLevel = def->IsInAir ? static_cast<int8_t>(0) : cellLevel;
        u.MaxHp = def->MaxHp;
        u.Hp = def->MaxHp;
        u.Ammo = def->MaxAmmo;
        u.ReloadTimer = 0;
        u.WarpRemaining = static_cast<int>(def->MaxHp * 10.0);
        u.Alive = true;
        return idx;
    }
};

RealArenaWorld g_rworld{};

double Dist2D(double x0, double y0, double x1, double y1) noexcept {
    const double dx = x1 - x0;
    const double dy = y1 - y0;
    return std::sqrt(dx * dx + dy * dy);
}

bool SegmentHitsCliff(const RealCliffWall& c, double x0, double y0, double x1, double y1) noexcept {
    if (!c.Enabled) return false;
    if ((x0 < c.X && x1 < c.X) || (x0 > c.X && x1 > c.X)) return false;
    const double dx = x1 - x0;
    if (std::fabs(dx) < 1e-6) return false;
    const double t = (c.X - x0) / dx;
    if (t < 0.0 || t > 1.0) return false;
    const double yHit = y0 + t * (y1 - y0);
    return (yHit >= c.YMin && yHit <= c.YMax);
}

CachedVerses QueryVersesFull(uint32_t whId, uint32_t armorIdx) noexcept {
    return DamageMatrixCache::Query(MakeWarheadHandle(whId), armorIdx);
}

// Mirrors Ares 3.0 What_Weapon_Should_I_Use (Antares Hooks.Verses.cpp:19-35)
int PickRealWeaponIndex(const RealSimUnit& shooter, const RealSimUnit& target) noexcept {
    const RealUnitDef& sd = *shooter.Def;
    const RealUnitDef& td = *target.Def;
    if (sd.WeaponCount == 0) return -1;
    if (sd.WeaponCount == 1) return 0;

    // Air target prefers AA secondary (like PANTHER/MAMM Gattling even stage)
    if (td.IsInAir) {
        if (sd.Weapons[1].CanAA) return 1;
        if (sd.Weapons[0].CanAA) return 0;
        return -1;
    }

    const CachedVerses cv0 = QueryVersesFull(sd.Weapons[0].WarheadId, td.ArmorIdx);
    if (!cv0.Valid || cv0.Verses <= 0.0001f) {
        return 1;
    }
    const CachedVerses cv1 = QueryVersesFull(sd.Weapons[1].WarheadId, td.ArmorIdx);
    if (!cv1.Valid || cv1.Verses <= 0.0001f) {
        return 0;
    }
    return 0;
}

void ReleaseMcVictims(RealArenaWorld& w, int masterIdx) noexcept {
    for (int i = 0; i < w.UnitCount; ++i) {
        RealSimUnit& u = w.Units[i];
        if (u.Alive && u.MasterUnitIdx == masterIdx) {
            u.Team = u.OriginalTeam;
            u.MasterUnitIdx = -1;
            u.TargetIdx = -1;
        }
    }
}

void KillRealUnit(RealArenaWorld& w, int idx) noexcept {
    RealSimUnit& u = w.Units[idx];
    if (!u.Alive) return;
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
        ReleaseMcVictims(w, idx);
        u.ControlledCount = 0;
    }
}

void ApplyDebuffsToUnit(RealSimUnit& v, const RealWeaponDef& wp, double verses) noexcept {
    if (verses <= 0.0001) return;
    if (wp.EmpDuration > 0) {
        int nextEmp = v.EmpFrames + wp.EmpDuration;
        if (wp.EmpCap > 0 && nextEmp > wp.EmpCap) nextEmp = wp.EmpCap;
        if (nextEmp > v.EmpFrames) v.EmpFrames = nextEmp;
    }
    if (wp.DisableWeaponsDuration > 0) {
        v.DisableWeaponFrames = std::max(v.DisableWeaponFrames, wp.DisableWeaponsDuration);
    }
    if (wp.AttachEffectDuration > 0) {
        v.AttachEffectFrames = std::max(v.AttachEffectFrames, wp.AttachEffectDuration);
        if (wp.AttachEffectArmorMult < 0.99) {
            v.ArmorMult = std::min(v.ArmorMult, std::max(0.05, wp.AttachEffectArmorMult));
        }
        if (wp.AttachEffectFirepowerMult < 0.99) {
            // Note: MO Suppressor uses negative FirepowerMultiplier (-0.5 -> reduces FP by 50% or suppresses)
            const double mult = (wp.AttachEffectFirepowerMult < 0.0)
                ? std::max(0.10, 1.0 + wp.AttachEffectFirepowerMult)
                : wp.AttachEffectFirepowerMult;
            v.FirepowerMult = std::min(v.FirepowerMult, mult);
        }
        if (wp.AttachEffectSpeedMult < 0.99) {
            v.SpeedMult = std::min(v.SpeedMult, std::max(0.05, wp.AttachEffectSpeedMult));
        }
    }
}

void ApplyRealDamage(
    RealArenaWorld& w,
    int attackerTeam,
    int victimIdx,
    uint32_t whId,
    double rawDmg,
    const RealWeaponDef* debuffSource = nullptr) noexcept {
    RealSimUnit& v = w.Units[victimIdx];
    if (!v.Alive) return;

    const CachedVerses cv = QueryVersesFull(whId, v.Def->ArmorIdx);
    if (!cv.Valid || cv.Verses <= 0.0001f) {
        return;
    }

    if (debuffSource && v.Team != attackerTeam) {
        ApplyDebuffsToUnit(v, *debuffSource, static_cast<double>(cv.Verses));
    }

    if (rawDmg <= 0.0) return;

    const double arm = (v.ArmorMult > 0.05) ? v.ArmorMult : 0.05;
    const double effDmg = (rawDmg * static_cast<double>(cv.Verses)) / arm;
    if (effDmg <= 0.0) return;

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
        KillRealUnit(w, victimIdx);
    }
}

void DetonateRealPayload(
    RealArenaWorld& w,
    int attackerTeam,
    int shooterIdx,
    int centerIdx,
    const RealWeaponDef& wp,
    double fpMult) noexcept {
    const double cx = w.Units[centerIdx].X;
    const double cy = w.Units[centerIdx].Y;
    const bool centerAir = w.Units[centerIdx].Def->IsInAir;
    const double volleyDmg = std::max(0.0, wp.VolleyDamage * fpMult);

    // Direct hit
    if (w.Units[centerIdx].Alive) {
        ApplyRealDamage(w, attackerTeam, centerIdx, wp.WarheadId, volleyDmg, &wp);
    }

    // Radiation burst (mirrors target_scoring.cpp:197-201 for EMPR/DESO)
    const uint32_t radWhId = ExtractWarheadId(w.Ctx.RangeParams.RadSiteWarhead);
    const double radFactor = w.Ctx.RangeParams.RadLevelFactor;
    const int32_t splashR = std::max(wp.SplashRadiusLeptons, (wp.RadLevel > 0 ? 512 : 0));

    if (splashR >= 32) {
        const double invR = 1.0 / static_cast<double>(splashR);
        const double falloffSpan = 1.0 - static_cast<double>(wp.PercentAtMax);
        for (int i = 0; i < w.UnitCount; ++i) {
            if (!w.Units[i].Alive) continue;
            if (w.Units[i].Def->IsInAir != centerAir) continue;
            if (i == centerIdx) {
                // Still apply radiation to center ground target
                if (wp.RadLevel > 0 && radWhId > 0u && !centerAir) {
                    const double radDmg = static_cast<double>(wp.RadLevel) * radFactor * 3.0;
                    ApplyRealDamage(w, attackerTeam, i, radWhId, radDmg, nullptr);
                }
                continue;
            }
            const double d = Dist2D(cx, cy, w.Units[i].X, w.Units[i].Y);
            if (d > static_cast<double>(splashR)) continue;
            const double falloff = std::max(0.05, 1.0 - falloffSpan * (d * invR));

            const bool isAlly = (w.Units[i].Team == attackerTeam);
            const bool skipSelf = (i == shooterIdx && !w.Units[i].Def->DamageSelf);
            if (wp.SplashRadiusLeptons >= 32 && d <= static_cast<double>(wp.SplashRadiusLeptons)) {
                if ((!isAlly && wp.AffectsEnemies) || (isAlly && wp.AffectsAllies && !skipSelf)) {
                    ApplyRealDamage(w, attackerTeam, i, wp.WarheadId, volleyDmg * falloff, &wp);
                }
            }
            if (wp.RadLevel > 0 && radWhId > 0u && !w.Units[i].Def->IsInAir && !skipSelf) {
                const double radDmg = static_cast<double>(wp.RadLevel) * radFactor * 3.0 * falloff;
                ApplyRealDamage(w, attackerTeam, i, radWhId, radDmg, nullptr);
            }
        }
    }
}

void FireRealWeapon(RealArenaWorld& w, int shooterIdx, int targetIdx, int8_t wpnIdx) noexcept {
    RealSimUnit& s = w.Units[shooterIdx];
    RealSimUnit& t = w.Units[targetIdx];
    const RealUnitDef& sd = *s.Def;
    const RealWeaponDef& wp = sd.Weapons[wpnIdx];

    s.Rearm = static_cast<int>(std::lround(wp.EffROF));
    if (sd.MaxAmmo > 0 && s.Ammo > 0) {
        --s.Ammo;
        if (s.ReloadTimer <= 0 && sd.ReloadFrames > 0) {
            s.ReloadTimer = sd.ReloadFrames;
        }
    }

    if (wp.IsSuicide || sd.IsSuicide) {
        DetonateRealPayload(w, s.Team, shooterIdx, targetIdx, wp, 1.0);
        KillRealUnit(w, shooterIdx);
        return;
    }

    if (wp.IsMindControl) {
        const bool canCap = t.Def->IsMindControllable && t.MasterUnitIdx < 0 && t.Team != s.Team;
        const bool hasSlot = sd.InfiniteMindControl || (s.ControlledCount < sd.MaxControlNodes);
        if (canCap && hasSlot) {
            t.Team = s.Team;
            t.MasterUnitIdx = shooterIdx;
            t.TargetIdx = -1;
            ++s.ControlledCount;
            if (sd.InfiniteMindControl && s.ControlledCount > w.Ctx.RangeParams.OverloadSafeCount) {
                s.Hp -= 120.0;
                if (s.Hp <= 0.0) {
                    KillRealUnit(w, shooterIdx);
                }
            }
        }
        return;
    }

    if (wp.IsTemporal) {
        if (t.Def->IsWarpable) {
            const CachedVerses cv = QueryVersesFull(wp.WarheadId, t.Def->ArmorIdx);
            const double v = (cv.Valid && cv.Verses > 0.0f) ? static_cast<double>(cv.Verses) : 0.0;
            const int step = std::max(15, static_cast<int>(wp.VolleyDamage * v * 45.0));
            t.BeingWarped = true;
            t.WarpRemaining -= step;
            if (t.WarpRemaining <= 0) {
                KillRealUnit(w, targetIdx);
            }
        }
        return;
    }

    if (wp.ProjectileSpeed <= 0) {
        DetonateRealPayload(w, s.Team, shooterIdx, targetIdx, wp, s.FirepowerMult);
    } else {
        const double dist = Dist2D(s.X, s.Y, t.X, t.Y);
        const int flight = std::max(1, static_cast<int>(std::ceil(dist / static_cast<double>(wp.ProjectileSpeed))));
        for (int bi = 0; bi < kRealMaxBullets; ++bi) {
            if (!w.Bullets[bi].Active) {
                RealSimBullet& b = w.Bullets[bi];
                b.Team = s.Team;
                b.ShooterIdx = shooterIdx;
                b.TargetIdx = targetIdx;
                b.Wpn = &wp;
                b.FirepowerMult = s.FirepowerMult;
                b.FramesLeft = flight;
                b.Active = true;
                break;
            }
        }
    }
}

// Vanilla-like sticky nearest-enemy AI respecting real PassiveAcquire & AA/AG & MC slots
void RunRealVanillaAI(RealArenaWorld& w, int team) noexcept {
    for (int i = 0; i < w.UnitCount; ++i) {
        RealSimUnit& u = w.Units[i];
        if (!u.Alive || u.Team != team || u.Def->WeaponCount == 0) continue;
        if (u.EmpFrames > 0 || u.DisableWeaponFrames > 0) continue;

        // Keep sticky target if still valid and reachable
        if (u.TargetIdx >= 0 && u.TargetIdx < w.UnitCount &&
            w.Units[u.TargetIdx].Alive && w.Units[u.TargetIdx].Team != team) {
            const RealWeaponDef& tw = u.Def->Weapons[u.TargetWpnIdx];
            const double d = Dist2D(u.X, u.Y, w.Units[u.TargetIdx].X, w.Units[u.TargetIdx].Y);
            const bool blocked = tw.SubjectToObstacles &&
                SegmentHitsCliff(w.Cliff, u.X, u.Y, w.Units[u.TargetIdx].X, w.Units[u.TargetIdx].Y);
            if (d <= static_cast<double>(tw.RangeLeptons) + 384.0 && !blocked) {
                // Fixed-slot MC stops once full
                if (!tw.IsMindControl || u.Def->InfiniteMindControl || u.ControlledCount < u.Def->MaxControlNodes) {
                    continue;
                }
            }
        }

        int bestIdx = -1;
        int8_t bestWpn = 0;
        double bestDist = 1e18;
        for (int j = 0; j < w.UnitCount; ++j) {
            const RealSimUnit& e = w.Units[j];
            if (!e.Alive || e.Team == team) continue;
            const int wi = PickRealWeaponIndex(u, e);
            if (wi < 0) continue;
            const RealWeaponDef& wp = u.Def->Weapons[wi];
            if (e.Def->IsInAir ? !wp.CanAA : !wp.CanAG) continue;
            if (wp.IsMindControl) {
                if (!e.Def->IsMindControllable || e.MasterUnitIdx >= 0) continue;
                if (!u.Def->InfiniteMindControl && u.ControlledCount >= u.Def->MaxControlNodes) continue;
            }
            if (wp.IsTemporal && !e.Def->IsWarpable) continue;

            const CachedVerses cv = QueryVersesFull(wp.WarheadId, e.Def->ArmorIdx);
            if (!cv.Valid || !cv.PassiveAcquire || cv.Verses <= 0.001f) continue;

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

struct RealArenaEngineOps {
    RealArenaWorld* W = nullptr;
    const int* EnemyToUnit = nullptr;

    int FindUnitFromFriend(const FriendSnap& f) const noexcept {
        return static_cast<int>(f.UniqueId - 2000u);
    }
    int FindUnitFromEnemy(const EnemySnap& e) const noexcept {
        return static_cast<int>(e.UniqueId - 2000u);
    }

    int SelectWeapon(const FriendSnap& f, const EnemySnap& e) const noexcept {
        const RealSimUnit& su = W->Units[FindUnitFromFriend(f)];
        const RealSimUnit& eu = W->Units[FindUnitFromEnemy(e)];
        return PickRealWeaponIndex(su, eu);
    }

    FireError GetFireError(const FriendSnap& f, const EnemySnap& e, int nativeSlot) const noexcept {
        const RealSimUnit& su = W->Units[FindUnitFromFriend(f)];
        const RealSimUnit& eu = W->Units[FindUnitFromEnemy(e)];
        if (nativeSlot < 0 || nativeSlot >= su.Def->WeaponCount) return FireError::ILLEGAL;
        const RealWeaponDef& wp = su.Def->Weapons[nativeSlot];
        if (eu.Def->IsInAir ? !wp.CanAA : !wp.CanAG) return FireError::ILLEGAL;

        const double d = Dist2D(su.X, su.Y, eu.X, eu.Y);
        const int elevDiff = (!su.Def->IsInAir && !eu.Def->IsInAir && su.CellLevel > eu.CellLevel)
            ? (su.CellLevel - eu.CellLevel) : 0;
        const int elevBonus = (elevDiff > 0 && elevDiff < solver_cfg::kElevLutSize)
            ? (wp.IsArcing ? W->Ctx.RangeParams.ElevBonusArcing[elevDiff]
                           : W->Ctx.RangeParams.ElevBonusDirect[elevDiff])
            : 0;
        if (d > static_cast<double>(wp.RangeLeptons + elevBonus) || d < static_cast<double>(wp.MinRangeLeptons)) {
            return FireError::RANGE;
        }
        if (wp.SubjectToObstacles && !su.Def->IsInAir && !eu.Def->IsInAir &&
            SegmentHitsCliff(W->Cliff, su.X, su.Y, eu.X, eu.Y)) {
            return FireError::RANGE;
        }
        if (su.Rearm > 0) return FireError::REARM;
        return FireError::OK;
    }

    bool IsCloseEnough(const FriendSnap& f, const EnemySnap& e, int nativeSlot) const noexcept {
        const RealSimUnit& su = W->Units[FindUnitFromFriend(f)];
        const RealSimUnit& eu = W->Units[FindUnitFromEnemy(e)];
        if (nativeSlot < 0 || nativeSlot >= su.Def->WeaponCount) return false;
        const RealWeaponDef& wp = su.Def->Weapons[nativeSlot];
        const double d = Dist2D(su.X, su.Y, eu.X, eu.Y);
        const int elevDiff = (!su.Def->IsInAir && !eu.Def->IsInAir && su.CellLevel > eu.CellLevel)
            ? (su.CellLevel - eu.CellLevel) : 0;
        const int elevBonus = (elevDiff > 0 && elevDiff < solver_cfg::kElevLutSize)
            ? (wp.IsArcing ? W->Ctx.RangeParams.ElevBonusArcing[elevDiff]
                           : W->Ctx.RangeParams.ElevBonusDirect[elevDiff])
            : 0;
        if (d > static_cast<double>(wp.RangeLeptons + elevBonus) || d < static_cast<double>(wp.MinRangeLeptons)) {
            return false;
        }
        if (wp.SubjectToObstacles && !su.Def->IsInAir && !eu.Def->IsInAir &&
            SegmentHitsCliff(W->Cliff, su.X, su.Y, eu.X, eu.Y)) {
            return false;
        }
        return true;
    }

    bool VerifySpecialGate(const FriendSnap& f, const EnemySnap& e) const noexcept {
        const RealSimUnit& su = W->Units[FindUnitFromFriend(f)];
        const RealSimUnit& eu = W->Units[FindUnitFromEnemy(e)];
        if (f.ActiveChannel == ChannelBits::MindControl) {
            if (!eu.Def->IsMindControllable || eu.MasterUnitIdx >= 0) return false;
            return su.Def->InfiniteMindControl || (su.ControlledCount < su.Def->MaxControlNodes);
        }
        if (f.ActiveChannel == ChannelBits::Temporal) {
            return eu.Def->IsWarpable;
        }
        return true;
    }

    bool AssignTarget(const FriendSnap& f, const EnemySnap& /*e*/, int enemyIdx, int8_t weaponIdx) const noexcept {
        const int uIdx = FindUnitFromFriend(f);
        W->Units[uIdx].TargetIdx = EnemyToUnit[enemyIdx];
        W->Units[uIdx].TargetWpnIdx = weaponIdx;
        return true;
    }

    void CeaseFire(const FriendSnap& f) const noexcept {
        const int uIdx = FindUnitFromFriend(f);
        W->Units[uIdx].TargetIdx = -1;
    }
};

void RunRealSmartFireV2ForBlue(RealArenaWorld& w, int frame) noexcept {
    const auto t0 = std::chrono::steady_clock::now();

    SolverContext& ctx = w.Ctx;
    ctx.RangeParams = w.Db->RangeParams();
    ctx.EnemyCount = 0;
    ctx.AllyCount = 0;
    ctx.FriendCount = 0;
    ctx.MaxBuildingRangeBonus = 0;
    ctx.LowestGroundZ = 0;
    ctx.EnemyGrid.Clear();
    ctx.AllyGrid.Clear();
    ctx.ClearEnemyPtrMap();

    int unitToEnemyIdx[kRealMaxUnits];
    int enemyToUnitIdx[kRealMaxUnits];
    for (int i = 0; i < kRealMaxUnits; ++i) {
        unitToEnemyIdx[i] = -1;
        enemyToUnitIdx[i] = -1;
    }

    // Step 0: Snapshot allies & enemies with real MO 3.3.6 attributes
    for (int i = 0; i < w.UnitCount; ++i) {
        const RealSimUnit& u = w.Units[i];
        if (!u.Alive) continue;
        const RealUnitDef& d = *u.Def;
        if (u.Team == 0) {
            const int aIdx = ctx.AllyCount++;
            AllySnap& al = ctx.Allies[aIdx];
            al = AllySnap{};
            al.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x20000u + u.UniqueId * 16u));
            al.Coord = CoordStruct{ static_cast<int32_t>(u.X), static_cast<int32_t>(u.Y), u.CellLevel * 104 };
            al.ArmorIdx = d.ArmorIdx;
            al.MaxRawHp = u.MaxHp * u.ArmorMult;
            al.RealRawHp = u.Hp * u.ArmorMult;
            al.TargetValue = d.Cost * 0.01 + d.StaticThreatDps * 0.35;
            al.IsInAir = d.IsInAir;
            al.IsArmedPlayerUnit = (d.StaticThreatDps > 0.0);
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
            e.ArmorIdx = d.ArmorIdx;
            e.CellLevel = u.CellLevel;
            e.EffectiveArmorMult = u.ArmorMult;
            e.RealRawHp = std::max(1.0, u.Hp * u.ArmorMult);
            e.EstRawHp = e.RealRawHp;
            e.HealthRatio = static_cast<float>(std::clamp(u.Hp / u.MaxHp, 0.0, 1.0));
            e.BaseCost = d.Cost;
            const bool disabled = (u.EmpFrames > 0 || u.DisableWeaponFrames > 0 || u.FirepowerMult <= 0.0);
            e.LiveThreat = disabled ? 0.0 : (d.StaticThreatDps * u.FirepowerMult);
            e.IsInAir = d.IsInAir;
            e.IsBuilding = d.IsBuilding;
            e.IsArmed = (d.StaticThreatDps > 0.0);
            e.IsSuicide = d.IsSuicide;
            e.IsHostage = (u.OriginalTeam == 0 && u.MasterUnitIdx >= 0);
            e.IsMindControllable = d.IsMindControllable && (u.MasterUnitIdx < 0);
            e.IsWarpable = d.IsWarpable;
            e.IsBeingWarped = u.BeingWarped;
            e.WarpRemaining = std::max(1, u.WarpRemaining);
            if (u.EmpFrames > 0) e.ControlStatusMask |= ControlBits::Emp;
            if (u.ArmorMult < 0.85) e.ControlStatusMask |= ControlBits::ArmorShred;
            if (u.FirepowerMult <= 0.60 || u.DisableWeaponFrames > 0) e.ControlStatusMask |= ControlBits::FirepowerDown;
            if (u.SpeedMult <= 0.55) e.ControlStatusMask |= ControlBits::SpeedDown;
            ctx.EnemyGrid.Insert(static_cast<int16_t>(eIdx), e.Coord.X, e.Coord.Y);
        }
    }

    if (ctx.EnemyCount == 0) return;

    for (int ei = 0; ei < ctx.EnemyCount; ++ei) {
        const RealSimUnit& u = w.Units[enemyToUnitIdx[ei]];
        if (u.MasterUnitIdx >= 0 && u.MasterUnitIdx < w.UnitCount) {
            ctx.Enemies[ei].MasterIdx = static_cast<int16_t>(unitToEnemyIdx[u.MasterUnitIdx]);
        }
    }

    // Step 0b: In-flight bullet ledger
    for (int bi = 0; bi < kRealMaxBullets; ++bi) {
        const RealSimBullet& b = w.Bullets[bi];
        if (!b.Active || !b.Wpn || b.TargetIdx < 0 || b.TargetIdx >= w.UnitCount) continue;
        const int eIdx = unitToEnemyIdx[b.TargetIdx];
        if (eIdx < 0) continue;
        const CachedVerses cv = QueryVersesFull(b.Wpn->WarheadId, ctx.Enemies[eIdx].ArmorIdx);
        if (cv.Valid && cv.Verses > 0.0f) {
            ctx.Enemies[eIdx].IncomingRawDmg += (b.Wpn->VolleyDamage * b.FirepowerMult) * static_cast<double>(cv.Verses);
        }
    }

    // Step 1: Production pure-data semantic preprocessing
    RunEnemySemanticPreprocess(ctx);

    // Step 2: Build Blue shooters
    for (int i = 0; i < w.UnitCount; ++i) {
        const RealSimUnit& u = w.Units[i];
        if (!u.Alive || u.Team != 0 || u.Def->WeaponCount == 0) continue;
        if (u.Def->IsSuicide || u.EmpFrames > 0 || u.DisableWeaponFrames > 0) continue;
        // Fixed-slot MC unit (YURI) already holding max nodes is skipped by Step 2
        if (u.Def->Channel == ChannelBits::MindControl &&
            !u.Def->InfiniteMindControl && u.ControlledCount >= u.Def->MaxControlNodes) {
            continue;
        }

        const RealUnitDef& d = *u.Def;
        const int fIdx = ctx.FriendCount++;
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
        f.ActiveChannel = d.Channel;
        f.NavalTargeting = d.NavalTargeting;
        f.HasTurret = d.HasTurret;
        f.IsTurretlessSlowTurn = d.IsTurretlessSlowTurn;
        f.HasEmpEffect = d.HasEmpEffect;
        f.DamageSelf = d.DamageSelf;
        f.IsInAir = d.IsInAir;
        f.EffFirepowerMult = u.FirepowerMult;
        f.CurControlNodes = static_cast<int16_t>(u.ControlledCount);
        f.MaxControlNodes = d.MaxControlNodes;
        f.SelfHealthRatio = static_cast<float>(std::clamp(u.Hp / u.MaxHp, 0.0, 1.0));
        f.InfiniteMindControl = d.InfiniteMindControl;
        f.WeaponCount = d.WeaponCount;
        for (uint8_t wi = 0; wi < d.WeaponCount; ++wi) {
            f.Weapons[wi] = BuildResolvedWeaponFromReal(d.Weapons[wi], static_cast<int8_t>(wi));
            f.Weapons[wi].BaseVolleyDmg *= u.FirepowerMult;
            if (f.Weapons[wi].EffMaxRange > f.MaxQueryRadius) {
                f.MaxQueryRadius = f.Weapons[wi].EffMaxRange;
            }
            if (f.Weapons[wi].BaseVolleyDmg > f.PeakShotDmg) {
                f.PeakShotDmg = f.Weapons[wi].BaseVolleyDmg;
            }
            if (f.Weapons[wi].IsAoe) f.HasAoeWeapon = true;
            if (f.Weapons[wi].SubjectToObstacles) f.NeedsObstacleFallback = true;
            f.ProfileControlMask |= f.Weapons[wi].ControlMask;
        }
        ctx.ResolveLosBlockedForShooter(f.UniqueId, f.Coord, frame, f.LosBlockedEnemyIdx);
        if (f.CurEnemyIdx >= 0 && f.IsEnemyLosMemoBlocked(f.CurEnemyIdx)) {
            f.CurTargetLosBlocked = true;
        }
        ctx.FriendOrder[fIdx] = static_cast<int16_t>(fIdx);
    }

    SortFriendShooters(ctx);

    // Step 3 & Step 4: Production scoring & budgeted dispatch
    RealArenaEngineOps ops{ &w, enemyToUnitIdx };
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
// 6 Real MO 3.3.6 Scenarios (directly driven by rulesmo.ini.orig!)
// ============================================================================

const char* kRealScenarioNames[] = {
    "R1_TestMap_Core",
    "R2_HeavyArmor_Nuwa",
    "R3_InfTank_Counter",
    "R4_Dtruck_Rush",
    "R5_FourChannel_Real",
    "R6_CliffElevation_Real"
};

void SetupRealScenario(RealArenaWorld& w, int scenarioIdx) noexcept {
    auto jit = [&]() { return (w.RandUnit() - 0.5) * 32.0; };
    auto spawnMirror = [&](const char* id, int count, int rows, double blueX, double redX,
                           double yBase, double yStep, double colStep, int8_t bLvl = 0, int8_t rLvl = 0) {
        for (int i = 0; i < count; ++i) {
            const int r = i % rows;
            const int c = i / rows;
            const double y = yBase + r * yStep + jit();
            w.AddUnit(0, id, blueX - c * colStep + jit(), y, bLvl);
            w.AddUnit(1, id, redX  + c * colStep + jit(), y, rLvl);
        }
    };

    switch (scenarioIdx) {
    case 0: { // R1_TestMap_Core: mirrors your live test.map army composition!
        spawnMirror("E2",      16, 8, 1620.0, 2680.0,  920.0,  95.0,  85.0);
        spawnMirror("SHOCK",   12, 6, 1460.0, 2840.0,  960.0, 115.0, 100.0);
        spawnMirror("PANTHER", 10, 5, 1300.0, 3000.0,  980.0, 145.0, 140.0);
        spawnMirror("MAMM",     8, 4, 1200.0, 3100.0, 1020.0, 175.0, 160.0);
        spawnMirror("TTNK",     4, 4, 1380.0, 2920.0, 1050.0, 160.0, 120.0);
        spawnMirror("CRYO",     4, 4, 1080.0, 3220.0, 1040.0, 170.0, 120.0);
        spawnMirror("YURI",     3, 3, 1240.0, 3060.0, 1100.0, 190.0, 120.0);
        spawnMirror("CHRTNK",   2, 2, 1160.0, 3140.0, 1160.0, 260.0, 120.0);
        spawnMirror("COON",     1, 1, 1120.0, 3180.0, 1290.0, 100.0, 100.0);
        break;
    }
    case 1: { // R2_HeavyArmor_Nuwa: PANTHER + MAMM + EMPR (Nuwa Rad+AOE) + HTNK
        spawnMirror("HTNK",     6, 6, 1520.0, 2980.0,  960.0, 130.0, 120.0);
        spawnMirror("PANTHER", 10, 5, 1360.0, 3140.0,  980.0, 150.0, 140.0);
        spawnMirror("MAMM",     6, 6, 1200.0, 3300.0,  960.0, 145.0, 140.0);
        spawnMirror("EMPR",     3, 3, 1020.0, 3480.0, 1080.0, 220.0, 140.0);
        break;
    }
    case 2: { // R3_InfTank_Counter: 249-armor counter matrix (E2/SHOCK/RIOT/DESO + PANTHER/HTNK)
        spawnMirror("E2",      24, 8, 1680.0, 2620.0,  900.0,  90.0,  75.0);
        spawnMirror("SHOCK",   10, 5, 1500.0, 2800.0,  960.0, 130.0,  95.0);
        spawnMirror("RIOT",     6, 6, 1420.0, 2880.0,  960.0, 115.0,  95.0);
        spawnMirror("DESO",     3, 3, 1340.0, 2960.0, 1060.0, 200.0,  95.0);
        spawnMirror("HTNK",     6, 6, 1260.0, 3040.0,  960.0, 130.0, 120.0);
        spawnMirror("PANTHER",  8, 4, 1120.0, 3180.0, 1000.0, 165.0, 140.0);
        break;
    }
    case 3: { // R4_Dtruck_Rush: Real MO Demolition Trucks (CellSpread=8) + Rhino/Lasher push
        for (int i = 0; i < 10; ++i) {
            w.AddUnit(0, "PANTHER", 1180.0 - (i / 5) * 140.0 + jit(), 960.0 + (i % 5) * 165.0 + jit());
        }
        for (int i = 0; i < 8; ++i) {
            w.AddUnit(0, "SHOCK", 1360.0 + jit(), 980.0 + i * 105.0 + jit());
        }
        for (int i = 0; i < 4; ++i) {
            w.AddUnit(0, "TTNK", 1260.0 + jit(), 1020.0 + i * 185.0 + jit());
        }
        for (int i = 0; i < 8; ++i) {
            w.AddUnit(1, "HTNK", 2720.0 + (i / 4) * 140.0 + jit(), 980.0 + (i % 4) * 190.0 + jit());
        }
        for (int i = 0; i < 6; ++i) {
            w.AddUnit(1, "LTNK", 2600.0 + jit(), 960.0 + i * 135.0 + jit());
        }
        for (int i = 0; i < 4; ++i) {
            w.AddUnit(1, "DTRUCK", 3080.0 + jit(), 1020.0 + i * 195.0 + jit());
        }
        break;
    }
    case 4: { // R5_FourChannel_Real: CRYO + SUPR + MIND + CLEG + PANTHER + SHOCK vs Red heavy push
        for (int i = 0; i < 8; ++i) {
            w.AddUnit(0, "PANTHER", 1320.0 + jit(), 960.0 + i * 110.0 + jit());
        }
        for (int i = 0; i < 6; ++i) {
            w.AddUnit(0, "SHOCK", 1450.0 + jit(), 1000.0 + i * 135.0 + jit());
        }
        w.AddUnit(0, "CRYO", 1120.0, 1100.0);
        w.AddUnit(0, "CRYO", 1120.0, 1340.0);
        w.AddUnit(0, "CRYO", 1120.0, 1580.0);
        w.AddUnit(0, "SUPR", 1180.0, 1220.0);
        w.AddUnit(0, "SUPR", 1180.0, 1460.0);
        w.AddUnit(0, "MIND", 1220.0, 1280.0);
        w.AddUnit(0, "MIND", 1220.0, 1420.0);
        w.AddUnit(0, "CLEG", 1260.0, 1080.0);
        w.AddUnit(0, "CLEG", 1260.0, 1340.0);
        w.AddUnit(0, "CLEG", 1260.0, 1600.0);

        for (int i = 0; i < 7; ++i) {
            w.AddUnit(1, "MAMM", 2750.0 + jit(), 960.0 + i * 125.0 + jit());
        }
        w.AddUnit(1, "EMPR", 2950.0, 1180.0);
        w.AddUnit(1, "EMPR", 2950.0, 1480.0);
        for (int i = 0; i < 8; ++i) {
            w.AddUnit(1, "PANTHER", 2880.0 + jit(), 960.0 + i * 110.0 + jit());
        }
        for (int i = 0; i < 6; ++i) {
            w.AddUnit(1, "SHOCK", 2620.0 + jit(), 1000.0 + i * 135.0 + jit());
        }
        break;
    }
    case 5:
    default: { // R6_CliffElevation_Real: Real MO ElevationIncrement=4 (+2 cells!) + midfield cliff
        w.Cliff = RealCliffWall{ true, 2150.0, 1200.0, 1520.0 };
        spawnMirror("PANTHER", 10, 10, 1100.0, 3200.0, 900.0, 105.0, 120.0, 4, 0);
        spawnMirror("MAMM",     4,  4,  960.0, 3340.0, 980.0, 250.0, 140.0, 4, 0);
        spawnMirror("RIOT",     4,  4, 1220.0, 3080.0, 960.0, 260.0, 100.0, 4, 0);
        break;
    }
    }
}

} // namespace

int GetRealScenarioCount() noexcept {
    return static_cast<int>(sizeof(kRealScenarioNames) / sizeof(kRealScenarioNames[0]));
}

const char* GetRealScenarioName(int index) noexcept {
    if (index < 0 || index >= GetRealScenarioCount()) return "UNKNOWN";
    return kRealScenarioNames[index];
}

ArenaResult RunRealArenaScenario(RulesMoDb& db, int scenarioIdx, BluePolicy policy, uint32_t seed) noexcept {
    g_rworld = RealArenaWorld{};
    g_rworld.Db = &db;
    g_rworld.RngState = (seed != 0u) ? seed : 1337u;
    g_rworld.Ctx.ResetAll();
    g_rworld.Ctx.RangeParams = db.RangeParams();
    db.ApplyToOfflineStub();
    FireControlState::ResetMatch();

    SetupRealScenario(g_rworld, scenarioIdx);

    ArenaResult res{};
    res.ScenarioName = GetRealScenarioName(scenarioIdx);
    res.Policy = policy;
    for (int i = 0; i < g_rworld.UnitCount; ++i) {
        if (g_rworld.Units[i].Team == 0) {
            ++res.BlueInitialCount;
            res.BlueInitialCost += g_rworld.Units[i].Def->Cost;
        } else {
            ++res.RedInitialCount;
            res.RedInitialCost += g_rworld.Units[i].Def->Cost;
        }
    }

    int finalFrame = kRealMaxFrames;
    for (int frame = 0; frame < kRealMaxFrames; ++frame) {
        int blueAlive = 0;
        int redAlive = 0;
        for (int i = 0; i < g_rworld.UnitCount; ++i) {
            RealSimUnit& u = g_rworld.Units[i];
            if (!u.Alive) continue;
            if (u.Team == 0) ++blueAlive;
            else ++redAlive;

            if (u.Rearm > 0) --u.Rearm;
            if (u.Def->MaxAmmo > 0 && u.Ammo < u.Def->MaxAmmo) {
                if (u.ReloadTimer > 0) --u.ReloadTimer;
                if (u.ReloadTimer <= 0) {
                    ++u.Ammo;
                    if (u.Ammo < u.Def->MaxAmmo) {
                        u.ReloadTimer = u.Def->ReloadFrames;
                    }
                }
            }
            if (u.EmpFrames > 0) --u.EmpFrames;
            if (u.DisableWeaponFrames > 0) --u.DisableWeaponFrames;
            if (u.AttachEffectFrames > 0) {
                --u.AttachEffectFrames;
                if (u.AttachEffectFrames == 0) {
                    u.ArmorMult = 1.0;
                    u.FirepowerMult = 1.0;
                    u.SpeedMult = 1.0;
                }
            }
            u.BeingWarped = false;
        }

        if (blueAlive == 0 || redAlive == 0) {
            finalFrame = frame;
            break;
        }

        // Step in-flight bullets
        for (int bi = 0; bi < kRealMaxBullets; ++bi) {
            RealSimBullet& b = g_rworld.Bullets[bi];
            if (!b.Active) continue;
            --b.FramesLeft;
            if (b.FramesLeft <= 0) {
                b.Active = false;
                if (b.Wpn && b.TargetIdx >= 0 && b.TargetIdx < g_rworld.UnitCount) {
                    DetonateRealPayload(g_rworld, b.Team, b.ShooterIdx, b.TargetIdx, *b.Wpn, b.FirepowerMult);
                }
            }
        }

        // Target acquisition every 4 frames
        if ((frame % kRealSolveInterval) == 0) {
            if (policy == BluePolicy::SmartFireV2) {
                for (int i = 0; i < g_rworld.UnitCount; ++i) {
                    RealSimUnit& u = g_rworld.Units[i];
                    if (!u.Alive || u.Team != 0) continue;
                    if (u.TargetIdx >= 0 && (!g_rworld.Units[u.TargetIdx].Alive || g_rworld.Units[u.TargetIdx].Team == 0)) {
                        u.TargetIdx = -1;
                    }
                }
                RunRealSmartFireV2ForBlue(g_rworld, frame);
            } else {
                RunRealVanillaAI(g_rworld, 0);
            }
            RunRealVanillaAI(g_rworld, 1);
        }

        // Attack-Move & Firing execution
        for (int i = 0; i < g_rworld.UnitCount; ++i) {
            RealSimUnit& u = g_rworld.Units[i];
            if (!u.Alive || u.EmpFrames > 0 || u.Def->WeaponCount == 0) continue;

            int moveGoalIdx = u.TargetIdx;
            if (moveGoalIdx < 0 || !g_rworld.Units[moveGoalIdx].Alive || g_rworld.Units[moveGoalIdx].Team == u.Team) {
                u.TargetIdx = -1;
                double bestD = 1e18;
                for (int j = 0; j < g_rworld.UnitCount; ++j) {
                    const RealSimUnit& e = g_rworld.Units[j];
                    if (!e.Alive || e.Team == u.Team) continue;
                    const int wi = PickRealWeaponIndex(u, e);
                    if (wi < 0) continue;
                    const RealWeaponDef& wp = u.Def->Weapons[wi];
                    if (e.Def->IsInAir ? !wp.CanAA : !wp.CanAG) continue;
                    const CachedVerses cv = QueryVersesFull(wp.WarheadId, e.Def->ArmorIdx);
                    if (!cv.Valid || !cv.PassiveAcquire || cv.Verses <= 0.001f) continue;
                    const double d = Dist2D(u.X, u.Y, e.X, e.Y);
                    if (d < bestD) {
                        bestD = d;
                        moveGoalIdx = j;
                    }
                }
            }
            if (moveGoalIdx < 0) continue;

            const RealSimUnit& goal = g_rworld.Units[moveGoalIdx];
            const int wi = (u.TargetIdx >= 0) ? static_cast<int>(u.TargetWpnIdx) : PickRealWeaponIndex(u, goal);
            if (wi < 0 || wi >= u.Def->WeaponCount) continue;
            const RealWeaponDef& wp = u.Def->Weapons[wi];

            const double dist = Dist2D(u.X, u.Y, goal.X, goal.Y);
            const int elevDiff = (!u.Def->IsInAir && !goal.Def->IsInAir && u.CellLevel > goal.CellLevel)
                ? (u.CellLevel - goal.CellLevel) : 0;
            const int elevBonus = (elevDiff > 0 && elevDiff < solver_cfg::kElevLutSize)
                ? (wp.IsArcing ? g_rworld.Ctx.RangeParams.ElevBonusArcing[elevDiff]
                               : g_rworld.Ctx.RangeParams.ElevBonusDirect[elevDiff])
                : 0;
            const double effMax = static_cast<double>(wp.RangeLeptons + elevBonus);
            const bool blocked = wp.SubjectToObstacles && !u.Def->IsInAir && !goal.Def->IsInAir &&
                SegmentHitsCliff(g_rworld.Cliff, u.X, u.Y, goal.X, goal.Y);

            const bool hasAmmo = (u.Def->MaxAmmo <= 0) || (u.Ammo > 0);
            const bool canFireNow =
                (u.TargetIdx >= 0) &&
                hasAmmo &&
                (u.DisableWeaponFrames <= 0) &&
                (goal.Def->IsInAir ? wp.CanAA : wp.CanAG) &&
                (dist <= effMax) &&
                (dist >= static_cast<double>(wp.MinRangeLeptons)) &&
                !blocked;

            if (canFireNow) {
                if (u.Rearm <= 0) {
                    FireRealWeapon(g_rworld, i, u.TargetIdx, static_cast<int8_t>(wi));
                }
            } else if (u.Def->SpeedLeptonsPerFrame > 0.0) {
                double tx = goal.X;
                double ty = goal.Y;
                if (blocked && g_rworld.Cliff.Enabled) {
                    const double midY = 0.5 * (g_rworld.Cliff.YMin + g_rworld.Cliff.YMax);
                    ty = (u.Y < midY) ? (g_rworld.Cliff.YMin - 96.0) : (g_rworld.Cliff.YMax + 96.0);
                    tx = g_rworld.Cliff.X + ((u.Team == 0) ? -64.0 : 64.0);
                }
                const double dx = tx - u.X;
                const double dy = ty - u.Y;
                const double d = std::sqrt(dx * dx + dy * dy);
                if (d > 1.0) {
                    const double step = u.Def->SpeedLeptonsPerFrame * u.SpeedMult;
                    u.X += (dx / d) * std::min(step, d);
                    u.Y += (dy / d) * std::min(step, d);
                }
            }
        }
    }

    res.DurationFrames = finalFrame;
    for (int i = 0; i < g_rworld.UnitCount; ++i) {
        const RealSimUnit& u = g_rworld.Units[i];
        if (!u.Alive) continue;
        if (u.Team == 0) {
            ++res.BlueAliveCount;
            res.BlueRemainingCost += u.Def->Cost;
        } else {
            ++res.RedAliveCount;
            res.RedRemainingCost += u.Def->Cost;
        }
    }
    res.BlueWon = (res.BlueAliveCount > 0 && res.RedAliveCount == 0);
    res.Draw = (res.BlueAliveCount > 0 && res.RedAliveCount > 0) || (res.BlueAliveCount == 0 && res.RedAliveCount == 0);
    res.BlueTotalDmgDealt = g_rworld.BlueTotalDmg;
    res.BlueOverkillDmg = g_rworld.BlueOverkillDmg;
    res.BlueFriendlyFireDmg = g_rworld.BlueFfDmg;
    res.BlueRetargets = g_rworld.BlueRetargets;
    res.BlueCeaseFires = g_rworld.BlueCeaseFires;
    res.BlueLosBlocked = g_rworld.BlueLosBlocked;
    res.BlueLosMemoSkips = g_rworld.BlueLosMemoSkips;
    res.AvgSolveUs = (g_rworld.SolveCycles > 0)
        ? (g_rworld.TotalSolveUs / static_cast<double>(g_rworld.SolveCycles))
        : 0.0;
    return res;
}

void RunAllRealArenaComparisons(RulesMoDb& db, const char* filterName, uint32_t seed) noexcept {
    std::printf("====================================================================\n");
    std::printf(" [LEVEL 2 - REAL MO 3.3.6] 30 FPS Arena (rulesmo.ini.orig 734x249)\n");
    std::printf("====================================================================\n");

    double totalCostDelta = 0.0;
    double totalOverkillBase = 0.0;
    double totalOverkillV2 = 0.0;
    double totalDmgBase = 0.0;
    double totalDmgV2 = 0.0;
    double totalFfBase = 0.0;
    double totalFfV2 = 0.0;
    int scenariosRun = 0;
    int baseWins = 0;
    int v2Wins = 0;

    for (int si = 0; si < GetRealScenarioCount(); ++si) {
        const char* name = GetRealScenarioName(si);
        if (filterName && filterName[0] != '\0' && std::strstr(name, filterName) == nullptr) {
            continue;
        }
        ++scenariosRun;

        const ArenaResult base = RunRealArenaScenario(db, si, BluePolicy::VanillaNearest, seed);
        const ArenaResult v2   = RunRealArenaScenario(db, si, BluePolicy::SmartFireV2, seed);

        if (base.BlueWon) ++baseWins;
        if (v2.BlueWon) ++v2Wins;

        const double baseNetWorth = base.BlueRemainingCost - base.RedRemainingCost;
        const double v2NetWorth   = v2.BlueRemainingCost - v2.RedRemainingCost;
        const double worthGain    = v2NetWorth - baseNetWorth;
        totalCostDelta += worthGain;

        const double baseOkPct = (base.BlueTotalDmgDealt > 1.0)
            ? (100.0 * base.BlueOverkillDmg / base.BlueTotalDmgDealt) : 0.0;
        const double v2OkPct = (v2.BlueTotalDmgDealt > 1.0)
            ? (100.0 * v2.BlueOverkillDmg / v2.BlueTotalDmgDealt) : 0.0;
        totalOverkillBase += base.BlueOverkillDmg;
        totalOverkillV2   += v2.BlueOverkillDmg;
        totalDmgBase      += base.BlueTotalDmgDealt;
        totalDmgV2        += v2.BlueTotalDmgDealt;
        totalFfBase       += base.BlueFriendlyFireDmg;
        totalFfV2         += v2.BlueFriendlyFireDmg;

        auto outcomeStr = [](const ArenaResult& r) {
            if (r.BlueWon) return "WIN ";
            if (r.Draw)    return "DRAW";
            return "LOSS";
        };

        std::printf("\nScenario: %s (Blue %d/$%.0f vs Red %d/$%.0f, seed=%u)\n",
                    name, base.BlueInitialCount, base.BlueInitialCost,
                    base.RedInitialCount, base.RedInitialCost, seed);
        std::printf("  %-14s | %-4s | Time | BlueAlive   | RedAlive    | NetCostDelta | Overkill%% | FF_Dmg | Retgt | SolveUs\n",
                    "Policy", "Res");
        std::printf("  ---------------+------+------+-------------+-------------+--------------+-----------+--------+-------+--------\n");
        std::printf("  %-14s | %s | %3ds | %2d/$%7.0f | %2d/$%7.0f | %+11.0f |   %5.1f%%  | %6.0f | %5llu |   N/A\n",
                    "VanillaNearest", outcomeStr(base), base.DurationFrames / 30,
                    base.BlueAliveCount, base.BlueRemainingCost,
                    base.RedAliveCount, base.RedRemainingCost,
                    baseNetWorth, baseOkPct, base.BlueFriendlyFireDmg,
                    static_cast<unsigned long long>(base.BlueRetargets));
        std::printf("  %-14s | %s | %3ds | %2d/$%7.0f | %2d/$%7.0f | %+11.0f |   %5.1f%%  | %6.0f | %5llu | %6.1f\n",
                    "SmartFire_V2", outcomeStr(v2), v2.DurationFrames / 30,
                    v2.BlueAliveCount, v2.BlueRemainingCost,
                    v2.RedAliveCount, v2.RedRemainingCost,
                    v2NetWorth, v2OkPct, v2.BlueFriendlyFireDmg,
                    static_cast<unsigned long long>(v2.BlueRetargets),
                    v2.AvgSolveUs);
        std::printf("  => Delta vs Vanilla: NetEconomy %+.0f | Overkill %+.1f%% | FF %+.0f | Cease=%llu LosSkips=%llu\n",
                    worthGain, (v2OkPct - baseOkPct),
                    (v2.BlueFriendlyFireDmg - base.BlueFriendlyFireDmg),
                    static_cast<unsigned long long>(v2.BlueCeaseFires),
                    static_cast<unsigned long long>(v2.BlueLosMemoSkips));
    }

    if (scenariosRun > 0) {
        const double avgOkBase = (totalDmgBase > 1.0) ? (100.0 * totalOverkillBase / totalDmgBase) : 0.0;
        const double avgOkV2   = (totalDmgV2 > 1.0) ? (100.0 * totalOverkillV2 / totalDmgV2) : 0.0;
        std::printf("\n====================================================================\n");
        std::printf(" [REAL MO 3.3.6 SUMMARY] Scenarios=%d | Wins: Vanilla %d/%d vs SmartFireV2 %d/%d\n",
                    scenariosRun, baseWins, scenariosRun, v2Wins, scenariosRun);
        std::printf("   Total Net Economy Gain : %+.0f credits\n", totalCostDelta);
        std::printf("   Aggregate Overkill Rate: Vanilla %.1f%% -> SmartFireV2 %.1f%% (%+.1f%%)\n",
                    avgOkBase, avgOkV2, avgOkV2 - avgOkBase);
        std::printf("   Total Friendly Fire Dmg: Vanilla %.0f -> SmartFireV2 %.0f (%+.0f)\n",
                    totalFfBase, totalFfV2, totalFfV2 - totalFfBase);
        std::printf("====================================================================\n");
    }
}

} // namespace sfc::sim
