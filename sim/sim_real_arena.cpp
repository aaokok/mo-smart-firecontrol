#include "sim_real_arena.h"
#include "wave_physics.h"

#include "control/fire_control_state.h"
#include "solver/damage_matrix_cache.h"
#include "solver/impact_forecast.h"
#include "solver/solver_context.h"
#include "solver/solver_pipeline.h"
#include "solver/target_scoring.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <new>
#include <string_view>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace sfc::sim {
namespace {

constexpr int kRealMaxUnits = solver_cfg::kMaxAllies + solver_cfg::kMaxEnemies;
constexpr int kRealMaxBullets = 1536;
constexpr int kRealMaxFrames = 4500; // 150 seconds at 30 FPS
constexpr int kRealSolveInterval = 4;

struct RealSimUnit {
    uint32_t           SourceId = 0; // external ID, distinct from the solver's dense index
    int                Squad = -1;
    int                AimDelay = 0;
    uint32_t           Launches = 0;
    uint32_t           DelayDraws = 0;
    int                Charge = 0;
    int                Attacker = -1;
    bool               Moving = false;
    int                TurnSign = 0;
    double             LastDX = 0, LastDY = 0;
    bool               Approaching = true;
    int                WayX = -1;
    int                WayY = -1;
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
    int                BeamTarget = -1;
    int                BeamHead = -1; // incoming primary
    int                BeamNext = -1; // next outgoing helper on the same target
    int8_t             BeamSlot = -1;
    int                WarpRemaining = 0;
    bool               BeingWarped = false;
    bool               Alive = false;
};

struct RealSimBullet {
    wave::Flight         Path{};
    int                  Created = -1;
    uint32_t             SplitKey = 0;
    bool                 Fragment = false;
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

struct SquadOrder {
    int Side = 0;
    int Id = 0;
    int Start = 0;
    int Target = -1;
};

struct RealArenaWorld {
    bool             Scripted = false;
    bool             NearestWave = false;
    bool UsesWaveTiming() const noexcept { return Scripted || NearestWave; }
    bool             FlightModel = false;
    bool             Routing = false;
    bool             RestartReload = false;
    bool             Split = false;
    bool             CountryArmor = false;
    bool             Cadence = false;
    bool             Staged = false;
    bool             Chain = false;
    bool             Retaliate = false;
    bool             TraceDamage = false;
    int              Frame = 0;
    double           Radiation = 0;
    double           RadExcess = 0;
    uint32_t         Seed = 0;
    struct {
        int Launched = 0;
        int Resolved = 0;
        int PrimaryHit = 0;
        int Lost = 0;
        int Harmful = 0;
        int Detours = 0;
        int Waits = 0;
        double Effective = 0.0;
        double Excess = 0.0;
        double Applied = 0.0;
        double Delayed = 0.0;
    } Stats{};
    bool             Overflow = false;
    SquadOrder       Squads[kRealMaxUnits]{};
    int              SquadCount = 0;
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

hit::Target RealDefense(const RealArenaWorld& w, const RealSimUnit& u, int sourceTeam) noexcept {
    hit::Target t{};
    t.Flags = u.Def->DefenseFlags;
    t.Kind = u.Def->DamageKind;
    t.HP = hit::Integer(u.Hp);
    t.Strength = hit::Integer(u.MaxHp);
    t.House = u.Team;
    t.Airborne = u.Def->IsInAir;
    t.Height = u.Def->AirHeight;
    if (u.BeingWarped) t.Flags |= hit::Immune;
    if (u.Def->TypeImmune && u.Team == sourceTeam) t.ImmuneSourceType = u.Def->TypeKey;
    t.SetArmor(w.CountryArmor ? u.Def->WaveArmor : 1.0, u.ArmorMult);
    return t;
}

void ApplyRealDamage(
    RealArenaWorld& w,
    int attackerTeam,
    int victimIdx,
    uint32_t whId,
    double rawDmg,
    const RealWeaponDef* debuffSource = nullptr,
    int shooterIdx = -1,
    int distance = 0, int height = hit::UnknownHeight) noexcept {
    RealSimUnit& v = w.Units[victimIdx];
    if (!v.Alive) return;

    const CachedVerses cv = QueryVersesFull(whId, v.Def->ArmorIdx);
    if (!cv.Valid || cv.Verses <= 0.0001f) {
        return;
    }

    if (debuffSource && v.Def->IsInAir && !debuffSource->Impact.Ext.CanReachAir(
            height == hit::UnknownHeight ? v.Def->AirHeight : height)) return;
    if (debuffSource && v.Team != attackerTeam) {
        ApplyDebuffsToUnit(v, *debuffSource, static_cast<double>(cv.Verses));
    }

    if (rawDmg <= 0.0) return;

    const auto defense = RealDefense(w, v, attackerTeam);
    const auto source = (shooterIdx >= 0 && shooterIdx < w.UnitCount) ? w.Units[shooterIdx].Def->TypeKey : 0u;
    hit::Warhead wh{};
    if (debuffSource) wh = debuffSource->Impact;
    else if (whId == ExtractWarheadId(w.Ctx.RangeParams.RadSiteWarhead)) wh.Flags |= hit::Radiation;
    const int rounds = debuffSource ? debuffSource->SubRounds : 1;
    const double effDmg = static_cast<double>(rounds) * hit::Loss(
        hit::Integer(rawDmg / rounds), defense, wh, cv.Verses, w.Db->MaxDamage(), distance,
        debuffSource ? debuffSource->SplashRadiusLeptons : 0, debuffSource ? debuffSource->PercentAtMax : 1.0f,
        source, height);
    if (effDmg <= 0.0) return;
    w.Stats.Effective += effDmg;
    w.Stats.Excess += std::max(0.0, effDmg - v.Hp);
    w.Stats.Applied += std::min(v.Hp, effDmg);
    if (!debuffSource) {
        w.Radiation += std::min(v.Hp, effDmg);
        w.RadExcess += std::max(0.0, effDmg - v.Hp);
    }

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
    if (w.Retaliate && v.Team != attackerTeam && shooterIdx >= 0 && effDmg > 0) {
        v.Attacker = shooterIdx;
    }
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
    double shotDmg,
    const wave::Flight* impact = nullptr, int releaseHeight = hit::UnknownHeight) noexcept {
    // Free fragments can aim at empty ground. There is no implicit victim.
    const auto* target = centerIdx >= 0 ? &w.Units[centerIdx] : nullptr;
    if (!target && !impact) return;
    const double hp = target ? target->Hp : 0;
    const double applied = w.Stats.Applied, excess = w.Stats.Excess;
    const double rad = w.Radiation, radExcess = w.RadExcess;
    const double cx = impact ? impact->AimX : target->X;
    const double cy = impact ? impact->AimY : target->Y;
    const int height = releaseHeight != hit::UnknownHeight ? releaseHeight : target ? target->Def->AirHeight : 0;
    const bool direct = target && target->Alive &&
        (!target->Def->IsInAir || wp.Impact.Ext.CanReachAir(height)) && (!impact ||
        Dist2D(cx, cy, target->X, target->Y) <= wave::BodyRadius(*target->Def));
    if (impact && direct) ++w.Stats.PrimaryHit;
    const bool centerAir = target && target->Def->IsInAir;
    const int originZ = (target ? target->CellLevel * 104 : 0) + (height == hit::UnknownHeight ? 0 : height);
    const double dmg = std::max(0.0, shotDmg);

    // Direct hit: honor Warhead AffectsAllies / AffectsEnemies and shooter DamageSelf
    if (direct) {
        const bool isAlly = (w.Units[centerIdx].Team == attackerTeam);
        const bool skipSelf = (centerIdx == shooterIdx && !w.Units[centerIdx].Def->DamageSelf);
        if (!skipSelf && (isAlly ? wp.Impact.Ext.Allows(true, true, wp.AffectsAllies) : wp.AffectsEnemies)) {
            ApplyRealDamage(w, attackerTeam, centerIdx, wp.WarheadId, dmg, &wp, shooterIdx, 0, height);
        }
    }

    // Radiation burst (mirrors target_scoring.cpp:197-201 for EMPR/DESO)
    const uint32_t radWhId = ExtractWarheadId(w.Ctx.RangeParams.RadSiteWarhead);
    const double radFactor = w.Ctx.RangeParams.RadLevelFactor;
    const int32_t splashR = std::max(wp.SplashRadiusLeptons, (wp.RadLevel > 0 ? 512 : 0));

    if (splashR > 0) {
        const double invR = 1.0 / static_cast<double>(splashR);
        const double falloffSpan = 1.0 - static_cast<double>(wp.PercentAtMax);
        for (int i = 0; i < w.UnitCount; ++i) {
            if (!w.Units[i].Alive) continue;
            const auto& other = w.Units[i];
            if (other.Def->IsInAir && !wp.Impact.Ext.CanReachAir(height)) continue;
            const bool knownZ = height != hit::UnknownHeight && other.Def->AirHeight != hit::UnknownHeight;
            if (!knownZ && other.Def->IsInAir != centerAir) continue;
            const bool isAlly = (w.Units[i].Team == attackerTeam);
            const bool skipSelf = (i == shooterIdx && !w.Units[i].Def->DamageSelf);
            if (i == centerIdx && direct) {
                // Still apply radiation to center ground target
                if (wp.RadLevel > 0 && radWhId > 0u && !centerAir && !skipSelf) {
                    const double radDmg = static_cast<double>(wp.RadLevel) * radFactor * 3.0;
                    ApplyRealDamage(w, attackerTeam, i, radWhId, radDmg, nullptr);
                }
                continue;
            }
            const double dx = cx - other.X, dy = cy - other.Y;
            const int dz = knownZ ? originZ - (other.CellLevel * 104 + other.Def->AirHeight) : 0;
            const int d = engine_math::BlastNorm(dx * dx + dy * dy + double(dz) * dz);
            if (d > splashR) continue;
            const double falloff = w.FlightModel ?
                wave::DamageAt(d, wp.SplashRadiusLeptons, wp.PercentAtMax) :
                std::max(0.05, 1.0 - falloffSpan * (d * invR));

            if (wp.SplashRadiusLeptons > 0 && d <= wp.SplashRadiusLeptons) {
                if (!skipSelf && (isAlly ? wp.Impact.Ext.Allows(true, true, wp.AffectsAllies) : wp.AffectsEnemies)) {
                    ApplyRealDamage(w, attackerTeam, i, wp.WarheadId, dmg, &wp, shooterIdx,
                        d / ((other.Def->IsInAir && other.Def->IsAircraft) ? 2 : 1), height);
                }
            }
            if (wp.RadLevel > 0 && radWhId > 0u && !w.Units[i].Def->IsInAir && !skipSelf) {
                const double radScale = w.FlightModel ? wave::DamageAt(d, 512, wp.PercentAtMax) : falloff;
                const double radDmg = static_cast<double>(wp.RadLevel) * radFactor * 3.0 * radScale;
                ApplyRealDamage(w, attackerTeam, i, radWhId, radDmg, nullptr);
            }
        }
    }
    if (w.TraceDamage) {
        std::printf("Payload %d,%u,%u,%s,%.8f,%.8f,%.8f,%.8f,%.8f\n",
            w.Frame, w.Units[shooterIdx].SourceId, target ? target->SourceId : 0, wp.WarheadName.c_str(),
            target ? hp - target->Hp : 0.0, w.Stats.Applied - applied, w.Stats.Excess - excess,
            w.Radiation - rad, w.RadExcess - radExcess);
    }
}

// Split at the carrier's limited travel range. Use the aim area, not the
// release point, for AroundTarget. Select distinct targets without replacement.
void ReleaseFragments(RealArenaWorld& w, const RealSimBullet& carrier) noexcept {
    const auto& wp = *carrier.Wpn;
    const auto& child = *wp.Fragment;
    const auto& goal = w.Units[carrier.TargetIdx];
    const auto& path = carrier.Path;
    double cx = goal.Alive ? goal.X : path.AimX;
    double cy = goal.Alive ? goal.Y : path.AimY;
    const double d = Dist2D(path.X, path.Y, cx, cy);
    const double t = std::min(1.0, wp.SplitRange / std::max(d, 1.0));
    const double x = path.X + (cx - path.X) * t, y = path.Y + (cy - path.Y) * t;
    // Parent explodes at release, not automatically at the target. Preserve
    // the engine order: damage can invalidate the original lock before Splits.
    const auto& shooter = w.Units[carrier.ShooterIdx];
    const int origin = std::max(0, shooter.Def->AirHeight);
    const int altitude = origin + int((std::max(0, goal.Def->AirHeight) - origin) * t);
    if (wp.Carrier) {
        wave::Flight release{};
        release.AimX = x;
        release.AimY = y;
        const double before = w.Stats.Applied;
        DetonateRealPayload(w, carrier.Team, carrier.ShooterIdx, t == 1 ? carrier.TargetIdx : -1,
                            *wp.Carrier, carrier.ShotDamage, &release, altitude);
        if (w.Stats.Applied > before) ++w.Stats.Harmful;
        w.Stats.Delayed += w.Stats.Applied - before;
    }
    // SPL15-18: no target pointer means the carrier is the search center.
    if (!goal.Alive) { cx = x; cy = y; }
    const int centerZ = goal.Alive ? goal.CellLevel * 104 + std::max(0, goal.Def->AirHeight)
                                   : shooter.CellLevel * 104 + altitude;
    int choices[kRealMaxUnits], n = 0;
    for (int j = 0; j < w.UnitCount; ++j) {
        const auto& e = w.Units[j];
        const double dz = double(e.CellLevel) * 104 + std::max(0, e.Def->AirHeight) - centerZ;
        const double dx = cx - e.X, dy = cy - e.Y;
        if (!e.Alive || (j == carrier.ShooterIdx && !wp.Split.RetargetSelf) ||
            (e.Team == carrier.Team ? !child.Impact.Ext.Allows(true, true, child.AffectsAllies) : !child.AffectsEnemies) ||
            (e.Def->IsInAir && !child.CanAA) || dx*dx + dy*dy + dz*dz >= double(wp.SplitRadius)*wp.SplitRadius) continue;
        choices[n++] = j;
    }
    // Pad the draw pool with cell slots before sampling, not after every
    // available unit has been hit. Offsets use the seven-by-seven cell area.
    while (n < wp.Cluster) choices[n++] = -1;
    uint32_t key = carrier.SplitKey;
    int slot = 0;
    for (int i = 0; i < wp.Cluster; ++i) {
        while (slot < kRealMaxBullets && w.Bullets[slot].Active) ++slot;
        if (slot == kRealMaxBullets) { w.Overflow = true; return; }
        auto& b = w.Bullets[slot++];
        b = {};
        b.Active = true;
        b.Created = w.Frame; // Never advance on the release frame, regardless of slot order.
        b.Team = carrier.Team;
        b.ShooterIdx = carrier.ShooterIdx;
        b.Wpn = &child;
        b.Fragment = true;
        b.ShotDamage = child.Damage;
        double tx = cx, ty = cy;
        if (goal.Alive && wp.Split.Keep > 0 && wave::Draw(key) < wp.Split.Keep) {
            b.TargetIdx = carrier.TargetIdx;
        } else {
            int selected = static_cast<int>(wave::Draw(key) * n);
            if (choices[selected] == carrier.ShooterIdx && wave::Draw(key) > 0.5)
                selected = static_cast<int>(wave::Draw(key) * n);
            b.TargetIdx = choices[selected];
            choices[selected] = choices[--n];
        }
        if (b.TargetIdx >= 0) {
            tx = w.Units[b.TargetIdx].X;
            ty = w.Units[b.TargetIdx].Y;
        } else {
            tx = (std::floor(cx / 256) + static_cast<int>(wave::Draw(key) * 7) - 3) * 256 + 128;
            ty = (std::floor(cy / 256) + static_cast<int>(wave::Draw(key) * 7) - 3) * 256 + 128;
        }
        b.Path.Launch(child, x, y, tx, ty, w.Db->Gravity(), w.Ctx.RangeParams.BallisticScatterLeptons,
                      key ^ (i * 2654435761u), b.TargetIdx >= 0 && child.Guided);
        ++w.Stats.Launched;
    }
}

void FireShrapnel(RealArenaWorld& w, int shooterIdx, int targetIdx, const RealWeaponDef& child) noexcept {
    const auto& center = w.Units[targetIdx];
    const int team = w.Units[shooterIdx].Team;
    double best = child.RangeLeptons;
    int next = -1;
    for (int i = 0; i < w.UnitCount; ++i) {
        const auto& e = w.Units[i];
        if (!e.Alive || i == targetIdx || e.Team == team || (e.Def->IsInAir ? !child.CanAA : !child.CanAG)) continue;
        const double d = Dist2D(center.X, center.Y, e.X, e.Y);
        if (d > best || d < child.MinRangeLeptons) continue;
        const auto cv = QueryVersesFull(child.WarheadId, e.Def->ArmorIdx);
        if (!cv.Valid || cv.Verses <= 0.0001f) continue;
        best = d;
        next = i;
    }
    if (next >= 0) DetonateRealPayload(w, team, shooterIdx, next, child, child.Damage);
}

void AdvanceCharge(RealSimUnit& u) noexcept {
    const auto& d = *u.Def;
    if (d.GroundCycle.empty()) return;
    // Approximate sustained engagement by time spent rearming after a shot.
    if (u.Rearm > 0 && u.EmpFrames <= 0 && u.DisableWeaponFrames <= 0) {
        u.Charge = static_cast<int>((static_cast<int64_t>(u.Charge) + d.RateUp) % d.GroundCycle.back().End);
    } else {
        u.Charge = std::max(0, u.Charge - d.RateDown);
    }
}

const RealWeaponDef& ActiveWeapon(const RealArenaWorld& w, const RealSimUnit& u,
                                  const RealSimUnit& target, int slot) noexcept {
    if (w.Staged && slot == 0 && !target.Def->IsInAir) {
        for (const auto& stage : u.Def->GroundCycle) {
            if (u.Charge < stage.End) return stage.Weapon;
        }
    }
    return u.Def->Weapons[slot];
}

// One opportunity to answer a nearby attacker before the next squad order.
// Never interrupt a burst or a target already in weapon range.
void AnswerAttack(RealArenaWorld& w, RealSimUnit& u) noexcept {
    const int idx = u.Attacker;
    u.Attacker = -1;
    if (idx < 0 || !u.Alive || u.EmpFrames > 0 || u.DisableWeaponFrames > 0 ||
        u.WayX >= 0 || u.BurstIndex || u.MasterUnitIdx >= 0 || u.TargetIdx == idx) return;
    const auto& enemy = w.Units[idx];
    if (!enemy.Alive || u.Team == enemy.Team) return;
    const int wi = PickRealWeaponIndex(u, enemy);
    if (wi < 0) return;
    const auto& wp = ActiveWeapon(w, u, enemy, wi);
    if (wp.IsMindControl || wp.IsTemporal || (enemy.Def->IsInAir ? !wp.CanAA : !wp.PassiveGround)) return;
    const auto cv = QueryVersesFull(wp.WarheadId, enemy.Def->ArmorIdx);
    if (!cv.Valid || !cv.PassiveAcquire || cv.Verses <= 0.001f) return;
    const double d = Dist2D(u.X, u.Y, enemy.X, enemy.Y);
    if (d > std::max(u.Def->SightLeptons, wp.RangeLeptons) || d < wp.MinRangeLeptons) return;
    if (u.TargetIdx >= 0) {
        const auto& old = w.Units[u.TargetIdx];
        if (old.Alive && old.Team != u.Team) {
            const int slot = PickRealWeaponIndex(u, old);
            const double prev = Dist2D(u.X, u.Y, old.X, old.Y);
            if (prev <= d || (slot >= 0 && prev <= ActiveWeapon(w, u, old, slot).RangeLeptons)) return;
        }
    }
    u.TargetIdx = idx;
    u.TargetWpnIdx = static_cast<int8_t>(wi);
}

int ShotDelay(const RealArenaWorld& w, RealSimUnit& u, const RealWeaponDef& wp, int burstSlot) noexcept {
    if (burstSlot >= 0 && (!w.Cadence || wp.ExplicitDelay[burstSlot])) {
        return std::max(1, wp.BurstDelays[burstSlot]);
    }
    if (!w.Cadence) return wp.ROF;
    // A separate stream per shooter keeps timing independent of flight scatter and squad orders.
    uint32_t key = w.Seed ^ (u.SourceId * 2654435761u) ^ (++u.DelayDraws * 2246822519u) ^ 0x93a87b1du;
    const int jitter = static_cast<int>(3 * wave::Draw(key));
    if (burstSlot >= 0) return 3 + jitter;
    return wp.ROF + jitter + (u.Def->InfantryType ? 2 : 0);
}

void FireRealWeapon(RealArenaWorld& w, int shooterIdx, int targetIdx, int8_t wpnIdx) noexcept {
    RealSimUnit& s = w.Units[shooterIdx];
    RealSimUnit& t = w.Units[targetIdx];
    const RealUnitDef& sd = *s.Def;
    const RealWeaponDef& wp = ActiveWeapon(w, s, t, wpnIdx);

    if (s.BurstWpnIdx != wpnIdx) {
        s.BurstIndex = 0;
        s.BurstWpnIdx = wpnIdx;
    }

    auto consumeAmmo = [&]() {
        const bool isFreeNoAmmoFallback = (sd.NoAmmoWeapon >= 0 && wpnIdx == sd.NoAmmoWeapon);
        if (!isFreeNoAmmoFallback && sd.MaxAmmo > 0 && s.Ammo > 0) {
            --s.Ammo;
            if ((w.RestartReload || s.ReloadTimer <= 0) && sd.ReloadFrames > 0) {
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
        if (t.Def->IsWarpable && !s.BeingWarped && wp.Damage > 0 && s.BeamTarget < 0) {
            s.BeamTarget = targetIdx;
            s.BeamSlot = wpnIdx;
            if (t.BeamHead < 0) {
                t.WarpRemaining = InitialWarp(hit::Integer(t.MaxHp * 10), hit::Integer(t.Hp), wp.TemporalHealthFactor);
                t.BeamHead = shooterIdx;
                t.BeingWarped = true;
            } else {
                // G 71B0D1..71B0E4 inserts immediately after the primary.
                auto& head = w.Units[t.BeamHead];
                s.BeamNext = head.BeamNext;
                head.BeamNext = shooterIdx;
            }
        }
        return;
    }

    // Per-shot Burst scheduling (matches YR BurstDelay0..3 + ROF after final burst shot)
    const int shotNum = s.BurstIndex;
    const bool moreInBurst = (wp.Burst > 1) && (shotNum + 1 < wp.Burst);
    if (moreInBurst) {
        const int dIdx = (shotNum < 4) ? shotNum : 3;
        s.Rearm = ShotDelay(w, s, wp, dIdx);
        ++s.BurstIndex;
        if (w.UsesWaveTiming()) consumeAmmo();
    } else {
        s.BurstIndex = 0;
        s.Rearm = ShotDelay(w, s, wp, -1);
        consumeAmmo();
    }

    const double shotDmg = w.Split && wp.Fragment && wp.Carrier
        ? hit::Launch(hit::Integer(wp.Carrier->Damage), hit::Firepower{s.FirepowerMult})
        : wp.Promoted ? wp.Damage : static_cast<double>(wp.SubRounds) *
          hit::Launch(hit::Integer(wp.Damage / wp.SubRounds), hit::Firepower{s.FirepowerMult});
    const bool flightModel = w.FlightModel || (w.Split && wp.Fragment);
    const int speed = flightModel ? wp.FlightSpeed : wp.ProjectileSpeed;
    if (speed <= 0) {
        DetonateRealPayload(w, s.Team, shooterIdx, targetIdx, wp, shotDmg);
        if (w.Chain && wp.Shrapnel) FireShrapnel(w, shooterIdx, targetIdx, *wp.Shrapnel);
    } else {
        const double dist = Dist2D(s.X, s.Y, t.X, t.Y);
        const int flight = std::max(1, static_cast<int>(std::ceil(dist / speed)));
        for (int bi = 0; bi < kRealMaxBullets; ++bi) {
            if (!w.Bullets[bi].Active) {
                RealSimBullet& b = w.Bullets[bi];
                b.Created = w.Frame;
                b.Team = s.Team;
                b.ShooterIdx = shooterIdx;
                b.TargetIdx = targetIdx;
                b.Wpn = &wp;
                b.Fragment = false;
                b.ShotDamage = shotDmg;
                b.FramesLeft = flight;
                ++w.Stats.Launched;
                if (w.TraceDamage) {
                    std::printf("Launch %d,%u,%u,%s\n", w.Frame, s.SourceId, t.SourceId, wp.Id.c_str());
                }
                if (flightModel) {
                    const uint32_t key = w.Seed ^ (s.SourceId * 2654435761u) ^ (++s.Launches * 2246822519u);
                    if (w.Split && wp.Fragment) {
                        b.SplitKey = key;
                        b.FramesLeft = std::max(1, static_cast<int>(std::ceil(std::min<double>(dist, wp.SplitRange) / speed)));
                    }
                    b.Path.Launch(wp, s.X, s.Y, t.X, t.Y, w.Db->Gravity(),
                                  w.Ctx.RangeParams.BallisticScatterLeptons, key);
                }
                b.Active = true;
                return;
            }
        }
        w.Overflow = true;
    }
}

// A 1004F3B0: sum the first 51 active beams in chain order, including
// the primary. Keep overflow helpers linked so they can replace lost beams.
void AdvanceBeams(RealArenaWorld& w) noexcept {
    for (int i = 0; i < w.UnitCount; ++i) {
        auto& t = w.Units[i];
        if (t.BeamHead < 0) continue;
        int count = 0, step = 0;
        int* link = &t.BeamHead;
        while (*link >= 0) {
            auto& s = w.Units[*link];
            if (!s.Alive || !t.Alive || s.Team == t.Team || s.BeingWarped ||
                s.EmpFrames > 0 || s.DisableWeaponFrames > 0) {
                *link = s.BeamNext;
                s.BeamNext = s.BeamTarget = -1;
                s.BeamSlot = -1;
                continue;
            }
            s.TargetIdx = i;
            if (++count <= engine_math::BeamLimit)
                step += hit::Integer(ActiveWeapon(w, s, t, s.BeamSlot).Damage);
            link = &s.BeamNext;
        }
        if (count == 0) {
            t.BeingWarped = false;
            t.WarpRemaining = hit::Integer(t.MaxHp * 10);
        } else if ((t.WarpRemaining -= step) <= 0) {
            KillRealUnit(w, i);
        }
    }
}

// Vanilla-like sticky nearest-enemy AI respecting real PassiveAcquire & AA/AG & MC slots
void RunRealVanillaAI(RealArenaWorld& w, int team) noexcept {
    for (int i = 0; i < w.UnitCount; ++i) {
        RealSimUnit& u = w.Units[i];
        if (!u.Alive || u.Team != team || u.Def->WeaponCount == 0 || u.BeingWarped || u.BeamTarget >= 0) continue;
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
        if (bestIdx < 0) {
            u.BurstIndex = 0;
        }
        u.TargetIdx = bestIdx;
        u.TargetWpnIdx = bestWpn;
    }
}

// Attack Any selects a common objective. Most members keep that order even if
// they have to approach from beyond weapon range. A live solver override persists
// until the assigned target dies or changes owner.
void RunSquadOrders(RealArenaWorld& w, int frame) noexcept {
    for (int si = 0; si < w.SquadCount; ++si) {
        auto& squad = w.Squads[si];
        if (frame < squad.Start) continue;
        if (squad.Target >= 0 && w.Units[squad.Target].Alive &&
            w.Units[squad.Target].Team != squad.Side) continue;
        double x = 0, y = 0;
        int n = 0;
        const RealSimUnit* leader = nullptr;
        for (int i = 0; i < w.UnitCount; ++i) {
            const auto& u = w.Units[i];
            if (!u.Alive || u.Team != squad.Side || u.Squad != si) continue;
            // TeamClass::FetchALeader prefers the highest LeadershipRating.
            // In a tie, retain the ground-capable representative for Attack Any.
            const int rating = w.Routing ? u.Def->LeadershipRating : 0;
            const int current = w.Routing && leader ? leader->Def->LeadershipRating : 0;
            if (!leader || rating > current || (rating == current &&
                !leader->Def->Weapons[0].PassiveGround && u.Def->Weapons[0].PassiveGround)) leader = &u;
            x += u.X;
            y += u.Y;
            ++n;
        }
        squad.Target = -1;
        if (!leader) continue;
        x = w.Routing ? leader->X : x / n;
        y = w.Routing ? leader->Y : y / n;
        double best = 1e18;
        for (int j = 0; j < w.UnitCount; ++j) {
            const auto& e = w.Units[j];
            if (!e.Alive || e.Team == squad.Side) continue;
            const int wi = PickRealWeaponIndex(*leader, e);
            if (wi < 0) continue;
            const auto& wp = leader->Def->Weapons[wi];
            if (e.Def->IsInAir ? !wp.CanAA : !wp.PassiveGround) continue;
            const auto cv = QueryVersesFull(wp.WarheadId, e.Def->ArmorIdx);
            if (!cv.Valid || !cv.PassiveAcquire || cv.Verses <= 0.001f) continue;
            // The map's team Attack Any objective overwhelmingly selects ground
            // objects. Still permit air targets when no valid ground objective remains.
            const double d = Dist2D(x, y, e.X, e.Y) + (e.Def->IsInAir ? 200000.0 : 0.0);
            if (d < best) {
                best = d;
                squad.Target = j;
            }
        }
    }
    for (int i = 0; i < w.UnitCount; ++i) {
        auto& u = w.Units[i];
        if (!u.Alive || u.EmpFrames > 0) continue;
        if (u.TargetIdx >= 0 && w.Units[u.TargetIdx].Alive &&
            w.Units[u.TargetIdx].Team != u.Team) continue;
        u.TargetIdx = -1;
        u.BurstIndex = 0;
        const auto& squad = w.Squads[u.Squad];
        if (squad.Side != u.Team || squad.Target < 0 || u.WayX >= 0) continue;
        const int wi = PickRealWeaponIndex(u, w.Units[squad.Target]);
        if (wi < 0) continue;
        if (!w.Units[squad.Target].Def->IsInAir && !u.Def->Weapons[wi].PassiveGround &&
            !u.Def->Weapons[wi].CanAA) continue;
        u.TargetIdx = squad.Target;
        u.TargetWpnIdx = static_cast<int8_t>(wi);
        u.AimDelay = 4 + static_cast<int>(w.NextRand() % 12);
    }
}

double ApproachSpeed(const RealSimUnit& u) noexcept {
    // JumpjetSpeed is already in leptons/frame. Ground rates include formation
    // congestion and turning, estimated over the first unengaged movement samples.
    const auto& d = *u.Def;
    if (d.IsInAir) return d.JumpjetSpeed;
    return d.SpeedLeptonsPerFrame * (d.IsInfantry ? 0.65 : 0.85);
}

// Short-horizon navigation for a crowded open field. Rebuild from a common
// snapshot each frame. Check a disc swept over the next solve interval before
// taking a step. Obstacles behind the mover must never prevent separation.
struct GroundTraffic {
    static constexpr int Dim = 64;
    static constexpr int Cell = 512;
    int Head[Dim * Dim];
    int Next[kRealMaxUnits];
    double X[kRealMaxUnits], Y[kRealMaxUnits], Radius[kRealMaxUnits];

    static int Bucket(int x, int y) noexcept {
        return (y & (Dim - 1)) * Dim + (x & (Dim - 1));
    }

    void Build(const RealArenaWorld& w) noexcept {
        std::fill_n(Head, Dim * Dim, -1);
        for (int i = 0; i < w.UnitCount; ++i) {
            const auto& u = w.Units[i];
            if (!u.Alive || u.Def->IsInAir) continue;
            X[i] = u.X;
            Y[i] = u.Y;
            Radius[i] = wave::BodyRadius(*u.Def);
            const int b = Bucket(static_cast<int>(X[i] / Cell), static_cast<int>(Y[i] / Cell));
            Next[i] = Head[b];
            Head[b] = i;
        }
    }

    void Step(RealArenaWorld& w, int i, double nx, double ny, double step) const noexcept {
        auto& u = w.Units[i];
        const double look = std::min(256.0, step * kRealSolveInterval);
        const int bx = static_cast<int>(X[i] / Cell), by = static_cast<int>(Y[i] / Cell);
        // Candidate headings are straight, +/-45 degrees, +/-90 degrees. Prefer
        // the previous detour side on ties to reduce left/right oscillation.
        constexpr double diag = 0.7071067811865476;
        constexpr double along[] = {1, diag, diag, 0, 0};
        constexpr double across[] = {0, diag, -diag, 1, -1};
        const int sign = u.TurnSign ? u.TurnSign : ((u.SourceId & 1) ? 1 : -1);
        double best = -1.0;
        double dx = 0, dy = 0;
        int choice = -1;
        for (int c = 0; c < 5; ++c) {
            const double vx = nx * along[c] - ny * across[c] * sign;
            const double vy = ny * along[c] + nx * across[c] * sign;
            double free = look;
            for (int yy = by - 1; yy <= by + 1 && free > 0; ++yy) {
                for (int xx = bx - 1; xx <= bx + 1 && free > 0; ++xx) {
                    for (int j = Head[Bucket(xx, yy)]; j >= 0; j = Next[j]) {
                        if (i == j) continue;
                        // Allow a column to advance behind its moving leader.
                        // Never extrapolate farther than our own lookahead.
                        const auto& other = w.Units[j];
                        const double advance = std::clamp((other.LastDX * vx + other.LastDY * vy)
                                                          * kRealSolveInterval, 0.0, look);
                        const double ax = X[j] - X[i] + vx * advance;
                        const double ay = Y[j] - Y[i] + vy * advance;
                        const double projected = ax * vx + ay * vy;
                        if (projected <= 0) continue;
                        // Mobile groups can yield to each other. Reserve one body
                        // around a mobile centre; use full clearance against fixed
                        // objects. SeparateGroundUnits shares the residual overlap.
                        const bool fixed = other.EmpFrames > 0 || other.Def->SpeedLeptonsPerFrame <= 0;
                        const double gap = fixed ? Radius[i] + Radius[j] : std::max(Radius[i], Radius[j]);
                        if (projected >= free + gap) continue;
                        const double side = ax * vy - ay * vx;
                        if (side * side >= gap * gap) continue;
                        free = std::min(free, projected - std::sqrt(gap * gap - side * side));
                        if (free <= 0) break;
                    }
                }
            }
            if (free <= 0) continue;
            const double score = free * (1 + along[c]);
            if (score > best) {
                const double move = std::min(free, step);
                best = score;
                dx = vx * move;
                dy = vy * move;
                choice = c;
            }
            if (c == 0 && free == look) break;
        }
        if (choice < 0) {
            ++w.Stats.Waits;
            u.Moving = false;
            return;
        }
        if (choice > 0) {
            ++w.Stats.Detours;
            u.TurnSign = across[choice] > 0 ? sign : -sign;
        }
        u.X += dx;
        u.Y += dy;
    }
};

// Approximate one vehicle or three infantry per cell. Resolve only local
// overlaps, independently of faction and policy. This is not terrain pathfinding.
void SeparateGroundUnits(RealArenaWorld& w) noexcept {
    constexpr int dim = 64;
    int head[dim * dim];
    int next[kRealMaxUnits];
    std::fill_n(head, dim * dim, -1);
    for (int i = 0; i < w.UnitCount; ++i) {
        auto& u = w.Units[i];
        if (!u.Alive || u.Def->IsInAir) continue;
        const int x = static_cast<int>(u.X / 256.0);
        const int y = static_cast<int>(u.Y / 256.0);
        const auto bucket = [](int bx, int by) {
            return (by & (dim - 1)) * dim + (bx & (dim - 1));
        };
        const double radius = u.Def->IsInfantry ? 74.0 : 128.0;
        for (int by = y - 1; by <= y + 1; ++by) {
            for (int bx = x - 1; bx <= x + 1; ++bx) {
                for (int j = head[bucket(bx, by)]; j >= 0; j = next[j]) {
                    auto& v = w.Units[j];
                    const double gap = radius + (v.Def->IsInfantry ? 74.0 : 128.0);
                    double dx = u.X - v.X, dy = u.Y - v.Y;
                    if (dx * dx + dy * dy >= gap * gap) continue;
                    if (dx == 0 && dy == 0) dx = 1;
                    const double dist = std::sqrt(dx * dx + dy * dy);
                    const double shift = (gap - dist) * 0.5 / dist;
                    const bool lockU = w.Routing && (u.EmpFrames > 0 || u.Def->SpeedLeptonsPerFrame <= 0);
                    const bool lockV = w.Routing && (v.EmpFrames > 0 || v.Def->SpeedLeptonsPerFrame <= 0);
                    if (!lockU) {
                        u.X += dx * shift * (lockV ? 2 : 1);
                        u.Y += dy * shift * (lockV ? 2 : 1);
                    }
                    if (!lockV) {
                        v.X -= dx * shift * (lockU ? 2 : 1);
                        v.Y -= dy * shift * (lockU ? 2 : 1);
                    }
                }
            }
        }
        next[i] = head[bucket(x, y)];
        head[bucket(x, y)] = i;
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
        const RealWeaponDef& wp = ActiveWeapon(*W, su, eu, nativeSlot);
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
        const RealWeaponDef& wp = ActiveWeapon(*W, su, eu, nativeSlot);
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
        const auto defense = RealDefense(w, u, team);
        const double effArm = defense.Scale();
        if (u.Team == team) {
            if (ctx.AllyCount >= solver_cfg::kMaxAllies) { w.Overflow = true; return; }
            const int aIdx = ctx.AllyCount++;
            AllySnap& al = ctx.Allies[aIdx];
            al = AllySnap{};
            al.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x20000u + u.UniqueId * 16u));
            al.Coord = CoordStruct{ static_cast<int32_t>(u.X), static_cast<int32_t>(u.Y), u.CellLevel * 104 + std::max(0, d.AirHeight) };
            al.ArmorIdx = d.ArmorIdx;
            al.Defense = defense;
            al.MaxRawHp = u.MaxHp * effArm;
            al.RealRawHp = u.Hp * effArm;
            al.TargetValue = d.Cost * 0.01 + d.StaticThreatDps * 0.35;
            al.IsInAir = d.IsInAir;
            al.IsAircraft = d.IsAircraft;
            al.IsArmedPlayerUnit = (d.StaticThreatDps > 0.0);
            ctx.AllyGrid.Insert(static_cast<int16_t>(aIdx), al.Coord.X, al.Coord.Y);
        } else {
            if (ctx.EnemyCount >= solver_cfg::kMaxEnemies) { w.Overflow = true; return; }
            const int eIdx = ctx.EnemyCount++;
            unitToEnemyIdx[i] = eIdx;
            enemyToUnitIdx[eIdx] = i;
            EnemySnap& e = ctx.Enemies[eIdx];
            e = EnemySnap{};
            e.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x10000u + u.UniqueId * 16u));
            e.Coord = CoordStruct{ static_cast<int32_t>(u.X), static_cast<int32_t>(u.Y), u.CellLevel * 104 + std::max(0, d.AirHeight) };
            e.UniqueId = u.UniqueId;
            e.ArmorIdx = d.ArmorIdx;
            e.CellLevel = u.CellLevel;
            e.Defense = defense;
            e.EffectiveArmorMult = effArm;
            e.RealRawHp = std::max(1.0, u.Hp * effArm);
            e.EstRawHp = e.RealRawHp;
            e.HealthRatio = static_cast<float>(std::clamp(u.Hp / u.MaxHp, 0.0, 1.0));
            e.BaseCost = d.Cost;
            const bool disabled = (u.EmpFrames > 0 || u.DisableWeaponFrames > 0 || u.FirepowerMult <= 0.0);
            e.LiveThreat = disabled ? 0.0 : (d.StaticThreatDps * u.FirepowerMult);
            e.IsInAir = d.IsInAir;
            e.IsAircraft = d.IsAircraft;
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
        // A center immune to this warhead does not shield neighbors.
        {
            const auto& victim = w.Units[b.TargetIdx];

            const auto source = (b.ShooterIdx >= 0 && b.ShooterIdx < w.UnitCount)
                ? w.Units[b.ShooterIdx].Def->TypeKey : 0u;
            auto shot = BuildResolvedWeaponFromReal(*b.Wpn, 0);
            shot.SourceType = source;
            shot.Impact.SourceHouse = b.Team;
            if (b.ShooterIdx >= 0 && b.ShooterIdx < w.UnitCount)
                shot.Source = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(
                    (b.Team == team ? 0x20000u : 0x10000u) + w.Units[b.ShooterIdx].UniqueId * 16u));
            shot.Rounds = 1;
            shot.BaseVolleyDmg = w.Split && b.Wpn->Fragment ? b.Wpn->Fragment->Damage : b.ShotDamage;
            if (!w.Split || !b.Wpn->Fragment) {
                shot.Split = {};
                shot.Rounds = b.Wpn->SubRounds;
            }
            double factor = 1.0;
            if (b.Wpn->IsInaccurate) {
                const EnemySnap& tgtE = ctx.Enemies[eIdx];
                factor *= ComputeInaccurateHitFactor(
                    b.Wpn->SplashRadiusLeptons, b.Wpn->PercentAtMax,
                    tgtE.BuildingRangeBonusLeptons, tgtE.IsBuilding,
                    b.Wpn->FlakScatter, ctx.RangeParams.BallisticScatterLeptons);
            }
            if (w.FlightModel) {
                // Same moving-target discount as battlefield_snapshot.cpp. Never
                // expose the sampled landing point or future movement to the solver.
                if (!b.Wpn->Guided && (b.Wpn->IsArcing || b.Wpn->IsInaccurate) &&
                    w.Units[b.TargetIdx].Moving) factor *= b.Wpn->IsInaccurate ? 0.50 : 0.35;
            }
            if (cv.Valid && cv.Verses > 0.0 && shot.Impact.Affects(ctx.Enemies[eIdx].Defense, shot.AffectsAllies)) {
                const double aimed = shot.Split.Count ? ImpactForecast(ctx, shot, ctx.Enemies[eIdx]).CenterShots() : 1.0;
                ctx.Enemies[eIdx].IncomingRawDmg += factor * aimed * VolleyRawDamage(
                    shot, RealDefense(w, victim, b.Team), cv.Verses, ctx.RangeParams.MaxDamage);
            }
            CreditNeighbors(ctx, shot, eIdx, factor, true);
        }
    }

    // Step 1: Production pure-data semantic preprocessing
    RunEnemySemanticPreprocess(ctx);

    // Step 2: Build controlled team shooters
    for (int i = 0; i < w.UnitCount; ++i) {
        const RealSimUnit& u = w.Units[i];
        if (!u.Alive || u.Team != team || u.Def->WeaponCount == 0 || u.BeingWarped || u.BeamTarget >= 0) continue;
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
        f.Coord = CoordStruct{ static_cast<int32_t>(u.X), static_cast<int32_t>(u.Y), u.CellLevel * 104 + std::max(0, d.AirHeight) };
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
            rw.SourceType = d.TypeKey;
            rw.Impact.SourceHouse = team;
            rw.Source = f.Ptr;
            if (rw.Rounds > 0) {
                const int shot = hit::Integer(rw.BaseVolleyDmg / rw.Rounds);
                const auto& weapon = d.Weapons[nativeSlot];
                rw.BurstIndex = u.BurstWpnIdx == nativeSlot ? u.BurstIndex : 0;
                rw.Rounds = RemainingShots(weapon.Burst, rw.BurstIndex, weapon.SpacedBurst);
                rw.BaseVolleyDmg = double(rw.Rounds) * (weapon.Promoted ? shot :
                    hit::Launch(shot, hit::Firepower{u.FirepowerMult}));
            } else if (!rw.IsTemporal) {
                rw.BaseVolleyDmg *= u.FirepowerMult;
            }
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
        if (w.UsesWaveTiming() && f.WeaponCount) {
            double rof = f.Weapons[0].EffROF;
            for (int j = 1; j < f.WeaponCount; ++j) rof = std::min(rof, f.Weapons[j].EffROF);
            f.IsReadySoon = u.Rearm <= std::clamp(static_cast<int>(rof * 0.25), 15, 24);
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
    // Match the single-player OrderDispatcher limit for captured battles.
    RunSolveAndDispatch(ctx, frame, w.UsesWaveTiming() ? 20 : 64, ops, tel);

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

constexpr int kWaveStart = 91;
constexpr int kWaveEnd = 1501;
constexpr int kSampleStep = 30;

// The input is exactly one pre-contact sample. Never look ahead into the live trace.
bool ReadOpening(RealArenaWorld& w, FILE* input) noexcept {
    char line[512];
    if (!std::fgets(line, sizeof(line), input) ||
        std::string_view(line) != "id,side,type,x,y,hp,max_hp,cost,ammo,reload,rearm,team_id,way_x,way_y\n") return false;
    int counts[2]{};
    while (std::fgets(line, sizeof(line), input)) {
        std::string_view rest(line);
        if (rest.empty() || rest.back() != '\n') return false;
        rest.remove_suffix(1);
        int a[14]{};
        std::string type;
        for (int i = 0; i < 14; ++i) {
            const auto sep = rest.find(',');
            if ((sep == rest.npos) != (i == 13)) return false;
            const auto field = rest.substr(0, sep);
            if (field.empty()) return false;
            if (i == 2) {
                if (field.size() > 32 || field.find_first_not_of(
                    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") != field.npos) return false;
                type.assign(field);
            } else {
                const char* end = field.data() + field.size();
                const auto num = std::from_chars(field.data(), end, a[i]);
                if (num.ec != std::errc{} || num.ptr != end) return false;
            }
            if (i < 13) rest.remove_prefix(sep + 1);
        }
        const int side = a[1];
        if (side < 0 || side > 1 || ++counts[side] > solver_cfg::kMaxFriends ||
            a[0] <= 0 || a[3] < 0 || a[3] >= 131072 || a[4] < 0 || a[4] >= 131072 ||
            a[5] < 1 || a[5] > a[6] || a[9] < 0 || a[10] < 0 || a[10] > 32767 || a[11] <= 0) return false;
        for (int i = 0; i < w.UnitCount; ++i) {
            if (w.Units[i].SourceId == static_cast<uint32_t>(a[0])) return false;
        }
        const int idx = w.AddUnit(side, type.c_str(), a[3], a[4]);
        if (idx < 0) return false;
        auto& u = w.Units[idx];
        const auto& def = *u.Def;
        if (def.MaxHp != a[6] || def.Cost != a[7] || !def.WeaponCount ||
            (def.MaxAmmo > 0 && (a[8] < 0 || a[8] > def.MaxAmmo))) {
            std::fprintf(stderr, "Wave/rules mismatch: %s\n", type.c_str());
            return false;
        }
        u.SourceId = a[0];
        u.Hp = a[5];
        u.Ammo = a[8];
        u.ReloadTimer = a[9];
        u.Rearm = a[10];
        if ((a[12] == -1) != (a[13] == -1) || a[12] < -1 || a[13] < -1 ||
            a[12] >= 131072 || a[13] >= 131072) return false;
        u.WayX = a[12];
        u.WayY = a[13];
        int s = 0;
        while (s < w.SquadCount && w.Squads[s].Id != a[11]) ++s;
        if (s == w.SquadCount) {
            auto& squad = w.Squads[w.SquadCount++];
            squad.Id = a[11];
            squad.Side = side;
            // One order per squad, issued over a mission scan interval after deployment.
            squad.Start = kWaveStart + 30 + static_cast<int>(w.NextRand() % 60);
        }
        if (w.Squads[s].Side != side) return false;
        u.Squad = s;
    }
    return !std::ferror(input) && counts[0] && counts[1];
}

void WriteWaveSample(const RealArenaWorld& w, FILE* out, int frame) noexcept {
    for (int i = 0; i < w.UnitCount; ++i) {
        const auto& u = w.Units[i];
        if (!u.Alive) continue;
        const auto* target = u.TargetIdx >= 0 ? &w.Units[u.TargetIdx] : nullptr;
        const auto targetId = target && target->Alive && target->Team != u.Team ? target->SourceId : 0u;
        std::fprintf(out, "%d,%u,%d,%s,%.0f,%.0f,%.3f,%.0f,%d,%d,%u\n",
            frame, u.SourceId, u.Team, u.Def->Id.c_str(), u.X, u.Y, u.Hp, u.Def->Cost,
            u.Rearm, u.Ammo, targetId);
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

static void ResetArena(RulesMoDb& db, uint32_t seed, int ownTeam) noexcept {
    // Avoid a second full arena on the 32-bit executable's stack.
    g_rworld.~RealArenaWorld();
    new (&g_rworld) RealArenaWorld{};
    g_rworld.Db = &db;
    g_rworld.RngState = (seed != 0u) ? seed : 1337u;
    g_rworld.Seed = g_rworld.RngState;
    g_rworld.ControlledTeam = ownTeam;
    g_rworld.Ctx.ResetAll();
    g_rworld.Ctx.RangeParams = db.RangeParams();
    db.ApplyToOfflineStub();
    FireControlState::ResetMatch();
}

// A dead target or a former enemy is never a valid fallback destination.
// Scripted squads wait for a new order. Classic arenas can approach another enemy.
static int ResolveMoveGoal(const RealArenaWorld& w, RealSimUnit& u) noexcept {
    int moveGoalIdx = u.TargetIdx;
    if (moveGoalIdx < 0 || !w.Units[moveGoalIdx].Alive || w.Units[moveGoalIdx].Team == u.Team) {
        u.TargetIdx = -1;
        u.BurstIndex = 0;
        if (w.Scripted) return -1;
        moveGoalIdx = -1;
        double bestD = 1e18;
        for (int j = 0; j < w.UnitCount; ++j) {
            const RealSimUnit& e = w.Units[j];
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
    return moveGoalIdx;
}

static ArenaResult SimulateArena(int scenarioIdx, BluePolicy policy, FILE* wave) noexcept {
    const int ownTeam = g_rworld.ControlledTeam;
    const int oppTeam = 1 - ownTeam;

    ArenaResult res{};
    res.ScenarioName = GetRealScenarioName(scenarioIdx);
    res.Policy = policy;
    res.Seed = g_rworld.RngState;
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

    const int end = wave ? kWaveEnd + 1 : kRealMaxFrames;
    GroundTraffic traffic;
    int finalFrame = end;
    for (int frame = wave ? kWaveStart + 1 : 0; frame < end; ++frame) {
        g_rworld.Frame = frame;
        int ownAlive = 0;
        int oppAlive = 0;
        for (int i = 0; i < g_rworld.UnitCount; ++i) {
            RealSimUnit& u = g_rworld.Units[i];
            if (!u.Alive) continue;
            if (u.Team == ownTeam) ++ownAlive;
            else ++oppAlive;

            if (g_rworld.Staged) AdvanceCharge(u);
            if (u.Rearm > 0) --u.Rearm;
            if (u.AimDelay > 0) --u.AimDelay;
            if (u.Def->MaxAmmo > 0 && u.Ammo < u.Def->MaxAmmo) {
                if (u.ReloadTimer > 0) --u.ReloadTimer;
                if (u.ReloadTimer <= 0) {
                    u.Ammo = std::min(u.Def->MaxAmmo, u.Ammo + (g_rworld.UsesWaveTiming() ? u.Def->ReloadAmount : 1));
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
        }
        AdvanceBeams(g_rworld);

        if (!wave && (ownAlive == 0 || oppAlive == 0)) {
            finalFrame = frame;
            break;
        }

        // Step in-flight bullets (exact per-shot damage)
        for (int bi = 0; bi < kRealMaxBullets; ++bi) {
            RealSimBullet& b = g_rworld.Bullets[bi];
            if (!b.Active || b.Created == frame) continue;
            if (g_rworld.Split && b.Wpn->Fragment) {
                if (--b.FramesLeft > 0) continue;
                ReleaseFragments(g_rworld, b);
                b.Active = false;
                ++g_rworld.Stats.Resolved;
                continue;
            }
            const auto* target = b.TargetIdx >= 0 ? &g_rworld.Units[b.TargetIdx] : nullptr;
            const bool physical = g_rworld.FlightModel || b.Fragment;
            const bool due = physical ? b.Path.Advance(*b.Wpn, target && target->Alive,
                                                       target ? target->X : 0, target ? target->Y : 0)
                                      : --b.FramesLeft <= 0;
            if (!due) continue;
            b.Active = false;
            auto& stats = g_rworld.Stats;
            ++stats.Resolved;
            if (target && !target->Alive) ++stats.Lost;
            if (physical && (b.Path.Expired || (target && !target->Alive && target->Def->IsInAir))) continue;
            const double before = stats.Applied;
            DetonateRealPayload(g_rworld, b.Team, b.ShooterIdx, b.TargetIdx, *b.Wpn,
                                b.ShotDamage, physical ? &b.Path : nullptr);
            if (stats.Applied > before) ++stats.Harmful;
            stats.Delayed += stats.Applied - before;
        }

        // Teams can replace a lost objective between solver cycles.
        if (g_rworld.Retaliate) {
            for (int i = 0; i < g_rworld.UnitCount; ++i) AnswerAttack(g_rworld, g_rworld.Units[i]);
        }
        if (g_rworld.Scripted) RunSquadOrders(g_rworld, frame);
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
            } else if (!g_rworld.Scripted) {
                RunRealVanillaAI(g_rworld, ownTeam);
            }
            if (!g_rworld.Scripted) RunRealVanillaAI(g_rworld, oppTeam);
        }

        // Attack-Move & Firing execution
        if (g_rworld.Routing) traffic.Build(g_rworld);
        for (int i = 0; i < g_rworld.UnitCount; ++i) {
            RealSimUnit& u = g_rworld.Units[i];
            u.Moving = false;
            if (!u.Alive || u.EmpFrames > 0 || u.Def->WeaponCount == 0 || u.BeingWarped || u.BeamTarget >= 0) continue;

            if (g_rworld.Scripted && u.WayX >= 0 && frame >= g_rworld.Squads[u.Squad].Start) {
                // Approach waypoint before the attack loop. Keep moving during silent overrides.
                const double distance = Dist2D(u.X, u.Y, u.WayX, u.WayY);
                if (distance <= 256.0) {
                    u.WayX = u.WayY = -1;
                } else {
                    const double step = std::min(distance, ApproachSpeed(u) * u.SpeedMult);
                    u.Moving = step > 0;
                    u.X += step * (u.WayX - u.X) / distance;
                    u.Y += step * (u.WayY - u.Y) / distance;
                }
            }
            const int moveGoalIdx = ResolveMoveGoal(g_rworld, u);
            if (moveGoalIdx < 0) continue;

            const RealSimUnit& goal = g_rworld.Units[moveGoalIdx];
            const int wi = PickRealWeaponIndex(u, goal);
            if (wi < 0 || wi >= u.Def->WeaponCount) continue;
            const RealWeaponDef& wp = ActiveWeapon(g_rworld, u, goal, wi);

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
                if (g_rworld.Scripted && u.Approaching) {
                    u.Approaching = false;
                    u.AimDelay = std::max(u.AimDelay, 4 + static_cast<int>(g_rworld.NextRand() % 12));
                }
                if (u.Rearm <= 0 && u.AimDelay <= 0 &&
                    (!g_rworld.UsesWaveTiming() || !wp.IsMindControl ||
                     (goal.Def->IsMindControllable && goal.MasterUnitIdx < 0 &&
                      (u.Def->InfiniteMindControl || u.ControlledCount < u.Def->MaxControlNodes)))) {
                    FireRealWeapon(g_rworld, i, u.TargetIdx, static_cast<int8_t>(wi));
                }
                // Air units continue their attack run instead of stacking at maximum range.
                if (!g_rworld.Scripted) continue;
                if (u.Def->IsInAir) {
                    if (dist <= effMax * 0.6) continue;
                } else {
                    // Finish the approach while lining up the shot, without
                    // marching stationary shooters toward a target already in range.
                    if (!g_rworld.Routing || u.AimDelay <= 0 || dist <= wp.MinRangeLeptons + 256 ||
                        (u.LastDX == 0 && u.LastDY == 0)) continue;
                }
            }
            if (u.Def->SpeedLeptonsPerFrame > 0.0) {
                const bool backOut = g_rworld.Routing && !u.Def->IsInAir &&
                    dist < wp.MinRangeLeptons && !blocked;
                // Don't drift toward an in-range fallback while waiting for the next scan.
                if (g_rworld.NearestWave && u.TargetIdx < 0 && dist <= effMax && !blocked) continue;
                if (g_rworld.Scripted && (u.WayX >= 0 || (!canFireNow && !backOut && dist <= effMax && !blocked))) continue;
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
                    // Traffic already accounts for obstruction. Do not also
                    // apply the aggregate congestion penalty from the squad model.
                    const bool useAverage = g_rworld.UsesWaveTiming() && (!g_rworld.Routing || u.Def->IsInAir);
                    const double step = (useAverage ? ApproachSpeed(u) : u.Def->SpeedLeptonsPerFrame) * u.SpeedMult;
                    u.Moving = step > 0;
                    if (g_rworld.Routing && !u.Def->IsInAir) {
                        const double direction = backOut ? -1.0 : 1.0;
                        traffic.Step(g_rworld, i, direction * dx / d, direction * dy / d, std::min(step, d));
                    } else {
                        u.X += (dx / d) * std::min(step, d);
                        u.Y += (dy / d) * std::min(step, d);
                    }
                }
            }
        }
        if (g_rworld.Scripted && frame % kRealSolveInterval == 0) SeparateGroundUnits(g_rworld);
        if (g_rworld.Routing) {
            for (int i = 0; i < g_rworld.UnitCount; ++i) {
                auto& u = g_rworld.Units[i];
                if (!u.Alive || u.Def->IsInAir) continue;
                u.LastDX = u.Moving ? u.X - traffic.X[i] : 0;
                u.LastDY = u.Moving ? u.Y - traffic.Y[i] : 0;
            }
        }
        if (wave && (frame - kWaveStart) % kSampleStep == 0) WriteWaveSample(g_rworld, wave, frame);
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

ArenaResult RunRealArenaScenario(RulesMoDb& db, int scenarioIdx, BluePolicy policy,
                                 uint32_t seed, int controlledTeam) noexcept {
    ResetArena(db, seed, controlledTeam == 1 ? 1 : 0);
    g_rworld.Split = true;
    SetupRealScenario(g_rworld, scenarioIdx);
    auto res = SimulateArena(scenarioIdx, policy, nullptr);
    res.Seed = seed ? seed : 1337u;
    return res;
}

bool RunWaveMechanicsTests(RulesMoDb& db) noexcept {
    ResetArena(db, 711u, 0);
    auto& w = g_rworld;
    if (w.AddUnit(0, "E2", 256, 256) < 0 || w.AddUnit(1, "E2", 512, 256) < 0) return false;
    auto& moverTest = w.Units[0];
    moverTest.TargetIdx = 1;
    moverTest.BurstIndex = 1;
    if (ResolveMoveGoal(w, moverTest) != 1 || moverTest.BurstIndex != 1) return false;
    KillRealUnit(w, 1);
    if (ResolveMoveGoal(w, moverTest) != -1 || moverTest.TargetIdx != -1 || moverTest.BurstIndex != 0)
        return false;
    if (w.AddUnit(1, "E2", 1024, 256) < 0 || w.AddUnit(1, "E2", 768, 256) < 0) return false;
    moverTest.TargetIdx = 3;
    w.Units[3].Team = 0;
    if (ResolveMoveGoal(w, moverTest) != 2 || moverTest.TargetIdx != -1) return false;
    w.Scripted = true;
    moverTest.TargetIdx = 3;
    if (ResolveMoveGoal(w, moverTest) != -1 || moverTest.TargetIdx != -1) return false;

    ResetArena(db, 711u, 0);
    w.FlightModel = w.Routing = true;
    if (w.AddUnit(0, "E2", 256, 256) < 0 || w.AddUnit(1, "E2", 1280, 256) < 0 ||
        w.AddUnit(1, "E2", 1280, 384) < 0 || w.AddUnit(0, "E2", 1280, 320) < 0) return false;
    const auto* gun = db.ResolveUnit("PANTHER");
    if (!gun || gun->Weapons[0].FlightSpeed == 0 || !gun->Weapons[0].Guided ||
        w.Units[0].Def->Weapons[0].FlightSpeed != 0) return false;

    RealWeaponDef test = w.Units[0].Def->Weapons[0];
    test.FlightSpeed = 256;
    test.AffectsAllies = false;
    test.SplashRadiusLeptons = 256;
    test.PercentAtMax = 0.5f;
    wave::Flight p;
    const auto launch = [&] { p.Launch(test, 256, 256, 1280, 256, db.Gravity(), 256, 17); };
    launch();
    auto& target = w.Units[1];
    target.X += 512;
    for (int tick = 1; tick <= 4; ++tick) {
        if (p.Advance(test, true, target.X, target.Y) != (tick == 4)) return false;
    }
    if (p.AimX != 1280 || p.AimY != 256) return false;
    // Orphan shot lands at the old aim point. Nearby enemy takes splash, ally is immune.
    KillRealUnit(w, 0);
    DetonateRealPayload(w, 0, 0, 1, test, 24, &p);
    if (target.Hp != target.MaxHp || w.Units[2].Hp >= w.Units[2].MaxHp ||
        w.Units[3].Hp != w.Units[3].MaxHp || w.Stats.PrimaryHit != 0) return false;

    test.Guided = true;
    launch();
    for (int tick = 1; tick <= 6; ++tick) {
        if (p.Advance(test, true, target.X, target.Y) != (tick == 6)) return false;
    }
    if (p.Expired || p.AimX != target.X) return false;
    target.Hp = 1;
    const double before = w.Stats.Applied;
    DetonateRealPayload(w, 0, 0, 1, test, 24, &p);
    if (target.Alive || w.Stats.PrimaryHit != 1 || w.Stats.Applied != before + 1 ||
        w.Stats.Excess <= 0 || w.Stats.Effective != w.Stats.Applied + w.Stats.Excess) return false;

    test.IsInaccurate = true;
    test.ScatterMin = 64;
    test.ScatterMax = 192;
    launch();
    const double r = std::hypot(p.OffsetX, p.OffsetY);
    const auto firstFlight = p;
    launch();
    if (r < 64 || r > 192 || p.AimX != firstFlight.AimX || p.AimY != firstFlight.AimY) return false;

    auto& mover = w.Units[2];
    auto& fixed = w.Units[3];
    mover.X = mover.Y = fixed.Y = 512;
    fixed.X = 670;
    fixed.EmpFrames = 10;
    GroundTraffic traffic;
    traffic.Build(w);
    traffic.Step(w, 2, 1, 0, 20);
    const double step = Dist2D(mover.X, mover.Y, 512, 512);
    if (w.Stats.Detours != 1 || mover.Y == 512 || fixed.X != 670 || step <= 0 || step > 20.001) return false;

    ResetArena(db, 101u, 0);
    w.Split = true;
    if (w.AddUnit(0, "URAGAN", 256, 256) < 0 || w.AddUnit(1, "MAMM", 1792, 256) < 0) return false;
    const auto& punch = w.Units[0].Def->Weapons[0];
    if (!punch.Carrier || !punch.Fragment || punch.Carrier->Damage != 25 ||
        punch.Carrier->WarheadId == punch.WarheadId || punch.Fragment->Damage != 65 ||
        punch.Fragment->WarheadId != punch.WarheadId || punch.Cluster != 2 || punch.Split.Keep != 0.8)
        return false;
    const auto resolved = BuildResolvedWeaponFromReal(punch, 0);
    if (resolved.Split.Count != 2 || resolved.BaseVolleyDmg != resolved.Rounds * 65) return false;
    w.Units[0].FirepowerMult = 2;
    FireRealWeapon(w, 0, 1, 0);
    if (!w.Bullets[0].Active || w.Bullets[0].ShotDamage != 50 || w.Bullets[0].FramesLeft <= 0) return false;
    ReleaseFragments(w, w.Bullets[0]);
    if (w.Stats.Launched != 3 || w.Bullets[1].ShotDamage != 65 || w.Bullets[2].ShotDamage != 65 ||
        !w.Bullets[1].Fragment || !w.Bullets[2].Fragment) return false;

    ResetArena(db, 101u, 0);
    w.Scripted = w.FlightModel = w.RestartReload = w.Split = true;
    if (w.AddUnit(0, "SEITAAD", 0, 0) < 0 || w.AddUnit(1, "E2", 2048, 0) < 0 ||
        w.AddUnit(1, "E2", 2048, 256) < 0 || w.AddUnit(0, "E2", 2048, 128) < 0 ||
        w.AddUnit(0, "COMA", 1536, 0) < 0) return false;
    auto& launcher = w.Units[0];
    launcher.Ammo = 0;
    const auto& missile = launcher.Def->Weapons[1];
    if (!missile.Fragment || missile.Cluster != 12 || missile.Fragment->Damage != 80 ||
        missile.Fragment->Fragment || missile.SplitRange != 768) return false;
    FireRealWeapon(w, 0, 1, 1);
    if (!w.Bullets[0].Active || w.Bullets[0].Wpn != &missile) return false;
    const auto rng = w.RngState;
    w.Frame = 20;
    ReleaseFragments(w, w.Bullets[0]);
    if (w.Stats.Launched != 13 || w.RngState != rng || w.Overflow) return false;
    bool seen[3]{};
    for (int i = 1; i <= 12; ++i) {
        const auto& b = w.Bullets[i];
        if (!b.Active || b.Created != 20 || b.Wpn != missile.Fragment.get()) return false;
        if (b.TargetIdx >= 0) {
            if (b.TargetIdx < 1 || b.TargetIdx > 2 || seen[b.TargetIdx]) return false;
            seen[b.TargetIdx] = true;
        }
    }
    if (!seen[1] || !seen[2]) return false;
    wave::Flight ground{};
    ground.AimX = 2048;
    DetonateRealPayload(w, 0, 0, -1, *missile.Fragment, 80, &ground);
    if (w.Stats.PrimaryHit || w.Stats.Applied <= 0 || w.Units[3].Hp != w.Units[3].MaxHp) return false;
    auto& aircraft = w.Units[4];
    aircraft.ReloadTimer = 2;
    FireRealWeapon(w, 4, 2, 0);
    if (aircraft.Ammo != 7 || aircraft.ReloadTimer != aircraft.Def->ReloadFrames) return false;
    aircraft.Ammo = 0;
    aircraft.ReloadTimer = 7;
    FireRealWeapon(w, 4, 2, 1);
    if (aircraft.Ammo != 0 || aircraft.ReloadTimer != 7) return false;

    ResetArena(db, 109u, 0);
    w.FlightModel = true;
    if (w.AddUnit(0, "PANTHER", 0, 0) < 0 || w.AddUnit(1, "E2", 1024, 0) < 0 ||
        w.AddUnit(0, "MAMM", 256, 0) < 0 || w.AddUnit(1, "JUMPJET", 768, 0) < 0) return false;
    auto& tank = w.Units[0];
    auto& soldier = w.Units[1];
    auto& heavy = w.Units[2];
    auto& jet = w.Units[3];
    const auto& rifle = soldier.Def->Weapons[0];
    constexpr double infantryArmor = static_cast<double>(1.3f);
    if (soldier.Def->WaveArmor != infantryArmor || jet.Def->WaveArmor != infantryArmor ||
        tank.Def->WaveArmor != 1 || heavy.Def->WaveArmor != 1) return false;
    ApplyRealDamage(w, 0, 1, rifle.WarheadId, 16);
    if (soldier.MaxHp - soldier.Hp != 12) return false;
    w.CountryArmor = true;
    ApplyRealDamage(w, 0, 1, rifle.WarheadId, 16);
    ApplyRealDamage(w, 0, 1, missile.Fragment->WarheadId, 80);
    if (soldier.MaxHp - soldier.Hp != 12 + 9 + 15 || soldier.ArmorMult != 1.0) return false;

    if (tank.Def->GroundCycle.size() != 2 || heavy.Def->GroundCycle.size() != 3) return false;
    w.Staged = true;
    tank.Rearm = 1;
    for (int i = 0; i < 209; ++i) AdvanceCharge(tank);
    if (ActiveWeapon(w, tank, soldier, 0).Id != "JagdPanther") return false;
    AdvanceCharge(tank);
    if (ActiveWeapon(w, tank, soldier, 0).Id != "JagdMissile") return false;
    for (int i = 0; i < 70; ++i) AdvanceCharge(tank);
    if (tank.Charge != 0) return false;
    heavy.Charge = 200;
    if (ActiveWeapon(w, heavy, soldier, 0).Id != "ApocStrike" ||
        ActiveWeapon(w, heavy, jet, 1).Id != "ApocMissile") return false;
    AdvanceCharge(heavy);
    if (heavy.Charge != 190 || ActiveWeapon(w, heavy, soldier, 0).Id != "120mmx") return false;

    if (ShotDelay(w, soldier, rifle, -1) != 20) return false;
    w.Cadence = true;
    const auto saved = w.RngState;
    unsigned delays = 0;
    for (int i = 0; i < 32; ++i) {
        const int delay = ShotDelay(w, soldier, rifle, -1);
        const int burst = ShotDelay(w, heavy, heavy.Def->Weapons[0], 0);
        if (delay < 22 || delay > 24 || burst < 3 || burst > 5 ||
            ShotDelay(w, tank, tank.Def->GroundCycle[1].Weapon, 0) != 1) return false;
        delays |= 1u << (delay - 22);
    }
    if (delays != 7 || w.RngState != saved || soldier.Launches != 0) return false;

    // Check actual solver inputs on both sides. Country armor applies to
    // jumpjets even in flight, and must not be folded back into damage twice.
    RunRealSmartFireV2ForTeam(w, 0, 92);
    if (w.Ctx.EnemyCount != 2 || w.Ctx.AllyCount != 2 ||
        w.Ctx.Enemies[0].RealRawHp != soldier.Hp * infantryArmor ||
        w.Ctx.Enemies[1].EffectiveArmorMult != infantryArmor ||
        w.Ctx.Enemies[1].RealRawHp != jet.Hp * infantryArmor ||
        w.Ctx.Allies[0].RealRawHp != tank.Hp) return false;
    RunRealSmartFireV2ForTeam(w, 1, 96);
    if (w.Ctx.Allies[0].RealRawHp != soldier.Hp * infantryArmor ||
        w.Ctx.Allies[0].MaxRawHp != soldier.MaxHp * infantryArmor ||
        w.Ctx.Allies[1].RealRawHp != jet.Hp * infantryArmor || w.Ctx.Enemies[0].EffectiveArmorMult != 1.0) return false;
    w.CountryArmor = false;
    RunRealSmartFireV2ForTeam(w, 0, 100);
    if (w.Ctx.Enemies[1].RealRawHp != jet.Hp || jet.ArmorMult != 1.0) return false;

    ResetArena(db, 127u, 0);
    w.Scripted = w.FlightModel = w.CountryArmor = w.Chain = w.Retaliate = true;
    if (!db.TeamRetaliate() || w.AddUnit(0, "SHOCK", 0, 0) < 0 ||
        w.AddUnit(1, "E2", 1024, 0) < 0 || w.AddUnit(1, "E2", 1200, 0) < 0 ||
        w.AddUnit(0, "E2", 1120, 0) < 0 || w.AddUnit(0, "E2", 3500, 0) < 0 ||
        w.AddUnit(1, "E2", 1320, 0) < 0) return false;
    const auto& child = w.Units[0].Def->Weapons[0].Shrapnel;
    if (!child || child->Shrapnel || child->Damage != 20 || child->RangeLeptons != 256) return false;
    auto& first = w.Units[1];
    auto& second = w.Units[2];
    first.TargetIdx = 4;
    second.TargetIdx = 3;
    FireRealWeapon(w, 0, 1, 0);
    if (first.MaxHp - first.Hp != 48 || second.MaxHp - second.Hp != 15 ||
        w.Stats.Applied != 63 || w.Units[3].Hp != w.Units[3].MaxHp || w.Units[5].Hp != w.Units[5].MaxHp)
        return false;
    AnswerAttack(w, first);
    AnswerAttack(w, second);
    if (first.TargetIdx != 0 || second.TargetIdx != 3 || first.Attacker != -1 || second.Attacker != -1)
        return false;
    KillRealUnit(w, 2);
    FireShrapnel(w, 0, 1, *child);
    if (w.Stats.Applied != 63) return false;

    ResetArena(db, 101u, 0);
    if (w.AddUnit(0, "CLEG", 256, 256) < 0 || w.AddUnit(0, "CLEG", 256, 384) < 0 ||
        w.AddUnit(1, "MAMM", 512, 256) < 0) return false;
    const auto& beam = w.Units[0].Def->Weapons[0];
    if (!beam.IsTemporal || beam.TemporalHealthFactor != 1 || beam.Damage <= 0) return false;
    auto& victim = w.Units[2];
    victim.Hp = 400;
    FireRealWeapon(w, 0, 2, 0);
    FireRealWeapon(w, 1, 2, 0);
    if (!victim.BeingWarped || victim.WarpRemaining != 3999) return false;
    AdvanceBeams(w);
    if (victim.WarpRemaining != 3999 - 2 * beam.Damage) return false;
    KillRealUnit(w, 0);
    AdvanceBeams(w);
    if (victim.WarpRemaining != 3999 - 3 * beam.Damage) return false;
    KillRealUnit(w, 1);
    AdvanceBeams(w);
    if (victim.BeingWarped || victim.WarpRemaining != 10 * victim.MaxHp) return false;

    ResetArena(db, 101u, 0);
    if (w.AddUnit(1, "MAMM", 512, 256) < 0) return false;
    for (int n = 1; n <= 52; ++n) {
        if (w.AddUnit(0, "CLEG", 256, 256 + n) != n) return false;
        FireRealWeapon(w, n, 0, 0);
    }
    auto& saturated = w.Units[0];
    const int startProgress = saturated.WarpRemaining;
    if (saturated.BeamHead != 1 || w.Units[1].BeamNext != 52) return false;
    AdvanceBeams(w);
    if (saturated.WarpRemaining != startProgress - 51 * beam.Damage) return false;
    KillRealUnit(w, 1);
    AdvanceBeams(w);
    return saturated.BeamHead == 52 && saturated.WarpRemaining == startProgress - 102 * beam.Damage;
}

bool RunBenchWave(RulesMoDb& db, const char* opening, const char* trace,
                  uint32_t seed, bool smart, WaveModel model, bool damageEvents) noexcept {
    ResetArena(db, seed, 0);
    g_rworld.TraceDamage = damageEvents;
    // Independent acquisition uses the arena's sticky targets and stops at weapon
    // range. Legacy alone would turn fast guided missiles into instant hits.
    g_rworld.NearestWave = model == WaveModel::Nearest;
    g_rworld.Scripted = model != WaveModel::Legacy && !g_rworld.NearestWave;
    g_rworld.Chain = model == WaveModel::Chain || model == WaveModel::ChainRetaliate;
    const bool respond = model == WaveModel::Retaliate || model == WaveModel::ChainRetaliate;
    g_rworld.Retaliate = respond && db.TeamRetaliate();
    const bool cycle = model == WaveModel::Cycle || g_rworld.NearestWave || g_rworld.Chain || respond;
    g_rworld.Cadence = model == WaveModel::Cadence || cycle;
    g_rworld.Staged = model == WaveModel::Staged || cycle;
    g_rworld.CountryArmor = model == WaveModel::Armor || g_rworld.Cadence || g_rworld.Staged;
    const bool payload = model == WaveModel::Payload || g_rworld.CountryArmor;
    g_rworld.RestartReload = model == WaveModel::Reload || payload;
    g_rworld.Split = model == WaveModel::Split || payload;
    g_rworld.FlightModel = model == WaveModel::Flight || model == WaveModel::Combined ||
                           g_rworld.RestartReload || g_rworld.Split;
    g_rworld.Routing = model == WaveModel::Routing || model == WaveModel::Combined;
    FILE* in = std::fopen(opening, "r");
    const bool ok = in && ReadOpening(g_rworld, in);
    if (in) std::fclose(in);
    std::error_code ec;
    if (!ok || std::filesystem::equivalent(opening, trace, ec)) {
        std::fprintf(stderr, "[ERROR] Invalid wave opening or output path\n");
        return false;
    }
    FILE* out = OpenUtf8FileForWrite(trace);
    if (!out) return false;
    std::fputs("frame,id,side,type,x,y,hp,cost,rearm,ammo,target_id\n", out);
    WriteWaveSample(g_rworld, out, kWaveStart);
    const auto res = SimulateArena(-1, smart ? BluePolicy::SmartFireV2 : BluePolicy::VanillaNearest, out);
    const bool failed = std::ferror(out) != 0 || g_rworld.Overflow;
    if (std::fclose(out) || failed) {
        std::fprintf(stderr, "[ERROR] Wave output failed or arena capacity exceeded\n");
        return false;
    }
    std::printf("Wave units=%d squads=%d retargets=%llu remaining=%d/%d\n",
        g_rworld.UnitCount, g_rworld.SquadCount, res.BlueRetargets, res.BlueAliveCount, res.RedAliveCount);
    const auto& st = g_rworld.Stats;
    std::printf("Physics launched=%d resolved=%d primary=%d lost=%d harmful=%d delayed=%.3f "
                "effective=%.3f applied=%.3f excess=%.3f detours=%d waits=%d\n",
        st.Launched, st.Resolved, g_rworld.FlightModel ? st.PrimaryHit : st.Resolved - st.Lost,
        st.Lost, st.Harmful, st.Delayed,
        st.Effective, st.Applied, st.Excess, st.Detours, st.Waits);
    return true;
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
