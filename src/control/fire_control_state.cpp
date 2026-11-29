#include "control/fire_control_state.h"

#include <cstring>

namespace sfc {
namespace {

constexpr uint32_t kProbeLimit         = 32u;
constexpr uint32_t kPruneLoadThreshold = 768u; // 75% of 1024
constexpr int32_t  kPruneInterval      = 300;  // 10 seconds at 30 FPS
constexpr int32_t  kEntryStaleAge      = 900;  // 30 seconds untouched

FireControlMode g_mode = FireControlMode::SelectedOnly;
UnitControlEntry g_entries[1024]{};
UnitControlEntry g_scratchEntries[1024]{};
uint32_t g_activeCount = 0u;
int32_t g_lastPruneFrame = -999;
SolverRuntimeStats g_stats{};

inline uint32_t HashUniqueId(uint32_t id) noexcept {
    // Knuth multiplicative hash for 32-bit UniqueID
    return (id * 2654435761u) >> 22;
}

inline bool IsEntryExpired(const UnitControlEntry& e, int32_t currentFrame) noexcept {
    if (e.UniqueId == 0) {
        return false;
    }
    if (currentFrame < e.ManualAttackUntilFrame || currentFrame < e.ManualHoldUntilFrame) {
        return false;
    }
    if (currentFrame < e.AutoRetargetUntilFrame) {
        return false;
    }
    return (currentFrame - e.LastTouchedFrame) >= kEntryStaleAge;
}

} // namespace

void FireControlState::ResetMatch() noexcept {
    std::memset(g_entries, 0, sizeof(g_entries));
    g_activeCount = 0u;
    g_lastPruneFrame = -999;
    g_stats = SolverRuntimeStats{};
}

FireControlMode FireControlState::GetMode() noexcept {
    return g_mode;
}

void FireControlState::SetMode(FireControlMode mode) noexcept {
    g_mode = mode;
}

FireControlMode FireControlState::CycleMode() noexcept {
    switch (g_mode) {
    case FireControlMode::Off:
        g_mode = FireControlMode::SelectedOnly;
        break;
    case FireControlMode::SelectedOnly:
        g_mode = FireControlMode::AllUnits;
        break;
    case FireControlMode::AllUnits:
    default:
        g_mode = FireControlMode::Off;
        break;
    }
    return g_mode;
}

const wchar_t* FireControlState::GetModeDisplayName(FireControlMode mode) noexcept {
    switch (mode) {
    case FireControlMode::Off:
        return L"关闭";
    case FireControlMode::SelectedOnly:
        return L"仅选中单位";
    case FireControlMode::AllUnits:
        return L"全军自动";
    default:
        return L"未知";
    }
}

UnitControlEntry* FireControlState::FindMutable(uint32_t uniqueId) noexcept {
    if (uniqueId == 0) {
        return nullptr;
    }
    uint32_t idx = HashUniqueId(uniqueId) & kTableMask;
    for (uint32_t probe = 0; probe < kProbeLimit; ++probe) {
        auto& e = g_entries[idx];
        if (e.UniqueId == uniqueId) {
            return &e;
        }
        if (e.UniqueId == 0) {
            return nullptr;
        }
        idx = (idx + 1) & kTableMask;
    }
    return nullptr;
}

const UnitControlEntry* FireControlState::Find(uint32_t uniqueId) noexcept {
    return FindMutable(uniqueId);
}

UnitControlEntry* FireControlState::FindOrInsert(uint32_t uniqueId, int32_t currentFrame) noexcept {
    if (uniqueId == 0) {
        return nullptr;
    }
    uint32_t idx = HashUniqueId(uniqueId) & kTableMask;
    constexpr uint32_t kInvalidSlot = ~0u;
    uint32_t firstExpiredIdx = kInvalidSlot;
    uint32_t oldestIdx = idx;
    int32_t oldestFrame = 0x7FFFFFFF;
    uint32_t oldestNonManualIdx = kInvalidSlot;
    int32_t oldestNonManualFrame = 0x7FFFFFFF;

    for (uint32_t probe = 0; probe < kProbeLimit; ++probe) {
        auto& e = g_entries[idx];
        if (e.UniqueId == uniqueId) {
            e.LastTouchedFrame = currentFrame;
            return &e;
        }
        if (e.UniqueId == 0) {
            if (firstExpiredIdx != kInvalidSlot) {
                auto& reused = g_entries[firstExpiredIdx];
                reused = UnitControlEntry{};
                reused.UniqueId = uniqueId;
                reused.LastTouchedFrame = currentFrame;
                return &reused;
            }
            e = UnitControlEntry{};
            e.UniqueId = uniqueId;
            e.LastTouchedFrame = currentFrame;
            ++g_activeCount;
            return &e;
        }
        if (firstExpiredIdx == kInvalidSlot && IsEntryExpired(e, currentFrame)) {
            firstExpiredIdx = idx;
        }
        if (e.LastTouchedFrame < oldestFrame) {
            oldestFrame = e.LastTouchedFrame;
            oldestIdx = idx;
        }
        const bool manualActive =
            (currentFrame < e.ManualAttackUntilFrame) ||
            (currentFrame < e.ManualHoldUntilFrame) ||
            (e.ManualTargetUniqueId != 0 && (currentFrame - e.LastTouchedFrame) < kEntryStaleAge);
        if (!manualActive && e.LastTouchedFrame < oldestNonManualFrame) {
            oldestNonManualFrame = e.LastTouchedFrame;
            oldestNonManualIdx = idx;
        }
        idx = (idx + 1) & kTableMask;
    }

    // Evict expired slot first, else stalest non-manual slot, else stalest overall (zero heap alloc, bounded O(1))
    const uint32_t evictIdx = (firstExpiredIdx != kInvalidSlot)
        ? firstExpiredIdx
        : ((oldestNonManualIdx != kInvalidSlot) ? oldestNonManualIdx : oldestIdx);
    auto& evicted = g_entries[evictIdx];
    evicted = UnitControlEntry{};
    evicted.UniqueId = uniqueId;
    evicted.LastTouchedFrame = currentFrame;
    return &evicted;
}

void FireControlState::RecordHumanAttack(
    uint32_t uniqueId,
    int32_t currentFrame,
    uint32_t targetUniqueId,
    int32_t extraDelayFrames) noexcept {
    if (auto* e = FindOrInsert(uniqueId, currentFrame)) {
        const int32_t pad = (extraDelayFrames > 0) ? extraDelayFrames : 0;
        const int32_t until = currentFrame + kManualAttackCooldownFrames + pad;
        if (until > e->ManualAttackUntilFrame) {
            e->ManualAttackUntilFrame = until;
        }
        e->ManualHoldUntilFrame = -1;
        e->ManualTargetUniqueId = targetUniqueId;
    }
}

void FireControlState::RecordHumanStop(
    uint32_t uniqueId,
    int32_t currentFrame,
    int32_t extraDelayFrames) noexcept {
    if (auto* e = FindOrInsert(uniqueId, currentFrame)) {
        const int32_t pad = (extraDelayFrames > 0) ? extraDelayFrames : 0;
        const int32_t until = currentFrame + kManualStopCooldownFrames + pad;
        if (until > e->ManualHoldUntilFrame) {
            e->ManualHoldUntilFrame = until;
        }
        e->ManualAttackUntilFrame = -1;
        e->ManualTargetUniqueId = 0;
    }
}

void FireControlState::RecordHumanDeploy(
    uint32_t uniqueId,
    int32_t currentFrame,
    int32_t extraDelayFrames) noexcept {
    if (auto* e = FindOrInsert(uniqueId, currentFrame)) {
        const int32_t pad = (extraDelayFrames > 0) ? extraDelayFrames : 0;
        const int32_t until = currentFrame + kManualDeployCooldownFrames + pad;
        if (until > e->ManualHoldUntilFrame) {
            e->ManualHoldUntilFrame = until;
        }
        // Deploying / undeploying switches stance: clear stale manual attack target lock immediately.
        e->ManualAttackUntilFrame = -1;
        e->ManualTargetUniqueId = 0;
    }
}

void FireControlState::RecordHumanOtherOrder(
    uint32_t uniqueId,
    int32_t currentFrame,
    int32_t extraDelayFrames) noexcept {
    if (auto* e = FindOrInsert(uniqueId, currentFrame)) {
        const int32_t pad = (extraDelayFrames > 0) ? extraDelayFrames : 0;
        const int32_t until = currentFrame + kManualOtherCooldownFrames + pad;
        if (until > e->ManualHoldUntilFrame) {
            e->ManualHoldUntilFrame = until;
        }
        e->ManualAttackUntilFrame = -1;
        e->ManualTargetUniqueId = 0;
    }
}

void FireControlState::ClearManualOverrideOnActiveOrder(uint32_t uniqueId, int32_t currentFrame) noexcept {
    if (auto* e = FindMutable(uniqueId)) {
        e->ManualAttackUntilFrame = -1;
        e->ManualHoldUntilFrame = -1;
        e->ManualTargetUniqueId = 0;
        e->LastTouchedFrame = currentFrame;
    }
}

bool FireControlState::IsUnderManualOverride(uint32_t uniqueId, int32_t currentFrame) noexcept {
    const auto* e = Find(uniqueId);
    if (!e) {
        return false;
    }
    return (currentFrame < e->ManualAttackUntilFrame) || (currentFrame < e->ManualHoldUntilFrame);
}

bool FireControlState::IsManualTargetLocked(
    uint32_t uniqueId,
    uint32_t currentTargetUniqueId,
    int32_t currentFrame) noexcept {
    if (uniqueId == 0 || currentTargetUniqueId == 0) {
        return false;
    }
    auto* e = FindMutable(uniqueId);
    if (!e || e->ManualTargetUniqueId == 0 || e->ManualTargetUniqueId != currentTargetUniqueId) {
        return false;
    }
    e->LastTouchedFrame = currentFrame;
    return true;
}

bool FireControlState::IsInAutoRetargetCooldown(uint32_t uniqueId, int32_t currentFrame) noexcept {
    const auto* e = Find(uniqueId);
    if (!e) {
        return false;
    }
    return currentFrame < e->AutoRetargetUntilFrame;
}

void FireControlState::RecordAutoRetarget(
    uint32_t uniqueId,
    int32_t currentFrame,
    int32_t extraDelayFrames) noexcept {
    if (auto* e = FindOrInsert(uniqueId, currentFrame)) {
        const int32_t pad = (extraDelayFrames > 0) ? extraDelayFrames : 0;
        e->AutoRetargetUntilFrame = currentFrame + kAutoRetargetCooldownFrames + pad;
    }
}

void FireControlState::MaybePruneStaleEntries(int32_t currentFrame) noexcept {
    if (g_activeCount < kPruneLoadThreshold) {
        return;
    }
    if (currentFrame >= g_lastPruneFrame && (currentFrame - g_lastPruneFrame) < kPruneInterval) {
        return;
    }
    g_lastPruneFrame = currentFrame;

    uint32_t expiredCount = 0u;
    for (uint32_t i = 0; i < kTableSize; ++i) {
        if (IsEntryExpired(g_entries[i], currentFrame)) {
            ++expiredCount;
        }
    }
    if (expiredCount == 0u) {
        return;
    }

    // Rehash surviving entries into static scratch buffer (zero heap alloc, unified probe limit 32)
    std::memset(g_scratchEntries, 0, sizeof(g_scratchEntries));
    uint32_t kept = 0u;
    for (uint32_t i = 0; i < kTableSize; ++i) {
        const auto& src = g_entries[i];
        if (src.UniqueId == 0 || IsEntryExpired(src, currentFrame)) {
            continue;
        }
        uint32_t idx = HashUniqueId(src.UniqueId) & kTableMask;
        for (uint32_t probe = 0; probe < kProbeLimit; ++probe) {
            if (g_scratchEntries[idx].UniqueId == 0) {
                g_scratchEntries[idx] = src;
                ++kept;
                break;
            }
            idx = (idx + 1) & kTableMask;
        }
    }
    std::memcpy(g_entries, g_scratchEntries, sizeof(g_entries));
    g_activeCount = kept;
}

SolverRuntimeStats& FireControlState::Stats() noexcept {
    return g_stats;
}

const SolverRuntimeStats& FireControlState::GetStats() noexcept {
    return g_stats;
}

} // namespace sfc
