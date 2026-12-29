#include "arena/real_arena_internal.h"

#include "control/fire_control_state.h"
#include "solver/impact_forecast.h"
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
#include <string>
#include <string_view>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace sfc::sim {
namespace {

RealArenaWorld g_rworld{};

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

} // namespace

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

namespace {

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

void ResetRealArena(RulesMoDb& db, uint32_t seed, int ownTeam) noexcept {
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


RealArenaWorld& GetRealArenaWorld() noexcept {
    return g_rworld;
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
    ResetRealArena(db, seed, controlledTeam == 1 ? 1 : 0);
    g_rworld.Split = true;
    SetupRealScenario(g_rworld, scenarioIdx);
    auto res = SimulateArena(scenarioIdx, policy, nullptr);
    res.Seed = seed ? seed : 1337u;
    return res;
}

bool RunBenchWave(RulesMoDb& db, const char* opening, const char* trace,
                  uint32_t seed, bool smart, WaveModel model, bool damageEvents) noexcept {
    ResetRealArena(db, seed, 0);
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
