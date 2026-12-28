#include "solver/damage_matrix_cache.h"

#include "bridge/ares_interop.h"

#include <cstring>

namespace sfc {
namespace {

struct CacheStorage {
    uint32_t WhPtr;
    uint16_t ArmorIdx;
    uint8_t  Flags;
    uint8_t  Pad;
    double   Verses;
};
static_assert(sizeof(CacheStorage) == 16, "CacheStorage must be 16 bytes");

alignas(64) CacheStorage g_table[DamageMatrixCache::kCapacity]{};
DamageCacheStats g_stats{};

inline uint32_t HashKey(uint32_t whPtr, uint16_t armorIdx) noexcept {
    // Mix 32-bit pointer (often 16/32-byte aligned) with armor index using Knuth/Murmur finalizer
    uint32_t h = (whPtr >> 4) ^ (static_cast<uint32_t>(armorIdx) * 0x9E3779B1u);
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    return h & DamageMatrixCache::kMask;
}

} // namespace

void DamageMatrixCache::Reset() noexcept {
    std::memset(g_table, 0, sizeof(g_table));
    g_stats = DamageCacheStats{};
}

CachedVerses DamageMatrixCache::Query(const WarheadTypeClass* pWH, uint32_t armorIdx) noexcept {
    CachedVerses result{};
    if (!pWH || armorIdx > 0xFFFFu) {
        return result;
    }

    const uint32_t whPtr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pWH));
    const uint16_t arm16 = static_cast<uint16_t>(armorIdx);
    const uint32_t start = HashKey(whPtr, arm16);

    // Bounded linear probe (max 16 probes keeps worst-case lookup < 30 ns)
    uint32_t emptySlot = kCapacity;
    for (uint32_t probe = 0; probe < 16u; ++probe) {
        const uint32_t idx = (start + probe) & kMask;
        const CacheStorage& e = g_table[idx];
        if (e.WhPtr == whPtr && e.ArmorIdx == arm16) {
            ++g_stats.Hits;
            result.Verses         = e.Verses;
            result.Fallback       = (e.Flags & kFlagFallback) != 0;
            result.PassiveAcquire = (e.Flags & kFlagPassiveAcquire) != 0;
            result.ForceFire      = (e.Flags & kFlagForceFire) != 0;
            result.Retaliate      = (e.Flags & kFlagRetaliate) != 0;
            result.Valid          = (e.Flags & kFlagValid) != 0;
            return result;
        }
        if (e.WhPtr == 0u) {
            emptySlot = idx;
            break;
        }
    }

    ++g_stats.Misses;

    AresVersesData vd{};
    const bool ok = AresInterop::QueryVerses(pWH, armorIdx, vd, &result.Fallback);

    uint8_t flags = 0u;
    double verses = 0.0;
    if (ok) {
        verses = vd.Verses;
        if (result.Fallback) flags |= kFlagFallback;
        flags |= kFlagValid;
        if (vd.PassiveAcquire) flags |= kFlagPassiveAcquire;
        if (vd.ForceFire)      flags |= kFlagForceFire;
        if (vd.Retaliate)      flags |= kFlagRetaliate;
    }

    // Store in empty slot, or evict start slot on rare high-probe collision
    const uint32_t dstIdx = (emptySlot < kCapacity) ? emptySlot : start;
    if (g_table[dstIdx].WhPtr == 0u) {
        ++g_stats.Entries;
    }
    g_table[dstIdx].WhPtr    = whPtr;
    g_table[dstIdx].ArmorIdx = arm16;
    g_table[dstIdx].Flags    = flags;
    g_table[dstIdx].Pad      = 0u;
    g_table[dstIdx].Verses   = verses;

    result.Verses         = verses;
    result.PassiveAcquire = (flags & kFlagPassiveAcquire) != 0;
    result.ForceFire      = (flags & kFlagForceFire) != 0;
    result.Retaliate      = (flags & kFlagRetaliate) != 0;
    result.Valid          = (flags & kFlagValid) != 0;
    return result;
}

const DamageCacheStats& DamageMatrixCache::GetStats() noexcept {
    return g_stats;
}

} // namespace sfc
