#include "hooks/probe_snapshot_dump.h"

#include "bridge/ares_interop.h"
#include "bridge/logger.h"
#include "bridge/mp_b3_transport.h"
#include "control/fire_control_state.h"
#include "solver/damage_matrix_cache.h"
#include "solver/fire_control_solver.h"
#include "solver/unit_profile_cache.h"

#include <BulletClass.h>
#include <CaptureManagerClass.h>
#include <FootClass.h>
#include <HouseClass.h>
#include <HouseTypeClass.h>
#include <MessageListClass.h>
#include <ObjectClass.h>
#include <SpawnManagerClass.h>
#include <TechnoClass.h>
#include <TechnoTypeClass.h>
#include <TemporalClass.h>
#include <Unsorted.h>
#include <WarheadTypeClass.h>
#include <WeaponTypeClass.h>

#include <cstdarg>
#include <cstdio>
#include <windows.h>

namespace sfc {
namespace {

struct BulletScanSnapshot {
    int TechnoCount = 0;
    int SelectedCount = 0;
    int BulletCount = 0;
    int BulletsTargetingEnemy = 0;
    double LastBulletScanUs = 0.0;
};

BulletScanSnapshot MeasureBulletScan() noexcept {
    static LARGE_INTEGER s_qpcFreq{};
    BulletScanSnapshot snap{};
    if (s_qpcFreq.QuadPart == 0) {
        QueryPerformanceFrequency(&s_qpcFreq);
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

    snap.BulletCount = count;
    snap.BulletsTargetingEnemy = targetingEnemy;
    snap.TechnoCount = TechnoClass::Array.Count;
    snap.SelectedCount = ObjectClass::CurrentObjects.Count;
    if (s_qpcFreq.QuadPart > 0) {
        snap.LastBulletScanUs =
            static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e6 / static_cast<double>(s_qpcFreq.QuadPart);
    }
    return snap;
}

} // namespace

void DumpDetailedProbeSnapshot(const char* trigger, int humanCmdCount) noexcept {
    if (!MpB3Transport::Access().LocalControl) {
        return;
    }

    AresInterop::Initialize();
    const BulletScanSnapshot scan = MeasureBulletScan();

    const auto& ares = AresInterop::GetStatus();
    const int frame = Unsorted::CurrentFrame;
    HouseClass* pPlayer = HouseClass::CurrentPlayer;

    Logger::Log("============================================================");
    Logger::Log("[PROBE] Trigger=%s Frame=%d Ares=%s(0x%08X) Technos=%d Selected=%d Bullets=%d(vsEnemy=%d, %.1f us) HumanCmds=%d",
        trigger, frame, ares.VersionLabel, ares.PeTimestamp,
        scan.TechnoCount, scan.SelectedCount,
        scan.BulletCount, scan.BulletsTargetingEnemy, scan.LastBulletScanUs,
        humanCmdCount);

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

} // namespace sfc
