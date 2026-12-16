"""Parity verification suite mirroring C++ sim/sim_unit_tests.cpp (T1~T8) + ablation switch sanity checks."""

from __future__ import annotations

import sys
from typing import Dict, List, Tuple

from ablation_config import AblationFlags, FULL_V2_FLAGS
from sim_arena import (
    ARCHETYPES,
    UNIT_ARTY,
    UNIT_DEMO,
    UNIT_E2,
    UNIT_GARRISON_BLD,
    UNIT_MAMMOTH,
    UNIT_MIND,
    UNIT_PANTHER,
    UNIT_RIOT,
    build_resolved_weapon,
    init_default_mo_verses_table,
)
from solver_core import (
    AllySnap,
    EnemySnap,
    FireError,
    FriendSnap,
    SolverContext,
    predict_dual_weapon_index,
    run_enemy_semantic_preprocess,
    run_solve_and_dispatch,
    sort_friend_shooters,
)


class MockEngineOps:
    def __init__(self, ctx: SolverContext, blocked_pairs: set = None, force_rearm: bool = False) -> None:
        self.ctx = ctx
        self.blocked_pairs = blocked_pairs or set()
        self.force_rearm = force_rearm
        self.assigned_enemy: Dict[int, int] = {}
        self.assigned_wpn: Dict[int, int] = {}
        self.cease_fired: Dict[int, bool] = {}

    def _f_idx(self, uid: int) -> int:
        for i, f in enumerate(self.ctx.friends):
            if f.uid == uid:
                return i
        return -1

    def _e_idx(self, uid: int) -> int:
        for i, e in enumerate(self.ctx.enemies):
            if e.uid == uid:
                return i
        return -1

    def select_weapon(self, f: FriendSnap, e: EnemySnap) -> int:
        wi, _ = predict_dual_weapon_index(self.ctx.verses, f, e)
        if wi < 0 or wi >= len(f.weapons):
            return 0
        return f.weapons[wi].slot_idx

    def get_fire_error(self, f: FriendSnap, e: EnemySnap, _native_slot: int) -> int:
        if self.force_rearm:
            return FireError.REARM
        fi = self._f_idx(f.uid)
        ei = self._e_idx(e.uid)
        if (fi, ei) in self.blocked_pairs:
            return FireError.RANGE
        return FireError.OK

    def is_close_enough(self, f: FriendSnap, e: EnemySnap, _native_slot: int) -> bool:
        fi = self._f_idx(f.uid)
        ei = self._e_idx(e.uid)
        return (fi, ei) not in self.blocked_pairs

    def verify_special_gate(self, _f: FriendSnap, e: EnemySnap) -> bool:
        return e.is_mind_controllable or e.is_warpable

    def assign_target(self, f: FriendSnap, _e: EnemySnap, enemy_idx: int, wi: int) -> bool:
        fi = self._f_idx(f.uid)
        self.assigned_enemy[fi] = enemy_idx
        self.assigned_wpn[fi] = wi
        self.cease_fired[fi] = False
        return True

    def cease_fire(self, f: FriendSnap) -> None:
        fi = self._f_idx(f.uid)
        self.cease_fired[fi] = True
        self.assigned_enemy[fi] = -1


def _new_ctx(flags: AblationFlags = FULL_V2_FLAGS) -> SolverContext:
    return SolverContext(init_default_mo_verses_table(), flags)


def _add_enemy(ctx: SolverContext, kind: int, uid: int, x: int, y: int, hp_override: float = -1.0) -> int:
    a = ARCHETYPES[kind]
    e = EnemySnap()
    e.uid = uid
    e.x, e.y, e.z = x, y, 0
    e.armor_idx = a.armor_idx
    e.effective_armor_mult = 1.0
    hp = hp_override if hp_override > 0.0 else a.max_hp
    e.real_raw_hp = hp
    e.est_raw_hp = hp
    e.health_ratio = hp / a.max_hp
    e.base_cost = a.cost
    e.live_threat = a.static_threat_dps
    e.is_building = a.is_building
    e.is_armed = a.static_threat_dps > 0.0
    e.is_suicide = a.is_suicide
    e.is_mind_controllable = a.is_mind_controllable
    e.is_warpable = a.is_warpable
    e.warp_remaining = int(hp * 10.0)
    idx = len(ctx.enemies)
    ctx.enemies.append(e)
    ctx.enemy_grid.insert(idx, x, y)
    return idx


def _add_ally(ctx: SolverContext, kind: int, uid: int, x: int, y: int, hp_override: float = -1.0) -> int:
    a = ARCHETYPES[kind]
    al = AllySnap()
    al.uid = uid
    al.x, al.y, al.z = x, y, 0
    al.armor_idx = a.armor_idx
    al.max_raw_hp = a.max_hp
    al.real_raw_hp = hp_override if hp_override > 0.0 else a.max_hp
    al.target_value = a.cost * 0.01 + a.static_threat_dps * 0.35
    al.is_armed_player_unit = a.static_threat_dps > 0.0
    idx = len(ctx.allies)
    ctx.allies.append(al)
    ctx.ally_grid.insert(idx, x, y)
    return idx


def _add_friend(ctx: SolverContext, kind: int, uid: int, x: int, y: int, cur_enemy_idx: int = -1) -> int:
    a = ARCHETYPES[kind]
    f = FriendSnap()
    f.uid = uid
    f.x, f.y, f.z = x, y, 0
    f.cur_enemy_idx = cur_enemy_idx
    f.has_current_target = cur_enemy_idx >= 0
    f.active_channel = a.channel
    f.has_turret = a.has_turret
    f.damage_self = a.damage_self
    f.infinite_mind_control = a.infinite_mind_control
    f.max_control_nodes = a.max_control_nodes
    f.is_ready_soon = True
    for wi, wp in enumerate(a.weapons):
        rw = build_resolved_weapon(wp, wi)
        f.weapons.append(rw)
        f.max_query_radius = max(f.max_query_radius, rw.eff_max_range)
        f.peak_shot_dmg = max(f.peak_shot_dmg, rw.base_volley_dmg)
        if rw.is_aoe:
            f.has_aoe_weapon = True
        if rw.subject_to_obstacles:
            f.needs_obstacle_fallback = True
        f.profile_control_mask |= rw.control_mask
    idx = len(ctx.friends)
    ctx.friends.append(f)
    ctx.friend_order.append(idx)
    return idx


def test1_overkill_distribution() -> bool:
    ctx = _new_ctx()
    _add_enemy(ctx, UNIT_PANTHER, 101, 2000, 1000, 150.0)
    _add_enemy(ctx, UNIT_PANTHER, 102, 2050, 1050, 150.0)
    _add_enemy(ctx, UNIT_PANTHER, 103, 2100, 1100, 450.0)
    for i in range(4):
        _add_ally(ctx, UNIT_PANTHER, 201 + i, 1200, 1000 + i * 64)
        _add_friend(ctx, UNIT_PANTHER, 201 + i, 1200, 1000 + i * 64)
    run_enemy_semantic_preprocess(ctx)
    sort_friend_shooters(ctx)
    ops = MockEngineOps(ctx)
    run_solve_and_dispatch(ctx, 100, 64, ops)
    counts = [0, 0, 0]
    for i in range(4):
        e_idx = ops.assigned_enemy.get(i, -1)
        if 0 <= e_idx < 3:
            counts[e_idx] += 1
    return counts == [1, 1, 2]


def test2_tier0_saturation_overflow() -> bool:
    ctx = _new_ctx()
    _add_enemy(ctx, UNIT_DEMO, 101, 1800, 1000, 300.0)
    _add_enemy(ctx, UNIT_PANTHER, 102, 1900, 1050, 450.0)
    _add_enemy(ctx, UNIT_PANTHER, 103, 1950, 950, 450.0)
    for i in range(8):
        _add_ally(ctx, UNIT_PANTHER, 201 + i, 1200, 900 + i * 48)
        _add_friend(ctx, UNIT_PANTHER, 201 + i, 1200, 900 + i * 48)
    run_enemy_semantic_preprocess(ctx)
    sort_friend_shooters(ctx)
    ops = MockEngineOps(ctx)
    run_solve_and_dispatch(ctx, 100, 64, ops)
    on_demo = sum(1 for i in range(8) if ops.assigned_enemy.get(i) == 0)
    on_others = sum(1 for i in range(8) if ops.assigned_enemy.get(i, -1) > 0)
    return ctx.enemies[0].tier == 0 and on_demo == 4 and on_others == 4


def test3_hostage_rescue_bounty() -> bool:
    ctx = _new_ctx()
    master_idx = _add_enemy(ctx, UNIT_MIND, 101, 2100, 1000, 500.0)
    hostage_idx = _add_enemy(ctx, UNIT_MAMMOTH, 102, 1750, 1000, 950.0)
    ctx.enemies[hostage_idx].is_hostage = True
    ctx.enemies[hostage_idx].master_idx = master_idx
    _add_ally(ctx, UNIT_PANTHER, 201, 1200, 1000)
    _add_ally(ctx, UNIT_PANTHER, 202, 1200, 1064)
    _add_friend(ctx, UNIT_PANTHER, 201, 1200, 1000)
    _add_friend(ctx, UNIT_PANTHER, 202, 1200, 1064)
    run_enemy_semantic_preprocess(ctx)
    sort_friend_shooters(ctx)
    ops = MockEngineOps(ctx)
    run_solve_and_dispatch(ctx, 100, 64, ops)
    return (
        ctx.enemies[master_idx].tier == 0
        and ctx.enemies[hostage_idx].tier == 2
        and ops.assigned_enemy.get(0) == master_idx
        and ops.assigned_enemy.get(1) == master_idx
    )


def test4_aoe_severe_ff_cease() -> bool:
    ctx = _new_ctx()
    e_idx = _add_enemy(ctx, UNIT_E2, 101, 2400, 1000, 125.0)
    for i in range(4):
        _add_ally(ctx, UNIT_MAMMOTH, 301 + i, 2400 + (i - 1) * 40, 1000 + (i % 2) * 40)
    _add_ally(ctx, UNIT_ARTY, 201, 1000, 1000)
    _add_friend(ctx, UNIT_ARTY, 201, 1000, 1000, cur_enemy_idx=e_idx)
    run_enemy_semantic_preprocess(ctx)
    sort_friend_shooters(ctx)
    ops = MockEngineOps(ctx)
    tel = run_solve_and_dispatch(ctx, 100, 64, ops)
    return ops.cease_fired.get(0, False) and tel.cease_fires == 1


def test5_riot_dual_weapon_switch() -> bool:
    ctx = _new_ctx()
    garr_idx = _add_enemy(ctx, UNIT_GARRISON_BLD, 101, 1800, 1000)
    _add_ally(ctx, UNIT_RIOT, 201, 1200, 1000)
    _add_friend(ctx, UNIT_RIOT, 201, 1200, 1000)
    run_enemy_semantic_preprocess(ctx)
    sort_friend_shooters(ctx)
    ops = MockEngineOps(ctx)
    run_solve_and_dispatch(ctx, 100, 64, ops)
    return ops.assigned_enemy.get(0) == garr_idx and ops.assigned_wpn.get(0) == 1


def test6_mind_control_safety_and_anticollision() -> bool:
    ctx = _new_ctx()
    e0 = _add_enemy(ctx, UNIT_MAMMOTH, 101, 2000, 1000, 950.0)
    e1 = _add_enemy(ctx, UNIT_MAMMOTH, 102, 2000, 1128, 950.0)
    f0 = _add_friend(ctx, UNIT_MIND, 201, 1200, 1000)
    f1 = _add_friend(ctx, UNIT_MIND, 202, 1200, 1128)
    f2 = _add_friend(ctx, UNIT_MIND, 203, 1200, 1256, cur_enemy_idx=e0)
    ctx.friends[f2].cur_control_nodes = 3
    ctx.friends[f2].self_health_ratio = 0.60
    _add_ally(ctx, UNIT_MIND, 201, 1200, 1000)
    _add_ally(ctx, UNIT_MIND, 202, 1200, 1128)
    _add_ally(ctx, UNIT_MIND, 203, 1200, 1256)
    run_enemy_semantic_preprocess(ctx)
    sort_friend_shooters(ctx)
    ops = MockEngineOps(ctx)
    run_solve_and_dispatch(ctx, 100, 64, ops)
    a0 = ops.assigned_enemy.get(f0, -1)
    a1 = ops.assigned_enemy.get(f1, -1)
    split_ok = a0 >= 0 and a1 >= 0 and a0 != a1 and a0 in (e0, e1)
    return split_ok and ops.cease_fired.get(f2, False)


def test7_cliff_two_slot_los_memo() -> bool:
    ctx = _new_ctx()
    _add_enemy(ctx, UNIT_PANTHER, 101, 1800, 950, 150.0)
    _add_enemy(ctx, UNIT_PANTHER, 102, 1800, 1000, 160.0)
    _add_enemy(ctx, UNIT_PANTHER, 103, 1800, 1050, 450.0)
    _add_ally(ctx, UNIT_PANTHER, 201, 1200, 1000)
    _add_friend(ctx, UNIT_PANTHER, 201, 1200, 1000)
    run_enemy_semantic_preprocess(ctx)
    sort_friend_shooters(ctx)
    ops1 = MockEngineOps(ctx, blocked_pairs={(0, 0), (0, 1)})
    tel1 = run_solve_and_dispatch(ctx, 100, 64, ops1)
    c1_ok = ops1.assigned_enemy.get(0) == 2 and tel1.los_blocked == 2

    f = ctx.friends[0]
    f.cur_enemy_idx = -1
    f.los_blocked_enemy_idx = ctx.resolve_los_blocked_for_shooter(f.uid, f.x, f.y, 104)
    run_enemy_semantic_preprocess(ctx)
    ops2 = MockEngineOps(ctx, blocked_pairs={(0, 0), (0, 1)})
    tel2 = run_solve_and_dispatch(ctx, 104, 64, ops2)
    c2_ok = ops2.assigned_enemy.get(0) == 2 and tel2.los_memo_skips == 2 and tel2.los_blocked == 0
    return c1_ok and c2_ok


def test8_rearm_no_double_los_charge() -> bool:
    ctx = _new_ctx()
    for i in range(4):
        _add_enemy(ctx, UNIT_PANTHER, 100 + i, 1600, 1000 + i * 90)
    for i in range(20):
        fi = _add_friend(ctx, UNIT_PANTHER, 200 + i, 1000, 900 + i * 35)
        f = ctx.friends[fi]
        f.rearm_left = 20
        f.is_ready_soon = False
        f.weapons[0].subject_to_obstacles = True
        f.needs_obstacle_fallback = True
    run_enemy_semantic_preprocess(ctx)
    sort_friend_shooters(ctx)
    ops = MockEngineOps(ctx, force_rearm=True)
    tel = run_solve_and_dispatch(ctx, 100, 64, ops)
    return tel.retargets == 20 and tel.los_checks == 20 and not tel.budget_hit


def test_ablation_switches_effective() -> bool:
    # Verify turning off use_alloc_hp makes all 4 panthers pile on the first 150 HP tank
    ctx = _new_ctx(AblationFlags(use_alloc_hp=False))
    _add_enemy(ctx, UNIT_PANTHER, 101, 2000, 1000, 150.0)
    _add_enemy(ctx, UNIT_PANTHER, 102, 2050, 1050, 150.0)
    _add_enemy(ctx, UNIT_PANTHER, 103, 2100, 1100, 450.0)
    for i in range(4):
        _add_ally(ctx, UNIT_PANTHER, 201 + i, 1200, 1000 + i * 64)
        _add_friend(ctx, UNIT_PANTHER, 201 + i, 1200, 1000 + i * 64)
    run_enemy_semantic_preprocess(ctx)
    sort_friend_shooters(ctx)
    ops = MockEngineOps(ctx)
    run_solve_and_dispatch(ctx, 100, 64, ops)
    piled_on_one = len(set(ops.assigned_enemy.values())) == 1

    # Verify turning off use_ff_guard stops ARTY from ceasing fire
    ctx2 = _new_ctx(AblationFlags(use_ff_guard=False))
    e_idx = _add_enemy(ctx2, UNIT_E2, 101, 2400, 1000, 125.0)
    for i in range(4):
        _add_ally(ctx2, UNIT_MAMMOTH, 301 + i, 2400 + (i - 1) * 40, 1000 + (i % 2) * 40)
    _add_ally(ctx2, UNIT_ARTY, 201, 1000, 1000)
    _add_friend(ctx2, UNIT_ARTY, 201, 1000, 1000, cur_enemy_idx=e_idx)
    run_enemy_semantic_preprocess(ctx2)
    sort_friend_shooters(ctx2)
    ops2 = MockEngineOps(ctx2)
    tel2 = run_solve_and_dispatch(ctx2, 100, 64, ops2)
    ff_off_ok = tel2.cease_fires == 0

    return piled_on_one and ff_off_ok


def main() -> int:
    tests: List[Tuple[str, callable]] = [
        ("T1_OverkillDistribution", test1_overkill_distribution),
        ("T2_Tier0SaturationOverflow", test2_tier0_saturation_overflow),
        ("T3_HostageRescueBounty", test3_hostage_rescue_bounty),
        ("T4_AoeSevereFriendlyFireCease", test4_aoe_severe_ff_cease),
        ("T5_RiotDualWeaponSwitch", test5_riot_dual_weapon_switch),
        ("T6_MindControlSafetyAndAntiCollision", test6_mind_control_safety_and_anticollision),
        ("T7_CliffTwoSlotLosMemo", test7_cliff_two_slot_los_memo),
        ("T8_RearmNoDoubleLosCharge", test8_rearm_no_double_los_charge),
        ("T9_AblationSwitchesSanity", test_ablation_switches_effective),
    ]
    failed = 0
    print("=" * 68)
    print(" [PARITY CHECK] Python Port vs C++ sim_unit_tests.cpp (T1~T8 + Sanity)")
    print("=" * 68)
    for name, fn in tests:
        ok = fn()
        status = "PASS" if ok else "FAIL"
        print(f"  [{status}] {name}")
        if not ok:
            failed += 1
    print(f"\nResult: {len(tests) - failed}/{len(tests)} PASSED")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
