#include "control/order_dispatcher.h"

#include "control/fire_control_state.h"

#include <EventClass.h>
#include <FootClass.h>
#include <HouseClass.h>
#include <SessionClass.h>
#include <TargetClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>

namespace sfc {
namespace {

bool CanWriteWorld() noexcept {
    const auto access = MpB3Transport::Access();
    return SessionClass::IsSingleplayer() ? access.LocalControl : access.Execute;
}

// Do NOT extend TargetingTimer while an AttackMove unit is still marching (!HaveAttackMoveTarget).
// TechnoClass::AI only calls FootClass::UpdateAttackMove() when TargetingTimer == 0 to transition
// from marching into stationary Attack engagement; resetting it every 4 frames starves UpdateAttackMove().
bool ShouldPreserveAttackMoveTimer(TechnoClass* pUnit) noexcept {
    if (auto* pFoot = abstract_cast<FootClass*>(pUnit)) {
        return pFoot->MegaMission == Mission::AttackMove && !pFoot->HaveAttackMoveTarget;
    }
    return false;
}

} // namespace

bool OrderDispatcher::AssignTargetSilent(
    TechnoClass* pUnit,
    AbstractClass* pTarget,
    bool isMoving,
    bool isSpecialChannel) noexcept {
    if (!MpB3Transport::Access().LocalControl) return false;
    if (!pUnit || !pTarget || !pUnit->IsAlive || pUnit->InLimbo ||
        pUnit->SpawnManager != nullptr || pUnit->SpawnOwner != nullptr) {
        return false;
    }
    if (pUnit->Target == pTarget) {
        return false;
    }
    if (SessionClass::IsMultiplayer()) {
        auto* pTgtTechno = abstract_cast<TechnoClass*>(pTarget);
        if (!pTgtTechno) {
            return false;
        }
        return MpB3Transport::SubmitSilentRetarget(pUnit, pTgtTechno, isMoving, isSpecialChannel);
    }
    return ExecuteAssignTargetSilentDirect(pUnit, pTarget, isMoving, true);
}

bool OrderDispatcher::CeaseFireSilent(
    TechnoClass* pUnit,
    CeaseFireReason reason) noexcept {
    if (!MpB3Transport::Access().LocalControl) return false;
    if (!pUnit || !pUnit->IsAlive || pUnit->InLimbo ||
        pUnit->SpawnManager != nullptr || pUnit->SpawnOwner != nullptr) {
        return false;
    }
    if (SessionClass::IsMultiplayer()) {
        return MpB3Transport::SubmitSilentCeaseFire(pUnit, reason);
    }
    return ExecuteCeaseFireSilentDirect(pUnit, true);
}

bool OrderDispatcher::ExecuteAssignTargetSilentDirect(
    TechnoClass* pUnit,
    AbstractClass* pTarget,
    bool isMoving,
    bool countLocalStats) noexcept {
    if (!CanWriteWorld()) return false;
    if (!pUnit || !pTarget || !pUnit->IsAlive || pUnit->InLimbo ||
        pUnit->SpawnManager != nullptr || pUnit->SpawnOwner != nullptr) {
        return false;
    }
    if (pUnit->Target == pTarget) {
        return false;
    }

    // Replicate native TechnoClass::Target_Something_Nearby silent target switch:
    // modifies TarCom only without touching Destination, CurrentMission, AttackMove, or NavQueue.
    pUnit->SetTarget(pTarget);
    pUnit->ShouldLoseTargetNow = 1;

    // Defer vanilla TargetingTimer slightly so Greatest_Threat does not immediately overwrite us
    // without touching engine RNG (while preserving AttackMove marching transition).
    if (!ShouldPreserveAttackMoveTimer(pUnit) && pUnit->TargetingTimer.GetTimeLeft() < 12) {
        pUnit->TargetingTimer.Start(12);
    }

    if (auto* pType = pUnit->GetTechnoType()) {
        // NAUT's hidden magnetic field acts locally, independently of the hull's torpedo target.
        if (pType->OpenTopped && !pType->Underwater && pUnit->Passengers.NumPassengers > 0) {
            for (FootClass* pPass = pUnit->Passengers.GetFirstPassenger();
                 pPass != nullptr;
                 pPass = abstract_cast<FootClass*>(pPass->NextObject)) {
                if (pPass->FirepowerMultiplier <= 0.0) {
                    if (pPass->Target != nullptr) {
                        pPass->SetTarget(nullptr);
                    }
                    if (pPass->TargetingTimer.GetTimeLeft() < 16) {
                        pPass->TargetingTimer.Start(16);
                    }
                } else {
                    pPass->SetTarget(pTarget);
                    pPass->ShouldLoseTargetNow = 1;
                    if (pPass->TargetingTimer.GetTimeLeft() < 12) {
                        pPass->TargetingTimer.Start(12);
                    }
                }
            }
        }
    }

    if (countLocalStats) {
        auto& st = FireControlState::Stats();
        ++st.TotalSilentRetargets;
        if (isMoving) {
            ++st.TotalMovingRetargets;
        }
    }
    return true;
}

bool OrderDispatcher::ExecuteCeaseFireSilentDirect(
    TechnoClass* pUnit,
    bool countLocalStats) noexcept {
    if (!CanWriteWorld()) return false;
    if (!pUnit || !pUnit->IsAlive || pUnit->InLimbo ||
        pUnit->SpawnManager != nullptr || pUnit->SpawnOwner != nullptr) {
        return false;
    }

    bool acted = false;
    if (pUnit->Target != nullptr) {
        pUnit->SetTarget(nullptr);
        acted = true;
    }
    if (pUnit->Passengers.NumPassengers > 0) {
        if (auto* pType = pUnit->GetTechnoType()) {
            if (pType->OpenTopped) {
                for (FootClass* pPass = pUnit->Passengers.GetFirstPassenger();
                     pPass != nullptr;
                     pPass = abstract_cast<FootClass*>(pPass->NextObject)) {
                    if (pPass->Target != nullptr) {
                        pPass->SetTarget(nullptr);
                        acted = true;
                    }
                    if (pPass->TargetingTimer.GetTimeLeft() < 16) {
                        pPass->TargetingTimer.Start(16);
                    }
                }
            }
        }
    }

    // Suppress automatic re-acquisition while negative firepower / disarm persists.
    // Never issues EventType::Idle/Stop so retreating units do not slam on the brakes,
    // and preserve AttackMove marching timer so UpdateAttackMove() is never starved.
    if (!ShouldPreserveAttackMoveTimer(pUnit) && pUnit->TargetingTimer.GetTimeLeft() < 16) {
        pUnit->TargetingTimer.Start(16);
    }

    if (acted && countLocalStats) {
        ++FireControlState::Stats().TotalCeaseFireBreaks;
    }
    return acted;
}

bool OrderDispatcher::DispatchMegaMissionAttack(
    TechnoClass* pUnit,
    AbstractClass* pTarget,
    int& ordersThisFrame) noexcept {
    if (!SessionClass::IsSingleplayer() || !MpB3Transport::Access().LocalControl) return false;
    if (!pUnit || !pTarget || !pUnit->Owner) {
        return false;
    }
    if (ordersThisFrame >= kMaxOrdersPerFrame) {
        return false;
    }
    if (EventClass::OutList.Count >= kOutListSafeLimit) {
        return false;
    }

    EventClass ev(
        pUnit->Owner->ArrayIndex,
        TargetClass(pUnit),
        Mission::Attack,
        TargetClass(pTarget),
        TargetClass(),
        TargetClass());

    if (EventClass::OutList.Add(ev)) {
        ++ordersThisFrame;
        ++FireControlState::Stats().TotalEventOrders;
        return true;
    }
    return false;
}

bool OrderDispatcher::DispatchStopEvent(
    TechnoClass* pUnit,
    int& ordersThisFrame) noexcept {
    if (!SessionClass::IsSingleplayer() || !MpB3Transport::Access().LocalControl) return false;
    if (!pUnit || !pUnit->Owner) {
        return false;
    }
    if (ordersThisFrame >= kMaxOrdersPerFrame) {
        return false;
    }
    if (EventClass::OutList.Count >= kOutListSafeLimit) {
        return false;
    }

    EventClass ev(pUnit->Owner->ArrayIndex, EventType::Idle);
    ev.Idle.Whom = TargetClass(pUnit);

    if (EventClass::OutList.Add(ev)) {
        ++ordersThisFrame;
        ++FireControlState::Stats().TotalEventOrders;
        return true;
    }
    return false;
}

} // namespace sfc
