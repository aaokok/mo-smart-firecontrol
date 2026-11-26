#include "solver/cease_fire_guard.h"

#include "control/order_dispatcher.h"
#include "solver/solver_context.h"

#include <FootClass.h>
#include <HouseClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>

namespace sfc {

void RunFastCeaseFireGuard(int currentFrame, FireControlMode mode) noexcept {
    HouseClass* pPlayer = HouseClass::CurrentPlayer;
    if (!pPlayer) {
        return;
    }
    const auto& technos = TechnoClass::Array;
    for (int i = 0; i < technos.Count; ++i) {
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
        // Fast scalar short-circuit: skip idle units/buildings with zero virtual calls
        if (!pUnit->Target) {
            continue;
        }

        // Only guard against hostile Techno targets (never interfere with Ctrl+Click friendly/ground fire)
        auto* pTgtTech = abstract_cast<TechnoClass*>(pUnit->Target);
        if (!pTgtTech || !IsHostileToPlayer(pTgtTech, pPlayer)) {
            continue;
        }

        // Case 1: Negative / zero firepower (e.g., SUPR -0.5x heal reversal, RACC 0x) -> ALWAYS cease fire!
        if (pUnit->FirepowerMultiplier <= 0.0) {
            OrderDispatcher::CeaseFireSilent(pUnit);
            continue;
        }

        // Case 1b: OpenTopped passenger negative firepower guard (scalar NumPassengers > 0 short-circuit: 0 cost for 99% units)
        if (pUnit->Passengers.NumPassengers > 0) {
            if (auto* pType = pUnit->GetTechnoType()) {
                if (pType->OpenTopped) {
                    bool anyNegPass = false;
                    for (FootClass* pPass = pUnit->Passengers.GetFirstPassenger();
                         pPass != nullptr;
                         pPass = abstract_cast<FootClass*>(pPass->NextObject)) {
                        if (pPass->FirepowerMultiplier <= 0.0) {
                            anyNegPass = true;
                            break;
                        }
                    }
                    if (anyNegPass) {
                        OrderDispatcher::CeaseFireSilent(pUnit);
                        continue;
                    }
                }
            }
        }

        // Case 2: Invulnerable enemy shell (Iron Curtain / 99x SIEG freeze) -> cease fire unless under manual click
        if (pTgtTech->IsIronCurtained() || pTgtTech->ArmorMultiplier >= solver_cfg::kInvulnArmorThreshold) {
            const uint32_t uid = static_cast<uint32_t>(pUnit->UniqueID);
            if (!FireControlState::IsUnderManualOverride(uid, currentFrame)) {
                OrderDispatcher::CeaseFireSilent(pUnit);
            }
        }
    }
}

} // namespace sfc
