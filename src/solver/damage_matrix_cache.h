#pragma once

#include <cstdint>

class WarheadTypeClass;

namespace sfc {

struct CachedVerses {
    double Verses = 0.0;
    bool Fallback = false;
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

// Fixed 256 KB open-addressing cache (16,384 * 16 bytes, zero heap allocation).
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
    static constexpr uint8_t kFlagFallback       = 1u << 3;
    static constexpr uint8_t kFlagPassiveAcquire = 1u << 0;
    static constexpr uint8_t kFlagForceFire      = 1u << 1;
    static constexpr uint8_t kFlagRetaliate      = 1u << 2;
    static constexpr uint8_t kFlagValid          = 1u << 7;
};

} // namespace sfc
