#pragma once

#include "control/fire_control_state.h"

#include <cstdint>

namespace sfc::b3 {

// Pure wire-format codec and in-flight pending-order tracker for Route B3 Archive(0x1E) packets.
// Zero YRpp / Windows / engine dependencies so production DLL and offline sfc_sim unit tests
// share the exact same encoding, validation, and deduplication logic.

constexpr uint32_t kMagicPrefix          = 0x53460000u; // 'SF' in high 16 bits
constexpr uint8_t  kPingCheckByte        = 0xA5u;
constexpr uint8_t  kRetargetMagicHi      = 0xA0u;
constexpr uint8_t  kRetargetFlagMove     = 0x01u;
constexpr uint8_t  kRetargetFlagSpecial  = 0x02u;
constexpr uint8_t  kRetargetReservedMask = 0x0Cu; // Reserved bits 2..3 must be zero
constexpr uint8_t  kCeaseCheckByte       = 0xA3u;
constexpr uint8_t  kStatusCheckByte      = 0xA4u;

constexpr uint8_t  kMaxCeaseFireReason   = 5u;    // Matches CeaseFireReason::SolverClear
constexpr int      kMaxTrackedHouses     = 24;    // Matches CellClass::SensorsOfHouses[0x18]
constexpr uint32_t kPendingTableSize     = 1024u;
constexpr uint32_t kPendingTableMask     = kPendingTableSize - 1u;
constexpr uint32_t kPendingProbeLimit    = 32u;

// --- Wire Encoding & Decoding ---

inline uint32_t EncodePingPayload2(uint16_t seq) noexcept {
    return kMagicPrefix | static_cast<uint32_t>(seq);
}

inline bool DecodePingPayload(uint32_t payload2, uint8_t chkByte, uint16_t& outSeq) noexcept {
    if ((payload2 & 0xFFFF0000u) != kMagicPrefix || chkByte != kPingCheckByte) {
        return false;
    }
    outSeq = static_cast<uint16_t>(payload2 & 0xFFFFu);
    return true;
}

inline uint32_t EncodeModeStatusPayload1(uint8_t protoVersion, FireControlMode mode) noexcept {
    return kMagicPrefix |
        (static_cast<uint32_t>(protoVersion) << 8) |
        static_cast<uint32_t>(mode);
}

inline uint32_t EncodeModeStatusPayload2(uint16_t seq) noexcept {
    return kMagicPrefix | static_cast<uint32_t>(seq);
}

inline bool DecodeModeStatusPayload(
    uint32_t payload1,
    uint32_t payload2,
    uint8_t chkByte,
    uint8_t& outProtoVer,
    uint8_t& outRawMode) noexcept {
    if ((payload1 & 0xFFFF0000u) != kMagicPrefix ||
        (payload2 & 0xFFFF0000u) != kMagicPrefix ||
        chkByte != kStatusCheckByte) {
        return false;
    }
    outProtoVer = static_cast<uint8_t>((payload1 >> 8) & 0xFFu);
    outRawMode = static_cast<uint8_t>(payload1 & 0xFFu);
    return true;
}

inline uint8_t EncodeRetargetFlags(bool isMoving, bool isSpecialChannel) noexcept {
    uint8_t flags = kRetargetMagicHi;
    if (isMoving) flags |= kRetargetFlagMove;
    if (isSpecialChannel) flags |= kRetargetFlagSpecial;
    return flags;
}

inline bool IsValidRetargetFlags(uint8_t flags) noexcept {
    return (flags & 0xF0u) == kRetargetMagicHi && (flags & kRetargetReservedMask) == 0u;
}

inline uint32_t EncodeCeaseFirePayload2(uint8_t reason, uint16_t seq12) noexcept {
    const uint32_t reasonBits = (static_cast<uint32_t>(reason) & 0x0Fu) << 12;
    return kMagicPrefix | reasonBits | static_cast<uint32_t>(seq12 & 0x0FFFu);
}

enum class CeaseDecodeStatus : uint8_t {
    Ok = 0,
    BadMagic = 1,
    BadReason = 2
};

inline CeaseDecodeStatus DecodeCeaseFirePayload(
    uint32_t payload2,
    uint8_t chkByte,
    uint8_t& outRawReason) noexcept {
    if ((payload2 & 0xFFFF0000u) != kMagicPrefix || chkByte != kCeaseCheckByte) {
        return CeaseDecodeStatus::BadMagic;
    }
    const uint32_t rawReason = (payload2 >> 12) & 0x0Fu;
    if (rawReason > static_cast<uint32_t>(kMaxCeaseFireReason)) {
        outRawReason = static_cast<uint8_t>(rawReason);
        return CeaseDecodeStatus::BadReason;
    }
    outRawReason = static_cast<uint8_t>(rawReason);
    return CeaseDecodeStatus::Ok;
}

// --- In-Flight Pending Order Table ---

enum class PendingKind : uint8_t {
    None      = 0,
    Retarget  = 1,
    CeaseFire = 2
};

struct PendingOrderEntry {
    uint32_t    UnitUid     = 0;
    uint32_t    TargetUid   = 0;
    int32_t     SentFrame   = -999;
    int32_t     ExpireFrame = -999;
    PendingKind Kind        = PendingKind::None;
    uint8_t     Reason      = 0;
};

struct PendingOrderTable {
    PendingOrderEntry Entries[kPendingTableSize]{};

    static uint32_t HashUid(uint32_t uid) noexcept {
        return (uid * 2654435761u) >> 22;
    }

    void Reset() noexcept {
        for (auto& e : Entries) {
            e = PendingOrderEntry{};
        }
    }

    PendingOrderEntry* FindMutable(uint32_t unitUid) noexcept {
        if (unitUid == 0u) return nullptr;
        uint32_t idx = HashUid(unitUid) & kPendingTableMask;
        for (uint32_t probe = 0; probe < kPendingProbeLimit; ++probe) {
            auto& e = Entries[idx];
            if (e.UnitUid == unitUid) return &e;
            if (e.UnitUid == 0u) return nullptr;
            idx = (idx + 1u) & kPendingTableMask;
        }
        return nullptr;
    }

    const PendingOrderEntry* Find(uint32_t unitUid) const noexcept {
        if (unitUid == 0u) return nullptr;
        uint32_t idx = HashUid(unitUid) & kPendingTableMask;
        for (uint32_t probe = 0; probe < kPendingProbeLimit; ++probe) {
            const auto& e = Entries[idx];
            if (e.UnitUid == unitUid) return &e;
            if (e.UnitUid == 0u) return nullptr;
            idx = (idx + 1u) & kPendingTableMask;
        }
        return nullptr;
    }

    PendingOrderEntry* FindOrInsert(uint32_t unitUid, int32_t currentFrame) noexcept {
        if (unitUid == 0u) return nullptr;
        uint32_t idx = HashUid(unitUid) & kPendingTableMask;
        constexpr uint32_t kInvalid = ~0u;
        uint32_t firstFreeOrExpired = kInvalid;
        uint32_t oldestIdx = idx;
        int32_t oldestFrame = 0x7FFFFFFF;

        for (uint32_t probe = 0; probe < kPendingProbeLimit; ++probe) {
            auto& e = Entries[idx];
            if (e.UnitUid == unitUid) return &e;
            if (e.UnitUid == 0u) {
                const uint32_t targetIdx = (firstFreeOrExpired != kInvalid) ? firstFreeOrExpired : idx;
                auto& slot = Entries[targetIdx];
                slot = PendingOrderEntry{};
                slot.UnitUid = unitUid;
                return &slot;
            }
            if (firstFreeOrExpired == kInvalid &&
                (e.Kind == PendingKind::None || currentFrame >= e.ExpireFrame)) {
                firstFreeOrExpired = idx;
            }
            if (e.SentFrame < oldestFrame) {
                oldestFrame = e.SentFrame;
                oldestIdx = idx;
            }
            idx = (idx + 1u) & kPendingTableMask;
        }

        const uint32_t evictIdx = (firstFreeOrExpired != kInvalid) ? firstFreeOrExpired : oldestIdx;
        auto& slot = Entries[evictIdx];
        slot = PendingOrderEntry{};
        slot.UnitUid = unitUid;
        return &slot;
    }

    void RecordRetarget(uint32_t unitUid, uint32_t targetUid, int32_t frame, int32_t ttl) noexcept {
        if (auto* pe = FindOrInsert(unitUid, frame)) {
            pe->Kind = PendingKind::Retarget;
            pe->TargetUid = targetUid;
            pe->SentFrame = frame;
            pe->ExpireFrame = frame + ttl;
            pe->Reason = 0;
        }
    }

    void RecordCeaseFire(uint32_t unitUid, uint8_t reason, int32_t frame, int32_t ttl) noexcept {
        if (auto* pe = FindOrInsert(unitUid, frame)) {
            pe->Kind = PendingKind::CeaseFire;
            pe->TargetUid = 0;
            pe->SentFrame = frame;
            pe->ExpireFrame = frame + ttl;
            pe->Reason = reason;
        }
    }

    void ConsumeRetarget(uint32_t unitUid, uint32_t targetUid) noexcept {
        if (auto* pe = FindMutable(unitUid)) {
            if (pe->Kind == PendingKind::Retarget && pe->TargetUid == targetUid) {
                pe->Kind = PendingKind::None;
                pe->TargetUid = 0;
            }
        }
    }

    void ConsumeCeaseFire(uint32_t unitUid) noexcept {
        if (auto* pe = FindMutable(unitUid)) {
            if (pe->Kind == PendingKind::CeaseFire) {
                pe->Kind = PendingKind::None;
                pe->TargetUid = 0;
            }
        }
    }

    uint32_t GetPendingRetargetTarget(uint32_t unitUid, int32_t currentFrame) const noexcept {
        const auto* pe = Find(unitUid);
        if (!pe || pe->Kind != PendingKind::Retarget || currentFrame >= pe->ExpireFrame) {
            return 0u;
        }
        return pe->TargetUid;
    }

    void ClearUnit(uint32_t unitUid) noexcept {
        if (auto* pe = FindMutable(unitUid)) {
            pe->Kind = PendingKind::None;
            pe->TargetUid = 0;
        }
    }
};

} // namespace sfc::b3
