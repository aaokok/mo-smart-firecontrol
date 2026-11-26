#include "control/fire_control_state.h"

#include <cstring>

namespace sfc {
namespace {

FireControlMode g_mode = FireControlMode::SelectedOnly;
UnitControlEntry g_entries[1024]{};
SolverRuntimeStats g_stats{};

inline uint32_t HashUniqueId(uint32_t id) noexcept {
    // Knuth multiplicative hash for 32-bit UniqueID
    return (id * 2654435761u) >> 22;
}

} // namespace

void FireControlState::ResetMatch() noexcept {
    std::memset(g_entries, 0, sizeof(g_entries));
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

const UnitControlEntry* FireControlState::Find(uint32_t uniqueId) noexcept {
    if (uniqueId == 0) {
        return nullptr;
    }
    uint32_t idx = HashUniqueId(uniqueId) & kTableMask;
    for (uint32_t probe = 0; probe < 32; ++probe) {
        const auto& e = g_entries[idx];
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

UnitControlEntry* FireControlState::FindOrInsert(uint32_t uniqueId, int32_t currentFrame) noexcept {
    if (uniqueId == 0) {
        return nullptr;
    }
    uint32_t idx = HashUniqueId(uniqueId) & kTableMask;
    uint32_t oldestIdx = idx;
    int32_t oldestFrame = 0x7FFFFFFF;

    for (uint32_t probe = 0; probe < 32; ++probe) {
        auto& e = g_entries[idx];
        if (e.UniqueId == uniqueId) {
            e.LastTouchedFrame = currentFrame;
            return &e;
        }
        if (e.UniqueId == 0) {
            e = UnitControlEntry{};
            e.UniqueId = uniqueId;
            e.LastTouchedFrame = currentFrame;
            return &e;
        }
        if (e.LastTouchedFrame < oldestFrame) {
            oldestFrame = e.LastTouchedFrame;
            oldestIdx = idx;
        }
        idx = (idx + 1) & kTableMask;
    }

    // Evict stalest entry in probe window (zero heap allocation, bounded O(1))
    auto& evicted = g_entries[oldestIdx];
    evicted = UnitControlEntry{};
    evicted.UniqueId = uniqueId;
    evicted.LastTouchedFrame = currentFrame;
    return &evicted;
}

void FireControlState::RecordHumanAttack(uint32_t uniqueId, int32_t currentFrame) noexcept {
    if (auto* e = FindOrInsert(uniqueId, currentFrame)) {
        const int32_t until = currentFrame + kManualAttackCooldownFrames;
        if (until > e->ManualAttackUntilFrame) {
            e->ManualAttackUntilFrame = until;
        }
    }
}

void FireControlState::RecordHumanStop(uint32_t uniqueId, int32_t currentFrame) noexcept {
    if (auto* e = FindOrInsert(uniqueId, currentFrame)) {
        const int32_t until = currentFrame + kManualStopCooldownFrames;
        if (until > e->ManualHoldUntilFrame) {
            e->ManualHoldUntilFrame = until;
        }
    }
}

void FireControlState::RecordHumanDeploy(uint32_t uniqueId, int32_t currentFrame) noexcept {
    if (auto* e = FindOrInsert(uniqueId, currentFrame)) {
        const int32_t until = currentFrame + kManualDeployCooldownFrames;
        if (until > e->ManualHoldUntilFrame) {
            e->ManualHoldUntilFrame = until;
        }
    }
}

void FireControlState::RecordHumanOtherOrder(uint32_t uniqueId, int32_t currentFrame) noexcept {
    if (auto* e = FindOrInsert(uniqueId, currentFrame)) {
        const int32_t until = currentFrame + kManualOtherCooldownFrames;
        if (until > e->ManualHoldUntilFrame) {
            e->ManualHoldUntilFrame = until;
        }
    }
}

bool FireControlState::IsUnderManualOverride(uint32_t uniqueId, int32_t currentFrame) noexcept {
    const auto* e = Find(uniqueId);
    if (!e) {
        return false;
    }
    return (currentFrame < e->ManualAttackUntilFrame) || (currentFrame < e->ManualHoldUntilFrame);
}

bool FireControlState::IsInAutoRetargetCooldown(uint32_t uniqueId, int32_t currentFrame) noexcept {
    const auto* e = Find(uniqueId);
    if (!e) {
        return false;
    }
    return (currentFrame >= e->LastAutoRetargetFrame) &&
           ((currentFrame - e->LastAutoRetargetFrame) < kAutoRetargetCooldownFrames);
}

void FireControlState::RecordAutoRetarget(uint32_t uniqueId, int32_t currentFrame) noexcept {
    if (auto* e = FindOrInsert(uniqueId, currentFrame)) {
        e->LastAutoRetargetFrame = currentFrame;
    }
}

SolverRuntimeStats& FireControlState::Stats() noexcept {
    return g_stats;
}

const SolverRuntimeStats& FireControlState::GetStats() noexcept {
    return g_stats;
}

} // namespace sfc
