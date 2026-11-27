#include "solver/battlefield_snapshot.h"

#include "bridge/ares_interop.h"
#include "solver/damage_matrix_cache.h"

#include <BuildingClass.h>
#include <BuildingTypeClass.h>
#include <BulletClass.h>
#include <BulletTypeClass.h>
#include <CaptureManagerClass.h>
#include <CellClass.h>
#include <FootClass.h>
#include <RulesClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <TemporalClass.h>
#include <WarheadTypeClass.h>

#include <algorithm>
#include <cmath>

namespace sfc {
namespace {

using namespace solver_cfg;

// Note: YR / MO 3.3.6 does not gate weapon targeting by fog-of-war/shroud;
// only true cloak visibility (cloaked enemies outside player's sensors) is checked.
bool IsVisibleToPlayer(TechnoClass* pEnemy, HouseClass* pPlayer) noexcept {
    if (!pEnemy || !pPlayer) {
        return false;
    }
    if (pEnemy->CloakState == CloakState::Cloaked) {
        CellClass* pCell = pEnemy->GetCell();
        if (!pCell) {
            return false;
        }
        const auto playerIdx = static_cast<unsigned int>(pPlayer->ArrayIndex);
        if (!pCell->Sensors_InclHouse(playerIdx)) {
            return false;
        }
    }
    return true;
}

bool IsVetOrElite(const TechnoClass* pUnit) noexcept {
    return pUnit && (pUnit->Veterancy.IsVeteran() || pUnit->Veterancy.IsElite());
}

double ComputeEffArmorMult(const TechnoClass* pUnit, const RulesClass* pRules) noexcept {
    double arm = pUnit->ArmorMultiplier;
    if (pUnit->Owner && pUnit->Owner->ArmorMultiplier > 0.0) {
        arm *= pUnit->Owner->ArmorMultiplier;
    }
    if (pRules && IsVetOrElite(pUnit) && pRules->VeteranArmor > 0.0) {
        arm *= pRules->VeteranArmor;
    }
    return (arm > 0.01) ? arm : 0.01;
}

bool IsMasterReachableForRescue(const SolverContext& ctx, int masterIdx) noexcept {
    if (masterIdx < 0 || ctx.AllyCount <= 0) {
        return false;
    }
    const CoordStruct& mc = ctx.Enemies[masterIdx].Coord;
    constexpr int64_t kRescueRadiusSq =
        static_cast<int64_t>(kRescueRadiusLeptons) * static_cast<int64_t>(kRescueRadiusLeptons);
    int bx0 = 0, bx1 = 0, by0 = 0, by1 = 0;
    ctx.AllyGrid.ComputeQueryRange(mc.X, mc.Y, kRescueRadiusLeptons, bx0, bx1, by0, by1);
    for (int by = by0; by <= by1; ++by) {
        for (int bx = bx0; bx <= bx1; ++bx) {
            for (int16_t aIdx = ctx.AllyGrid.BucketHead(bx, by); aIdx >= 0; aIdx = ctx.AllyGrid.NextItem(aIdx)) {
                const AllySnap& a = ctx.Allies[aIdx];
                if (!a.IsArmedPlayerUnit) {
                    continue;
                }
                const int64_t dx = static_cast<int64_t>(a.Coord.X) - static_cast<int64_t>(mc.X);
                const int64_t dy = static_cast<int64_t>(a.Coord.Y) - static_cast<int64_t>(mc.Y);
                if (dx * dx + dy * dy <= kRescueRadiusSq) {
                    return true;
                }
            }
        }
    }
    return false;
}

void PopulateRulesRangeParams(RulesRangeParams& rp, const RulesClass* pRules) noexcept {
    rp = RulesRangeParams{};
    if (!pRules) {
        return;
    }
    rp.ElevationIncrement = (pRules->ElevationIncrement > 0) ? pRules->ElevationIncrement : 1;
    rp.ElevationIncrementBonus = (pRules->ElevationIncrementBonus > 0.0) ? pRules->ElevationIncrementBonus : 0.0;
    rp.ElevationBonusCap = (pRules->ElevationBonusCap > 0.0) ? pRules->ElevationBonusCap : 0.0;
    rp.MaxElevBonusLeptons = static_cast<int32_t>(rp.ElevationBonusCap * 256.0);
    rp.BunkerRangeBonusLeptons = (pRules->BunkerWeaponRangeBonus > 0) ? (pRules->BunkerWeaponRangeBonus << 8) : 0;
    rp.OpenToppedRangeBonusLeptons = (pRules->OpenToppedRangeBonus > 0) ? (pRules->OpenToppedRangeBonus << 8) : 0;
    rp.OpenToppedDamageMult = (pRules->OpenToppedDamageMultiplier > 0.05f) ? pRules->OpenToppedDamageMultiplier : 1.0f;
    if (pRules->OverloadCount.Count > 0 && pRules->OverloadCount.Items[0] > 0) {
        rp.OverloadSafeCount = pRules->OverloadCount.Items[0];
    }
    rp.RadSiteWarhead = pRules->RadSiteWarhead;
    rp.RadLevelFactor = (pRules->RadLevelFactor > 0.0) ? pRules->RadLevelFactor : 0.2;

    // Exact 32-level integer LUT mirroring TechnoClass::Elevation_Distance / Elevation_Range_Bonus (techno.cpp:1488-1517).
    // Note: Direct weapons ALWAYS receive the 3D slant component sqrt(rangeBonus^2 + (104*lvl)^2) even when rangeBonus == 0.
    for (int lvl = 0; lvl < kElevLutSize; ++lvl) {
        int64_t rangeBonus = 0;
        if (lvl > 0 && rp.ElevationIncrementBonus > 0.0 && rp.ElevationBonusCap > 0.0) {
            const double rawBonus = static_cast<double>(lvl / rp.ElevationIncrement) * rp.ElevationIncrementBonus;
            const double bonusCells = (rawBonus < rp.ElevationBonusCap) ? rawBonus : rp.ElevationBonusCap;
            rangeBonus = static_cast<int64_t>(static_cast<int32_t>(bonusCells)) << 8;
        }
        rp.ElevBonusArcing[lvl] = static_cast<int32_t>(rangeBonus);
        const int64_t h = static_cast<int64_t>(lvl) * kLevelLeptonHeight;
        rp.ElevBonusDirect[lvl] = (lvl > 0)
            ? static_cast<int32_t>(std::sqrt(static_cast<double>(rangeBonus * rangeBonus + h * h)))
            : 0;
    }
}

} // namespace

void BuildBattlefieldSnapshot(
    SolverContext& ctx,
    HouseClass* pPlayer,
    RulesClass* pRules) noexcept {
    const auto& technos = TechnoClass::Array;

    // ========================================================================
    // STEP 0: Single-pass Enemy + Ally snapshot + dual 8 KB L1 SpatialGrids
    // ========================================================================
    PopulateRulesRangeParams(ctx.RangeParams, pRules);

    ctx.EnemyCount = 0;
    ctx.AllyCount = 0;
    ctx.MaxBuildingRangeBonus = 0;
    ctx.LowestGroundZ = 0x7FFFFFFF;
    ctx.SampleGroundEnemy = nullptr;
    ctx.SampleAirEnemy = nullptr;
    ctx.EnemyGrid.Clear();
    ctx.AllyGrid.Clear();
    ctx.ClearEnemyPtrMap();

    TechnoClass* pFallbackGroundEnemy = nullptr;
    TechnoClass* pFallbackAirEnemy = nullptr;

    for (int i = 0; i < technos.Count; ++i) {
        TechnoClass* pT = technos.Items[i];
        if (!pT || !pT->IsAlive || pT->InLimbo || pT->Health <= 0 || !pT->Owner) {
            continue;
        }
        TechnoTypeClass* pType = pT->GetTechnoType();
        if (!pType) {
            continue;
        }

        // Friendly / Allied units -> populate AllyGrid for AOE friendly-fire awareness & MC rescue proximity
        if (pT->Owner == pPlayer || pPlayer->IsAlliedWith(pT->Owner)) {
            if (ctx.AllyCount < kMaxAllies) {
                const UnitProfile& prof = UnitProfileCache::GetOrBuild(pType);
                const bool isBld = (pT->WhatAmI() == AbstractType::Building);
                const bool hasOccupants = isBld && (static_cast<BuildingClass*>(pT)->Occupants.Count > 0);
                const bool isArmed = prof.HasAnyWeapon || hasOccupants || (prof.IsOpenTopped && pT->Passengers.NumPassengers > 0);
                const bool isUnarmedBldg = isBld && !isArmed;
                if (isUnarmedBldg && ctx.AllyCount >= kUnarmedBuildingSoftCap) {
                    continue;
                }
                const int16_t aIdx = static_cast<int16_t>(ctx.AllyCount++);
                AllySnap& a = ctx.Allies[aIdx];
                a = AllySnap{};
                a.Ptr               = pT;
                a.Coord             = pT->GetCoords();
                a.ArmorIdx          = static_cast<uint32_t>(pType->Armor);
                a.IsInAir           = pT->IsInAir();
                a.IsArmedPlayerUnit = (pT->Owner == pPlayer) && isArmed && (pT->FirepowerMultiplier > 0.0);

                const double effArm = ComputeEffArmorMult(pT, pRules);
                a.RealRawHp = static_cast<double>(pT->Health) * effArm;
                if (a.RealRawHp < 1.0) {
                    a.RealRawHp = 1.0;
                }
                const double maxBase = (pType->Strength > 0) ? static_cast<double>(pType->Strength) : static_cast<double>(pT->Health);
                a.MaxRawHp = std::max(a.RealRawHp, maxBase * effArm);
                const double cost = (pType->Cost > 0) ? static_cast<double>(pType->Cost)
                    : ((pType->Soylent > 0) ? static_cast<double>(pType->Soylent) : 200.0);
                const double liveThreat = isArmed
                    ? (static_cast<double>(prof.StaticThreatDPS) * std::max(0.0, pT->FirepowerMultiplier))
                    : 0.0;
                a.TargetValue = (cost * 0.01 + liveThreat * 0.35) * (isUnarmedBldg ? kBuildingDiscount : 1.0);
                if (a.TargetValue < 0.5) {
                    a.TargetValue = 0.5;
                }
                ctx.AllyGrid.Insert(aIdx, a.Coord.X, a.Coord.Y);
            }
            continue;
        }

        if (ctx.EnemyCount >= kMaxEnemies) {
            continue;
        }
        if (!IsHostileToPlayer(pT, pPlayer)) {
            continue;
        }
        // Hard skip Iron Curtain / Force Shield / extreme 99x invulnerability shells
        if (pT->IsIronCurtained() || pT->ArmorMultiplier >= kInvulnArmorThreshold) {
            continue;
        }
        if (!IsVisibleToPlayer(pT, pPlayer)) {
            continue;
        }

        const UnitProfile& prof = UnitProfileCache::GetOrBuild(pType);
        const AbstractType rtti = pT->WhatAmI();
        const bool isBuilding = (rtti == AbstractType::Building);
        const int occupantCount = isBuilding ? static_cast<BuildingClass*>(pT)->Occupants.Count : 0;
        const bool hasPassengers = prof.IsOpenTopped && (pT->Passengers.NumPassengers > 0);
        const bool enemyIsArmed = prof.HasAnyWeapon || (occupantCount > 0) || hasPassengers;

        if (isBuilding && !enemyIsArmed && ctx.EnemyCount >= kUnarmedBuildingSoftCap) {
            continue;
        }
        const int16_t eIdx = static_cast<int16_t>(ctx.EnemyCount++);
        EnemySnap& e = ctx.Enemies[eIdx];
        e = EnemySnap{};
        e.Ptr          = pT;
        e.Type         = pType;
        e.Coord        = pT->GetCoords();
        e.UniqueId     = static_cast<uint32_t>(pT->UniqueID);
        e.ArmorIdx     = static_cast<uint32_t>(pType->Armor);
        e.IsInAir      = pT->IsInAir();
        e.IsBuilding   = isBuilding;
        e.IsArmed      = enemyIsArmed;
        e.IsSuicide    = prof.IsSuicideUnit;
        e.IsOrganic    = pType->Organic;
        e.IsUnnatural  = pType->Unnatural;
        e.IsUnderwater = pType->Underwater;
        e.IsHover      = (pType->SpeedType == SpeedType::Hover);

        if (!e.IsInAir) {
            if (e.Coord.Z < ctx.LowestGroundZ) {
                ctx.LowestGroundZ = e.Coord.Z;
            }
            if (CellClass* pCell = pT->GetCell()) {
                const int lvl = static_cast<int>(pCell->Level) + (pT->OnBridge ? CellClass::BridgeLevels : 0);
                e.CellLevel = static_cast<int8_t>(std::clamp(lvl, 0, kElevLutSize - 1));
                e.IsOnWater = !pT->OnBridge &&
                    (pCell->LandType == LandType::Water || pCell->LandType == LandType::Beach);
            }
        }
        if (isBuilding) {
            auto* pBld = static_cast<BuildingClass*>(pT);
            if (pBld->Type) {
                e.BuildingRangeBonusLeptons =
                    (static_cast<int32_t>(pBld->Type->GetFoundationHeight(false)) +
                     static_cast<int32_t>(pBld->Type->GetFoundationWidth())) << 6;
                if (e.BuildingRangeBonusLeptons > ctx.MaxBuildingRangeBonus) {
                    ctx.MaxBuildingRangeBonus = e.BuildingRangeBonusLeptons;
                }
            }
        }

        e.EffectiveArmorMult = ComputeEffArmorMult(pT, pRules);
        e.RealRawHp = static_cast<double>(pT->Health) * e.EffectiveArmorMult;
        if (e.RealRawHp < 1.0) {
            e.RealRawHp = 1.0;
        }
        e.EstRawHp = e.RealRawHp;
        e.HealthRatio = (pType->Strength > 0)
            ? std::clamp(static_cast<float>(pT->Health) / static_cast<float>(pType->Strength), 0.0f, 1.0f)
            : 1.0f;
        e.BaseCost = (pType->Cost > 0) ? static_cast<double>(pType->Cost)
            : ((pType->Soylent > 0) ? static_cast<double>(pType->Soylent) : 200.0);

        // Live threat & existing control debuff status (zero engine calls in Step 3!)
        const auto aresExt = AresInterop::ReadTechnoExt(pT);
        uint8_t ctrlStatus = ControlBits::None;
        if (pT->EMPLockRemaining > 0) {
            ctrlStatus |= ControlBits::Emp;
        }
        if (pT->ArmorMultiplier < 0.85) {
            ctrlStatus |= ControlBits::ArmorShred;
        }
        if (pT->FirepowerMultiplier <= 0.50 || (aresExt.Valid && aresExt.DisableWeaponRemaining > 0)) {
            ctrlStatus |= ControlBits::FirepowerDown;
        }
        if (auto* pFootE = abstract_cast<FootClass*>(pT)) {
            if (pFootE->SpeedMultiplier <= 0.55) {
                ctrlStatus |= ControlBits::SpeedDown;
            }
        }
        e.ControlStatusMask = ctrlStatus;

        const bool disabled =
            pT->EMPLockRemaining > 0 ||
            pT->Deactivated ||
            pT->BeingWarpedOut ||
            pT->FirepowerMultiplier <= 0.0 ||
            (aresExt.Valid && (aresExt.DisableWeaponRemaining > 0 || aresExt.DriverKilled));

        if (!disabled && enemyIsArmed) {
            double staticDps = static_cast<double>(prof.StaticThreatDPS);
            if (occupantCount > 0 && staticDps < 30.0 * occupantCount) {
                staticDps = 30.0 * occupantCount;
            } else if (hasPassengers && staticDps < 45.0) {
                staticDps = 45.0;
            }
            e.LiveThreat = staticDps * pT->FirepowerMultiplier;
        } else {
            e.LiveThreat = 0.0;
        }

        // Pre-snapshot scalar CaptureManager::CanCapture eligibility (mirrors capturemanager.cpp:106-135)
        const bool inBunkerAsUnit = (pT->BunkerLinkedItem != nullptr && rtti == AbstractType::Unit);
        const bool isBuildingAnim = (pT->CurrentMission == Mission::Construction || pT->CurrentMission == Mission::Selling);
        e.IsMindControllable =
            !pType->ImmuneToPsionics &&
            !inBunkerAsUnit &&
            !pT->IsMindControlled() &&
            (pT->MindControlledByHouse == nullptr) &&
            !isBuildingAnim;

        // Pre-snapshot TemporalClass eligibility & remaining warp time (mirrors temporal.cpp:415-457)
        e.IsWarpable = pType->Warpable;
        if (pT->TemporalTargetingMe != nullptr) {
            e.IsBeingWarped = true;
            e.WarpRemaining = std::max(1, pT->TemporalTargetingMe->WarpRemaining);
        } else {
            e.WarpRemaining = (pType->Strength > 0) ? (pType->Strength * 10) : (pT->Health * 10);
        }

        // Mind-controlled player/ally hostage identification
        if (pT->MindControlledBy && pT->MindControlledBy->CaptureManager) {
            HouseClass* pOrig = pT->MindControlledBy->CaptureManager->GetOriginalOwner(pT);
            if (pOrig && (pOrig == pPlayer || pPlayer->IsAlliedWith(pOrig))) {
                e.IsHostage = true;
            }
        }

        ctx.InsertEnemyPtr(pT, eIdx);
        ctx.EnemyGrid.Insert(eIdx, e.Coord.X, e.Coord.Y);

        if (!e.IsHostage) {
            if (e.IsInAir && !ctx.SampleAirEnemy) {
                ctx.SampleAirEnemy = pT;
            } else if (!e.IsInAir && !ctx.SampleGroundEnemy) {
                ctx.SampleGroundEnemy = pT;
            }
        } else {
            if (e.IsInAir && !pFallbackAirEnemy) {
                pFallbackAirEnemy = pT;
            } else if (!e.IsInAir && !pFallbackGroundEnemy) {
                pFallbackGroundEnemy = pT;
            }
        }
    }

    if (!ctx.SampleGroundEnemy) {
        ctx.SampleGroundEnemy = pFallbackGroundEnemy;
    }
    if (!ctx.SampleAirEnemy) {
        ctx.SampleAirEnemy = pFallbackAirEnemy;
    }

    // Step 0b: Scan in-flight BulletClass::Array (KEEP Owner == nullptr orphan bullets!)
    if (ctx.EnemyCount > 0) {
        const double maxDmgCapBase = (pRules && pRules->MaxDamage > 0) ? static_cast<double>(pRules->MaxDamage) : 1000.0;
        const auto& bullets = BulletClass::Array;
        for (int i = 0; i < bullets.Count; ++i) {
            BulletClass* pB = bullets.Items[i];
            if (!pB || !pB->IsAlive || pB->InLimbo || pB->Health <= 0 || !pB->Target || !pB->WH) {
                continue;
            }
            auto* pTgt = abstract_cast<TechnoClass*>(pB->Target);
            if (!pTgt) {
                continue;
            }
            const int eIdx = ctx.FindEnemyIndexFast(pTgt);
            if (eIdx < 0) {
                continue;
            }
            const CachedVerses cv = DamageMatrixCache::Query(pB->WH, ctx.Enemies[eIdx].ArmorIdx);
            if (cv.Valid && cv.Verses > 0.0f) {
                double incoming = static_cast<double>(pB->Health) * static_cast<double>(cv.Verses);
                // Discount unguided (ROT==0) arcing/inaccurate shells against actively moving FootClass targets
                if (BulletTypeClass* pBType = pB->Type) {
                    if (pBType->ROT == 0 && (pBType->Arcing || pBType->Inaccurate)) {
                        if (auto* pFootTgt = abstract_cast<FootClass*>(pTgt)) {
                            if (pFootTgt->Destination != nullptr && pFootTgt->GetCurrentSpeed() > 0) {
                                incoming *= 0.35;
                            }
                        }
                    }
                }
                const double cap = maxDmgCapBase * ctx.Enemies[eIdx].EffectiveArmorMult;
                if (incoming > cap) {
                    incoming = cap;
                }
                ctx.Enemies[eIdx].IncomingRawDmg += incoming;
            }
        }
    }

    // ========================================================================
    // STEP 1: Enemy Semantic Preprocessing O(M)
    // ========================================================================
    for (int i = 0; i < ctx.EnemyCount; ++i) {
        EnemySnap& e = ctx.Enemies[i];
        e.EstRawHp = e.RealRawHp - e.IncomingRawDmg;
        if (e.EstRawHp < 0.0) {
            e.EstRawHp = 0.0;
        }

        double roleMult = 1.0;
        e.Tier = 1;

        if (e.IsBuilding && !e.IsArmed) {
            roleMult = kBuildingDiscount;
            e.Tier = 2;
        }
        if (e.IsSuicide) {
            roleMult = 2.2;
            e.Tier = 0; // Kill-now priority for approaching suicide units
        }
        if (e.IsHostage) {
            const int masterIdx = e.Ptr->MindControlledBy ? ctx.FindEnemyIndexFast(e.Ptr->MindControlledBy) : -1;
            if (IsMasterReachableForRescue(ctx, masterIdx)) {
                roleMult = e.IsArmed ? kArmedHostageMult : kUnarmedHostageMult;
                e.Tier = 2;
            } else {
                roleMult *= 0.75;
            }
        }

        // Spawned free drones: discount when carrier is alive on field.
        // Skip Tier 0 critical threats and one-shot MissileSpawn rockets (V3/DMISL/CMISL retain SpawnOwner in flight!).
        if (e.Tier != 0 && e.Ptr->SpawnOwner != nullptr && !(e.Type && e.Type->MissileSpawn)) {
            const int carrierIdx = ctx.FindEnemyIndexFast(e.Ptr->SpawnOwner);
            if (carrierIdx >= 0) {
                roleMult *= 0.30;
                e.Tier = 2;
            }
        }

        e.TargetValue = (e.BaseCost * 0.01 + e.LiveThreat * 0.35) * roleMult;
        if (e.TargetValue < 0.5) {
            e.TargetValue = 0.5;
        }
    }

    // Mind-control hostage bounty redirection -> elevate reachable MindControlledBy master to Tier 0!
    for (int i = 0; i < ctx.EnemyCount; ++i) {
        const EnemySnap& hostage = ctx.Enemies[i];
        if (!hostage.IsHostage || hostage.Tier < 2 || !hostage.Ptr->MindControlledBy) {
            continue;
        }
        const int masterIdx = ctx.FindEnemyIndexFast(hostage.Ptr->MindControlledBy);
        if (masterIdx >= 0) {
            EnemySnap& master = ctx.Enemies[masterIdx];
            master.IsHostageMaster = true;
            master.Tier = 0;
            const double hostageCost = (hostage.BaseCost > 0.0) ? hostage.BaseCost : 500.0;
            const double bounty = 1.5 * (hostageCost * 0.01 + hostage.LiveThreat * 0.35);
            master.TargetValue += bounty;
            if (master.TargetValue < 40.0) {
                master.TargetValue = 40.0;
            }
        }
    }

    // Initialize AllocHp & AlreadyLethal by Tier
    for (int i = 0; i < ctx.EnemyCount; ++i) {
        EnemySnap& e = ctx.Enemies[i];
        if (e.Tier == 0) {
            const double floorHp = e.RealRawHp * kTier0MinRealHpRatio;
            const double baseHp = (e.EstRawHp > floorHp) ? e.EstRawHp : floorHp;
            e.AllocHp = baseHp * kSafetyTier0;
            e.AlreadyLethal = false;
        } else {
            if (e.EstRawHp <= 0.0) {
                e.AllocHp = 0.0;
                e.AlreadyLethal = true;
            } else {
                const double safety = (e.Tier == 1) ? kSafetyTier1 : kSafetyTier2;
                e.AllocHp = e.EstRawHp * safety;
                e.AlreadyLethal = false;
            }
        }
    }
}

} // namespace sfc
