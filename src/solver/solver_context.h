#pragma once

#include "solver/spatial_grid.h"
#include "solver/unit_profile_cache.h"

#include <HouseClass.h>
#include <HouseTypeClass.h>
#include <TechnoClass.h>

#include <cstdint>
#include <cstring>

class TechnoTypeClass;
class WeaponTypeClass;

namespace sfc {

namespace solver_cfg {

constexpr int kMaxEnemies             = SpatialGrid::kMaxItems; // 512
constexpr int kMaxAllies              = SpatialGrid::kMaxItems; // 512
constexpr int kMaxFriends             = 512;
constexpr int kUnarmedBuildingSoftCap = 384; // Reserve last 128 slots for armed defenses & mobile units
constexpr int kPtrMapSize             = 1024;
constexpr int kPtrMapMask             = kPtrMapSize - 1;

// Hyperparameters (aligned with docs/03-algorithm-design.md §5.3 + Step 4A/4B findings)
constexpr int     kDefaultRangeMarginLeptons = 80;
constexpr int     kBuildingQueryPadLeptons   = 640;  // 2.5 cells pad so large buildings near max range enter spatial query
constexpr int     kAoeMinRadiusLeptons       = 128;  // 0.5 cells
constexpr int     kAoeTopK                   = 5;
constexpr int     kFallbackTopK              = 3;    // Max candidates handed to Step 4 for obstacle LOS fallback
constexpr int     kMaxLosChecksPerCycle      = 32;   // Hard per-cycle budget for heavy cliff/wall/arcing LOS raycasts
constexpr int32_t kLevelLeptonHeight         = 104;  // YR LEVEL_LEPTON_H
constexpr int32_t kRescueRadiusLeptons       = 3584; // 14 cells mind-control master rescue proximity
constexpr double  kInvulnArmorThreshold      = 5.0;
constexpr double  kTier0MinRealHpRatio       = 0.85;
constexpr double  kSafetyTier0               = 1.60;
constexpr double  kSafetyTier1               = 1.12;
constexpr double  kSafetyTier2               = 1.00;
constexpr double  kHysteresisTier1           = 1.25;
constexpr double  kHysteresisTier2           = 1.40;
constexpr double  kSlowTurnPreFireHysteresis = 1.80;
constexpr double  kBuildingDiscount          = 0.35;
constexpr double  kArmedHostageMult          = 0.06;
constexpr double  kUnarmedHostageMult        = 0.025;
constexpr double  kOverkillExponent          = 0.75;
constexpr double  kHighValueTargetThreshold  = 15.0;
constexpr double  kFriendlyFirePenaltyScale  = 1.35;
constexpr double  kAoeSplashDeductFactor     = 0.85;
constexpr double  kAoeSevereFfCeaseThreshold = -0.50;
constexpr double  kEmpBonusDirectMult        = 1.15; // Mild bonus for high-dmg EMP units (TTNK/VOLKOV) vs un-EMP'd threats
constexpr double  kPi                        = 3.14159265358979323846;

// Channel M (MindControl) tactical parameters (user-approved Option B for MIND, vanilla-locked for fixed-slot MC)
constexpr int     kMindSafeDefaultNodes      = 3;    // Fallback if Rules->OverloadCount unavailable
constexpr float   kMindOverloadMinHpRatio    = 0.70f;
constexpr float   kMindCeaseFireHpRatio      = 0.50f;
constexpr double  kMindOverloadMinTargetCost = 1500.0;

} // namespace solver_cfg

// Per-cycle scalar cache of RulesClass range/elevation constants (read once in Step 0, zero calls in Step 3)
struct RulesRangeParams {
    int32_t ElevationIncrement = 1;
    double  ElevationIncrementBonus = 0.0;
    double  ElevationBonusCap = 0.0;
    int32_t MaxElevBonusLeptons = 0;
    int32_t BunkerRangeBonusLeptons = 512;
    int32_t OpenToppedRangeBonusLeptons = 0;
    float   OpenToppedDamageMult = 1.0f;
    int32_t OverloadSafeCount = solver_cfg::kMindSafeDefaultNodes;
};

struct PtrMapEntry {
    const TechnoClass* Ptr;
    int16_t Index;
};

struct EnemySnap {
    TechnoClass* Ptr = nullptr;
    TechnoTypeClass* Type = nullptr;
    CoordStruct Coord{};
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

    uint8_t Tier = 1;               // 0 = Critical/KillNow, 1 = Normal, 2 = Suppressed (Hostages/Spawns/Buildings)
    uint8_t ControlStatusMask = 0;  // Existing debuffs on enemy (ControlBits)
    uint8_t PendingControlMask = 0; // Same-cycle claimed debuffs/MC to prevent stacking collisions (ControlBits)

    bool AlreadyLethal = false;
    bool IsInAir = false;
    bool IsOnWater = false;
    bool IsBuilding = false;
    bool IsHostage = false;
    bool IsHostageMaster = false;
    bool IsArmed = false;
    bool IsSuicide = false;
    bool IsOrganic = false;           // Infantry / organic armor hint for NavalTargeting / EMP filtering
    bool IsMindControllable = false;  // Pre-filtered scalar CaptureManager::CanCapture conditions
    bool IsWarpable = false;          // pType->Warpable && !IsIronCurtained
    bool IsBeingWarped = false;       // TemporalTargetingMe != nullptr (encourages Channel T focus stacking)
};

struct AllySnap {
    TechnoClass* Ptr = nullptr;
    CoordStruct Coord{};
    uint32_t ArmorIdx = 0;

    double RealRawHp = 1.0;
    double MaxRawHp = 1.0;
    double TargetValue = 10.0;
    bool IsInAir = false;
    bool IsArmedPlayerUnit = false;
};

struct ResolvedWeapon {
    WeaponTypeClass* EvalWeapon = nullptr;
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
    bool CanAA = false;
    bool OmniFire = false;
    bool AffectsAllies = false;
    bool HasRadiation = false;
    bool IsAoe = false;
    bool IsLocomotor = false;
    bool IsArcing = false;
    bool SubjectToElevation = false;
    bool SubjectToObstacles = false; // SubjectToCliffs || SubjectToWalls || IsArcing
    bool IsMindControl = false;
    bool IsTemporal = false;
    bool IsControlOnly = false;      // 0-dmg or dedicated Channel C weapon
};

struct FriendSnap {
    TechnoClass* Ptr = nullptr;
    TechnoTypeClass* Type = nullptr;
    const UnitProfile* Profile = nullptr;
    CoordStruct Coord{};
    uint32_t UniqueId = 0;
    uint16_t FacingRaw = 0;

    int16_t CurEnemyIdx = -1;
    int16_t RearmLeft = 0;
    int32_t MaxQueryRadius = 0;
    int32_t AirRangeBonus = 0;
    int32_t ExtraRangeBonusLeptons = 0; // Bunker / OpenTopped bonus leptons

    double PeakShotDmg = 0.0;
    double EffFirepowerMult = 1.0;

    ResolvedWeapon Weapons[2]{};
    uint8_t WeaponCount = 0;
    uint8_t ActiveChannel = ChannelBits::Direct; // Direct / Control / MindControl / Temporal
    uint8_t NavalTargeting = 0;                  // Cached TechnoTypeClass::NavalTargeting

    // MindControl live state (populated in Step 2 for Channel M)
    int16_t CurControlNodes = 0;
    int16_t MaxControlNodes = 0;
    float   SelfHealthRatio = 1.0f;
    bool    InfiniteMindControl = false;

    bool IsInAir = false;
    bool IsMoving = false;
    bool HasTurret = true;
    bool IsGattling = false;
    bool PreferSecondaryOnGround = false;
    bool IsOverpoweredBuilding = false;
    bool IsReadySoon = true;            // ReadySoon units claim AllocHp; Cooling units pre-aim without slot-stealing
    bool HasAoeWeapon = false;          // At least one weapon has SplashRadius >= 0.5 cells
    bool NeedsObstacleFallback = false; // At least one weapon has SubjectToObstacles == true
    bool HardLocked = false;            // Gattling charge lock or Temporal beam lock
    bool CurTargetInvuln = false;
    bool CurTargetLosBlocked = false;   // Set by Step 4 staggered lazy LOS probe when current target is cliff/wall blocked
    bool IsInfantryFiring = false;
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
    SpatialGrid EnemyGrid{};

    AllySnap    Allies[solver_cfg::kMaxAllies]{};
    int         AllyCount = 0;
    SpatialGrid AllyGrid{};

    FriendSnap  Friends[solver_cfg::kMaxFriends]{};
    int         FriendCount = 0;
    int16_t     FriendOrder[solver_cfg::kMaxFriends]{};

    TechnoClass* SampleGroundEnemy = nullptr;
    TechnoClass* SampleAirEnemy = nullptr;

    static inline uint32_t HashPtr(const TechnoClass* p) noexcept {
        uint32_t h = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)) >> 4;
        h ^= h >> 16;
        return h & solver_cfg::kPtrMapMask;
    }

    inline void ClearEnemyPtrMap() noexcept {
        std::memset(EnemyPtrMap, 0, sizeof(EnemyPtrMap));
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
        SampleGroundEnemy = nullptr;
        SampleAirEnemy = nullptr;
        EnemyGrid.Clear();
        AllyGrid.Clear();
        ClearEnemyPtrMap();
    }
};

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

inline void DeductEnemyAllocHp(EnemySnap& e, double shotDmg) noexcept {
    if (shotDmg <= 0.0) {
        return;
    }
    e.AllocHp -= shotDmg;
    if (e.AllocHp <= 0.0) {
        e.AllocHp = 0.0;
        if (e.Tier >= 1) {
            e.AlreadyLethal = true;
        }
    }
}

} // namespace sfc
