#include "solver/fire_control_solver.h"

#include "control/fire_control_state.h"
#include "control/order_dispatcher.h"
#include "solver/battlefield_snapshot.h"
#include "solver/cease_fire_guard.h"
#include "solver/damage_matrix_cache.h"
#include "solver/shooter_builder.h"
#include "solver/solver_context.h"
#include "solver/special_channels.h"
#include "solver/target_scoring.h"
#include "solver/unit_profile_cache.h"

#include <CaptureManagerClass.h>
#include <HouseClass.h>
#include <ObjectClass.h>
#include <RulesClass.h>
#include <SessionClass.h>
#include <TechnoClass.h>
#include <TemporalClass.h>

#include <windows.h>

namespace sfc {
namespace {

SolverContext g_ctx{};
int           g_lastSolveFrame = -999;
LARGE_INTEGER g_qpcFreq{};

bool IsAllowedSingleplayer() noexcept {
    if (!SessionClass::IsSingleplayer()) {
        return false;
    }
    if (!HouseClass::CurrentPlayer || HouseClass::IsCurrentPlayerObserver()) {
        return false;
    }
    return true;
}

bool IsFireErrorAcceptable(FireError fe, bool isMoving) noexcept {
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

bool IsFireErrorHardBlocked(FireError fe) noexcept {
    return fe == FireError::RANGE || fe == FireError::ILLEGAL || fe == FireError::CANT;
}

// Maps an engine SelectWeapon slot back to f.Weapons[0..WeaponCount-1], preserving passenger proxy semantics.
int8_t ResolveNativeWeaponIndex(const FriendSnap& f, int nativeSlot) noexcept {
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

// Single-target native Step 4 safety verification for special channels (never called inside Step 3!)
bool VerifySpecialChannelNativeGate(const FriendSnap& f, TechnoClass* pCand) noexcept {
    if (!pCand) {
        return false;
    }
    if (f.ActiveChannel == ChannelBits::MindControl) {
        return f.Ptr->CaptureManager && f.Ptr->CaptureManager->CanCapture(pCand);
    }
    if (f.ActiveChannel == ChannelBits::Temporal) {
        return !f.Ptr->TemporalImUsing || f.Ptr->TemporalImUsing->CanWarpTarget(pCand);
    }
    return true;
}

int LatencyHistBucket(double us) noexcept {
    if (us < 50.0)   return 0;
    if (us < 100.0)  return 1;
    if (us < 200.0)  return 2;
    if (us < 400.0)  return 3;
    if (us < 800.0)  return 4;
    if (us < 1600.0) return 5;
    if (us < 3200.0) return 6;
    return 7;
}

} // namespace

void FireControlSolver::ResetMatch() noexcept {
    g_ctx.ResetAll();
    g_lastSolveFrame = -999;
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

    // SelectedOnly empty-selection fast early exit (keeps HUD fresh & avoids scanning battlefield when idle)
    if (mode == FireControlMode::SelectedOnly && ObjectClass::CurrentObjects.Count == 0) {
        auto& st = FireControlState::Stats();
        st.LastCycleFrame = currentFrame;
        st.LastCycleManaged = 0;
        st.LastCycleMovingFire = 0;
        st.LastCycleSkippedManual = 0;
        st.LastCycleUs = 0.0;
        return;
    }

    if (g_qpcFreq.QuadPart == 0) {
        QueryPerformanceFrequency(&g_qpcFreq);
    }

    // 1-frame ultra-fast ceasefire guard runs EVERY frame (before 4-frame full-solve cadence)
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

    // Include state-table compaction inside QPC measurement so periodic maintenance spikes are observable
    LARGE_INTEGER t0{}, t1{};
    QueryPerformanceCounter(&t0);

    FireControlState::MaybePruneStaleEntries(currentFrame);

    HouseClass* pPlayer = HouseClass::CurrentPlayer;
    RulesClass* pRules = RulesClass::Instance;

    // Step 0 & Step 1: Battlefield snapshot, in-flight bullet ledger, enemy tiering & AllocHp init
    BuildBattlefieldSnapshot(g_ctx, pPlayer, pRules);

    // No visible non-invulnerable enemies: early exit (1-frame Guard already handled invulnerable shells above)
    if (g_ctx.EnemyCount == 0) {
        QueryPerformanceCounter(&t1);
        auto& st = FireControlState::Stats();
        st.LastCycleFrame = currentFrame;
        st.LastCycleManaged = 0;
        st.LastCycleMovingFire = 0;
        st.LastCycleSkippedManual = 0;
        if (g_qpcFreq.QuadPart > 0) {
            const double cycleUs =
                static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e6 / static_cast<double>(g_qpcFreq.QuadPart);
            st.LastCycleUs = cycleUs;
            ++st.TotalSolveCycles;
            st.TotalSolveUs += cycleUs;
            if (cycleUs > st.MaxSolveUs) {
                st.MaxSolveUs = cycleUs;
            }
        }
        return;
    }

    // Step 2: Shooter filtering, channel routing, weapon pre-resolution, HardLock & priority sort
    const ShooterBuildSummary buildSummary =
        BuildFriendShootersAndSort(g_ctx, pPlayer, pRules, currentFrame, mode);

    // Step 3 & Step 4: Pure-data scoring (Direct + Special Channels), budgeted LOS + fallback & silent dispatch
    int retargetsThisCycle = 0;
    int losChecksThisCycle = 0;
    int lazyLosChecksThisCycle = 0;
    int engineProbesThisCycle = 0;
    bool budgetHitThisCycle = false;
    uint32_t cycleLosChecks = 0;
    uint32_t cycleLosBlocked = 0;
    uint32_t cycleLosMemoSkips = 0;
    uint32_t cycleSpecialOrders = 0;
    const uint32_t staggerBucket = static_cast<uint32_t>(currentFrame >> 2) % 3u;

    for (int oi = 0; oi < g_ctx.FriendCount; ++oi) {
        FriendSnap& f = g_ctx.Friends[g_ctx.FriendOrder[oi]];
        const int curIdx = f.CurEnemyIdx;
        const bool isDirect = (f.ActiveChannel == ChannelBits::Direct);

        // Hard-locked units keep their target and reserve their volley / control slot
        // (except severe friendly fire against low-value fodder on an AOE charge weapon).
        if (f.HardLocked) {
            if (curIdx >= 0) {
                if (isDirect) {
                    double s = 0.0, dmg = 0.0;
                    int8_t wi = 0;
                    if (ScoreFriendVsEnemyBase(g_ctx, f, g_ctx.Enemies[curIdx], false, s, dmg, wi)) {
                        if (IsSevereAoeFriendlyFire(g_ctx, f, curIdx, wi, s)) {
                            OrderDispatcher::CeaseFireSilent(f.Ptr);
                        } else {
                            DeductEnemyAllocHp(g_ctx.Enemies[curIdx], dmg);
                            if (f.Weapons[wi].IsAoe) {
                                DeductAoeSplashAllocHp(g_ctx, f.Weapons[wi], curIdx);
                            }
                        }
                    }
                } else {
                    CachedVerses tmpCv{};
                    bool tmpHaveCv = false;
                    const int8_t lockWi = (f.ActiveChannel == ChannelBits::Control)
                        ? PredictDualWeaponIndex(f, g_ctx.Enemies[curIdx], tmpCv, tmpHaveCv)
                        : 0;
                    CommitSpecialChannelTarget(g_ctx, f, curIdx, (lockWi >= 0) ? lockWi : 0);
                }
            }
            continue;
        }

        // Staggered lazy LOS probe on current target to break cliff/wall firing deadlocks
        if (curIdx >= 0 && f.NeedsObstacleFallback && f.RearmLeft == 0 && !f.IsMoving && !f.CurTargetLosBlocked &&
            lazyLosChecksThisCycle < solver_cfg::kMaxLazyLosChecksPerCycle &&
            losChecksThisCycle < solver_cfg::kMaxLosChecksPerCycle &&
            engineProbesThisCycle < solver_cfg::kMaxEngineProbesPerCycle &&
            ((f.UniqueId & 0xFFu) % 3u) == staggerBucket) {
            const EnemySnap& curE = g_ctx.Enemies[curIdx];
            const int curWpnIdx = f.Ptr->SelectWeapon(curE.Ptr);
            const FireError curFe = f.Ptr->GetFireError(curE.Ptr, curWpnIdx, true);
            ++lazyLosChecksThisCycle;
            ++losChecksThisCycle;
            ++engineProbesThisCycle;
            ++cycleLosChecks;
            if (IsFireErrorHardBlocked(curFe)) {
                f.CurTargetLosBlocked = true;
                ++cycleLosBlocked;
                g_ctx.RecordLosBlocked(f.UniqueId, f.Coord, curE.UniqueId, curE.Coord, currentFrame);
            }
        }

        const bool inAutoCooldown = FireControlState::IsInAutoRetargetCooldown(f.UniqueId, currentFrame);
        const TargetChoiceResult choice = isDirect
            ? SelectBestTargetForFriend(g_ctx, f, inAutoCooldown)
            : SelectBestTargetForSpecialChannel(g_ctx, f, inAutoCooldown);
        cycleLosMemoSkips += choice.LosMemoSkips;

        if (choice.CandCount == 0) {
            if (f.CurTargetInvuln || choice.MustClearCurrent || f.CurTargetLosBlocked) {
                OrderDispatcher::CeaseFireSilent(f.Ptr);
            } else if (!choice.CurTargetInvalid && curIdx >= 0) {
                if (isDirect && choice.CurShotDmg > 0.0 && f.IsReadySoon) {
                    DeductEnemyAllocHp(g_ctx.Enemies[curIdx], choice.CurShotDmg);
                    if (f.Weapons[choice.CurWpnIdx].IsAoe) {
                        DeductAoeSplashAllocHp(g_ctx, f.Weapons[choice.CurWpnIdx], curIdx);
                    }
                } else if (!isDirect) {
                    CommitSpecialChannelTarget(g_ctx, f, curIdx, choice.CurWpnIdx);
                }
            }
            continue;
        }

        // Step 4: Budgeted GetFireError(..., true) + REARM-piercing IsCloseEnough verification with Top-3 fallback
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
            if (retargetsThisCycle < OrderDispatcher::kMaxOrdersPerFrame) {
                for (int ci = 0; ci < choice.CandCount; ++ci) {
                    const TargetCand& cand = choice.Cands[ci];
                    // Always allow keeping a valid current target with zero engine calls
                    if (cand.EnemyIdx == curIdx && !f.CurTargetLosBlocked && !choice.MustClearCurrent) {
                        committedIdx = curIdx;
                        committedDmg = cand.ShotDmg;
                        committedWpnIdx = cand.WeaponIdx;
                        dispatched = true;
                        break;
                    }

                    if (engineProbesThisCycle >= solver_cfg::kMaxEngineProbesPerCycle) {
                        budgetHitThisCycle = true;
                        break;
                    }

                    const bool predHeavyLos = f.Weapons[cand.WeaponIdx].SubjectToObstacles;
                    if (predHeavyLos) {
                        const bool heavyExhausted = (losChecksThisCycle >= solver_cfg::kMaxLosChecksPerCycle);
                        const bool unitFairCap =
                            (losChecksThisCycle >= (solver_cfg::kMaxLosChecksPerCycle / 2)) &&
                            (unitHeavyLosUsed >= 1);
                        if (heavyExhausted || unitFairCap) {
                            budgetHitThisCycle = true;
                            continue; // Continue so subsequent non-obstacle candidates or current target can still pass
                        }
                    }

                    const EnemySnap& candE = g_ctx.Enemies[cand.EnemyIdx];
                    TechnoClass* pCandPtr = candE.Ptr;
                    if (!isDirect) {
                        ++engineProbesThisCycle;
                        if (!VerifySpecialChannelNativeGate(f, pCandPtr)) {
                            continue;
                        }
                    }

                    const int nativeSlot = f.Ptr->SelectWeapon(pCandPtr);
                    const int8_t actualWi = ResolveNativeWeaponIndex(f, nativeSlot);
                    if (actualWi < 0) {
                        continue;
                    }

                    double effShotDmg = cand.ShotDmg;
                    if (actualWi != cand.WeaponIdx) {
                        double reScore = -1.0;
                        bool reValid = false;
                        if (isDirect) {
                            reValid = ReevaluateDirectCandidateForWeapon(
                                g_ctx, f, cand.EnemyIdx, actualWi, candE.AlreadyLethal, reScore, effShotDmg);
                        } else {
                            reValid = ReevaluateSpecialCandidateForWeapon(
                                g_ctx, f, cand.EnemyIdx, actualWi, reScore);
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
                            budgetHitThisCycle = true;
                            continue;
                        }
                    }

                    FireError fe = f.Ptr->GetFireError(pCandPtr, nativeSlot, true);
                    ++engineProbesThisCycle;
                    if (actualHeavyLos) {
                        ++losChecksThisCycle;
                        ++cycleLosChecks;
                        ++unitHeavyLosUsed;
                    }

                    // Engine fact (techno.cpp:3069): Can_Fire returns REARM/BUSY BEFORE In_Range & cliff LOS raycast!
                    // For obstacle-sensitive weapons in cooldown, pierce REARM/BUSY with native IsCloseEnough()
                    // (which invokes In_Range + FindFirstImpenetrableObstacle directly without REARM short-circuit).
                    if (actualHeavyLos &&
                        (fe == FireError::REARM || fe == FireError::BUSY) &&
                        !f.UsesPassengerWeapon &&
                        losChecksThisCycle < solver_cfg::kMaxLosChecksPerCycle &&
                        engineProbesThisCycle < solver_cfg::kMaxEngineProbesPerCycle) {
                        const bool inRangeAndLos = f.Ptr->IsCloseEnough(pCandPtr, nativeSlot);
                        ++engineProbesThisCycle;
                        ++losChecksThisCycle;
                        ++cycleLosChecks;
                        ++unitHeavyLosUsed;
                        if (!inRangeAndLos) {
                            fe = FireError::RANGE;
                        }
                    }

                    if (IsFireErrorAcceptable(fe, f.IsMoving)) {
                        if (OrderDispatcher::AssignTargetSilent(f.Ptr, pCandPtr, f.IsMoving)) {
                            FireControlState::RecordAutoRetarget(f.UniqueId, currentFrame);
                            ++retargetsThisCycle;
                            if (!isDirect) {
                                ++cycleSpecialOrders;
                            }
                            committedIdx = cand.EnemyIdx;
                            committedDmg = effShotDmg;
                            committedWpnIdx = actualWi;
                            dispatched = true;
                            break;
                        }
                    } else if (actualHeavyLos && IsFireErrorHardBlocked(fe)) {
                        ++cycleLosBlocked;
                        g_ctx.RecordLosBlocked(f.UniqueId, f.Coord, candE.UniqueId, candE.Coord, currentFrame);
                    }
                }
            }

            if (!dispatched) {
                if (f.CurTargetInvuln || f.CurTargetLosBlocked || choice.MustClearCurrent) {
                    OrderDispatcher::CeaseFireSilent(f.Ptr);
                } else if (!choice.CurTargetInvalid && curIdx >= 0) {
                    committedIdx = curIdx;
                    committedDmg = choice.CurShotDmg;
                    committedWpnIdx = choice.CurWpnIdx;
                }
            }
        }

        if (committedIdx >= 0) {
            if (isDirect) {
                if (committedDmg > 0.0 && f.IsReadySoon) {
                    DeductEnemyAllocHp(g_ctx.Enemies[committedIdx], committedDmg);
                    if (f.Weapons[committedWpnIdx].IsAoe) {
                        DeductAoeSplashAllocHp(g_ctx, f.Weapons[committedWpnIdx], committedIdx);
                    }
                }
            } else {
                CommitSpecialChannelTarget(g_ctx, f, committedIdx, committedWpnIdx);
            }
        }
    }

    QueryPerformanceCounter(&t1);
    auto& st = FireControlState::Stats();
    st.LastCycleFrame = currentFrame;
    st.LastCycleManaged = g_ctx.FriendCount;
    st.LastCycleMovingFire = buildSummary.MovingFireCount;
    st.LastCycleSkippedManual = buildSummary.SkippedManualCount;
    st.TotalLosChecks += cycleLosChecks;
    st.TotalLosBlocked += cycleLosBlocked;
    st.TotalEngineProbes += static_cast<uint32_t>(engineProbesThisCycle);
    if (budgetHitThisCycle) {
        ++st.EngineBudgetHitCycles;
    }
    st.TotalLosMemoSkips += cycleLosMemoSkips;
    st.TotalSpecialChannelOrders += cycleSpecialOrders;
    if (g_qpcFreq.QuadPart > 0) {
        const double cycleUs =
            static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e6 / static_cast<double>(g_qpcFreq.QuadPart);
        st.LastCycleUs = cycleUs;
        ++st.TotalSolveCycles;
        st.TotalSolveUs += cycleUs;
        if (cycleUs > st.MaxSolveUs) {
            st.MaxSolveUs = cycleUs;
        }
        if (g_ctx.FriendCount > 0) {
            ++st.ActiveSolveCycles;
            st.ActiveSolveUs += cycleUs;
            if (cycleUs > st.ActiveMaxSolveUs) {
                st.ActiveMaxSolveUs = cycleUs;
            }
            ++st.SolveHist[LatencyHistBucket(cycleUs)];
        }
    }
}

} // namespace sfc
