#pragma once

#include <cstdint>

class TechnoClass;
class TechnoTypeClass;
class WeaponTypeClass;

namespace sfc {

namespace ChannelBits {
constexpr uint8_t None        = 0u;
constexpr uint8_t Direct      = 1u << 0;
constexpr uint8_t Control     = 1u << 1; // 0-dmg debuff / armor-shred / EMP (e.g. CRYO, COYO)
constexpr uint8_t MindControl = 1u << 2;
constexpr uint8_t Temporal    = 1u << 3;
} // namespace ChannelBits

struct UnitProfile {
    const TechnoTypeClass* Type = nullptr;
    TechnoTypeClass* SpawnPayloadType = nullptr; // Non-null for carriers like VCARR -> VENTREX
    WeaponTypeClass* PayloadWeapon = nullptr;    // Peak damage weapon (critical for ChargeGattlings like PROME/TARCHIA)
    int8_t PayloadWeaponIdx = -1;
    uint8_t ChannelMask = ChannelBits::None;

    bool IsChargeGattling = false;     // IsGattling && RateDown >= 100
    bool HasAnyWeapon = false;         // Any range > 0 weapon (for armed/threat classification)
    bool HasDirectDamage = false;      // Has at least one positive non-suicide direct weapon (or Spawns)
    bool IsSuicideUnit = false;        // Any weapon with Suicide=yes
    bool OptOutAuto = false;           // Do not auto-control in Direct channel (harvester/healer/suicide/unarmed)
    bool IsSelfRootOnFire = false;     // Reserved for V3 kiting exemption (e.g. ROADR)
    bool IsTurretlessSlowTurn = false; // !Turret && ROT > 0 && ROT <= 4 (e.g. EMPR ROT=3)
    bool HasEmpEffect = false;         // Primary/Secondary/Airburst/Shrapnel chain inflicts EMP
    bool HasControlDebuff = false;     // Inflicts strong AttachEffect debuff or DisableWeapons

    int32_t TurnRateROT = 8;
    int32_t MaxEmpDuration = 0;
    int32_t EmpChainJumps = 0;
    int32_t MinRangeLeptons = 0;
    int32_t MaxRangeLeptons = 0;
    float PeakShotDamage = 0.0f;       // Peak single-volley base damage * burst
    float StaticThreatDPS = 0.0f;      // Estimated effective threat DPS (with AOE / EMP / armor adjustments)
};

struct BurstTimingInfo {
    int32_t Burst = 1;
    int32_t InterShotDelaySum = 0; // Sum of inter-shot delays for shots 0..Burst-2
    int32_t MaxInterShotDelay = 0; // Maximum single gap between consecutive shots in one burst
    bool IsSpacedBurst = false;    // Burst > 1 && MaxInterShotDelay >= 15 (e.g. REAPL 60f, TARCHIA 50f)
};

// Lazy per-TechnoTypeClass* profile cache (zero heap allocation).
// ALWAYS queried by live pUnit->GetTechnoType() (never by UniqueID!) so Convert.Deploy
// stance switches (e.g. CHRTNK <-> CHRTNK2) immediately resolve the new form's weapons.
class UnitProfileCache {
public:
    static constexpr uint32_t kCapacity = 2048u; // Power of two
    static constexpr uint32_t kMask     = kCapacity - 1u;

    static void Reset() noexcept;

    // Returns cached profile for pType (builds lazily on first encounter).
    static const UnitProfile& GetOrBuild(TechnoClass* pUnit, TechnoTypeClass* pType) noexcept;

    // Reads native UnitTypeClass::BurstDelay0..3 (or YR default 4f mean when -1) to compute true burst cycle.
    static BurstTimingInfo ComputeBurstTiming(TechnoTypeClass* pType, const WeaponTypeClass* pWpn) noexcept;

    static uint32_t GetEntryCount() noexcept;
};

} // namespace sfc
