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

    // High-load stale entry compaction (O(1) scalar skip under normal load)
    FireControlState::MaybePruneStaleEntries(currentFrame);

    LARGE_INTEGER t0{}, t1{};
    QueryPerformanceCounter(&t0);

    HouseClass* pPlayer = HouseClass::CurrentPlayer;
    RulesClass* pRules = RulesClass::Instance;

    // Step 0 & Step 1: Battlefield snapshot, in-flight bullet ledger, enemy tiering & AllocHp init
    BuildBattlefieldSnapshot(g_ctx, pPlayer, pRules);

    // Step 2: Shooter filtering, channel routing, weapon pre-resolution, HardLock & priority sort
    const ShooterBuildSummary buildSummary =
        BuildFriendShootersAndSort(g_ctx, pPlayer, pRules, currentFrame, mode);

    // Step 3 & Step 4: Pure-data scoring (Direct + Special Channels), budgeted LOS + fallback & silent dispatch
    int retargetsThisCycle = 0;
    int losChecksThisCycle = 0;
    uint32_t cycleLosChecks = 0;
    uint32_t cycleLosBlocked = 0;
    uint32_t cycleSpecialOrders = 0;
    const uint32_t staggerBucket = static_cast<uint32_t>(currentFrame >> 2) % 3u;

    for (int oi = 0; oi < g_ctx.FriendCount; ++oi) {
        FriendSnap& f = g_ctx.Friends[g_ctx.FriendOrder[oi]];
        const int curIdx = f.CurEnemyIdx;
        const bool isDirect = (f.ActiveChannel == ChannelBits::Direct);

        // Hard-locked units keep their target and reserve their volley / control slot
        if (f.HardLocked) {
            if (curIdx >= 0) {
                if (isDirect) {
                    double s = 0.0, dmg = 0.0;
                    int8_t wi = 0;
                    if (ScoreFriendVsEnemyBase(g_ctx, f, g_ctx.Enemies[curIdx], false, s, dmg, wi)) {
                        DeductEnemyAllocHp(g_ctx.Enemies[curIdx], dmg);
                        if (f.Weapons[wi].IsAoe) {
                            DeductAoeSplashAllocHp(g_ctx, f.Weapons[wi], curIdx);
                        }
                    }
                } else {
                    const EnemySnap& curE = g_ctx.Enemies[curIdx];
                    int8_t lockWi = 0;
                    if (f.WeaponCount == 2 && (curE.IsInAir ? f.Weapons[1].CanAA : (!f.Weapons[0].CanAG && f.Weapons[1].CanAG))) {
                        lockWi = 1;
                    }
                    CommitSpecialChannelTarget(g_ctx, f, curIdx, lockWi);
                }
            }
            continue;
        }

        // Staggered lazy LOS probe on current target to break cliff/wall firing deadlocks
        if (curIdx >= 0 && f.NeedsObstacleFallback && f.RearmLeft == 0 && !f.IsMoving &&
            losChecksThisCycle < solver_cfg::kMaxLosChecksPerCycle &&
            ((f.UniqueId & 0xFFu) % 3u) == staggerBucket) {
            TechnoClass* pCurPtr = g_ctx.Enemies[curIdx].Ptr;
            const int curWpnIdx = f.Ptr->SelectWeapon(pCurPtr);
            const FireError curFe = f.Ptr->GetFireError(pCurPtr, curWpnIdx, true);
            ++losChecksThisCycle;
            ++cycleLosChecks;
            if (IsFireErrorHardBlocked(curFe)) {
                f.CurTargetLosBlocked = true;
                ++cycleLosBlocked;
            }
        }

        const bool inAutoCooldown = FireControlState::IsInAutoRetargetCooldown(f.UniqueId, currentFrame);
        const TargetChoiceResult choice = isDirect
            ? SelectBestTargetForFriend(g_ctx, f, inAutoCooldown)
            : SelectBestTargetForSpecialChannel(g_ctx, f, inAutoCooldown);

        if (choice.CandCount == 0) {
            if (f.CurTargetInvuln || choice.ShouldCeaseSevereAoeFf || choice.ShouldCeaseSpecialGuard || f.CurTargetLosBlocked) {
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

        // Step 4: Budgeted GetFireError(..., true) verification with Top-3 fallback + silent dispatch
        int committedIdx = -1;
        double committedDmg = 0.0;
        int8_t committedWpnIdx = 0;

        if (choice.Cands[0].EnemyIdx == curIdx && !f.CurTargetLosBlocked) {
            committedIdx = curIdx;
            committedDmg = choice.Cands[0].ShotDmg;
            committedWpnIdx = choice.Cands[0].WeaponIdx;
        } else {
            bool dispatched = false;
            if (retargetsThisCycle < OrderDispatcher::kMaxOrdersPerFrame) {
                for (int ci = 0; ci < choice.CandCount; ++ci) {
                    const TargetCand& cand = choice.Cands[ci];
                    if (cand.EnemyIdx == curIdx && !f.CurTargetLosBlocked) {
                        committedIdx = curIdx;
                        committedDmg = cand.ShotDmg;
                        committedWpnIdx = cand.WeaponIdx;
                        dispatched = true;
                        break;
                    }
                    TechnoClass* pCandPtr = g_ctx.Enemies[cand.EnemyIdx].Ptr;
                    if (!isDirect && !VerifySpecialChannelNativeGate(f, pCandPtr)) {
                        continue;
                    }
                    const bool heavyLos = f.Weapons[cand.WeaponIdx].SubjectToObstacles;
                    if (heavyLos && losChecksThisCycle >= solver_cfg::kMaxLosChecksPerCycle) {
                        break;
                    }
                    const int wIdx = f.Ptr->SelectWeapon(pCandPtr);
                    const FireError fe = f.Ptr->GetFireError(pCandPtr, wIdx, true);
                    if (heavyLos) {
                        ++losChecksThisCycle;
                        ++cycleLosChecks;
                    }
                    if (IsFireErrorAcceptable(fe, f.IsMoving)) {
                        if (OrderDispatcher::AssignTargetSilent(f.Ptr, pCandPtr, f.IsMoving)) {
                            FireControlState::RecordAutoRetarget(f.UniqueId, currentFrame);
                            ++retargetsThisCycle;
                            if (!isDirect) {
                                ++cycleSpecialOrders;
                            }
                            committedIdx = cand.EnemyIdx;
                            committedDmg = cand.ShotDmg;
                            committedWpnIdx = cand.WeaponIdx;
                            dispatched = true;
                            break;
                        }
                    } else if (heavyLos && IsFireErrorHardBlocked(fe)) {
                        ++cycleLosBlocked;
                    }
                }
            }

            if (!dispatched) {
                if (f.CurTargetInvuln || f.CurTargetLosBlocked || choice.ShouldCeaseSpecialGuard) {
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
        }
    }
}

} // namespace sfc
