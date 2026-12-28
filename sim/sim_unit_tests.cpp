#include "sim_unit_tests.h"

#include "offline_ares_stub.h"
#include "rules_loader.h"
#include "sim_unit_db.h"

#include "control/fire_control_state.h"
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
    return ctx.HashUid(1) == ctx.HashUid(611) && copies == 1 &&
        ((idx[0] == 1 && idx[1] == 2) || (idx[0] == 2 && idx[1] == 1));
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
    if (InitialWarp(5400, 344, 1) != 3439 || InitialWarp(5400, 344, 0.5) != 4419 ||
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
    unsigned short before, after;
    __asm fnstcw before
    if (engine_math::BlastNorm(0) != 0 || engine_math::BlastNorm(129 * 129) != 128 ||
        engine_math::BlastNorm(255 * 255 + 32 * 32) != 256) return false;
    EnemySnap center{}, victim{};
    victim.Coord = {255, 32, 0};
    if (BlastDistance(center, victim, 256, false) != 256 ||
        BlastDistance(center, victim, 256, false, true) != -1) return false;
    if (hit::Loss(41, {}, {}, 1, 1000, 0, 68, 0.22f) != 41 ||
        engine_math::Falloff(100, 100, 100, 0.25f) != 25 ||
        engine_math::Falloff(41, 0, 0, 0.22f) != 41) return false;
    if (InitialWarp(10500, 875, 1) != 8749 || InitialWarp(3200, 14, 1) != 140 ||
        InitialWarp(5400, 116, engine_math::Percent(25)) != 4339 ||
        InitialWarp(5400, 116, 0.5) != 3279 || InitialWarp(5400, 116, 1) != 1159 ||
        InitialWarp(1000, 50, 2) != 1 || InitialWarp(1000, 50, -1) != 1500) return false;
    __asm fnstcw after
    return before == after;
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
        hit::Loss(54, t, wh, 1, 1000, 0, 0, 1, 0, 501) != 54 ||
        hit::BlastHeight(415, true, true) != 415 || hit::BlastHeight(416, true, true) != 0 ||
        hit::BlastHeight(416, false, true) != 416 || hit::BlastHeight(416, true, false) != 416)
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
    if (locked.Eligible(center) || locked.CenterShots() != 2 || locked.Neighbor(center, 0, 1, 1000))
        return false;
    return std::abs(ShooterDraws(2, 1, 0) - 0.375) < 1e-9 &&
           ShooterDraws(2, 2, 0) == 1 && ShooterDraws(2, 2, 1) == 0 &&
           ShooterDraws(64, 64, 0.99999999) > 0;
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
        { "T27_EngineArithmetic",              TestEngineArithmetic }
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

namespace {

void ResetRealTestCtx(RulesMoDb& db) noexcept {
    g_testCtx.ResetAll();
    g_testCtx.RangeParams = db.RangeParams();
    db.ApplyToOfflineStub();
    FireControlState::ResetMatch();
}

int AddRealEnemy(RulesMoDb& db, const char* unitId, int32_t x, int32_t y, double hpFrac = 1.0, double incoming = 0.0) noexcept {
    const RealUnitDef* d = db.ResolveUnit(unitId);
    if (!d) return -1;
    const int idx = g_testCtx.EnemyCount++;
    EnemySnap& e = g_testCtx.Enemies[idx];
    e = EnemySnap{};
    e.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x30000 + idx * 16));
    e.Coord = CoordStruct{ x, y, 0 };
    e.UniqueId = static_cast<uint32_t>(3000 + idx);
    e.ArmorIdx = d->ArmorIdx;
    e.Defense.Flags = d->DefenseFlags;
    e.EffectiveArmorMult = 1.0;
    e.RealRawHp = std::max(1.0, d->MaxHp * hpFrac);
    e.EstRawHp = e.RealRawHp;
    e.IncomingRawDmg = incoming;
    e.HealthRatio = static_cast<float>(hpFrac);
    e.BaseCost = d->Cost;
    e.LiveThreat = d->StaticThreatDps;
    e.IsInAir = d->IsInAir;
    e.IsBuilding = d->IsBuilding;
    e.IsArmed = (d->StaticThreatDps > 0.0);
    e.IsSuicide = d->IsSuicide;
    e.IsMindControllable = d->IsMindControllable;
    e.IsWarpable = d->IsWarpable;
    e.WarpRemaining = static_cast<int>(d->MaxHp * 10.0);
    g_testCtx.EnemyGrid.Insert(static_cast<int16_t>(idx), x, y);
    return idx;
}

int AddRealAlly(RulesMoDb& db, const char* unitId, int32_t x, int32_t y, double hpFrac = 1.0) noexcept {
    const RealUnitDef* d = db.ResolveUnit(unitId);
    if (!d) return -1;
    const int idx = g_testCtx.AllyCount++;
    AllySnap& a = g_testCtx.Allies[idx];
    a = AllySnap{};
    a.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x40000 + idx * 16));
    a.Coord = CoordStruct{ x, y, 0 };
    a.ArmorIdx = d->ArmorIdx;
    a.Defense.Flags = d->DefenseFlags;
    if (d->TypeImmune) a.Defense.ImmuneSourceType = d->TypeKey;
    a.MaxRawHp = d->MaxHp;
    a.RealRawHp = std::max(1.0, d->MaxHp * hpFrac);
    a.TargetValue = d->Cost * 0.01 + d->StaticThreatDps * 0.35;
    a.IsInAir = d->IsInAir;
    a.IsArmedPlayerUnit = (d->StaticThreatDps > 0.0);
    g_testCtx.AllyGrid.Insert(static_cast<int16_t>(idx), x, y);
    return idx;
}

int AddRealFriend(RulesMoDb& db, const char* unitId, int32_t x, int32_t y, int16_t rearmLeft = 0) noexcept {
    const RealUnitDef* d = db.ResolveUnit(unitId);
    if (!d) return -1;
    const int idx = g_testCtx.FriendCount++;
    FriendSnap& f = g_testCtx.Friends[idx];
    f = FriendSnap{};
    f.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x50000 + idx * 16));
    f.Coord = CoordStruct{ x, y, 0 };
    f.UniqueId = static_cast<uint32_t>(4000 + idx);
    f.RearmLeft = rearmLeft;
    f.IsReadySoon = (rearmLeft <= 10);
    f.ActiveChannel = d->Channel;
    f.NavalTargeting = d->NavalTargeting;
    f.HasTurret = d->HasTurret;
    f.IsTurretlessSlowTurn = d->IsTurretlessSlowTurn;
    f.HasEmpEffect = d->HasEmpEffect;
    f.DamageSelf = d->DamageSelf;
    f.IsInAir = d->IsInAir;
    f.EffFirepowerMult = 1.0;
    f.MaxControlNodes = d->MaxControlNodes;
    f.InfiniteMindControl = d->InfiniteMindControl;
    f.SelfHealthRatio = 1.0f;
    f.WeaponCount = d->WeaponCount;
    for (uint8_t wi = 0; wi < d->WeaponCount; ++wi) {
        f.Weapons[wi] = BuildResolvedWeaponFromReal(d->Weapons[wi], static_cast<int8_t>(wi));
        f.Weapons[wi].SourceType = d->TypeKey;
        if (f.Weapons[wi].EffMaxRange > f.MaxQueryRadius) {
            f.MaxQueryRadius = f.Weapons[wi].EffMaxRange;
        }
        if (f.Weapons[wi].BaseVolleyDmg > f.PeakShotDmg) {
            f.PeakShotDmg = f.Weapons[wi].BaseVolleyDmg;
        }
        if (f.Weapons[wi].IsAoe) f.HasAoeWeapon = true;
        if (f.Weapons[wi].SubjectToObstacles) f.NeedsObstacleFallback = true;
        f.ProfileControlMask |= f.Weapons[wi].ControlMask;
    }
    g_testCtx.FriendOrder[idx] = static_cast<int16_t>(idx);
    return idx;
}

struct RealBoundaryEngineOps {
    bool ForceRearmBeforeRange = false;
    int  BlockedEnemyIdx = -1;
    int  OutOfRangeEnemyIdx = -1;
    mutable int IsCloseEnoughCalls = 0;
    int  AssignedEnemy[16]{};
    int8_t AssignedWpn[16]{};
    int8_t ForceSlot[16]{};
    bool Ceased[16]{};

    RealBoundaryEngineOps() noexcept {
        for (int i = 0; i < 16; ++i) {
            AssignedEnemy[i] = -1;
            AssignedWpn[i] = -1;
            ForceSlot[i] = -1;
            Ceased[i] = false;
        }
    }

    int FriendIndex(const FriendSnap& f) const noexcept {
        return static_cast<int>(f.UniqueId - 4000u);
    }
    int EnemyIndex(const EnemySnap& e) const noexcept {
        return static_cast<int>(e.UniqueId - 3000u);
    }

    int SelectWeapon(const FriendSnap& f, const EnemySnap& e) const noexcept {
        const int fi = FriendIndex(f);
        if (fi >= 0 && fi < 16 && ForceSlot[fi] >= 0) {
            return ForceSlot[fi];
        }
        if (f.WeaponCount <= 1) return (f.WeaponCount == 1) ? f.Weapons[0].SlotIdx : 0;
        const CachedVerses cv0 = DamageMatrixCache::Query(f.Weapons[0].Warhead, e.ArmorIdx);
        if (!cv0.Valid || cv0.Verses <= 0.0001f) return f.Weapons[1].SlotIdx;
        return f.Weapons[0].SlotIdx;
    }

    FireError GetFireError(const FriendSnap& f, const EnemySnap& e, int /*nativeSlot*/) const noexcept {
        const int ei = EnemyIndex(e);
        if (ForceRearmBeforeRange && f.RearmLeft > 0) {
            return FireError::REARM; // Exact YR techno.cpp:3069 short-circuit!
        }
        if (ei == BlockedEnemyIdx || ei == OutOfRangeEnemyIdx) {
            return FireError::RANGE;
        }
        return (f.RearmLeft > 0) ? FireError::REARM : FireError::OK;
    }

    bool IsCloseEnough(const FriendSnap& /*f*/, const EnemySnap& e, int /*nativeSlot*/) const noexcept {
        ++IsCloseEnoughCalls;
        const int ei = EnemyIndex(e);
        return (ei != BlockedEnemyIdx && ei != OutOfRangeEnemyIdx);
    }

    bool VerifySpecialGate(const FriendSnap& /*f*/, const EnemySnap& /*e*/) const noexcept {
        return true;
    }

    bool AssignTarget(const FriendSnap& f, const EnemySnap& /*e*/, int enemyIdx, int8_t wpnIdx) const noexcept {
        const int fi = FriendIndex(f);
        if (fi >= 0 && fi < 16) {
            const_cast<RealBoundaryEngineOps*>(this)->AssignedEnemy[fi] = enemyIdx;
            const_cast<RealBoundaryEngineOps*>(this)->AssignedWpn[fi] = wpnIdx;
        }
        return true;
    }

    void CeaseFire(const FriendSnap& f) const noexcept {
        const int fi = FriendIndex(f);
        if (fi >= 0 && fi < 16) {
            const_cast<RealBoundaryEngineOps*>(this)->Ceased[fi] = true;
        }
    }
};

// R_T1: Real MO RIOT dual-weapon switch (RiotGunWH vs RiotGrenadeWH) & PassiveAcquire on heavy armor
bool TestReal_RiotDualWeapon(RulesMoDb& db) noexcept {
    ResetRealTestCtx(db);
    const int eInf  = AddRealEnemy(db, "E2",      1500, 1000, 1.0);
    const int eTank = AddRealEnemy(db, "PANTHER", 1450, 1000, 1.0);
    const int fRiot = AddRealFriend(db, "RIOT",   1000, 1000, 0);
    if (eInf < 0 || eTank < 0 || fRiot < 0) return false;
    if (g_testCtx.Friends[fRiot].WeaponCount < 2) return false;

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);
    RealBoundaryEngineOps ops{};
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(g_testCtx, 100, 64, ops, tel);

    // RiotGunWH has PA=0 vs heavy (PANTHER), PA=1 vs none/flak (E2); RIOT must target E2 with primary!
    return (ops.AssignedEnemy[fRiot] == eInf && ops.AssignedWpn[fRiot] == 0);
}

// R_T2: Real MO PANTHER in cooldown (RearmLeft=8) + REARM-before-RANGE engine order
// Must pierce REARM via IsCloseEnough(), reject cliff-blocked enemy 0, record LOS memo, and pick open enemy 1!
bool TestReal_RearmPiercingLosAndMemo(RulesMoDb& db) noexcept {
    ResetRealTestCtx(db);
    const int eBlocked = AddRealEnemy(db, "PANTHER", 1600, 1000, 0.25); // Closer & low HP -> top score, but cliff-blocked
    const int eOpen    = AddRealEnemy(db, "PANTHER", 1900, 1000, 1.00); // Open LOS
    const int fPanther = AddRealFriend(db, "PANTHER", 1000, 1000, 8);   // Cooling down -> GetFireError returns REARM!
    if (eBlocked < 0 || eOpen < 0 || fPanther < 0) return false;
    // Force SubjectToObstacles on weapon 0 to guarantee cliff-LOS sensitivity
    g_testCtx.Friends[fPanther].Weapons[0].SubjectToObstacles = true;
    g_testCtx.Friends[fPanther].NeedsObstacleFallback = true;

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);
    RealBoundaryEngineOps ops{};
    ops.ForceRearmBeforeRange = true;
    ops.BlockedEnemyIdx = eBlocked;
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(g_testCtx, 120, 64, ops, tel);

    const bool piercedAndSwitched =
        (ops.IsCloseEnoughCalls >= 1) &&
        (ops.AssignedEnemy[fPanther] == eOpen) &&
        (tel.LosBlocked >= 1u);

    // Cycle 2 (4 frames later): blocked enemy should now be skipped in Step 3 via LOS memo with 0 new IsCloseEnough on eBlocked
    int16_t memo[2]{ -1, -1 };
    g_testCtx.ResolveLosBlockedForShooter(
        g_testCtx.Friends[fPanther].UniqueId,
        g_testCtx.Friends[fPanther].Coord, 124, memo);
    const bool memoRecorded = (memo[0] == eBlocked || memo[1] == eBlocked);
    return piercedAndSwitched && memoRecorded;
}

// R_T3: Real MO EMPR (Nuwa Cannon AOE+Rad) vs cheap enemy E2 surrounded by expensive friendly MAMMs -> CeaseFire!
bool TestReal_AoeSevereFriendlyFireCease(RulesMoDb& db) noexcept {
    ResetRealTestCtx(db);
    const int eFodder = AddRealEnemy(db, "E2", 1600, 1000, 1.0);
    AddRealAlly(db, "MAMM", 1560, 1000, 0.45);
    AddRealAlly(db, "MAMM", 1640, 1000, 0.45);
    AddRealAlly(db, "PANTHER", 1600, 960, 0.45);
    const int fEmpr = AddRealFriend(db, "EMPR", 1000, 1000, 0);
    if (eFodder < 0 || fEmpr < 0) return false;
    g_testCtx.Friends[fEmpr].CurEnemyIdx = static_cast<int16_t>(eFodder);
    g_testCtx.Friends[fEmpr].HasCurrentTarget = true;

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);
    RealBoundaryEngineOps ops{};
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(g_testCtx, 140, 64, ops, tel);

    return (ops.Ceased[fEmpr] && tel.CeaseFires >= 1u);
}

// R_T4: Real MO in-flight bullet ledger prevents overkill on already-lethal HTNK
bool TestReal_BulletLedgerPreventsOverkill(RulesMoDb& db) noexcept {
    ResetRealTestCtx(db);
    // eLethal already has 1200 incoming raw damage > HTNK MaxHp (~400)
    const int eLethal = AddRealEnemy(db, "HTNK", 1500, 1000, 1.0, 1200.0);
    const int eFresh  = AddRealEnemy(db, "HTNK", 1650, 1000, 1.0, 0.0);
    const int fP0     = AddRealFriend(db, "PANTHER", 1000, 980, 0);
    const int fP1     = AddRealFriend(db, "PANTHER", 1000, 1020, 0);
    if (eLethal < 0 || eFresh < 0 || fP0 < 0 || fP1 < 0) return false;

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);
    RealBoundaryEngineOps ops{};
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(g_testCtx, 160, 64, ops, tel);

    return (ops.AssignedEnemy[fP0] == eFresh && ops.AssignedEnemy[fP1] == eFresh);
}

// R_T5: Real MO YURI picks high-value MAMM over cheap E2, and MIND respects OverloadSafeCount=3
bool TestReal_MindControlValueAndOverload(RulesMoDb& db) noexcept {
    ResetRealTestCtx(db);
    const int eCheap = AddRealEnemy(db, "E2",   1350, 1000, 1.0);
    const int eHeavy = AddRealEnemy(db, "MAMM", 1500, 1000, 1.0);
    const int fYuri  = AddRealFriend(db, "YURI", 1000, 1000, 0);
    const int fMind  = AddRealFriend(db, "MIND", 1000, 1060, 0);
    if (eCheap < 0 || eHeavy < 0 || fYuri < 0 || fMind < 0) return false;

    // Mastermind already at OverloadSafeCount (3) with low self HP -> must NOT overload itself onto cheap E2
    g_testCtx.Friends[fMind].CurControlNodes = static_cast<int16_t>(g_testCtx.RangeParams.OverloadSafeCount);
    g_testCtx.Friends[fMind].SelfHealthRatio = 0.25f;

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);
    RealBoundaryEngineOps ops{};
    SolveCycleTelemetry tel{};
    RunSolveAndDispatch(g_testCtx, 180, 64, ops, tel);

    const bool yuriPickedMamm = (ops.AssignedEnemy[fYuri] == eHeavy);
    const bool mindAvoidedSuicideOverload = (ops.AssignedEnemy[fMind] != eCheap);
    return yuriPickedMamm && mindAvoidedSuicideOverload;
}

// R_T6: MO 3.3.6 dummy/self-buff weapon buildings (NANRCT NuclearPathWeapon AffectsEnemies=no, GACLAB NotAWarp)
// must stay unarmed Tier 2 while real defenses (TESLA, NAFLAK) stay armed Tier 1.
bool TestReal_DummyWeaponBuildingStaysTier2(RulesMoDb& db) noexcept {
    ResetRealTestCtx(db);
    const int eNanrct = AddRealEnemy(db, "NANRCT", 1500, 1000, 1.0);
    const int eTesla  = AddRealEnemy(db, "TESLA",  1600, 1000, 1.0);
    const int eFlak   = AddRealEnemy(db, "NAFLAK", 1650, 1000, 1.0);
    if (eNanrct < 0 || eTesla < 0 || eFlak < 0) return false;

    RunEnemySemanticPreprocess(g_testCtx);

    const bool nanrctUnarmedTier2 = !g_testCtx.Enemies[eNanrct].IsArmed && (g_testCtx.Enemies[eNanrct].Tier == 2);
    const bool teslaArmedTier1    =  g_testCtx.Enemies[eTesla].IsArmed  && (g_testCtx.Enemies[eTesla].Tier == 1);
    const bool flakArmedTier1     =  g_testCtx.Enemies[eFlak].IsArmed   && (g_testCtx.Enemies[eFlak].Tier == 1);
    return nanrctUnarmedTier2 && teslaArmedTier1 && flakArmedTier1;
}

// R_T7: Do not divert excess firepower off a still-alive high-threat Tier 1 tower (EstRawHp > 0, no lethal bullets
// in flight yet) onto an unarmed Tier 2 power plant; DO divert once real lethal bullets are in flight (EstRawHp <= 0)
// OR when a second live Tier 1 tower is in range.
bool TestReal_FinishAliveArmedTowerBeforeTier2Power(RulesMoDb& db) noexcept {
    // Part A: 34-HP TESLA (no lethal in-flight bullets) + NAPOWR -> BOTH MAMM finish TESLA
    ResetRealTestCtx(db);
    const int eTeslaA = AddRealEnemy(db, "TESLA",  1600, 1000, 0.04, 0.0); // ~34 HP
    const int ePowrA  = AddRealEnemy(db, "NAPOWR", 1500, 1000, 0.60, 0.0);
    const int fM0A    = AddRealFriend(db, "MAMM",  1000,  980, 0);
    const int fM1A    = AddRealFriend(db, "MAMM",  1000, 1020, 0);
    if (eTeslaA < 0 || ePowrA < 0 || fM0A < 0 || fM1A < 0) return false;
    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);
    RealBoundaryEngineOps opsA{};
    SolveCycleTelemetry telA{};
    RunSolveAndDispatch(g_testCtx, 200, 64, opsA, telA);
    const bool partA = (opsA.AssignedEnemy[fM0A] == eTeslaA && opsA.AssignedEnemy[fM1A] == eTeslaA);

    // Part B: 34-HP TESLA WITH lethal in-flight bullets (EstRawHp <= 0) + NAPOWR -> BOTH divert to NAPOWR
    ResetRealTestCtx(db);
    const int eTeslaB = AddRealEnemy(db, "TESLA",  1600, 1000, 0.04, 200.0);
    const int ePowrB  = AddRealEnemy(db, "NAPOWR", 1500, 1000, 0.60, 0.0);
    const int fM0B    = AddRealFriend(db, "MAMM",  1000,  980, 0);
    const int fM1B    = AddRealFriend(db, "MAMM",  1000, 1020, 0);
    if (eTeslaB < 0 || ePowrB < 0 || fM0B < 0 || fM1B < 0) return false;
    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);
    RealBoundaryEngineOps opsB{};
    SolveCycleTelemetry telB{};
    RunSolveAndDispatch(g_testCtx, 210, 64, opsB, telB);
    const bool partB = (opsB.AssignedEnemy[fM0B] == ePowrB && opsB.AssignedEnemy[fM1B] == ePowrB);

    // Part C: 34-HP TESLA + live full-HP ATESLA (Tier 1) + NAPOWR -> 1st MAMM finishes TESLA, 2nd diverts to ATESLA
    ResetRealTestCtx(db);
    const int eTeslaC  = AddRealEnemy(db, "TESLA",  1600, 1000, 0.04, 0.0);
    const int eAteslaC = AddRealEnemy(db, "ATESLA", 1650, 1000, 1.00, 0.0);
    const int ePowrC   = AddRealEnemy(db, "NAPOWR", 1500, 1000, 0.60, 0.0);
    const int fM0C     = AddRealFriend(db, "MAMM",  1000,  980, 0);
    const int fM1C     = AddRealFriend(db, "MAMM",  1000, 1020, 0);
    if (eTeslaC < 0 || eAteslaC < 0 || ePowrC < 0 || fM0C < 0 || fM1C < 0) return false;
    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);
    RealBoundaryEngineOps opsC{};
    SolveCycleTelemetry telC{};
    RunSolveAndDispatch(g_testCtx, 220, 64, opsC, telC);
    const bool partC = (opsC.AssignedEnemy[fM0C] == eTeslaC && opsC.AssignedEnemy[fM1C] == eAteslaC);

    return partA && partB && partC;
}

// R_T8: Cooling Direct shooters sort by exact ascending RearmLeft (time-translation invariant)
// and deduct AllocHp in the rearm order, preventing turret ping-pong
// when teammates transition across readyWindow; also never bypass inAutoCooldown on projected-only lethal.
bool TestReal_CoolingDeductionPreventsPingPong(RulesMoDb& db) noexcept {
    // Part A: Zone B F=600 setup (4 cooling MAMMs: Rearm=39,43,46 on TESLA HP=476; 4th Rearm=73 on ATESLA HP=562)
    // With kSafetyTier1=1.07, TESLA AllocHp = 476 * 1.07 = 509.32; first 2 cooling MAMMs (2 * 260 = 520)
    // already saturate TESLA, freeing fM2 cleanly to ATESLA while fM3 stays on ATESLA (zero ping-pong!).
    ResetRealTestCtx(db);
    const int eAtesla = AddRealEnemy(db, "ATESLA", 1600, 1000, 562.0 / 850.0, 0.0);
    const int eTesla  = AddRealEnemy(db, "TESLA",  1700, 1100, 476.0 / 850.0, 0.0);
    const int fM0     = AddRealFriend(db, "MAMM",  1100, 1000, 39);
    const int fM1     = AddRealFriend(db, "MAMM",  1100, 1040, 43);
    const int fM2     = AddRealFriend(db, "MAMM",  1100, 1080, 46);
    const int fM3     = AddRealFriend(db, "MAMM",  1100, 1120, 73);
    if (eAtesla < 0 || eTesla < 0 || fM0 < 0 || fM1 < 0 || fM2 < 0 || fM3 < 0) return false;
    auto bindCur = [](int fi, int ei, bool rdy) {
        g_testCtx.Friends[fi].CurEnemyIdx = static_cast<int16_t>(ei);
        g_testCtx.Friends[fi].HasCurrentTarget = (ei >= 0);
        g_testCtx.Friends[fi].IsReadySoon = rdy;
    };
    bindCur(fM0, eTesla, false);
    bindCur(fM1, eTesla, false);
    bindCur(fM2, eTesla, false);
    bindCur(fM3, eAtesla, false);

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);
    RealBoundaryEngineOps opsA{};
    SolveCycleTelemetry telA{};
    RunSolveAndDispatch(g_testCtx, 600, 64, opsA, telA);
    // fM0 & fM1 stay on TESLA (520 >= 509.32); fM2 redirects cleanly to ATESLA; fM3 stays on ATESLA (no ping-pong!)
    const bool partA = (opsA.AssignedEnemy[fM0] == -1 && opsA.AssignedEnemy[fM1] == -1 &&
                        opsA.AssignedEnemy[fM2] == eAtesla && opsA.AssignedEnemy[fM3] == -1 &&
                        telA.Retargets == 1);

    // Part B: Exact ascending RearmLeft ordering must keep ReadySoon strictly before Cooling
    // AND order earlier-cooling (Rearm=35) strictly before later-cooling (Rearm=36) regardless of UniqueId.
    ResetRealTestCtx(db);
    const int eT1    = AddRealEnemy(db, "TESLA",  1600, 1000, 200.0 / 850.0, 0.0);
    const int eT2    = AddRealEnemy(db, "ATESLA", 1600, 1100, 1.00, 0.0);
    const int fLate  = AddRealFriend(db, "MAMM",  1100, 1000, 36); // Lower UniqueId, later Rearm=36
    const int fEarly = AddRealFriend(db, "MAMM",  1100, 1040, 35); // Higher UniqueId, earlier Rearm=35
    if (eT1 < 0 || eT2 < 0 || fLate < 0 || fEarly < 0) return false;
    bindCur(fLate, -1, false);
    bindCur(fEarly, -1, false);

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);
    RealBoundaryEngineOps opsB{};
    SolveCycleTelemetry telB{};
    RunSolveAndDispatch(g_testCtx, 610, 64, opsB, telB);
    // fEarly (Rearm=35) claims low-HP TESLA first; fLate (Rearm=36) cleanly pre-aims at ATESLA
    const bool partB = (opsB.AssignedEnemy[fEarly] == eT1 && opsB.AssignedEnemy[fLate] == eT2);

    // Part C: Cooling shooter inside inAutoCooldown (cd=1) on still-alive (EstRawHp > 0) target
    // must NOT bypass cooldown when teammates saturate its AllocHp in the same cycle.
    ResetRealTestCtx(db);
    const int eLive  = AddRealEnemy(db, "TESLA",  1600, 1000, 200.0 / 850.0, 0.0);
    const int eOther = AddRealEnemy(db, "ATESLA", 1600, 1100, 1.00, 0.0);
    const int fRdy   = AddRealFriend(db, "MAMM",  1100, 1000,  0);
    const int fCd    = AddRealFriend(db, "MAMM",  1100, 1040, 50);
    if (eLive < 0 || eOther < 0 || fRdy < 0 || fCd < 0) return false;
    bindCur(fRdy, eLive, true);
    bindCur(fCd, eLive, false);
    FireControlState::RecordAutoRetarget(g_testCtx.Friends[fCd].UniqueId, 618); // active cd at frame 620

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);
    RealBoundaryEngineOps opsC{};
    SolveCycleTelemetry telC{};
    RunSolveAndDispatch(g_testCtx, 620, 64, opsC, telC);
    const bool partC = (opsC.AssignedEnemy[fCd] == -1);

    return partA && partB && partC;
}

// R-T9: Inaccurate=yes projectiles (e.g. MAMM Stage 1/2 ApocStrike MTStrike, BallisticScatter 0.5..1.0,
// CellSpread=0.5) must discount expected hit damage against 1x1 defenses/vehicles so they never trigger
// phantom AlreadyLethal peel-off, while still splitting fire cleanly on large 3x2 buildings.
bool TestReal_InaccurateScatterDoesNotFalseKill1x1Tower(RulesMoDb& db) noexcept {
    // Part A: Pure geometric hit-factor bounds
    const double fMt1x1   = ComputeInaccurateHitFactor(128, 0.50f, 128, true,  false, 256); // 1x1 TESLA
    const double fMtUnit  = ComputeInaccurateHitFactor(128, 0.50f,   0, false, false, 256); // tank
    const double fMt3x2   = ComputeInaccurateHitFactor(128, 0.50f, 320, true,  false, 256); // 3x2 NAPOWR
    const double fCruis1x1 = ComputeInaccurateHitFactor(333, 0.25f, 128, true, false, 256); // CruiserCannon
    const bool partA = (fMt1x1 <= 0.20) && (fMtUnit <= 0.20) && (fMt3x2 >= 0.80) &&
                       (fCruis1x1 >= 0.45 && fCruis1x1 <= 0.75);

    const uint32_t apocMslWh = db.FindWarheadId("ApocMissileWH");
    if (apocMslWh == 0u) return false;

    auto makeStage1ApocStrike = [&](int fi) {
        FriendSnap& f = g_testCtx.Friends[fi];
        f.WeaponCount = 1;
        ResolvedWeapon& w = f.Weapons[0];
        w = ResolvedWeapon{};
        w.Warhead = MakeWarheadHandle(apocMslWh);
        w.EffMaxRange = 2048 - 128;
        w.EffMaxRangeSq = static_cast<int64_t>(w.EffMaxRange) * w.EffMaxRange;
        w.SplashRadiusLeptons = 128; // CellSpread=0.5
        w.SplashRadiusSq = 128LL * 128LL;
        w.PercentAtMax = 0.5f;
        w.BaseVolleyDmg = 150.0; // Damage=75 * Burst=2
        w.EffROF = 14.0;
        w.CanAG = true;
        w.CanAA = false;
        w.IsAoe = true;
        w.IsArcing = true;
        w.IsInaccurate = true;
        w.FlakScatter = false;
        f.PeakShotDmg = 150.0;
        f.MaxQueryRadius = w.EffMaxRange + 512;
        f.HasAoeWeapon = true;
        f.IsReadySoon = true;
    };

    // Part B: 2 Stage-1 MAMMs (ApocStrike) + 1 accurate HTNK vs 1x1 ATESLA (HP=180) + 1x1 TESLA (HP=850).
    // Even though 2 nominal ApocStrike volleys = 225 > 180, their 1x1 expected damage is only ~34,
    // so ATESLA must NOT be marked AlreadyLethal and accurate HTNK must stay/finish ATESLA!
    ResetRealTestCtx(db);
    const int eAtesla = AddRealEnemy(db, "ATESLA", 1600, 1000, 180.0 / 850.0, 0.0);
    const int eTesla  = AddRealEnemy(db, "TESLA",  1600, 1300, 1.00, 0.0);
    const int fM0     = AddRealFriend(db, "MAMM",  1100, 1000, 0);
    const int fM1     = AddRealFriend(db, "MAMM",  1100, 1050, 0);
    const int fHtnk   = AddRealFriend(db, "HTNK",  1200, 1020, 0);
    if (eAtesla < 0 || eTesla < 0 || fM0 < 0 || fM1 < 0 || fHtnk < 0) return false;
    g_testCtx.Enemies[eAtesla].BuildingRangeBonusLeptons = 128; // 1x1
    g_testCtx.Enemies[eTesla].BuildingRangeBonusLeptons = 128;  // 1x1
    makeStage1ApocStrike(fM0);
    makeStage1ApocStrike(fM1);

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);
    RealBoundaryEngineOps opsB{};
    SolveCycleTelemetry telB{};
    RunSolveAndDispatch(g_testCtx, 760, 64, opsB, telB);
    const bool partB = (!g_testCtx.Enemies[eAtesla].AlreadyLethal) &&
                       (opsB.AssignedEnemy[fHtnk] == eAtesla);

    // Part C: Large 3x2 NAPOWR (HP=220, bldg_rng=320) + 3x2 NAPOWR (HP=750, bldg_rng=320) vs 4 Stage-1 MAMMs.
    // On 3x2 footprint, inaccFactor=0.85 -> ShotDmg~=95.6, so 3 MAMMs saturate NAPOWR#0 and MAMM#3 splits to NAPOWR#1!
    ResetRealTestCtx(db);
    const int eP0 = AddRealEnemy(db, "NAPOWR", 1600, 1000, 220.0 / 750.0, 0.0);
    const int eP1 = AddRealEnemy(db, "NAPOWR", 1600, 1400, 1.00, 0.0);
    const int fA0 = AddRealFriend(db, "MAMM",  1100, 1000, 0);
    const int fA1 = AddRealFriend(db, "MAMM",  1100, 1040, 0);
    const int fA2 = AddRealFriend(db, "MAMM",  1100, 1080, 0);
    const int fA3 = AddRealFriend(db, "MAMM",  1100, 1120, 0);
    if (eP0 < 0 || eP1 < 0 || fA0 < 0 || fA1 < 0 || fA2 < 0 || fA3 < 0) return false;
    g_testCtx.Enemies[eP0].BuildingRangeBonusLeptons = 320; // 3x2
    g_testCtx.Enemies[eP1].BuildingRangeBonusLeptons = 320; // 3x2
    makeStage1ApocStrike(fA0);
    makeStage1ApocStrike(fA1);
    makeStage1ApocStrike(fA2);
    makeStage1ApocStrike(fA3);

    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);
    RealBoundaryEngineOps opsC{};
    SolveCycleTelemetry telC{};
    RunSolveAndDispatch(g_testCtx, 900, 64, opsC, telC);
    int onP0 = 0, onP1 = 0;
    for (int fi : { fA0, fA1, fA2, fA3 }) {
        if (opsC.AssignedEnemy[fi] == eP0) ++onP0;
        else if (opsC.AssignedEnemy[fi] == eP1) ++onP1;
    }
    const bool partC = (onP0 == 3 && onP1 == 1);

    return partA && partB && partC;
}

// R-T10: Real MO 3.3.6 NoAmmoWeapon + AirburstWeapon + Hybrid Channel routing (SEITAAD, CBRIS, BANE_N).
// Verifies:
//  A) Rules resolution promotes SeitaadMissile->SeitaadMissileFrag & GodsbaneMissile->GodsbaneFrag,
//     and classifies SEITAAD/CBRIS as hybrid SlotChannel[0]=Control, SlotChannel[1]=Direct with NoAmmoWeapon=1.
//  B) Empty-ammo SEITAAD routes dynamically to Direct slot=1 (SeitaadMissileFrag), accepts SelectWeapon==1
//     with zero slot mismatch, and prefers heavy armor (MAMM, 100%) over infantry (E2, 30%).
//  C) Loaded-ammo SEITAAD routes to Channel C slot=0 (SeitaadEMPCannon), skipping already-EMP'd MAMM
//     to paralyze the fresh high-threat MAMM.
bool TestReal_SeitaadCbrisAndBaneNHybridRouting(RulesMoDb& db) noexcept {
    const RealUnitDef* dSeit  = db.ResolveUnit("SEITAAD");
    const RealUnitDef* dCbris = db.ResolveUnit("CBRIS");
    const RealUnitDef* dBaneN = db.ResolveUnit("BANE_N");
    if (!dSeit || !dCbris || !dBaneN) return false;

    const bool partA =
        (dSeit->MaxAmmo == 1 && dSeit->NoAmmoWeapon == 1 && dSeit->WeaponCount == 2u &&
         dSeit->SlotChannel[0] == ChannelBits::Control && dSeit->SlotChannel[1] == ChannelBits::Direct &&
         dSeit->Weapons[1].WarheadName == "SeitaadMissileFragWH" && dSeit->Weapons[1].VolleyDamage >= 150.0 &&
         !dSeit->Weapons[1].IsInaccurate && !dSeit->Weapons[1].FlakScatter && !dSeit->Weapons[1].CanAA && dSeit->Weapons[1].CanAG) &&
        (dCbris->MaxAmmo == 1 && dCbris->NoAmmoWeapon == 1 && dCbris->WeaponCount == 2u &&
         dCbris->SlotChannel[0] == ChannelBits::Control && dCbris->SlotChannel[1] == ChannelBits::Direct &&
         dCbris->Weapons[1].VolleyDamage >= 100.0) &&
        (dBaneN->WeaponCount >= 1u && dBaneN->SlotChannel[0] == ChannelBits::Direct &&
         dBaneN->Weapons[0].WarheadName == "GodsbaneFragWH" && dBaneN->Weapons[0].VolleyDamage >= 150.0 &&
         !dBaneN->Weapons[0].IsInaccurate && !dBaneN->Weapons[0].FlakScatter && !dBaneN->Weapons[0].CanAA && dBaneN->Weapons[0].CanAG);

    if (!partA) return false;
    const auto seit = BuildResolvedWeaponFromReal(dSeit->Weapons[1], 1);
    const auto bane = BuildResolvedWeaponFromReal(dBaneN->Weapons[0], 0);
    if (seit.Split.Count != 12 || seit.Split.Keep != 0 || seit.BaseVolleyDmg != 80 ||
        bane.Split.Count != 2 || bane.Split.Keep != 0.65) return false;

    // Part B: Empty-ammo SEITAAD (Ammo=0 -> NoAmmoWeapon=1, Channel Direct, slot=1)
    ResetRealTestCtx(db);
    const int eE2   = AddRealEnemy(db, "E2",   1600, 1000, 1.0, 0.0);
    const int eMamm = AddRealEnemy(db, "MAMM", 1600, 1200, 1.0, 0.0);
    if (eE2 < 0 || eMamm < 0) return false;

    const int fSeitEmpty = g_testCtx.FriendCount++;
    {
        FriendSnap& f = g_testCtx.Friends[fSeitEmpty];
        f = FriendSnap{};
        f.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x50000 + fSeitEmpty * 16));
        f.Coord = CoordStruct{ 800, 1100, 0 };
        f.UniqueId = static_cast<uint32_t>(4000 + fSeitEmpty);
        f.CurEnemyIdx = -1;
        f.ActiveChannel = ChannelBits::Direct;
        f.IsReadySoon = true;
        f.HasTurret = true;
        f.WeaponCount = 1;
        f.Weapons[0] = BuildResolvedWeaponFromReal(dSeit->Weapons[1], 1); // Native slot 1!
        f.PeakShotDmg = f.Weapons[0].BaseVolleyDmg;
        f.MaxQueryRadius = f.Weapons[0].EffMaxRange;
        g_testCtx.FriendOrder[fSeitEmpty] = static_cast<int16_t>(fSeitEmpty);
    }
    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);

    RealBoundaryEngineOps opsB{};
    // Real Ares NoAmmoWeapon=1 ALWAYS returns native slot 1 when Ammo == 0!
    opsB.ForceSlot[fSeitEmpty] = 1;
    SolveCycleTelemetry telB{};
    RunSolveAndDispatch(g_testCtx, 200, 64, opsB, telB);
    const bool partB = (opsB.AssignedEnemy[fSeitEmpty] == eMamm && telB.Retargets == 1 && telB.EngineProbes <= 2);

    // Part C: Loaded-ammo SEITAAD (Ammo=1 -> Primary EMP slot=0, Channel C)
    ResetRealTestCtx(db);
    const int eEmpd  = AddRealEnemy(db, "MAMM", 1600, 1000, 1.0, 0.0);
    const int eFresh = AddRealEnemy(db, "MAMM", 1600, 1200, 1.0, 0.0);
    if (eEmpd < 0 || eFresh < 0) return false;
    g_testCtx.Enemies[eEmpd].ControlStatusMask |= ControlBits::Emp;

    const int fSeitLoaded = g_testCtx.FriendCount++;
    {
        FriendSnap& f = g_testCtx.Friends[fSeitLoaded];
        f = FriendSnap{};
        f.Ptr = reinterpret_cast<TechnoClass*>(static_cast<uintptr_t>(0x50000 + fSeitLoaded * 16));
        f.Coord = CoordStruct{ 800, 1100, 0 };
        f.UniqueId = static_cast<uint32_t>(4000 + fSeitLoaded);
        f.CurEnemyIdx = -1;
        f.ActiveChannel = ChannelBits::Control;
        f.IsReadySoon = true;
        f.HasTurret = true;
        f.WeaponCount = 1;
        f.Weapons[0] = BuildResolvedWeaponFromReal(dSeit->Weapons[0], 0); // Native slot 0!
        f.ProfileControlMask = f.Weapons[0].ControlMask;
        f.PeakShotDmg = f.Weapons[0].BaseVolleyDmg;
        f.MaxQueryRadius = f.Weapons[0].EffMaxRange;
        g_testCtx.FriendOrder[fSeitLoaded] = static_cast<int16_t>(fSeitLoaded);
    }
    RunEnemySemanticPreprocess(g_testCtx);
    SortFriendShooters(g_testCtx);

    RealBoundaryEngineOps opsC{};
    opsC.ForceSlot[fSeitLoaded] = 0;
    SolveCycleTelemetry telC{};
    RunSolveAndDispatch(g_testCtx, 240, 64, opsC, telC);
    const bool partC = (opsC.AssignedEnemy[fSeitLoaded] == eFresh && telC.SpecialOrders == 1);

    return partA && partB && partC;
}

bool TestReal_DamageBoundaries(RulesMoDb& db) noexcept {
    ResetRealTestCtx(db);
    const auto* e2 = db.ResolveUnit("E2");
    const auto* shock = db.ResolveUnit("SHOCK");
    if (!e2 || !shock || e2->Weapons[0].Impact.ProneDamage != 0.5) return false;
    auto* apoc = MakeWarheadHandle(db.FindWarheadId("ApocalypseWH"));
    for (const auto* unit : {e2, shock}) {
        const auto cv = DamageMatrixCache::Query(apoc, unit->ArmorIdx);
        hit::Target t{};
        t.SetArmor(unit->WaveArmor, 1.0);
        if (!cv.Valid || cv.Fallback || hit::Loss(130, t, {}, cv.Verses, db.MaxDamage()) !=
            (unit == e2 ? 79 : 59)) return false;
    }
    if (AddRealEnemy(db, "CAOS", 1100, 0) < 0 || AddRealFriend(db, "REAP", 0, 0) < 0) return false;
    RunEnemySemanticPreprocess(g_testCtx);
    const auto& f = g_testCtx.Friends[0];
    auto& e = g_testCtx.Enemies[0];
    const auto cv = DamageMatrixCache::Query(f.Weapons[0].Warhead, e.ArmorIdx);
    if (!cv.Valid || !cv.PassiveAcquire || cv.Verses <= 0 || !(e.Defense.Flags & hit::Radiation))
        return false;
    double score = 0, dmg = 0;
    int8_t slot = -1;
    if (ScoreFriendVsEnemyBase(g_testCtx, f, e, false, score, dmg, slot)) return false;
    e.Defense.Flags = 0;
    return ScoreFriendVsEnemyBase(g_testCtx, f, e, false, score, dmg, slot) && dmg > 0;
}

} // namespace

UnitTestSummary RunRealRulesUnitTests(RulesMoDb& db) noexcept {
    struct RealCase {
        const char* Name;
        bool (*Fn)(RulesMoDb&) noexcept;
    };
    static const RealCase kRealCases[] = {
        { "R_T1_RiotDualWeaponSwitch",           TestReal_RiotDualWeapon },
        { "R_T2_RearmPiercingRangeAndCliffMemo", TestReal_RearmPiercingLosAndMemo },
        { "R_T3_AoeSevereFriendlyFireCease",     TestReal_AoeSevereFriendlyFireCease },
        { "R_T4_BulletLedgerPreventsOverkill",   TestReal_BulletLedgerPreventsOverkill },
        { "R_T5_MindControlValueAndOverload",    TestReal_MindControlValueAndOverload },
        { "R_T6_DummyWeaponBuildingStaysTier2",  TestReal_DummyWeaponBuildingStaysTier2 },
        { "R_T7_FinishAliveArmedTowerBeforeTier2", TestReal_FinishAliveArmedTowerBeforeTier2Power },
        { "R_T8_CoolingDeductionPreventsPingPong", TestReal_CoolingDeductionPreventsPingPong },
        { "R_T9_InaccurateScatterDoesNotFalseKill1x1Tower", TestReal_InaccurateScatterDoesNotFalseKill1x1Tower },
        { "R_T10_SeitaadCbrisAndBaneNHybridRouting", TestReal_SeitaadCbrisAndBaneNHybridRouting },
        { "R_T11_DamageBoundaries", TestReal_DamageBoundaries }
    };

    UnitTestSummary sum{};
    std::printf("====================================================================\n");
    std::printf(" [LEVEL 1B - REAL MO 3.3.6] Deterministic Boundary Regression Tests\n");
    std::printf("====================================================================\n");
    for (const auto& c : kRealCases) {
        ++sum.Total;
        const bool ok = c.Fn(db);
        if (ok) {
            ++sum.Passed;
            std::printf("  [PASS] %s\n", c.Name);
        } else {
            ++sum.Failed;
            std::printf("  [FAIL] %s\n", c.Name);
        }
    }
    std::printf("--------------------------------------------------------------------\n");
    std::printf(" Real-Rules Unit Tests: %d/%d passed\n\n", sum.Passed, sum.Total);
    return sum;
}

} // namespace sfc::sim
