#pragma once

#include <cstdint>

class WarheadTypeClass;

namespace sfc::sim {

// Compact synthetic armor archetype IDs (used by Level 1 unit tests & synthetic fallback)
enum ArmorId : uint32_t {
    kArmorInfantry  = 1,
    kArmorLight     = 2,
    kArmorHeavy     = 3,
    kArmorBuilding  = 4,
    kArmorGarrison  = 5,
    kArmorCount     = 8
};

// Compact synthetic warhead IDs (used by Level 1 unit tests & synthetic fallback)
enum WarheadId : uint32_t {
    kWhNone         = 0,
    kWhSA           = 1,
    kWhShock        = 2,
    kWhAP           = 3,
    kWhHeavyAP      = 4,
    kWhArtilleryHE  = 5,
    kWhRiotGun      = 6,
    kWhRiotGrenade  = 7,
    kWhCryoShred    = 8,
    kWhMindControl  = 9,
    kWhTemporal     = 10,
    kWhSuicideBomb  = 11,
    kWhCount        = 16
};

constexpr uint32_t kOfflineMaxWarheads = 1024u; // MO 3.3.6 has ~734 warheads
constexpr uint32_t kOfflineMaxArmors   = 256u;  // MO 3.3.6 has 249 armor types

inline WarheadTypeClass* MakeWarheadHandle(uint32_t whId) noexcept {
    if (whId == 0u) {
        return nullptr;
    }
    // Shift by 4 so DamageMatrixCache::HashKey (whPtr >> 4) receives distinct sequential IDs
    return reinterpret_cast<WarheadTypeClass*>(static_cast<uintptr_t>(whId << 4));
}

inline uint32_t ExtractWarheadId(const WarheadTypeClass* pWH) noexcept {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pWH) >> 4);
}

void ResetOfflineVersesTable() noexcept;
void InitDefaultMoVersesTable() noexcept;
void SetOfflineVerses(
    uint32_t whId,
    uint32_t armorIdx,
    double verses,
    bool passiveAcquire = true,
    bool forceFire = true,
    bool retaliate = true) noexcept;

} // namespace sfc::sim
