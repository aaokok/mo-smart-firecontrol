#pragma once

#include "solver/solver_context.h"

namespace sfc {

// STRICT INVARIANT: ZERO game-engine or Ares function calls in this module!
// All functions operate exclusively on SolverContext snapshots & DamageMatrixCache.

// Step 3 pure-data base scoring for (FriendSnap, EnemySnap).
bool ScoreFriendVsEnemyBase(
    const SolverContext& ctx,
    const FriendSnap& f,
    const EnemySnap& e,
    bool fallbackMode,
    double& outScore,
    double& outShotDmg,
    int8_t& outWpnIdx) noexcept;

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
    bool CurTargetInvalid = true;
    bool ShouldCeaseSevereAoeFf = false;
    bool ShouldCeaseSpecialGuard = false;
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
