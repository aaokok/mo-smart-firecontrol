#pragma once

#include "solver/solver_context.h"
#include "solver/target_scoring.h"

namespace sfc {

// STRICT INVARIANT: ZERO game-engine or Ares function calls in this module!
// Handles Step 4B special utility channels purely on SolverContext snapshots & DamageMatrixCache:
// - Channel C: Dedicated 0-dmg / micro-dmg control, armor-shred, firepower suppression, EMP (CRYO/COYO/SUPR/SYNC)
// - Channel M: MindControl full-HP high-value capture with overload & fixed-slot safety (MIND/YURI/YURIPR/YURIX/YAPSYT)
// - Channel T: Temporal erasure with cooperative focus-fire stacking (CLEG/CHRTNK/SIREN)

TargetChoiceResult SelectBestTargetForSpecialChannel(
    const SolverContext& ctx,
    const FriendSnap& f,
    bool inAutoCooldown,
    bool searchAlternatives = true) noexcept;

// Re-evaluates a single Special-channel candidate with a confirmed native weapon index.
bool ReevaluateSpecialCandidateForWeapon(
    const SolverContext& ctx,
    const FriendSnap& f,
    int enemyIdx,
    int8_t wi,
    double& outScore) noexcept;

// Marks PendingControlMask (for C/M) or cooperative warp flag (for T) after a special-channel target is committed.
void CommitSpecialChannelTarget(
    SolverContext& ctx,
    const FriendSnap& f,
    int enemyIdx,
    int8_t weaponIdx = 0) noexcept;

} // namespace sfc
