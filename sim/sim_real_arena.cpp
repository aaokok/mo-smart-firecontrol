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
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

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
    int                BurstIndex = 0;
    int8_t             BurstWpnIdx = 0;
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
    double               ShotDamage = 0.0;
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
    int              ControlledTeam = 0; // 0 = Blue, 1 = Red

    // Telemetry for ControlledTeam
    double   OwnTotalDmg = 0.0;
    double   OwnOverkillDmg = 0.0;
    double   OwnFfDmg = 0.0;
    uint64_t OwnRetargets = 0;
    uint64_t OwnCeaseFires = 0;
    uint64_t OwnLosChecks = 0;
    uint64_t OwnLosBlocked = 0;
    uint64_t OwnLosMemoSkips = 0;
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

// Mirrors Ares 3.0 What_Weapon_Should_I_Use + Hooks.Ammo.cpp:119 (NoAmmoWeapon)
int PickRealWeaponIndex(const RealSimUnit& shooter, const RealSimUnit& target) noexcept {
    const RealUnitDef& sd = *shooter.Def;
    const RealUnitDef& td = *target.Def;
    if (sd.WeaponCount == 0) return -1;

    // Ares 3.0 TechnoClass_SelectWeapon_NoAmmoWeapon: unconditional fallback when Ammo <= NoAmmoAmount
    if (sd.MaxAmmo > 0 && sd.NoAmmoWeapon >= 0 && sd.NoAmmoWeapon < sd.WeaponCount &&
        shooter.Ammo <= sd.NoAmmoAmount) {
        return sd.NoAmmoWeapon;
    }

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

    if (attackerTeam == w.ControlledTeam) {
        if (v.Team == w.ControlledTeam) {
            w.OwnFfDmg += (effDmg < v.Hp) ? effDmg : v.Hp;
        } else {
            w.OwnTotalDmg += effDmg;
            if (effDmg > v.Hp) {
                w.OwnOverkillDmg += (effDmg - v.Hp);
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
    double shotDmg) noexcept {
    const double cx = w.Units[centerIdx].X;
    const double cy = w.Units[centerIdx].Y;
    const bool centerAir = w.Units[centerIdx].Def->IsInAir;
    const double dmg = std::max(0.0, shotDmg);

    // Direct hit: honor Warhead AffectsAllies / AffectsEnemies and shooter DamageSelf
    if (w.Units[centerIdx].Alive) {
        const bool isAlly = (w.Units[centerIdx].Team == attackerTeam);
        const bool skipSelf = (centerIdx == shooterIdx && !w.Units[centerIdx].Def->DamageSelf);
        if ((!isAlly && wp.AffectsEnemies) || (isAlly && wp.AffectsAllies && !skipSelf)) {
            ApplyRealDamage(w, attackerTeam, centerIdx, wp.WarheadId, dmg, &wp);
        }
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
            const bool isAlly = (w.Units[i].Team == attackerTeam);
            const bool skipSelf = (i == shooterIdx && !w.Units[i].Def->DamageSelf);
            if (i == centerIdx) {
                // Still apply radiation to center ground target
                if (wp.RadLevel > 0 && radWhId > 0u && !centerAir && !skipSelf) {
                    const double radDmg = static_cast<double>(wp.RadLevel) * radFactor * 3.0;
                    ApplyRealDamage(w, attackerTeam, i, radWhId, radDmg, nullptr);
                }
                continue;
            }
            const double d = Dist2D(cx, cy, w.Units[i].X, w.Units[i].Y);
            if (d > static_cast<double>(splashR)) continue;
            const double falloff = std::max(0.05, 1.0 - falloffSpan * (d * invR));

            if (wp.SplashRadiusLeptons >= 32 && d <= static_cast<double>(wp.SplashRadiusLeptons)) {
                if ((!isAlly && wp.AffectsEnemies) || (isAlly && wp.AffectsAllies && !skipSelf)) {
                    ApplyRealDamage(w, attackerTeam, i, wp.WarheadId, dmg * falloff, &wp);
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

    if (s.BurstWpnIdx != wpnIdx) {
        s.BurstIndex = 0;
        s.BurstWpnIdx = wpnIdx;
    }

    auto consumeAmmo = [&]() {
        const bool isFreeNoAmmoFallback = (sd.NoAmmoWeapon >= 0 && wpnIdx == sd.NoAmmoWeapon);
        if (!isFreeNoAmmoFallback && sd.MaxAmmo > 0 && s.Ammo > 0) {
            --s.Ammo;
            if (s.ReloadTimer <= 0 && sd.ReloadFrames > 0) {
                s.ReloadTimer = sd.ReloadFrames;
            }
        }
    };

    if (wp.IsSuicide || sd.IsSuicide) {
        s.BurstIndex = 0;
        s.Rearm = std::max(1, wp.ROF);
        consumeAmmo();
        DetonateRealPayload(w, s.Team, shooterIdx, targetIdx, wp, wp.Damage);
        KillRealUnit(w, shooterIdx);
        return;
    }

    if (wp.IsMindControl) {
        s.BurstIndex = 0;
        s.Rearm = std::max(1, wp.ROF);
        consumeAmmo();
        const bool canCap = t.Def->IsMindControllable && t.MasterUnitIdx < 0 && t.Team != s.Team;
        const bool hasSlot = sd.InfiniteMindControl || (s.ControlledCount < sd.MaxControlNodes);
        if (canCap && hasSlot) {
            t.Team = s.Team;
            t.MasterUnitIdx = shooterIdx;
            t.TargetIdx = -1;
            t.BurstIndex = 0;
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
        s.BurstIndex = 0;
        s.Rearm = std::max(1, wp.ROF);
        consumeAmmo();
        if (t.Def->IsWarpable) {
            const CachedVerses cv = QueryVersesFull(wp.WarheadId, t.Def->ArmorIdx);
            const double v = (cv.Valid && cv.Verses > 0.0f) ? static_cast<double>(cv.Verses) : 0.0;
            const int step = std::max(15, static_cast<int>(wp.Damage * v * 45.0));
            t.BeingWarped = true;
            t.WarpRemaining -= step;
            if (t.WarpRemaining <= 0) {
                KillRealUnit(w, targetIdx);
            }
        }
        return;
    }

    // Per-shot Burst scheduling (matches YR BurstDelay0..3 + ROF after final burst shot)
    const int shotNum = s.BurstIndex;
    const bool moreInBurst = (wp.Burst > 1) && (shotNum + 1 < wp.Burst);
    if (moreInBurst) {
        const int dIdx = (shotNum < 4) ? shotNum : 3;
        s.Rearm = std::max(1, wp.BurstDelays[dIdx]);
        ++s.BurstIndex;
    } else {
        s.BurstIndex = 0;
        s.Rearm = std::max(1, wp.ROF);
        consumeAmmo();
    }

    const double shotDmg = std::max(0.0, wp.Damage * s.FirepowerMult);
    if (wp.ProjectileSpeed <= 0) {
        DetonateRealPayload(w, s.Team, shooterIdx, targetIdx, wp, shotDmg);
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
                b.ShotDamage = shotDmg;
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
        if (bestIdx != u.TargetIdx && team == w.ControlledTeam && bestIdx >= 0) {
            ++w.OwnRetargets;
        }
        if (bestIdx != u.TargetIdx) {
            u.BurstIndex = 0;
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

    // Mirrors YR TechnoClass::CanFire (techno.cpp:3069):
    // Checks ILLEGAL/EMP/AMMO/REARM *before* In_Range & cliff LOS raycast!
    // This genuinely exercises solver_pipeline.h's IsCloseEnough() REARM-piercing branch.
    FireError GetFireError(const FriendSnap& f, const EnemySnap& e, int nativeSlot) const noexcept {
        const RealSimUnit& su = W->Units[FindUnitFromFriend(f)];
        const RealSimUnit& eu = W->Units[FindUnitFromEnemy(e)];
        if (nativeSlot < 0 || nativeSlot >= su.Def->WeaponCount) return FireError::ILLEGAL;
        if (su.EmpFrames > 0 || su.DisableWeaponFrames > 0) return FireError::CANT;
        const RealWeaponDef& wp = su.Def->Weapons[nativeSlot];
        if (eu.Def->IsInAir ? !wp.CanAA : !wp.CanAG) return FireError::ILLEGAL;
        const bool isNoAmmoFallback = (su.Def->NoAmmoWeapon >= 0 && nativeSlot == su.Def->NoAmmoWeapon);
        if (!isNoAmmoFallback && su.Def->MaxAmmo > 0 && su.Ammo <= 0) return FireError::AMMO;
        if (su.Rearm > 0) return FireError::REARM;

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
        const int8_t nativeSlot = (weaponIdx >= 0 && weaponIdx < f.WeaponCount) ? f.Weapons[weaponIdx].SlotIdx : 0;
        if (W->Units[uIdx].TargetIdx != EnemyToUnit[enemyIdx] || W->Units[uIdx].TargetWpnIdx != nativeSlot) {
            W->Units[uIdx].BurstIndex = 0;
        }
        W->Units[uIdx].TargetIdx = EnemyToUnit[enemyIdx];
        W->Units[uIdx].TargetWpnIdx = nativeSlot;
        return true;
    }

    void CeaseFire(const FriendSnap& f) const noexcept {
        const int uIdx = FindUnitFromFriend(f);
        W->Units[uIdx].TargetIdx = -1;
        W->Units[uIdx].BurstIndex = 0;
    }
};

void RunRealSmartFireV2ForTeam(RealArenaWorld& w, int team, int frame) noexcept {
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
        if (u.Team == team) {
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
            e.IsHostage = (u.OriginalTeam == team && u.MasterUnitIdx >= 0);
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

    // Step 0b: In-flight bullet ledger (exact per-shot damage in flight)
    for (int bi = 0; bi < kRealMaxBullets; ++bi) {
        const RealSimBullet& b = w.Bullets[bi];
        if (!b.Active || !b.Wpn || b.TargetIdx < 0 || b.TargetIdx >= w.UnitCount) continue;
        const int eIdx = unitToEnemyIdx[b.TargetIdx];
        if (eIdx < 0) continue;
        const CachedVerses cv = QueryVersesFull(b.Wpn->WarheadId, ctx.Enemies[eIdx].ArmorIdx);
        if (cv.Valid && cv.Verses > 0.0f) {
            double inc = b.ShotDamage * static_cast<double>(cv.Verses);
            if (b.Wpn->IsInaccurate) {
                const EnemySnap& tgtE = ctx.Enemies[eIdx];
                inc *= ComputeInaccurateHitFactor(
                    b.Wpn->SplashRadiusLeptons, b.Wpn->PercentAtMax,
                    tgtE.BuildingRangeBonusLeptons, tgtE.IsBuilding,
                    b.Wpn->FlakScatter, ctx.RangeParams.BallisticScatterLeptons);
            }
            ctx.Enemies[eIdx].IncomingRawDmg += inc;
        }
    }

    // Step 1: Production pure-data semantic preprocessing
    RunEnemySemanticPreprocess(ctx);

    // Step 2: Build controlled team shooters
    for (int i = 0; i < w.UnitCount; ++i) {
        const RealSimUnit& u = w.Units[i];
        if (!u.Alive || u.Team != team || u.Def->WeaponCount == 0) continue;
        if (u.Def->IsSuicide || u.EmpFrames > 0 || u.DisableWeaponFrames > 0) continue;

        const RealUnitDef& d = *u.Def;
        const bool isEmptyWithFallback =
            (d.MaxAmmo > 0 && u.Ammo <= d.NoAmmoAmount && d.NoAmmoWeapon >= 0 && d.NoAmmoWeapon < d.WeaponCount);
        if (d.MaxAmmo > 0 && u.Ammo <= 0 && !isEmptyWithFallback) continue;
        // Fixed-slot MC unit (YURI) already holding max nodes is skipped by Step 2
        if (d.Channel == ChannelBits::MindControl &&
            !d.InfiniteMindControl && u.ControlledCount >= d.MaxControlNodes) {
            continue;
        }

        const bool isLoadedControlDirectHybrid =
            (d.MaxAmmo > 0 && u.Ammo > d.NoAmmoAmount &&
             d.WeaponCount >= 2u &&
             d.SlotChannel[0] == ChannelBits::Control &&
             d.SlotChannel[1] == ChannelBits::Direct);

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

        auto pushWeaponSlot = [&](uint8_t nativeSlot) {
            if (f.WeaponCount >= 2u || nativeSlot >= d.WeaponCount) return;
            ResolvedWeapon rw = BuildResolvedWeaponFromReal(d.Weapons[nativeSlot], static_cast<int8_t>(nativeSlot));
            rw.BaseVolleyDmg *= u.FirepowerMult;
            f.Weapons[f.WeaponCount++] = rw;
            if (rw.EffMaxRange > f.MaxQueryRadius) {
                f.MaxQueryRadius = rw.EffMaxRange;
            }
            if (rw.BaseVolleyDmg > f.PeakShotDmg) {
                f.PeakShotDmg = rw.BaseVolleyDmg;
            }
            if (rw.IsAoe) f.HasAoeWeapon = true;
            if (rw.SubjectToObstacles) f.NeedsObstacleFallback = true;
            f.ProfileControlMask |= rw.ControlMask;
        };

        if (isEmptyWithFallback) {
            const uint8_t fbSlot = static_cast<uint8_t>(d.NoAmmoWeapon);
            const uint8_t fbCh = (d.SlotChannel[fbSlot] != ChannelBits::None) ? d.SlotChannel[fbSlot] : ChannelBits::Direct;
            f.ActiveChannel = fbCh;
            pushWeaponSlot(fbSlot);
        } else if (isLoadedControlDirectHybrid) {
            f.ActiveChannel = ChannelBits::Control;
            pushWeaponSlot(0u);
        } else {
            for (uint8_t wi = 0; wi < d.WeaponCount; ++wi) {
                pushWeaponSlot(wi);
            }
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
    w.OwnRetargets += static_cast<uint64_t>(tel.Retargets);
    w.OwnCeaseFires += static_cast<uint64_t>(tel.CeaseFires);
    w.OwnLosChecks += static_cast<uint64_t>(tel.LosChecks);
    w.OwnLosBlocked += static_cast<uint64_t>(tel.LosBlocked);
    w.OwnLosMemoSkips += static_cast<uint64_t>(tel.LosMemoSkips);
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
    "R6_CliffElevation_Real",
    "R7_NoAmmo_Hybrid_Real"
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
    case 5: { // R6_CliffElevation_Real: Real MO ElevationIncrement=4 (+2 cells!) + midfield cliff
        w.Cliff = RealCliffWall{ true, 2150.0, 1200.0, 1520.0 };
        spawnMirror("PANTHER", 10, 10, 1100.0, 3200.0, 900.0, 105.0, 120.0, 4, 0);
        spawnMirror("MAMM",     4,  4,  960.0, 3340.0, 980.0, 250.0, 140.0, 4, 0);
        spawnMirror("RIOT",     4,  4, 1220.0, 3080.0, 960.0, 260.0, 100.0, 4, 0);
        break;
    }
    case 6:
    default: { // R7_NoAmmo_Hybrid_Real: SEITAAD + CBRIS + COMA + ABRM + BANE_N + MAMM + E2
        spawnMirror("E2",      12, 6, 1620.0, 2780.0,  940.0, 110.0,  85.0);
        spawnMirror("ABRM",     6, 6, 1440.0, 2960.0,  940.0, 120.0, 120.0);
        spawnMirror("MAMM",     4, 4, 1300.0, 3100.0, 1000.0, 165.0, 140.0);
        spawnMirror("COMA",     4, 4, 1180.0, 3220.0, 1020.0, 160.0, 120.0);
        spawnMirror("SEITAAD",  4, 4, 1040.0, 3360.0, 1000.0, 170.0, 120.0);
        spawnMirror("CBRIS",    4, 4, 1100.0, 3300.0, 1060.0, 150.0, 120.0);
        spawnMirror("BANE_N",   4, 4, 1220.0, 3180.0, 1040.0, 155.0, 120.0);
        break;
    }
    }
}

FILE* OpenUtf8FileForWrite(const char* path) noexcept {
    if (!path || !path[0]) return nullptr;
#ifdef _WIN32
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, nullptr, 0);
    if (wlen > 0) {
        std::vector<wchar_t> wbuf(static_cast<size_t>(wlen));
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wbuf.data(), wlen);
        FILE* f = _wfopen(wbuf.data(), L"wb");
        if (f) return f;
    }
#endif
    return std::fopen(path, "wb");
}

void WriteCsvRow(FILE* f, const ArenaResult& r) noexcept {
    if (!f) return;
    const double netEcon = r.BlueRemainingCost - r.RedRemainingCost;
    const double okPct = (r.BlueTotalDmgDealt > 1.0)
        ? (100.0 * r.BlueOverkillDmg / r.BlueTotalDmgDealt) : 0.0;
    const char* outcome = r.BlueWon ? "WIN" : (r.Draw ? "DRAW" : "LOSS");
    const char* pol = (r.Policy == BluePolicy::SmartFireV2) ? "SmartFireV2" : "VanillaNearest";
    const char* side = (r.ControlledTeam == 0) ? "Blue" : "Red";
    std::fprintf(f, "%s,%u,%s,%s,%s,%d,%.0f,%.0f,%.0f,%.0f,%.0f,%.2f,%.1f,%llu,%llu,%llu,%llu,%llu,%.2f\n",
                 r.ScenarioName, r.Seed, side, pol, outcome, r.DurationFrames,
                 r.BlueInitialCost, r.RedInitialCost,
                 r.BlueRemainingCost, r.RedRemainingCost,
                 netEcon, okPct, r.BlueFriendlyFireDmg,
                 static_cast<unsigned long long>(r.BlueRetargets),
                 static_cast<unsigned long long>(r.BlueCeaseFires),
                 static_cast<unsigned long long>(r.BlueLosChecks),
                 static_cast<unsigned long long>(r.BlueLosBlocked),
                 static_cast<unsigned long long>(r.BlueLosMemoSkips),
                 r.AvgSolveUs);
}

} // namespace

int GetRealScenarioCount() noexcept {
    return static_cast<int>(sizeof(kRealScenarioNames) / sizeof(kRealScenarioNames[0]));
}

const char* GetRealScenarioName(int index) noexcept {
    if (index < 0 || index >= GetRealScenarioCount()) return "UNKNOWN";
    return kRealScenarioNames[index];
}

ArenaResult RunRealArenaScenario(
    RulesMoDb& db,
    int scenarioIdx,
    BluePolicy policy,
    uint32_t seed,
    int controlledTeam) noexcept {
    const int ownTeam = (controlledTeam == 1) ? 1 : 0;
    const int oppTeam = 1 - ownTeam;

    g_rworld = RealArenaWorld{};
    g_rworld.Db = &db;
    g_rworld.RngState = (seed != 0u) ? seed : 1337u;
    g_rworld.ControlledTeam = ownTeam;
    g_rworld.Ctx.ResetAll();
    g_rworld.Ctx.RangeParams = db.RangeParams();
    db.ApplyToOfflineStub();
    FireControlState::ResetMatch();

    SetupRealScenario(g_rworld, scenarioIdx);

    ArenaResult res{};
    res.ScenarioName = GetRealScenarioName(scenarioIdx);
    res.Policy = policy;
    res.Seed = (seed != 0u) ? seed : 1337u;
    res.ControlledTeam = ownTeam;
    for (int i = 0; i < g_rworld.UnitCount; ++i) {
        if (g_rworld.Units[i].Team == ownTeam) {
            ++res.BlueInitialCount;
            res.BlueInitialCost += g_rworld.Units[i].Def->Cost;
        } else {
            ++res.RedInitialCount;
            res.RedInitialCost += g_rworld.Units[i].Def->Cost;
        }
    }

    int finalFrame = kRealMaxFrames;
    for (int frame = 0; frame < kRealMaxFrames; ++frame) {
        int ownAlive = 0;
        int oppAlive = 0;
        for (int i = 0; i < g_rworld.UnitCount; ++i) {
            RealSimUnit& u = g_rworld.Units[i];
            if (!u.Alive) continue;
            if (u.Team == ownTeam) ++ownAlive;
            else ++oppAlive;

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

        if (ownAlive == 0 || oppAlive == 0) {
            finalFrame = frame;
            break;
        }

        // Step in-flight bullets (exact per-shot damage)
        for (int bi = 0; bi < kRealMaxBullets; ++bi) {
            RealSimBullet& b = g_rworld.Bullets[bi];
            if (!b.Active) continue;
            --b.FramesLeft;
            if (b.FramesLeft <= 0) {
                b.Active = false;
                if (b.Wpn && b.TargetIdx >= 0 && b.TargetIdx < g_rworld.UnitCount) {
                    DetonateRealPayload(g_rworld, b.Team, b.ShooterIdx, b.TargetIdx, *b.Wpn, b.ShotDamage);
                }
            }
        }

        // Target acquisition every 4 frames
        if ((frame % kRealSolveInterval) == 0) {
            if (policy == BluePolicy::SmartFireV2) {
                for (int i = 0; i < g_rworld.UnitCount; ++i) {
                    RealSimUnit& u = g_rworld.Units[i];
                    if (!u.Alive || u.Team != ownTeam) continue;
                    if (u.TargetIdx >= 0 && (!g_rworld.Units[u.TargetIdx].Alive || g_rworld.Units[u.TargetIdx].Team == ownTeam)) {
                        u.TargetIdx = -1;
                        u.BurstIndex = 0;
                    }
                }
                RunRealSmartFireV2ForTeam(g_rworld, ownTeam, frame);
            } else {
                RunRealVanillaAI(g_rworld, ownTeam);
            }
            RunRealVanillaAI(g_rworld, oppTeam);
        }

        // Attack-Move & Firing execution
        for (int i = 0; i < g_rworld.UnitCount; ++i) {
            RealSimUnit& u = g_rworld.Units[i];
            if (!u.Alive || u.EmpFrames > 0 || u.Def->WeaponCount == 0) continue;

            int moveGoalIdx = u.TargetIdx;
            if (moveGoalIdx < 0 || !g_rworld.Units[moveGoalIdx].Alive || g_rworld.Units[moveGoalIdx].Team == u.Team) {
                u.TargetIdx = -1;
                u.BurstIndex = 0;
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
            const int wi = PickRealWeaponIndex(u, goal);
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

            const bool isNoAmmoFallback = (u.Def->NoAmmoWeapon >= 0 && wi == u.Def->NoAmmoWeapon);
            const bool hasAmmo = isNoAmmoFallback || (u.Def->MaxAmmo <= 0) || (u.Ammo > 0);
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
        if (u.Team == ownTeam) {
            ++res.BlueAliveCount;
            res.BlueRemainingCost += u.Def->Cost;
        } else {
            ++res.RedAliveCount;
            res.RedRemainingCost += u.Def->Cost;
        }
    }
    res.BlueWon = (res.BlueAliveCount > 0 && res.RedAliveCount == 0);
    res.Draw = (res.BlueAliveCount > 0 && res.RedAliveCount > 0) || (res.BlueAliveCount == 0 && res.RedAliveCount == 0);
    res.BlueTotalDmgDealt = g_rworld.OwnTotalDmg;
    res.BlueOverkillDmg = g_rworld.OwnOverkillDmg;
    res.BlueFriendlyFireDmg = g_rworld.OwnFfDmg;
    res.BlueRetargets = g_rworld.OwnRetargets;
    res.BlueCeaseFires = g_rworld.OwnCeaseFires;
    res.BlueLosChecks = g_rworld.OwnLosChecks;
    res.BlueLosBlocked = g_rworld.OwnLosBlocked;
    res.BlueLosMemoSkips = g_rworld.OwnLosMemoSkips;
    res.AvgSolveUs = (g_rworld.SolveCycles > 0)
        ? (g_rworld.TotalSolveUs / static_cast<double>(g_rworld.SolveCycles))
        : 0.0;
    return res;
}

bool RunAllRealArenaComparisons(RulesMoDb& db, const RealArenaRunConfig& cfg) noexcept {
    const int seedCount = std::max(1, cfg.SeedCount);
    const int sideCount = cfg.SwapSides ? 2 : 1;

    FILE* csvFile = nullptr;
    if (cfg.CsvOutputPath && cfg.CsvOutputPath[0] != '\0') {
        csvFile = OpenUtf8FileForWrite(cfg.CsvOutputPath);
        if (csvFile) {
            std::fprintf(csvFile,
                "scenario,seed,side,policy,outcome,duration_frames,own_init_cost,opp_init_cost,"
                "own_rem_cost,opp_rem_cost,net_econ,overkill_pct,ff_dmg,retargets,cease_fires,"
                "los_checks,los_blocked,los_memo_skips,avg_solve_us\n");
        } else {
            std::printf("[ERROR] Could not open CSV output path '%s'\n", cfg.CsvOutputPath);
            return false;
        }
    }

    std::printf("========================================================================\n");
    std::printf(" [LEVEL 2 - REAL MO 3.3.6] 30 FPS Paired Arena (seeds=%d, sideSwap=%s)\n",
                seedCount, cfg.SwapSides ? "ON" : "OFF");
    std::printf("   NOTE: Paired against offline VanillaNearest baseline; use for trend\n");
    std::printf("         & structural defect detection, verify finalists in live game.\n");
    std::printf("========================================================================\n");

    double grandEconGain = 0.0;
    double grandOkBase = 0.0, grandOkV2 = 0.0;
    double grandDmgBase = 0.0, grandDmgV2 = 0.0;
    double grandFfBase = 0.0, grandFfV2 = 0.0;
    int grandRuns = 0;
    int grandBaseWins = 0;
    int grandV2Wins = 0;
    int grandGainPositive = 0;
    int scenariosRun = 0;

    for (int si = 0; si < GetRealScenarioCount(); ++si) {
        const char* name = GetRealScenarioName(si);
        if (cfg.FilterName && cfg.FilterName[0] != '\0' && std::strstr(name, cfg.FilterName) == nullptr) {
            continue;
        }
        ++scenariosRun;

        int scRuns = 0;
        int scBaseWins = 0, scV2Wins = 0;
        int scBlueBaseWins = 0, scBlueV2Wins = 0;
        int scRedBaseWins = 0, scRedV2Wins = 0;
        int scGainPositive = 0;
        double scBaseNet = 0.0, scV2Net = 0.0;
        double scBlueGain = 0.0, scRedGain = 0.0;
        double scOkBase = 0.0, scOkV2 = 0.0;
        double scDmgBase = 0.0, scDmgV2 = 0.0;
        double scFfBase = 0.0, scFfV2 = 0.0;
        uint64_t scRetBase = 0, scRetV2 = 0;
        uint64_t scCeaseV2 = 0, scLosChkV2 = 0, scLosBlkV2 = 0, scLosSkipV2 = 0;
        double scSolveUsSum = 0.0;
        double initBlueCost = 0.0, initRedCost = 0.0;
        int initBlueCnt = 0, initRedCnt = 0;

        for (int k = 0; k < seedCount; ++k) {
            const uint32_t seed = cfg.BaseSeed + static_cast<uint32_t>(k) * 7919u;
            for (int side = 0; side < sideCount; ++side) {
                const ArenaResult base = RunRealArenaScenario(db, si, BluePolicy::VanillaNearest, seed, side);
                const ArenaResult v2   = RunRealArenaScenario(db, si, BluePolicy::SmartFireV2, seed, side);
                WriteCsvRow(csvFile, base);
                WriteCsvRow(csvFile, v2);

                if (k == 0 && side == 0) {
                    initBlueCnt = base.BlueInitialCount;
                    initBlueCost = base.BlueInitialCost;
                    initRedCnt = base.RedInitialCount;
                    initRedCost = base.RedInitialCost;
                }

                ++scRuns;
                ++grandRuns;
                if (base.BlueWon) ++scBaseWins;
                if (v2.BlueWon)   ++scV2Wins;
                if (side == 0) {
                    if (base.BlueWon) ++scBlueBaseWins;
                    if (v2.BlueWon)   ++scBlueV2Wins;
                } else {
                    if (base.BlueWon) ++scRedBaseWins;
                    if (v2.BlueWon)   ++scRedV2Wins;
                }

                const double bNet = base.BlueRemainingCost - base.RedRemainingCost;
                const double vNet = v2.BlueRemainingCost - v2.RedRemainingCost;
                const double gain = vNet - bNet;
                scBaseNet += bNet;
                scV2Net   += vNet;
                if (side == 0) scBlueGain += gain;
                else           scRedGain  += gain;
                if (gain > 0.0) {
                    ++scGainPositive;
                    ++grandGainPositive;
                }

                scOkBase  += base.BlueOverkillDmg;
                scOkV2    += v2.BlueOverkillDmg;
                scDmgBase += base.BlueTotalDmgDealt;
                scDmgV2   += v2.BlueTotalDmgDealt;
                scFfBase  += base.BlueFriendlyFireDmg;
                scFfV2    += v2.BlueFriendlyFireDmg;
                scRetBase += base.BlueRetargets;
                scRetV2   += v2.BlueRetargets;
                scCeaseV2 += v2.BlueCeaseFires;
                scLosChkV2 += v2.BlueLosChecks;
                scLosBlkV2 += v2.BlueLosBlocked;
                scLosSkipV2 += v2.BlueLosMemoSkips;
                scSolveUsSum += v2.AvgSolveUs;
            }
        }

        grandBaseWins += scBaseWins;
        grandV2Wins   += scV2Wins;
        grandEconGain += (scV2Net - scBaseNet);
        grandOkBase   += scOkBase;
        grandOkV2     += scOkV2;
        grandDmgBase  += scDmgBase;
        grandDmgV2    += scDmgV2;
        grandFfBase   += scFfBase;
        grandFfV2     += scFfV2;

        const double invRuns = 1.0 / static_cast<double>(scRuns);
        const double avgBaseNet = scBaseNet * invRuns;
        const double avgV2Net   = scV2Net * invRuns;
        const double avgGain    = avgV2Net - avgBaseNet;
        const double baseOkPct  = (scDmgBase > 1.0) ? (100.0 * scOkBase / scDmgBase) : 0.0;
        const double v2OkPct    = (scDmgV2 > 1.0)   ? (100.0 * scOkV2 / scDmgV2)     : 0.0;

        std::printf("\nScenario: %s (Blue %d/$%.0f vs Red %d/$%.0f | %d paired runs)\n",
                    name, initBlueCnt, initBlueCost, initRedCnt, initRedCost, scRuns);
        std::printf("  %-14s | WinRate     | AvgNetEcon | Overkill%% | AvgFF  | AvgRetgt | AvgSolveUs\n",
                    "Policy");
        std::printf("  ---------------+-------------+------------+-----------+--------+----------+-----------\n");
        std::printf("  %-14s | %2d/%-2d (%3.0f%%) | %+10.0f |   %5.1f%%  | %6.0f |   %6.1f |     N/A\n",
                    "VanillaNearest", scBaseWins, scRuns, 100.0 * scBaseWins * invRuns,
                    avgBaseNet, baseOkPct, scFfBase * invRuns, scRetBase * invRuns);
        std::printf("  %-14s | %2d/%-2d (%3.0f%%) | %+10.0f |   %5.1f%%  | %6.0f |   %6.1f |  %6.1f us\n",
                    "SmartFire_V2", scV2Wins, scRuns, 100.0 * scV2Wins * invRuns,
                    avgV2Net, v2OkPct, scFfV2 * invRuns, scRetV2 * invRuns, scSolveUsSum * invRuns);
        std::printf("  => Delta: AvgEcon %+.0f (V2 better %d/%d) | Overkill %+.1f%% | AvgFF %+.0f | Cease=%.1f LOS(chk=%.0f blk=%.1f skip=%.1f)\n",
                    avgGain, scGainPositive, scRuns, (v2OkPct - baseOkPct),
                    (scFfV2 - scFfBase) * invRuns,
                    scCeaseV2 * invRuns, scLosChkV2 * invRuns, scLosBlkV2 * invRuns, scLosSkipV2 * invRuns);
        if (cfg.SwapSides) {
            const double invSeeds = 1.0 / static_cast<double>(seedCount);
            std::printf("     Sides: Blue-as-V2 Win %d/%d->%d/%d (AvgGain %+.0f) | Red-as-V2 Win %d/%d->%d/%d (AvgGain %+.0f)\n",
                        scBlueBaseWins, seedCount, scBlueV2Wins, seedCount, scBlueGain * invSeeds,
                        scRedBaseWins, seedCount, scRedV2Wins, seedCount, scRedGain * invSeeds);
        }
    }

    if (csvFile) {
        const bool ok = !std::ferror(csvFile);
        if (std::fclose(csvFile) != 0 || !ok) return false;
        std::printf("\n[CSV] Wrote paired arena metrics to '%s'\n", cfg.CsvOutputPath);
    }

    if (scenariosRun > 0 && grandRuns > 0) {
        const double invGrand = 1.0 / static_cast<double>(grandRuns);
        const double avgOkBase = (grandDmgBase > 1.0) ? (100.0 * grandOkBase / grandDmgBase) : 0.0;
        const double avgOkV2   = (grandDmgV2 > 1.0)   ? (100.0 * grandOkV2 / grandDmgV2)     : 0.0;
        std::printf("\n========================================================================\n");
        std::printf(" [REAL MO 3.3.6 PAIRED SUMMARY] Scenarios=%d | PairedRuns=%d (seeds=%d, swap=%s)\n",
                    scenariosRun, grandRuns, seedCount, cfg.SwapSides ? "ON" : "OFF");
        std::printf("   Win Rate               : Vanilla %d/%d (%.1f%%) -> SmartFireV2 %d/%d (%.1f%%)\n",
                    grandBaseWins, grandRuns, 100.0 * grandBaseWins * invGrand,
                    grandV2Wins, grandRuns, 100.0 * grandV2Wins * invGrand);
        std::printf("   Avg Net Economy Gain   : %+.0f credits/run (V2 ahead in %d/%d runs)\n",
                    grandEconGain * invGrand, grandGainPositive, grandRuns);
        std::printf("   Aggregate Overkill Rate: Vanilla %.1f%% -> SmartFireV2 %.1f%% (%+.1f%%)\n",
                    avgOkBase, avgOkV2, avgOkV2 - avgOkBase);
        std::printf("   Avg Friendly Fire Dmg  : Vanilla %.0f -> SmartFireV2 %.0f (%+.0f / %.1f%%)\n",
                    grandFfBase * invGrand, grandFfV2 * invGrand, (grandFfV2 - grandFfBase) * invGrand,
                    (grandFfBase > 1.0) ? (100.0 * (grandFfV2 - grandFfBase) / grandFfBase) : 0.0);
        std::printf("========================================================================\n");
    }
    return scenariosRun > 0;
}

} // namespace sfc::sim
