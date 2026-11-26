#pragma once

#include <cstdint>

class AbstractClass;
class TechnoClass;

namespace sfc {

// Dual-track safe order dispatcher:
// - Track 1 (Primary): Silent in-range targeting via TechnoClass::SetTarget + ShouldLoseTargetNow=true.
//   Zero halt during player move/kiting, preserves AttackMove & Shift NavQueue, zero 7-frame target flash,
//   zero OutList latency.
// - Track 2 (Fallback): Native EventClass::OutList throttled MegaMission / Stop wrapper
//   (guarded by OutList.Count < 110 and MaxOrdersPerFrame <= 20) for special units needing Mission change.
class OrderDispatcher {
public:
    static constexpr int kMaxOrdersPerFrame = 20;
    static constexpr int kOutListSafeLimit  = 110;

    // Silently redirect a unit's weapon/turret target without touching Destination/Mission/NavQueue.
    // Returns true if Target actually changed.
    static bool AssignTargetSilent(TechnoClass* pUnit, AbstractClass* pTarget, bool isMoving) noexcept;

    // Safely stop firing (e.g. FirepowerMultiplier <= 0 anti-heal breaker) without halting movement.
    // Returns true if an active firing target was cleared or suppressed.
    static bool CeaseFireSilent(TechnoClass* pUnit) noexcept;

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
