#pragma once

#include <cstdint>

class TechnoClass;
class TechnoTypeClass;
class WarheadTypeClass;
class WeaponTypeClass;

namespace sfc {

constexpr float kDedicatedControlMaxDmg = 15.0f;

namespace ChannelBits {
constexpr uint8_t None        = 0u;
constexpr uint8_t Direct      = 1u << 0;
constexpr uint8_t Control     = 1u << 1; // 0-dmg / low-dmg debuff, armor-shred, disarm, EMP (CRYO, COYO, COON, RACC, SUPR, SYNC)
constexpr uint8_t MindControl = 1u << 2; // YURI, YURIPR, YURIX, MIND, YAPSYT
constexpr uint8_t Temporal    = 1u << 3; // CLEG, CHRTNK, SIREN
} // namespace ChannelBits

namespace ControlBits {
constexpr uint8_t None          = 0u;
constexpr uint8_t Emp           = 1u << 0;
constexpr uint8_t ArmorShred    = 1u << 1;
constexpr uint8_t FirepowerDown = 1u << 2; // Negative / heavily reduced firepower or DisableWeapons
constexpr uint8_t SpeedDown     = 1u << 3;
constexpr uint8_t MindControl   = 1u << 4;
constexpr uint8_t Chaos         = 1u << 5;
} // namespace ControlBits

struct WeaponPayloadInfo {
    WeaponTypeClass* EvalWeapon = nullptr; // Usually pWpn; promoted to AirburstWeapon when carrier Damage <= 15 & sub-weapon deals real combat damage
    int32_t ThreatMult = 1; // static threat classification only, never a targeting budget
    uint8_t ControlMask = ControlBits::None;
    bool IsPromotedAirburst = false;
};

struct UnitProfile {
    const TechnoTypeClass* Type = nullptr;
    TechnoTypeClass* SpawnPayloadType = nullptr; // Non-null for carriers like VCARR -> VENTREX
    WeaponTypeClass* PayloadWeapon = nullptr;    // Peak ground/primary damage weapon (critical for ChargeGattlings like PROME/TARCHIA)
    WeaponTypeClass* PayloadAAWeapon = nullptr;  // Peak AA weapon across odd Gattling stages
    WeaponTypeClass* ControlWeapon = nullptr;    // Primary control / debuff weapon (for 0-dmg or micro-dmg controllers)
    int8_t PayloadWeaponIdx = -1;
    int8_t PayloadAAWeaponIdx = -1;
    int8_t ControlWeaponIdx = -1;
    uint8_t ChannelMask = ChannelBits::None;
    uint8_t ControlEffectMask = ControlBits::None;
    uint8_t SlotControlMask[2]{};      // Per-slot ControlBits for Primary(0) / Secondary(1) (e.g. COON Emp vs FirepowerDown)
    uint8_t SlotChannel[2]{};          // Per-slot ChannelBits for Primary(0) / Secondary(1) (e.g. SEITAAD/CBRIS Control + Direct)

    bool IsChargeGattling = false;     // IsGattling && RateDown >= 100
    bool IsGunner = false;             // Dynamic multi-slot IFV/AMC/TENGU (slot 0 static only; live CurrentWeaponNumber in Step 2)
    bool IsOpenTopped = false;         // Transport / InitialPayload vehicle with firing passengers
    bool HasAnyWeapon = false;         // Any range > 0 weapon (for armed/threat classification)
    bool HasDirectDamage = false;      // Has at least one positive non-suicide non-MC/Temporal direct weapon (or Spawns)
    bool HasMindControl = false;       // Primary/active weapon is Warhead->MindControl
    bool HasTemporal = false;          // Primary/active weapon is Warhead->Temporal
    bool PreferControlChannel = false; // Dedicated 0-dmg or low-dmg (<= 15) control/debuff unit (CRYO/COYO/SUPR/SYNC)
    bool IsSuicideUnit = false;        // Any weapon with Suicide=yes (excluding Gunner higher passenger slots)
    bool OptOutAuto = false;           // Do not auto-control (harvester/healer/suicide/unarmed non-OpenTopped)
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

// Strictly static per-TechnoTypeClass* profile cache (zero heap allocation, instance-isolated).
// ALWAYS queried by live pUnit->GetTechnoType() (never by UniqueID!) so Convert.Deploy
// stance switches (e.g. CHRTNK <-> CHRTNK2) immediately resolve the new form's weapons.
class UnitProfileCache {
public:
    static constexpr uint32_t kCapacity = 2048u; // Power of two
    static constexpr uint32_t kMask     = kCapacity - 1u;

    static void Reset() noexcept;

    // Returns cached static profile for pType (builds lazily on first encounter; NEVER depends on instance state).
    static const UnitProfile& GetOrBuild(TechnoTypeClass* pType) noexcept;

    // Reads native UnitTypeClass::BurstDelay0..3 (or YR default 4f mean when -1) to compute true burst cycle.
    static BurstTimingInfo ComputeBurstTiming(TechnoTypeClass* pType, const WeaponTypeClass* pWpn) noexcept;

    // Pure read-only inspection of a weapon + Airburst/Shrapnel chain (depth <= 4) returning its ControlBits mask.
    static uint8_t ComputeWeaponControlMask(const WeaponTypeClass* pWpn) noexcept;

    // Single source of truth for carrier->AirburstWeapon payload promotion (e.g. SEITAAD SeitaadMissile -> SeitaadMissileFrag,
    // BANE_N GodsbaneMissile -> GodsbaneFrag) and control-bit extraction.
    static WeaponPayloadInfo ResolveWeaponPayload(const WeaponTypeClass* pWpn) noexcept;

    // Pure per-weapon channel classification (MindControl / Temporal / Control / Direct / None).
    static uint8_t ClassifyWeaponChannel(const WeaponTypeClass* pWpn, const WeaponPayloadInfo& payload) noexcept;

    // Returns true for placeholder warheads (DummyWH / Special / None) used on 0-damage fake primaries (e.g. COYO).
    static bool IsDummyWarhead(const WarheadTypeClass* pWH) noexcept;

    static uint32_t GetEntryCount() noexcept;
};

} // namespace sfc
