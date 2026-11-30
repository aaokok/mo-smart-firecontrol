#pragma once

namespace sfc {

// Step 4A Smart Fire-Control Solver (V2 Core):
// - 1-frame FastCeaseFireGuard: zero-latency (<2 us) ceasefire for negative firepower & Iron Curtain/99x shells
// - Step 0: Single-pass Enemy + Ally snapshot + dual 3 KB L1 SpatialGrids + BulletClass::Array incoming raw damage ledger
// - Step 1: Enemy semantic preprocessing (Iron Curtain / 99x skip, LiveThreat zeroing on disabled enemies,
//           AOE/EMP/Airburst/Shrapnel threat scoring, mind-control hostage bounty, SpawnOwner carrier redirection)
// - Step 2: Player unit filtering, manual/Ctrl+Click/move/AttackMove guards, Gattling & Temporal hard-lock,
//           weapon pre-resolution with AOE splash metadata, pure read-only ROF,
//           HardLocked -> ReadySoon -> Cooling two-tier sorting (eliminates long-ROF cooldown slot-stealing)
// - Step 3: Sorted greedy virtual-HP allocation over SpatialGrid + Two-Stage Top-5 AOE splash & friendly-fire scoring,
//           slow-turn turretless cost & pre-fire hysteresis, fixed overkill-aware fallback scoring
// - Step 4: Single-target GetFireError verification + Dual-Track silent target assignment
class FireControlSolver {
public:
    static constexpr int kSolveIntervalFrames = 4; // 7.5 Hz full solve (FastCeaseFireGuard runs every 1 frame)

    static void ResetMatch() noexcept;
    static void Tick(int currentFrame) noexcept;

    // Debug-edition match performance summary logger (safe during match reset & DLL_PROCESS_DETACH).
    static void LogMatchPerfSummary(const char* reason) noexcept;

    // On-demand dry-run decision snapshot export (invoked by existing F9 probe hotkey, zero gameplay side effects).
    static bool ExportDecisionSnapshot(const char* trigger, int currentFrame) noexcept;
};

} // namespace sfc
