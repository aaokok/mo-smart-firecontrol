#pragma once

#include <cstdint>

namespace sfc {

enum class FireControlMode : uint8_t {
    Off = 0,
    SelectedOnly = 1,
    AllUnits = 2
};

struct UnitControlEntry {
    uint32_t UniqueId = 0;
    uint32_t ManualTargetUniqueId = 0;
    int32_t ManualAttackUntilFrame = -1;
    int32_t ManualHoldUntilFrame = -1;
    int32_t AutoRetargetUntilFrame = -1;
    int32_t LastTouchedFrame = -999;
};

struct SolverRuntimeStats {
    uint32_t TotalSilentRetargets = 0;
    uint32_t TotalMovingRetargets = 0;
    uint32_t TotalEventOrders = 0;
    uint32_t TotalCeaseFireBreaks = 0;
    uint32_t TotalLosChecks = 0;
    uint32_t TotalLosBlocked = 0;
    uint32_t TotalEngineProbes = 0;
    uint32_t EngineBudgetHitCycles = 0;
    uint32_t TotalLosMemoSkips = 0;
    uint32_t TotalSpecialChannelOrders = 0;

    int32_t LastCycleFrame = -1;
    int32_t LastCycleManaged = 0;
    int32_t LastCycleMovingFire = 0;
    int32_t LastCycleSkippedManual = 0;
    double LastCycleUs = 0.0;

    uint32_t TotalSolveCycles = 0;
    double TotalSolveUs = 0.0;
    double MaxSolveUs = 0.0;
    uint32_t ActiveSolveCycles = 0;
    double ActiveSolveUs = 0.0;
    double ActiveMaxSolveUs = 0.0;
    // Active solve latency histogram buckets (us): <50, <100, <200, <400, <800, <1600, <3200, >=3200
    uint32_t SolveHist[8]{};

    uint32_t GuardTicks = 0;
    double TotalGuardUs = 0.0;
    double MaxGuardUs = 0.0;
};

// Zero-heap, fixed-capacity state & manual override registry.
class FireControlState {
public:
    static constexpr int32_t kManualAttackCooldownFrames = 60;  // ~2.0s at 30 FPS
    static constexpr int32_t kManualStopCooldownFrames   = 45;  // ~1.5s at 30 FPS
    static constexpr int32_t kManualDeployCooldownFrames = 10;  // ~0.33s (stance switch)
    static constexpr int32_t kManualOtherCooldownFrames  = 45;  // Enter/Capture/Sabotage
    static constexpr int32_t kAutoRetargetCooldownFrames = 12;  // ~0.4s anti-chatter

    static void ResetMatch() noexcept;

    static FireControlMode GetMode() noexcept;
    static void SetMode(FireControlMode mode) noexcept;
    static FireControlMode CycleMode() noexcept;
    static const wchar_t* GetModeDisplayName(FireControlMode mode) noexcept;

    // Record human commands captured by Hook C1 / Hook C2.
    // extraDelayFrames adds Multiplayer MaxAhead so the manual window starts after execution.
    static void RecordHumanAttack(
        uint32_t uniqueId,
        int32_t currentFrame,
        uint32_t targetUniqueId = 0,
        int32_t extraDelayFrames = 0) noexcept;
    static void RecordHumanStop(uint32_t uniqueId, int32_t currentFrame, int32_t extraDelayFrames = 0) noexcept;
    static void RecordHumanDeploy(uint32_t uniqueId, int32_t currentFrame, int32_t extraDelayFrames = 0) noexcept;
    static void RecordHumanOtherOrder(uint32_t uniqueId, int32_t currentFrame, int32_t extraDelayFrames = 0) noexcept;
    static void ClearManualOverrideOnActiveOrder(uint32_t uniqueId, int32_t currentFrame) noexcept;

    // Query override / cooldown state for a unit.
    static bool IsUnderManualOverride(uint32_t uniqueId, int32_t currentFrame) noexcept;
    static bool IsManualTargetLocked(uint32_t uniqueId, uint32_t currentTargetUniqueId, int32_t currentFrame) noexcept;
    static bool IsInAutoRetargetCooldown(uint32_t uniqueId, int32_t currentFrame) noexcept;
    static void RecordAutoRetarget(uint32_t uniqueId, int32_t currentFrame, int32_t extraDelayFrames = 0) noexcept;

    // Periodically compacts stale entries only under high load (>= 75%) when expired entries exist.
    static void MaybePruneStaleEntries(int32_t currentFrame) noexcept;

    static SolverRuntimeStats& Stats() noexcept;
    static const SolverRuntimeStats& GetStats() noexcept;

private:
    static constexpr uint32_t kTableSize = 1024;  // Power of two
    static constexpr uint32_t kTableMask = kTableSize - 1;

    static UnitControlEntry* FindOrInsert(uint32_t uniqueId, int32_t currentFrame) noexcept;
    static UnitControlEntry* FindMutable(uint32_t uniqueId) noexcept;
    static const UnitControlEntry* Find(uint32_t uniqueId) noexcept;
};

} // namespace sfc
