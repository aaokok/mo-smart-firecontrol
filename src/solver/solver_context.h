#pragma once

#include "solver/solver_types.h"
#include "solver/hit_damage.h"
#include "solver/spatial_grid.h"
#include "solver/unit_profile_cache.h"

#ifndef SFC_OFFLINE_SIM
#include <HouseClass.h>
#include <HouseTypeClass.h>
#include <TechnoClass.h>
#endif

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

class TechnoClass;
class TechnoTypeClass;
class WarheadTypeClass;
class WeaponTypeClass;

namespace sfc {

namespace solver_cfg {

constexpr int kMaxEnemies             = SpatialGrid::kMaxItems; // 512
constexpr int kMaxAllies              = SpatialGrid::kMaxItems; // 512
constexpr int kMaxFriends             = 512;
constexpr int kUnarmedBuildingSoftCap = 384; // Reserve last 128 slots for armed defenses & mobile units
constexpr int kPtrMapSize             = 1024;
constexpr int kPtrMapMask             = kPtrMapSize - 1;
constexpr int kLosMemoTableSize       = 512;
constexpr int kLosMemoTableMask       = kLosMemoTableSize - 1;
constexpr int kElevLutSize            = 32;

// Hyperparameters (aligned with docs/01-architecture-and-solver.md §三)
constexpr int     kDefaultRangeMarginLeptons   = 80;
constexpr int     kBuildingQueryPadLeptons     = 640;  // Default 2.5 cells pad (dynamically expanded by ctx.MaxBuildingRangeBonus)
constexpr int     kThreatAoeRadiusLeptons      = 128;  // static threat weighting only
constexpr int     kAoeTopK                     = 5;
constexpr int     kFallbackTopK                = 5;    // Max candidates handed to Step 4 for obstacle LOS fallback
constexpr int     kMaxLosChecksPerCycle        = 32;   // Hard per-cycle budget for heavy cliff/wall/arcing LOS raycasts
constexpr int     kMaxLazyLosChecksPerCycle    = 12;   // Reserve at least 20 heavy LOS checks for Step 4 dispatch
constexpr int     kMaxEngineProbesPerCycle     = 64;   // Step 4 EngineOps queries (including lazy LOS, slot and special gates)
constexpr int32_t kLosMemoTtlFrames            = 75;   // ~2.5s cross-cycle LOS block memory per shooter (2 slots)
constexpr int32_t kLosMemoMoveToleranceLeptons = 192;  // 0.75 cells movement invalidates cached cliff/wall block
constexpr int32_t kLevelLeptonHeight           = 104;  // YR LEVEL_LEPTON_H
constexpr int32_t kRescueRadiusLeptons         = 3584; // 14 cells mind-control master rescue proximity
constexpr double  kInvulnArmorThreshold        = 5.0;
constexpr double  kTier0MinRealHpRatio         = 0.85; // Conservative floor for suicide Tier 0 threats (e.g. DTRUCK)
constexpr double  kSafetyTier0                 = 1.60; // Suicide Tier 0 saturation safety multiplier
constexpr double  kSafetyTier0Master           = 1.20; // Non-suicide Tier 0 (e.g. hostage master) safety multiplier
constexpr double  kTier0MasterInflightTrust    = 0.85; // In-flight damage trust for non-suicide Tier 0 targets
constexpr double  kSafetyTier1                 = 1.07; // Calibrated on real MO 3.3.6 249-armor rules (down from 1.12)
constexpr double  kSafetyTier2                 = 1.00;
constexpr double  kFinishKillBonus             = 0.12; // Mild +12% preference for single-volley lethal finishing shots
constexpr double  kHysteresisTier1             = 1.25;
constexpr double  kHysteresisTier2             = 1.40;
constexpr double  kSlowTurnPreFireHysteresis   = 1.80;
constexpr double  kBuildingDiscount            = 0.35;
constexpr double  kArmedHostageMult            = 0.06;
constexpr double  kUnarmedHostageMult          = 0.025;
constexpr double  kMindPendingDirectMult       = 0.30; // Soft discount for Direct shooters vs non-Tier0 targets claimed by Channel M
constexpr double  kOverkillExponent            = 0.75;
constexpr double  kHighValueTargetThreshold    = 15.0;
constexpr double  kFriendlyFirePenaltyScale    = 1.35;
constexpr double  kAoeSplashDeductFactor       = 0.85;
constexpr double  kAoeSevereFfCeaseThreshold   = -0.50;
constexpr double  kEmpBonusDirectMult          = 1.15; // Mild bonus for high-dmg EMP units (TTNK/VOLKOV) vs un-EMP'd threats
constexpr double  kPi                          = 3.14159265358979323846;

// Channel M (MindControl) tactical parameters (user-approved Option B for MIND, vanilla-locked for fixed-slot MC)
constexpr int     kMindSafeDefaultNodes        = 3;    // Fallback if Rules->OverloadCount unavailable
constexpr float   kMindOverloadMinHpRatio      = 0.70f;
constexpr float   kMindCeaseFireHpRatio        = 0.50f;
constexpr double  kMindOverloadMinTargetCost   = 1500.0;

} // namespace solver_cfg

// Per-cycle scalar cache of RulesClass range/elevation/radiation constants (read once in Step 0, zero calls in Step 3)
struct RulesRangeParams {
    int32_t MaxDamage = 1000;
    bool LegacyForecast = false; // replays captured before v4
    int32_t ElevationIncrement = 1;
    double  ElevationIncrementBonus = 0.0;
    double  ElevationBonusCap = 0.0;
    int32_t MaxElevBonusLeptons = 0;
    int32_t ElevBonusDirect[solver_cfg::kElevLutSize]{};
    int32_t ElevBonusArcing[solver_cfg::kElevLutSize]{};
    int32_t BunkerRangeBonusLeptons = 512;
    int32_t OpenToppedRangeBonusLeptons = 0;
    float   OpenToppedDamageMult = 1.0f;
    int32_t OverloadSafeCount = solver_cfg::kMindSafeDefaultNodes;
    int32_t BallisticScatterLeptons = 256; // RulesClass::BallisticScatter (default 1.0 cell = 256 leptons)
    WarheadTypeClass* RadSiteWarhead = nullptr;
    double  RadLevelFactor = 0.2;
};

// Pure-math expected hit/damage fraction for BulletTypeClass::Inaccurate projectiles (e.g. MAMM MTStrike,
// Buratino, CruiserCannon, Howitzer, FlakScatter). Mirrors YR combat.cpp:129-290 + Ares BallisticScatter
// using 5-point midpoint quadrature over uniform scatter radius [rMin, rMax]. Bounded in [0.15, 0.85]
// so inaccurate weapons never trigger phantom AlreadyLethal on 1x1 defenses/tanks while still avoiding
// heavy overkill on large multi-cell buildings or wide-AOE warheads.
inline double ComputeInaccurateHitFactor(
    int32_t spreadLeptons,
    float percentAtMax,
    int32_t bldgRangeBonusLeptons,
    bool isBuilding,
    bool flakScatter,
    int32_t ballisticScatterLeptons) noexcept {
    const double ballScat = (ballisticScatterLeptons > 32) ? static_cast<double>(ballisticScatterLeptons) : 256.0;
    const double rMin = flakScatter ? 0.0 : (0.5 * ballScat);
    const double rMax = ballScat;
    const double spread = (spreadLeptons > 0) ? static_cast<double>(spreadLeptons) : 0.0;
    const double pMax = (percentAtMax < 0.0f) ? 0.0 : ((percentAtMax > 1.0f) ? 1.0 : static_cast<double>(percentAtMax));
    const double bldgHalf = (isBuilding && bldgRangeBonusLeptons > 0) ? static_cast<double>(bldgRangeBonusLeptons) : 0.0;
    const double innerCenter = (isBuilding && bldgHalf > 128.0) ? (bldgHalf - 128.0) : 0.0;
    const double directR = isBuilding ? (bldgHalf * 1.06) : 0.0;
    const double maxHitR = (directR > (innerCenter + spread)) ? directR : (innerCenter + spread);

    if (maxHitR <= rMin + 1.0) {
        return 0.15;
    }

    constexpr int kSamples = 5;
    const double dr = (rMax - rMin) / static_cast<double>(kSamples);
    double acc = 0.0;
    for (int i = 0; i < kSamples; ++i) {
        const double r = rMin + (static_cast<double>(i) + 0.5) * dr;
        if (isBuilding && r <= directR) {
            if (r <= bldgHalf) {
                acc += 1.0;
            } else {
                // Exact circle-in-square fraction for half-size s < r < s*sqrt(2): 1 - (4/pi)*acos(s/r)
                const double ratio = (bldgHalf < r) ? (bldgHalf / r) : 1.0;
                double inSq = 1.0 - (4.0 / solver_cfg::kPi) * std::acos(ratio);
                if (inSq < 0.0) inSq = 0.0;
                const double outD = (r > innerCenter) ? (r - innerCenter) : 0.0;
                const double outDmg = (spread > 0.0 && outD <= spread)
                    ? (1.0 - (1.0 - pMax) * (outD / spread))
                    : 0.0;
                acc += inSq + (1.0 - inSq) * outDmg;
            }
        } else {
            const double d = (r > innerCenter) ? (r - innerCenter) : 0.0;
            if (spread > 0.0 && d <= spread) {
                acc += 1.0 - (1.0 - pMax) * (d / spread);
            }
        }
    }
    const double avg = acc / static_cast<double>(kSamples);
    if (avg < 0.15) return 0.15;
    if (avg > 0.85) return 0.85;
    return avg;
}

struct LosMemoSlot {
    uint32_t TargetUid = 0;
    int32_t  TargetX = 0;
    int32_t  TargetY = 0;
    int32_t  UntilFrame = -1;
};

struct LosMemoEntry {
    uint32_t    ShooterUid = 0;
    int32_t     ShooterX = 0;
    int32_t     ShooterY = 0;
    int32_t     LastTouchedFrame = -999;
    uint8_t     NextSlot = 0;
    LosMemoSlot Slots[2]{};
};

struct PtrMapEntry {
    const TechnoClass* Ptr;
    int16_t Index;
};

struct UidMapEntry {
    uint32_t Uid;
    uint32_t Gen;
    int16_t  Index;
};

struct SplitCountCacheEntry {
    uint64_t Key = 0;
    uint32_t Gen = 0;
    int16_t  Count = -1;
};

struct TargetCand {
    int16_t EnemyIdx = -1;
    int8_t  WeaponIdx = 0;
    double  Score = -1.0;
    double  ShotDmg = 0.0;
};

struct TargetChoiceResult {
    TargetCand Cands[solver_cfg::kFallbackTopK]{};
    int CandCount = 0;

    double CurScore = -1.0;
    double CurShotDmg = 0.0;
    int8_t CurWpnIdx = 0;
    uint16_t LosMemoSkips = 0;
    bool CurTargetInvalid = true;
    bool MustClearCurrent = false; // Unified safety veto (severe AOE FF / MIND overload) decoupled from CandCount & budget
};

struct EnemySnap {
    hit::Target Defense{};
    bool IsAircraft = false; // AircraftClass only; excludes airborne infantry
    TechnoClass* Ptr = nullptr;
    TechnoTypeClass* Type = nullptr;
    CoordStruct Coord{};
    uint32_t UniqueId = 0;
    uint32_t ArmorIdx = 0;

    double EffectiveArmorMult = 1.0;
    double RealRawHp = 1.0;
    double IncomingRawDmg = 0.0;
    double EstRawHp = 1.0;
    double AllocHp = 1.0;
    double TargetValue = 10.0;
    double LiveThreat = 0.0;
    double BaseCost = 200.0;

    int32_t BuildingRangeBonusLeptons = 0; // ((FoundationHeight(false) + FoundationWidth()) << 6) per techno.cpp:1581
    int32_t WarpRemaining = 0;             // Live TemporalTargetingMe->WarpRemaining or Strength * 10
    float   HealthRatio = 1.0f;            // Health / Strength clamped [0, 1]
    int16_t MasterIdx = -1;                // Enemy index of MindControlledBy master (resolved after Step 0 snapshot)
    int16_t CarrierIdx = -1;               // Enemy index of alive SpawnOwner carrier (resolved after Step 0 snapshot)
    int8_t  CellLevel = 0;                 // Ground cell elevation level (CellClass::GetLevel(), 0 if airborne)

    uint8_t Tier = 1;               // 0 = Critical/KillNow, 1 = Normal, 2 = Suppressed (Hostages/Spawns/Buildings)
    uint8_t ControlStatusMask = 0;  // Existing debuffs on enemy (ControlBits)
    uint8_t PendingControlMask = 0; // Same-cycle claimed debuffs/MC to prevent stacking collisions (ControlBits)

    bool AlreadyLethal = false;
    bool IsInAir = false;
    bool IsOnWater = false;           // !IsInAir && !OnBridge && (LandType == Water || Beach) per techno.cpp:466
    bool IsBuilding = false;
    bool IsHostage = false;
    bool IsHostageMaster = false;
    bool IsArmed = false;
    bool IsSuicide = false;
    bool IsMissileSpawn = false;      // One-shot MissileSpawn rocket (V3/DMISL/CMISL; exempt from free-drone discount)
    bool IsOrganic = false;           // TechnoTypeClass::Organic (mirrors SelectNavalTargeting)
    bool IsUnnatural = false;         // TechnoTypeClass::Unnatural (mirrors SelectNavalTargeting case 3)
    bool IsUnderwater = false;        // TechnoTypeClass::Underwater (mirrors SelectNavalTargeting case 0/1/2)
    bool IsHover = false;             // TechnoTypeClass::SpeedType == SpeedType::Hover (mirrors SelectNavalTargeting case 4)
    bool IsMindControllable = false;  // Pre-filtered scalar CaptureManager::CanCapture conditions
    bool IsWarpable = false;          // pType->Warpable && !IsIronCurtained
    bool IsBeingWarped = false;       // TemporalTargetingMe != nullptr (encourages Channel T focus stacking)
    bool PendingWarp = false;         // Same-cycle claim only. Never part of the sampled world.
};

struct AllySnap {
    hit::Target Defense{};
    bool IsAircraft = false; // AircraftClass only; excludes airborne infantry
    TechnoClass* Ptr = nullptr;
    CoordStruct Coord{};
    uint32_t ArmorIdx = 0;

    double RealRawHp = 1.0;
    double MaxRawHp = 1.0;
    double TargetValue = 10.0;
    bool IsInAir = false;
    bool IsArmedPlayerUnit = false;
};

// Fire_At increments BurstIndex on release, then wraps at the weapon's Burst.
// A non-null retarget does not reset it. Long-spaced bursts retain their one-shot horizon.
inline int RemainingShots(int burst, int index, bool spaced) noexcept {
    if (burst <= 1 || spaced) return 1;
    return index >= 0 && index < burst ? burst - index : 1;
}

// Ares Temporal.HealthFactor interpolates from full strength to current HP.
// An active beam's WarpRemaining is already adjusted and must be used verbatim.
inline int InitialWarp(int full, int hp, double factor, int strength = 0) noexcept {
    return engine_math::WarpStart(full, hp, strength > 0 ? strength : full / 10, factor);
}

struct SplitPattern {
    int Count = 0;
    double Keep = 0.0;
    bool CanAA = false;
    bool Fallback = false;
    bool RetargetSelf = true;
};

// MO naval primaries with LandTargeting=1. Keep pure AA and spawners on their existing paths.
inline bool IsNavalOnly(bool landBlocked, bool naval, bool underwater, NavalTargetingType mode) noexcept {
    return landBlocked && naval && underwater &&
        (mode == NavalTargetingType::Naval_All || mode == NavalTargetingType::Organic_Secondary);
}

struct ResolvedWeapon {
    SplitPattern Split{};
    const TechnoClass* Source = nullptr; // identity only, never dereferenced during scoring
    double TemporalHealthFactor = 0.0;
    int32_t BurstIndex = 0;
    hit::Warhead Impact{};
    uint32_t SourceType = 0;
    int32_t Rounds = 0; // zero for legacy snapshots without per-projectile data
    WeaponTypeClass* EvalWeapon = nullptr;
    WarheadTypeClass* Warhead = nullptr; // Cached EvalWeapon->Warhead (decouples Step 3 from WeaponTypeClass deref)
    int32_t MinRange = 0;
    int32_t EffMaxRange = 0;
    int64_t MinRangeSq = 0;
    int64_t EffMaxRangeSq = 0;
    int32_t SplashRadiusLeptons = 0;
    int64_t SplashRadiusSq = 0;
    int32_t RadLevel = 0;
    float PercentAtMax = 1.0f;
    double BaseVolleyDmg = 0.0;
    double EffROF = 30.0;
    int8_t SlotIdx = 0;
    uint8_t ControlMask = 0;         // Per-slot ControlBits (e.g. COON slot 0 Emp vs slot 1 FirepowerDown)
    bool CanAG = true;
    bool WaterOnly = false;
    bool CanAA = false;
    bool OmniFire = false;
    bool AffectsAllies = false;
    bool HasRadiation = false;
    bool IsAoe = false;
    bool IsLocomotor = false;
    bool IsArcing = false;
    bool IsInaccurate = false;       // BulletTypeClass::Inaccurate (random ballistic scatter)
    bool FlakScatter = false;        // BulletTypeClass::FlakScatter (0..1x scatter vs 0.5..1x)
    bool SubjectToElevation = false;
    bool SubjectToObstacles = false; // SubjectToCliffs || SubjectToWalls || IsArcing
    bool IsMindControl = false;
    bool IsTemporal = false;
    bool IsControlOnly = false;      // 0-dmg or dedicated Channel C weapon

    bool CanTarget(const EnemySnap& e) const noexcept {
        return e.IsInAir ? CanAA : (WaterOnly ? e.IsOnWater : CanAG);
    }
};

inline double VolleyRawDamage(const ResolvedWeapon& w, const hit::Target& t,
                              double verses, int maxDamage, double distance = 0, int originHeight = hit::UnknownHeight) noexcept {
    if (w.Rounds <= 0) {
        const double falloff = w.SplashRadiusLeptons > 0
            ? 1.0 - (1.0 - w.PercentAtMax) * (distance / w.SplashRadiusLeptons) : 1.0;
        return w.BaseVolleyDmg * verses * falloff;
    }
    const int shot = hit::Integer(w.BaseVolleyDmg / w.Rounds);
    auto loss = [&](const hit::Target& victim) {
        return hit::Loss(shot, victim, w.Impact, verses, maxDamage,
            static_cast<int>(distance), w.SplashRadiusLeptons, w.PercentAtMax, w.SourceType, originHeight);
    };
    if (w.Rounds > 1 && w.Impact.Ext.IsRelative &&
        w.Impact.Ext.Relative[static_cast<unsigned>(t.Kind)] < 0) {
        auto remaining = t;
        double total = 0;
        for (int i = 0; i < w.Rounds && remaining.HP > 0; ++i) {
            const int amount = loss(remaining);
            if (amount <= 0) break;
            total += amount;
            remaining.HP -= amount;
        }
        return total * t.Scale();
    }
    return double(w.Rounds) * loss(t) * t.Scale();
}

struct FriendSnap {
    TechnoClass* Ptr = nullptr;
    TechnoTypeClass* Type = nullptr;
    CoordStruct Coord{};
    uint32_t UniqueId = 0;
    uint16_t FacingRaw = 0;

    int16_t CurEnemyIdx = -1;
    int16_t RearmLeft = 0;
    int16_t LosBlockedEnemyIdx[2] = { -1, -1 }; // Up to 2 cross-cycle cliff/wall-blocked targets for this shooter
    int32_t MaxQueryRadius = 0;
    int32_t AirRangeBonus = 0;
    int32_t ExtraRangeBonusLeptons = 0; // Bunker / OpenTopped bonus leptons
    int8_t  CellLevel = 0;              // Ground cell elevation level (CellClass::GetLevel(), 0 if airborne)

    double PeakShotDmg = 0.0;
    double EffFirepowerMult = 1.0;

    ResolvedWeapon Weapons[2]{};
    uint8_t WeaponCount = 0;
    uint8_t ActiveChannel = ChannelBits::Direct; // Direct / Control / MindControl / Temporal
    uint8_t NavalTargeting = 0;                  // Cached TechnoTypeClass::NavalTargeting
    uint8_t ProfileControlMask = ControlBits::None; // Copied from UnitProfile to decouple from cache eviction

    // MindControl live state (populated in Step 2 for Channel M)
    int16_t CurControlNodes = 0;
    int16_t MaxControlNodes = 0;
    float   SelfHealthRatio = 1.0f;
    bool    InfiniteMindControl = false;

    bool IsTurretlessSlowTurn = false;  // Copied from UnitProfile to decouple from cache eviction
    bool HasEmpEffect = false;          // Copied from UnitProfile to decouple from cache eviction
    bool DamageSelf = false;            // Cached TechnoTypeClass::DamageSelf (decouples Step 3 AOE FF from TechnoTypeClass)
    bool UsesPassengerWeapon = false;   // OpenTopped hull using passenger proxy weapon (skip hull SelectWeapon slot mismatch)
    bool HasCurrentTarget = false;      // pUnit->Target != nullptr (covers targets outside enemy snapshot)
    bool IsInAir = false;
    bool IsMoving = false;
    bool HasTurret = true;
    bool IsGattling = false;
    bool PreferSecondaryOnGround = false;
    bool IsOverpoweredBuilding = false;
    bool IsReadySoon = true;            // ReadySoon units claim AllocHp; Cooling units pre-aim without slot-stealing
    bool HasAoeWeapon = false;          // At least one nonzero blast radius or split
    bool NeedsObstacleFallback = false; // At least one weapon has SubjectToObstacles == true
    bool HardLocked = false;            // Gattling charge lock or Temporal beam lock
    bool CurTargetInvuln = false;
    bool CurTargetLosBlocked = false;   // Set by Step 2 LOS memo or Step 4 staggered lazy LOS probe
    bool IsInfantryFiring = false;

    inline bool IsEnemyLosMemoBlocked(int eIdx) const noexcept {
        return (eIdx >= 0) && (eIdx == LosBlockedEnemyIdx[0] || eIdx == LosBlockedEnemyIdx[1]);
    }
};

struct AoeCand {
    int16_t EnemyIdx = -1;
    int8_t WeaponIdx = 0;
    double BaseScore = -1.0;
    double ShotDmg = 0.0;
};

// Static-storage per-tick solver workspace (zero heap allocation; NEVER allocate on stack).
struct SolverContext {
    RulesRangeParams RangeParams{};

    EnemySnap   Enemies[solver_cfg::kMaxEnemies]{};
    int         EnemyCount = 0;
    PtrMapEntry EnemyPtrMap[solver_cfg::kPtrMapSize]{};
    UidMapEntry EnemyUidMap[solver_cfg::kPtrMapSize]{};
    uint32_t    EnemyUidMapGen = 0;
    bool        EnemyUidMapBuilt = false;
    bool        HasTier0Enemy = false;
    mutable SplitCountCacheEntry SplitCache[solver_cfg::kMaxEnemies][2]{};
    mutable uint32_t SplitCacheGen = 0;
    mutable int SplitCacheEnemyCount = -1;
    mutable int SplitCacheAllyCount = -1;
    SpatialGrid EnemyGrid{};

    AllySnap    Allies[solver_cfg::kMaxAllies]{};
    int         AllyCount = 0;
    SpatialGrid AllyGrid{};

    FriendSnap  Friends[solver_cfg::kMaxFriends]{};
    int         FriendCount = 0;
    int16_t     FriendOrder[solver_cfg::kMaxFriends]{};

    int32_t     MaxBuildingRangeBonus = 0;
    int32_t     LowestGroundZ = 0x7FFFFFFF;

    TechnoClass* SampleGroundEnemy = nullptr;
    TechnoClass* SampleAirEnemy = nullptr;

    // Cross-cycle cliff/wall LOS block memory (persists across ticks; cleared only on ResetAll / match reset).
    LosMemoEntry LosMemo[solver_cfg::kLosMemoTableSize]{};

    static inline uint32_t HashPtr(const TechnoClass* p) noexcept {
        uint32_t h = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)) >> 4;
        h ^= h >> 16;
        return h & solver_cfg::kPtrMapMask;
    }

    template<uint32_t TableSize>
    static constexpr uint32_t HashUid(uint32_t uid) noexcept {
        static_assert(TableSize > 1 && std::has_single_bit(TableSize));
        return (uid * 2654435761u) >> (32 - std::countr_zero(TableSize));
    }

    static inline bool IsLosMemoSlotValid(const LosMemoSlot& s, int32_t currentFrame) noexcept {
        if (s.TargetUid == 0 || currentFrame >= s.UntilFrame) {
            return false;
        }
        // Protect against save/load frame wrap or rollback
        const int32_t remaining = s.UntilFrame - currentFrame;
        return remaining > 0 && remaining <= (solver_cfg::kLosMemoTtlFrames + 8);
    }

    inline void RecordLosBlocked(
        uint32_t shooterUid,
        const CoordStruct& shooterCoord,
        uint32_t targetUid,
        const CoordStruct& targetCoord,
        int32_t currentFrame) noexcept {
        if (shooterUid == 0 || targetUid == 0) {
            return;
        }
        constexpr uint32_t kProbeSteps = 8u;
        uint32_t idx = HashUid<solver_cfg::kLosMemoTableSize>(shooterUid);
        uint32_t replaceIdx = idx;
        uint32_t firstExpired = solver_cfg::kLosMemoTableSize;
        int32_t oldestFrame = 0x7FFFFFFF;
        LosMemoEntry* targetEntry = nullptr;

        for (uint32_t p = 0; p < kProbeSteps; ++p) {
            LosMemoEntry& e = LosMemo[idx];
            if (e.ShooterUid == shooterUid) {
                targetEntry = &e;
                break;
            }
            if (e.ShooterUid == 0) {
                replaceIdx = idx;
                break;
            }
            const bool bothExpired =
                !IsLosMemoSlotValid(e.Slots[0], currentFrame) &&
                !IsLosMemoSlotValid(e.Slots[1], currentFrame);
            // An expired entry is a tombstone, not the end of a probe chain.
            if (bothExpired && firstExpired == solver_cfg::kLosMemoTableSize) firstExpired = idx;
            if (e.LastTouchedFrame < oldestFrame) {
                oldestFrame = e.LastTouchedFrame;
                replaceIdx = idx;
            }
            idx = (idx + 1u) & solver_cfg::kLosMemoTableMask;
        }

        if (!targetEntry) {
            if (firstExpired != solver_cfg::kLosMemoTableSize) replaceIdx = firstExpired;
            LosMemoEntry& evicted = LosMemo[replaceIdx];
            evicted = LosMemoEntry{};
            evicted.ShooterUid = shooterUid;
            targetEntry = &evicted;
        }

        const bool shooterMoved =
            (targetEntry->LastTouchedFrame > -900) &&
            (std::abs(shooterCoord.X - targetEntry->ShooterX) > solver_cfg::kLosMemoMoveToleranceLeptons ||
             std::abs(shooterCoord.Y - targetEntry->ShooterY) > solver_cfg::kLosMemoMoveToleranceLeptons);
        if (shooterMoved) {
            targetEntry->Slots[0] = LosMemoSlot{};
            targetEntry->Slots[1] = LosMemoSlot{};
            targetEntry->NextSlot = 0;
        }
        targetEntry->ShooterX = shooterCoord.X;
        targetEntry->ShooterY = shooterCoord.Y;
        targetEntry->LastTouchedFrame = currentFrame;

        const int32_t until = currentFrame + solver_cfg::kLosMemoTtlFrames;
        for (int s = 0; s < 2; ++s) {
            if (targetEntry->Slots[s].TargetUid == targetUid) {
                targetEntry->Slots[s].TargetX = targetCoord.X;
                targetEntry->Slots[s].TargetY = targetCoord.Y;
                targetEntry->Slots[s].UntilFrame = until;
                return;
            }
        }
        int dst = -1;
        for (int s = 0; s < 2; ++s) {
            if (!IsLosMemoSlotValid(targetEntry->Slots[s], currentFrame)) {
                dst = s;
                break;
            }
        }
        if (dst < 0) {
            dst = static_cast<int>(targetEntry->NextSlot & 1u);
            targetEntry->NextSlot ^= 1u;
        }
        targetEntry->Slots[dst] = LosMemoSlot{ targetUid, targetCoord.X, targetCoord.Y, until };
    }

    inline void ResolveLosBlockedForShooter(
        uint32_t shooterUid,
        const CoordStruct& shooterCoord,
        int32_t currentFrame,
        int16_t (&outIdx)[2]) noexcept {
        outIdx[0] = -1;
        outIdx[1] = -1;
        if (shooterUid == 0 || EnemyCount == 0) {
            return;
        }
        constexpr uint32_t kProbeSteps = 8u;
        uint32_t idx = HashUid<solver_cfg::kLosMemoTableSize>(shooterUid);
        LosMemoEntry* entry = nullptr;
        for (uint32_t p = 0; p < kProbeSteps; ++p) {
            LosMemoEntry& e = LosMemo[idx];
            if (e.ShooterUid == shooterUid) {
                entry = &e;
                break;
            }
            if (e.ShooterUid == 0) {
                return;
            }
            idx = (idx + 1u) & solver_cfg::kLosMemoTableMask;
        }
        if (!entry) {
            return;
        }

        if (std::abs(shooterCoord.X - entry->ShooterX) > solver_cfg::kLosMemoMoveToleranceLeptons ||
            std::abs(shooterCoord.Y - entry->ShooterY) > solver_cfg::kLosMemoMoveToleranceLeptons) {
            entry->Slots[0] = LosMemoSlot{};
            entry->Slots[1] = LosMemoSlot{};
            return;
        }

        int outCount = 0;
        for (int s = 0; s < 2; ++s) {
            LosMemoSlot& slot = entry->Slots[s];
            if (!IsLosMemoSlotValid(slot, currentFrame)) {
                slot.TargetUid = 0;
                continue;
            }
            int foundIdx = EnemyUidMapBuilt ? FindEnemyIndexByUidFast(slot.TargetUid) : -1;
            if (!EnemyUidMapBuilt) {
                for (int ei = 0; ei < EnemyCount; ++ei) {
                    if (Enemies[ei].UniqueId == slot.TargetUid) {
                        foundIdx = ei;
                        break;
                    }
                }
            }
            if (foundIdx < 0) {
                continue;
            }
            const EnemySnap& e = Enemies[foundIdx];
            if (std::abs(e.Coord.X - slot.TargetX) > solver_cfg::kLosMemoMoveToleranceLeptons ||
                std::abs(e.Coord.Y - slot.TargetY) > solver_cfg::kLosMemoMoveToleranceLeptons) {
                slot.TargetUid = 0;
                continue;
            }
            outIdx[outCount++] = static_cast<int16_t>(foundIdx);
        }
    }

    inline void ClearEnemyPtrMap() noexcept {
        std::memset(EnemyPtrMap, 0, sizeof(EnemyPtrMap));
        EnemyUidMapBuilt = false;
        ClearSplitCache();
    }

    inline void ClearSplitCache() const noexcept {
        ++SplitCacheGen;
        if (SplitCacheGen == 0u) {
            std::memset(SplitCache, 0, sizeof(SplitCache));
            SplitCacheGen = 1u;
        }
        SplitCacheEnemyCount = EnemyCount;
        SplitCacheAllyCount = AllyCount;
    }

    inline void BuildEnemyUidMap() noexcept {
        ++EnemyUidMapGen;
        if (EnemyUidMapGen == 0u) {
            std::memset(EnemyUidMap, 0, sizeof(EnemyUidMap));
            EnemyUidMapGen = 1u;
        }
        for (int i = 0; i < EnemyCount; ++i) {
            const uint32_t uid = Enemies[i].UniqueId;
            if (uid == 0u) continue;
            const uint32_t slot = HashUid<solver_cfg::kPtrMapSize>(uid);
            for (int probe = 0; probe < 32; ++probe) {
                const uint32_t idx = (slot + static_cast<uint32_t>(probe)) & solver_cfg::kPtrMapMask;
                if (EnemyUidMap[idx].Gen != EnemyUidMapGen) {
                    EnemyUidMap[idx].Uid = uid;
                    EnemyUidMap[idx].Gen = EnemyUidMapGen;
                    EnemyUidMap[idx].Index = static_cast<int16_t>(i);
                    break;
                }
            }
        }
        EnemyUidMapBuilt = true;
    }

    inline int FindEnemyIndexByUidFast(uint32_t uid) const noexcept {
        if (uid == 0u) return -1;
        const uint32_t slot = HashUid<solver_cfg::kPtrMapSize>(uid);
        for (int probe = 0; probe < 32; ++probe) {
            const uint32_t idx = (slot + static_cast<uint32_t>(probe)) & solver_cfg::kPtrMapMask;
            if (EnemyUidMap[idx].Gen != EnemyUidMapGen) {
                return -1;
            }
            if (EnemyUidMap[idx].Uid == uid) {
                return EnemyUidMap[idx].Index;
            }
        }
        for (int i = 0; i < EnemyCount; ++i) {
            if (Enemies[i].UniqueId == uid) return i;
        }
        return -1;
    }

    inline void InsertEnemyPtr(const TechnoClass* p, int16_t idx) noexcept {
        const uint32_t slot = HashPtr(p);
        for (int probe = 0; probe < 32; ++probe) {
            const uint32_t i = (slot + static_cast<uint32_t>(probe)) & solver_cfg::kPtrMapMask;
            if (EnemyPtrMap[i].Ptr == nullptr) {
                EnemyPtrMap[i].Ptr = p;
                EnemyPtrMap[i].Index = idx;
                return;
            }
        }
    }

    inline int FindEnemyIndexFast(const TechnoClass* p) const noexcept {
        if (!p) {
            return -1;
        }
        const uint32_t slot = HashPtr(p);
        for (int probe = 0; probe < 32; ++probe) {
            const uint32_t i = (slot + static_cast<uint32_t>(probe)) & solver_cfg::kPtrMapMask;
            if (EnemyPtrMap[i].Ptr == p) {
                return EnemyPtrMap[i].Index;
            }
            if (EnemyPtrMap[i].Ptr == nullptr) {
                return -1;
            }
        }
        for (int i = 0; i < EnemyCount; ++i) {
            if (Enemies[i].Ptr == p) {
                return i;
            }
        }
        return -1;
    }

    inline void ResetAll() noexcept {
        EnemyCount = 0;
        AllyCount = 0;
        FriendCount = 0;
        MaxBuildingRangeBonus = 0;
        LowestGroundZ = 0x7FFFFFFF;
        SampleGroundEnemy = nullptr;
        SampleAirEnemy = nullptr;
        EnemyGrid.Clear();
        AllyGrid.Clear();
        ClearEnemyPtrMap();
        HasTier0Enemy = false;
        std::memset(LosMemo, 0, sizeof(LosMemo));
    }
};

#ifndef SFC_OFFLINE_SIM
inline bool IsHostileToPlayer(TechnoClass* pUnit, HouseClass* pPlayer) noexcept {
    if (!pUnit || !pUnit->Owner || !pPlayer) {
        return false;
    }
    if (pUnit->Owner == pPlayer || pPlayer->IsAlliedWith(pUnit->Owner)) {
        return false;
    }
    if (pUnit->Owner->Type && pUnit->Owner->Type->MultiplayPassive && !pUnit->IsMindControlled()) {
        return false;
    }
    return true;
}
#endif

inline void DeductEnemyAllocHp(EnemySnap& e, double shotDmg) noexcept {
    if (shotDmg <= 0.0) {
        return;
    }
    e.AllocHp -= shotDmg;
    if (e.AllocHp <= 0.0) {
        e.AllocHp = 0.0;
        e.AlreadyLethal = true;
    }
}

} // namespace sfc
