#include "solver/cease_fire_guard.h"

#include "bridge/ares_interop.h"
#include "control/order_dispatcher.h"
#include "solver/damage_matrix_cache.h"
#include "solver/solver_context.h"
#include "solver/unit_profile_cache.h"

#include <CaptureManagerClass.h>
#include <FootClass.h>
#include <HouseClass.h>
#include <ObjectClass.h>
#include <RulesClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <WarheadTypeClass.h>
#include <WeaponTypeClass.h>

#include <algorithm>

namespace sfc {
namespace {

bool IsManualExempt(uint32_t unitUid, const TechnoClass* pTgtTech, int currentFrame) noexcept {
    if (FireControlState::IsUnderManualOverride(unitUid, currentFrame)) {
        return true;
    }
    if (pTgtTech) {
        const uint32_t tgtUid = static_cast<uint32_t>(pTgtTech->UniqueID);
        if (FireControlState::IsManualTargetLocked(unitUid, tgtUid, currentFrame)) {
            return true;
        }
    }
    return false;
}

bool IsSupportOrNonCombatMission(Mission m) noexcept {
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

} // namespace

bool IsUnintendedFriendlyTarget(
    TechnoClass* pUnit,
    TechnoClass* pTgtTech,
    HouseClass* pPlayer,
    int currentFrame) noexcept {
    if (!pUnit || !pTgtTech || !pPlayer || !pTgtTech->Owner) {
        return false;
    }
    // Only protect genuine allies (leave neutral civilian objects / walls / bridges alone for force-fire)
    if (pTgtTech->Owner != pPlayer && !pPlayer->IsAlliedWith(pTgtTech->Owner)) {
        return false;
    }
    // NEVER interfere with enemy-inflicted Berzerk / Chaos Gas status effect
    if (pUnit->Berzerk) {
        return false;
    }
    // Respect explicit player Ctrl+Click friendly force-fire or active manual override
    const uint32_t uid = static_cast<uint32_t>(pUnit->UniqueID);
    if (IsManualExempt(uid, pTgtTech, currentFrame)) {
        return false;
    }
    if (IsSupportOrNonCombatMission(pUnit->CurrentMission)) {
        return false;
    }
    // Preserve Building-to-Building interactions (e.g. Prism Tower PrismForwarding support beams)
    if (pUnit->WhatAmI() == AbstractType::Building && pTgtTech->WhatAmI() == AbstractType::Building) {
        return false;
    }

    TechnoTypeClass* pType = pUnit->GetTechnoType();
    TechnoTypeClass* pTgtType = pTgtTech->GetTechnoType();
    if (!pType || !pTgtType) {
        return false;
    }
    const UnitProfile& prof = UnitProfileCache::GetOrBuild(pType);
    if (prof.OptOutAuto || !prof.HasAnyWeapon) {
        return false;
    }

    // Verify the actual weapon pUnit would fire at pTgtTech is genuinely harmful (not healing/buff/Tesla charge)
    const int wIdx = pUnit->SelectWeapon(pTgtTech);
    WeaponStruct* pSlot = (wIdx >= 0) ? pUnit->GetWeapon(wIdx) : nullptr;
    WeaponTypeClass* pWpn = pSlot ? pSlot->WeaponType : nullptr;
    if (!pWpn || !pWpn->Warhead || pWpn->Damage <= 0) {
        return false;
    }
    WarheadTypeClass* pWH = pWpn->Warhead;
    if (pWH->ElectricAssault) {
        return false;
    }
    const AresWarheadExtInfo whExt = AresInterop::ReadWarheadExt(pWH);
    if (whExt.Valid && !whExt.AffectsEnemies) {
        return false;
    }
    if (!pWH->MindControl && !pWH->Temporal) {
        const CachedVerses cv = DamageMatrixCache::Query(pWH, static_cast<uint32_t>(pTgtType->Armor));
        if (!cv.Valid || cv.Verses <= 0.001f) {
            return false;
        }
    }
    return true;
}

void RunFastCeaseFireGuard(int currentFrame, FireControlMode mode) noexcept {
    HouseClass* pPlayer = HouseClass::CurrentPlayer;
    if (!pPlayer) {
        return;
    }

    int overloadSafeNodes = solver_cfg::kMindSafeDefaultNodes;
    if (RulesClass* pRules = RulesClass::Instance) {
        if (pRules->OverloadCount.Count > 0 && pRules->OverloadCount.Items[0] > 0) {
            overloadSafeNodes = pRules->OverloadCount.Items[0];
        }
    }

    auto guardUnit = [&](TechnoClass* pUnit) noexcept {
        if (!pUnit || !pUnit->IsAlive || pUnit->InLimbo || pUnit->Health <= 0) {
            return;
        }
        if (pUnit->Owner != pPlayer) {
            return;
        }
        if (mode == FireControlMode::SelectedOnly && !pUnit->IsSelected) {
            return;
        }
        // Preserve native AI/player control for spawner carriers (Quetzal/Carrier/Dreadnought/V3) & spawned children
        if (pUnit->SpawnManager != nullptr || pUnit->SpawnOwner != nullptr) {
            return;
        }

        const bool hasTarget = (pUnit->Target != nullptr);
        const bool hasPassengers = (pUnit->Passengers.NumPassengers > 0);
        // Fast scalar short-circuit: skip idle non-transport units/buildings with zero virtual calls
        if (!hasTarget && !hasPassengers) {
            return;
        }

        const uint32_t uid = static_cast<uint32_t>(pUnit->UniqueID);
        TechnoClass* pHullTgtTech = hasTarget ? abstract_cast<TechnoClass*>(pUnit->Target) : nullptr;
        const bool hullHasHostileTgt = (pHullTgtTech != nullptr) && IsHostileToPlayer(pHullTgtTech, pPlayer);

        // Case 0: OpenTopped passenger guard (MUST run even when pUnit->Target == nullptr because
        // EnteredOpenTopped submits passengers to Logic.AI() for independent targeting & firing!)
        if (hasPassengers) {
            if (auto* pType = pUnit->GetTechnoType()) {
                if (pType->OpenTopped) {
                    bool ceaseForNegPass = false;
                    bool ceaseForInvulnPass = false;
                    for (FootClass* pPass = pUnit->Passengers.GetFirstPassenger();
                         pPass != nullptr;
                         pPass = abstract_cast<FootClass*>(pPass->NextObject)) {
                        TechnoClass* pPassTgt = pPass->Target ? abstract_cast<TechnoClass*>(pPass->Target) : nullptr;
                        const bool passHasHostileTgt = (pPassTgt != nullptr) && IsHostileToPlayer(pPassTgt, pPlayer);

                        if (pPass->FirepowerMultiplier <= 0.0 && (passHasHostileTgt || hullHasHostileTgt)) {
                            ceaseForNegPass = true;
                            break;
                        }
                        if (passHasHostileTgt &&
                            (pPassTgt->IsIronCurtained() || pPassTgt->ArmorMultiplier >= solver_cfg::kInvulnArmorThreshold) &&
                            !IsManualExempt(uid, pPassTgt, currentFrame)) {
                            ceaseForInvulnPass = true;
                        }
                    }
                    if (ceaseForNegPass || ceaseForInvulnPass) {
                        OrderDispatcher::CeaseFireSilent(
                            pUnit,
                            ceaseForNegPass ? CeaseFireReason::AntiHealNegFP : CeaseFireReason::InvulnShell);
                        return;
                    }
                }
            }
        }

        // Non-hostile hull targets: stop Westwood's post-MindControl Restore_Mission zombie friendly-fire
        // within 1 frame, while strictly preserving player Ctrl+Click, Berzerk, healers, and ground force-fire.
        if (!hullHasHostileTgt) {
            if (pHullTgtTech != nullptr &&
                IsUnintendedFriendlyTarget(pUnit, pHullTgtTech, pPlayer, currentFrame)) {
                OrderDispatcher::CeaseFireSilent(pUnit, CeaseFireReason::UnintendedFriendly);
            }
            return;
        }

        // Case 1: Negative / zero firepower (e.g., SUPR -0.5x heal reversal, RACC 0x) -> ALWAYS cease fire!
        if (pUnit->FirepowerMultiplier <= 0.0) {
            OrderDispatcher::CeaseFireSilent(pUnit, CeaseFireReason::AntiHealNegFP);
            return;
        }

        // Case 2: 1-frame MIND infinite mind-control overload guard (closes the 1-3 frame gap between 4-frame ticks
        // where vanilla CannotControlAnyMore()==false allows passive acquire / retaliation to fire a 4th/5th shot).
        if (pUnit->CaptureManager != nullptr && pUnit->CaptureManager->InfiniteMindControl) {
            const int curNodes = pUnit->CaptureManager->ControlNodes.Count;
            if (curNodes >= overloadSafeNodes) {
                TechnoTypeClass* pSelfType = pUnit->GetTechnoType();
                const float selfHpRatio = (pSelfType && pSelfType->Strength > 0)
                    ? std::clamp(static_cast<float>(pUnit->Health) / static_cast<float>(pSelfType->Strength), 0.0f, 1.0f)
                    : 1.0f;
                TechnoTypeClass* pTgtType = pHullTgtTech->GetTechnoType();
                const double tgtCost = pTgtType
                    ? ((pTgtType->Cost > 0) ? static_cast<double>(pTgtType->Cost)
                        : ((pTgtType->Soylent > 0) ? static_cast<double>(pTgtType->Soylent) : 0.0))
                    : 0.0;
                const bool tgtIsBuilding = (pHullTgtTech->WhatAmI() == AbstractType::Building);
                const bool shouldBlock =
                    (curNodes >= overloadSafeNodes + 1) ||
                    (selfHpRatio <= solver_cfg::kMindOverloadMinHpRatio) ||
                    tgtIsBuilding ||
                    (tgtCost < solver_cfg::kMindOverloadMinTargetCost);
                if (shouldBlock && !IsManualExempt(uid, pHullTgtTech, currentFrame)) {
                    OrderDispatcher::CeaseFireSilent(pUnit, CeaseFireReason::MindOverload);
                    return;
                }
            }
        }

        // Case 3: Invulnerable enemy shell (Iron Curtain / 99x SIEG freeze) -> cease fire unless manually locked
        if (pHullTgtTech->IsIronCurtained() || pHullTgtTech->ArmorMultiplier >= solver_cfg::kInvulnArmorThreshold) {
            if (!IsManualExempt(uid, pHullTgtTech, currentFrame)) {
                OrderDispatcher::CeaseFireSilent(pUnit, CeaseFireReason::InvulnShell);
            }
        }
    };

    if (mode == FireControlMode::SelectedOnly) {
        const auto& selected = ObjectClass::CurrentObjects;
        for (int i = 0; i < selected.Count; ++i) {
            if (auto* pUnit = abstract_cast<TechnoClass*>(selected.Items[i])) {
                guardUnit(pUnit);
            }
        }
        return;
    }

    const auto& technos = TechnoClass::Array;
    for (int i = 0; i < technos.Count; ++i) {
        guardUnit(technos.Items[i]);
    }
}

} // namespace sfc
