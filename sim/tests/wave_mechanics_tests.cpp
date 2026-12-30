#include "arena/real_arena_internal.h"

#include <cmath>

namespace sfc::sim {

bool RunWaveMechanicsTests(RulesMoDb& db) noexcept {
    ResetRealArena(db, 711u, 0);
    auto& w = GetRealArenaWorld();
    if (w.AddUnit(0, "E2", 256, 256) < 0 || w.AddUnit(1, "E2", 512, 256) < 0) return false;
    auto& moverTest = w.Units[0];
    moverTest.TargetIdx = 1;
    moverTest.BurstIndex = 1;
    if (ResolveMoveGoal(w, moverTest) != 1 || moverTest.BurstIndex != 1) return false;
    KillRealUnit(w, 1);
    if (ResolveMoveGoal(w, moverTest) != -1 || moverTest.TargetIdx != -1 || moverTest.BurstIndex != 0)
        return false;
    if (w.AddUnit(1, "E2", 1024, 256) < 0 || w.AddUnit(1, "E2", 768, 256) < 0) return false;
    moverTest.TargetIdx = 3;
    w.Units[3].Team = 0;
    if (ResolveMoveGoal(w, moverTest) != 2 || moverTest.TargetIdx != -1) return false;
    w.Scripted = true;
    moverTest.TargetIdx = 3;
    if (ResolveMoveGoal(w, moverTest) != -1 || moverTest.TargetIdx != -1) return false;

    ResetRealArena(db, 711u, 0);
    w.FlightModel = w.Routing = true;
    if (w.AddUnit(0, "E2", 256, 256) < 0 || w.AddUnit(1, "E2", 1280, 256) < 0 ||
        w.AddUnit(1, "E2", 1280, 384) < 0 || w.AddUnit(0, "E2", 1280, 320) < 0) return false;
    const auto* gun = db.ResolveUnit("PANTHER");
    if (!gun || gun->Weapons[0].FlightSpeed == 0 || !gun->Weapons[0].Guided ||
        w.Units[0].Def->Weapons[0].FlightSpeed != 0) return false;

    RealWeaponDef test = w.Units[0].Def->Weapons[0];
    test.FlightSpeed = 256;
    test.AffectsAllies = false;
    test.SplashRadiusLeptons = 256;
    test.PercentAtMax = 0.5f;
    wave::Flight p;
    const auto launch = [&] { p.Launch(test, 256, 256, 1280, 256, db.Gravity(), 256, 17); };
    launch();
    auto& target = w.Units[1];
    target.X += 512;
    for (int tick = 1; tick <= 4; ++tick) {
        if (p.Advance(test, true, target.X, target.Y) != (tick == 4)) return false;
    }
    if (p.AimX != 1280 || p.AimY != 256) return false;
    // Orphan shot lands at the old aim point. Nearby enemy takes splash, ally is immune.
    KillRealUnit(w, 0);
    DetonateRealPayload(w, 0, 0, 1, test, 24, &p);
    if (target.Hp != target.MaxHp || w.Units[2].Hp >= w.Units[2].MaxHp ||
        w.Units[3].Hp != w.Units[3].MaxHp || w.Stats.PrimaryHit != 0) return false;

    test.Guided = true;
    launch();
    for (int tick = 1; tick <= 6; ++tick) {
        if (p.Advance(test, true, target.X, target.Y) != (tick == 6)) return false;
    }
    if (p.Expired || p.AimX != target.X) return false;
    target.Hp = 1;
    const double before = w.Stats.Applied;
    DetonateRealPayload(w, 0, 0, 1, test, 24, &p);
    if (target.Alive || w.Stats.PrimaryHit != 1 || w.Stats.Applied != before + 1 ||
        w.Stats.Excess <= 0 || w.Stats.Effective != w.Stats.Applied + w.Stats.Excess) return false;

    test.IsInaccurate = true;
    test.ScatterMin = 64;
    test.ScatterMax = 192;
    launch();
    const double r = std::hypot(p.OffsetX, p.OffsetY);
    const auto firstFlight = p;
    launch();
    if (r < 64 || r > 192 || p.AimX != firstFlight.AimX || p.AimY != firstFlight.AimY) return false;

    auto& mover = w.Units[2];
    auto& fixed = w.Units[3];
    mover.X = mover.Y = fixed.Y = 512;
    fixed.X = 670;
    fixed.EmpFrames = 10;
    GroundTraffic traffic;
    traffic.Build(w);
    traffic.Step(w, 2, 1, 0, 20);
    const double step = Dist2D(mover.X, mover.Y, 512, 512);
    if (w.Stats.Detours != 1 || mover.Y == 512 || fixed.X != 670 || step <= 0 || step > 20.001) return false;

    ResetRealArena(db, 101u, 0);
    w.Split = true;
    if (w.AddUnit(0, "URAGAN", 256, 256) < 0 || w.AddUnit(1, "MAMM", 1792, 256) < 0) return false;
    const auto& punch = w.Units[0].Def->Weapons[0];
    if (!punch.Carrier || !punch.Fragment || punch.Carrier->Damage != 25 ||
        punch.Carrier->WarheadId == punch.WarheadId || punch.Fragment->Damage != 65 ||
        punch.Fragment->WarheadId != punch.WarheadId || punch.Cluster != 2 || punch.Split.Keep != 0.8)
        return false;
    const auto resolved = BuildResolvedWeaponFromReal(punch, 0);
    if (resolved.Split.Count != 2 || resolved.BaseVolleyDmg != resolved.Rounds * 65) return false;
    w.Units[0].FirepowerMult = 2;
    FireRealWeapon(w, 0, 1, 0);
    if (!w.Bullets[0].Active || w.Bullets[0].ShotDamage != 50 || w.Bullets[0].FramesLeft <= 0) return false;
    ReleaseFragments(w, w.Bullets[0]);
    if (w.Stats.Launched != 3 || w.Bullets[1].ShotDamage != 65 || w.Bullets[2].ShotDamage != 65 ||
        !w.Bullets[1].Fragment || !w.Bullets[2].Fragment) return false;

    ResetRealArena(db, 101u, 0);
    w.Scripted = w.FlightModel = w.RestartReload = w.Split = true;
    if (w.AddUnit(0, "SEITAAD", 0, 0) < 0 || w.AddUnit(1, "E2", 2048, 0) < 0 ||
        w.AddUnit(1, "E2", 2048, 256) < 0 || w.AddUnit(0, "E2", 2048, 128) < 0 ||
        w.AddUnit(0, "COMA", 1536, 0) < 0) return false;
    auto& launcher = w.Units[0];
    launcher.Ammo = 0;
    const auto& missile = launcher.Def->Weapons[1];
    if (!missile.Fragment || missile.Cluster != 12 || missile.Fragment->Damage != 80 ||
        missile.Fragment->Fragment || missile.SplitRange != 768) return false;
    FireRealWeapon(w, 0, 1, 1);
    if (!w.Bullets[0].Active || w.Bullets[0].Wpn != &missile) return false;
    const auto rng = w.RngState;
    w.Frame = 20;
    ReleaseFragments(w, w.Bullets[0]);
    if (w.Stats.Launched != 13 || w.RngState != rng || w.Overflow) return false;
    bool seen[3]{};
    for (int i = 1; i <= 12; ++i) {
        const auto& b = w.Bullets[i];
        if (!b.Active || b.Created != 20 || b.Wpn != missile.Fragment.get()) return false;
        if (b.TargetIdx >= 0) {
            if (b.TargetIdx < 1 || b.TargetIdx > 2 || seen[b.TargetIdx]) return false;
            seen[b.TargetIdx] = true;
        }
    }
    if (!seen[1] || !seen[2]) return false;
    wave::Flight ground{};
    ground.AimX = 2048;
    DetonateRealPayload(w, 0, 0, -1, *missile.Fragment, 80, &ground);
    if (w.Stats.PrimaryHit || w.Stats.Applied <= 0 || w.Units[3].Hp != w.Units[3].MaxHp) return false;
    auto& aircraft = w.Units[4];
    aircraft.ReloadTimer = 2;
    FireRealWeapon(w, 4, 2, 0);
    if (aircraft.Ammo != 7 || aircraft.ReloadTimer != aircraft.Def->ReloadFrames) return false;
    aircraft.Ammo = 0;
    aircraft.ReloadTimer = 7;
    FireRealWeapon(w, 4, 2, 1);
    if (aircraft.Ammo != 0 || aircraft.ReloadTimer != 7) return false;

    ResetRealArena(db, 109u, 0);
    w.FlightModel = true;
    if (w.AddUnit(0, "PANTHER", 0, 0) < 0 || w.AddUnit(1, "E2", 1024, 0) < 0 ||
        w.AddUnit(0, "MAMM", 256, 0) < 0 || w.AddUnit(1, "JUMPJET", 768, 0) < 0) return false;
    auto& tank = w.Units[0];
    auto& soldier = w.Units[1];
    auto& heavy = w.Units[2];
    auto& jet = w.Units[3];
    const auto& rifle = soldier.Def->Weapons[0];
    constexpr double infantryArmor = static_cast<double>(1.3f);
    if (soldier.Def->WaveArmor != infantryArmor || jet.Def->WaveArmor != infantryArmor ||
        tank.Def->WaveArmor != 1 || heavy.Def->WaveArmor != 1) return false;
    ApplyRealDamage(w, 0, 1, rifle.WarheadId, 16);
    if (soldier.MaxHp - soldier.Hp != 12) return false;
    w.CountryArmor = true;
    ApplyRealDamage(w, 0, 1, rifle.WarheadId, 16);
    ApplyRealDamage(w, 0, 1, missile.Fragment->WarheadId, 80);
    if (soldier.MaxHp - soldier.Hp != 12 + 9 + 15 || soldier.ArmorMult != 1.0) return false;

    if (tank.Def->GroundCycle.size() != 2 || heavy.Def->GroundCycle.size() != 3) return false;
    w.Staged = true;
    tank.Rearm = 1;
    for (int i = 0; i < 209; ++i) AdvanceCharge(tank);
    if (ActiveWeapon(w, tank, soldier, 0).Id != "JagdPanther") return false;
    AdvanceCharge(tank);
    if (ActiveWeapon(w, tank, soldier, 0).Id != "JagdMissile") return false;
    for (int i = 0; i < 70; ++i) AdvanceCharge(tank);
    if (tank.Charge != 0) return false;
    heavy.Charge = 200;
    if (ActiveWeapon(w, heavy, soldier, 0).Id != "ApocStrike" ||
        ActiveWeapon(w, heavy, jet, 1).Id != "ApocMissile") return false;
    AdvanceCharge(heavy);
    if (heavy.Charge != 190 || ActiveWeapon(w, heavy, soldier, 0).Id != "120mmx") return false;

    if (ShotDelay(w, soldier, rifle, -1) != 20) return false;
    w.Cadence = true;
    const auto saved = w.RngState;
    unsigned delays = 0;
    for (int i = 0; i < 32; ++i) {
        const int delay = ShotDelay(w, soldier, rifle, -1);
        const int burst = ShotDelay(w, heavy, heavy.Def->Weapons[0], 0);
        if (delay < 22 || delay > 24 || burst < 3 || burst > 5 ||
            ShotDelay(w, tank, tank.Def->GroundCycle[1].Weapon, 0) != 1) return false;
        delays |= 1u << (delay - 22);
    }
    if (delays != 7 || w.RngState != saved || soldier.Launches != 0) return false;

    // Check actual solver inputs on both sides. Country armor applies to
    // jumpjets even in flight, and must not be folded back into damage twice.
    RunRealSmartFireV2ForTeam(w, 0, 92);
    if (w.Ctx.EnemyCount != 2 || w.Ctx.AllyCount != 2 ||
        w.Ctx.Enemies[0].RealRawHp != soldier.Hp * infantryArmor ||
        w.Ctx.Enemies[1].EffectiveArmorMult != infantryArmor ||
        w.Ctx.Enemies[1].RealRawHp != jet.Hp * infantryArmor ||
        w.Ctx.Allies[0].RealRawHp != tank.Hp) return false;
    RunRealSmartFireV2ForTeam(w, 1, 96);
    if (w.Ctx.Allies[0].RealRawHp != soldier.Hp * infantryArmor ||
        w.Ctx.Allies[0].MaxRawHp != soldier.MaxHp * infantryArmor ||
        w.Ctx.Allies[1].RealRawHp != jet.Hp * infantryArmor || w.Ctx.Enemies[0].EffectiveArmorMult != 1.0) return false;
    w.CountryArmor = false;
    RunRealSmartFireV2ForTeam(w, 0, 100);
    if (w.Ctx.Enemies[1].RealRawHp != jet.Hp || jet.ArmorMult != 1.0) return false;

    ResetRealArena(db, 127u, 0);
    w.Scripted = w.FlightModel = w.CountryArmor = w.Chain = w.Retaliate = true;
    if (!db.TeamRetaliate() || w.AddUnit(0, "SHOCK", 0, 0) < 0 ||
        w.AddUnit(1, "E2", 1024, 0) < 0 || w.AddUnit(1, "E2", 1200, 0) < 0 ||
        w.AddUnit(0, "E2", 1120, 0) < 0 || w.AddUnit(0, "E2", 3500, 0) < 0 ||
        w.AddUnit(1, "E2", 1320, 0) < 0) return false;
    const auto& child = w.Units[0].Def->Weapons[0].Shrapnel;
    if (!child || child->Shrapnel || child->Damage != 20 || child->RangeLeptons != 256) return false;
    auto& first = w.Units[1];
    auto& second = w.Units[2];
    first.TargetIdx = 4;
    second.TargetIdx = 3;
    FireRealWeapon(w, 0, 1, 0);
    if (first.MaxHp - first.Hp != 48 || second.MaxHp - second.Hp != 15 ||
        w.Stats.Applied != 63 || w.Units[3].Hp != w.Units[3].MaxHp || w.Units[5].Hp != w.Units[5].MaxHp)
        return false;
    AnswerAttack(w, first);
    AnswerAttack(w, second);
    if (first.TargetIdx != 0 || second.TargetIdx != 3 || first.Attacker != -1 || second.Attacker != -1)
        return false;
    KillRealUnit(w, 2);
    FireShrapnel(w, 0, 1, *child);
    if (w.Stats.Applied != 63) return false;

    ResetRealArena(db, 101u, 0);
    if (w.AddUnit(0, "CLEG", 256, 256) < 0 || w.AddUnit(0, "CLEG", 256, 384) < 0 ||
        w.AddUnit(1, "MAMM", 512, 256) < 0) return false;
    const auto& beam = w.Units[0].Def->Weapons[0];
    if (!beam.IsTemporal || beam.TemporalHealthFactor != 1 || beam.Damage <= 0) return false;
    auto& victim = w.Units[2];
    victim.Hp = 400;
    FireRealWeapon(w, 0, 2, 0);
    FireRealWeapon(w, 1, 2, 0);
    if (!victim.BeingWarped || victim.WarpRemaining != 4000) return false;
    AdvanceBeams(w);
    if (victim.WarpRemaining != 4000 - 2 * beam.Damage) return false;
    KillRealUnit(w, 0);
    AdvanceBeams(w);
    if (victim.WarpRemaining != 4000 - 3 * beam.Damage) return false;
    KillRealUnit(w, 1);
    AdvanceBeams(w);
    if (victim.BeingWarped || victim.WarpRemaining != 10 * victim.MaxHp) return false;

    ResetRealArena(db, 101u, 0);
    if (w.AddUnit(1, "MAMM", 512, 256) < 0) return false;
    for (int n = 1; n <= 52; ++n) {
        if (w.AddUnit(0, "CLEG", 256, 256 + n) != n) return false;
        FireRealWeapon(w, n, 0, 0);
    }
    auto& saturated = w.Units[0];
    const int startProgress = saturated.WarpRemaining;
    if (saturated.BeamHead != 1 || w.Units[1].BeamNext != 52) return false;
    AdvanceBeams(w);
    if (saturated.WarpRemaining != startProgress - 51 * beam.Damage) return false;
    KillRealUnit(w, 1);
    AdvanceBeams(w);
    return saturated.BeamHead == 52 && saturated.WarpRemaining == startProgress - 102 * beam.Damage;
}

} // namespace sfc::sim
