#include "sim_unit_tests.h"

#include "offline_ares_stub.h"
#include "rules_loader.h"

#include "control/fire_control_state.h"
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

bool TestReal_NavalPrimaries(RulesMoDb& db) noexcept {
    ResetRealTestCtx(db);
    if (AddRealEnemy(db, "AEGIS", 1280, 1024) < 0 || AddRealEnemy(db, "AEGIS", 1024, 1280) < 0)
        return false;
    RunEnemySemanticPreprocess(g_testCtx);
    auto& e = g_testCtx.Enemies[0];
    for (auto id : {"SUB", "SUB2", "NAUT", "SQD", "SHARK"}) {
        const int fi = AddRealFriend(db, id, 1024, 1024);
        if (fi < 0) return false;
        const auto& f = g_testCtx.Friends[fi];
        if (f.WeaponCount != 1 || !f.Weapons[0].WaterOnly) return false;
        double score = 0, damage = 0;
        int8_t slot = -1;
        auto accepts = [&] {
            return f.ActiveChannel == ChannelBits::Control
                ? ReevaluateSpecialCandidateForWeapon(g_testCtx, f, 0, 0, score)
                : ScoreFriendVsEnemyBase(g_testCtx, f, e, false, score, damage, slot);
        };
        e.IsOnWater = false; // land or bridge
        if (accepts()) return false;
        e.IsOnWater = true;
        e.IsInAir = true;
        if (accepts()) return false;
        e.IsInAir = false;
        if (!accepts()) return false;
    }
    const auto& shark = g_testCtx.Friends[4];
    if (shark.ActiveChannel != ChannelBits::Control || shark.Weapons[0].ControlMask != ControlBits::Chaos)
        return false;
    g_testCtx.Enemies[1].IsOnWater = true;
    CommitSpecialChannelTarget(g_testCtx, shark, 0);
    auto choice = SelectBestTargetForSpecialChannel(g_testCtx, shark, false);
    if (!choice.CandCount || choice.Cands[0].EnemyIdx != 1) return false;
    e.PendingControlMask = ControlBits::None;
    g_testCtx.Enemies[1].ControlStatusMask = ControlBits::Chaos;
    choice = SelectBestTargetForSpecialChannel(g_testCtx, shark, false);
    const auto* aa = db.ResolveUnit("AEGIS");
    return choice.CandCount && choice.Cands[0].EnemyIdx == 0 && aa && aa->WeaponCount &&
        aa->Weapons[0].CanAA && !aa->Weapons[0].WaterOnly;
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
            (unit == e2 ? 80 : 60)) return false;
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

// A saturated primary can still be the only in-range fallback. Both EMPRs
// must reserve splash on the nearby MAMM before the last EMPR evaluates FF.
bool TestReal_BudgetedSplashCease(RulesMoDb& db) noexcept {
    for (bool cooling : {false, true}) {
        ResetRealTestCtx(db);
        auto& ctx = g_testCtx;
        if (AddRealEnemy(db, "MAMM", 9216, 8192) < 0 ||
            AddRealFriend(db, "MAMM", 8192, 8192) < 0) return false;
        const int center = AddRealEnemy(db, "E2", 3000, 1000, 0.20);
        const int neighbor = AddRealEnemy(db, "MAMM", 3256, 1000, 110.0 / 1050.0);
        const int last = AddRealEnemy(db, "E2", 3640, 1000);
        if (center < 0 || neighbor < 0 || last < 0 || AddRealAlly(db, "MAMM", 3896, 1000) < 0)
            return false;
        for (int i = 0; i < 3; ++i) {
            const int fi = AddRealFriend(db, "EMPR", i < 2 ? 1000 : 2168, 1000 + 256 * i,
                                         cooling && i > 0 ? 50 : 0);
            if (fi < 0) return false;
            auto& f = ctx.Friends[fi];
            f.HasCurrentTarget = true;
            f.CurEnemyIdx = static_cast<int16_t>(i < 2 ? center : last);
            if (cooling) FireControlState::RecordAutoRetarget(f.UniqueId, 96);
        }
        RunEnemySemanticPreprocess(ctx);
        SortFriendShooters(ctx);
        RealBoundaryEngineOps ops{};
        SolveCycleTelemetry tel{};
        RunSolveAndDispatch(ctx, 100, 1, ops, tel);
        if (ops.AssignedEnemy[0] != 0 || tel.Retargets != 1 || !ctx.Enemies[neighbor].AlreadyLethal ||
            tel.CeaseFires != 1 || !ops.Ceased[3]) return false;
    }
    return true;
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
        { "R_T11_DamageBoundaries", TestReal_DamageBoundaries },
        { "R_T12_NavalPrimaries", TestReal_NavalPrimaries },
        { "R_T13_BudgetedSplashCease", TestReal_BudgetedSplashCease }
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
