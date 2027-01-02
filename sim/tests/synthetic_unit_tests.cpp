#include "sim_unit_tests.h"

#include "offline_ares_stub.h"
#include "rules_loader.h"
#include "sim_unit_db.h"

#include "control/fire_control_state.h"
#include "bridge/mp_b3_codec.h"
#include "bridge/session_policy.h"
#include "solver/damage_matrix_cache.h"
#include "solver/impact_forecast.h"
#include "solver/solver_context.h"
#include "solver/solver_pipeline.h"
#include "solver/special_channels.h"
#include "solver/target_scoring.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace sfc::sim {
namespace {

SolverContext g_testCtx{};

struct TestAssignRecord {
    int AssignedEnemy[solver_cfg::kMaxFriends]{};
    int8_t AssignedWpn[solver_cfg::kMaxFriends]{};
    bool CeaseFired[solver_cfg::kMaxFriends]{};

    void Reset() noexcept {
        for (int i = 0; i < solver_cfg::kMaxFriends; ++i) {
            AssignedEnemy[i] = -1;
            AssignedWpn[i] = -1;
            CeaseFired[i] = false;
        }
    }
};

struct MockEngineOps {
    TestAssignRecord* Rec = nullptr;
    const SolverContext* Ctx = nullptr;
    bool BlockedPairs[16][16]{};

    int FindFriendIdx(uint32_t uid) const noexcept {
        for (int i = 0; i < Ctx->FriendCount; ++i) {
            if (Ctx->Friends[i].UniqueId == uid) {
                return i;
            }
        }
        return -1;
    }

    int FindEnemyIdx(uint32_t uid) const noexcept {
        for (int i = 0; i < Ctx->EnemyCount; ++i) {
            if (Ctx->Enemies[i].UniqueId == uid) {
                return i;
            }
        }
        return -1;
    }

    int SelectWeapon(const FriendSnap& f, const EnemySnap& e) const noexcept {
        CachedVerses cv{};
        bool haveCv = false;
        const int8_t wi = PredictDualWeaponIndex(f, e, cv, haveCv);
        if (wi < 0 || wi >= static_cast<int8_t>(f.WeaponCount)) {
            return 0;
        }
        return f.Weapons[wi].SlotIdx;
    }

    FireError GetFireError(const FriendSnap& f, const EnemySnap& e, int /*nativeSlot*/) const noexcept {
        const int fi = FindFriendIdx(f.UniqueId);
        const int ei = FindEnemyIdx(e.UniqueId);
        if (fi >= 0 && fi < 16 && ei >= 0 && ei < 16 && BlockedPairs[fi][ei]) {
            return FireError::RANGE;
        }
        return FireError::OK;
    }

    bool IsCloseEnough(const FriendSnap& f, const EnemySnap& e, int /*nativeSlot*/) const noexcept {
        const int fi = FindFriendIdx(f.UniqueId);
        const int ei = FindEnemyIdx(e.UniqueId);
        if (fi >= 0 && fi < 16 && ei >= 0 && ei < 16 && BlockedPairs[fi][ei]) {
            return false;
        }
        return true;
    }

    bool VerifySpecialGate(const FriendSnap& /*f*/, const EnemySnap& e) const noexcept {
        return e.IsMindControllable || e.IsWarpable;
    }

    bool AssignTarget(const FriendSnap& f, const EnemySnap& /*e*/, int enemyIdx, int8_t weaponIdx) const noexcept {
        const int fi = FindFriendIdx(f.UniqueId);
        if (fi >= 0 && Rec) {
            Rec->AssignedEnemy[fi] = enemyIdx;
            Rec->AssignedWpn[fi] = weaponIdx;
            Rec->CeaseFired[fi] = false;
        }
        return true;
    }

    void CeaseFire(const FriendSnap& f) const noexcept {
        const int fi = FindFriendIdx(f.UniqueId);
        if (fi >= 0 && Rec) {
            Rec->CeaseFired[fi] = true;
            Rec->AssignedEnemy[fi] = -1;
        }
    }
};

void ResetTestEnv() noexcept {
    g_testCtx.ResetAll();
    InitDefaultRulesRangeParams(g_testCtx.RangeParams);
    InitDefaultMoVersesTable();
    DamageMatrixCache::Reset();
    FireControlState::ResetMatch();
}

int AddEnemy(UnitKind kind, uint32_t uid, int32_t x, int32_t y, double hpOverride = -1.0) noexcept {
    const auto& a = GetArchetype(kind);
    const int idx = g_testCtx.EnemyCount++;
    EnemySnap& e = g_testCtx.Enemies[idx];
    e = EnemySnap{};
    e.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x10000u + uid * 16u));
    e.Coord = CoordStruct{ x, y, 0 };
    e.UniqueId = uid;
    e.ArmorIdx = a.ArmorIdx;
    e.EffectiveArmorMult = 1.0;
    const double hp = (hpOverride > 0.0) ? hpOverride : a.MaxHp;
    e.RealRawHp = hp;
    e.EstRawHp = hp;
    e.HealthRatio = static_cast<float>(hp / a.MaxHp);
    e.BaseCost = a.Cost;
    e.LiveThreat = a.StaticThreatDps;
    e.IsBuilding = a.IsBuilding;
    e.IsArmed = (a.StaticThreatDps > 0.0);
    e.IsSuicide = a.IsSuicide;
    e.IsMindControllable = a.IsMindControllable;
    e.IsWarpable = a.IsWarpable;
    e.WarpRemaining = static_cast<int32_t>(hp * 10.0);
    g_testCtx.EnemyGrid.Insert(static_cast<int16_t>(idx), x, y);
    return idx;
}

int AddAlly(UnitKind kind, uint32_t uid, int32_t x, int32_t y, double hpOverride = -1.0) noexcept {
    const auto& a = GetArchetype(kind);
    const int idx = g_testCtx.AllyCount++;
    AllySnap& al = g_testCtx.Allies[idx];
    al = AllySnap{};
    al.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x20000u + uid * 16u));
    al.Coord = CoordStruct{ x, y, 0 };
    al.ArmorIdx = a.ArmorIdx;
    al.MaxRawHp = a.MaxHp;
    al.RealRawHp = (hpOverride > 0.0) ? hpOverride : a.MaxHp;
    al.TargetValue = a.Cost * 0.01 + a.StaticThreatDps * 0.35;
    al.IsArmedPlayerUnit = (a.StaticThreatDps > 0.0);
    g_testCtx.AllyGrid.Insert(static_cast<int16_t>(idx), x, y);
    return idx;
}

int AddFriend(UnitKind kind, uint32_t uid, int32_t x, int32_t y, int16_t curEnemyIdx = -1) noexcept {
    const auto& a = GetArchetype(kind);
    const int idx = g_testCtx.FriendCount++;
    FriendSnap& f = g_testCtx.Friends[idx];
    f = FriendSnap{};
    f.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x20000u + uid * 16u));
    f.Coord = CoordStruct{ x, y, 0 };
    f.UniqueId = uid;
    f.CurEnemyIdx = curEnemyIdx;
    f.HasCurrentTarget = (curEnemyIdx >= 0);
    f.ActiveChannel = a.Channel;
    f.HasTurret = a.HasTurret;
    f.DamageSelf = a.DamageSelf;
    f.InfiniteMindControl = a.InfiniteMindControl;
    f.MaxControlNodes = a.MaxControlNodes;
    f.IsReadySoon = true;
    f.WeaponCount = a.WeaponCount;
    for (uint8_t wi = 0; wi < a.WeaponCount; ++wi) {
        f.Weapons[wi] = BuildResolvedWeapon(a.Weapons[wi], static_cast<int8_t>(wi));
        if (f.Weapons[wi].EffMaxRange > f.MaxQueryRadius) {
            f.MaxQueryRadius = f.Weapons[wi].EffMaxRange;
        }
        if (f.Weapons[wi].BaseVolleyDmg > f.PeakShotDmg) {
            f.PeakShotDmg = f.Weapons[wi].BaseVolleyDmg;
        }
        if (f.Weapons[wi].IsAoe) {
            f.HasAoeWeapon = true;
        }
        if (f.Weapons[wi].SubjectToObstacles) {
            f.NeedsObstacleFallback = true;
        }
        f.ProfileControlMask |= f.Weapons[wi].ControlMask;
    }
    g_testCtx.FriendOrder[idx] = static_cast<int16_t>(idx);
    return idx;
}

// T1: Anti-overkill distribution across two low-HP tanks and one full-HP tank
bool Test1_OverkillDistribution() noexcept {
    ResetTestEnv();
    // 2 low-HP panthers (150 HP each -> 1 Panther AP shot = 180*1.1 = 198 dmg kills 1!) + 1 full HP (450 HP)
    AddEnemy(kUnitPanther, 101, 2000, 1000, 150.0);
    AddEnemy(kUnitPanther, 102, 2050, 1050, 150.0);
    AddEnemy(kUnitPanther, 103, 2100, 1100, 450.0);

    for (int i = 0; i < 4; ++i) {
        AddAlly(kUnitPanther, 201u + i, 1200, 1000 + i * 64);
        AddFriend(kUnitPanther, 201u + i, 1200, 1000 + i * 64);
    }

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);

    TestAssignRecord rec{};
    rec.Reset();
    MockEngineOps ops{ &rec, &g_testCtx };
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(g_testCtx, 100, 64, ops, tel);

    int counts[3] = { 0, 0, 0 };
    for (int i = 0; i < 4; ++i) {
        if (rec.AssignedEnemy[i] >= 0 && rec.AssignedEnemy[i] < 3) {
            ++counts[rec.AssignedEnemy[i]];
        }
    }
    // Each 150 HP panther needs exactly 1 shot (198 >= 150*1.12=168); remaining 2 shots go to full-HP enemy #2.
    return (counts[0] == 1 && counts[1] == 1 && counts[2] == 2);
}

// T2: Tier 0 suicide threat saturation overflow (A1 fix)
bool Test2_Tier0SaturationOverflow() noexcept {
    ResetTestEnv();
    // DEMO has 300 HP -> Tier 0 AllocHp = 300 * 1.60 = 480 HP.
    // Panther AP vs Light = 180 * 0.85 = 153 dmg/shot -> 4 Panthers (612 >= 480) saturate DEMO!
    AddEnemy(kUnitDemo, 101, 1800, 1000, 300.0);
    AddEnemy(kUnitPanther, 102, 1900, 1050, 450.0);
    AddEnemy(kUnitPanther, 103, 1950, 950, 450.0);

    for (int i = 0; i < 8; ++i) {
        AddAlly(kUnitPanther, 201u + i, 1200, 900 + i * 48);
        AddFriend(kUnitPanther, 201u + i, 1200, 900 + i * 48);
    }

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);

    TestAssignRecord rec{};
    rec.Reset();
    MockEngineOps ops{ &rec, &g_testCtx };
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(g_testCtx, 100, 64, ops, tel);

    int onDemo = 0;
    int onOthers = 0;
    for (int i = 0; i < 8; ++i) {
        if (rec.AssignedEnemy[i] == 0) ++onDemo;
        else if (rec.AssignedEnemy[i] > 0) ++onOthers;
    }
    // Exactly 4 shots saturate 480 AllocHp; remaining 4 MUST overflow to normal enemies (not all 8 piling on DEMO)
    return (g_testCtx.Enemies[0].Tier == 0 && onDemo == 4 && onOthers == 4);
}

// T3: Hostage rescue bounty redirects fire to Mastermind (Tier 0) instead of shooting friendly hostage (Tier 2)
bool Test3_HostageRescueBounty() noexcept {
    ResetTestEnv();
    const int masterIdx = AddEnemy(kUnitMind, 101, 2100, 1000, 500.0);
    const int hostageIdx = AddEnemy(kUnitMammoth, 102, 1750, 1000, 950.0);
    g_testCtx.Enemies[hostageIdx].IsHostage = true;
    g_testCtx.Enemies[hostageIdx].MasterIdx = static_cast<int16_t>(masterIdx);

    AddAlly(kUnitPanther, 201, 1200, 1000);
    AddAlly(kUnitPanther, 202, 1200, 1064);
    AddFriend(kUnitPanther, 201, 1200, 1000);
    AddFriend(kUnitPanther, 202, 1200, 1064);

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);

    TestAssignRecord rec{};
    rec.Reset();
    MockEngineOps ops{ &rec, &g_testCtx };
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(g_testCtx, 100, 64, ops, tel);

    return (g_testCtx.Enemies[masterIdx].Tier == 0 &&
            g_testCtx.Enemies[hostageIdx].Tier == 2 &&
            rec.AssignedEnemy[0] == masterIdx &&
            rec.AssignedEnemy[1] == masterIdx);
}

// T4: Severe AOE friendly fire triggers MustClearCurrent -> CeaseFire (A5 fix)
bool Test4_AoeSevereFriendlyFireCease() noexcept {
    ResetTestEnv();
    // Low-value single enemy E2 right in the middle of 4 expensive friendly Mammoth tanks!
    const int eIdx = AddEnemy(kUnitE2, 101, 2400, 1000, 125.0);
    for (int i = 0; i < 4; ++i) {
        AddAlly(kUnitMammoth, 301u + i, 2400 + (i - 1) * 40, 1000 + (i % 2) * 40);
    }
    // ARTY is already targeting that E2; no other enemy exists
    AddAlly(kUnitArty, 201, 1000, 1000);
    AddFriend(kUnitArty, 201, 1000, 1000, static_cast<int16_t>(eIdx));

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);

    TestAssignRecord rec{};
    rec.Reset();
    MockEngineOps ops{ &rec, &g_testCtx };
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(g_testCtx, 100, 64, ops, tel);

    return (rec.CeaseFired[0] && tel.CeaseFires == 1);
}

// T5: Dual-weapon [RIOT] switches to secondary grenade (slot 1) against Garrisoned Building (A8 fix)
bool Test5_RiotDualWeaponSwitch() noexcept {
    ResetTestEnv();
    const int garrIdx = AddEnemy(kUnitGarrisonBld, 101, 1800, 1000);
    AddAlly(kUnitRiot, 201, 1200, 1000);
    AddFriend(kUnitRiot, 201, 1200, 1000);

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);

    TestAssignRecord rec{};
    rec.Reset();
    MockEngineOps ops{ &rec, &g_testCtx };
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(g_testCtx, 100, 64, ops, tel);

    return (rec.AssignedEnemy[0] == garrIdx && rec.AssignedWpn[0] == 1);
}

// T6: Channel M anti-collision + Mastermind overload MustClearCurrent safety stop (A5/A6)
bool Test6_MindControlSafetyAndAntiCollision() noexcept {
    ResetTestEnv();
    const int e0 = AddEnemy(kUnitMammoth, 101, 2000, 1000, 950.0);
    const int e1 = AddEnemy(kUnitMammoth, 102, 2000, 1128, 950.0);

    // MIND #0 and #1: safe (0 nodes, full HP) -> should split onto e0 and e1 (no collision)
    const int f0 = AddFriend(kUnitMind, 201, 1200, 1000);
    const int f1 = AddFriend(kUnitMind, 202, 1200, 1128);
    // MIND #2: already at safe limit (3 nodes) AND low HP (0.60 <= 0.70), currently holding e0 -> MUST cease fire!
    const int f2 = AddFriend(kUnitMind, 203, 1200, 1256, static_cast<int16_t>(e0));
    g_testCtx.Friends[f2].CurControlNodes = 3;
    g_testCtx.Friends[f2].SelfHealthRatio = 0.60f;

    AddAlly(kUnitMind, 201, 1200, 1000);
    AddAlly(kUnitMind, 202, 1200, 1128);
    AddAlly(kUnitMind, 203, 1200, 1256);

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);

    TestAssignRecord rec{};
    rec.Reset();
    MockEngineOps ops{ &rec, &g_testCtx };
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(g_testCtx, 100, 64, ops, tel);

    const bool splitOk = (rec.AssignedEnemy[f0] >= 0 && rec.AssignedEnemy[f1] >= 0 &&
                          rec.AssignedEnemy[f0] != rec.AssignedEnemy[f1] &&
                          (rec.AssignedEnemy[f0] == e0 || rec.AssignedEnemy[f0] == e1));
    const bool overloadStopped = rec.CeaseFired[f2];
    return splitOk && overloadStopped;
}

// T7: Cross-cycle 2-slot LosMemo eliminates cliff A/B ping-pong & skips directly to clear target C (B1)
bool Test7_CliffTwoSlotLosMemo() noexcept {
    ResetTestEnv();
    // E0 and E1 are higher-priority low-HP targets behind a cliff; E2 is full-HP and clear
    AddEnemy(kUnitPanther, 101, 1800, 950, 150.0);
    AddEnemy(kUnitPanther, 102, 1800, 1000, 160.0);
    AddEnemy(kUnitPanther, 103, 1800, 1050, 450.0);

    AddAlly(kUnitPanther, 201, 1200, 1000);
    AddFriend(kUnitPanther, 201, 1200, 1000);

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);

    TestAssignRecord rec{};
    rec.Reset();
    MockEngineOps ops{ &rec, &g_testCtx };
    ops.BlockedPairs[0][0] = true; // Cliff blocks E0
    ops.BlockedPairs[0][1] = true; // Cliff blocks E1

    // Cycle 1 (frame 100): discovers E0 & E1 blocked, falls back to E2, records both into 2-slot LosMemo
    SolveCycleTelemetry tel1{};
    RunSolveAndDispatch(g_testCtx, 100, 64, ops, tel1);
    const bool cycle1Ok = (rec.AssignedEnemy[0] == 2 && tel1.LosBlocked == 2);

    // Cycle 2 (frame 104): resolve LosMemo for shooter 201 (mirrors Step 2) and re-solve
    FriendSnap& f = g_testCtx.Friends[0];
    f.CurEnemyIdx = -1; // Simulate re-evaluating from scratch without moving
    g_testCtx.ResolveLosBlockedForShooter(f.UniqueId, f.Coord, 104, f.LosBlockedEnemyIdx);
    RunEnemySemanticPreprocess(g_testCtx);

    rec.Reset();
    SolveCycleTelemetry tel2{};
    RunSolveAndDispatch(g_testCtx, 104, 64, ops, tel2);
    // Both E0 and E1 must be skipped in Step 3 via 2-slot LosMemo (LosMemoSkips == 2, 0 new LOS blocks!)
    const bool cycle2Ok = (rec.AssignedEnemy[0] == 2 && tel2.LosMemoSkips == 2 && tel2.LosBlocked == 0);
    return cycle1Ok && cycle2Ok;
}

// T8: Cooling obstacle-sensitive units whose GetFireError returns REARM must NOT double-charge
// heavy LOS budget (REARM short-circuits in engine before raycast; only IsCloseEnough runs LOS).
bool Test8_RearmDoesNotDoubleChargeLosBudget() noexcept {
    ResetTestEnv();

    // 4 heavy enemy tanks in range
    for (int i = 0; i < 4; ++i) {
        AddEnemy(kUnitPanther, static_cast<uint32_t>(100 + i), 1600, 1000 + i * 90);
    }

    // 20 cooling obstacle-sensitive shooters (with old double-charge bug, 20 * 2 = 40 > 32 -> BudgetHit!)
    for (int i = 0; i < 20; ++i) {
        const int fi = AddFriend(kUnitPanther, static_cast<uint32_t>(200 + i), 1000, 900 + i * 35);
        FriendSnap& f = g_testCtx.Friends[fi];
        f.RearmLeft = 20;
        f.IsReadySoon = false;
        f.Weapons[0].SubjectToObstacles = true;
        f.NeedsObstacleFallback = true;
    }

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);

    TestAssignRecord rec{};
    rec.Reset();
    struct RearmOps {
        TestAssignRecord* Rec = nullptr;
        const SolverContext* Ctx = nullptr;
        int SelectWeapon(const FriendSnap& f, const EnemySnap&) const noexcept { return f.Weapons[0].SlotIdx; }
        FireError GetFireError(const FriendSnap&, const EnemySnap&, int) const noexcept { return FireError::REARM; }
        bool IsCloseEnough(const FriendSnap&, const EnemySnap&, int) const noexcept { return true; }
        bool VerifySpecialGate(const FriendSnap&, const EnemySnap&) const noexcept { return true; }
        bool AssignTarget(const FriendSnap& f, const EnemySnap&, int enemyIdx, int8_t wi) const noexcept {
            for (int i = 0; i < Ctx->FriendCount; ++i) {
                if (Ctx->Friends[i].UniqueId == f.UniqueId) {
                    Rec->AssignedEnemy[i] = enemyIdx;
                    Rec->AssignedWpn[i] = wi;
                    break;
                }
            }
            return true;
        }
        void CeaseFire(const FriendSnap&) const noexcept {}
    } ops{ &rec, &g_testCtx };

    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(g_testCtx, 120, 64, ops, tel);

    // Exactly 1 heavy LOS check per cooling retarget (20 total, NOT 40), zero false BudgetHit, all 20 retargeted!
    return (tel.Retargets == 20 && tel.LosChecks == 20u && !tel.BudgetHit);
}

// T9: Monotonic staggerSeed guarantees all 3 lazy-LOS stagger buckets (0, 1, 2) are probed
// even when MP FrameSendRate=3/6 causes (currentFrame >> 2) % 3 to skip bucket 1 or 2 forever.
bool Test9_StaggerSeedCoversAllBucketsUnderSendRate3() noexcept {
    ResetTestEnv();

    // Two enemies: E0 (blocked behind cliff, current target of all 3 shooters) and E1 (open fallback)
    const int e0 = AddEnemy(kUnitPanther, 100u, 1600, 1000);
    const int e1 = AddEnemy(kUnitPanther, 101u, 1600, 1250);
    (void)e1;

    // 3 ready obstacle-sensitive shooters with UniqueId % 3 == 0, 1, 2, all currently stuck on E0
    for (int i = 0; i < 3; ++i) {
        const int fi = AddFriend(kUnitPanther, static_cast<uint32_t>(300 + i), 1000, 1000 + i * 80, static_cast<int16_t>(e0));
        FriendSnap& f = g_testCtx.Friends[fi];
        f.RearmLeft = 0;
        f.IsMoving = false;
        f.Weapons[0].SubjectToObstacles = true;
        f.NeedsObstacleFallback = true;
    }

    TestAssignRecord rec{};
    MockEngineOps ops{ &rec, &g_testCtx };
    for (int i = 0; i < 3; ++i) {
        ops.BlockedPairs[i][0] = true; // E0 blocked for all 3 shooters
    }

    // Run 3 solve cycles on SendRate=3/6-like frames (3, 9, 15 where (frame >> 2) % 3 = 0, 2, 0 -> misses bucket 1!)
    const int kFrames[3] = { 3, 9, 15 };
    bool retargeted[3] = { false, false, false };
    for (uint32_t cycle = 0; cycle < 3u; ++cycle) {
        RunEnemySemanticPreprocess(g_testCtx);
        SortFriendShooters(g_testCtx);
        rec.Reset();
        SolveCycleTelemetry tel{};
        RunSolveAndDispatch(g_testCtx, kFrames[cycle], 64, ops, tel, false, 0, cycle);
        for (int i = 0; i < 3; ++i) {
            if (rec.AssignedEnemy[i] == 1) {
                retargeted[i] = true;
                g_testCtx.Friends[i].CurEnemyIdx = 1;
            }
        }
    }
    return retargeted[0] && retargeted[1] && retargeted[2];
}

enum class TestGameMode { Campaign, Skirmish, LAN, Internet, Unknown };

bool TestSessionScope() noexcept {
    using M = TestGameMode;
    using S = SessionScope;
    for (auto mode : { M::Internet, M::Unknown, M::LAN }) {
        for (bool optIn : { false, true }) {
            for (int count : { -1, 0, 1, 2, 8, 9 }) {
                const bool allowed = mode == M::LAN && optIn && (count == 0 || (count >= 2 && count <= 8));
                const auto scope = ClassifySession(mode, optIn, count);
                if (scope != (allowed ? S::ExperimentalLan : S::Silent)) return false;
            }
        }
    }
    for (auto mode : { M::Campaign, M::Skirmish }) {
        const auto scope = ClassifySession(mode, false, 0);
        const auto player = EvaluateAccess(scope, {}, 0, false, false, false);
        if (!player.LocalControl || player.Transmit || player.Announce || player.Execute ||
            EvaluateAccess(scope, {}, 0, true, false, false).LocalControl ||
            EvaluateAccess(scope, {}, 0, false, true, false).LocalControl ||
            EvaluateAccess(scope, {}, 0, false, false, true).LocalControl ||
            EvaluateAccess(scope, {}, -1, false, false, false).LocalControl) return false;
    }
    return true;
}

bool TestLanQuorum() noexcept {
    constexpr auto scope = SessionScope::ExperimentalLan;
    LanRoster roster;
    if (!roster.Add(0, false) || !roster.Add(5, false) || !roster.Add(23, true) ||
        roster.Add(5, false) || roster.Add(-1, false) || roster.Add(24, true)) return false;
    LanAdmission lan;
    lan.Observe(roster, 2, 3, 100, 200, 300);
    lan.Observe(roster, 3, 3, 100, 200, 0);
    if (lan.Roster.Members || lan.Ready()) return false;
    {
        LanAdmission automatic;
        automatic.Observe(roster, 2, 0, 100, 200, 300);
        if (automatic.Roster.Members || automatic.Ready()) return false;
        automatic.Observe(roster, 3, 0, 100, 200, 300);
        if (automatic.Roster.Members != roster.Members || automatic.Ready()) return false;
        automatic.Observe(roster, 2, 0, 100, 200, 300);
        if (!automatic.Blocked) return false;
    }
    lan.Observe(roster, 3, 3, 100, 200, 300);
    if (lan.RecordMode(0, lan.Version, 2) || lan.CanOrder(0)) return false;
    auto legacy = lan;
    if (legacy.RecordMode(0, 1, 2) || !legacy.Blocked) return false;
    const auto obs = EvaluateAccess(scope, lan, 23, false, true, false);
    if (!obs.Announce || obs.Transmit || obs.LocalControl || obs.Execute ||
        EvaluateAccess(scope, lan, 23, true, true, false).Announce) return false;
    // Debug Off and Auto have identical membership requirements. Neither a
    // duplicate nor a local queue success can stand in for a missing observer.
    for (int i : { 5, 0, 5 }) {
        lan.Confirm(i, lan.Version, lan.Fingerprint, lan.Rules);
        const auto a = EvaluateAccess(scope, lan, 0, false, false, false);
        if (a.Transmit || a.LocalControl || a.Execute || lan.CanIssue(0)) return false;
    }
    lan.Confirm(23, lan.Version, lan.Fingerprint, lan.Rules);
    if (lan.CanOrder(0) || lan.RecordMode(23, lan.Version, 2) ||
        lan.RecordMode(0, lan.Version, 3) || !lan.RecordMode(0, lan.Version, 2) ||
        !lan.CanOrder(0) || lan.CanOrder(5) || !lan.RecordMode(0, lan.Version, 0) ||
        lan.CanOrder(0)) return false;
    const auto player = EvaluateAccess(scope, lan, 0, false, false, false);
    if (!player.LocalControl || !player.Transmit || !player.Execute || player.Announce ||
        !lan.CanIssue(5) || lan.CanIssue(23) || lan.CanIssue(1)) return false;
    for (auto a : { EvaluateAccess(scope, lan, 23, false, true, false),
                    EvaluateAccess(scope, lan, 5, false, false, true),
                    EvaluateAccess(scope, lan, -1, true, false, false) }) {
        if (!a.Execute || a.LocalControl || a.Transmit || a.Announce) return false;
    }
    const auto silent = EvaluateAccess(SessionScope::Silent, lan, 0, false, false, false);
    if (silent.Execute || silent.LocalControl || silent.Transmit || silent.Announce) return false;
    for (int reason = 0; reason < 6; ++reason) {
        auto bad = lan;
        switch (reason) {
        case 0: bad.Confirm(5, 1, lan.Fingerprint, lan.Rules); break;
        case 1: bad.Confirm(5, lan.Version, lan.Fingerprint + 1, lan.Rules); break;
        case 2: bad.Confirm(5, lan.Version, lan.Fingerprint, lan.Rules + 1); break;
        case 3: bad.Confirm(7, lan.Version, lan.Fingerprint, lan.Rules); break;
        case 4: bad.Observe(roster, 2, 3, 100, 200, 300); break;
        case 5: bad.Observe(roster, 3, 3, 100, 201, 300); break;
        }
        bad.Observe(roster, 3, 3, 100, 200, 300);
        bad.Confirm(5, lan.Version, lan.Fingerprint, lan.Rules);
        const auto denied = EvaluateAccess(scope, bad, 0, false, false, false);
        if (!bad.Blocked || denied.Execute || denied.Transmit || denied.Announce || denied.LocalControl)
            return false;
    }
    return true;
}

bool TestSyncedOrderAdmission() noexcept {
    // Separate copies for two players, an observer and a recording. Deliberately
    // vary local roles while replaying the same ordered stream on all four.
    LanAdmission copies[4]{};
    LanRoster roster;
    roster.Add(1, false);
    roster.Add(2, false);
    roster.Add(3, true);
    for (auto& peer : copies) peer.Observe(roster, 3, 3, 100, 200, 300);
    for (int sender : {3, 1, 2}) {
        for (auto& peer : copies) {
            peer.Confirm(sender, LanAdmission::Version, copies[sender - 1].Fingerprint, 300);
            if (peer.CanOrder(1) || peer.Ready() != (sender == 2)) return false;
        }
    }
    for (int i = 0; i < 4; ++i) {
        auto& peer = copies[i];
        const auto access = EvaluateAccess(SessionScope::ExperimentalLan, peer, i + 1, i == 3, i == 2, false);
        if (!access.Execute || access.Announce || access.Transmit != (i < 2)) return false;
        if (!peer.RecordMode(1, peer.Version, 2) || !peer.RecordMode(2, peer.Version, 0)) return false;
        if (!peer.CanOrder(1) || peer.CanOrder(2) || peer.CanOrder(3)) return false;
        if (!peer.RecordMode(1, peer.Version, 0) || peer.CanOrder(1)) return false;
        peer = LanAdmission{}; // match reset
        if (peer.Ready() || peer.CanOrder(1) || peer.Confirmed) return false;
    }
    return true;
}

bool TestReadySoonSortUsesExactRearm() noexcept {
    g_testCtx.FriendCount = 6;
    auto friendAt = [](int i, int16_t rearm, double volley, uint32_t uid) {
        auto& f = g_testCtx.Friends[i];
        f = FriendSnap{};
        f.RearmLeft = rearm;
        f.IsReadySoon = rearm <= 10;
        f.PeakShotDmg = volley;
        f.UniqueId = uid;
        g_testCtx.FriendOrder[i] = static_cast<int16_t>(i);
    };
    friendAt(0, 7, 400, 10); // All of these are ReadySoon; the stronger, later one must not leapfrog.
    friendAt(1, 2, 80, 20);
    friendAt(2, 2, 100, 30);
    friendAt(3, 2, 100, 15);
    friendAt(4, 10, 500, 1);
    friendAt(5, 11, 1000, 2);
    constexpr int16_t expected[]{3, 2, 1, 0, 4, 5};
    SortFriendShooters(g_testCtx);
    if (!std::equal(expected, expected + 6, g_testCtx.FriendOrder)) return false;
    // Slot 5 crosses into ReadySoon next frame. It still follows slot 4.
    for (int i = 0; i < 6; ++i) {
        auto& f = g_testCtx.Friends[i];
        --f.RearmLeft;
        f.IsReadySoon = f.RearmLeft <= 10;
    }
    SortFriendShooters(g_testCtx);
    return std::equal(expected, expected + 6, g_testCtx.FriendOrder);
}

bool TestSortPreservesHardLockAndChannelPriority() noexcept {
    g_testCtx.FriendCount = 4;
    for (int i = 0; i < 4; ++i) {
        g_testCtx.Friends[i] = FriendSnap{};
        g_testCtx.Friends[i].UniqueId = static_cast<uint32_t>(i + 1);
        g_testCtx.FriendOrder[i] = static_cast<int16_t>(i);
    }
    g_testCtx.Friends[1].ActiveChannel = ChannelBits::Temporal;
    g_testCtx.Friends[1].RearmLeft = 4;
    g_testCtx.Friends[2].ActiveChannel = ChannelBits::MindControl;
    g_testCtx.Friends[2].RearmLeft = 10;
    g_testCtx.Friends[3].HardLocked = true;
    g_testCtx.Friends[3].RearmLeft = 18;
    g_testCtx.Friends[3].IsReadySoon = false;
    constexpr int16_t expected[]{3, 2, 1, 0};
    SortFriendShooters(g_testCtx);
    return std::equal(expected, expected + 4, g_testCtx.FriendOrder);
}

bool TestTier0AllocationBoundary() noexcept {
    ResetTestEnv();
    AddAlly(kUnitPanther, 201, 1000, 1000);
    const int master = AddEnemy(kUnitPanther, 101, 1200, 1000, 170.0);
    const int hostage = AddEnemy(kUnitPanther, 102, 1220, 1000);
    const int suicide = AddEnemy(kUnitPanther, 103, 1220, 1050, 170.0);
    auto& m = g_testCtx.Enemies[master];
    auto& h = g_testCtx.Enemies[hostage];
    auto& s = g_testCtx.Enemies[suicide];
    h.IsHostage = true;
    h.MasterIdx = static_cast<int16_t>(master);
    s.IsSuicide = true;
    s.IncomingRawDmg = 200.0;

    m.IncomingRawDmg = 199.0;
    RunEnemySemanticPreprocess(g_testCtx);
    if (m.Tier != 0 || !m.IsHostageMaster || !s.IsSuicide || s.Tier != 0 ||
        m.AlreadyLethal || std::abs(m.AllocHp - 1.02) > 1e-6 ||
        s.AlreadyLethal || std::abs(s.AllocHp - 231.2) > 1e-6) return false;
    m.IncomingRawDmg = 200.0;
    RunEnemySemanticPreprocess(g_testCtx);
    return m.AllocHp == 0.0 && m.AlreadyLethal && !s.AlreadyLethal;
}

struct BudgetOps : MockEngineOps {
    uint32_t FinalUid = 0;
    FireError Response = FireError::OK;
    int Calls = 0, RangeChecks = 0, Assignments = 0;
    bool VerifySpecialGate(const FriendSnap& f, const EnemySnap&) noexcept {
        ++Calls;
        return f.UniqueId >= FinalUid;
    }
    int SelectWeapon(const FriendSnap& f, const EnemySnap&) noexcept {
        ++Calls;
        return f.UniqueId < FinalUid ? -1 : 0;
    }
    FireError GetFireError(const FriendSnap&, const EnemySnap&, int) noexcept {
        ++Calls;
        return Response;
    }
    bool IsCloseEnough(const FriendSnap&, const EnemySnap&, int) noexcept {
        ++Calls;
        ++RangeChecks;
        return true;
    }
    bool AssignTarget(const FriendSnap&, const EnemySnap&, int, int8_t) noexcept {
        ++Assignments;
        return true;
    }
};

bool TestProbeBoundary() noexcept {
    for (auto response : { FireError::REARM, FireError::BUSY, FireError::OK }) {
        const bool special = response == FireError::OK;
        for (int prefix : { 60, 61, 62, 63, 64 }) {
            ResetTestEnv();
            auto& ctx = g_testCtx;
            AddEnemy(kUnitPanther, 101, 1500, 1000);
            for (int i = 0; i <= prefix; ++i) {
                auto& f = ctx.Friends[AddFriend(special ? kUnitCryo : kUnitPanther, 200u + i, 1000, 1000)];
                f.Weapons[0].SubjectToObstacles = f.NeedsObstacleFallback = !special;
            }
            RunEnemySemanticPreprocess(ctx);
            SortFriendShooters(ctx);
            const double hp = ctx.Enemies[0].AllocHp;
            BudgetOps ops{};
            ops.FinalUid = 200u + prefix;
            ops.Response = response;
            SolveCycleTelemetry tel{};
            RunSolveAndDispatch(ctx, 100, 20, ops, tel);
            // Invalid slots / failed gates cost one each. Both last paths require three probes.
            const bool fits = prefix + 3 <= 64;
            if (ops.Calls != std::min(prefix + 3, 64) || tel.EngineProbes != ops.Calls ||
                tel.BudgetHit == fits || ops.Assignments != int(fits) || tel.Retargets != int(fits) ||
                ops.RangeChecks != int(fits && !special) || tel.LosChecks != unsigned(ops.RangeChecks) ||
                FireControlState::IsInAutoRetargetCooldown(ops.FinalUid, 100) != fits) return false;
            if (!fits && (ctx.Enemies[0].PendingControlMask || ctx.Enemies[0].AllocHp != hp ||
                          tel.LosBlocked || tel.CeaseFires)) return false;
        }
    }
    return true;
}

bool TestProbeDenialTelemetry() noexcept {
    for (bool hasReplacement : {false, true}) {
        ResetTestEnv();
        auto& ctx = g_testCtx;
        AddEnemy(kUnitMammoth, 101, 1600, 1000);
        const int far = AddEnemy(kUnitMammoth, 102, 5000, 1000);
        // Each failed special gate consumes one probe. Only a real attempt by
        // the final unit should set BudgetHit, even if it already has a target.
        constexpr int limit = solver_cfg::kMaxEngineProbesPerCycle;
        for (int i = 0; i < limit; ++i) AddFriend(kUnitMind, 200u + i, 1000, 1000);
        AddFriend(kUnitMind, 200u + limit, hasReplacement ? 1000 : 9000, 1000,
                  static_cast<int16_t>(hasReplacement ? far : -1));
        RunEnemySemanticPreprocess(ctx);
        SortFriendShooters(ctx);
        BudgetOps ops{};
        ops.FinalUid = 200u + limit;
        SolveCycleTelemetry tel{};
        RunSolveAndDispatch(ctx, 100, 20, ops, tel);
        if (tel.EngineProbes != limit || ops.Calls != limit || tel.BudgetHit != hasReplacement ||
            tel.Retargets || tel.CeaseFires) return false;
    }
    return true;
}

bool TestMindAtBudgetLimit() noexcept {
    for (int prefix : {16, 20, solver_cfg::kMaxEngineProbesPerCycle}) {
        ResetTestEnv();
        auto& ctx = g_testCtx;
        AddEnemy(kUnitMammoth, 101, 8000, 1000);
        const int hurt = AddEnemy(kUnitMammoth, 102, 1600, 1000, 285);
        const int healthy = AddEnemy(kUnitMammoth, 103, 1600, 1200);
        for (int i = 0; i < prefix; ++i) AddFriend(kUnitMind, 200u + i, 7400, 1000);
        for (int current : {hurt, -1, healthy}) {
            auto& f = ctx.Friends[AddFriend(kUnitMind, 400u + ctx.FriendCount, 1000, 1000,
                                             static_cast<int16_t>(current))];
            f.HasCurrentTarget = true; // -1 is a target outside the snapshot.
            f.CurControlNodes = static_cast<int16_t>(ctx.RangeParams.OverloadSafeCount);
        }
        RunEnemySemanticPreprocess(ctx);
        SortFriendShooters(ctx);
        TestAssignRecord rec{};
        BudgetOps ops{};
        ops.Ctx = &ctx;
        ops.Rec = &rec;
        const bool denyGates = prefix == solver_cfg::kMaxEngineProbesPerCycle;
        ops.FinalUid = denyGates ? 400u : 0u;
        SolveCycleTelemetry tel{};
        RunSolveAndDispatch(ctx, 100, denyGates ? 20 : prefix, ops, tel);
        if (tel.Retargets != (denyGates ? 0 : prefix) || tel.EngineProbes != (denyGates ? prefix : 3 * prefix) ||
            tel.CeaseFires != 2 || !rec.CeaseFired[prefix] || !rec.CeaseFired[prefix + 1] ||
            rec.CeaseFired[prefix + 2] || !(ctx.Enemies[healthy].PendingControlMask & ControlBits::MindControl))
            return false;
    }
    return true;
}

bool TestHeavyLosBoundary() noexcept {
    for (int count : { 31, 32, 33 }) {
        ResetTestEnv();
        AddEnemy(kUnitPanther, 101, 1500, 1000, 100000);
        for (int i = 0; i < count; ++i) {
            auto& f = g_testCtx.Friends[AddFriend(kUnitPanther, 200u + i, 1000, 1000)];
            f.NeedsObstacleFallback = f.Weapons[0].SubjectToObstacles = true;
        }
        RunEnemySemanticPreprocess(g_testCtx);
        SortFriendShooters(g_testCtx);
        BudgetOps ops{};
        SolveCycleTelemetry tel{};
        RunSolveAndDispatch(g_testCtx, 100, 64, ops, tel);
        const int accepted = std::min(count, 32);
        if (tel.LosChecks != unsigned(accepted) || ops.Calls != 2 * accepted ||
            tel.Retargets != accepted || tel.BudgetHit != (count > 32)) return false;
    }
    return NeedsRangeRecheck(FireError::REARM) && NeedsRangeRecheck(FireError::BUSY) &&
        !NeedsRangeRecheck(FireError::OK) && !HasCaptureSlot(false, 1, 1) &&
        HasCaptureSlot(false, 0, 1) && HasCaptureSlot(true, 3, 1);
}

bool TestLosCollision() noexcept {
    ResetTestEnv();
    auto& ctx = g_testCtx;
    const CoordStruct xy{1000, 1000, 0};
    for (uint32_t uid : {1000u, 1001u, 1002u}) AddEnemy(kUnitPanther, uid, xy.X, xy.Y);
    ctx.RecordLosBlocked(1, xy, 1000, xy, 0);
    ctx.RecordLosBlocked(611, xy, 1001, xy, 50);
    ctx.RecordLosBlocked(611, xy, 1002, xy, 80);
    int16_t idx[2]{};
    ctx.ResolveLosBlockedForShooter(611, xy, 81, idx);
    int copies = 0;
    for (const auto& entry : ctx.LosMemo) copies += entry.ShooterUid == 611;
    return ctx.HashUid<solver_cfg::kLosMemoTableSize>(1) == ctx.HashUid<solver_cfg::kLosMemoTableSize>(611) &&
        copies == 1 &&
        ((idx[0] == 1 && idx[1] == 2) || (idx[0] == 2 && idx[1] == 1));
}

bool TestEnemyUidMap() noexcept {
    ResetTestEnv();
    auto& ctx = g_testCtx;
    // Exercise the upper half of the 1024-slot map and overflow its 32-step window.
    constexpr auto slot = SolverContext::HashUid<solver_cfg::kPtrMapSize>(1);
    static_assert(slot >= solver_cfg::kPtrMapSize / 2);
    for (uint32_t uid = 1; uid < 100000 && ctx.EnemyCount < 33; ++uid) {
        if (ctx.HashUid<solver_cfg::kPtrMapSize>(uid) == slot) AddEnemy(kUnitPanther, uid, 1000, 1000);
    }
    RunEnemySemanticPreprocess(ctx);
    if (ctx.EnemyCount != 33 || ctx.EnemyUidMap[slot].Uid != 1) return false;
    for (int i = 0; i < ctx.EnemyCount; ++i) {
        if (ctx.FindEnemyIndexByUidFast(ctx.Enemies[i].UniqueId) != i) return false;
    }
    ctx.EnemyCount = 1;
    ctx.Enemies[0].UniqueId = 42;
    RunEnemySemanticPreprocess(ctx);
    return ctx.FindEnemyIndexByUidFast(1) < 0 && ctx.FindEnemyIndexByUidFast(42) == 0;
}

bool TestWarpReservation() noexcept {
    ResetTestEnv();
    auto& ctx = g_testCtx;
    AddEnemy(kUnitPanther, 101, 1500, 1000);
    AddFriend(kUnitCleg, 200, 1000, 1000);
    RunEnemySemanticPreprocess(ctx);
    SortFriendShooters(ctx);
    MockEngineOps ops{ nullptr, &ctx };
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(ctx, 100, 20, ops, tel);
    auto& target = ctx.Enemies[0];
    if (tel.Retargets != 1 || !target.PendingWarp || target.IsBeingWarped) return false;
    target.IsBeingWarped = true;
    RunEnemySemanticPreprocess(ctx);
    return !target.PendingWarp && target.IsBeingWarped;
}

bool TestBurstAndSplash() noexcept {
    if (RemainingShots(3, 0, false) != 3 || RemainingShots(3, 1, false) != 2 ||
        RemainingShots(3, 2, false) != 1 || RemainingShots(3, 0, true) != 1 ||
        RemainingShots(3, 3, false) != 1 || RemainingShots(3, -1, false) != 1) return false;
    if (InitialWarp(5400, 344, 1) != 3440 || InitialWarp(5400, 344, 0.5) != 4420 ||
        InitialWarp(5400, 344, 0) != 5400) return false;
    ResetTestEnv();
    auto& ctx = g_testCtx;
    auto& center = ctx.Enemies[AddEnemy(kUnitPanther, 101, 1500, 1000)];
    auto& nearUnit = ctx.Enemies[AddEnemy(kUnitPanther, 102, 1576, 1001)];
    auto& gun = ctx.Friends[AddFriend(kUnitPanther, 201, 1000, 1000)].Weapons[0];
    gun.SplashRadiusLeptons = 76; // 0.3 cells
    gun.Rounds = 1;
    gun.BaseVolleyDmg = 100;
    gun.PercentAtMax = 0.5f;
    if (BlastDistance(center, nearUnit, 76, false) != 76 ||
        BlastDistance(center, nearUnit, 76, true) != -1) return false;
    nearUnit.Coord.Z = 20;
    if (BlastDistance(center, nearUnit, 76, false) != -1) return false;
    nearUnit.Coord.Z = 0;
    const auto cv = DamageMatrixCache::Query(gun.Warhead, nearUnit.ArmorIdx);
    const auto expected = VolleyRawDamage(gun, nearUnit.Defense, cv.Verses, ctx.RangeParams.MaxDamage, 76);
    CreditNeighbors(ctx, gun, 0, 1.0, true);
    if (expected <= 0 || nearUnit.IncomingRawDmg != expected || center.IncomingRawDmg != 0) return false;
    nearUnit.Defense.Flags |= hit::Immune;
    CreditNeighbors(ctx, gun, 0, 1.0, true);
    if (nearUnit.IncomingRawDmg != expected) return false;
    nearUnit.IsInAir = true;
    if (BlastDistance(center, nearUnit, 76, false) != -1) return false;
    center.IsInAir = true;
    if (BlastDistance(center, nearUnit, 76, false) != 76) return false;
    nearUnit.IsAircraft = true;
    return BlastDistance(center, nearUnit, 76, false) == 38;
}

bool TestSplitForecast() noexcept {
    ResetTestEnv();
    auto& ctx = g_testCtx;
    auto& center = ctx.Enemies[AddEnemy(kUnitPanther, 101, 1500, 1000)];
    ResolvedWeapon gun{};
    gun.Split = {12, 0, false};
    if (ImpactForecast(ctx, gun, center).CenterShots() != 1.0) return false;
    gun.Split = {2, 0.65, false};
    if (std::abs(ImpactForecast(ctx, gun, center).CenterShots() - 1.65) > 1e-9) return false;
    gun.Split = {12, 0, false};
    for (int i = 1; i < 24; ++i) AddEnemy(kUnitPanther, 101u+i, 1500+10*i, 1000);
    AddEnemy(kUnitPanther, 200, 1500+1280, 1000);
    ctx.Enemies[AddEnemy(kUnitPanther, 201, 1500, 1000)].IsInAir = true;
    const ImpactForecast plan(ctx, gun, center);
    return plan.CenterShots() == 0.5 && plan.PerCandidate == 0.5;
}

bool TestEngineArithmetic() noexcept {
    if (engine_math::BlastNorm(0) != 0 || engine_math::BlastNorm(129 * 129) != 129 ||
        engine_math::BlastNorm(255 * 255 + 32 * 32) != 257) return false;
    EnemySnap center{}, victim{};
    victim.Coord = {255, 32, 0};
    if (BlastDistance(center, victim, 256, false) != -1 ||
        BlastDistance(center, victim, 257, false) != 257) return false;
    if (hit::Loss(41, {}, {}, 1, 1000, 0, 68, 0.22f) != 41 ||
        engine_math::Falloff(100, 100, 100, 0.25f) != 25 ||
        engine_math::Falloff(100, 50, 100, 0.20f) != 60 ||
        engine_math::Falloff(41, 0, 0, 0.22f) != 41) return false;
    return InitialWarp(10500, 875, 1) == 8750 && InitialWarp(3200, 14, 1) == 140 &&
           InitialWarp(5400, 116, engine_math::Percent(25)) == 4340 &&
           InitialWarp(5400, 116, 0.5) == 3280 && InitialWarp(5400, 116, 1) == 1160 &&
           InitialWarp(1000, 50, 2) == 1 && InitialWarp(1000, 50, -1) == 1500;
}

bool TestRelativeDamage() noexcept {
    hit::Target t{};
    t.HP = 135;
    t.Strength = 160;
    t.Kind = hit::Category::Infantry;
    t.SetArmor(1.3, 1);
    ResolvedWeapon w{};
    w.Rounds = 2;
    w.BaseVolleyDmg = 108;
    auto& ext = w.Impact.Ext;
    ext.IsRelative = true;
    if (hit::Loss(54, t, w.Impact, 1, 1000) != 0) return false;
    ext.Relative[2] = -50;
    if (hit::Loss(54, t, w.Impact, 1, 1000) != 67 ||
        VolleyRawDamage(w, t, 1, 1000) != (67 + 34) * t.Scale()) return false;
    t.HP = 35;
    if (hit::Loss(54, t, w.Impact, 1, 1000) != 17) return false;
    ext.Relative[2] = 50;
    return hit::Loss(1, t, w.Impact, 1, 1000) == 80 &&
           hit::Loss(54, t, w.Impact, 0.5, 1000, 50, 100, 0.5f) == 30 &&
           hit::Loss(54, t, w.Impact, 1, 20) == 20;
}

bool TestAirAndHouseEffects() noexcept {
    hit::Target t{};
    t.Airborne = true;
    t.Height = 500;
    hit::Warhead wh{};
    wh.Ext.AirThreshold = 500;
    if (hit::Loss(54, t, wh, 1, 1000) ||
        hit::Loss(54, t, wh, 1, 1000, 0, 0, 1, 0, 501) != 54)
        return false;
    wh.SourceHouse = t.House = 0;
    wh.Allies = 1u << 1;
    if (wh.Affects(t, false) || !wh.Affects(t, true)) return false;
    wh.Ext.Owner = 1;
    if (!wh.Affects(t, false)) return false;
    wh.Ext.Owner = 0;
    if (wh.Affects(t, true)) return false;
    t.House = 1;
    if (!wh.Affects(t, true) || wh.Affects(t, false)) return false;
    t.House = 2;
    if (!wh.Affects(t, false)) return false;
    wh.Ext.Enemies = false;
    return !wh.Affects(t, true);
}

bool TestSplitLockAndRedraw() noexcept {
    ResetTestEnv();
    auto& ctx = g_testCtx;
    auto& center = ctx.Enemies[AddEnemy(kUnitPanther, 101, 1500, 1000)];
    ResolvedWeapon gun{};
    gun.Split = {2, 1, false};
    gun.Impact.Ext.Enemies = false;
    const ImpactForecast locked(ctx, gun, center);
    // The aim may lock through the pool filter. Damage must still be denied.
    return !locked.Eligible(center) && locked.CenterShots() == 2.0 &&
           locked.Neighbor(center, 0, 1, 1000) == 0.0;
}

bool TestPerShotDamage() noexcept {
    hit::Firepower fp{};
    fp.Combat = static_cast<double>(1.4f);
    if (hit::Launch(25, fp) != 34 || hit::Launch(80, fp) != 111 || hit::Launch(16, fp) != 22)
        return false;
    fp.Base = 0.75;
    fp.Bunker = 1.4f;
    fp.OpenTopped = 1.1f;
    if (hit::Launch(15, fp) != 23) return false; // 11 -> 15 -> 21 -> 23
    hit::Target t{};
    t.SetArmor(1.3f, 1.0, 1.4f);
    hit::Warhead wh{};
    wh.ProneDamage = 0.5;
    t.Flags |= hit::Prone;
    if (hit::Armored(17, t, wh) != 4 || hit::Loss(1, t, wh, 0.2, 100) != 0) return false;
    t.Flags |= hit::NonC4Building;
    if (hit::Loss(1, t, wh, 0.2, 100) != 1) return false;
    t = {};
    t.SetArmor(1.3f, 1.0);
    if (hit::Loss(16, t, wh, 0.8, 10000) != 9 ||
        hit::Loss(54, t, wh, 1.0, 10000) != 41 ||
        hit::Loss(16, t, wh, 0.8, 10000, 75, 100, 0.25f) != 4 ||
        hit::Detonation(54, 128) != 27 || hit::Detonation(54, 256) != 54) return false;
    ResolvedWeapon w{};
    w.Rounds = 2;
    w.BaseVolleyDmg = 32;
    if (VolleyRawDamage(w, t, 0.8, 10000) != 18 * t.Scale() ||
        VolleyRawDamage(w, t, 1.0, 7) != 14 * t.Scale()) return false;
    t.SetArmor(0, 0.75);
    return (t.Flags & hit::FallbackArmor) && t.Scale() == 0.75;
}

bool TestDamageImmunity() noexcept {
    hit::Target t{};
    hit::Warhead w{};
    for (auto flag : {hit::Radiation, hit::Poison, hit::Psychic, hit::Ordinary, hit::Penetrating}) {
        t.Flags = flag;
        w.Flags = flag;
        if (hit::Loss(100, t, w, 1.0, 1000)) return false;
        w.Flags = flag == hit::Ordinary ? hit::Penetrating : hit::Ordinary;
        if (hit::Loss(100, t, w, 1.0, 1000) != 100) return false;
    }
    t.Flags = hit::Immune;
    if (hit::Loss(100, t, w, 1.0, 1000)) return false;
    t.Flags = 0;
    t.ImmuneSourceType = 42;
    return hit::Blocked(t, w, 42) && !hit::Blocked(t, w, 0) && !hit::Blocked(t, w, 43);
}

bool TestMpB3CodecAndPendingTable() noexcept {
    // 1. Ping round-trip & bad magic/check rejection
    const uint32_t pingP2 = b3::EncodePingPayload2(0x1234u);
    uint16_t pingSeq = 0;
    if (!b3::DecodePingPayload(pingP2, b3::kPingCheckByte, pingSeq) || pingSeq != 0x1234u) return false;
    if (b3::DecodePingPayload(pingP2, 0x00u, pingSeq)) return false;
    if (b3::DecodePingPayload(0x00001234u, b3::kPingCheckByte, pingSeq)) return false;

    // 2. ModeStatus round-trip & rejection
    const uint32_t stP1 = b3::EncodeModeStatusPayload1(2u, FireControlMode::AllUnits);
    const uint32_t stP2 = b3::EncodeModeStatusPayload2(42u);
    uint8_t ver = 0, mode = 0;
    if (!b3::DecodeModeStatusPayload(stP1, stP2, b3::kStatusCheckByte, ver, mode) ||
        ver != 2u || mode != static_cast<uint8_t>(FireControlMode::AllUnits)) return false;
    if (b3::DecodeModeStatusPayload(stP1, stP2, 0x00u, ver, mode)) return false;

    // 3. Retarget flags validation (reserved bits must be zero)
    const uint8_t rtFlags = b3::EncodeRetargetFlags(true, true);
    if (!b3::IsValidRetargetFlags(rtFlags)) return false;
    if (b3::IsValidRetargetFlags(static_cast<uint8_t>(rtFlags | b3::kRetargetReservedMask))) return false;
    if (b3::IsValidRetargetFlags(0xB0u)) return false;

    // 4. CeaseFire payload round-trip & out-of-range reason rejection
    const uint32_t cfP2 = b3::EncodeCeaseFirePayload2(3u, 0x0ABCu);
    uint8_t rawReason = 0;
    if (b3::DecodeCeaseFirePayload(cfP2, b3::kCeaseCheckByte, rawReason) != b3::CeaseDecodeStatus::Ok ||
        rawReason != 3u) return false;
    const uint32_t badReasonP2 = b3::EncodeCeaseFirePayload2(9u, 1u);
    if (b3::DecodeCeaseFirePayload(badReasonP2, b3::kCeaseCheckByte, rawReason) != b3::CeaseDecodeStatus::BadReason) return false;
    if (b3::DecodeCeaseFirePayload(cfP2, 0xFFu, rawReason) != b3::CeaseDecodeStatus::BadMagic) return false;

    // 5. PendingOrderTable lifecycle (record, lookahead, expire, consume, clear)
    static b3::PendingOrderTable table{};
    table.Reset();
    table.RecordRetarget(1001u, 2002u, 100, 24);
    if (table.GetPendingRetargetTarget(1001u, 110) != 2002u) return false;
    if (table.GetPendingRetargetTarget(1001u, 124) != 0u) return false;
    table.ConsumeRetarget(1001u, 9999u); // mismatched target must NOT consume
    if (table.GetPendingRetargetTarget(1001u, 110) != 2002u) return false;
    table.ConsumeRetarget(1001u, 2002u);
    if (table.GetPendingRetargetTarget(1001u, 110) != 0u) return false;

    table.RecordCeaseFire(1001u, 2u, 120, 20);
    const auto* ce = table.Find(1001u);
    if (!ce || ce->Kind != b3::PendingKind::CeaseFire || ce->Reason != 2u) return false;
    table.ClearUnit(1001u);
    return table.Find(1001u)->Kind == b3::PendingKind::None;
}

} // namespace

UnitTestSummary RunOfflineUnitTests() noexcept {
    struct Case {
        const char* Name;
        bool (*Fn)() noexcept;
    };
    static const Case kCases[] = {
        { "T1_OverkillDistribution",           Test1_OverkillDistribution },
        { "T2_Tier0SaturationOverflow (A1)",   Test2_Tier0SaturationOverflow },
        { "T3_HostageRescueBounty (Step1/A3)", Test3_HostageRescueBounty },
        { "T4_AoeSevereFriendlyFireCease (A5)",Test4_AoeSevereFriendlyFireCease },
        { "T5_RiotDualWeaponSwitch (A8)",      Test5_RiotDualWeaponSwitch },
        { "T6_MindControlOverload&Split (A5)", Test6_MindControlSafetyAndAntiCollision },
        { "T7_CliffTwoSlotLosMemo (B1)",       Test7_CliffTwoSlotLosMemo },
        { "T8_RearmNoDoubleLosBudget",         Test8_RearmDoesNotDoubleChargeLosBudget },
        { "T9_StaggerSeedUnderSendRate3",      Test9_StaggerSeedCoversAllBucketsUnderSendRate3 },
        { "T10_SessionScope",                  TestSessionScope },
        { "T11_LanQuorumPlayersObserverReplay", TestLanQuorum },
        { "T12_NativeProbeBudgetBoundary",     TestProbeBoundary },
        { "T13_HeavyLosBudgetBoundary",         TestHeavyLosBoundary },
        { "T14_LosMemoExpiredCollision",        TestLosCollision },
        { "T15_WarpInputVsReservation",         TestWarpReservation },
        { "T16_SyncedOrderAdmission",           TestSyncedOrderAdmission },
        { "T17_ReadySoonSortUsesExactRearm",    TestReadySoonSortUsesExactRearm },
        { "T18_HardLockAndChannelPriority",     TestSortPreservesHardLockAndChannelPriority },
        { "T19_Tier0AllocationBoundary",       TestTier0AllocationBoundary },
        { "T20_PerShotDamage",                TestPerShotDamage },
        { "T21_DamageImmunity",               TestDamageImmunity },
        { "T22_BurstAndSplash",                TestBurstAndSplash },
        { "T23_SplitForecast",                 TestSplitForecast },
        { "T24_RelativeDamage",                 TestRelativeDamage },
        { "T25_AirAndHouseEffects",             TestAirAndHouseEffects },
        { "T26_SplitLockAndRedraw",             TestSplitLockAndRedraw },
        { "T27_EngineArithmetic",              TestEngineArithmetic },
        { "T28_MpB3CodecAndPendingTable",      TestMpB3CodecAndPendingTable },
        { "T29_ProbeDenialTelemetry",          TestProbeDenialTelemetry },
        { "T30_MindAtBudgetLimit",             TestMindAtBudgetLimit },
        { "T31_EnemyUidMap",                   TestEnemyUidMap }
    };

    UnitTestSummary sum{};
    std::printf("====================================================================\n");
    std::printf(" [LEVEL 1] Deterministic Production-Solver Regression Tests\n");
    std::printf("====================================================================\n");

    for (const auto& c : kCases) {
        ++sum.Total;
        const bool ok = c.Fn();
        if (ok) {
            ++sum.Passed;
            std::printf("  [PASS] %s\n", c.Name);
        } else {
            ++sum.Failed;
            std::printf("  [FAIL] %s\n", c.Name);
        }
    }
    std::printf("--------------------------------------------------------------------\n");
    std::printf(" Unit Tests: %d/%d passed\n\n", sum.Passed, sum.Total);
    return sum;
}

} // namespace sfc::sim
