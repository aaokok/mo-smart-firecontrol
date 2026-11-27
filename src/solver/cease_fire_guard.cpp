#include "solver/cease_fire_guard.h"

#include "control/order_dispatcher.h"
#include "solver/solver_context.h"

#include <CaptureManagerClass.h>
#include <FootClass.h>
#include <HouseClass.h>
#include <ObjectClass.h>
#include <RulesClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>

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

} // namespace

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
                        OrderDispatcher::CeaseFireSilent(pUnit);
                        return;
                    }
                }
            }
        }

        // Only guard hull against hostile Techno targets (never interfere with Ctrl+Click friendly/ground fire)
        if (!hullHasHostileTgt) {
            return;
        }

        // Case 1: Negative / zero firepower (e.g., SUPR -0.5x heal reversal, RACC 0x) -> ALWAYS cease fire!
        if (pUnit->FirepowerMultiplier <= 0.0) {
            OrderDispatcher::CeaseFireSilent(pUnit);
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
                    OrderDispatcher::CeaseFireSilent(pUnit);
                    return;
                }
            }
        }

        // Case 3: Invulnerable enemy shell (Iron Curtain / 99x SIEG freeze) -> cease fire unless manually locked
        if (pHullTgtTech->IsIronCurtained() || pHullTgtTech->ArmorMultiplier >= solver_cfg::kInvulnArmorThreshold) {
            if (!IsManualExempt(uid, pHullTgtTech, currentFrame)) {
                OrderDispatcher::CeaseFireSilent(pUnit);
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
