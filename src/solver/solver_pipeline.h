#pragma once

#include "control/fire_control_state.h"
#include "solver/solver_context.h"
#include "solver/special_channels.h"
#include "solver/target_scoring.h"

#include <algorithm>
#include <cstdint>

namespace sfc {

// ============================================================================
// Pure-data Solver Pipeline (Shared Single Source of Truth)
// Compiles identically into both the x86 game DLL and the standalone offline
// simulator executable. ZERO game-engine / YRpp / Ares direct calls.
// ============================================================================

inline int ChannelSortPriority(uint8_t ch) noexcept {
    switch (ch) {
    case ChannelBits::MindControl: return 3;
    case ChannelBits::Control:     return 2;
    case ChannelBits::Temporal:    return 1;
    default:                       return 0; // Direct
    }
}

inline bool IsFireErrorAcceptable(FireError fe, bool isMoving) noexcept {
    switch (fe) {
    case FireError::OK:
    case FireError::FACING:
    case FireError::REARM:
    case FireError::ROTATING:
    case FireError::BUSY: // Spawner / carrier launch interval returns FIRE_BUSY (unit.cpp:3774)
        return true;
    case FireError::CLOAKED:
        return !isMoving;
    default:
        return false;
    }
}

inline bool IsFireErrorHardBlocked(FireError fe) noexcept {
    return fe == FireError::RANGE || fe == FireError::ILLEGAL || fe == FireError::CANT;
}

inline bool NeedsRangeRecheck(FireError fe) noexcept {
    return fe == FireError::REARM || fe == FireError::BUSY;
}

inline bool HasCaptureSlot(bool infinite, int used, int capacity) noexcept {
    return infinite || (used >= 0 && used < capacity);
}

inline int8_t ResolveNativeWeaponIndex(const FriendSnap& f, int nativeSlot) noexcept {
    if (f.UsesPassengerWeapon) {
        return (f.WeaponCount > 0) ? 0 : -1;
    }
    for (uint8_t i = 0; i < f.WeaponCount; ++i) {
        if (f.Weapons[i].SlotIdx == nativeSlot) {
            return static_cast<int8_t>(i);
        }
    }
    return -1;
}

inline bool IsMasterReachableForRescue(const SolverContext& ctx, int masterIdx) noexcept {
    if (masterIdx < 0 || masterIdx >= ctx.EnemyCount || ctx.AllyCount <= 0) {
        return false;
    }
    const CoordStruct& mc = ctx.Enemies[masterIdx].Coord;
    constexpr int64_t kRescueRadiusSq =
        static_cast<int64_t>(solver_cfg::kRescueRadiusLeptons) *
        static_cast<int64_t>(solver_cfg::kRescueRadiusLeptons);
    int bx0 = 0, bx1 = 0, by0 = 0, by1 = 0;
    ctx.AllyGrid.ComputeQueryRange(mc.X, mc.Y, solver_cfg::kRescueRadiusLeptons, bx0, bx1, by0, by1);
    for (int by = by0; by <= by1; ++by) {
        for (int bx = bx0; bx <= bx1; ++bx) {
            for (int16_t aIdx = ctx.AllyGrid.BucketHead(bx, by); aIdx >= 0; aIdx = ctx.AllyGrid.NextItem(aIdx)) {
                const AllySnap& a = ctx.Allies[aIdx];
                if (!a.IsArmedPlayerUnit) {
                    continue;
                }
                const int64_t dx = static_cast<int64_t>(a.Coord.X) - static_cast<int64_t>(mc.X);
                const int64_t dy = static_cast<int64_t>(a.Coord.Y) - static_cast<int64_t>(mc.Y);
                if (dx * dx + dy * dy <= kRescueRadiusSq) {
                    return true;
                }
            }
        }
    }
    return false;
}

// Step 1: Pure-data enemy semantic preprocessing O(M)
inline void RunEnemySemanticPreprocess(SolverContext& ctx) noexcept {
    using namespace solver_cfg;

    ctx.BuildEnemyUidMap();
    ctx.HasTier0Enemy = false;

    for (int i = 0; i < ctx.EnemyCount; ++i) {
        EnemySnap& e = ctx.Enemies[i];
        e.EstRawHp = e.RealRawHp - e.IncomingRawDmg;
        if (e.EstRawHp < 0.0) {
            e.EstRawHp = 0.0;
        }

        double roleMult = 1.0;
        e.Tier = 1;
        e.IsHostageMaster = false;
        e.PendingControlMask = ControlBits::None;
        e.PendingWarp = false;

        if (e.IsBuilding && !e.IsArmed) {
            roleMult = kBuildingDiscount;
            e.Tier = 2;
        }
        if (e.IsSuicide) {
            roleMult = 2.2;
            e.Tier = 0; // Kill-now priority for approaching suicide units
        }
        if (e.IsHostage) {
            if (IsMasterReachableForRescue(ctx, e.MasterIdx)) {
                roleMult = e.IsArmed ? kArmedHostageMult : kUnarmedHostageMult;
                e.Tier = 2;
            } else {
                roleMult *= 0.75;
            }
        }

        // Spawned free drones: discount when carrier is alive on field.
        // Skip Tier 0 critical threats and one-shot MissileSpawn rockets (V3/DMISL/CMISL retain SpawnOwner in flight!).
        if (e.Tier != 0 && e.CarrierIdx >= 0 && !e.IsMissileSpawn) {
            roleMult *= 0.30;
            e.Tier = 2;
        }

        e.TargetValue = (e.BaseCost * 0.01 + e.LiveThreat * 0.35) * roleMult;
        if (e.TargetValue < 0.5) {
            e.TargetValue = 0.5;
        }
    }

    // Mind-control hostage bounty redirection -> elevate reachable MindControlledBy master to Tier 0!
    for (int i = 0; i < ctx.EnemyCount; ++i) {
        const EnemySnap& hostage = ctx.Enemies[i];
        if (!hostage.IsHostage || hostage.Tier < 2 || hostage.MasterIdx < 0 || hostage.MasterIdx >= ctx.EnemyCount) {
            continue;
        }
        EnemySnap& master = ctx.Enemies[hostage.MasterIdx];
        master.IsHostageMaster = true;
        master.Tier = 0;
        const double hostageCost = (hostage.BaseCost > 0.0) ? hostage.BaseCost : 500.0;
        const double bounty = 1.5 * (hostageCost * 0.01 + hostage.LiveThreat * 0.35);
        master.TargetValue += bounty;
        if (master.TargetValue < 40.0) {
            master.TargetValue = 40.0;
        }
    }

    // Initialize AllocHp & AlreadyLethal by Tier
    for (int i = 0; i < ctx.EnemyCount; ++i) {
        EnemySnap& e = ctx.Enemies[i];
        if (e.Tier == 0) {
            ctx.HasTier0Enemy = true;
            if (e.IsSuicide) {
                // Keep conservative 0.85 real-HP floor & 1.60x saturation margin for suicide threats (e.g. DTRUCK).
                const double floorHp = e.RealRawHp * kTier0MinRealHpRatio;
                const double baseHp = (e.EstRawHp > floorHp) ? e.EstRawHp : floorHp;
                e.AllocHp = baseHp * kSafetyTier0;
                e.AlreadyLethal = false;
            } else {
                // Non-suicide Tier 0 (e.g. hostage master): trust 85% of in-flight damage with 1.20x margin to avoid heavy overkill.
                double trustedEst = e.RealRawHp - e.IncomingRawDmg * kTier0MasterInflightTrust;
                if (trustedEst < 0.0) {
                    trustedEst = 0.0;
                }
                e.AllocHp = trustedEst * kSafetyTier0Master;
                e.AlreadyLethal = (e.AllocHp <= 0.0);
            }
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
}

// Step 2 priority sort (aligned with docs/01-architecture-and-solver.md §二–三):
//   1. HardLocked first (reserve active Gattling / Temporal targets)
//   2. Special Utility Channels (MindControl > Control > Temporal) BEFORE Direct
//   3. Exact ascending RearmLeft (strictly time-translation invariant across ready & cooling ticks)
//   4. Descending by PeakShotDmg, deterministic tie-break by UniqueId
inline void SortFriendShooters(SolverContext& ctx) noexcept {
    std::sort(ctx.FriendOrder, ctx.FriendOrder + ctx.FriendCount, [&](int16_t a, int16_t b) {
        const FriendSnap& fa = ctx.Friends[a];
        const FriendSnap& fb = ctx.Friends[b];
        if (fa.HardLocked != fb.HardLocked) {
            return fa.HardLocked > fb.HardLocked;
        }
        const int pa = ChannelSortPriority(fa.ActiveChannel);
        const int pb = ChannelSortPriority(fb.ActiveChannel);
        if (pa != pb) {
            return pa > pb;
        }
        // Exact ascending RearmLeft across all shooters: strictly time-translation invariant
        // ((a - dt) < (b - dt) iff a < b), prioritizing immediately ready units over 1..10f rearming units.
        if (fa.RearmLeft != fb.RearmLeft) {
            return fa.RearmLeft < fb.RearmLeft;
        }
        if (fa.PeakShotDmg != fb.PeakShotDmg) {
            return fa.PeakShotDmg > fb.PeakShotDmg;
        }
        return fa.UniqueId < fb.UniqueId;
    });
}

struct SolveCycleTelemetry {
    int      Retargets = 0;
    int      EngineProbes = 0;
    uint32_t LosChecks = 0;
    uint32_t LosBlocked = 0;
    uint32_t LosMemoSkips = 0;
    uint32_t SpecialOrders = 0;
    uint32_t CeaseFires = 0;
    bool     BudgetHit = false;

    // Claim each native query before executing it. Budget denial is neither
    // permission to commit nor evidence of a blocked line of sight.
    bool TryProbe() noexcept {
        if (EngineProbes >= solver_cfg::kMaxEngineProbesPerCycle) {
            BudgetHit = true;
            return false;
        }
        ++EngineProbes;
        return true;
    }
};

// Step 3 & Step 4: Pure-data scoring (Direct + Special Channels), budgeted LOS + fallback & silent dispatch.
// EngineOps concept:
//   int       SelectWeapon(const FriendSnap& f, const EnemySnap& e)
//   FireError GetFireError(const FriendSnap& f, const EnemySnap& e, int nativeSlot)
//   bool      IsCloseEnough(const FriendSnap& f, const EnemySnap& e, int nativeSlot)
//   bool      VerifySpecialGate(const FriendSnap& f, const EnemySnap& e)
//   bool      AssignTarget(const FriendSnap& f, const EnemySnap& e, int enemyIdx, int8_t weaponIdx)
//   void      CeaseFire(const FriendSnap& f)
template <typename EngineOps>
inline void RunSolveAndDispatch(
    SolverContext& ctx,
    int currentFrame,
    int maxOrdersPerFrame,
    EngineOps&& ops,
    SolveCycleTelemetry& outTel,
    bool recordAutoCooldown = true,
    int autoCooldownPadFrames = 0,
    uint32_t staggerSeed = UINT32_MAX) noexcept {
    outTel = SolveCycleTelemetry{};
    int losChecksThisCycle = 0;
    int lazyLosChecksThisCycle = 0;
    // Prefer a monotonic solve-cycle seed when supplied so MP FrameSendRate=3/6 never leaves a dead bucket.
    const uint32_t staggerBucket = (staggerSeed != UINT32_MAX)
        ? (staggerSeed % 3u)
        : (static_cast<uint32_t>(currentFrame >> 2) % 3u);

    auto commitDirect = [&](const FriendSnap& f, int enemyIdx, int8_t wpnIdx, double dmg) noexcept {
        if (enemyIdx < 0 || enemyIdx >= ctx.EnemyCount || dmg <= 0.0) return;
        DeductEnemyAllocHp(ctx.Enemies[enemyIdx], dmg);
        if (wpnIdx >= 0 && wpnIdx < static_cast<int8_t>(f.WeaponCount) && f.Weapons[wpnIdx].IsAoe) {
            DeductAoeSplashAllocHp(ctx, f.Weapons[wpnIdx], enemyIdx);
        }
    };

    auto tryLazyLosProbe = [&](FriendSnap& f) noexcept {
        const int curIdx = f.CurEnemyIdx;
        if (curIdx >= 0 && f.NeedsObstacleFallback && f.RearmLeft == 0 && !f.IsMoving && !f.CurTargetLosBlocked &&
            lazyLosChecksThisCycle < solver_cfg::kMaxLazyLosChecksPerCycle &&
            losChecksThisCycle < solver_cfg::kMaxLosChecksPerCycle &&
            ((f.UniqueId & 0xFFu) % 3u) == staggerBucket) {
            const EnemySnap& curE = ctx.Enemies[curIdx];
            bool curWpnNeedsLos = true;
            if (f.WeaponCount > 1) {
                CachedVerses tmpCv{};
                bool tmpHaveCv = false;
                const int8_t predCurWi = PredictDualWeaponIndex(f, curE, tmpCv, tmpHaveCv);
                curWpnNeedsLos = (predCurWi >= 0) && f.Weapons[predCurWi].SubjectToObstacles;
            } else {
                curWpnNeedsLos = f.Weapons[0].SubjectToObstacles;
            }
            if (curWpnNeedsLos && outTel.TryProbe()) {
                const int curWpnIdx = ops.SelectWeapon(f, curE);
                ++lazyLosChecksThisCycle;
                if (curWpnIdx >= 0 && outTel.TryProbe()) {
                    const FireError curFe = ops.GetFireError(f, curE, curWpnIdx);
                    if (!NeedsRangeRecheck(curFe)) {
                        ++losChecksThisCycle;
                        ++outTel.LosChecks;
                    }
                    if (IsFireErrorHardBlocked(curFe)) {
                        f.CurTargetLosBlocked = true;
                        ++outTel.LosBlocked;
                        ctx.RecordLosBlocked(f.UniqueId, f.Coord, curE.UniqueId, curE.Coord, currentFrame);
                    }
                }
            }
        }
    };

    auto dispatchCandidates = [&](FriendSnap& f, const TargetChoiceResult& choice) noexcept {
        const int curIdx = f.CurEnemyIdx;
        const bool isDirect = (f.ActiveChannel == ChannelBits::Direct);

        if (choice.CandCount == 0) {
            if (f.CurTargetInvuln || choice.MustClearCurrent || f.CurTargetLosBlocked) {
                ops.CeaseFire(f);
                ++outTel.CeaseFires;
            } else if (!choice.CurTargetInvalid && curIdx >= 0) {
                if (isDirect && choice.CurShotDmg > 0.0) {
                    commitDirect(f, curIdx, choice.CurWpnIdx, choice.CurShotDmg);
                } else if (!isDirect) {
                    CommitSpecialChannelTarget(ctx, f, curIdx, choice.CurWpnIdx);
                }
            }
            return;
        }

        int committedIdx = -1;
        double committedDmg = 0.0;
        int8_t committedWpnIdx = 0;

        if (choice.Cands[0].EnemyIdx == curIdx && !f.CurTargetLosBlocked && !choice.MustClearCurrent) {
            committedIdx = curIdx;
            committedDmg = choice.Cands[0].ShotDmg;
            committedWpnIdx = choice.Cands[0].WeaponIdx;
        } else {
            bool dispatched = false;
            int unitHeavyLosUsed = 0;
            if (outTel.Retargets < maxOrdersPerFrame) {
                for (int ci = 0; ci < choice.CandCount; ++ci) {
                    const TargetCand& cand = choice.Cands[ci];
                    if (cand.EnemyIdx == curIdx && !f.CurTargetLosBlocked && !choice.MustClearCurrent) {
                        committedIdx = curIdx;
                        committedDmg = cand.ShotDmg;
                        committedWpnIdx = cand.WeaponIdx;
                        dispatched = true;
                        break;
                    }

                    const bool predHeavyLos = f.Weapons[cand.WeaponIdx].SubjectToObstacles;
                    if (predHeavyLos) {
                        const bool heavyExhausted = (losChecksThisCycle >= solver_cfg::kMaxLosChecksPerCycle);
                        const bool unitFairCap =
                            (losChecksThisCycle >= (solver_cfg::kMaxLosChecksPerCycle / 2)) &&
                            (unitHeavyLosUsed >= 1);
                        if (heavyExhausted || unitFairCap) {
                            outTel.BudgetHit = true;
                            continue;
                        }
                    }

                    const EnemySnap& candE = ctx.Enemies[cand.EnemyIdx];
                    if (!isDirect) {
                        if (!outTel.TryProbe()) break;
                        if (!ops.VerifySpecialGate(f, candE)) {
                            continue;
                        }
                    }

                    if (!outTel.TryProbe()) break;
                    const int nativeSlot = ops.SelectWeapon(f, candE);
                    const int8_t actualWi = ResolveNativeWeaponIndex(f, nativeSlot);
                    if (nativeSlot < 0 || actualWi < 0) {
                        continue;
                    }

                    double effShotDmg = cand.ShotDmg;
                    if (actualWi != cand.WeaponIdx) {
                        double reScore = -1.0;
                        bool reValid = false;
                        if (isDirect) {
                            reValid = ReevaluateDirectCandidateForWeapon(
                                ctx, f, cand.EnemyIdx, actualWi, candE.AlreadyLethal, reScore, effShotDmg);
                        } else {
                            reValid = ReevaluateSpecialCandidateForWeapon(
                                ctx, f, cand.EnemyIdx, actualWi, reScore);
                        }
                        if (!reValid) {
                            continue;
                        }
                        if (!choice.CurTargetInvalid && curIdx >= 0 && reScore < choice.CurScore) {
                            continue;
                        }
                    }

                    const bool actualHeavyLos = f.Weapons[actualWi].SubjectToObstacles;
                    if (actualHeavyLos) {
                        const bool heavyExhausted = (losChecksThisCycle >= solver_cfg::kMaxLosChecksPerCycle);
                        const bool unitFairCap =
                            (losChecksThisCycle >= (solver_cfg::kMaxLosChecksPerCycle / 2)) &&
                            (unitHeavyLosUsed >= 1);
                        if (heavyExhausted || unitFairCap) {
                            outTel.BudgetHit = true;
                            continue;
                        }
                    }

                    if (!outTel.TryProbe()) break;
                    FireError fe = ops.GetFireError(f, candE, nativeSlot);

                    const bool rearmShortCircuit = NeedsRangeRecheck(fe);
                    if (actualHeavyLos && !rearmShortCircuit) {
                        ++losChecksThisCycle;
                        ++outTel.LosChecks;
                        ++unitHeavyLosUsed;
                    }

                    if (actualHeavyLos && rearmShortCircuit) {
                        if (f.UsesPassengerWeapon) continue;
                        if (!outTel.TryProbe()) break;
                        const bool inRangeAndLos = ops.IsCloseEnough(f, candE, nativeSlot);
                        ++losChecksThisCycle;
                        ++outTel.LosChecks;
                        ++unitHeavyLosUsed;
                        if (!inRangeAndLos) {
                            fe = FireError::RANGE;
                        }
                    }

                    if (IsFireErrorAcceptable(fe, f.IsMoving)) {
                        if (ops.AssignTarget(f, candE, cand.EnemyIdx, actualWi)) {
                            if (recordAutoCooldown) {
                                FireControlState::RecordAutoRetarget(f.UniqueId, currentFrame, autoCooldownPadFrames);
                            }
                            ++outTel.Retargets;
                            if (!isDirect) {
                                ++outTel.SpecialOrders;
                            }
                            committedIdx = cand.EnemyIdx;
                            committedDmg = effShotDmg;
                            committedWpnIdx = actualWi;
                            dispatched = true;
                            break;
                        }
                    } else if (actualHeavyLos && IsFireErrorHardBlocked(fe)) {
                        ++outTel.LosBlocked;
                        ctx.RecordLosBlocked(f.UniqueId, f.Coord, candE.UniqueId, candE.Coord, currentFrame);
                    }
                }
            }

            if (!dispatched) {
                if (f.CurTargetInvuln || f.CurTargetLosBlocked || choice.MustClearCurrent) {
                    ops.CeaseFire(f);
                    ++outTel.CeaseFires;
                } else if (!choice.CurTargetInvalid && curIdx >= 0) {
                    committedIdx = curIdx;
                    committedDmg = choice.CurShotDmg;
                    committedWpnIdx = choice.CurWpnIdx;
                }
            }
        }

        if (committedIdx >= 0) {
            if (isDirect) {
                commitDirect(f, committedIdx, committedWpnIdx, committedDmg);
            } else {
                CommitSpecialChannelTarget(ctx, f, committedIdx, committedWpnIdx);
            }
        }
    };

    auto processSingleUnitImmediate = [&](int16_t friendIdx) noexcept {
        FriendSnap& f = ctx.Friends[friendIdx];
        const int curIdx = f.CurEnemyIdx;
        const bool isDirect = (f.ActiveChannel == ChannelBits::Direct);

        if (f.HardLocked) {
            if (curIdx >= 0) {
                if (isDirect) {
                    double s = 0.0, dmg = 0.0;
                    int8_t wi = 0;
                    if (ScoreFriendVsEnemyBase(ctx, f, ctx.Enemies[curIdx], false, s, dmg, wi)) {
                        if (IsSevereAoeFriendlyFire(ctx, f, curIdx, wi, s)) {
                            ops.CeaseFire(f);
                            ++outTel.CeaseFires;
                        } else {
                            commitDirect(f, curIdx, wi, dmg);
                        }
                    }
                } else {
                    CachedVerses tmpCv{};
                    bool tmpHaveCv = false;
                    const int8_t lockWi = (f.ActiveChannel == ChannelBits::Control)
                        ? PredictDualWeaponIndex(f, ctx.Enemies[curIdx], tmpCv, tmpHaveCv)
                        : 0;
                    CommitSpecialChannelTarget(ctx, f, curIdx, (lockWi >= 0) ? lockWi : 0);
                }
            }
            return;
        }

        tryLazyLosProbe(f);

        const bool probesExhausted = (outTel.EngineProbes >= solver_cfg::kMaxEngineProbesPerCycle);
        const bool ordersExhausted = (outTel.Retargets >= maxOrdersPerFrame);
        if constexpr (!requires { ops.RecordChoice(friendIdx, TargetChoiceResult{}); }) {
            if (probesExhausted || ordersExhausted) {
                if (f.CurTargetInvuln || f.CurTargetLosBlocked) {
                    ops.CeaseFire(f);
                    ++outTel.CeaseFires;
                } else if (curIdx >= 0) {
                    if (isDirect) {
                        const EnemySnap& curE = ctx.Enemies[curIdx];
                        double curS = -1.0, curDmg = 0.0;
                        int8_t curWi = 0;
                        if (ScoreFriendVsEnemyBase(ctx, f, curE, curE.AlreadyLethal, curS, curDmg, curWi)) {
                            if (f.Weapons[curWi].IsAoe && IsSevereAoeFriendlyFire(ctx, f, curIdx, curWi, curS)) {
                                ops.CeaseFire(f);
                                ++outTel.CeaseFires;
                            } else if (!curE.AlreadyLethal && curDmg > 0.0) {
                                commitDirect(f, curIdx, curWi, curDmg);
                            }
                        }
                    } else {
                        CachedVerses tmpCv{};
                        bool tmpHaveCv = false;
                        const int8_t curWi = (f.ActiveChannel == ChannelBits::Control)
                            ? PredictDualWeaponIndex(f, ctx.Enemies[curIdx], tmpCv, tmpHaveCv)
                            : 0;
                        if (curWi >= 0) {
                            double curS = -1.0;
                            if (ReevaluateSpecialCandidateForWeapon(ctx, f, curIdx, curWi, curS)) {
                                CommitSpecialChannelTarget(ctx, f, curIdx, curWi);
                            }
                        }
                    }
                } else if (probesExhausted && ctx.EnemyCount > 0) {
                    outTel.BudgetHit = true;
                }
                return;
            }
        }

        const bool inAutoCooldown = FireControlState::IsInAutoRetargetCooldown(f.UniqueId, currentFrame);
        const TargetChoiceResult choice = isDirect
            ? SelectBestTargetForFriend(ctx, f, inAutoCooldown)
            : SelectBestTargetForSpecialChannel(ctx, f, inAutoCooldown);
        outTel.LosMemoSkips += choice.LosMemoSkips;
        if constexpr (requires { ops.RecordChoice(friendIdx, choice); }) {
            ops.RecordChoice(friendIdx, choice);
        }
        dispatchCandidates(f, choice);
    };

    for (int oi = 0; oi < ctx.FriendCount; ++oi) {
        processSingleUnitImmediate(ctx.FriendOrder[oi]);
    }
}

} // namespace sfc
