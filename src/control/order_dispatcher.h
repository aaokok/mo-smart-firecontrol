#pragma once

#include "bridge/mp_b3_transport.h"

#include <cstdint>

class AbstractClass;
class TechnoClass;

namespace sfc {

// Dual-mode safe order dispatcher:
// - Singleplayer (Track 1 Direct): Zero-latency silent in-range targeting via TechnoClass::SetTarget
//   + ShouldLoseTargetNow=true. Preserves movement/kiting, AttackMove & Shift NavQueue, zero target flash.
// - Multiplayer (Route B3 Sync): Automatically serializes AssignTargetSilent / CeaseFireSilent into
//   10-byte EventType::Archive (0x1E) sentinel packets via MpB3Transport; Hook E (0x004C6CB0) executes
//   ExecuteAssignTargetSilentDirect / ExecuteCeaseFireSilentDirect deterministically on every peer.
// - Track 2 (Fallback): Native EventClass::OutList throttled MegaMission / Stop wrapper.
class OrderDispatcher {
public:
    static constexpr int kMaxOrdersPerFrame = 20;
    static constexpr int kOutListSafeLimit  = 110;

    // Session-aware smart entry points (direct in SP; Route B3 Archive sentinel in MP).
    static bool AssignTargetSilent(
        TechnoClass* pUnit,
        AbstractClass* pTarget,
        bool isMoving,
        bool isSpecialChannel = false) noexcept;

    static bool CeaseFireSilent(
        TechnoClass* pUnit,
        CeaseFireReason reason = CeaseFireReason::General) noexcept;

    // Low-level direct game-state mutators:
    // ONLY call in Singleplayer OR inside Hook E (EventClass::Execute) for synchronized MP execution!
    static bool ExecuteAssignTargetSilentDirect(
        TechnoClass* pUnit,
        AbstractClass* pTarget,
        bool isMoving,
        bool countLocalStats = true) noexcept;

    static bool ExecuteCeaseFireSilentDirect(
        TechnoClass* pUnit,
        bool countLocalStats = true) noexcept;

    // Native EventClass::OutList MegaMission(Attack) dispatch with strict queue/rate limits.
    static bool DispatchMegaMissionAttack(
        TechnoClass* pUnit,
        AbstractClass* pTarget,
        int& ordersThisFrame) noexcept;

    // Native EventClass::OutList IDLE/STOP dispatch (reserved for stationary edge cases).
    static bool DispatchStopEvent(
        TechnoClass* pUnit,
        int& ordersThisFrame) noexcept;
};

} // namespace sfc
