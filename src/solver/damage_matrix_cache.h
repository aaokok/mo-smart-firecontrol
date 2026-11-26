#pragma once

#include <cstdint>

class WarheadTypeClass;

namespace sfc {

struct CachedVerses {
    float Verses = 0.0f;
    bool PassiveAcquire = false;
    bool ForceFire = false;
    bool Retaliate = false;
    bool Valid = false;
};

struct DamageCacheStats {
    uint64_t Hits = 0;
    uint64_t Misses = 0;
    uint32_t Entries = 0;
};

// Fixed 192 KB L2-resident open-addressing cache (16,384 * 12 bytes, zero heap allocation).
// Maps (WarheadTypeClass*, ArmorIdx) -> (Verses, PassiveAcquire/ForceFire/Retaliate flags).
class DamageMatrixCache {
public:
    static constexpr uint32_t kCapacity = 16384u; // Power of two
    static constexpr uint32_t kMask     = kCapacity - 1u;

    static void Reset() noexcept;

    // Fast path lookup; on miss, queries AresInterop::QueryVerses and caches the result.
    static CachedVerses Query(const WarheadTypeClass* pWH, uint32_t armorIdx) noexcept;

    static const DamageCacheStats& GetStats() noexcept;

private:
    struct Entry {
        uint32_t WhPtr;     // 32-bit x86 WarheadTypeClass* address (0 = empty)
        uint16_t ArmorIdx;  // 0..65535 (MO 3.3.6 has 249 armor entries)
        uint8_t  Flags;     // Bit0=PA, Bit1=FF, Bit2=Ret, Bit7=Valid
        uint8_t  Pad;
        float    Verses;
    };
    static_assert(sizeof(Entry) == 12, "DamageMatrixCache::Entry must be 12 bytes (192 KB total)");

    static constexpr uint8_t kFlagPassiveAcquire = 1u << 0;
    static constexpr uint8_t kFlagForceFire      = 1u << 1;
    static constexpr uint8_t kFlagRetaliate      = 1u << 2;
    static constexpr uint8_t kFlagValid          = 1u << 7;
};

} // namespace sfc
