#include "solver/fire_control_solver.h"

#include "bridge/ares_interop.h"
#include "bridge/logger.h"
#include "bridge/mp_b3_transport.h"
#include "control/fire_control_state.h"
#include "control/order_dispatcher.h"
#include "solver/battlefield_snapshot.h"
#include "solver/cease_fire_guard.h"
#include "solver/damage_matrix_cache.h"
#include "solver/decision_snapshot.h"
#include "solver/shooter_builder.h"
#include "solver/solver_context.h"
#include "solver/solver_pipeline.h"
#include "solver/special_channels.h"
#include "solver/target_scoring.h"
#include "solver/unit_profile_cache.h"

#include <BulletClass.h>
#include <CaptureManagerClass.h>
#include <HouseClass.h>
#include <ObjectClass.h>
#include <RulesClass.h>
#include <SessionClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <TemporalClass.h>
#include <WarheadTypeClass.h>

#include <cstdio>
#include <cstring>
#include <windows.h>

#ifndef SFC_AUTO_EDITION
#define SFC_AUTO_EDITION 0
#endif

namespace sfc {
namespace {

SolverContext g_ctx{};
SolverContext g_snapCtx{};
SnapshotBuffer g_snapBuf{};
int           g_lastSolveFrame = -999;
uint32_t      g_solveCycleSeq  = 0u;
LARGE_INTEGER g_qpcFreq{};
#if !SFC_AUTO_EDITION
constexpr double   kPerfSpikeThresholdUs  = 5000.0; // Log rare >= 5 ms slow frames in Debug edition
constexpr uint32_t kMaxPerfSpikesPerMatch = 10u;
uint32_t           g_perfSpikeCount       = 0u;
#endif

bool IsAllowedActivePlayerSession() noexcept {
    // Never run local solver/guard during replay playback (Hook E still replays recorded B3 packets).
    if (MpB3Transport::IsReplayPlayback()) {
        return false;
    }
    // Allow Singleplayer (direct Track 1) and Multiplayer (synchronized Route B3);
    // Observers and defeated players NEVER run local solver or transmit packets (they still execute Hook E in sync).
    if (!SessionClass::IsSingleplayer() && !SessionClass::IsMultiplayer()) {
        return false;
    }
    if (MpB3Transport::IsLocalSpectatorOrDefeated()) {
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
        const bool isSpecial = (f.ActiveChannel != ChannelBits::Direct);
        return OrderDispatcher::AssignTargetSilent(f.Ptr, e.Ptr, f.IsMoving, isSpecial);
    }
    void CeaseFire(const FriendSnap& f) const noexcept {
        OrderDispatcher::CeaseFireSilent(f.Ptr, CeaseFireReason::SolverClear);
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
    g_solveCycleSeq  = 0u;
#if !SFC_AUTO_EDITION
    g_perfSpikeCount = 0u;
#endif
    DamageMatrixCache::Reset();
    UnitProfileCache::Reset();
}

void FireControlSolver::LogMatchPerfSummary(const char* reason) noexcept {
#if !SFC_AUTO_EDITION
    const auto& st = FireControlState::GetStats();
    if (st.TotalSolveCycles == 0u && st.GuardTicks == 0u) {
        return;
    }

    const auto& dc = DamageMatrixCache::GetStats();
    const double hitRate = (dc.Hits + dc.Misses > 0u)
        ? (100.0 * static_cast<double>(dc.Hits) / static_cast<double>(dc.Hits + dc.Misses))
        : 0.0;
    const double avgSolveUs = (st.TotalSolveCycles > 0u)
        ? (st.TotalSolveUs / static_cast<double>(st.TotalSolveCycles))
        : 0.0;
    const double actAvgUs = (st.ActiveSolveCycles > 0u)
        ? (st.ActiveSolveUs / static_cast<double>(st.ActiveSolveCycles))
        : 0.0;
    const double guardAvgUs = (st.GuardTicks > 0u)
        ? (st.TotalGuardUs / static_cast<double>(st.GuardTicks))
        : 0.0;

    Logger::Log(
        "[PERF-SUMMARY] Reason=%s LastF=%d Mode=%d | Cycles=%u Avg=%.1fus Max=%.1fus | ActCycles=%u ActAvg=%.1fus ActMax=%.1fus | Guard(N=%u Avg=%.1fus Max=%.1fus) | Spikes(>=5ms)=%u",
        reason ? reason : "Unknown",
        st.LastCycleFrame,
        static_cast<int>(FireControlState::GetMode()),
        st.TotalSolveCycles,
        avgSolveUs,
        st.MaxSolveUs,
        st.ActiveSolveCycles,
        actAvgUs,
        st.ActiveMaxSolveUs,
        st.GuardTicks,
        guardAvgUs,
        st.MaxGuardUs,
        g_perfSpikeCount);

    Logger::Log(
        "[PERF-SUMMARY][DETAIL] Retargets=%u(Moving=%u Spec=%u) Cease=%u LOS=%u(Blk=%u MemoSkip=%u) Probes=%u BudgetHit=%u | DmgCache(E=%u H=%llu M=%llu %.1f%%) Profiles=%u | Hist(<50,<100,<200,<400,<800,<1600,<3200,>=3200)=%u,%u,%u,%u,%u,%u,%u,%u",
        st.TotalSilentRetargets,
        st.TotalMovingRetargets,
        st.TotalSpecialChannelOrders,
        st.TotalCeaseFireBreaks,
        st.TotalLosChecks,
        st.TotalLosBlocked,
        st.TotalLosMemoSkips,
        st.TotalEngineProbes,
        st.EngineBudgetHitCycles,
        dc.Entries,
        static_cast<unsigned long long>(dc.Hits),
        static_cast<unsigned long long>(dc.Misses),
        hitRate,
        UnitProfileCache::GetEntryCount(),
        st.SolveHist[0], st.SolveHist[1], st.SolveHist[2], st.SolveHist[3],
        st.SolveHist[4], st.SolveHist[5], st.SolveHist[6], st.SolveHist[7]);
#else
    (void)reason;
#endif
}

void FireControlSolver::Tick(int currentFrame) noexcept {
    if (!IsAllowedActivePlayerSession()) {
        return;
    }
    const FireControlMode mode = FireControlState::GetMode();
    if (mode == FireControlMode::Off) {
        return;
    }

    const bool isMp = SessionClass::IsMultiplayer();
    if (isMp) {
        // Align MP guard + solver submission to engine Process_Send_Period (Frame % FrameSendRate == 0)
        // and skip Frame 0 or incompatible protocol sessions so B3 packets never pre-occupy OutList
        // between send ticks while players micro large armies.
        if (MpB3Transport::IsProtocolBlocked() || !MpB3Transport::IsCombatSendFrame(currentFrame)) {
            return;
        }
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
#if !SFC_AUTO_EDITION
        if (guardUs >= kPerfSpikeThresholdUs) {
            ++g_perfSpikeCount;
            if (g_perfSpikeCount <= kMaxPerfSpikesPerMatch) {
                Logger::Log("[PERF-SPIKE][GUARD] F=%d GuardUs=%.1f Technos=%d Mode=%d",
                    currentFrame, guardUs, TechnoClass::Array.Count, static_cast<int>(mode));
            }
        }
#endif
    }

    // In MP under MULTI_E_COMP with FrameSendRate >= 3 (e.g. CnCNet ProtocolZero SendRate=3 or LAN SendRate=5),
    // every send frame already throttles cadence; avoid superimposing kSolveIntervalFrames=4 on SendRate=3
    // (which would skip every second send frame and degrade cadence to 6 frames).
    const int minSolveInterval = (isMp && SessionClass::Instance.CommProtocol == COMM_PROTOCOL_MULTI_E_COMP &&
                                  SessionClass::Instance.FrameSendRate >= 3)
        ? SessionClass::Instance.FrameSendRate
        : kSolveIntervalFrames;
    if (currentFrame >= g_lastSolveFrame && (currentFrame - g_lastSolveFrame) < minSolveInterval) {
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
#if !SFC_AUTO_EDITION
            if (cycleUs >= kPerfSpikeThresholdUs) {
                ++g_perfSpikeCount;
                if (g_perfSpikeCount <= kMaxPerfSpikesPerMatch) {
                    Logger::Log("[PERF-SPIKE][SNAPSHOT] F=%d CycleUs=%.1f Technos=%d Allies=%d Bullets=%d",
                        currentFrame, cycleUs, TechnoClass::Array.Count, g_ctx.AllyCount, BulletClass::Array.Count);
                }
            }
#endif
        }
        return;
    }

    // Step 2: Shooter filtering, channel routing, weapon pre-resolution, HardLock & priority sort
    const ShooterBuildSummary buildSummary =
        BuildFriendShootersAndSort(g_ctx, pPlayer, pRules, currentFrame, mode);

    // Step 3 & Step 4: Pure-data scoring (Direct + Special Channels), budgeted LOS + fallback & silent dispatch
    const int orderLimit = isMp
        ? MpB3Transport::kMaxRetargetPerFrame
        : OrderDispatcher::kMaxOrdersPerFrame;
    const int autoCooldownPad = isMp ? SessionClass::Instance.MaxAhead : 0;
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(g_ctx, currentFrame, orderLimit, LiveEngineOps{}, tel, true, autoCooldownPad, g_solveCycleSeq++);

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
#if !SFC_AUTO_EDITION
        if (cycleUs >= kPerfSpikeThresholdUs) {
            ++g_perfSpikeCount;
            if (g_perfSpikeCount <= kMaxPerfSpikesPerMatch) {
                Logger::Log(
                    "[PERF-SPIKE][SOLVE] F=%d CycleUs=%.1f Friends=%d Enemies=%d Allies=%d Bullets=%d Probes=%d Los=%u(Blk=%u) Retargets=%d BudgetHit=%d",
                    currentFrame, cycleUs, g_ctx.FriendCount, g_ctx.EnemyCount, g_ctx.AllyCount,
                    BulletClass::Array.Count, tel.EngineProbes, tel.LosChecks, tel.LosBlocked,
                    tel.Retargets, tel.BudgetHit ? 1 : 0);
            }
        }
#endif
    }
}

bool FireControlSolver::ExportDecisionSnapshot(const char* trigger, int currentFrame) noexcept {
    if (!IsAllowedActivePlayerSession()) {
        return false;
    }
    HouseClass* pPlayer = HouseClass::CurrentPlayer;
    RulesClass* pRules = RulesClass::Instance;
    if (!pPlayer || !pRules) {
        return false;
    }

    // Export using AllUnits if mode is Off so F9 always captures actionable battlefield decisions
    const FireControlMode liveMode = FireControlState::GetMode();
    const FireControlMode snapMode = (liveMode == FireControlMode::Off) ? FireControlMode::AllUnits : liveMode;

    g_snapCtx.ResetAll();
    std::memcpy(g_snapCtx.LosMemo, g_ctx.LosMemo, sizeof(g_snapCtx.LosMemo));
    g_snapBuf.Reset();
    g_snapBuf.Frame = currentFrame;
    g_snapBuf.MaxOrdersPerFrame = OrderDispatcher::kMaxOrdersPerFrame;
    std::strncpy(g_snapBuf.Trigger, trigger ? trigger : "F9", sizeof(g_snapBuf.Trigger) - 1);
    const auto& ares = AresInterop::GetStatus();
    std::snprintf(g_snapBuf.RulesLabel, sizeof(g_snapBuf.RulesLabel), "Live_%s_0x%08X",
                  ares.VersionLabel ? ares.VersionLabel : "Ares", ares.PeTimestamp);

    BuildBattlefieldSnapshot(g_snapCtx, pPlayer, pRules);
    if (g_snapCtx.EnemyCount == 0) {
        Logger::Log("[SNAPSHOT] Skipped at Frame=%d (no visible enemies).", currentFrame);
        return false;
    }
    BuildFriendShootersAndSort(g_snapCtx, pPlayer, pRules, currentFrame, snapMode, false);

    // Record warhead dictionary, unit names, SelfAllyIdx, InAutoCooldown & pre-Step-4 CurTargetLosBlocked
    if (g_snapCtx.RangeParams.RadSiteWarhead) {
        g_snapBuf.RegisterWarhead(g_snapCtx.RangeParams.RadSiteWarhead, g_snapCtx.RangeParams.RadSiteWarhead->ID);
    }
    for (int i = 0; i < g_snapCtx.EnemyCount; ++i) {
        const EnemySnap& e = g_snapCtx.Enemies[i];
        const char* id = (e.Type && e.Type->ID[0]) ? e.Type->ID : "ENEMY";
        std::strncpy(g_snapBuf.EnemyNames[i], id, sizeof(g_snapBuf.EnemyNames[i]) - 1);
    }
    for (int i = 0; i < g_snapCtx.FriendCount; ++i) {
        const FriendSnap& f = g_snapCtx.Friends[i];
        const char* id = (f.Type && f.Type->ID[0]) ? f.Type->ID : "FRIEND";
        std::strncpy(g_snapBuf.FriendNames[i], id, sizeof(g_snapBuf.FriendNames[i]) - 1);
        g_snapBuf.InAutoCooldown[i] = FireControlState::IsInAutoRetargetCooldown(f.UniqueId, currentFrame);
        g_snapBuf.PreCurTargetLosBlocked[i] = f.CurTargetLosBlocked;
        g_snapBuf.SelfAllyIdx[i] = -1;
        for (int ai = 0; ai < g_snapCtx.AllyCount; ++ai) {
            if (g_snapCtx.Allies[ai].Ptr == f.Ptr) {
                g_snapBuf.SelfAllyIdx[i] = static_cast<int16_t>(ai);
                break;
            }
        }
        for (uint8_t wi = 0; wi < f.WeaponCount && wi < 2; ++wi) {
            if (f.Weapons[wi].Warhead) {
                g_snapBuf.RegisterWarhead(f.Weapons[wi].Warhead, f.Weapons[wi].Warhead->ID);
            }
        }
    }
    g_snapBuf.CollectVersesTable(g_snapCtx);

    // Dry-run Step 3+4 with read-only engine queries (ZERO gameplay orders, recordAutoCooldown=false)
    RecordingDryRunOps<LiveEngineOps> recOps{ &g_snapCtx, &g_snapBuf, LiveEngineOps{} };
    RunSolveAndDispatch(g_snapCtx, currentFrame, g_snapBuf.MaxOrdersPerFrame, recOps, g_snapBuf.Telemetry, false);

    char outName[128]{};
    std::snprintf(outName, sizeof(outName), "SmartFireControl_snapshot_f%d.json", currentFrame);
    FILE* fp = std::fopen(outName, "wb");
    if (!fp) {
        Logger::Log("[SNAPSHOT] Failed to open '%s' for writing.", outName);
        return false;
    }
    const bool ok = WriteDecisionSnapshotJson(fp, g_snapCtx, g_snapBuf);
    std::fclose(fp);
    Logger::Log("[SNAPSHOT] Exported '%s' (Friends=%d Enemies=%d Allies=%d Warheads=%d Verses=%d Probes=%d Retargets=%d Cease=%d)",
                outName, g_snapCtx.FriendCount, g_snapCtx.EnemyCount, g_snapCtx.AllyCount,
                g_snapBuf.WarheadCount, g_snapBuf.VersesCount, g_snapBuf.ProbeCount,
                g_snapBuf.Telemetry.Retargets, g_snapBuf.Telemetry.CeaseFires);
    return ok;
}

} // namespace sfc
