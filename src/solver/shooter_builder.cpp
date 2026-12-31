#include "solver/shooter_builder.h"

#include "bridge/ares_interop.h"
#include "bridge/mp_b3_transport.h"
#include "control/order_dispatcher.h"
#include "solver/cease_fire_guard.h"
#include "solver/live_damage.h"
#include "solver/solver_pipeline.h"
#include "solver/live_payload.h"
#include "solver/target_scoring.h"

#include <AircraftClass.h>
#include <BuildingClass.h>
#include <BulletTypeClass.h>
#include <CaptureManagerClass.h>
#include <CellClass.h>
#include <FootClass.h>
#include <InfantryClass.h>
#include <Interfaces.h>
#include <ObjectClass.h>
#include <RulesClass.h>
#include <SessionClass.h>
#include <TargetClass.h>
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
    if (pRules && pUnit->HasAbility(Ability::ROF) && pRules->VeteranROF > 0.05) {
        rof *= pRules->VeteranROF;
    }
    if (aresExt.Valid && aresExt.ROFMultiplier > 0.05) {
        rof *= aresExt.ROFMultiplier;
    }
    return (rof >= 1.0) ? rof : 1.0;
}

void FillWeaponProjectileAndRange(
    ResolvedWeapon& rw,
    WeaponTypeClass* pRangeWpn,
    WeaponTypeClass* pEvalWpn,
    int8_t slotIdx,
    bool isLandNotOk,
    bool useRangeProjectileFlags = false) noexcept {
    const int rawMax = (pRangeWpn->Range > 0) ? pRangeWpn->Range : pEvalWpn->Range;
    const int minRng = (pRangeWpn->MinimumRange > 0) ? pRangeWpn->MinimumRange : 0;
    const int margin = (rawMax <= 384) ? (rawMax / 4) : kDefaultRangeMarginLeptons;
    const int effMax = (rawMax > margin) ? (rawMax - margin) : rawMax;
    if (rawMax <= 0 || effMax <= minRng) {
        rw.EvalWeapon = nullptr;
        rw.Warhead = nullptr;
        return;
    }

    rw.EvalWeapon    = pEvalWpn;
    rw.Warhead       = pEvalWpn ? pEvalWpn->Warhead : nullptr;
    rw.MinRange      = minRng;
    rw.EffMaxRange   = effMax;
    rw.MinRangeSq    = static_cast<int64_t>(minRng) * static_cast<int64_t>(minRng);
    rw.EffMaxRangeSq = static_cast<int64_t>(effMax) * static_cast<int64_t>(effMax);
    rw.SlotIdx       = slotIdx;
    rw.OmniFire      = useRangeProjectileFlags
        ? pRangeWpn->OmniFire
        : (pRangeWpn->OmniFire || pEvalWpn->OmniFire);

    // For promoted Airburst/Splits carriers (useRangeProjectileFlags == true), the engine checks
    // AA/AG/Arcing/SubjectToElevation/SubjectToCliffs/SubjectToWalls solely on the carrier weapon's
    // projectile (techno.cpp:1557-1600, 3017-3022; findpath2.cpp:67-110), NOT on the downward sub-munition.
    BulletTypeClass* pProj = useRangeProjectileFlags
        ? (pRangeWpn->Projectile ? pRangeWpn->Projectile : pEvalWpn->Projectile)
        : pEvalWpn->Projectile;
    if (pProj) {
        // Engine quirk (techno.cpp:3017-3042): TechnoClass::Can_Fire ONLY checks Bullet->AG when target is a
        // non-Techno cell/terrain object; against ground TechnoClass* targets it checks LandTargeting != Land_Not_OK!
        // MO [CRYO] sets AG=no & AA=no on InvisibleCryo/CryobeamIP solely to block Ctrl+Click ground pre-charging,
        // whereas pure AA weapons have AA=yes & AG=no. Allow ground Techno targeting when AG=yes OR (AG=no && AA=no).
        const bool projAllowsGroundTechno = pProj->AG || !pProj->AA;
        rw.CanAA              = pProj->AA;
        rw.CanAG              = !isLandNotOk && projAllowsGroundTechno;
        rw.IsArcing           = pProj->Arcing;
        rw.IsInaccurate       = pProj->Inaccurate;
        rw.FlakScatter        = pProj->FlakScatter;
        rw.SubjectToElevation = pProj->SubjectToElevation;
        rw.SubjectToObstacles = pProj->SubjectToCliffs || pProj->SubjectToWalls || pProj->Arcing;
    } else {
        rw.CanAA              = false;
        rw.CanAG              = !isLandNotOk;
        rw.IsArcing           = false;
        rw.IsInaccurate       = false;
        rw.FlakScatter        = false;
        rw.SubjectToElevation = false;
        rw.SubjectToObstacles = false;
    }
    if (!useRangeProjectileFlags && pRangeWpn != pEvalWpn && pRangeWpn->Projectile != nullptr) {
        const BulletTypeClass* pRngProj = pRangeWpn->Projectile;
        rw.SubjectToObstacles = rw.SubjectToObstacles || pRngProj->SubjectToCliffs || pRngProj->SubjectToWalls || pRngProj->Arcing;
    }
}

void FillResolvedWeapon(
    ResolvedWeapon& rw,
    WeaponTypeClass* pRangeWpn,
    WeaponTypeClass* pEvalWpn,
    int8_t slotIdx,
    const TechnoClass* pUnit,
    TechnoTypeClass* pType,
    const hit::Firepower& firepower,
    bool isLandNotOk,
    const AresTechnoExtInfo& aresExt,
    const RulesClass* pRules) noexcept {
    rw = ResolvedWeapon{};
    if (!pRangeWpn || !pEvalWpn || !pEvalWpn->Warhead || pEvalWpn->Damage < 0 || pEvalWpn->Suicide) {
        return;
    }
    if (pEvalWpn->Warhead->MindControl || pEvalWpn->Warhead->Temporal) {
        return;
    }

    // For non-ChargeGattling carrier weapons (pRangeWpn == pEvalWpn), resolve Splits and legacy Airburst carriers
    // (e.g. SEITAAD SeitaadMissile -> SeitaadMissileFrag, BANE_N GodsbaneMissile -> GodsbaneFrag) while keeping
    // the carrier's range, projectile flags, ROF, and burst cadence.
    WeaponTypeClass* pActualEval = pEvalWpn;
    WeaponTypeClass* pTimingWpn  = pEvalWpn;
    bool isPromotedAirburst = false;
    if (pRangeWpn == pEvalWpn) {
        const WeaponPayloadInfo payload = UnitProfileCache::ResolveWeaponPayload(pEvalWpn);
        if (payload.IsPromotedAirburst && payload.EvalWeapon && payload.EvalWeapon->Warhead) {
            pActualEval = payload.EvalWeapon;
            pTimingWpn  = pRangeWpn;
            rw.Split = ReadSplitPattern(pEvalWpn->Projectile);
            isPromotedAirburst = true;
        }
    }

    if (pActualEval->Damage <= 0) return;
    FillWeaponProjectileAndRange(rw, pRangeWpn, pActualEval, slotIdx, isLandNotOk, isPromotedAirburst);
    if (!rw.EvalWeapon) {
        return;
    }

    const BurstTimingInfo timing = UnitProfileCache::ComputeBurstTiming(pType, pTimingWpn);
    const double baseRof = ComputeReadOnlyROF(pUnit, pTimingWpn, aresExt, pRules);
    const double totalCycle = baseRof + static_cast<double>(timing.InterShotDelaySum);
    rw.BurstIndex = pUnit->CurrentBurstIndex;
    rw.Rounds = RemainingShots(timing.Burst, rw.BurstIndex, timing.IsSpacedBurst);
    // Ares creates the child from its weapon damage, independent of the carrier's firepower.
    const int shot = isPromotedAirburst ? pActualEval->Damage : hit::Launch(pActualEval->Damage, firepower);
    rw.BaseVolleyDmg = static_cast<double>(shot) * rw.Rounds;
    rw.EffROF = timing.IsSpacedBurst ? totalCycle / timing.Burst : totalCycle;

    WarheadTypeClass* pWH = pActualEval->Warhead;
    rw.Impact = ReadHitWarhead(pWH, pUnit->Owner);
    rw.Source = pUnit;
    rw.AffectsAllies = pWH->AffectsAllies;
    rw.SourceType = pType ? pType->UniqueID : 0;
    rw.IsLocomotor = pWH->IsLocomotor;
    const int32_t spreadLeptons = static_cast<int32_t>(pWH->CellSpread * 256.0f);
    if (spreadLeptons > 0 || rw.Split.Count > 0) {
        rw.IsAoe               = true;
        rw.SplashRadiusLeptons = spreadLeptons;
        rw.SplashRadiusSq      = static_cast<int64_t>(spreadLeptons) * static_cast<int64_t>(spreadLeptons);
        const int32_t radLvl   = (pActualEval->RadLevel > 0) ? pActualEval->RadLevel : pRangeWpn->RadLevel;
        rw.RadLevel            = (radLvl > 0) ? radLvl : 0;
        rw.PercentAtMax        = pWH->PercentAtMax;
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

        if (pWH->Psychedelic && IsNavalOnly(pType)) ctrlMask = ControlBits::Chaos;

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
    if (rw.IsTemporal) {
        rw.BaseVolleyDmg = pEvalWpn->Damage;
        rw.TemporalHealthFactor = ReadTemporalHealthFactor(pWH);
    }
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

bool HasNonFiringOpenToppedPassenger(TechnoClass* pUnit, const TechnoTypeClass* pType, HouseClass* pPlayer, bool& outShouldCease) noexcept {
    outShouldCease = false;
    if (!pType || !pType->OpenTopped || pUnit->Passengers.NumPassengers <= 0) {
        return false;
    }
    bool anyNeg = false;
    bool anyHostileTarget = false;
    if (auto* pHullTgt = pUnit->Target ? abstract_cast<TechnoClass*>(pUnit->Target) : nullptr) {
        anyHostileTarget = IsHostileToPlayer(pHullTgt, pPlayer);
    }
    for (FootClass* pPass = pUnit->Passengers.GetFirstPassenger();
         pPass != nullptr;
         pPass = abstract_cast<FootClass*>(pPass->NextObject)) {
        if (pPass->FirepowerMultiplier <= 0.0) {
            anyNeg = true;
        }
        if (!anyHostileTarget && pPass->Target != nullptr) {
            if (auto* pPassTgt = abstract_cast<TechnoClass*>(pPass->Target)) {
                anyHostileTarget = IsHostileToPlayer(pPassTgt, pPlayer);
            }
        }
    }
    outShouldCease = anyNeg && anyHostileTarget;
    return anyNeg;
}

} // namespace

ShooterBuildSummary BuildFriendShootersAndSort(
    SolverContext& ctx,
    HouseClass* pPlayer,
    RulesClass* pRules,
    int currentFrame,
    FireControlMode mode,
    bool allowSideEffects) noexcept {
    ShooterBuildSummary summary{};
    ctx.FriendCount = 0;
    const bool isMp = SessionClass::IsMultiplayer();

    auto processUnit = [&](TechnoClass* pUnit) noexcept {
        if (ctx.FriendCount >= kMaxFriends) {
            return;
        }
        if (!pUnit || !pUnit->IsAlive || pUnit->InLimbo || pUnit->Health <= 0) {
            return;
        }
        if (pUnit->Owner != pPlayer) {
            return;
        }
        if (mode == FireControlMode::SelectedOnly && !pUnit->IsSelected) {
            return;
        }

        // Negative firepower already ceased silently by RunFastCeaseFireGuard
        if (pUnit->FirepowerMultiplier <= 0.0) {
            return;
        }

        const AbstractType rtti = pUnit->WhatAmI();

        // Skip disabled / controlled / spawner carriers / spawned children / aircraft (kept on native AI/player control)
        if (pUnit->EMPLockRemaining > 0 || pUnit->Deactivated || pUnit->BeingWarpedOut ||
            pUnit->SpawnManager != nullptr || pUnit->SpawnOwner != nullptr || rtti == AbstractType::Aircraft) {
            return;
        }

        // Garrisoned civilian/bunker buildings cycle heterogeneous Occupants[FiringOccupantIndex]; preserve native behavior.
        if (rtti == AbstractType::Building && static_cast<BuildingClass*>(pUnit)->Occupants.Count > 0) {
            return;
        }

        const auto aresExt = AresInterop::ReadTechnoExt(pUnit);
        if (aresExt.Valid && (aresExt.DisableWeaponRemaining > 0 || aresExt.DriverKilled)) {
            return;
        }

        TechnoTypeClass* pType = pUnit->GetTechnoType();
        if (!pType) {
            return;
        }

        // OpenTopped negative-firepower passenger veto: keep consistent with 1-frame Guard so
        // full-solve ticks never re-assign targets to a transport holding a reversed/disarmed passenger.
        bool ceaseNegTransport = false;
        if (HasNonFiringOpenToppedPassenger(pUnit, pType, pPlayer, ceaseNegTransport)) {
            if (ceaseNegTransport && allowSideEffects) {
                OrderDispatcher::CeaseFireSilent(pUnit, CeaseFireReason::AntiHealNegFP);
            }
            return;
        }

        const UnitProfile& prof = UnitProfileCache::GetOrBuild(pType);
        if (prof.OptOutAuto) {
            return;
        }

        const bool isLandNotOk = (pType->LandTargeting == LandTargetingType::Land_Not_OK);
        const bool waterOnly = IsNavalOnly(pType);
        if (isLandNotOk && !waterOnly && ctx.SampleAirEnemy == nullptr) {
            return;
        }

        if (IsMissionBlockedForAuto(pUnit->CurrentMission)) {
            return;
        }

        const uint32_t uid = static_cast<uint32_t>(pUnit->UniqueID);
        if (FireControlState::IsUnderManualOverride(uid, currentFrame)) {
            ++summary.SkippedManualCount;
            return;
        }

        // Yield indefinitely if player force-attacked a friendly/neutral/ground target (Ctrl+Click)
        // OR if player right-clicked a specific hostile target and the unit is still executing Mission::Attack on it.
        // Exception: Westwood's post-MindControl Restore_Mission zombie friendly-fire target (non-manual, non-Berzerk,
        // harmful weapon on ally) is NOT skipped — it is marked for immediate retarget/ceasefire without mutating
        // live game state here (preserving read-only dry-run safety for F9 snapshot export).
        bool curTargetUnintendedAlly = false;
        if (pUnit->Target != nullptr) {
            auto* pCurTgtTech = abstract_cast<TechnoClass*>(pUnit->Target);
            if (!pCurTgtTech || !IsHostileToPlayer(pCurTgtTech, pPlayer)) {
                if (pCurTgtTech != nullptr &&
                    IsUnintendedFriendlyTarget(pUnit, pCurTgtTech, pPlayer, currentFrame)) {
                    curTargetUnintendedAlly = true;
                } else {
                    ++summary.SkippedManualCount;
                    return;
                }
            } else if (pUnit->CurrentMission == Mission::Attack &&
                       FireControlState::IsManualTargetLocked(uid, static_cast<uint32_t>(pCurTgtTech->UniqueID), currentFrame)) {
                ++summary.SkippedManualCount;
                return;
            }
        }

        // FootClass movement / planning / OpportunityFire check
        bool isMoving = false;
        if (auto* pFoot = abstract_cast<FootClass*>(pUnit)) {
            if (pFoot->PlanningPathIdx != -1) {
                return;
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
                    return;
                }
                if (auto* pUnitType = abstract_cast<UnitTypeClass*>(pType)) {
                    if (pUnitType->DeployToFire) {
                        return;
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
                if (!HasCaptureSlot(infMc, pCap->ControlNodes.Count, pCap->MaxControlNodes)) {
                    return;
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
                    if (pUnit->Target != nullptr && allowSideEffects) {
                        OrderDispatcher::CeaseFireSilent(pUnit, CeaseFireReason::MindOverload);
                    }
                    return;
                }
            }
            activeChannel = ChannelBits::MindControl;
        } else if (prof.HasTemporal) {
            activeChannel = ChannelBits::Temporal;
        } else if (prof.PreferControlChannel) {
            activeChannel = ChannelBits::Control;
        } else if (!prof.HasDirectDamage && !prof.IsOpenTopped && !prof.IsGunner) {
            return;
        }

        TechnoClass* pCurTgt = (!curTargetUnintendedAlly && pUnit->Target)
            ? abstract_cast<TechnoClass*>(pUnit->Target)
            : nullptr;
        int curEnemyIdx = pCurTgt ? ctx.FindEnemyIndexFast(pCurTgt) : -1;
        bool curTargetInvuln = curTargetUnintendedAlly;
        if (pCurTgt && curEnemyIdx < 0 && pCurTgt->IsAlive && !pCurTgt->InLimbo && pCurTgt->Health > 0) {
            if (pCurTgt->IsIronCurtained() || pCurTgt->ArmorMultiplier >= kInvulnArmorThreshold) {
                curTargetInvuln = true;
            }
        }

        // Route B3 Multiplayer virtual target lookahead:
        // If this own unit already has an unexpired in-flight SilentRetarget to an enemy that is
        // still alive in ctx.Enemies, treat that enemy as its effective CurEnemyIdx so the solver
        // reserves its AllocHp and avoids duplicate packets / multi-unit overkill during MaxAhead flight.
        if (isMp) {
            const uint32_t pendingTgtUid = MpB3Transport::GetPendingRetargetTarget(uid, currentFrame);
            if (pendingTgtUid != 0u) {
                TargetClass pt{};
                pt.m_ID = static_cast<int>(pendingTgtUid);
                pt.m_RTTI = static_cast<unsigned char>(AbstractType::Abstract);
                if (TechnoClass* pPendingTgt = pt.As_Techno()) {
                    const int pendingIdx = ctx.FindEnemyIndexFast(pPendingTgt);
                    if (pendingIdx >= 0) {
                        curEnemyIdx = pendingIdx;
                        curTargetInvuln = false;
                    }
                }
            }
        }

        // Pre-resolve active weapons (so Step 3 inner loop makes ZERO engine calls!)
        const auto firepower = ReadFirepower(pUnit, pRules);
        const double effFp = firepower.Product();
        FriendSnap& f = ctx.Friends[ctx.FriendCount];
        f = FriendSnap{};
        f.Ptr                     = pUnit;
        f.Type                    = pType;
        f.DamageSelf              = pType ? pType->DamageSelf : true;
        f.Coord                   = pUnit->GetCoords();
        f.UniqueId                = uid;
        f.FacingRaw               = pUnit->PrimaryFacing.Current().Raw;
        f.CurEnemyIdx             = static_cast<int16_t>(curEnemyIdx);
        f.RearmLeft               = static_cast<int16_t>(pUnit->RearmTimer.GetTimeLeft());
        f.AirRangeBonus           = pType->AirRangeBonus;
        f.EffFirepowerMult        = effFp;
        f.ActiveChannel           = activeChannel;
        f.NavalTargeting          = static_cast<uint8_t>(pType->NavalTargeting);
        f.ProfileControlMask      = prof.ControlEffectMask;
        f.CurControlNodes         = curCtrlNodes;
        f.MaxControlNodes         = maxCtrlNodes;
        f.SelfHealthRatio         = selfHpRatio;
        f.InfiniteMindControl     = infMc;
        f.IsTurretlessSlowTurn    = prof.IsTurretlessSlowTurn;
        f.HasEmpEffect            = prof.HasEmpEffect;
        f.HasCurrentTarget        = (pUnit->Target != nullptr);
        f.IsInAir                 = pUnit->IsInAir();
        f.IsMoving                = isMoving;
        f.HasTurret               = pUnit->HasTurret();
        f.IsGattling              = pType->IsGattling;
        f.PreferSecondaryOnGround = (pType->LandTargeting == LandTargetingType::Land_Secondary);
        f.CurTargetInvuln         = curTargetInvuln;

        if (!f.IsInAir) {
            if (CellClass* pCell = pUnit->GetCell()) {
                const int lvl = static_cast<int>(pCell->Level) + (pUnit->OnBridge ? CellClass::BridgeLevels : 0);
                f.CellLevel = static_cast<int8_t>(std::clamp(lvl, 0, kElevLutSize - 1));
            }
        }

        // Resolve cross-cycle cliff/wall LOS block memory for this shooter (O(1) per shooter, zero Step 3 hash lookup)
        ctx.ResolveLosBlockedForShooter(uid, f.Coord, currentFrame, f.LosBlockedEnemyIdx);
        if (curEnemyIdx >= 0 && f.IsEnemyLosMemoBlocked(curEnemyIdx)) {
            f.CurTargetLosBlocked = true;
        }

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

        auto registerWeapon = [&](ResolvedWeapon& rw) {
            rw.WaterOnly = waterOnly && !rw.CanAA;
            if (rw.EvalWeapon == nullptr || !(rw.CanAG || rw.WaterOnly || (rw.CanAA && hasAnyAirEnemy))) {
                return;
            }
            const bool isPrimarySlot = (f.WeaponCount == 0);
            f.Weapons[f.WeaponCount++] = rw;

            int32_t queryRadius = rw.EffMaxRange + f.ExtraRangeBonusLeptons;
            if ((rw.CanAG || rw.WaterOnly) && !rw.IsArcing && ctx.MaxBuildingRangeBonus > 0) {
                queryRadius += ctx.MaxBuildingRangeBonus;
            }
            if (rw.CanAA && hasAnyAirEnemy && f.AirRangeBonus > 0) {
                queryRadius += f.AirRangeBonus;
            }
            if (rw.SubjectToElevation && !f.IsInAir && ctx.LowestGroundZ < f.Coord.Z) {
                const int32_t drop = f.Coord.Z - ctx.LowestGroundZ;
                const int32_t lvlDiff = std::clamp((drop / kLevelLeptonHeight) + 1, 1, kElevLutSize - 1);
                queryRadius += rw.IsArcing
                    ? ctx.RangeParams.ElevBonusArcing[lvlDiff]
                    : ctx.RangeParams.ElevBonusDirect[lvlDiff];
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
                                      const hit::Firepower& weaponEffFp, bool landNotOk, const AresTechnoExtInfo& extInfo) {
            if (f.WeaponCount >= 2) {
                return;
            }
            ResolvedWeapon rw{};
            FillResolvedWeapon(rw, pRngWpn, pEvalWpn, slotIdx, pOwnerUnit, pOwnerType, weaponEffFp, landNotOk, extInfo, pRules);
            registerWeapon(rw);
        };

        auto addDirectWeapon = [&](WeaponTypeClass* pRngWpn, WeaponTypeClass* pEvalWpn, int8_t slotIdx) {
            addDirectWeaponFor(pRngWpn, pEvalWpn, slotIdx, pUnit, pType, firepower, isLandNotOk, aresExt);
        };

        auto addSpecialWeapon = [&](WeaponTypeClass* pRngWpn, WeaponTypeClass* pEvalWpn, int8_t slotIdx) {
            if (f.WeaponCount >= 2) {
                return;
            }
            ResolvedWeapon rw{};
            FillResolvedSpecialWeapon(rw, pRngWpn, pEvalWpn, slotIdx, activeChannel, pUnit, pType, prof, effFp, isLandNotOk, aresExt, pRules);
            registerWeapon(rw);
        };

        // Ammo == 0 / NoAmmoWeapon fallback for conventional weapons:
        // Mirrors Ares 3.0 TechnoClass_SelectWeapon_NoAmmoWeapon (Hooks.Ammo.cpp:119) so empty-ammo units either:
        //  1) cleanly skip if genuinely ammo-blocked (e.g. CHRTNK InitialAmmo=0 -> ILLEGAL/AMMO), OR
        //  2) dynamically route to the live fallback slot & channel (e.g. SEITAAD/CBRIS Control->Direct, COMA/ABRM/HTNK/COND/HCAN slot 1).
        const bool isHybridControlPrimaryLoaded =
            !prof.HasMindControl && !prof.HasTemporal && !pType->IsGattling && !pType->Gunner &&
            pType->Ammo > 0 && pUnit->Ammo > 0 &&
            prof.SlotChannel[0] == ChannelBits::Control &&
            prof.SlotChannel[1] == ChannelBits::Direct;

        if (waterOnly) {
            // Only the hull primary. SHARK's ammo belongs to its manual deploy weapon.
            if (auto* unit = abstract_cast<UnitClass*>(pUnit)) {
                if (unit->Deploying || unit->Undeploying || unit->Deployed) return;
            }
            auto* slot = pUnit->GetWeapon(0);
            auto* primary = slot ? slot->WeaponType : nullptr;
            if (!primary || !primary->Warhead || primary->AreaFire || primary->NeverUse) return;
            if (primary->Warhead->Psychedelic) {
                f.ActiveChannel = activeChannel = ChannelBits::Control;
                addSpecialWeapon(primary, primary, 0);
            } else {
                addDirectWeapon(primary, primary, 0);
            }
        } else if (!prof.HasMindControl && pType->Ammo > 0 && pUnit->Ammo == 0) {
            auto tryProbeEmptyAmmo = [&](TechnoClass* pProbe) -> int {
                if (!pProbe) {
                    return -1;
                }
                const int wIdx = pUnit->SelectWeapon(pProbe);
                if (wIdx < 0) {
                    return -1;
                }
                const FireError fe = pUnit->GetFireError(pProbe, wIdx, false);
                if (fe == FireError::AMMO || fe == FireError::ILLEGAL) {
                    return -1;
                }
                return wIdx;
            };

            TechnoClass* pPrimaryProbe = pCurTgt ? pCurTgt : (ctx.SampleGroundEnemy ? ctx.SampleGroundEnemy : ctx.SampleAirEnemy);
            int liveWpnIdx = tryProbeEmptyAmmo(pPrimaryProbe);
            if (liveWpnIdx < 0 && pPrimaryProbe != ctx.SampleGroundEnemy && ctx.SampleGroundEnemy != nullptr) {
                liveWpnIdx = tryProbeEmptyAmmo(ctx.SampleGroundEnemy);
            }
            if (liveWpnIdx < 0 && pPrimaryProbe != ctx.SampleAirEnemy && ctx.SampleAirEnemy != nullptr) {
                liveWpnIdx = tryProbeEmptyAmmo(ctx.SampleAirEnemy);
            }
            if (liveWpnIdx >= 0) {
                if (WeaponStruct* pSlot = pUnit->GetWeapon(liveWpnIdx)) {
                    if (WeaponTypeClass* pLiveWpn = pSlot->WeaponType) {
                        const WeaponPayloadInfo livePayload = UnitProfileCache::ResolveWeaponPayload(pLiveWpn);
                        const uint8_t liveChannel = UnitProfileCache::ClassifyWeaponChannel(pLiveWpn, livePayload);
                        if (liveChannel != ChannelBits::None && liveChannel != ChannelBits::MindControl) {
                            activeChannel = liveChannel;
                            f.ActiveChannel = liveChannel;
                            if (liveChannel == ChannelBits::Direct) {
                                addDirectWeapon(pLiveWpn, pLiveWpn, static_cast<int8_t>(liveWpnIdx));
                            } else {
                                addSpecialWeapon(pLiveWpn, pLiveWpn, static_cast<int8_t>(liveWpnIdx));
                            }
                        }
                    }
                }
            }
        } else if (isHybridControlPrimaryLoaded) {
            // Loaded ammo-based Control+Direct hybrid (e.g. SEITAAD EMP shell, CBRIS SpaceComEMP):
            // Use Channel C for the primary EMP/debuff shot; switches automatically to Direct slot 1 once Ammo == 0.
            activeChannel = ChannelBits::Control;
            f.ActiveChannel = ChannelBits::Control;
            if (WeaponStruct* pSlot0 = pUnit->GetWeapon(0)) {
                addSpecialWeapon(pSlot0->WeaponType, pSlot0->WeaponType, 0);
            }
        } else if (activeChannel == ChannelBits::MindControl) {
            WeaponStruct* pSlot0 = pUnit->GetWeapon(0);
            WeaponTypeClass* pWpn = (pSlot0 && pSlot0->WeaponType && pSlot0->WeaponType->Warhead && pSlot0->WeaponType->Warhead->MindControl)
                ? pSlot0->WeaponType
                : prof.ControlWeapon;
            if (pWpn) {
                addSpecialWeapon(pWpn, pWpn, (pSlot0 && pSlot0->WeaponType == pWpn) ? 0 : prof.ControlWeaponIdx);
            }
        } else if (activeChannel == ChannelBits::Temporal) {
            WeaponStruct* pSlot0 = pUnit->GetWeapon(0);
            WeaponTypeClass* pWpn = (pSlot0 && pSlot0->WeaponType && pSlot0->WeaponType->Warhead && pSlot0->WeaponType->Warhead->Temporal)
                ? pSlot0->WeaponType
                : prof.ControlWeapon;
            if (pWpn) {
                const int8_t tempSlot = (pSlot0 && pSlot0->WeaponType == pWpn) ? 0 : prof.ControlWeaponIdx;
                addSpecialWeapon(pWpn, pWpn, tempSlot);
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
        } else if (rtti == AbstractType::Infantry && pType->DeployFire) {
            TechnoClass* pProbeTgt = pCurTgt ? pCurTgt : (ctx.SampleGroundEnemy ? ctx.SampleGroundEnemy : ctx.SampleAirEnemy);
            if (pProbeTgt) {
                const int wIdx = pUnit->SelectWeapon(pProbeTgt);
                if (wIdx >= 0) {
                    if (WeaponStruct* pSlot = pUnit->GetWeapon(wIdx)) {
                        addDirectWeapon(pSlot->WeaponType, pSlot->WeaponType, static_cast<int8_t>(wIdx));
                    }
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
        if (!waterOnly && activeChannel == ChannelBits::Direct && f.WeaponCount == 0 && prof.IsOpenTopped && pUnit->Passengers.NumPassengers > 0) {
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
                const auto passFp = ReadFirepower(pBestPass, pRules);
                const AresTechnoExtInfo passExt = AresInterop::ReadTechnoExt(pBestPass);
                const bool passLandNotOk = (pBestPassType->LandTargeting == LandTargetingType::Land_Not_OK);
                addDirectWeaponFor(pBestPassWpn, pBestPassWpn, bestPassSlot, pBestPass, pBestPassType, passFp, passLandNotOk, passExt);
                if (f.WeaponCount > 0) {
                    f.UsesPassengerWeapon = true;
                }
            }
        }

        if (f.WeaponCount == 0) {
            if (curTargetInvuln && allowSideEffects) {
                OrderDispatcher::CeaseFireSilent(pUnit, CeaseFireReason::InvulnShell);
            }
            return;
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
                    if (f.Weapons[wi].CanTarget(curE) &&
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
    };

    if (mode == FireControlMode::SelectedOnly) {
        const auto& selected = ObjectClass::CurrentObjects;
        for (int i = 0; i < selected.Count && ctx.FriendCount < kMaxFriends; ++i) {
            if (auto* pUnit = abstract_cast<TechnoClass*>(selected.Items[i])) {
                processUnit(pUnit);
            }
        }
    } else {
        const auto& technos = TechnoClass::Array;
        for (int i = 0; i < technos.Count && ctx.FriendCount < kMaxFriends; ++i) {
            processUnit(technos.Items[i]);
        }
    }

    SortFriendShooters(ctx);

    return summary;
}

} // namespace sfc
