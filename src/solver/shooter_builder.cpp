#include "solver/shooter_builder.h"

#include "bridge/ares_interop.h"
#include "control/order_dispatcher.h"
#include "solver/target_scoring.h"

#include <AircraftClass.h>
#include <BuildingClass.h>
#include <BulletTypeClass.h>
#include <CaptureManagerClass.h>
#include <FootClass.h>
#include <InfantryClass.h>
#include <Interfaces.h>
#include <RulesClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <TemporalClass.h>
#include <UnitClass.h>
#include <UnitTypeClass.h>
#include <WarheadTypeClass.h>
#include <WeaponTypeClass.h>

#include <algorithm>

namespace sfc {
namespace {

using namespace solver_cfg;

bool IsMissionBlockedForAuto(Mission m) noexcept {
    switch (m) {
    case Mission::Sleep:
    case Mission::Enter:
    case Mission::Capture:
    case Mission::Eaten:
    case Mission::Harvest:
    case Mission::Return:
    case Mission::Stop:
    case Mission::Unload:
    case Mission::Sabotage:
    case Mission::Construction:
    case Mission::Selling:
    case Mission::Repair:
    case Mission::Missile:
    case Mission::Harmless:
    case Mission::Open:
    case Mission::Wait:
        return true;
    default:
        return false;
    }
}

bool IsVetOrElite(const TechnoClass* pUnit) noexcept {
    return pUnit && (pUnit->Veterancy.IsVeteran() || pUnit->Veterancy.IsElite());
}

// Pure read-only ROF calculation (NEVER call TechnoClass::GetROF which advances ScenarioClass::Random!)
double ComputeReadOnlyROF(
    const TechnoClass* pUnit,
    const WeaponTypeClass* pWpn,
    const AresTechnoExtInfo& aresExt,
    const RulesClass* pRules) noexcept {
    if (!pWpn) {
        return 30.0;
    }
    double rof = (pWpn->ROF > 0) ? static_cast<double>(pWpn->ROF) : 15.0;
    if (pUnit->Owner && pUnit->Owner->ROFMultiplier > 0.05) {
        rof *= pUnit->Owner->ROFMultiplier;
    }
    if (pRules && IsVetOrElite(pUnit) && pRules->VeteranROF > 0.05) {
        rof *= pRules->VeteranROF;
    }
    if (aresExt.Valid && aresExt.ROFMultiplier > 0.05) {
        rof *= aresExt.ROFMultiplier;
    }
    return (rof >= 1.0) ? rof : 1.0;
}

double ComputeEffFirepower(const TechnoClass* pUnit, const RulesClass* pRules) noexcept {
    double fp = pUnit->FirepowerMultiplier;
    if (fp <= 0.0) {
        return 0.0;
    }
    if (pUnit->Owner && pUnit->Owner->FirepowerMultiplier > 0.0) {
        fp *= pUnit->Owner->FirepowerMultiplier;
    }
    if (pRules && IsVetOrElite(pUnit) && pRules->VeteranCombat > 0.0) {
        fp *= pRules->VeteranCombat;
    }
    return fp;
}

void FillWeaponProjectileAndRange(
    ResolvedWeapon& rw,
    WeaponTypeClass* pRangeWpn,
    WeaponTypeClass* pEvalWpn,
    int8_t slotIdx,
    bool isLandNotOk) noexcept {
    const int rawMax = (pRangeWpn->Range > 0) ? pRangeWpn->Range : pEvalWpn->Range;
    const int minRng = (pRangeWpn->MinimumRange > 0) ? pRangeWpn->MinimumRange : 0;
    const int margin = (rawMax <= 384) ? (rawMax / 4) : kDefaultRangeMarginLeptons;
    const int effMax = (rawMax > margin) ? (rawMax - margin) : rawMax;
    if (rawMax <= 0 || effMax <= minRng) {
        rw.EvalWeapon = nullptr;
        return;
    }

    rw.EvalWeapon    = pEvalWpn;
    rw.MinRange      = minRng;
    rw.EffMaxRange   = effMax;
    rw.MinRangeSq    = static_cast<int64_t>(minRng) * static_cast<int64_t>(minRng);
    rw.EffMaxRangeSq = static_cast<int64_t>(effMax) * static_cast<int64_t>(effMax);
    rw.SlotIdx       = slotIdx;
    rw.OmniFire      = pRangeWpn->OmniFire || pEvalWpn->OmniFire;

    if (BulletTypeClass* pProj = pEvalWpn->Projectile) {
        // Engine quirk (techno.cpp:3017-3042): TechnoClass::Can_Fire ONLY checks Bullet->AG when target is a
        // non-Techno cell/terrain object; against ground TechnoClass* targets it checks LandTargeting != Land_Not_OK!
        // MO [CRYO] sets AG=no & AA=no on InvisibleCryo/CryobeamIP solely to block Ctrl+Click ground pre-charging,
        // whereas pure AA weapons have AA=yes & AG=no. Allow ground Techno targeting when AG=yes OR (AG=no && AA=no).
        const bool projAllowsGroundTechno = pProj->AG || !pProj->AA;
        rw.CanAA              = pProj->AA;
        rw.CanAG              = !isLandNotOk && projAllowsGroundTechno;
        rw.IsArcing           = pProj->Arcing;
        rw.SubjectToElevation = pProj->SubjectToElevation;
        rw.SubjectToObstacles = pProj->SubjectToCliffs || pProj->SubjectToWalls || pProj->Arcing;
    } else {
        rw.CanAA              = false;
        rw.CanAG              = !isLandNotOk;
        rw.IsArcing           = false;
        rw.SubjectToElevation = false;
        rw.SubjectToObstacles = false;
    }
}

void FillResolvedWeapon(
    ResolvedWeapon& rw,
    WeaponTypeClass* pRangeWpn,
    WeaponTypeClass* pEvalWpn,
    int8_t slotIdx,
    const TechnoClass* pUnit,
    TechnoTypeClass* pType,
    double effFirepower,
    bool isLandNotOk,
    const AresTechnoExtInfo& aresExt,
    const RulesClass* pRules) noexcept {
    rw = ResolvedWeapon{};
    if (!pRangeWpn || !pEvalWpn || !pEvalWpn->Warhead || pEvalWpn->Damage <= 0 || pEvalWpn->Suicide) {
        return;
    }
    if (pEvalWpn->Warhead->MindControl || pEvalWpn->Warhead->Temporal) {
        return;
    }

    FillWeaponProjectileAndRange(rw, pRangeWpn, pEvalWpn, slotIdx, isLandNotOk);
    if (!rw.EvalWeapon) {
        return;
    }

    const BurstTimingInfo timing = UnitProfileCache::ComputeBurstTiming(pType, pEvalWpn);
    const double baseRof = ComputeReadOnlyROF(pUnit, pEvalWpn, aresExt, pRules);
    const double totalCycle = baseRof + static_cast<double>(timing.InterShotDelaySum);
    if (timing.IsSpacedBurst) {
        rw.BaseVolleyDmg = static_cast<double>(pEvalWpn->Damage) * effFirepower;
        rw.EffROF        = totalCycle / static_cast<double>(timing.Burst);
    } else {
        rw.BaseVolleyDmg = static_cast<double>(pEvalWpn->Damage) * static_cast<double>(timing.Burst) * effFirepower;
        rw.EffROF        = totalCycle;
    }

    WarheadTypeClass* pWH = pEvalWpn->Warhead;
    rw.IsLocomotor = pWH->IsLocomotor;
    const int32_t spreadLeptons = static_cast<int32_t>(pWH->CellSpread * 256.0f);
    if (spreadLeptons >= kAoeMinRadiusLeptons) {
        rw.IsAoe               = true;
        rw.SplashRadiusLeptons = spreadLeptons;
        rw.SplashRadiusSq      = static_cast<int64_t>(spreadLeptons) * static_cast<int64_t>(spreadLeptons);
        rw.RadLevel            = (pEvalWpn->RadLevel > 0) ? pEvalWpn->RadLevel : 0;
        rw.PercentAtMax        = std::clamp(pWH->PercentAtMax, 0.05f, 1.0f);
        rw.AffectsAllies       = pWH->AffectsAllies;
        rw.HasRadiation        = (rw.RadLevel > 0) || pWH->Radiation;
    }
}

void FillResolvedSpecialWeapon(
    ResolvedWeapon& rw,
    WeaponTypeClass* pRangeWpn,
    WeaponTypeClass* pEvalWpn,
    int8_t slotIdx,
    uint8_t activeChannel,
    const TechnoClass* pUnit,
    TechnoTypeClass* pType,
    const UnitProfile& prof,
    double effFirepower,
    bool isLandNotOk,
    const AresTechnoExtInfo& aresExt,
    const RulesClass* pRules) noexcept {
    rw = ResolvedWeapon{};
    if (!pRangeWpn || !pEvalWpn || !pEvalWpn->Warhead || pEvalWpn->Damage < 0 || pEvalWpn->Suicide || pEvalWpn->AreaFire) {
        return;
    }

    WarheadTypeClass* pWH = pEvalWpn->Warhead;
    uint8_t ctrlMask = ControlBits::None;
    if (activeChannel == ChannelBits::MindControl) {
        if (!pWH->MindControl) {
            return;
        }
        ctrlMask = ControlBits::MindControl;
    } else if (activeChannel == ChannelBits::Temporal) {
        if (!pWH->Temporal) {
            return;
        }
    } else if (activeChannel == ChannelBits::Control) {
        if (slotIdx >= 0 && slotIdx < 2 && pType != nullptr) {
            WeaponStruct* pStaticSlot = pType->GetWeapon(slotIdx);
            if (pStaticSlot && pStaticSlot->WeaponType == pEvalWpn) {
                ctrlMask = prof.SlotControlMask[slotIdx];
            } else {
                ctrlMask = UnitProfileCache::ComputeWeaponControlMask(pEvalWpn);
            }
        } else {
            ctrlMask = UnitProfileCache::ComputeWeaponControlMask(pEvalWpn);
        }

        // Reject dummy fake primaries (e.g. COYO OxidizerFake -> DummyWH) and self-only warheads
        // when scanning dual weapon slots on Channel C units.
        if (ctrlMask == ControlBits::None) {
            if (pEvalWpn->Damage != 0 || UnitProfileCache::IsDummyWarhead(pWH)) {
                return;
            }
            const AresWarheadExtInfo whExt = AresInterop::ReadWarheadExt(pWH);
            if (whExt.Valid && !whExt.AffectsEnemies) {
                return;
            }
        }
    }

    FillWeaponProjectileAndRange(rw, pRangeWpn, pEvalWpn, slotIdx, isLandNotOk);
    if (!rw.EvalWeapon) {
        return;
    }

    const BurstTimingInfo timing = UnitProfileCache::ComputeBurstTiming(pType, pEvalWpn);
    const double baseRof = ComputeReadOnlyROF(pUnit, pEvalWpn, aresExt, pRules);
    rw.EffROF        = baseRof + static_cast<double>(timing.InterShotDelaySum);
    rw.BaseVolleyDmg = static_cast<double>(std::max(1, pEvalWpn->Damage)) * static_cast<double>(timing.Burst) * effFirepower;
    rw.ControlMask   = ctrlMask;
    rw.IsMindControl = pWH->MindControl;
    rw.IsTemporal    = pWH->Temporal;
    rw.IsControlOnly = (activeChannel == ChannelBits::Control);
}

bool IsSecondaryUsableForAuto(const WeaponTypeClass* pSec) noexcept {
    if (!pSec || !pSec->Warhead) {
        return false;
    }
    if (pSec->NeverUse || pSec->AreaFire || pSec->Suicide) {
        return false;
    }
    if (pSec->Warhead->Airstrike || pSec->Warhead->ElectricAssault) {
        return false;
    }
    return true;
}

int ChannelSortPriority(uint8_t ch) noexcept {
    switch (ch) {
    case ChannelBits::MindControl: return 3;
    case ChannelBits::Control:     return 2;
    case ChannelBits::Temporal:    return 1;
    default:                       return 0; // Direct
    }
}

} // namespace

ShooterBuildSummary BuildFriendShootersAndSort(
    SolverContext& ctx,
    HouseClass* pPlayer,
    RulesClass* pRules,
    int currentFrame,
    FireControlMode mode) noexcept {
    ShooterBuildSummary summary{};
    const auto& technos = TechnoClass::Array;

    ctx.FriendCount = 0;

    for (int i = 0; i < technos.Count && ctx.FriendCount < kMaxFriends; ++i) {
        TechnoClass* pUnit = technos.Items[i];
        if (!pUnit || !pUnit->IsAlive || pUnit->InLimbo || pUnit->Health <= 0) {
            continue;
        }
        if (pUnit->Owner != pPlayer) {
            continue;
        }
        if (mode == FireControlMode::SelectedOnly && !pUnit->IsSelected) {
            continue;
        }

        // Negative firepower already ceased silently by RunFastCeaseFireGuard
        if (pUnit->FirepowerMultiplier <= 0.0) {
            continue;
        }

        const AbstractType rtti = pUnit->WhatAmI();

        // Skip disabled / controlled / spawned / aircraft (AirportBound aircraft kept on native logic per user policy)
        if (pUnit->EMPLockRemaining > 0 || pUnit->Deactivated || pUnit->BeingWarpedOut ||
            pUnit->SpawnOwner != nullptr || rtti == AbstractType::Aircraft) {
            continue;
        }

        // Garrisoned civilian/bunker buildings cycle heterogeneous Occupants[FiringOccupantIndex]; preserve native behavior.
        if (rtti == AbstractType::Building && static_cast<BuildingClass*>(pUnit)->Occupants.Count > 0) {
            continue;
        }

        const auto aresExt = AresInterop::ReadTechnoExt(pUnit);
        if (aresExt.Valid && (aresExt.DisableWeaponRemaining > 0 || aresExt.DriverKilled)) {
            continue;
        }

        TechnoTypeClass* pType = pUnit->GetTechnoType();
        if (!pType) {
            continue;
        }

        const UnitProfile& prof = UnitProfileCache::GetOrBuild(pType);
        if (prof.OptOutAuto) {
            continue;
        }

        // Fast AA-only pruning: LandTargeting == Land_Not_OK (e.g., AERO2) cannot engage ground targets at all.
        const bool isLandNotOk = (pType->LandTargeting == LandTargetingType::Land_Not_OK);
        if (isLandNotOk && ctx.SampleAirEnemy == nullptr) {
            continue;
        }

        if (IsMissionBlockedForAuto(pUnit->CurrentMission)) {
            continue;
        }

        const uint32_t uid = static_cast<uint32_t>(pUnit->UniqueID);
        if (FireControlState::IsUnderManualOverride(uid, currentFrame)) {
            ++summary.SkippedManualCount;
            continue;
        }

        // Indefinitely yield if player force-attacked a friendly/neutral object or ground cell (Ctrl+Click)
        if (pUnit->Target != nullptr) {
            auto* pCurTgtTech = abstract_cast<TechnoClass*>(pUnit->Target);
            if (!pCurTgtTech || !IsHostileToPlayer(pCurTgtTech, pPlayer)) {
                ++summary.SkippedManualCount;
                continue;
            }
        }

        // FootClass movement / planning / OpportunityFire check
        bool isMoving = false;
        if (auto* pFoot = abstract_cast<FootClass*>(pUnit)) {
            if (pFoot->PlanningPathIdx != -1) {
                continue;
            }
            // Engine quirk (unit.cpp:3813 & jumpjet.cpp:409,816): BalloonHover JumpJets (CRYO, SCHP, ZEP, SENT)
            // enter HOVERING state without clearing FootClass::Destination when holding a target; UnitClass::Can_Fire
            // checks Locomotor->Is_Moving_Now() (true only while ASCENDING / CRUISING / DESCENDING).
            if (pType->BalloonHover && pFoot->Locomotor.GetInterfacePtr() != nullptr) {
                isMoving = pFoot->Locomotor->Is_Moving_Now();
            } else {
                isMoving = (pFoot->Destination != nullptr);
            }
            if (isMoving) {
                if (!pType->OpportunityFire) {
                    continue;
                }
                if (auto* pUnitType = abstract_cast<UnitTypeClass*>(pType)) {
                    if (pUnitType->DeployToFire) {
                        continue;
                    }
                }
                ++summary.MovingFireCount;
            }
        }

        // Determine active utility channel for this shooter
        uint8_t activeChannel = ChannelBits::Direct;
        int16_t curCtrlNodes = 0;
        int16_t maxCtrlNodes = 0;
        bool infMc = false;
        const float selfHpRatio = (pType->Strength > 0)
            ? std::clamp(static_cast<float>(pUnit->Health) / static_cast<float>(pType->Strength), 0.0f, 1.0f)
            : 1.0f;

        if (prof.HasMindControl && pUnit->CaptureManager != nullptr) {
            CaptureManagerClass* pCap = pUnit->CaptureManager;
            curCtrlNodes = static_cast<int16_t>(pCap->ControlNodes.Count);
            maxCtrlNodes = static_cast<int16_t>(pCap->MaxControlNodes);
            infMc = pCap->InfiniteMindControl;

            if (!infMc) {
                // Fixed-slot MC (YURI/YURIPR/YURIX/YAPSYT): strictly mirror vanilla CannotControlAnyMore().
                // Never auto-switch when slots are full so captured units pulled back to base never betray the player!
                if (curCtrlNodes >= maxCtrlNodes) {
                    continue;
                }
            } else {
                // Infinite MC (MIND - user-approved Option B):
                // - < safeLimit (3): full auto capture
                // - == safeLimit (3): allow 4th ONLY if healthy (> 70% HP) & high-value target (>= $1500, filtered in Step 3)
                // - >= safeLimit + 1 (4) or overloading & HP < 50%: cease fire silently to prevent self-destruction!
                const int safeNodes = ctx.RangeParams.OverloadSafeCount;
                const bool overloadLowHp = (curCtrlNodes > safeNodes && selfHpRatio < kMindCeaseFireHpRatio);
                const bool reachedMaxAuto = (curCtrlNodes >= safeNodes + 1);
                const bool atSafeButHurt = (curCtrlNodes == safeNodes && selfHpRatio <= kMindOverloadMinHpRatio);
                if (overloadLowHp || reachedMaxAuto || atSafeButHurt) {
                    if (pUnit->Target != nullptr) {
                        OrderDispatcher::CeaseFireSilent(pUnit);
                    }
                    continue;
                }
            }
            activeChannel = ChannelBits::MindControl;
        } else if (prof.HasTemporal) {
            activeChannel = ChannelBits::Temporal;
        } else if (prof.PreferControlChannel) {
            activeChannel = ChannelBits::Control;
        } else if (!prof.HasDirectDamage && !prof.IsOpenTopped && !prof.IsGunner) {
            continue;
        }

        TechnoClass* pCurTgt = pUnit->Target ? abstract_cast<TechnoClass*>(pUnit->Target) : nullptr;
        const int curEnemyIdx = pCurTgt ? ctx.FindEnemyIndexFast(pCurTgt) : -1;
        bool curTargetInvuln = false;
        if (pCurTgt && curEnemyIdx < 0 && pCurTgt->IsAlive && !pCurTgt->InLimbo && pCurTgt->Health > 0) {
            if (pCurTgt->IsIronCurtained() || pCurTgt->ArmorMultiplier >= kInvulnArmorThreshold) {
                curTargetInvuln = true;
            }
        }

        // Pre-resolve active weapons (so Step 3 inner loop makes ZERO engine calls!)
        const double effFp = ComputeEffFirepower(pUnit, pRules);
        FriendSnap& f = ctx.Friends[ctx.FriendCount];
        f = FriendSnap{};
        f.Ptr                   = pUnit;
        f.Type                  = pType;
        f.Profile               = &prof;
        f.Coord                 = pUnit->GetCoords();
        f.UniqueId              = uid;
        f.FacingRaw             = pUnit->PrimaryFacing.Current().Raw;
        f.CurEnemyIdx           = static_cast<int16_t>(curEnemyIdx);
        f.RearmLeft             = static_cast<int16_t>(pUnit->RearmTimer.GetTimeLeft());
        f.AirRangeBonus         = pType->AirRangeBonus;
        f.EffFirepowerMult      = effFp;
        f.ActiveChannel         = activeChannel;
        f.NavalTargeting        = static_cast<uint8_t>(pType->NavalTargeting);
        f.CurControlNodes       = curCtrlNodes;
        f.MaxControlNodes       = maxCtrlNodes;
        f.SelfHealthRatio       = selfHpRatio;
        f.InfiniteMindControl   = infMc;
        f.IsInAir               = pUnit->IsInAir();
        f.IsMoving              = isMoving;
        f.HasTurret             = pUnit->HasTurret();
        f.IsGattling            = pType->IsGattling;
        f.PreferSecondaryOnGround = (pType->LandTargeting == LandTargetingType::Land_Secondary);
        f.CurTargetInvuln       = curTargetInvuln;

        if (rtti == AbstractType::Infantry) {
            f.IsInfantryFiring = static_cast<InfantryClass*>(pUnit)->IsFiring;
        } else if (rtti == AbstractType::Building) {
            f.IsOverpoweredBuilding = static_cast<BuildingClass*>(pUnit)->IsOverpowered;
        }
        if (pUnit->BunkerLinkedItem != nullptr && rtti != AbstractType::Building) {
            f.ExtraRangeBonusLeptons += ctx.RangeParams.BunkerRangeBonusLeptons;
        }

        double minEffRof = 9999.0;
        const bool hasAnyAirEnemy = (ctx.SampleAirEnemy != nullptr);

        auto registerWeapon = [&](const ResolvedWeapon& rw) {
            if (rw.EvalWeapon == nullptr || !(rw.CanAG || (rw.CanAA && hasAnyAirEnemy))) {
                return;
            }
            const bool isPrimarySlot = (f.WeaponCount == 0);
            f.Weapons[f.WeaponCount++] = rw;

            int32_t queryRadius = rw.EffMaxRange + f.ExtraRangeBonusLeptons;
            if (rw.CanAG && !rw.IsArcing) {
                queryRadius += kBuildingQueryPadLeptons;
            }
            if (rw.CanAA && hasAnyAirEnemy && f.AirRangeBonus > 0) {
                queryRadius += f.AirRangeBonus;
            }
            if (rw.SubjectToElevation && !f.IsInAir && f.Coord.Z > 0 && ctx.RangeParams.MaxElevBonusLeptons > 0) {
                queryRadius += ctx.RangeParams.MaxElevBonusLeptons;
            }
            if (queryRadius > f.MaxQueryRadius) {
                f.MaxQueryRadius = queryRadius;
            }
            const bool updatePrimaryMetrics =
                isPrimarySlot || f.PreferSecondaryOnGround || !f.Weapons[0].CanAG;
            if (updatePrimaryMetrics) {
                if (rw.BaseVolleyDmg > f.PeakShotDmg) {
                    f.PeakShotDmg = rw.BaseVolleyDmg;
                }
                if (rw.EffROF < minEffRof) {
                    minEffRof = rw.EffROF;
                }
            }
            if (rw.IsAoe) {
                f.HasAoeWeapon = true;
            }
            if (rw.SubjectToObstacles) {
                f.NeedsObstacleFallback = true;
            }
        };

        auto addDirectWeaponFor = [&](WeaponTypeClass* pRngWpn, WeaponTypeClass* pEvalWpn, int8_t slotIdx,
                                      const TechnoClass* pOwnerUnit, TechnoTypeClass* pOwnerType,
                                      double weaponEffFp, bool landNotOk, const AresTechnoExtInfo& extInfo) {
            if (f.WeaponCount >= 2) {
                return;
            }
            ResolvedWeapon rw{};
            FillResolvedWeapon(rw, pRngWpn, pEvalWpn, slotIdx, pOwnerUnit, pOwnerType, weaponEffFp, landNotOk, extInfo, pRules);
            registerWeapon(rw);
        };

        auto addDirectWeapon = [&](WeaponTypeClass* pRngWpn, WeaponTypeClass* pEvalWpn, int8_t slotIdx) {
            addDirectWeaponFor(pRngWpn, pEvalWpn, slotIdx, pUnit, pType, effFp, isLandNotOk, aresExt);
        };

        auto addSpecialWeapon = [&](WeaponTypeClass* pRngWpn, WeaponTypeClass* pEvalWpn, int8_t slotIdx) {
            if (f.WeaponCount >= 2) {
                return;
            }
            ResolvedWeapon rw{};
            FillResolvedSpecialWeapon(rw, pRngWpn, pEvalWpn, slotIdx, activeChannel, pUnit, pType, prof, effFp, isLandNotOk, aresExt, pRules);
            registerWeapon(rw);
        };

        if (activeChannel == ChannelBits::MindControl) {
            WeaponStruct* pSlot0 = pUnit->GetWeapon(0);
            WeaponTypeClass* pWpn = (pSlot0 && pSlot0->WeaponType && pSlot0->WeaponType->Warhead && pSlot0->WeaponType->Warhead->MindControl)
                ? pSlot0->WeaponType
                : prof.ControlWeapon;
            if (pWpn) {
                addSpecialWeapon(pWpn, pWpn, (pSlot0 && pSlot0->WeaponType == pWpn) ? 0 : prof.ControlWeaponIdx);
            }
        } else if (activeChannel == ChannelBits::Temporal) {
            // Respect Ammo == 0 gate (e.g., CHRTNK InitialAmmo=0 returns ILLEGAL until charged)
            bool ammoBlocked = false;
            if (pType->Ammo > 0 && pUnit->Ammo == 0) {
                TechnoClass* pProbeTgt = pCurTgt ? pCurTgt : (ctx.SampleGroundEnemy ? ctx.SampleGroundEnemy : ctx.SampleAirEnemy);
                if (!pProbeTgt) {
                    ammoBlocked = true;
                } else {
                    const int wIdx = pUnit->SelectWeapon(pProbeTgt);
                    const FireError fe = (wIdx >= 0) ? pUnit->GetFireError(pProbeTgt, wIdx, false) : FireError::ILLEGAL;
                    if (fe == FireError::AMMO || fe == FireError::ILLEGAL) {
                        ammoBlocked = true;
                    }
                }
            }
            if (!ammoBlocked) {
                WeaponStruct* pSlot0 = pUnit->GetWeapon(0);
                WeaponTypeClass* pWpn = (pSlot0 && pSlot0->WeaponType && pSlot0->WeaponType->Warhead && pSlot0->WeaponType->Warhead->Temporal)
                    ? pSlot0->WeaponType
                    : prof.ControlWeapon;
                if (pWpn) {
                    addSpecialWeapon(pWpn, pWpn, 0);
                }
            }
        } else if (activeChannel == ChannelBits::Control) {
            if (pType->IsGattling) {
                const int curEvenSlot = (pUnit->CurrentGattlingStage > 0) ? (pUnit->CurrentGattlingStage * 2) : 0;
                WeaponStruct* pEven = pUnit->GetWeapon(curEvenSlot);
                WeaponTypeClass* pEvenWpn = (pEven && pEven->WeaponType) ? pEven->WeaponType : prof.ControlWeapon;
                if (pEvenWpn) {
                    addSpecialWeapon(pEvenWpn, pEvenWpn, static_cast<int8_t>(curEvenSlot));
                }
                if (hasAnyAirEnemy) {
                    if (WeaponStruct* pOdd = pUnit->GetWeapon(curEvenSlot + 1)) {
                        if (pOdd->WeaponType && pOdd->WeaponType->Projectile && pOdd->WeaponType->Projectile->AA) {
                            addSpecialWeapon(pOdd->WeaponType, pOdd->WeaponType, static_cast<int8_t>(curEvenSlot + 1));
                        }
                    }
                }
            } else {
                // Scan both Primary(0) and Secondary(1) so dual-slot controllers (e.g. COON / RACC:
                // Slot 0 RaccoonEMP anti-building + Slot 1 RaccoonBeam anti-vehicle) register both slots,
                // while FillResolvedSpecialWeapon rejects dummy primaries (e.g. COYO OxidizerFake -> DummyWH).
                if (WeaponStruct* pSlot0 = pUnit->GetWeapon(0)) {
                    addSpecialWeapon(pSlot0->WeaponType, pSlot0->WeaponType, 0);
                }
                if (WeaponStruct* pSlot1 = pUnit->GetWeapon(1)) {
                    WeaponTypeClass* pSec = pSlot1->WeaponType;
                    if (IsSecondaryUsableForAuto(pSec)) {
                        const bool secCanAA = (pSec->Projectile != nullptr) && pSec->Projectile->AA;
                        const bool secCanAG = !isLandNotOk &&
                            ((pSec->Projectile == nullptr) || pSec->Projectile->AG || !pSec->Projectile->AA);
                        if (!(f.WeaponCount > 0 && secCanAA && !secCanAG && !hasAnyAirEnemy)) {
                            addSpecialWeapon(pSec, pSec, 1);
                        }
                    }
                }
                if (f.WeaponCount == 0 && prof.ControlWeapon != nullptr && prof.ControlWeaponIdx >= 0) {
                    addSpecialWeapon(prof.ControlWeapon, prof.ControlWeapon, prof.ControlWeaponIdx);
                }
            }
        } else if (prof.SpawnPayloadType != nullptr && prof.PayloadWeapon != nullptr) {
            WeaponStruct* pCarrierSlot = pUnit->GetWeapon(0);
            WeaponTypeClass* pLauncher = pCarrierSlot ? pCarrierSlot->WeaponType : prof.PayloadWeapon;
            addDirectWeapon(pLauncher, prof.PayloadWeapon, 0);
        } else if (prof.IsChargeGattling && prof.PayloadWeapon != nullptr) {
            const int curEvenSlot = (pUnit->CurrentGattlingStage > 0) ? (pUnit->CurrentGattlingStage * 2) : 0;
            WeaponStruct* pCurEvenSlot = pUnit->GetWeapon(curEvenSlot);
            WeaponTypeClass* pRngEven = (pCurEvenSlot && pCurEvenSlot->WeaponType)
                ? pCurEvenSlot->WeaponType
                : prof.PayloadWeapon;
            addDirectWeapon(pRngEven, prof.PayloadWeapon, static_cast<int8_t>(curEvenSlot));
            if (hasAnyAirEnemy && prof.PayloadAAWeapon != nullptr) {
                WeaponStruct* pCurOddSlot = pUnit->GetWeapon(curEvenSlot + 1);
                WeaponTypeClass* pRngOdd = (pCurOddSlot && pCurOddSlot->WeaponType)
                    ? pCurOddSlot->WeaponType
                    : prof.PayloadAAWeapon;
                addDirectWeapon(pRngOdd, prof.PayloadAAWeapon, static_cast<int8_t>(curEvenSlot + 1));
            }
        } else if (pType->Ammo > 0 && pUnit->Ammo == 0) {
            TechnoClass* pProbeTgt = pCurTgt ? pCurTgt : (ctx.SampleGroundEnemy ? ctx.SampleGroundEnemy : ctx.SampleAirEnemy);
            if (pProbeTgt) {
                const int wIdx = pUnit->SelectWeapon(pProbeTgt);
                if (wIdx >= 0) {
                    const FireError fe = pUnit->GetFireError(pProbeTgt, wIdx, false);
                    if (fe != FireError::AMMO && fe != FireError::ILLEGAL) {
                        if (WeaponStruct* pSlot = pUnit->GetWeapon(wIdx)) {
                            addDirectWeapon(pSlot->WeaponType, pSlot->WeaponType, static_cast<int8_t>(wIdx));
                        }
                    }
                }
            }
        } else if (rtti == AbstractType::Infantry && pType->DeployFire) {
            TechnoClass* pProbeTgt = pCurTgt ? pCurTgt : (ctx.SampleGroundEnemy ? ctx.SampleGroundEnemy : ctx.SampleAirEnemy);
            const int wIdx = pUnit->SelectWeapon(pProbeTgt);
            if (wIdx >= 0) {
                if (WeaponStruct* pSlot = pUnit->GetWeapon(wIdx)) {
                    addDirectWeapon(pSlot->WeaponType, pSlot->WeaponType, static_cast<int8_t>(wIdx));
                }
            }
        } else if (rtti == AbstractType::Unit && pType->DeployFire && static_cast<UnitClass*>(pUnit)->Deployed) {
            const int wIdx = (pType->DeployFireWeapon >= 0) ? pType->DeployFireWeapon : 0;
            if (WeaponStruct* pSlot = pUnit->GetWeapon(wIdx)) {
                addDirectWeapon(pSlot->WeaponType, pSlot->WeaponType, static_cast<int8_t>(wIdx));
            }
        } else if (pType->HasMultipleTurrets() && !pType->IsGattling) {
            const int wIdx = (pUnit->CurrentWeaponNumber >= 0) ? pUnit->CurrentWeaponNumber : 0;
            if (WeaponStruct* pSlot = pUnit->GetWeapon(wIdx)) {
                addDirectWeapon(pSlot->WeaponType, pSlot->WeaponType, static_cast<int8_t>(wIdx));
            }
        } else {
            int baseSlot = 0;
            if (pType->IsGattling && pUnit->CurrentGattlingStage > 0) {
                baseSlot = pUnit->CurrentGattlingStage * 2;
            }
            if (WeaponStruct* pSlot0 = pUnit->GetWeapon(baseSlot)) {
                addDirectWeapon(pSlot0->WeaponType, pSlot0->WeaponType, static_cast<int8_t>(baseSlot));
            }
            if (WeaponStruct* pSlot1 = pUnit->GetWeapon(baseSlot + 1)) {
                WeaponTypeClass* pSec = pSlot1->WeaponType;
                if (IsSecondaryUsableForAuto(pSec)) {
                    const bool secCanAA = (pSec->Projectile != nullptr) && pSec->Projectile->AA;
                    const bool secCanAG = !isLandNotOk &&
                        ((pSec->Projectile == nullptr) || pSec->Projectile->AG || !pSec->Projectile->AA);
                    bool allowSec = true;
                    if (pType->IsGattling) {
                        allowSec = secCanAA && hasAnyAirEnemy;
                    } else if (f.WeaponCount > 0 && secCanAA && !secCanAG && !hasAnyAirEnemy) {
                        allowSec = false;
                    }
                    if (allowSec) {
                        addDirectWeapon(pSec, pSec, static_cast<int8_t>(baseSlot + 1));
                    }
                }
            }
            if (f.WeaponCount == 0 && prof.PayloadWeapon != nullptr) {
                addDirectWeapon(prof.PayloadWeapon, prof.PayloadWeapon, prof.PayloadWeaponIdx);
            }
        }

        // OpenTopped passenger fallback for Direct vehicles whose hull weapon is dummy/unarmed (SUNB/MAGNET/BTR)
        if (activeChannel == ChannelBits::Direct && f.WeaponCount == 0 && prof.IsOpenTopped && pUnit->Passengers.NumPassengers > 0) {
            f.ExtraRangeBonusLeptons += ctx.RangeParams.OpenToppedRangeBonusLeptons;
            FootClass* pBestPass = nullptr;
            TechnoTypeClass* pBestPassType = nullptr;
            WeaponTypeClass* pBestPassWpn = nullptr;
            int8_t bestPassSlot = 0;
            double bestPassVolley = -1.0;

            for (FootClass* pPass = pUnit->Passengers.GetFirstPassenger();
                 pPass != nullptr;
                 pPass = abstract_cast<FootClass*>(pPass->NextObject)) {
                if (pPass->FirepowerMultiplier <= 0.0 || pPass->EMPLockRemaining > 0) {
                    continue;
                }
                TechnoTypeClass* pPType = pPass->GetTechnoType();
                if (!pPType) {
                    continue;
                }
                const int wSlot = (pPType->OpenTransportWeapon >= 0) ? pPType->OpenTransportWeapon : 0;
                WeaponStruct* pWS = pPass->GetWeapon(wSlot);
                WeaponTypeClass* pWpn = pWS ? pWS->WeaponType : nullptr;
                if (!pWpn || !pWpn->Warhead || pWpn->Damage <= 0 || pWpn->Suicide ||
                    pWpn->Warhead->MindControl || pWpn->Warhead->Temporal) {
                    continue;
                }
                const int burst = (pWpn->Burst > 0) ? pWpn->Burst : 1;
                const double vol = static_cast<double>(pWpn->Damage * burst);
                if (vol > bestPassVolley) {
                    bestPassVolley = vol;
                    pBestPass = pPass;
                    pBestPassType = pPType;
                    pBestPassWpn = pWpn;
                    bestPassSlot = static_cast<int8_t>(wSlot);
                }
            }

            if (pBestPass && pBestPassType && pBestPassWpn) {
                const double passFp = ComputeEffFirepower(pBestPass, pRules) *
                                      static_cast<double>(ctx.RangeParams.OpenToppedDamageMult);
                const AresTechnoExtInfo passExt = AresInterop::ReadTechnoExt(pBestPass);
                const bool passLandNotOk = (pBestPassType->LandTargeting == LandTargetingType::Land_Not_OK);
                addDirectWeaponFor(pBestPassWpn, pBestPassWpn, bestPassSlot, pBestPass, pBestPassType, passFp, passLandNotOk, passExt);
            }
        }

        if (f.WeaponCount == 0) {
            if (curTargetInvuln) {
                OrderDispatcher::CeaseFireSilent(pUnit);
            }
            continue;
        }

        const int readyWindow = std::max(15, std::min(24, static_cast<int>(minEffRof * 0.25)));
        f.IsReadySoon = (f.RearmLeft <= readyWindow);

        // Hard lock ongoing Temporal erasure or charged high-RateDown Gattling (incl. CRYO charge beam!)
        if (pUnit->TemporalImUsing && pUnit->TemporalImUsing->Target) {
            f.HardLocked = true;
        } else if (prof.IsChargeGattling && pUnit->GattlingValue > 0 && curEnemyIdx >= 0 && !ctx.Enemies[curEnemyIdx].AlreadyLethal) {
            if (activeChannel == ChannelBits::Control) {
                const EnemySnap& curE = ctx.Enemies[curEnemyIdx];
                for (uint8_t wi = 0; wi < f.WeaponCount; ++wi) {
                    if ((curE.IsInAir ? f.Weapons[wi].CanAA : f.Weapons[wi].CanAG) &&
                        IsEnemyInResolvedWeaponRange(ctx.RangeParams, f, f.Weapons[wi], curE)) {
                        f.HardLocked = true;
                        break;
                    }
                }
            } else {
                double tmpS = 0.0, tmpD = 0.0;
                int8_t tmpW = 0;
                if (ScoreFriendVsEnemyBase(ctx, f, ctx.Enemies[curEnemyIdx], false, tmpS, tmpD, tmpW)) {
                    f.HardLocked = true;
                }
            }
        }

        ctx.FriendOrder[ctx.FriendCount] = static_cast<int16_t>(ctx.FriendCount);
        ++ctx.FriendCount;
    }

    // Priority Sort (aligned with docs/03-algorithm-design.md §3):
    //   1. HardLocked first (reserve active Gattling / Temporal targets)
    //   2. Special Utility Channels (MindControl > Control > Temporal) BEFORE Direct
    //   3. ReadySoon BEFORE Cooling
    //   4. Within each tier, descending by PeakShotDmg
    std::sort(ctx.FriendOrder, ctx.FriendOrder + ctx.FriendCount, [&](int16_t a, int16_t b) {
        const FriendSnap& fa = ctx.Friends[a];
        const FriendSnap& fb = ctx.Friends[b];
        if (fa.HardLocked != fb.HardLocked) {
            return fa.HardLocked > fb.HardLocked;
        }
        const int pa = ChannelSortPriority(fa.ActiveChannel);
        const int pb = ChannelSortPriority(fb.ActiveChannel);
        if (pa != pb) {
            return pa > pb;
        }
        if (fa.IsReadySoon != fb.IsReadySoon) {
            return fa.IsReadySoon > fb.IsReadySoon;
        }
        return fa.PeakShotDmg > fb.PeakShotDmg;
    });

    return summary;
}

} // namespace sfc
