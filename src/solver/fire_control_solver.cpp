#include "solver/fire_control_solver.h"

#include "bridge/ares_interop.h"
#include "control/fire_control_state.h"
#include "control/order_dispatcher.h"
#include "solver/damage_matrix_cache.h"
#include "solver/spatial_grid.h"
#include "solver/unit_profile_cache.h"

#include <AircraftClass.h>
#include <BulletClass.h>
#include <BulletTypeClass.h>
#include <CaptureManagerClass.h>
#include <CellClass.h>
#include <FootClass.h>
#include <HouseClass.h>
#include <HouseTypeClass.h>
#include <InfantryClass.h>
#include <ObjectClass.h>
#include <RulesClass.h>
#include <SessionClass.h>
#include <SpawnManagerClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <TemporalClass.h>
#include <UnitClass.h>
#include <UnitTypeClass.h>
#include <WarheadTypeClass.h>
#include <WeaponTypeClass.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <windows.h>

namespace sfc {
namespace {

constexpr int kMaxEnemies = SpatialGrid::kMaxItems; // 512
constexpr int kMaxAllies  = SpatialGrid::kMaxItems; // 512
constexpr int kMaxFriends = 512;
constexpr int kPtrMapSize = 1024;
constexpr int kPtrMapMask = kPtrMapSize - 1;

// Hyperparameters (aligned with docs/03-algorithm-design.md §5.3 + Step 4A findings)
constexpr int    kDefaultRangeMarginLeptons  = 80;
constexpr int    kAoeMinRadiusLeptons        = 128;  // 0.5 cells
constexpr int    kAoeTopK                    = 5;
constexpr double kInvulnArmorThreshold       = 5.0;
constexpr double kTier0MinRealHpRatio        = 0.85;
constexpr double kSafetyTier0                = 1.60;
constexpr double kSafetyTier1                = 1.12;
constexpr double kSafetyTier2                = 1.00;
constexpr double kHysteresisTier1            = 1.25;
constexpr double kHysteresisTier2            = 1.40;
constexpr double kSlowTurnPreFireHysteresis  = 1.80;
constexpr double kBuildingDiscount           = 0.35;
constexpr double kArmedHostageMult           = 0.06;
constexpr double kUnarmedHostageMult         = 0.025;
constexpr double kOverkillExponent           = 0.75;
constexpr double kHighValueTargetThreshold   = 15.0;
constexpr double kFriendlyFirePenaltyScale   = 1.35;
constexpr double kAoeSplashDeductFactor      = 0.85;
constexpr double kAoeSevereFfCeaseThreshold  = -0.50;
constexpr double kPi                         = 3.14159265358979323846;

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

    uint8_t Tier = 1; // 0 = Critical/KillNow, 1 = Normal, 2 = Suppressed (Hostages/Spawns/Buildings)
    bool AlreadyLethal = false;
    bool IsInAir = false;
    bool IsBuilding = false;
    bool IsHostage = false;
    bool IsHostageMaster = false;
    bool IsArmed = false;
    bool IsSuicide = false;
};

struct AllySnap {
    TechnoClass* Ptr = nullptr;
    CoordStruct Coord{};
    uint32_t ArmorIdx = 0;

    double RealRawHp = 1.0;
    double MaxRawHp = 1.0;
    double TargetValue = 10.0;
    bool IsInAir = false;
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
    bool CanAG = true;
    bool CanAA = false;
    bool OmniFire = false;
    bool AffectsAllies = false;
    bool HasRadiation = false;
    bool IsAoe = false;
    bool IsLocomotor = false;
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

    double PeakShotDmg = 0.0;
    double EffFirepowerMult = 1.0;

    ResolvedWeapon Weapons[2]{};
    uint8_t WeaponCount = 0;

    bool IsMoving = false;
    bool HasTurret = true;
    bool IsGattling = false;
    bool PreferSecondaryOnGround = false;
    bool IsReadySoon = true;     // P0-3: ReadySoon units claim AllocHp; Cooling units pre-aim without slot-stealing
    bool HasAoeWeapon = false;   // P0-1: At least one weapon has SplashRadius >= 0.5 cells
    bool HardLocked = false;     // Gattling charge lock or Temporal beam lock
    bool CurTargetInvuln = false;
};

struct AoeCand {
    int16_t EnemyIdx = -1;
    int8_t WeaponIdx = 0;
    double BaseScore = -1.0;
    double ShotDmg = 0.0;
};

EnemySnap   g_enemies[kMaxEnemies]{};
int         g_enemyCount = 0;
PtrMapEntry g_enemyPtrMap[kPtrMapSize]{};
SpatialGrid g_enemyGrid{};

AllySnap    g_allies[kMaxAllies]{};
int         g_allyCount = 0;
SpatialGrid g_allyGrid{};

FriendSnap  g_friends[kMaxFriends]{};
int         g_friendCount = 0;
int16_t     g_friendOrder[kMaxFriends]{};

int           g_lastSolveFrame = -999;
LARGE_INTEGER g_qpcFreq{};

inline uint32_t HashPtr(const TechnoClass* p) noexcept {
    uint32_t h = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)) >> 4;
    h ^= h >> 16;
    return h & kPtrMapMask;
}

void ClearEnemyPtrMap() noexcept {
    std::memset(g_enemyPtrMap, 0, sizeof(g_enemyPtrMap));
}

void InsertEnemyPtr(const TechnoClass* p, int16_t idx) noexcept {
    uint32_t slot = HashPtr(p);
    for (int probe = 0; probe < 32; ++probe) {
        const uint32_t i = (slot + static_cast<uint32_t>(probe)) & kPtrMapMask;
        if (g_enemyPtrMap[i].Ptr == nullptr) {
            g_enemyPtrMap[i].Ptr = p;
            g_enemyPtrMap[i].Index = idx;
            return;
        }
    }
}

int FindEnemyIndexFast(const TechnoClass* p) noexcept {
    if (!p) {
        return -1;
    }
    const uint32_t slot = HashPtr(p);
    for (int probe = 0; probe < 32; ++probe) {
        const uint32_t i = (slot + static_cast<uint32_t>(probe)) & kPtrMapMask;
        if (g_enemyPtrMap[i].Ptr == p) {
            return g_enemyPtrMap[i].Index;
        }
        if (g_enemyPtrMap[i].Ptr == nullptr) {
            return -1;
        }
    }
    for (int i = 0; i < g_enemyCount; ++i) {
        if (g_enemies[i].Ptr == p) {
            return i;
        }
    }
    return -1;
}

bool IsAllowedSingleplayer() noexcept {
    if (!SessionClass::IsSingleplayer()) {
        return false;
    }
    if (!HouseClass::CurrentPlayer || HouseClass::IsCurrentPlayerObserver()) {
        return false;
    }
    return true;
}

bool IsMissionBlockedForAuto(Mission m) noexcept {
    switch (m) {
    case Mission::Sleep:
    case Mission::Enter:
    case Mission::Capture:
    case Mission::Eaten:
    case Mission::Harvest:
    case Mission::Return:
    case Mission::Stop:
    case Mission::Unload:
    case Mission::Sabotage:
    case Mission::Construction:
    case Mission::Selling:
    case Mission::Repair:
    case Mission::Missile:
    case Mission::Harmless:
    case Mission::Open:
    case Mission::Wait:
        return true;
    default:
        return false;
    }
}

bool IsHostileToPlayer(TechnoClass* pUnit, HouseClass* pPlayer) noexcept {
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

// Note: YR / MO 3.3.6 does not gate weapon targeting by fog-of-war/shroud;
// only true cloak visibility (cloaked enemies outside player's sensors) is checked.
bool IsVisibleToPlayer(TechnoClass* pEnemy, HouseClass* pPlayer) noexcept {
    if (!pEnemy || !pPlayer) {
        return false;
    }
    if (pEnemy->CloakState == CloakState::Cloaked) {
        CellClass* pCell = pEnemy->GetCell();
        if (!pCell) {
            return false;
        }
        const auto playerIdx = static_cast<unsigned int>(pPlayer->ArrayIndex);
        if (!pCell->Sensors_InclHouse(playerIdx)) {
            return false;
        }
    }
    return true;
}

bool IsFireErrorAcceptable(FireError fe, bool isMoving) noexcept {
    switch (fe) {
    case FireError::OK:
    case FireError::FACING:
    case FireError::REARM:
    case FireError::ROTATING:
        return true;
    case FireError::CLOAKED:
        return !isMoving;
    default:
        return false;
    }
}

bool IsVetOrElite(const TechnoClass* pUnit) noexcept {
    return pUnit && (pUnit->Veterancy.IsVeteran() || pUnit->Veterancy.IsElite());
}

// Pure read-only ROF calculation (NEVER call TechnoClass::GetROF which advances ScenarioClass::Random!)
double ComputeReadOnlyROF(
    const TechnoClass* pUnit,
    const WeaponTypeClass* pWpn,
    const AresTechnoExtInfo& aresExt,
    const RulesClass* pRules) noexcept {
    if (!pWpn) {
        return 30.0;
    }
    double rof = (pWpn->ROF > 0) ? static_cast<double>(pWpn->ROF) : 15.0;
    if (pUnit->Owner && pUnit->Owner->ROFMultiplier > 0.05) {
        rof *= pUnit->Owner->ROFMultiplier;
    }
    if (pRules && IsVetOrElite(pUnit) && pRules->VeteranROF > 0.05) {
        rof *= pRules->VeteranROF;
    }
    if (aresExt.Valid && aresExt.ROFMultiplier > 0.05) {
        rof *= aresExt.ROFMultiplier;
    }
    return (rof >= 1.0) ? rof : 1.0;
}

double ComputeEffFirepower(const TechnoClass* pUnit, const RulesClass* pRules) noexcept {
    double fp = pUnit->FirepowerMultiplier;
    if (fp <= 0.0) {
        return 0.0;
    }
    if (pUnit->Owner && pUnit->Owner->FirepowerMultiplier > 0.0) {
        fp *= pUnit->Owner->FirepowerMultiplier;
    }
    if (pRules && IsVetOrElite(pUnit) && pRules->VeteranCombat > 0.0) {
        fp *= pRules->VeteranCombat;
    }
    return fp;
}

double ComputeEffArmorMult(const TechnoClass* pUnit, const RulesClass* pRules) noexcept {
    double arm = pUnit->ArmorMultiplier;
    if (pUnit->Owner && pUnit->Owner->ArmorMultiplier > 0.0) {
        arm *= pUnit->Owner->ArmorMultiplier;
    }
    if (pRules && IsVetOrElite(pUnit) && pRules->VeteranArmor > 0.0) {
        arm *= pRules->VeteranArmor;
    }
    return (arm > 0.01) ? arm : 0.01;
}

// P1-3: Per-frame (1-frame) lightweight CeaseFireSilent pre-pass (< 2 us).
// Eliminates the 1-3 frame gap between solver ticks where Mission::Hunt can re-acquire
// and fire a negative-firepower healing shot or shoot an Iron-Curtained/99x shell.
void RunFastCeaseFireGuard(int currentFrame, FireControlMode mode) noexcept {
    HouseClass* pPlayer = HouseClass::CurrentPlayer;
    if (!pPlayer) {
        return;
    }
    const auto& technos = TechnoClass::Array;
    for (int i = 0; i < technos.Count; ++i) {
        TechnoClass* pUnit = technos.Items[i];
        if (!pUnit || !pUnit->IsAlive || pUnit->InLimbo || pUnit->Health <= 0) {
            continue;
        }
        if (pUnit->Owner != pPlayer) {
            continue;
        }
        if (mode == FireControlMode::SelectedOnly && !pUnit->IsSelected) {
            continue;
        }
        if (!pUnit->Target) {
            continue;
        }

        // Only guard against hostile Techno targets (never interfere with Ctrl+Click friendly/ground fire)
        auto* pTgtTech = abstract_cast<TechnoClass*>(pUnit->Target);
        if (!pTgtTech || !IsHostileToPlayer(pTgtTech, pPlayer)) {
            continue;
        }

        // Case 1: Negative / zero firepower (e.g., SUPR -0.5x heal reversal, RACC 0x) -> ALWAYS cease fire!
        if (pUnit->FirepowerMultiplier <= 0.0) {
            OrderDispatcher::CeaseFireSilent(pUnit);
            continue;
        }

        // Case 2: Invulnerable enemy shell (Iron Curtain / 99x SIEG freeze) -> cease fire unless under manual click
        if (pTgtTech->IsIronCurtained() || pTgtTech->ArmorMultiplier >= kInvulnArmorThreshold) {
            const uint32_t uid = static_cast<uint32_t>(pUnit->UniqueID);
            if (!FireControlState::IsUnderManualOverride(uid, currentFrame)) {
                OrderDispatcher::CeaseFireSilent(pUnit);
            }
        }
    }
}

void FillResolvedWeapon(
    ResolvedWeapon& rw,
    WeaponTypeClass* pRangeWpn,
    WeaponTypeClass* pEvalWpn,
    int8_t slotIdx,
    const TechnoClass* pUnit,
    TechnoTypeClass* pType,
    double effFirepower,
    const AresTechnoExtInfo& aresExt,
    const RulesClass* pRules) noexcept {
    rw = ResolvedWeapon{};
    if (!pRangeWpn || !pEvalWpn || !pEvalWpn->Warhead || pEvalWpn->Damage <= 0 || pEvalWpn->Suicide) {
        return;
    }
    const int rawMax = (pRangeWpn->Range > 0) ? pRangeWpn->Range : pEvalWpn->Range;
    if (rawMax <= 0) {
        return;
    }
    const int minRng = (pRangeWpn->MinimumRange > 0) ? pRangeWpn->MinimumRange : 0;
    const int margin = (rawMax <= 384) ? (rawMax / 4) : kDefaultRangeMarginLeptons;
    const int effMax = (rawMax > margin) ? (rawMax - margin) : rawMax;
    if (effMax <= minRng) {
        return;
    }

    rw.EvalWeapon    = pEvalWpn;
    rw.MinRange      = minRng;
    rw.EffMaxRange   = effMax;
    rw.MinRangeSq    = static_cast<int64_t>(minRng) * static_cast<int64_t>(minRng);
    rw.EffMaxRangeSq = static_cast<int64_t>(effMax) * static_cast<int64_t>(effMax);

    const BurstTimingInfo timing = UnitProfileCache::ComputeBurstTiming(pType, pEvalWpn);
    const double baseRof = ComputeReadOnlyROF(pUnit, pEvalWpn, aresExt, pRules);
    const double totalCycle = baseRof + static_cast<double>(timing.InterShotDelaySum);
    if (timing.IsSpacedBurst) {
        // Long-interval burst (e.g. REAPL BurstDelay=60, TARCHIA BurstDelay=50):
        // one firing event releases 1 shot now, while preserving exact average DPS = (Dmg*Burst)*30/totalCycle.
        rw.BaseVolleyDmg = static_cast<double>(pEvalWpn->Damage) * effFirepower;
        rw.EffROF        = totalCycle / static_cast<double>(timing.Burst);
    } else {
        rw.BaseVolleyDmg = static_cast<double>(pEvalWpn->Damage) * static_cast<double>(timing.Burst) * effFirepower;
        rw.EffROF        = totalCycle;
    }
    rw.SlotIdx       = slotIdx;
    rw.OmniFire      = pRangeWpn->OmniFire || pEvalWpn->OmniFire;

    WarheadTypeClass* pWH = pEvalWpn->Warhead;
    rw.IsLocomotor = pWH->IsLocomotor;
    const int32_t spreadLeptons = static_cast<int32_t>(pWH->CellSpread * 256.0f);
    if (spreadLeptons >= kAoeMinRadiusLeptons) {
        rw.IsAoe               = true;
        rw.SplashRadiusLeptons = spreadLeptons;
        rw.SplashRadiusSq      = static_cast<int64_t>(spreadLeptons) * static_cast<int64_t>(spreadLeptons);
        rw.RadLevel            = (pEvalWpn->RadLevel > 0) ? pEvalWpn->RadLevel : 0;
        rw.PercentAtMax        = std::clamp(pWH->PercentAtMax, 0.05f, 1.0f);
        rw.AffectsAllies       = pWH->AffectsAllies;
        rw.HasRadiation        = (rw.RadLevel > 0) || pWH->Radiation;
    }

    if (BulletTypeClass* pProj = pEvalWpn->Projectile) {
        rw.CanAA = pProj->AA;
        rw.CanAG = pProj->AG;
    } else {
        rw.CanAA = false;
        rw.CanAG = true;
    }
}

// Secondary weapons that the engine never picks for normal autonomous combat
// (mirrors TechnoClass::What_Weapon_Should_I_Use guards for NeverUse / AreaFire / Airstrike / ElectricAssault).
bool IsSecondaryUsableForAuto(const WeaponTypeClass* pSec) noexcept {
    if (!pSec || !pSec->Warhead) {
        return false;
    }
    if (pSec->NeverUse || pSec->AreaFire || pSec->Suicide) {
        return false;
    }
    if (pSec->Warhead->Airstrike || pSec->Warhead->ElectricAssault) {
        return false;
    }
    return true;
}

static_assert(kOverkillExponent == 0.75, "FastOverkillPenalty requires kOverkillExponent == 0.75");
inline double FastOverkillPenalty(double effRatio) noexcept {
    if (effRatio <= 0.0) {
        return 0.0;
    }
    if (effRatio >= 1.0) {
        return 1.0;
    }
    const double s = std::sqrt(effRatio);
    return s * std::sqrt(s); // Exact x^(3/4) == x^0.75 using 2x SSE2 sqrtsd instead of CRT std::pow
}

// Compute hull facing turn factor (pure math, zero engine calls).
// P0-2: Strengthen turn penalty for turretless slow-ROT units (Turret=no && ROT <= 4, e.g., EMPR ROT=3).
double ComputeTurnFactor(const FriendSnap& f, const ResolvedWeapon& rw, const EnemySnap& e) noexcept {
    if (f.HasTurret || rw.OmniFire) {
        return 1.0;
    }
    const double dx = static_cast<double>(e.Coord.X - f.Coord.X);
    const double dy = static_cast<double>(e.Coord.Y - f.Coord.Y);
    if (dx * dx + dy * dy < 1.0) {
        return 1.0;
    }
    // YR DirStruct: 0 = North (-Y), 0x4000 = East (+X), clockwise in 16-bit [0..65535]
    const double desiredRad = std::atan2(dx, -dy);
    double desiredRaw = desiredRad * (32768.0 / kPi);
    if (desiredRaw < 0.0) {
        desiredRaw += 65536.0;
    }
    double diff = std::fabs(desiredRaw - static_cast<double>(f.FacingRaw));
    if (diff > 32768.0) {
        diff = 65536.0 - diff;
    }
    const double norm = diff / 32768.0; // [0, 1]
    const double penaltyScale = (f.Profile && f.Profile->IsTurretlessSlowTurn) ? 0.60 : 0.22;
    return 1.0 - penaltyScale * norm;
}

// Step 3 pure-data base scoring for (FriendSnap, EnemySnap) — ZERO engine / Ares calls!
// Weapon slot selection mirrors TechnoClass::What_Weapon_Should_I_Use (Primary-first, fallback on 0% Verses / AA).
bool ScoreFriendVsEnemyBase(
    const FriendSnap& f,
    const EnemySnap& e,
    bool fallbackMode,
    double& outScore,
    double& outShotDmg,
    int8_t& outWpnIdx) noexcept {
    outScore = -1.0;
    outShotDmg = 0.0;
    outWpnIdx = 0;

    if (f.WeaponCount == 0) {
        return false;
    }

    int8_t wi = 0;
    CachedVerses cv{};
    bool haveCv = false;

    if (f.WeaponCount == 2) {
        const ResolvedWeapon& w0 = f.Weapons[0];
        const ResolvedWeapon& w1 = f.Weapons[1];
        if (f.IsGattling) {
            wi = (e.IsInAir && w1.CanAA) ? 1 : 0;
        } else if (e.IsInAir) {
            if (w1.CanAA && w1.EvalWeapon && w1.EvalWeapon->Warhead) {
                const CachedVerses cv1 = DamageMatrixCache::Query(w1.EvalWeapon->Warhead, e.ArmorIdx);
                if (cv1.Valid && cv1.Verses > 0.001f) {
                    wi = 1;
                    cv = cv1;
                    haveCv = true;
                } else {
                    wi = 0;
                }
            } else {
                wi = 0;
            }
        } else if (f.PreferSecondaryOnGround || (w0.IsLocomotor && e.IsBuilding) || !w0.CanAG) {
            wi = 1;
        } else if (w0.EvalWeapon && w0.EvalWeapon->Warhead) {
            cv = DamageMatrixCache::Query(w0.EvalWeapon->Warhead, e.ArmorIdx);
            if (cv.Valid && cv.Verses > 0.001f) {
                wi = 0;
                haveCv = true;
            } else {
                wi = 1;
            }
        } else {
            wi = 1;
        }
    }

    const ResolvedWeapon& rw = f.Weapons[wi];
    if (!rw.EvalWeapon || !rw.EvalWeapon->Warhead) {
        return false;
    }
    if (e.IsInAir) {
        if (!rw.CanAA) {
            return false;
        }
    } else {
        if (!rw.CanAG) {
            return false;
        }
    }

    const int64_t dx = static_cast<int64_t>(f.Coord.X) - static_cast<int64_t>(e.Coord.X);
    const int64_t dy = static_cast<int64_t>(f.Coord.Y) - static_cast<int64_t>(e.Coord.Y);
    const int64_t distSq = dx * dx + dy * dy;
    if (distSq < rw.MinRangeSq || distSq > rw.EffMaxRangeSq) {
        return false;
    }

    if (!haveCv) {
        cv = DamageMatrixCache::Query(rw.EvalWeapon->Warhead, e.ArmorIdx);
    }
    if (!cv.Valid || !cv.PassiveAcquire || cv.Verses <= 0.001f) {
        return false;
    }

    const double shotDmg = rw.BaseVolleyDmg * static_cast<double>(cv.Verses);
    if (shotDmg <= 0.5) {
        return false;
    }

    const double effDps = shotDmg * (30.0 / rw.EffROF);
    double score = 0.0;

    if (!fallbackMode) {
        const double allocHp = (e.AllocHp > 1.0) ? e.AllocHp : 1.0;
        const double denom = (allocHp > shotDmg) ? allocHp : shotDmg;
        score = (effDps * e.TargetValue) / denom;

        if (e.Tier >= 1 && shotDmg > allocHp) {
            const double effRatio = allocHp / shotDmg;
            if (e.TargetValue >= kHighValueTargetThreshold) {
                // Finishing a dying high-value threat removes its full value immediately;
                // keep only a mild tie-breaker so heavy cannons never ignore a 24-HP tank.
                score *= (0.72 + 0.28 * effRatio);
            } else {
                score *= FastOverkillPenalty(effRatio);
            }
        }
    } else {
        // P0-3 fixed fallback scoring: preserve max(realHp, shotDmg) & overkill distinction so heavy cannons
        // finish dying high-value threats while refusing already-overkilled cheap fodder.
        const double realHp = (e.RealRawHp > 1.0) ? e.RealRawHp : 1.0;
        const double denom = (realHp > shotDmg) ? realHp : shotDmg;
        score = (effDps * e.TargetValue) / denom;

        if (e.Tier >= 1 && shotDmg > realHp) {
            const double effRatio = realHp / shotDmg;
            if (e.TargetValue >= kHighValueTargetThreshold) {
                score *= (0.72 + 0.28 * effRatio);
            } else {
                score *= FastOverkillPenalty(effRatio);
            }
        }
        if (e.EstRawHp <= 0.0 && e.TargetValue < kHighValueTargetThreshold) {
            score *= 0.25;
        }
    }

    score *= ComputeTurnFactor(f, rw, e);

    if (score <= 0.0) {
        return false;
    }
    outScore = score;
    outShotDmg = shotDmg;
    outWpnIdx = wi;
    return true;
}

// P0-1: Two-Stage same-dimension AOE splash + friendly-fire scoring (ZERO engine calls!).
double EvaluateAoeTotalScore(
    const FriendSnap& f,
    const ResolvedWeapon& rw,
    int centerIdx,
    double baseScore) noexcept {
    if (rw.SplashRadiusLeptons < kAoeMinRadiusLeptons || !rw.EvalWeapon || !rw.EvalWeapon->Warhead) {
        return baseScore;
    }

    const EnemySnap& centerE = g_enemies[centerIdx];
    WarheadTypeClass* pWH = rw.EvalWeapon->Warhead;
    const double invR = 1.0 / static_cast<double>(rw.SplashRadiusLeptons);
    const double falloffSpan = 1.0 - static_cast<double>(rw.PercentAtMax);
    const double rofScale = 30.0 / rw.EffROF;
    const double turnFactor = ComputeTurnFactor(f, rw, centerE);

    double splashGain = 0.0;
    {
        int bx0 = 0, bx1 = 0, by0 = 0, by1 = 0;
        g_enemyGrid.ComputeQueryRange(centerE.Coord.X, centerE.Coord.Y, rw.SplashRadiusLeptons, bx0, bx1, by0, by1);
        for (int by = by0; by <= by1; ++by) {
            for (int bx = bx0; bx <= bx1; ++bx) {
                for (int16_t jIdx = g_enemyGrid.BucketHead(bx, by); jIdx >= 0; jIdx = g_enemyGrid.NextItem(jIdx)) {
                    if (jIdx == centerIdx) {
                        continue;
                    }
                    const EnemySnap& j = g_enemies[jIdx];
                    if (j.IsInAir != centerE.IsInAir) {
                        continue;
                    }
                    const int64_t dx = static_cast<int64_t>(j.Coord.X) - static_cast<int64_t>(centerE.Coord.X);
                    const int64_t dy = static_cast<int64_t>(j.Coord.Y) - static_cast<int64_t>(centerE.Coord.Y);
                    const int64_t d2 = dx * dx + dy * dy;
                    if (d2 > rw.SplashRadiusSq) {
                        continue;
                    }

                    const CachedVerses cv = DamageMatrixCache::Query(pWH, j.ArmorIdx);
                    if (!cv.Valid || cv.Verses <= 0.001f) {
                        continue;
                    }

                    const double dist = std::sqrt(static_cast<double>(d2));
                    const double falloff = 1.0 - falloffSpan * (dist * invR);
                    const double splashDmg = rw.BaseVolleyDmg * static_cast<double>(cv.Verses) * falloff;
                    if (splashDmg <= 1.0) {
                        continue;
                    }

                    const double splashDps = splashDmg * rofScale;
                    if (!j.AlreadyLethal) {
                        const double allocHp = (j.AllocHp > 1.0) ? j.AllocHp : 1.0;
                        const double denom = (allocHp > splashDmg) ? allocHp : splashDmg;
                        double term = (splashDps * j.TargetValue) / denom;
                        if (j.Tier >= 1 && splashDmg > allocHp) {
                            const double effRatio = allocHp / splashDmg;
                            if (j.TargetValue >= kHighValueTargetThreshold) {
                                term *= (0.72 + 0.28 * effRatio);
                            } else {
                                term *= FastOverkillPenalty(effRatio);
                            }
                        }
                        if (rw.HasRadiation) {
                            term *= 1.15;
                        }
                        splashGain += term;
                    } else {
                        const double realHp = (j.RealRawHp > 1.0) ? j.RealRawHp : 1.0;
                        const double denom = (realHp > splashDmg) ? realHp : splashDmg;
                        splashGain += 0.08 * (splashDps * j.TargetValue) / denom;
                    }
                }
            }
        }
    }

    double ffLoss = 0.0;
    if ((rw.AffectsAllies || rw.RadLevel > 0) && g_allyCount > 0) {
        RulesClass* pRules = RulesClass::Instance;
        WarheadTypeClass* pRadWH = (rw.RadLevel > 0 && pRules) ? pRules->RadSiteWarhead : nullptr;
        const double radFactor = (pRules && pRules->RadLevelFactor > 0.0) ? pRules->RadLevelFactor : 0.2;

        int bx0 = 0, bx1 = 0, by0 = 0, by1 = 0;
        g_allyGrid.ComputeQueryRange(centerE.Coord.X, centerE.Coord.Y, rw.SplashRadiusLeptons, bx0, bx1, by0, by1);
        for (int by = by0; by <= by1; ++by) {
            for (int bx = bx0; bx <= bx1; ++bx) {
                for (int16_t aIdx = g_allyGrid.BucketHead(bx, by); aIdx >= 0; aIdx = g_allyGrid.NextItem(aIdx)) {
                    const AllySnap& a = g_allies[aIdx];
                    if (a.IsInAir != centerE.IsInAir) {
                        continue;
                    }
                    const int64_t dx = static_cast<int64_t>(a.Coord.X) - static_cast<int64_t>(centerE.Coord.X);
                    const int64_t dy = static_cast<int64_t>(a.Coord.Y) - static_cast<int64_t>(centerE.Coord.Y);
                    const int64_t d2 = dx * dx + dy * dy;
                    if (d2 > rw.SplashRadiusSq) {
                        continue;
                    }

                    const double dist = std::sqrt(static_cast<double>(d2));
                    const double falloff = 1.0 - falloffSpan * (dist * invR);

                    double ffDmg = 0.0;
                    if (rw.AffectsAllies) {
                        const CachedVerses cv = DamageMatrixCache::Query(pWH, a.ArmorIdx);
                        if (cv.Valid && cv.Verses > 0.001f) {
                            ffDmg += rw.BaseVolleyDmg * static_cast<double>(cv.Verses) * falloff;
                        }
                    }
                    if (pRadWH && !a.IsInAir) {
                        // Lingering RadSite hurts all non-immune ground allies (e.g., E2/FLAKT), zero on RadSite=0% armors (DESO/REAPL/EMPR)
                        const CachedVerses radCv = DamageMatrixCache::Query(pRadWH, a.ArmorIdx);
                        if (radCv.Valid && radCv.Verses > 0.001f) {
                            ffDmg += static_cast<double>(rw.RadLevel) * radFactor * static_cast<double>(radCv.Verses) * 3.5 * falloff;
                        }
                    }
                    if (ffDmg <= 1.0) {
                        continue;
                    }

                    const double ffDps = ffDmg * rofScale;
                    // Floor ally denominator at 50% MaxRawHp so one doomed low-HP ally in melee
                    // cannot blow up ffLoss by 10x and paralyze all nearby AOE teammates.
                    const double refHp = (a.RealRawHp > a.MaxRawHp * 0.50) ? a.RealRawHp : (a.MaxRawHp * 0.50);
                    const double denom = (refHp > ffDmg) ? refHp : ffDmg;
                    ffLoss += kFriendlyFirePenaltyScale * (ffDps * a.TargetValue) / denom;
                }
            }
        }
    }

    return baseScore + (splashGain - ffLoss) * turnFactor;
}

void InsertTopCand(AoeCand* arr, int& count, int maxK, const AoeCand& c) noexcept {
    if (count < maxK) {
        arr[count++] = c;
    } else if (c.BaseScore <= arr[count - 1].BaseScore) {
        return;
    } else {
        arr[count - 1] = c;
    }
    for (int i = count - 1; i > 0 && arr[i].BaseScore > arr[i - 1].BaseScore; --i) {
        std::swap(arr[i], arr[i - 1]);
    }
}

void DeductEnemyAllocHp(EnemySnap& e, double shotDmg) noexcept {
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

void DeductAoeSplashAllocHp(const ResolvedWeapon& rw, int centerIdx) noexcept {
    if (rw.SplashRadiusLeptons < kAoeMinRadiusLeptons || !rw.EvalWeapon || !rw.EvalWeapon->Warhead) {
        return;
    }
    const EnemySnap& centerE = g_enemies[centerIdx];
    WarheadTypeClass* pWH = rw.EvalWeapon->Warhead;
    const double invR = 1.0 / static_cast<double>(rw.SplashRadiusLeptons);
    const double falloffSpan = 1.0 - static_cast<double>(rw.PercentAtMax);

    int bx0 = 0, bx1 = 0, by0 = 0, by1 = 0;
    g_enemyGrid.ComputeQueryRange(centerE.Coord.X, centerE.Coord.Y, rw.SplashRadiusLeptons, bx0, bx1, by0, by1);
    for (int by = by0; by <= by1; ++by) {
        for (int bx = bx0; bx <= bx1; ++bx) {
            for (int16_t jIdx = g_enemyGrid.BucketHead(bx, by); jIdx >= 0; jIdx = g_enemyGrid.NextItem(jIdx)) {
                if (jIdx == centerIdx) {
                    continue;
                }
                EnemySnap& j = g_enemies[jIdx];
                if (j.IsInAir != centerE.IsInAir || j.AlreadyLethal) {
                    continue;
                }
                const int64_t dx = static_cast<int64_t>(j.Coord.X) - static_cast<int64_t>(centerE.Coord.X);
                const int64_t dy = static_cast<int64_t>(j.Coord.Y) - static_cast<int64_t>(centerE.Coord.Y);
                const int64_t d2 = dx * dx + dy * dy;
                if (d2 > rw.SplashRadiusSq) {
                    continue;
                }
                const CachedVerses cv = DamageMatrixCache::Query(pWH, j.ArmorIdx);
                if (!cv.Valid || cv.Verses <= 0.001f) {
                    continue;
                }
                const double dist = std::sqrt(static_cast<double>(d2));
                const double falloff = 1.0 - falloffSpan * (dist * invR);
                const double splashDmg = rw.BaseVolleyDmg * static_cast<double>(cv.Verses) * falloff;
                if (splashDmg > 1.0) {
                    DeductEnemyAllocHp(j, splashDmg * kAoeSplashDeductFactor);
                }
            }
        }
    }
}

} // namespace

void FireControlSolver::ResetMatch() noexcept {
    g_enemyCount = 0;
    g_allyCount = 0;
    g_friendCount = 0;
    g_lastSolveFrame = -999;
    g_enemyGrid.Clear();
    g_allyGrid.Clear();
    ClearEnemyPtrMap();
    DamageMatrixCache::Reset();
    UnitProfileCache::Reset();
}

void FireControlSolver::Tick(int currentFrame) noexcept {
    if (!IsAllowedSingleplayer()) {
        return;
    }
    const FireControlMode mode = FireControlState::GetMode();
    if (mode == FireControlMode::Off) {
        return;
    }

    if (g_qpcFreq.QuadPart == 0) {
        QueryPerformanceFrequency(&g_qpcFreq);
    }

    // P1-3: 1-frame ultra-fast ceasefire guard runs EVERY frame (before 4-frame full-solve cadence)
    LARGE_INTEGER gt0{}, gt1{};
    QueryPerformanceCounter(&gt0);
    RunFastCeaseFireGuard(currentFrame, mode);
    QueryPerformanceCounter(&gt1);
    if (g_qpcFreq.QuadPart > 0) {
        const double guardUs =
            static_cast<double>(gt1.QuadPart - gt0.QuadPart) * 1e6 / static_cast<double>(g_qpcFreq.QuadPart);
        auto& gst = FireControlState::Stats();
        ++gst.GuardTicks;
        gst.TotalGuardUs += guardUs;
        if (guardUs > gst.MaxGuardUs) {
            gst.MaxGuardUs = guardUs;
        }
    }

    if (currentFrame >= g_lastSolveFrame && (currentFrame - g_lastSolveFrame) < kSolveIntervalFrames) {
        return;
    }
    g_lastSolveFrame = currentFrame;

    LARGE_INTEGER t0{}, t1{};
    QueryPerformanceCounter(&t0);

    HouseClass* pPlayer = HouseClass::CurrentPlayer;
    RulesClass* pRules = RulesClass::Instance;
    const auto& technos = TechnoClass::Array;

    // ========================================================================
    // STEP 0: Single-pass Enemy + Ally snapshot + dual 3 KB L1 SpatialGrids
    // ========================================================================
    g_enemyCount = 0;
    g_allyCount = 0;
    g_enemyGrid.Clear();
    g_allyGrid.Clear();
    ClearEnemyPtrMap();

    TechnoClass* pSampleGroundEnemy = nullptr;
    TechnoClass* pSampleAirEnemy = nullptr;

    for (int i = 0; i < technos.Count; ++i) {
        TechnoClass* pT = technos.Items[i];
        if (!pT || !pT->IsAlive || pT->InLimbo || pT->Health <= 0 || !pT->Owner) {
            continue;
        }
        TechnoTypeClass* pType = pT->GetTechnoType();
        if (!pType) {
            continue;
        }

        // Friendly / Allied units -> populate g_allyGrid for AOE friendly-fire awareness
        if (pT->Owner == pPlayer || pPlayer->IsAlliedWith(pT->Owner)) {
            if (g_allyCount < kMaxAllies) {
                const UnitProfile& prof = UnitProfileCache::GetOrBuild(pT, pType);
                const int16_t aIdx = static_cast<int16_t>(g_allyCount++);
                AllySnap& a = g_allies[aIdx];
                a.Ptr      = pT;
                a.Coord    = pT->GetCoords();
                a.ArmorIdx = static_cast<uint32_t>(pType->Armor);
                a.IsInAir  = pT->IsInAir();

                const double effArm = ComputeEffArmorMult(pT, pRules);
                a.RealRawHp = static_cast<double>(pT->Health) * effArm;
                if (a.RealRawHp < 1.0) {
                    a.RealRawHp = 1.0;
                }
                const double maxBase = (pType->Strength > 0) ? static_cast<double>(pType->Strength) : static_cast<double>(pT->Health);
                a.MaxRawHp = std::max(a.RealRawHp, maxBase * effArm);
                const double cost = (pType->Cost > 0) ? static_cast<double>(pType->Cost)
                    : ((pType->Soylent > 0) ? static_cast<double>(pType->Soylent) : 200.0);
                const bool isUnarmedBldg = (pT->WhatAmI() == AbstractType::Building) && !prof.HasAnyWeapon;
                const double liveThreat = prof.HasAnyWeapon
                    ? (static_cast<double>(prof.StaticThreatDPS) * std::max(0.0, pT->FirepowerMultiplier))
                    : 0.0;
                a.TargetValue = (cost * 0.01 + liveThreat * 0.35) * (isUnarmedBldg ? kBuildingDiscount : 1.0);
                if (a.TargetValue < 0.5) {
                    a.TargetValue = 0.5;
                }
                g_allyGrid.Insert(aIdx, a.Coord.X, a.Coord.Y);
            }
            continue;
        }

        if (g_enemyCount >= kMaxEnemies) {
            continue;
        }
        if (!IsHostileToPlayer(pT, pPlayer)) {
            continue;
        }
        // Hard skip Iron Curtain / Force Shield / extreme 99x invulnerability shells
        if (pT->IsIronCurtained() || pT->ArmorMultiplier >= kInvulnArmorThreshold) {
            continue;
        }
        if (!IsVisibleToPlayer(pT, pPlayer)) {
            continue;
        }

        const UnitProfile& prof = UnitProfileCache::GetOrBuild(pT, pType);
        const int16_t eIdx = static_cast<int16_t>(g_enemyCount++);
        EnemySnap& e = g_enemies[eIdx];
        e = EnemySnap{};
        e.Ptr        = pT;
        e.Type       = pType;
        e.Coord      = pT->GetCoords();
        e.ArmorIdx   = static_cast<uint32_t>(pType->Armor);
        e.IsInAir    = pT->IsInAir();
        e.IsBuilding = (pT->WhatAmI() == AbstractType::Building);
        e.IsArmed    = prof.HasAnyWeapon;
        e.IsSuicide  = prof.IsSuicideUnit;

        e.EffectiveArmorMult = ComputeEffArmorMult(pT, pRules);
        e.RealRawHp = static_cast<double>(pT->Health) * e.EffectiveArmorMult;
        if (e.RealRawHp < 1.0) {
            e.RealRawHp = 1.0;
        }
        e.EstRawHp = e.RealRawHp;

        // Live threat: zeroed immediately if disabled, EMP'd, disarmed, driver-killed, or negative firepower
        const auto aresExt = AresInterop::ReadTechnoExt(pT);
        const bool disabled =
            pT->EMPLockRemaining > 0 ||
            pT->Deactivated ||
            pT->BeingWarpedOut ||
            pT->FirepowerMultiplier <= 0.0 ||
            (aresExt.Valid && (aresExt.DisableWeaponRemaining > 0 || aresExt.DriverKilled));

        if (!disabled && prof.HasAnyWeapon) {
            e.LiveThreat = static_cast<double>(prof.StaticThreatDPS) * pT->FirepowerMultiplier;
        } else {
            e.LiveThreat = 0.0;
        }

        // Mind-controlled player/ally hostage identification
        if (pT->MindControlledBy && pT->MindControlledBy->CaptureManager) {
            HouseClass* pOrig = pT->MindControlledBy->CaptureManager->GetOriginalOwner(pT);
            if (pOrig && (pOrig == pPlayer || pPlayer->IsAlliedWith(pOrig))) {
                e.IsHostage = true;
            }
        }

        InsertEnemyPtr(pT, eIdx);
        g_enemyGrid.Insert(eIdx, e.Coord.X, e.Coord.Y);

        if (!e.IsHostage) {
            if (e.IsInAir && !pSampleAirEnemy) {
                pSampleAirEnemy = pT;
            } else if (!e.IsInAir && !pSampleGroundEnemy) {
                pSampleGroundEnemy = pT;
            }
        }
    }

    // Step 0b: Scan in-flight BulletClass::Array (KEEP Owner == nullptr orphan bullets!)
    if (g_enemyCount > 0) {
        const double maxDmgCapBase = (pRules && pRules->MaxDamage > 0) ? static_cast<double>(pRules->MaxDamage) : 1000.0;
        const auto& bullets = BulletClass::Array;
        for (int i = 0; i < bullets.Count; ++i) {
            BulletClass* pB = bullets.Items[i];
            if (!pB || !pB->IsAlive || pB->InLimbo || pB->Health <= 0 || !pB->Target || !pB->WH) {
                continue;
            }
            auto* pTgt = abstract_cast<TechnoClass*>(pB->Target);
            if (!pTgt) {
                continue;
            }
            const int eIdx = FindEnemyIndexFast(pTgt);
            if (eIdx < 0) {
                continue;
            }
            const CachedVerses cv = DamageMatrixCache::Query(pB->WH, g_enemies[eIdx].ArmorIdx);
            if (cv.Valid && cv.Verses > 0.0f) {
                double incoming = static_cast<double>(pB->Health) * static_cast<double>(cv.Verses);
                const double cap = maxDmgCapBase * g_enemies[eIdx].EffectiveArmorMult;
                if (incoming > cap) {
                    incoming = cap;
                }
                g_enemies[eIdx].IncomingRawDmg += incoming;
            }
        }
    }

    // ========================================================================
    // STEP 1: Enemy Semantic Preprocessing O(M)
    // ========================================================================
    for (int i = 0; i < g_enemyCount; ++i) {
        EnemySnap& e = g_enemies[i];
        e.EstRawHp = e.RealRawHp - e.IncomingRawDmg;
        if (e.EstRawHp < 0.0) {
            e.EstRawHp = 0.0;
        }

        const double cost = (e.Type->Cost > 0) ? static_cast<double>(e.Type->Cost)
            : ((e.Type->Soylent > 0) ? static_cast<double>(e.Type->Soylent) : 200.0);

        double roleMult = 1.0;
        e.Tier = 1;

        if (e.IsBuilding && !e.IsArmed) {
            roleMult = kBuildingDiscount;
            e.Tier = 2;
        }
        if (e.IsSuicide) {
            roleMult = 2.2;
            e.Tier = 0; // Kill-now priority for approaching suicide units
        }
        if (e.IsHostage) {
            roleMult = e.IsArmed ? kArmedHostageMult : kUnarmedHostageMult;
            e.Tier = 2;
        }

        // Spawned free drones/missiles: discount when carrier is alive on field
        if (e.Ptr->SpawnOwner != nullptr) {
            const int carrierIdx = FindEnemyIndexFast(e.Ptr->SpawnOwner);
            if (carrierIdx >= 0) {
                roleMult *= 0.30;
                e.Tier = 2;
            }
        }

        e.TargetValue = (cost * 0.01 + e.LiveThreat * 0.35) * roleMult;
        if (e.TargetValue < 0.5) {
            e.TargetValue = 0.5;
        }
    }

    // Mind-control hostage bounty redirection -> elevate MindControlledBy master to Tier 0!
    for (int i = 0; i < g_enemyCount; ++i) {
        const EnemySnap& hostage = g_enemies[i];
        if (!hostage.IsHostage || !hostage.Ptr->MindControlledBy) {
            continue;
        }
        const int masterIdx = FindEnemyIndexFast(hostage.Ptr->MindControlledBy);
        if (masterIdx >= 0) {
            EnemySnap& master = g_enemies[masterIdx];
            master.IsHostageMaster = true;
            master.Tier = 0;
            const double hostageCost = (hostage.Type->Cost > 0) ? static_cast<double>(hostage.Type->Cost) : 500.0;
            const double bounty = 1.5 * (hostageCost * 0.01 + hostage.LiveThreat * 0.35);
            master.TargetValue += bounty;
            if (master.TargetValue < 40.0) {
                master.TargetValue = 40.0;
            }
        }
    }

    // Initialize AllocHp & AlreadyLethal by Tier
    for (int i = 0; i < g_enemyCount; ++i) {
        EnemySnap& e = g_enemies[i];
        if (e.Tier == 0) {
            const double floorHp = e.RealRawHp * kTier0MinRealHpRatio;
            const double baseHp = (e.EstRawHp > floorHp) ? e.EstRawHp : floorHp;
            e.AllocHp = baseHp * kSafetyTier0;
            e.AlreadyLethal = false;
        } else {
            if (e.EstRawHp <= 0.0) {
                e.AllocHp = 0.0;
                e.AlreadyLethal = true;
            } else {
                const double safety = (e.Tier == 1) ? kSafetyTier1 : kSafetyTier2;
                e.AllocHp = e.EstRawHp * safety;
                e.AlreadyLethal = false;
            }
        }
    }

    // ========================================================================
    // STEP 2: Player Shooter Filtering, Weapon Pre-Resolution & Two-Tier Sorting
    // ========================================================================
    g_friendCount = 0;
    int movingFireCount = 0;
    int skippedManualCount = 0;

    for (int i = 0; i < technos.Count && g_friendCount < kMaxFriends; ++i) {
        TechnoClass* pUnit = technos.Items[i];
        if (!pUnit || !pUnit->IsAlive || pUnit->InLimbo || pUnit->Health <= 0) {
            continue;
        }
        if (pUnit->Owner != pPlayer) {
            continue;
        }
        if (mode == FireControlMode::SelectedOnly && !pUnit->IsSelected) {
            continue;
        }

        // Negative firepower already ceased silently by RunFastCeaseFireGuard above
        if (pUnit->FirepowerMultiplier <= 0.0) {
            continue;
        }

        // Skip disabled / controlled / spawned / aircraft (Aircraft handled in Step 4B)
        if (pUnit->EMPLockRemaining > 0 || pUnit->Deactivated || pUnit->BeingWarpedOut ||
            pUnit->SpawnOwner != nullptr || pUnit->WhatAmI() == AbstractType::Aircraft) {
            continue;
        }

        const auto aresExt = AresInterop::ReadTechnoExt(pUnit);
        if (aresExt.Valid && (aresExt.DisableWeaponRemaining > 0 || aresExt.DriverKilled)) {
            continue;
        }

        TechnoTypeClass* pType = pUnit->GetTechnoType();
        if (!pType) {
            continue;
        }

        const UnitProfile& prof = UnitProfileCache::GetOrBuild(pUnit, pType);
        if (prof.OptOutAuto || !prof.HasDirectDamage) {
            continue;
        }

        if (IsMissionBlockedForAuto(pUnit->CurrentMission)) {
            continue;
        }

        const uint32_t uid = static_cast<uint32_t>(pUnit->UniqueID);
        if (FireControlState::IsUnderManualOverride(uid, currentFrame)) {
            ++skippedManualCount;
            continue;
        }

        // Indefinitely yield if player force-attacked a friendly/neutral object or ground cell (Ctrl+Click)
        if (pUnit->Target != nullptr) {
            auto* pCurTgtTech = abstract_cast<TechnoClass*>(pUnit->Target);
            if (!pCurTgtTech || !IsHostileToPlayer(pCurTgtTech, pPlayer)) {
                ++skippedManualCount;
                continue;
            }
        }

        // FootClass movement / planning / OpportunityFire check
        bool isMoving = false;
        if (auto* pFoot = abstract_cast<FootClass*>(pUnit)) {
            if (pFoot->PlanningPathIdx != -1) {
                continue;
            }
            isMoving = (pFoot->Destination != nullptr);
            if (isMoving) {
                if (!pType->OpportunityFire) {
                    continue;
                }
                if (auto* pUnitType = abstract_cast<UnitTypeClass*>(pType)) {
                    if (pUnitType->DeployToFire) {
                        continue;
                    }
                }
                ++movingFireCount;
            }
        }

        TechnoClass* pCurTgt = pUnit->Target ? abstract_cast<TechnoClass*>(pUnit->Target) : nullptr;
        const int curEnemyIdx = pCurTgt ? FindEnemyIndexFast(pCurTgt) : -1;
        bool curTargetInvuln = false;
        if (pCurTgt && curEnemyIdx < 0 && pCurTgt->IsAlive && !pCurTgt->InLimbo && pCurTgt->Health > 0) {
            if (pCurTgt->IsIronCurtained() || pCurTgt->ArmorMultiplier >= kInvulnArmorThreshold) {
                curTargetInvuln = true;
            }
        }

        // Pre-resolve active weapons (so Step 3 inner loop makes ZERO engine calls!)
        const double effFp = ComputeEffFirepower(pUnit, pRules);
        FriendSnap& f = g_friends[g_friendCount];
        f = FriendSnap{};
        f.Ptr              = pUnit;
        f.Type             = pType;
        f.Profile          = &prof;
        f.Coord            = pUnit->GetCoords();
        f.UniqueId         = uid;
        f.FacingRaw        = pUnit->PrimaryFacing.Current().Raw;
        f.CurEnemyIdx      = static_cast<int16_t>(curEnemyIdx);
        f.RearmLeft        = static_cast<int16_t>(pUnit->RearmTimer.GetTimeLeft());
        f.EffFirepowerMult = effFp;
        f.IsMoving         = isMoving;
        f.HasTurret        = pUnit->HasTurret();
        f.IsGattling       = pType->IsGattling;
        f.PreferSecondaryOnGround = (pType->LandTargeting == LandTargetingType::Land_Secondary);
        f.CurTargetInvuln  = curTargetInvuln;

        double minEffRof = 9999.0;

        auto addWeapon = [&](WeaponTypeClass* pRngWpn, WeaponTypeClass* pEvalWpn, int8_t slotIdx) {
            if (f.WeaponCount >= 2) {
                return;
            }
            ResolvedWeapon rw{};
            FillResolvedWeapon(rw, pRngWpn, pEvalWpn, slotIdx, pUnit, pType, effFp, aresExt, pRules);
            if (rw.EvalWeapon != nullptr) {
                const bool isPrimarySlot = (f.WeaponCount == 0);
                f.Weapons[f.WeaponCount++] = rw;
                if (rw.EffMaxRange > f.MaxQueryRadius) {
                    f.MaxQueryRadius = rw.EffMaxRange;
                }
                // Anchor sort priority (PeakShotDmg) & readyWindow (minEffRof) to Primary unless Primary cannot hit ground
                const bool updatePrimaryMetrics =
                    isPrimarySlot || f.PreferSecondaryOnGround || !f.Weapons[0].CanAG;
                if (updatePrimaryMetrics) {
                    if (rw.BaseVolleyDmg > f.PeakShotDmg) {
                        f.PeakShotDmg = rw.BaseVolleyDmg;
                    }
                    if (rw.EffROF < minEffRof) {
                        minEffRof = rw.EffROF;
                    }
                }
                if (rw.IsAoe) {
                    f.HasAoeWeapon = true;
                }
            }
        };

        const bool hasAnyAirEnemy = (pSampleAirEnemy != nullptr);

        if (prof.SpawnPayloadType != nullptr && prof.PayloadWeapon != nullptr) {
            WeaponStruct* pCarrierSlot = pUnit->GetWeapon(0);
            WeaponTypeClass* pLauncher = pCarrierSlot ? pCarrierSlot->WeaponType : prof.PayloadWeapon;
            addWeapon(pLauncher, prof.PayloadWeapon, 0);
        } else if (prof.IsChargeGattling && prof.PayloadWeapon != nullptr) {
            // P1-1: Charge Gattling (PROME, TARCHIA) always evaluates using peak PayloadWeapon
            WeaponStruct* pStage0Slot = pUnit->GetWeapon(0);
            WeaponTypeClass* pStage0 = (pStage0Slot && pStage0Slot->WeaponType) ? pStage0Slot->WeaponType : prof.PayloadWeapon;
            addWeapon(pStage0, prof.PayloadWeapon, prof.PayloadWeaponIdx);
        } else if (pType->Ammo > 0 && pUnit->Ammo == 0) {
            TechnoClass* pProbeTgt = pCurTgt ? pCurTgt : (pSampleGroundEnemy ? pSampleGroundEnemy : pSampleAirEnemy);
            if (pProbeTgt) {
                const int wIdx = pUnit->SelectWeapon(pProbeTgt);
                if (wIdx >= 0) {
                    const FireError fe = pUnit->GetFireError(pProbeTgt, wIdx, false);
                    if (fe != FireError::AMMO && fe != FireError::ILLEGAL) {
                        if (WeaponStruct* pSlot = pUnit->GetWeapon(wIdx)) {
                            addWeapon(pSlot->WeaponType, pSlot->WeaponType, static_cast<int8_t>(wIdx));
                        }
                    }
                }
            }
        } else if (pUnit->WhatAmI() == AbstractType::Infantry && pType->DeployFire) {
            // Mirrors InfantryClass::What_Weapon_Should_I_Use (infantry.cpp:3375):
            // DeployFire infantry always resolves to a single stance weapon (DeployFireWeapon or 0/OpenTransportWeapon).
            TechnoClass* pProbeTgt = pCurTgt ? pCurTgt : (pSampleGroundEnemy ? pSampleGroundEnemy : pSampleAirEnemy);
            const int wIdx = pUnit->SelectWeapon(pProbeTgt);
            if (wIdx >= 0) {
                if (WeaponStruct* pSlot = pUnit->GetWeapon(wIdx)) {
                    addWeapon(pSlot->WeaponType, pSlot->WeaponType, static_cast<int8_t>(wIdx));
                }
            }
        } else if (pUnit->WhatAmI() == AbstractType::Unit && pType->DeployFire && static_cast<UnitClass*>(pUnit)->Deployed) {
            // Mirrors UnitClass::What_Weapon_Should_I_Use (unit.cpp:5499): deployed vehicles use DeployFireWeapon.
            const int wIdx = (pType->DeployFireWeapon >= 0) ? pType->DeployFireWeapon : 0;
            if (WeaponStruct* pSlot = pUnit->GetWeapon(wIdx)) {
                addWeapon(pSlot->WeaponType, pSlot->WeaponType, static_cast<int8_t>(wIdx));
            }
        } else if (pType->HasMultipleTurrets() && !pType->IsGattling) {
            // Mirrors TechnoClass::What_Weapon_Should_I_Use (techno.cpp:372): multi-turret / charge-turret (IFV, TTNK).
            const int wIdx = (pUnit->CurrentWeaponNumber >= 0) ? pUnit->CurrentWeaponNumber : 0;
            if (WeaponStruct* pSlot = pUnit->GetWeapon(wIdx)) {
                addWeapon(pSlot->WeaponType, pSlot->WeaponType, static_cast<int8_t>(wIdx));
            }
        } else {
            int baseSlot = 0;
            if (pType->IsGattling && pUnit->CurrentGattlingStage > 0) {
                baseSlot = pUnit->CurrentGattlingStage * 2;
            }
            if (WeaponStruct* pSlot0 = pUnit->GetWeapon(baseSlot)) {
                addWeapon(pSlot0->WeaponType, pSlot0->WeaponType, static_cast<int8_t>(baseSlot));
            }
            if (WeaponStruct* pSlot1 = pUnit->GetWeapon(baseSlot + 1)) {
                WeaponTypeClass* pSec = pSlot1->WeaponType;
                if (IsSecondaryUsableForAuto(pSec)) {
                    const bool secCanAA = (pSec->Projectile != nullptr) && pSec->Projectile->AA;
                    const bool secCanAG = (pSec->Projectile == nullptr) || pSec->Projectile->AG;
                    bool allowSec = true;
                    if (pType->IsGattling) {
                        allowSec = secCanAA && hasAnyAirEnemy;
                    } else if (f.WeaponCount > 0 && secCanAA && !secCanAG && !hasAnyAirEnemy) {
                        allowSec = false;
                    }
                    if (allowSec) {
                        addWeapon(pSec, pSec, static_cast<int8_t>(baseSlot + 1));
                    }
                }
            }
            if (f.WeaponCount == 0 && prof.PayloadWeapon != nullptr) {
                addWeapon(prof.PayloadWeapon, prof.PayloadWeapon, prof.PayloadWeaponIdx);
            }
        }

        if (f.WeaponCount == 0) {
            if (curTargetInvuln) {
                OrderDispatcher::CeaseFireSilent(pUnit);
            }
            continue;
        }

        // P0-3: Determine ReadySoon window so long-ROF cooling units (e.g. AHVYBOT2B ROF=180, EMPR ROF=120)
        // pre-aim their turrets WITHOUT stealing AllocHp slots from teammates firing right now!
        const int readyWindow = std::max(15, std::min(24, static_cast<int>(minEffRof * 0.25)));
        f.IsReadySoon = (f.RearmLeft <= readyWindow);

        // Hard lock ongoing Temporal erasure or charged high-RateDown Gattling (only if target is alive & not already lethal!)
        if (pUnit->TemporalImUsing && pUnit->TemporalImUsing->Target) {
            f.HardLocked = true;
        } else if (prof.IsChargeGattling && pUnit->GattlingValue > 0 && curEnemyIdx >= 0 && !g_enemies[curEnemyIdx].AlreadyLethal) {
            double tmpS = 0.0, tmpD = 0.0;
            int8_t tmpW = 0;
            if (ScoreFriendVsEnemyBase(f, g_enemies[curEnemyIdx], false, tmpS, tmpD, tmpW)) {
                f.HardLocked = true;
            }
        }

        g_friendOrder[g_friendCount] = static_cast<int16_t>(g_friendCount);
        ++g_friendCount;
    }

    // P0-3 Two-Tier Sort:
    //   1. HardLocked first (reserve their targets' AllocHp)
    //   2. ReadySoon (RearmLeft <= readyWindow) BEFORE Cooling units
    //   3. Within each tier, descending by PeakShotDmg (heavy cannons claim tough targets, rapid-fire finishes leftovers)
    std::sort(g_friendOrder, g_friendOrder + g_friendCount, [](int16_t a, int16_t b) {
        const FriendSnap& fa = g_friends[a];
        const FriendSnap& fb = g_friends[b];
        if (fa.HardLocked != fb.HardLocked) {
            return fa.HardLocked > fb.HardLocked;
        }
        if (fa.IsReadySoon != fb.IsReadySoon) {
            return fa.IsReadySoon > fb.IsReadySoon;
        }
        return fa.PeakShotDmg > fb.PeakShotDmg;
    });

    // ========================================================================
    // STEP 3 & 4: Sorted Greedy Virtual-HP Allocation + Top-5 AOE + Silent Dispatch
    // ========================================================================
    int retargetsThisCycle = 0;

    for (int oi = 0; oi < g_friendCount; ++oi) {
        const FriendSnap& f = g_friends[g_friendOrder[oi]];
        const int curIdx = f.CurEnemyIdx;

        // Hard-locked units keep their target and reserve their volley on AllocHp
        if (f.HardLocked) {
            if (curIdx >= 0) {
                double s = 0.0, dmg = 0.0;
                int8_t wi = 0;
                if (ScoreFriendVsEnemyBase(f, g_enemies[curIdx], false, s, dmg, wi)) {
                    DeductEnemyAllocHp(g_enemies[curIdx], dmg);
                    if (f.Weapons[wi].IsAoe) {
                        DeductAoeSplashAllocHp(f.Weapons[wi], curIdx);
                    }
                }
            }
            continue;
        }

        // Evaluate current target validity & score (same AOE dimension only if selected weapon IsAoe)
        double curScore = -1.0;
        double curShotDmg = 0.0;
        int8_t curWpnIdx = 0;
        bool curTargetInvalid = false;

        if (curIdx >= 0) {
            const EnemySnap& curE = g_enemies[curIdx];
            if (curE.AlreadyLethal) {
                curTargetInvalid = true;
            } else if (!ScoreFriendVsEnemyBase(f, curE, false, curScore, curShotDmg, curWpnIdx)) {
                curTargetInvalid = true;
            } else if (f.Weapons[curWpnIdx].IsAoe) {
                curScore = EvaluateAoeTotalScore(f, f.Weapons[curWpnIdx], curIdx, curScore);
            }
        } else {
            curTargetInvalid = true;
        }

        const bool inAutoCooldown = FireControlState::IsInAutoRetargetCooldown(f.UniqueId, currentFrame);

        int bx0 = 0, bx1 = 0, by0 = 0, by1 = 0;
        g_enemyGrid.ComputeQueryRange(f.Coord.X, f.Coord.Y, f.MaxQueryRadius, bx0, bx1, by0, by1);

        int bestIdx = -1;
        double bestScore = -1.0;
        double bestShotDmg = 0.0;
        int8_t bestWpnIdx = 0;

        if (!f.HasAoeWeapon) {
            // Fast single-target path (zero AOE overhead)
            int fallbackIdx = -1;
            double fallbackScore = -1.0;
            double fallbackShotDmg = 0.0;
            int8_t fallbackWpnIdx = 0;

            for (int by = by0; by <= by1; ++by) {
                for (int bx = bx0; bx <= bx1; ++bx) {
                    for (int16_t eIdx = g_enemyGrid.BucketHead(bx, by); eIdx >= 0; eIdx = g_enemyGrid.NextItem(eIdx)) {
                        const EnemySnap& e = g_enemies[eIdx];
                        if (e.AlreadyLethal) {
                            double fs = -1.0, fdmg = 0.0;
                            int8_t fwi = 0;
                            if (ScoreFriendVsEnemyBase(f, e, true, fs, fdmg, fwi) && fs > fallbackScore) {
                                fallbackScore = fs;
                                fallbackShotDmg = fdmg;
                                fallbackWpnIdx = fwi;
                                fallbackIdx = eIdx;
                            }
                            continue;
                        }

                        double s = -1.0, dmg = 0.0;
                        int8_t wi = 0;
                        if (ScoreFriendVsEnemyBase(f, e, false, s, dmg, wi) && s > bestScore) {
                            bestScore = s;
                            bestShotDmg = dmg;
                            bestWpnIdx = wi;
                            bestIdx = eIdx;
                        }
                    }
                }
            }

            if (bestIdx < 0 && fallbackIdx >= 0) {
                bestIdx = fallbackIdx;
                bestScore = fallbackScore;
                bestShotDmg = fallbackShotDmg;
                bestWpnIdx = fallbackWpnIdx;
            }
        } else {
            // P0-1: Two-Stage Top-5 AOE candidate collection + splash & friendly-fire refinement
            AoeCand normTop[kAoeTopK]{};
            int normCount = 0;
            AoeCand fallTop[kAoeTopK]{};
            int fallCount = 0;

            for (int by = by0; by <= by1; ++by) {
                for (int bx = bx0; bx <= bx1; ++bx) {
                    for (int16_t eIdx = g_enemyGrid.BucketHead(bx, by); eIdx >= 0; eIdx = g_enemyGrid.NextItem(eIdx)) {
                        const EnemySnap& e = g_enemies[eIdx];
                        if (e.AlreadyLethal) {
                            double fs = -1.0, fdmg = 0.0;
                            int8_t fwi = 0;
                            if (ScoreFriendVsEnemyBase(f, e, true, fs, fdmg, fwi)) {
                                InsertTopCand(fallTop, fallCount, kAoeTopK, AoeCand{ eIdx, fwi, fs, fdmg });
                            }
                            continue;
                        }

                        double s = -1.0, dmg = 0.0;
                        int8_t wi = 0;
                        if (ScoreFriendVsEnemyBase(f, e, false, s, dmg, wi)) {
                            InsertTopCand(normTop, normCount, kAoeTopK, AoeCand{ eIdx, wi, s, dmg });
                        }
                    }
                }
            }

            auto pickBestFromTop = [&](const AoeCand* arr, int count) {
                bool anyAoe = false;
                for (int c = 0; c < count; ++c) {
                    if (f.Weapons[arr[c].WeaponIdx].IsAoe) {
                        anyAoe = true;
                        break;
                    }
                }
                if (!anyAoe) {
                    // Fast bypass: unit has an AOE secondary (e.g., HTNK Super120mm, FLAKT AA),
                    // but every Top-K candidate resolved to a non-AOE weapon.
                    bestIdx = arr[0].EnemyIdx;
                    bestScore = arr[0].BaseScore;
                    bestShotDmg = arr[0].ShotDmg;
                    bestWpnIdx = arr[0].WeaponIdx;
                    return;
                }

                double topBest = -1e9;
                int topIdx = -1;
                double topDmg = 0.0;
                int8_t topWpn = 0;
                for (int c = 0; c < count; ++c) {
                    const ResolvedWeapon& rw = f.Weapons[arr[c].WeaponIdx];
                    const double total = rw.IsAoe
                        ? EvaluateAoeTotalScore(f, rw, arr[c].EnemyIdx, arr[c].BaseScore)
                        : arr[c].BaseScore;
                    if (total > topBest) {
                        topBest = total;
                        topIdx = arr[c].EnemyIdx;
                        topDmg = arr[c].ShotDmg;
                        topWpn = arr[c].WeaponIdx;
                    }
                }
                if (topIdx >= 0) {
                    // Allow clean/net-positive shots unconditionally.
                    // In close-quarters brawls where every enemy is near allies (topBest <= 0),
                    // ONLY veto shooting low-value fodder that causes severe friendly fire;
                    // NEVER paralyze units facing high-value combat threats!
                    const bool vetoFodderFf =
                        f.Weapons[topWpn].IsAoe &&
                        (topBest < kAoeSevereFfCeaseThreshold) &&
                        (g_enemies[topIdx].TargetValue < kHighValueTargetThreshold);
                    if (!vetoFodderFf) {
                        bestIdx = topIdx;
                        bestScore = topBest;
                        bestShotDmg = topDmg;
                        bestWpnIdx = topWpn;
                    }
                }
            };

            if (normCount > 0) {
                pickBestFromTop(normTop, normCount);
            }
            if (bestIdx < 0 && fallCount > 0) {
                pickBestFromTop(fallTop, fallCount);
            }
        }

        if (bestIdx < 0) {
            if (f.CurTargetInvuln) {
                OrderDispatcher::CeaseFireSilent(f.Ptr);
            } else if (!curTargetInvalid && curIdx >= 0 && f.Weapons[curWpnIdx].IsAoe &&
                       g_enemies[curIdx].TargetValue < kHighValueTargetThreshold &&
                       curScore < kAoeSevereFfCeaseThreshold) {
                // Only hold fire if all in-range AOE targets are low-value fodder causing severe friendly fire
                OrderDispatcher::CeaseFireSilent(f.Ptr);
            } else if (!curTargetInvalid && curIdx >= 0 && curShotDmg > 0.0 && f.IsReadySoon) {
                DeductEnemyAllocHp(g_enemies[curIdx], curShotDmg);
                if (f.Weapons[curWpnIdx].IsAoe) {
                    DeductAoeSplashAllocHp(f.Weapons[curWpnIdx], curIdx);
                }
            }
            continue;
        }

        // Determine whether switching from curIdx -> bestIdx is justified
        int chosenIdx = bestIdx;
        double chosenDmg = bestShotDmg;
        int8_t chosenWpnIdx = bestWpnIdx;

        if (!curTargetInvalid && curIdx >= 0 && bestIdx != curIdx) {
            const EnemySnap& curE = g_enemies[curIdx];
            const EnemySnap& bestE = g_enemies[bestIdx];

            // Urgent switch bypasses cooldown & hysteresis:
            // - Escalating to Tier 0 (hostage master / suicide)
            // - Escaping from a mind-controlled friendly hostage
            // - Escaping from a net-negative friendly-fire AOE target to a net-positive target
            const bool urgentSwitch =
                (bestE.Tier == 0 && curE.Tier > 0) ||
                (curE.IsHostage && !bestE.IsHostage) ||
                ((f.Weapons[curWpnIdx].IsAoe || f.Weapons[bestWpnIdx].IsAoe) && curScore <= 0.0 && bestScore > 0.0);

            if (!urgentSwitch) {
                if (inAutoCooldown) {
                    chosenIdx = curIdx;
                    chosenDmg = curShotDmg;
                    chosenWpnIdx = curWpnIdx;
                } else {
                    double hyst = kHysteresisTier1;
                    if (bestE.Tier >= 2 && curE.Tier < 2) {
                        hyst = kHysteresisTier2;
                    } else if (curE.Tier >= 2 && bestE.Tier < 2) {
                        hyst = 1.10;
                    }
                    if (f.RearmLeft == 0 && !f.HasTurret) {
                        hyst += 0.15;
                    }
                    // P0-2: Slow-turning turretless units about to fire prefer firing before rotating hull
                    if (f.Profile && f.Profile->IsTurretlessSlowTurn && f.RearmLeft <= 18 && curScore > 0.0) {
                        hyst = std::max(hyst, kSlowTurnPreFireHysteresis);
                    }
                    const double requiredScore = (curScore > 0.0)
                        ? (curScore * hyst)
                        : (curScore + std::fabs(curScore) * (hyst - 1.0) + 0.15);
                    if (bestScore < requiredScore) {
                        chosenIdx = curIdx;
                        chosenDmg = curShotDmg;
                        chosenWpnIdx = curWpnIdx;
                    }
                }
            }
        }

        // Step 4: Single-target GetFireError safety verification + silent dispatch
        int committedIdx = chosenIdx;
        double committedDmg = chosenDmg;
        int8_t committedWpnIdx = chosenWpnIdx;

        if (chosenIdx != curIdx) {
            bool dispatched = false;
            if (retargetsThisCycle < OrderDispatcher::kMaxOrdersPerFrame) {
                TechnoClass* pBestPtr = g_enemies[chosenIdx].Ptr;
                const int wIdx = f.Ptr->SelectWeapon(pBestPtr);
                const FireError fe = f.Ptr->GetFireError(pBestPtr, wIdx, false);
                if (IsFireErrorAcceptable(fe, f.IsMoving)) {
                    if (OrderDispatcher::AssignTargetSilent(f.Ptr, pBestPtr, f.IsMoving)) {
                        FireControlState::RecordAutoRetarget(f.UniqueId, currentFrame);
                        ++retargetsThisCycle;
                        dispatched = true;
                    }
                }
            }

            if (!dispatched) {
                if (f.CurTargetInvuln) {
                    OrderDispatcher::CeaseFireSilent(f.Ptr);
                    committedIdx = -1;
                    committedDmg = 0.0;
                } else if (!curTargetInvalid && curIdx >= 0) {
                    committedIdx = curIdx;
                    committedDmg = curShotDmg;
                    committedWpnIdx = curWpnIdx;
                } else {
                    committedIdx = -1;
                    committedDmg = 0.0;
                }
            }
        }

        // P0-3: ONLY ReadySoon units consume AllocHp! Long-rearm Cooling units pre-aim silently without blocking ready shots.
        if (committedIdx >= 0 && committedDmg > 0.0 && f.IsReadySoon) {
            DeductEnemyAllocHp(g_enemies[committedIdx], committedDmg);
            if (f.Weapons[committedWpnIdx].IsAoe) {
                DeductAoeSplashAllocHp(f.Weapons[committedWpnIdx], committedIdx);
            }
        }
    }

    QueryPerformanceCounter(&t1);
    auto& st = FireControlState::Stats();
    st.LastCycleFrame = currentFrame;
    st.LastCycleManaged = g_friendCount;
    st.LastCycleMovingFire = movingFireCount;
    st.LastCycleSkippedManual = skippedManualCount;
    if (g_qpcFreq.QuadPart > 0) {
        const double cycleUs =
            static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e6 / static_cast<double>(g_qpcFreq.QuadPart);
        st.LastCycleUs = cycleUs;
        ++st.TotalSolveCycles;
        st.TotalSolveUs += cycleUs;
        if (cycleUs > st.MaxSolveUs) {
            st.MaxSolveUs = cycleUs;
        }
        if (g_friendCount > 0) {
            ++st.ActiveSolveCycles;
            st.ActiveSolveUs += cycleUs;
            if (cycleUs > st.ActiveMaxSolveUs) {
                st.ActiveMaxSolveUs = cycleUs;
            }
        }
    }
}

} // namespace sfc
