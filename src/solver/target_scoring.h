#pragma once

#include "solver/damage_matrix_cache.h"
#include "solver/solver_context.h"

namespace sfc {

// STRICT INVARIANT: ZERO game-engine or Ares function calls in this module!
// All functions operate exclusively on SolverContext snapshots & DamageMatrixCache.

// Zero-call dual-weapon slot prediction mirroring Ares 3.0 What_Weapon_Should_I_Use
// (techno.cpp:400-486 + Antares Hooks.Verses.cpp:19-35). Returns -1 if NavalTargeting forbids the target.
int8_t PredictDualWeaponIndex(
    const FriendSnap& f,
    const EnemySnap& e,
    CachedVerses& outCv,
    bool& outHaveCv) noexcept;

// Step 3 pure-data base scoring for a specific weapon index (0 or 1).
bool ScoreFriendVsEnemyForWeapon(
    const SolverContext& ctx,
    const FriendSnap& f,
    const EnemySnap& e,
    int8_t wi,
    bool fallbackMode,
    double& outScore,
    double& outShotDmg) noexcept;

// Step 3 pure-data base scoring for (FriendSnap, EnemySnap) using predicted weapon slot.
bool ScoreFriendVsEnemyBase(
    const SolverContext& ctx,
    const FriendSnap& f,
    const EnemySnap& e,
    bool fallbackMode,
    double& outScore,
    double& outShotDmg,
    int8_t& outWpnIdx) noexcept;

// Re-evaluates a single Direct candidate with a confirmed native weapon slot (including AOE splash/FF veto).
bool ReevaluateDirectCandidateForWeapon(
    const SolverContext& ctx,
    const FriendSnap& f,
    int enemyIdx,
    int8_t wi,
    bool fallbackMode,
    double& outTotalScore,
    double& outShotDmg) noexcept;

// Checks whether firing an AOE weapon at enemyIdx causes severe net friendly fire against a low-value target.
bool IsSevereAoeFriendlyFire(
    const SolverContext& ctx,
    const FriendSnap& f,
    int enemyIdx,
    int8_t wi,
    double baseScore) noexcept;

// Deducts estimated AOE splash damage from nearby non-lethal enemies after a shot is committed.
void DeductAoeSplashAllocHp(
    SolverContext& ctx,
    const ResolvedWeapon& rw,
    int centerIdx) noexcept;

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

// Shared pure-data 3D/elevation/building/air range check (zero engine calls, mirrors techno.cpp:1488-1602).
bool IsEnemyInResolvedWeaponRange(
    const RulesRangeParams& rp,
    const FriendSnap& f,
    const ResolvedWeapon& rw,
    const EnemySnap& e) noexcept;

// Runs the complete Step 3 spatial-grid scan, fast single-target path or Top-K AOE / obstacle fallback,
// and switch hysteresis / cooldown evaluation for a single Direct-channel shooter.
TargetChoiceResult SelectBestTargetForFriend(
    const SolverContext& ctx,
    const FriendSnap& f,
    bool inAutoCooldown) noexcept;

} // namespace sfc
