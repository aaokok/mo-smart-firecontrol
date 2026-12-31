#include "solver/battlefield_snapshot.h"

#include "bridge/ares_interop.h"
#include "solver/damage_matrix_cache.h"
#include "solver/live_damage.h"
#include "solver/live_payload.h"
#include "solver/impact_forecast.h"
#include "solver/solver_pipeline.h"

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
        const int playerIdx = pPlayer->ArrayIndex;
        if (playerIdx < 0 || static_cast<unsigned int>(playerIdx) >= 24u) {
            return false;
        }
        if (!pCell->Sensors_InclHouse(static_cast<unsigned int>(playerIdx))) {
            return false;
        }
    }
    return true;
}

void PopulateRulesRangeParams(RulesRangeParams& rp, const RulesClass* pRules) noexcept {
    rp = RulesRangeParams{};
    if (!pRules) {
        return;
    }
    if (pRules->MaxDamage > 0) rp.MaxDamage = pRules->MaxDamage;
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
    rp.BallisticScatterLeptons = (pRules->BallisticScatter > 32) ? pRules->BallisticScatter : 256;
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
                const AbstractType rtti = pT->WhatAmI();
                const bool isBld = (rtti == AbstractType::Building);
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
                a.IsAircraft        = rtti == AbstractType::Aircraft;
                a.IsArmedPlayerUnit = (pT->Owner == pPlayer) && isArmed && (pT->FirepowerMultiplier > 0.0);

                a.Defense = ReadHitTarget(pT, pType, rtti, pRules, pPlayer, &a.Coord);
                const double effArm = a.Defense.Scale();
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

        // Mirror vanilla AI passive acquisition: never auto-acquire unarmed enemy buildings
        // (ConYards, power plants, production/tech structures, empty civilian buildings, walls),
        // preserving Engineer captures and concentrating fire on combat units & armed/garrisoned defenses.
        if (isBuilding && !enemyIsArmed) {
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
        e.IsAircraft   = rtti == AbstractType::Aircraft;
        e.IsBuilding   = isBuilding;
        e.IsArmed        = enemyIsArmed;
        e.IsSuicide      = prof.IsSuicideUnit;
        e.IsMissileSpawn = pType->MissileSpawn;
        e.IsOrganic      = pType->Organic;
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

        e.Defense = ReadHitTarget(pT, pType, rtti, pRules, pPlayer, &e.Coord);
        e.EffectiveArmorMult = e.Defense.Scale();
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
        uint8_t ctrlStatus = pT->Berzerk ? ControlBits::Chaos : ControlBits::None;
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
        const auto& bullets = BulletClass::Array;
        for (int i = 0; i < bullets.Count; ++i) {
            BulletClass* pB = bullets.Items[i];
            if (!pB || !pB->IsAlive || pB->InLimbo || pB->Health < 0 || !pB->Target || !pB->WH) {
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
            const auto& target = ctx.Enemies[eIdx];
            // Reserve SHARK's in-flight control effect without deducting nominal damage from HP.
            if (pB->WH->Psychedelic && pB->Owner && IsNavalOnly(pB->Owner->GetTechnoType())) {
                ctx.Enemies[eIdx].ControlStatusMask |= ControlBits::Chaos;
                continue;
            }
            ResolvedWeapon shot{};
            auto* wh = pB->WH;
            shot.Rounds = 1;
            shot.BaseVolleyDmg = hit::Detonation(pB->Health, pB->DamageMultiplier);
            // A carrier forecasts its children once. When it is gone, only
            // the actual child bullets are present in BulletClass::Array.
            auto* owner = pB->Owner;
            if (pB->Type && pB->Type->AirburstWeapon) {
                const auto* child = pB->Type->AirburstWeapon;
                if (child->Damage > 0 && child->Warhead && !child->Warhead->Temporal && !child->Warhead->MindControl) {
                    shot.Split = ReadSplitPattern(pB->Type);
                    if (shot.Split.Count > 0) {
                        wh = child->Warhead;
                        shot.BaseVolleyDmg = child->Damage;
                    }
                }
            }
            const bool typeImmune = owner && owner->Owner == pTgt->Owner && target.Type->TypeImmune &&
                                    owner->GetTechnoType() == target.Type;
            shot.Warhead = wh;
            if (shot.BaseVolleyDmg <= 0) continue;
            shot.Impact = ReadHitWarhead(wh, owner ? owner->Owner : nullptr);
            shot.Source = owner;
            if (!owner || !owner->Owner) shot.Impact.Ext.Enemies = true;
            shot.SplashRadiusLeptons = static_cast<int>(wh->CellSpread * 256.0f);
            shot.PercentAtMax = wh->PercentAtMax;
            shot.AffectsAllies = !owner || !owner->Owner || wh->AffectsAllies;
            const auto cv = DamageMatrixCache::Query(wh, target.ArmorIdx);
            double factor = 1.0;
            {
                // Discount Inaccurate projectiles (e.g. MAMM MTStrike, Buratino, Howitzer, FlakScatter)
                // by geometric scatter-vs-footprint expected hit fraction, and additionally discount
                // unguided arcing/inaccurate shells against actively moving FootClass targets.
                if (BulletTypeClass* pBType = pB->Type) {
                    if (pBType->Inaccurate) {
                        const int32_t spreadLep = static_cast<int32_t>(pB->WH->CellSpread * 256.0f);
                        const float pctAtMax = std::clamp(pB->WH->PercentAtMax, 0.0f, 1.0f);
                        const EnemySnap& tgtE = ctx.Enemies[eIdx];
                        factor *= ComputeInaccurateHitFactor(
                            spreadLep, pctAtMax,
                            tgtE.BuildingRangeBonusLeptons, tgtE.IsBuilding,
                            pBType->FlakScatter, ctx.RangeParams.BallisticScatterLeptons);
                    }
                    if (pBType->ROT == 0 && (pBType->Arcing || pBType->Inaccurate)) {
                        if (auto* pFootTgt = abstract_cast<FootClass*>(pTgt)) {
                            if (pFootTgt->Destination != nullptr && pFootTgt->GetCurrentSpeed() > 0) {
                                factor *= pBType->Inaccurate ? 0.50 : 0.35;
                            }
                        }
                    }
                }
                const bool hasNeighbors = shot.SplashRadiusLeptons > 0 || shot.Split.Count > 0;
                if (hasNeighbors) {
                    const ImpactForecast plan(ctx, shot, target);
                    if (!typeImmune && cv.Valid && cv.Verses > 0 && shot.Impact.Affects(target.Defense, shot.AffectsAllies)) {
                        ctx.Enemies[eIdx].IncomingRawDmg += plan.CenterShots() * factor * VolleyRawDamage(
                            shot, target.Defense, cv.Verses, ctx.RangeParams.MaxDamage);
                    }
                    CreditNeighbors(ctx, plan, eIdx, factor, true);
                } else if (!typeImmune && cv.Valid && cv.Verses > 0 && shot.Impact.Affects(target.Defense, shot.AffectsAllies)) {
                    ctx.Enemies[eIdx].IncomingRawDmg += factor * VolleyRawDamage(
                        shot, target.Defense, cv.Verses, ctx.RangeParams.MaxDamage);
                }
            }
        }
    }

    // Resolve MindControlledBy / SpawnOwner indices once all enemies are in EnemyPtrMap
    for (int i = 0; i < ctx.EnemyCount; ++i) {
        EnemySnap& e = ctx.Enemies[i];
        e.MasterIdx = (e.Ptr && e.Ptr->MindControlledBy)
            ? static_cast<int16_t>(ctx.FindEnemyIndexFast(e.Ptr->MindControlledBy))
            : static_cast<int16_t>(-1);
        e.CarrierIdx = (e.Ptr && e.Ptr->SpawnOwner)
            ? static_cast<int16_t>(ctx.FindEnemyIndexFast(e.Ptr->SpawnOwner))
            : static_cast<int16_t>(-1);
    }

    // ========================================================================
    // STEP 1: Enemy Semantic Preprocessing O(M) (shared pure-data pipeline)
    // ========================================================================
    RunEnemySemanticPreprocess(ctx);
}

} // namespace sfc
