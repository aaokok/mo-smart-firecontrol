#include "bridge/ares_interop.h"
#include "bridge/config.h"
#include "bridge/logger.h"
#include "bridge/mp_b3_transport.h"
#include "control/fire_control_state.h"
#include "solver/damage_matrix_cache.h"
#include "solver/fire_control_solver.h"
#include "solver/unit_profile_cache.h"

#include <BulletClass.h>
#include <CaptureManagerClass.h>
#include <CommandClass.h>
#include <Drawing.h>
#include <EventClass.h>
#include <FootClass.h>
#include <Fundamentals.h>
#include <HouseClass.h>
#include <HouseTypeClass.h>
#include <MessageListClass.h>
#include <ObjectClass.h>
#include <SessionClass.h>
#include <SpawnManagerClass.h>
#include <Surface.h>
#include <Syringe.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <TemporalClass.h>
#include <Unsorted.h>
#include <WarheadTypeClass.h>
#include <WeaponTypeClass.h>
#include <YRAllocator.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <windows.h>

#ifndef SFC_AUTO_EDITION
#define SFC_AUTO_EDITION 0
#endif

namespace sfc {
namespace {

struct ProbeState {
    bool ConfigSynced = false;
    bool HudEnabled = true;
    bool HudCompact = true;
    bool SelfTestDoneThisMatch = false;
    bool PrevF7Down = false;
    bool PrevF8Down = false;
    bool PrevF9Down = false;
    int LastSampleFrame = -999;

    int TechnoCount = 0;
    int SelectedCount = 0;
    int BulletCount = 0;
    int BulletsTargetingEnemy = 0;
    double LastBulletScanUs = 0.0;

    int HumanCmdCount = 0;
    int LastHumanCmdFrame = -1;
    char LastHumanCmdText[96] = "None";

    LARGE_INTEGER QpcFreq{};
};

ProbeState g_state{};

bool IsAllowedSession() noexcept {
    // Never run local solver/hotkeys during replay playback (Hook E still replays recorded B3 packets).
    if (MpB3Transport::IsReplayPlayback()) {
        return false;
    }
    // Allow Singleplayer (direct Track 1) and Multiplayer (synchronized Route B3);
    // Observers and defeated players never run local solver/hotkeys (they still execute Hook E in lockstep).
    if (!SessionClass::IsSingleplayer() && !SessionClass::IsMultiplayer()) {
        return false;
    }
    if (MpB3Transport::IsLocalSpectatorOrDefeated()) {
        return false;
    }
    return true;
}

void SyncConfigStateOnce() noexcept {
    if (!g_state.ConfigSynced) {
        const auto& cfg = Config::Get();
        g_state.HudEnabled = cfg.HudVisible;
        g_state.HudCompact = cfg.HudCompact;
        g_state.ConfigSynced = true;
    }
}

void ResetMatchState(const char* reason) {
    FireControlSolver::LogMatchPerfSummary(reason);
    SyncConfigStateOnce();
    g_state.SelfTestDoneThisMatch = false;
    g_state.LastSampleFrame = -999;
    g_state.TechnoCount = 0;
    g_state.SelectedCount = 0;
    g_state.BulletCount = 0;
    g_state.BulletsTargetingEnemy = 0;
    g_state.LastBulletScanUs = 0.0;
    g_state.HumanCmdCount = 0;
    g_state.LastHumanCmdFrame = -1;
    std::snprintf(g_state.LastHumanCmdText, sizeof(g_state.LastHumanCmdText), "None");

    FireControlState::ResetMatch();
    FireControlSolver::ResetMatch();
    MpB3Transport::ResetMatch();

    Logger::Log("[LIFECYCLE] ResetMatchState reason=%s GameMode=%d Mode=%d",
        reason,
        static_cast<int>(SessionClass::Instance.GameMode),
        static_cast<int>(FireControlState::GetMode()));
}

void MeasureBulletScan() {
    if (g_state.QpcFreq.QuadPart == 0) {
        QueryPerformanceFrequency(&g_state.QpcFreq);
    }

    LARGE_INTEGER t0{}, t1{};
    QueryPerformanceCounter(&t0);

    const auto& bullets = BulletClass::Array;
    const int count = bullets.Count;
    int targetingEnemy = 0;
    HouseClass* pPlayer = HouseClass::CurrentPlayer;

    for (int i = 0; i < count; ++i) {
        BulletClass* pBullet = bullets.Items[i];
        if (!pBullet || !pBullet->IsAlive || pBullet->InLimbo) {
            continue;
        }
        if (pBullet->Health <= 0 || !pBullet->Target || !pBullet->WH) {
            continue;
        }
        auto* pTargetTechno = abstract_cast<TechnoClass*>(pBullet->Target);
        if (pTargetTechno && pTargetTechno->Owner && pPlayer && !pPlayer->IsAlliedWith(pTargetTechno->Owner)) {
            AresVersesData vd{};
            if (auto* pType = pTargetTechno->GetTechnoType()) {
                AresInterop::QueryVerses(pBullet->WH, static_cast<uint32_t>(pType->Armor), vd);
            }
            ++targetingEnemy;
        }
    }

    QueryPerformanceCounter(&t1);

    g_state.BulletCount = count;
    g_state.BulletsTargetingEnemy = targetingEnemy;
    g_state.TechnoCount = TechnoClass::Array.Count;
    g_state.SelectedCount = ObjectClass::CurrentObjects.Count;
    if (g_state.QpcFreq.QuadPart > 0) {
        g_state.LastBulletScanUs =
            static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e6 / static_cast<double>(g_state.QpcFreq.QuadPart);
    }
}

void DumpDetailedProbeSnapshot(const char* trigger) {
    if (!IsAllowedSession()) {
        Logger::Log("[PROBE] Dump skipped (not in allowed single-player session).");
        return;
    }

    AresInterop::Initialize();
    MeasureBulletScan();

    const auto& ares = AresInterop::GetStatus();
    const int frame = Unsorted::CurrentFrame;
    HouseClass* pPlayer = HouseClass::CurrentPlayer;

    Logger::Log("============================================================");
    Logger::Log("[PROBE] Trigger=%s Frame=%d Ares=%s(0x%08X) Technos=%d Selected=%d Bullets=%d(vsEnemy=%d, %.1f us) HumanCmds=%d",
        trigger, frame, ares.VersionLabel, ares.PeTimestamp,
        g_state.TechnoCount, g_state.SelectedCount,
        g_state.BulletCount, g_state.BulletsTargetingEnemy, g_state.LastBulletScanUs,
        g_state.HumanCmdCount);

    // Full-battlefield scan (both sides, no need to select units)
    const auto& technos = TechnoClass::Array;
    int dumpedUnits = 0;
    int playerUnits = 0, playerHp = 0, playerCost = 0;
    int enemyUnits = 0, enemyHp = 0, enemyCost = 0;
    int cntAbnormalFP = 0;
    int cntAbnormalArm = 0;
    int cntAbnormalROF = 0;
    int cntEMP = 0;
    int cntDisWpn = 0;
    int cntDrvKill = 0;
    int cntMC = 0;
    int cntCloak = 0;
    int cntTemporal = 0;
    int cntGattling = 0;

    for (int i = 0; i < technos.Count; ++i) {
        TechnoClass* pTechno = technos.Items[i];
        if (!pTechno || !pTechno->IsAlive || pTechno->InLimbo || !pTechno->Owner) {
            continue;
        }
        // Skip neutral/civilian map props unless mind-controlled
        if (pTechno->Owner->Type && pTechno->Owner->Type->MultiplayPassive && !pTechno->IsMindControlled()) {
            continue;
        }

        auto* pType = pTechno->GetTechnoType();
        if (!pType) {
            continue;
        }

        const char sideChar = (pTechno->Owner == pPlayer) ? 'P'
            : ((pPlayer && pPlayer->IsAlliedWith(pTechno->Owner)) ? 'A' : 'E');
        const int unitCost = (pType->Cost > 0) ? pType->Cost : ((pType->Soylent > 0) ? pType->Soylent : 0);
        if (sideChar == 'P') {
            ++playerUnits;
            playerHp += (pTechno->Health > 0) ? pTechno->Health : 0;
            playerCost += unitCost;
        } else if (sideChar == 'E') {
            ++enemyUnits;
            enemyHp += (pTechno->Health > 0) ? pTechno->Health : 0;
            enemyCost += unitCost;
        }

        const auto ext = AresInterop::ReadTechnoExt(pTechno);
        if (pTechno->FirepowerMultiplier < 0.99 || pTechno->FirepowerMultiplier > 1.01) ++cntAbnormalFP;
        if (pTechno->ArmorMultiplier < 0.99 || pTechno->ArmorMultiplier > 1.01) ++cntAbnormalArm;
        if (ext.Valid && (ext.ROFMultiplier < 0.99 || ext.ROFMultiplier > 1.01)) ++cntAbnormalROF;
        if (pTechno->EMPLockRemaining > 0) ++cntEMP;
        if (ext.Valid && ext.DisableWeaponRemaining > 0) ++cntDisWpn;
        if (ext.Valid && ext.DriverKilled) ++cntDrvKill;
        if (pTechno->MindControlledBy != nullptr) ++cntMC;
        if (static_cast<int>(pTechno->CloakState) != 0) ++cntCloak;
        if (pTechno->TemporalTargetingMe != nullptr || (pTechno->TemporalImUsing && pTechno->TemporalImUsing->Target)) ++cntTemporal;
        if (pType->IsGattling) ++cntGattling;

        if (dumpedUnits >= 160) {
            continue;
        }

        const char selChar = pTechno->IsSelected ? '*' : ' ';

        const int maxHp = pType->Strength;
        const uint32_t armorIdx = static_cast<uint32_t>(pType->Armor);
        const int mission = static_cast<int>(pTechno->CurrentMission);
        const int cloakState = static_cast<int>(pTechno->CloakState);
        const int rearmLeft = pTechno->RearmTimer.GetTimeLeft();

        bool isFoot = false;
        bool moving = false;
        int megaMission = -1;
        bool haveAtkMoveTgt = false;
        int planIdx = -1;
        double spdMult = 1.0;
        if (auto* pFoot = abstract_cast<FootClass*>(pTechno)) {
            isFoot = true;
            moving = (pFoot->Destination != nullptr);
            megaMission = static_cast<int>(pFoot->MegaMission);
            haveAtkMoveTgt = pFoot->HaveAttackMoveTarget;
            planIdx = pFoot->PlanningPathIdx;
            spdMult = pFoot->SpeedMultiplier;
        }

        Logger::Log(
            "  [U#%02d][%c%c] ID=%-10s UID=0x%08lX HP=%d/%d Est=%d ArmIdx=%u Mis=%d | "
            "FP=%.2f Arm=%.2f Spd=%.2f | Ext(ok=%d ROF=%.2f DisWpn=%d DrvK=%d) | "
            "IC=%d EMP=%lu Deact=%d Clk=%d/%d Ammo=%d/%d Rearm=%d",
            dumpedUnits, sideChar, selChar,
            pType->ID, static_cast<unsigned long>(pTechno->UniqueID),
            pTechno->Health, maxHp, pTechno->EstimatedHealth, armorIdx, mission,
            pTechno->FirepowerMultiplier, pTechno->ArmorMultiplier, spdMult,
            ext.Valid ? 1 : 0, ext.ROFMultiplier, ext.DisableWeaponRemaining, ext.DriverKilled ? 1 : 0,
            pTechno->IsIronCurtained() ? 1 : 0,
            static_cast<unsigned long>(pTechno->EMPLockRemaining),
            pTechno->Deactivated ? 1 : 0,
            cloakState, pTechno->Cloakable ? 1 : 0,
            pTechno->Ammo, pType->Ammo, rearmLeft);

        // Line B: Active target, weapon selection, FireError, and exotic traits
        char detail[512]{};
        int pos = 0;
        auto append = [&](const char* fmt, ...) {
            if (pos >= static_cast<int>(sizeof(detail)) - 1) return;
            va_list ap;
            va_start(ap, fmt);
            int n = std::vsnprintf(detail + pos, sizeof(detail) - static_cast<size_t>(pos), fmt, ap);
            va_end(ap);
            if (n > 0) {
                pos += n;
                if (pos >= static_cast<int>(sizeof(detail))) pos = static_cast<int>(sizeof(detail)) - 1;
            }
        };

        TechnoClass* pTgtTechno = pTechno->Target ? abstract_cast<TechnoClass*>(pTechno->Target) : nullptr;
        TechnoTypeClass* pTgtType = pTgtTechno ? pTgtTechno->GetTechnoType() : nullptr;

        if (pTgtTechno && pTgtType) {
            append("Tgt=%s(HP=%d,Arm=%.2f) ", pTgtType->ID, pTgtTechno->Health, pTgtTechno->ArmorMultiplier);
        } else if (pTechno->Target) {
            append("Tgt=Obj(%p,rtti=%d) ", static_cast<void*>(pTechno->Target), static_cast<int>(pTechno->Target->WhatAmI()));
        }

        int wIdx = 0;
        int fireErr = -1;
        if (pTechno->Target) {
            wIdx = pTechno->SelectWeapon(pTechno->Target);
            fireErr = static_cast<int>(pTechno->GetFireError(pTechno->Target, wIdx, false));
        }
        WeaponStruct* pWpnSlot = pTechno->GetWeapon(wIdx);
        WeaponTypeClass* pWpn = pWpnSlot ? pWpnSlot->WeaponType : nullptr;
        if (pWpn) {
            double verses = -1.0;
            int pa = -1;
            if (pWpn->Warhead && pTgtType) {
                AresVersesData vd{};
                if (AresInterop::QueryVerses(pWpn->Warhead, static_cast<uint32_t>(pTgtType->Armor), vd)) {
                    verses = vd.Verses;
                    pa = vd.PassiveAcquire ? 1 : 0;
                }
            }
            append("W[%d]=%s(Dmg=%d ROF=%d Rng=%d..%d B=%d WH=%s V=%.3f PA=%d Spr=%.2f%s%s%s%s FE=%d) ",
                wIdx, pWpn->ID, pWpn->Damage, pWpn->ROF, pWpn->MinimumRange, pWpn->Range, pWpn->Burst,
                pWpn->Warhead ? pWpn->Warhead->ID : "null",
                verses, pa,
                pWpn->Warhead ? pWpn->Warhead->CellSpread : 0.0f,
                pWpn->AreaFire ? " AF" : "",
                pWpn->Suicide ? " SUI" : "",
                (pWpn->Warhead && pWpn->Warhead->MindControl) ? " MC" : "",
                (pWpn->Warhead && pWpn->Warhead->Temporal) ? " TMP" : "",
                fireErr);
        }

        if (pType->IsGattling) {
            append("Gatt(stg=%d/%d val=%d rd=%d) ",
                pTechno->CurrentGattlingStage, pType->WeaponStages, pTechno->GattlingValue, pType->RateDown);
        }
        if (pTechno->MindControlledBy) {
            auto* pMcType = pTechno->MindControlledBy->GetTechnoType();
            HouseClass* pOrig = (pTechno->MindControlledBy->CaptureManager)
                ? pTechno->MindControlledBy->CaptureManager->GetOriginalOwner(pTechno)
                : nullptr;
            const char origSide = (!pOrig) ? '?'
                : (pOrig == pPlayer ? 'P' : (pPlayer && pPlayer->IsAlliedWith(pOrig) ? 'A' : 'E'));
            append("MCBy=%s(Orig=%c) ", pMcType ? pMcType->ID : "?", origSide);
        }
        if (pTechno->CaptureManager) {
            append("Cap(%d/%d) ",
                pTechno->CaptureManager->ControlNodes.Count,
                pTechno->CaptureManager->MaxControlNodes);
        }
        if (pTechno->SpawnManager) {
            append("SpawnMgr(n=%d st=%u) ",
                pTechno->SpawnManager->SpawnedNodes.Count,
                static_cast<unsigned int>(pTechno->SpawnManager->Status));
        }
        if (pTechno->SpawnOwner) {
            auto* pCarrierType = pTechno->SpawnOwner->GetTechnoType();
            append("SpawnOf=%s ", pCarrierType ? pCarrierType->ID : "?");
        }
        if (pTechno->TemporalTargetingMe) {
            append("TmpMe(rem=%d) ", pTechno->TemporalTargetingMe->WarpRemaining);
        }
        if (pTechno->TemporalImUsing && pTechno->TemporalImUsing->Target) {
            append("TmpUse(rem=%d) ", pTechno->TemporalImUsing->WarpRemaining);
        }
        if (pType->VHPScan != 0) {
            append("VHPScan=%d ", pType->VHPScan);
        }
        if (pType->DistributedFire) {
            append("DistFire=1 ");
        }
        if (isFoot) {
            append("Foot(mv=%d mega=%d am=%d plan=%d)", moving ? 1 : 0, megaMission, haveAtkMoveTgt ? 1 : 0, planIdx);
        }

        if (pos > 0) {
            Logger::Log("           -> %s", detail);
        }

        ++dumpedUnits;
    }

    Logger::Log("  [BATTLEFIELD] Player(Units=%d HP=%d Cost=%d) vs Enemy(Units=%d HP=%d Cost=%d)",
        playerUnits, playerHp, playerCost, enemyUnits, enemyHp, enemyCost);
    Logger::Log("  [SUMMARY] Dumped=%d | Abnormal(FP=%d Arm=%d ROF=%d) EMP=%d DisWpn=%d DrvKill=%d MC=%d Cloak=%d Temporal=%d Gattling=%d",
        dumpedUnits, cntAbnormalFP, cntAbnormalArm, cntAbnormalROF,
        cntEMP, cntDisWpn, cntDrvKill, cntMC, cntCloak, cntTemporal, cntGattling);

    // Inspect up to 24 live bullets for ledger & warhead verification
    const auto& bullets = BulletClass::Array;
    int loggedBullets = 0;
    for (int i = 0; i < bullets.Count && loggedBullets < 24; ++i) {
        auto* pB = bullets.Items[i];
        if (!pB || !pB->IsAlive || pB->InLimbo || !pB->Target || !pB->WH) continue;
        auto* pTgt = abstract_cast<TechnoClass*>(pB->Target);
        auto* pTgtType = pTgt ? pTgt->GetTechnoType() : nullptr;
        auto* pOwnerType = pB->Owner ? pB->Owner->GetTechnoType() : nullptr;
        AresVersesData vd{};
        if (pTgtType) {
            AresInterop::QueryVerses(pB->WH, static_cast<uint32_t>(pTgtType->Armor), vd);
        }
        Logger::Log("  [BULLET#%02d] Own=%-10s WH=%-18s Dmg=%d Spr=%.2f -> Tgt=%-10s(HP=%d Arm=%.2f) V=%.3f PA=%d",
            loggedBullets,
            pOwnerType ? pOwnerType->ID : "<none>",
            pB->WH->ID, pB->Health, pB->WH->CellSpread,
            pTgtType ? pTgtType->ID : "<non-tech>",
            pTgt ? pTgt->Health : 0,
            pTgt ? pTgt->ArmorMultiplier : 1.0,
            vd.Verses, vd.PassiveAcquire ? 1 : 0);
        ++loggedBullets;
    }

    const auto& st2 = FireControlState::GetStats();
    const auto& dc = DamageMatrixCache::GetStats();
    const double hitRate = (dc.Hits + dc.Misses > 0)
        ? (100.0 * static_cast<double>(dc.Hits) / static_cast<double>(dc.Hits + dc.Misses))
        : 0.0;
    const double avgSolveUs = (st2.TotalSolveCycles > 0)
        ? (st2.TotalSolveUs / static_cast<double>(st2.TotalSolveCycles))
        : 0.0;
    const double actAvgUs = (st2.ActiveSolveCycles > 0)
        ? (st2.ActiveSolveUs / static_cast<double>(st2.ActiveSolveCycles))
        : 0.0;
    const double guardAvgUs = (st2.GuardTicks > 0)
        ? (st2.TotalGuardUs / static_cast<double>(st2.GuardTicks))
        : 0.0;
    Logger::Log("  [SOLVER] Mode=%d Managed=%d MovingFire=%d SkippedManual=%d | SilentRetargets=%u(Moving=%u Spec=%u) EventOrders=%u CeaseFire=%u LOS=%u(Blk=%u) LastUs=%.1f | DmgCache(E=%u H=%llu M=%llu %.1f%%) Profiles=%u | Perf(Cyc=%u Avg=%.1f Max=%.1f ActN=%u ActAvg=%.1f ActMax=%.1f Guard=%.1f/%.1f)",
        static_cast<int>(FireControlState::GetMode()),
        st2.LastCycleManaged,
        st2.LastCycleMovingFire,
        st2.LastCycleSkippedManual,
        st2.TotalSilentRetargets,
        st2.TotalMovingRetargets,
        st2.TotalSpecialChannelOrders,
        st2.TotalEventOrders,
        st2.TotalCeaseFireBreaks,
        st2.TotalLosChecks,
        st2.TotalLosBlocked,
        st2.LastCycleUs,
        dc.Entries,
        static_cast<unsigned long long>(dc.Hits),
        static_cast<unsigned long long>(dc.Misses),
        hitRate,
        UnitProfileCache::GetEntryCount(),
        st2.TotalSolveCycles,
        avgSolveUs,
        st2.MaxSolveUs,
        st2.ActiveSolveCycles,
        actAvgUs,
        st2.ActiveMaxSolveUs,
        guardAvgUs,
        st2.MaxGuardUs);
    Logger::Log("  [SOLVER-JITTER] Probes=%u BudgetHit=%u LosMemoSkips=%u | Hist(<50,<100,<200,<400,<800,<1600,<3200,>=3200)=%u,%u,%u,%u,%u,%u,%u,%u",
        st2.TotalEngineProbes,
        st2.EngineBudgetHitCycles,
        st2.TotalLosMemoSkips,
        st2.SolveHist[0], st2.SolveHist[1], st2.SolveHist[2], st2.SolveHist[3],
        st2.SolveHist[4], st2.SolveHist[5], st2.SolveHist[6], st2.SolveHist[7]);

    // Export machine-readable decision snapshot (zero new hooks, zero gameplay side effects)
    FireControlSolver::ExportDecisionSnapshot(trigger, frame);

    wchar_t msg[160]{};
    std::swprintf(msg, 160,
        L"[智能火控] 战况 我:%d(HP:%d) 敌:%d(HP:%d) | 切靶:%u(移:%u) 耗时:%.0fus",
        playerUnits, playerHp, enemyUnits, enemyHp,
        st2.TotalSilentRetargets, st2.TotalMovingRetargets, st2.LastCycleUs);
    MessageListClass::Instance.PrintMessage(msg, 150);
}

void HandleCycleMode(const char* source) {
    if (!IsAllowedSession()) {
        return;
    }
    const auto nextMode = FireControlState::CycleMode();
    if (SessionClass::IsMultiplayer()) {
        // Keep MP matches explicit opt-in without overwriting the player's SP INI preference,
        // and transparently announce the mode change to all peers & observers (with retry).
        MpB3Transport::RequestModeStatusBroadcast(nextMode);
    } else {
#if !SFC_AUTO_EDITION
        Config::SaveDefaultMode(nextMode);
#endif
    }
#if !SFC_AUTO_EDITION
    wchar_t msg[128]{};
    std::swprintf(msg, 128, L"[智能火控] 模式切换 -> [%ls]",
        FireControlState::GetModeDisplayName(nextMode));
    MessageListClass::Instance.PrintMessage(msg, 120);
#endif
    Logger::Log("[MODE] Source=%s Frame=%d IsMP=%d Mode=%d",
        source, Unsorted::CurrentFrame, SessionClass::IsMultiplayer() ? 1 : 0, static_cast<int>(nextMode));
}

// Native CommandClass registrations (must be allocated via GameCreate<T>() to match engine heap)
class SfcProbeDumpCommandClass final : public CommandClass {
public:
    const char* GetName() const override { return "SFC_ProbeDump"; }
    const wchar_t* GetUIName() const override { return L"SFC: Dump Probe Log"; }
    const wchar_t* GetUICategory() const override { return L"SmartFireControl"; }
    const wchar_t* GetUIDescription() const override { return L"Log combat, Ares, and fire-control state snapshot."; }
    void Execute(WWKey /*eInput*/) const override {
        DumpDetailedProbeSnapshot("CommandClass");
    }
};

class SfcToggleHudCommandClass final : public CommandClass {
public:
    const char* GetName() const override { return "SFC_ToggleHUD"; }
    const wchar_t* GetUIName() const override { return L"SFC: Toggle HUD"; }
    const wchar_t* GetUICategory() const override { return L"SmartFireControl"; }
    const wchar_t* GetUIDescription() const override { return L"Toggle SmartFireControl overlay."; }
    void Execute(WWKey /*eInput*/) const override {
        if (!IsAllowedSession()) {
            return;
        }
        SyncConfigStateOnce();
        g_state.HudEnabled = !g_state.HudEnabled;
        Config::SaveHudVisible(g_state.HudEnabled);
        MessageListClass::Instance.PrintMessage(
            g_state.HudEnabled ? L"[智能火控] HUD 已开启" : L"[智能火控] HUD 已隐藏", 90);
    }
};

class SfcCycleModeCommandClass final : public CommandClass {
public:
    const char* GetName() const override { return "SFC_CycleMode"; }
    const wchar_t* GetUIName() const override { return L"SFC: Cycle FireControl Mode"; }
    const wchar_t* GetUICategory() const override { return L"SmartFireControl"; }
    const wchar_t* GetUIDescription() const override { return L"Cycle SmartFireControl mode: Off / SelectedOnly / AllUnits."; }
    void Execute(WWKey /*eInput*/) const override {
        HandleCycleMode("CommandClass");
    }
};

template <typename T>
void RegisterCommand() {
    T* pCmd = GameCreate<T>();
    if (pCmd) {
        CommandClass::Array.AddItem(pCmd);
    }
}

} // namespace
} // namespace sfc

// ============================================================================
// Verified zero-collision, Syringe 0.7.3.0 mo safe hooks
// (see docs/06-source-verification-notes.md §5 & tools/check_ares_hooks.py)
// ============================================================================

// Hook B: Native CommandClass registration (0x00533066, sz=0x6, after Ares 0x533058)
DEFINE_HOOK(0x00533066, SFC_HookB_CommandClass_Register, 0x6) {
    sfc::RegisterCommand<sfc::SfcProbeDumpCommandClass>();
    sfc::RegisterCommand<sfc::SfcToggleHudCommandClass>();
    sfc::RegisterCommand<sfc::SfcCycleModeCommandClass>();
    sfc::Logger::Log("[HOOK] Registered native CommandClass entries (SFC_ProbeDump, SFC_ToggleHUD, SFC_CycleMode).");
    return 0;
}

// Hook L1: ScenarioClass::Start (0x00683E7F, sz=0x7)
DEFINE_HOOK(0x00683E7F, SFC_HookL1_Scenario_Start, 0x7) {
    sfc::ResetMatchState("Scenario_Start");
    return 0;
}

// Hook L2: ScenarioClass::ClearClasses (0x00685651, sz=0x6, before Ares 0x685659)
DEFINE_HOOK(0x00685651, SFC_HookL2_Scenario_ClearClasses, 0x6) {
    sfc::ResetMatchState("Scenario_ClearClasses");
    return 0;
}

// Hook L3: ScenarioClass::Load tail (0x00689669, sz=0x6)
DEFINE_HOOK(0x00689669, SFC_HookL3_Scenario_Load, 0x6) {
    sfc::ResetMatchState("Scenario_Load");
    return 0;
}

// Hook C1: TechnoClass::Player_Assign_Mission / ClickedMission (0x006FFBE0, sz=0x6)
// Entry layout: ECX = TechnoClass*, [ESP+4] = Mission, [ESP+8] = target, [ESP+C] = dest
DEFINE_HOOK(0x006FFBE0, SFC_HookC1_Techno_ClickedMission, 0x6) {
    if (!sfc::IsAllowedSession()) {
        return 0;
    }
    auto* pThis = R->ECX<TechnoClass*>();
    if (!pThis || !pThis->Owner || !pThis->Owner->IsCurrentPlayer()) {
        return 0;
    }

    const int mission = R->Stack<int>(0x4);
    const void* pTarget = R->Stack<void*>(0x8);
    const void* pDest = R->Stack<void*>(0xC);
    const int frame = Unsorted::CurrentFrame;
    const int32_t mpDelay = SessionClass::IsMultiplayer() ? SessionClass::Instance.MaxAhead : 0;
    auto* pType = pThis->GetTechnoType();
    const uint32_t uid = static_cast<uint32_t>(pThis->UniqueID);

    // Split player "movement intent" vs "focus-fire intent":
    // - Mission::Move / QMove / AttackMove -> player controls positioning only; OpportunityFire targeting stays active!
    // - Mission::Attack -> explicit target focus (60f+MaxAhead override; friendly/cell targets yield indefinitely in FireControlSolver).
    // - Mission::Unload -> stance/deploy switch (short 10f+MaxAhead override).
    // - Mission::Stop / Enter / Capture / Sabotage / Repair -> 45f+MaxAhead override.
    switch (static_cast<Mission>(mission)) {
    case Mission::Attack: {
        // Ctrl+Shift click converts Mission::Attack into AttackMove inside Player_Assign_Mission (techno.cpp:3575).
        // Do not lock manual focus-fire when the player issued an AttackMove command.
        const bool isCtrlShift =
            ((GetKeyState(VK_CONTROL) & 0x8000) != 0) &&
            ((GetKeyState(VK_SHIFT) & 0x8000) != 0);
        const bool isAttackMoveClick =
            isCtrlShift &&
            (abstract_cast<FootClass*>(pThis) != nullptr) &&
            pType && !pType->PreventAttackMove;
        if (!isAttackMoveClick) {
            uint32_t targetUid = 0;
            if (pTarget) {
                auto* pAbs = static_cast<AbstractClass*>(const_cast<void*>(pTarget));
                if (auto* pTgtTech = abstract_cast<TechnoClass*>(pAbs)) {
                    targetUid = static_cast<uint32_t>(pTgtTech->UniqueID);
                }
            }
            sfc::FireControlState::RecordHumanAttack(uid, frame, targetUid, mpDelay);
            sfc::MpB3Transport::ClearPendingUnit(uid);
        } else {
            sfc::FireControlState::ClearManualOverrideOnActiveOrder(uid, frame);
        }
        break;
    }
    case Mission::Move:
    case Mission::QMove:
    case Mission::AttackMove:
    case Mission::Guard:
    case Mission::Area_Guard:
    case Mission::Hunt:
        sfc::FireControlState::ClearManualOverrideOnActiveOrder(uid, frame);
        break;
    case Mission::Unload:
        sfc::FireControlState::RecordHumanDeploy(uid, frame, mpDelay);
        sfc::MpB3Transport::ClearPendingUnit(uid);
        break;
    case Mission::Stop:
        sfc::FireControlState::RecordHumanStop(uid, frame, mpDelay);
        sfc::MpB3Transport::ClearPendingUnit(uid);
        break;
    case Mission::Enter:
    case Mission::Capture:
    case Mission::Sabotage:
    case Mission::Repair:
        sfc::FireControlState::RecordHumanOtherOrder(uid, frame, mpDelay);
        sfc::MpB3Transport::ClearPendingUnit(uid);
        break;
    default:
        break;
    }

    ++sfc::g_state.HumanCmdCount;
    sfc::g_state.LastHumanCmdFrame = frame;
    std::snprintf(sfc::g_state.LastHumanCmdText, sizeof(sfc::g_state.LastHumanCmdText),
        "Mis=%d %s @F%d", mission, pType ? pType->ID : "?", frame);

    // Verbose human order logging is disabled by default (enable LogHumanOrders=1 in SmartFireControl.ini)
    if (sfc::Config::Get().LogHumanOrders) {
        static int s_lastLoggedFrame = -1;
        static int s_loggedThisFrame = 0;
        if (s_lastLoggedFrame != frame) {
            s_lastLoggedFrame = frame;
            s_loggedThisFrame = 0;
        }
        if (s_loggedThisFrame < 3) {
            sfc::Logger::Log("[HUMAN][ClickedMission] F=%d Unit=%s(UID=0x%08lX) Mission=%d Tgt=%p Dest=%p",
                frame, pType ? pType->ID : "?",
                static_cast<unsigned long>(uid),
                mission, pTarget, pDest);
            ++s_loggedThisFrame;
        }
    }
    return 0;
}

// Hook C2: TechnoClass::ClickedEvent (0x006FFE00, sz=0x6)
// Entry layout: ECX = TechnoClass*, [ESP+4] = EventType (6=Idle/S, 7=Scatter/X, 9=Deploy/D)
DEFINE_HOOK(0x006FFE00, SFC_HookC2_Techno_ClickedEvent, 0x6) {
    if (!sfc::IsAllowedSession()) {
        return 0;
    }
    auto* pThis = R->ECX<TechnoClass*>();
    if (!pThis || !pThis->Owner || !pThis->Owner->IsCurrentPlayer()) {
        return 0;
    }

    const int evType = R->Stack<int>(0x4);
    const int frame = Unsorted::CurrentFrame;
    const int32_t mpDelay = SessionClass::IsMultiplayer() ? SessionClass::Instance.MaxAhead : 0;
    auto* pType = pThis->GetTechnoType();
    const uint32_t uid = static_cast<uint32_t>(pThis->UniqueID);

    switch (static_cast<EventType>(evType)) {
    case EventType::Idle:
        sfc::FireControlState::RecordHumanStop(uid, frame, mpDelay);
        sfc::MpB3Transport::ClearPendingUnit(uid);
        break;
    case EventType::Scatter:
        sfc::FireControlState::ClearManualOverrideOnActiveOrder(uid, frame);
        break;
    case EventType::Deploy:
        sfc::FireControlState::RecordHumanDeploy(uid, frame, mpDelay);
        sfc::MpB3Transport::ClearPendingUnit(uid);
        break;
    default:
        break;
    }

    ++sfc::g_state.HumanCmdCount;
    sfc::g_state.LastHumanCmdFrame = frame;
    std::snprintf(sfc::g_state.LastHumanCmdText, sizeof(sfc::g_state.LastHumanCmdText),
        "Ev=%d %s @F%d", evType, pType ? pType->ID : "?", frame);

    if (sfc::Config::Get().LogHumanOrders) {
        static int s_lastLoggedFrame = -1;
        static int s_loggedThisFrame = 0;
        if (s_lastLoggedFrame != frame) {
            s_lastLoggedFrame = frame;
            s_loggedThisFrame = 0;
        }
        if (s_loggedThisFrame < 3) {
            sfc::Logger::Log("[HUMAN][ClickedEvent]   F=%d Unit=%s(UID=0x%08lX) EventType=%d",
                frame, pType ? pType->ID : "?",
                static_cast<unsigned long>(uid),
                evType);
            ++s_loggedThisFrame;
        }
    }
    return 0;
}

// Hook E: EventClass::Execute entry (0x004C6CB0, sz=0x6, 29B before Ares 0x4C6CCD)
// Runs on EVERY client (sender, opponent, observer) for synchronized B3 Archive(0x1E) sentinel commands.
DEFINE_HOOK(0x004C6CB0, SFC_HookE_EventClass_Execute, 0x6) {
    auto* pEvent = R->ECX<EventClass*>();
    sfc::MpB3Transport::OnEventExecute(pEvent);
    return 0;
}

// Hook A: Main_Loop immediately after Logic.AI() and before Queue_AI (0x0055DE3A, sz=0x6)
DEFINE_HOOK(0x0055DE3A, SFC_HookA_MainLoop_PreQueueAI, 0x6) {
    sfc::SyncConfigStateOnce();
    const int frame = Unsorted::CurrentFrame;
    sfc::MpB3Transport::BeginFrame(frame);
    sfc::MpB3Transport::OnMainLoopTick(sfc::g_state.HudEnabled, sfc::g_state.HudCompact);

    if (!sfc::IsAllowedSession()) {
        return 0;
    }

    if (!sfc::g_state.SelfTestDoneThisMatch) {
        sfc::SyncConfigStateOnce();
        sfc::g_state.SelfTestDoneThisMatch = true;
        sfc::AresInterop::Initialize();

#if SFC_AUTO_EDITION
        // Auto Clean Edition: always start directly in AllUnits with zero top-left HUD / popup banners.
        // In MP, defer the initial ModeStatus broadcast and combat TX until Frame >= 1 (first send frame).
        sfc::g_state.HudEnabled = true;
        sfc::FireControlState::SetMode(sfc::FireControlMode::AllUnits);
        if (SessionClass::IsMultiplayer()) {
            sfc::MpB3Transport::RequestModeStatusBroadcast(sfc::FireControlMode::AllUnits);
        }
#else
        if (SessionClass::IsMultiplayer()) {
            // Multiplayer matches always start Off (explicit opt-in via F8 for fair ON vs OFF / BOTH ON testing).
            sfc::FireControlState::SetMode(sfc::FireControlMode::Off);
            wchar_t initMsg[180]{};
            std::swprintf(initMsg, 180,
                L"[智能火控 B3联机] 已就绪 (默认关闭) | F8:开关/切模式  F7:显隐HUD (Shift+F7:详细)  Shift+F12:同步检测");
            MessageListClass::Instance.PrintMessage(initMsg, 210);
        } else {
            // Restore saved single-player INI preference if returning from an MP match in the same session.
            sfc::FireControlState::SetMode(sfc::Config::Get().DefaultMode);
            sfc::AresInterop::RunVersesSelfTest();
            wchar_t initMsg[160]{};
            std::swprintf(initMsg, 160,
                L"[智能火控] 已激活 [%ls] | F8:切模式  F7:显隐HUD (Shift+F7:详细)  F9:快照",
                sfc::FireControlState::GetModeDisplayName(sfc::FireControlState::GetMode()));
            MessageListClass::Instance.PrintMessage(initMsg, 180);
        }
#endif
    }

    // Convenience edge-triggered hotkeys (only when game window has focus)
    if (Game::IsFocused) {
        const bool f7Down = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
        const bool f8Down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
#if !SFC_AUTO_EDITION
        const bool f9Down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
#endif

        if (f7Down && !sfc::g_state.PrevF7Down) {
            sfc::SyncConfigStateOnce();
#if SFC_AUTO_EDITION
            sfc::g_state.HudEnabled = !sfc::g_state.HudEnabled;
#else
            const bool shiftDown = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            if (shiftDown) {
                sfc::g_state.HudEnabled = true;
                sfc::g_state.HudCompact = !sfc::g_state.HudCompact;
                sfc::Config::SaveHudVisible(true);
                sfc::Config::SaveHudCompact(sfc::g_state.HudCompact);
                MessageListClass::Instance.PrintMessage(
                    sfc::g_state.HudCompact ? L"[智能火控] HUD -> 极简模式" : L"[智能火控] HUD -> 详细遥测模式", 90);
            } else {
                sfc::g_state.HudEnabled = !sfc::g_state.HudEnabled;
                sfc::Config::SaveHudVisible(sfc::g_state.HudEnabled);
                MessageListClass::Instance.PrintMessage(
                    sfc::g_state.HudEnabled ? L"[智能火控] HUD 已开启" : L"[智能火控] HUD 已隐藏", 90);
            }
#endif
        }
        if (f8Down && !sfc::g_state.PrevF8Down) {
            sfc::HandleCycleMode("F8_Hotkey");
        }
#if !SFC_AUTO_EDITION
        if (f9Down && !sfc::g_state.PrevF9Down) {
            sfc::DumpDetailedProbeSnapshot("F9_Hotkey");
        }
        sfc::g_state.PrevF9Down = f9Down;
#endif

        sfc::g_state.PrevF7Down = f7Down;
        sfc::g_state.PrevF8Down = f8Down;
    }

    // Step 3 V1 smart fire-control solver tick (4-frame cadence, strict compliance & manual override guards)
    sfc::FireControlSolver::Tick(frame);

    // Lightweight O(1) HUD bullet count refresh (detailed MeasureBulletScan runs only on F9 snapshot)
    sfc::g_state.BulletCount = BulletClass::Array.Count;

    return 0;
}

// Hook D: GScreenClass_DrawText (0x004F4583, sz=0x6)
DEFINE_HOOK(0x004F4583, SFC_HookD_GScreen_DrawText, 0x6) {
    if (!sfc::g_state.HudEnabled) {
        return 0;
    }
#if SFC_AUTO_EDITION
    // Auto Clean Edition: zero top-left telemetry; only a subtle bottom-left reminder above MO's bottom toolbar.
    const bool isMp = SessionClass::IsMultiplayer();
    const bool isSp = SessionClass::IsSingleplayer();
    if (!isMp && !isSp) {
        return 0;
    }
    const bool isReplay = sfc::MpB3Transport::IsReplayPlayback();
    const bool isObs = isReplay || (isMp && sfc::MpB3Transport::IsLocalSpectatorOrDefeated());
    if (!isObs && !sfc::IsAllowedSession()) {
        return 0;
    }
    DSurface* pSurface = DSurface::Composite;
    if (!pSurface) {
        return 0;
    }

    RectangleStruct rect = pSurface->GetRect();
    const int badgeY = (rect.Height > 64) ? (rect.Height - 52) : 10;
    Point2D pos{ 12, badgeY };

    COLORREF col = static_cast<COLORREF>(Drawing::RGB_To_Int(130, 235, 155));
    const wchar_t* text = L"智能火控: 全军自动";
    if (isReplay) {
        col = static_cast<COLORREF>(Drawing::RGB_To_Int(130, 225, 255));
        text = L"智能火控: 录像同步";
    } else if (isObs) {
        col = static_cast<COLORREF>(Drawing::RGB_To_Int(130, 225, 255));
        text = L"智能火控: 观战同步";
    } else if (isMp && sfc::MpB3Transport::IsProtocolBlocked()) {
        col = static_cast<COLORREF>(Drawing::RGB_To_Int(255, 110, 110));
        text = L"智能火控: 协议不兼容";
    } else {
        const auto mode = sfc::FireControlState::GetMode();
        if (mode == sfc::FireControlMode::Off) {
            col = static_cast<COLORREF>(Drawing::RGB_To_Int(175, 175, 175));
            text = L"智能火控: 已关闭";
        } else if (mode == sfc::FireControlMode::SelectedOnly) {
            col = static_cast<COLORREF>(Drawing::RGB_To_Int(120, 230, 255));
            text = L"智能火控: 仅选中";
        }
    }

    pSurface->DrawText(text, &rect, &pos, col, 0, TextPrintType::UseGradPal | TextPrintType::Background);
    return 0;
#else
    if (SessionClass::IsMultiplayer()) {
        sfc::MpB3Transport::DrawMultiplayerHud(
            sfc::g_state.HudCompact,
            sfc::g_state.BulletCount,
            sfc::g_state.HumanCmdCount,
            sfc::g_state.LastHumanCmdText);
        return 0;
    }
    if (!sfc::IsAllowedSession()) {
        return 0;
    }

    DSurface* pSurface = DSurface::Composite;
    if (!pSurface) {
        return 0;
    }

    const auto mode = sfc::FireControlState::GetMode();
    const auto& st2 = sfc::FireControlState::GetStats();
    const auto& ares = sfc::AresInterop::GetStatus();

    COLORREF colLine1 = static_cast<COLORREF>(Drawing::RGB_To_Int(195, 195, 195));
    if (mode == sfc::FireControlMode::SelectedOnly) {
        colLine1 = static_cast<COLORREF>(Drawing::RGB_To_Int(110, 235, 255));
    } else if (mode == sfc::FireControlMode::AllUnits) {
        colLine1 = static_cast<COLORREF>(Drawing::RGB_To_Int(120, 255, 150));
    }
    const COLORREF colLine2 = static_cast<COLORREF>(Drawing::RGB_To_Int(235, 235, 160));

    RectangleStruct rect = pSurface->GetRect();
    Point2D pos1{ 14, 34 };

    if (sfc::g_state.HudCompact) {
        wchar_t line1[160]{};
        if (mode == sfc::FireControlMode::Off) {
            std::swprintf(line1, 160, L"智能火控 [关闭] | [F8]切模式 [F7]隐HUD");
        } else {
            std::swprintf(line1, 160, L"智能火控 [%ls] | 托管:%d | [F8]模式 [F7]隐HUD",
                sfc::FireControlState::GetModeDisplayName(mode),
                st2.LastCycleManaged);
        }
        pSurface->DrawText(line1, &rect, &pos1, colLine1, 0, TextPrintType::UseGradPal | TextPrintType::Background);
        return 0;
    }

    wchar_t line1[224]{};
    wchar_t line2[224]{};

    std::swprintf(line1, 224,
        L"智能火控 [%ls] | 纳管:%d(移射:%d 让权:%d) | 切靶:%u(特:%u) 熔断:%u | %.1f us",
        sfc::FireControlState::GetModeDisplayName(mode),
        st2.LastCycleManaged,
        st2.LastCycleMovingFire,
        st2.LastCycleSkippedManual,
        st2.TotalSilentRetargets,
        st2.TotalSpecialChannelOrders,
        st2.TotalCeaseFireBreaks,
        st2.LastCycleUs);

    std::swprintf(line2, 224,
        L"Ares:%ls | 弹药:%d | 手动:%d (%S) | [F8]模式 [Shift+F7]极简 [F9]快照",
        ares.DirectInteropEnabled ? L"直读" : L"回退",
        sfc::g_state.BulletCount,
        sfc::g_state.HumanCmdCount,
        sfc::g_state.LastHumanCmdText);

    Point2D pos2{ 14, 52 };
    pSurface->DrawText(line1, &rect, &pos1, colLine1, 0, TextPrintType::UseGradPal | TextPrintType::Background);
    pSurface->DrawText(line2, &rect, &pos2, colLine2, 0, TextPrintType::UseGradPal | TextPrintType::Background);

    return 0;
#endif
}
