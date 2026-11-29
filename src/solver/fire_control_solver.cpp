#include "solver/fire_control_solver.h"

#include "control/fire_control_state.h"
#include "control/order_dispatcher.h"
#include "solver/battlefield_snapshot.h"
#include "solver/cease_fire_guard.h"
#include "solver/damage_matrix_cache.h"
#include "solver/shooter_builder.h"
#include "solver/solver_context.h"
#include "solver/solver_pipeline.h"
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

struct LiveEngineOps {
    int SelectWeapon(const FriendSnap& f, const EnemySnap& e) const noexcept {
        return f.Ptr->SelectWeapon(e.Ptr);
    }
    FireError GetFireError(const FriendSnap& f, const EnemySnap& e, int nativeSlot) const noexcept {
        return f.Ptr->GetFireError(e.Ptr, nativeSlot, true);
    }
    bool IsCloseEnough(const FriendSnap& f, const EnemySnap& e, int nativeSlot) const noexcept {
        return f.Ptr->IsCloseEnough(e.Ptr, nativeSlot);
    }
    bool VerifySpecialGate(const FriendSnap& f, const EnemySnap& e) const noexcept {
        return VerifySpecialChannelNativeGate(f, e.Ptr);
    }
    bool AssignTarget(const FriendSnap& f, const EnemySnap& e, int /*enemyIdx*/, int8_t /*weaponIdx*/) const noexcept {
        return OrderDispatcher::AssignTargetSilent(f.Ptr, e.Ptr, f.IsMoving);
    }
    void CeaseFire(const FriendSnap& f) const noexcept {
        OrderDispatcher::CeaseFireSilent(f.Ptr);
    }
};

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
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(g_ctx, currentFrame, OrderDispatcher::kMaxOrdersPerFrame, LiveEngineOps{}, tel);

    QueryPerformanceCounter(&t1);
    auto& st = FireControlState::Stats();
    st.LastCycleFrame = currentFrame;
    st.LastCycleManaged = g_ctx.FriendCount;
    st.LastCycleMovingFire = buildSummary.MovingFireCount;
    st.LastCycleSkippedManual = buildSummary.SkippedManualCount;
    st.TotalLosChecks += tel.LosChecks;
    st.TotalLosBlocked += tel.LosBlocked;
    st.TotalEngineProbes += static_cast<uint32_t>(tel.EngineProbes);
    if (tel.BudgetHit) {
        ++st.EngineBudgetHitCycles;
    }
    st.TotalLosMemoSkips += tel.LosMemoSkips;
    st.TotalSpecialChannelOrders += tel.SpecialOrders;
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
