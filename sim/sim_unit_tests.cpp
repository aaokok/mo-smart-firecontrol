#include "sim_unit_tests.h"

#include "offline_ares_stub.h"
#include "sim_unit_db.h"

#include "control/fire_control_state.h"
#include "solver/damage_matrix_cache.h"
#include "solver/solver_context.h"
#include "solver/solver_pipeline.h"
#include "solver/special_channels.h"
#include "solver/target_scoring.h"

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
        { "T7_CliffTwoSlotLosMemo (B1)",       Test7_CliffTwoSlotLosMemo }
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
