#include "sim_unit_tests.h"

#include "offline_ares_stub.h"
#include "rules_loader.h"
#include "sim_unit_db.h"

#include "control/fire_control_state.h"
#include "solver/damage_matrix_cache.h"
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
    bool Ceased[16]{};

    RealBoundaryEngineOps() noexcept {
        for (int i = 0; i < 16; ++i) {
            AssignedEnemy[i] = -1;
            AssignedWpn[i] = -1;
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
        if (f.WeaponCount <= 1) return 0;
        const CachedVerses cv0 = DamageMatrixCache::Query(f.Weapons[0].Warhead, e.ArmorIdx);
        if (!cv0.Valid || cv0.Verses <= 0.0001f) return 1;
        return 0;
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
        { "R_T5_MindControlValueAndOverload",    TestReal_MindControlValueAndOverload }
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
