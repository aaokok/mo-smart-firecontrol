"""Realistic V2.2 Solver Variants & Dual-Side Evaluator for R1~R4.

Builds cleanly on top of `realistic_arena.py` and `solver_core.py` without touching
the committed baseline files. Implements and compares:
  1. Full_V2 (faithful baseline)
  2. V2.1_SimOpt (the static-sim optimal config from Phase 2, stress-tested here!)
  3. Healer-Aware Dynamic Safety (adapts safety & +HP heal-pad when enemy medics cover target)
  4. TTF Turret-Aware Sort & Continuous Turret Turn-Factor (uses real turret facing & ROT)
  5. Execution Override + Lethal-Aware FF (kill enemy > wound enemy > chip ally, still guards ally kills)
  6. Combined V2.2_Realistic_Full
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from typing import Dict, List, Optional, Tuple

from ablation_config import FULL_V2_FLAGS
from realistic_arena import (
    REAL_ARCHETYPES,
    REALISTIC_SCENARIOS,
    RealisticScenarioSpec,
    RealisticWorld,
    RealUnit,
    get_unit_ext,
    run_realistic_vanilla_ai,
    setup_realistic_scenario,
    step_realistic_world,
)
from sim_arena import (
    K_MAX_FRAMES,
    K_SOLVE_INTERVAL,
    _angle_diff_raw,
    _desired_facing_raw,
    _dist2d,
    build_resolved_weapon,
)
from solver_core import (
    AllySnap,
    ChannelBits,
    ControlBits,
    EnemySnap,
    FriendSnap,
    K_AOE_MIN_RADIUS_LEPTONS,
    K_AOE_SEVERE_FF_CEASE_THRESHOLD,
    K_AOE_SPLASH_DEDUCT_FACTOR,
    K_AOE_TOP_K,
    K_AUTO_RETARGET_COOLDOWN_FRAMES,
    K_FRIENDLY_FIRE_PENALTY_SCALE,
    K_HIGH_VALUE_TARGET_THRESHOLD,
    K_HYSTERESIS_TIER1,
    K_HYSTERESIS_TIER2,
    K_SAFETY_TIER1,
    K_SAFETY_TIER2,
    K_SLOW_TURN_PRE_FIRE_HYSTERESIS,
    ResolvedWeapon,
    SolverContext,
    TargetCand,
    _insert_top_k,
    compute_turn_factor,
    deduct_enemy_alloc_hp,
    fast_overkill_penalty,
    is_enemy_in_resolved_weapon_range,
)


@dataclass(frozen=True)
class RealisticParams:
    name: str = "Full_V2"

    # 1. Safety / AllocHP + Healer-Aware Dynamics
    safety_tier1: float = K_SAFETY_TIER1           # V2 default 1.12
    healer_aware: bool = False                     # Enable dynamic enemy-medic detection
    healer_safety_mult: float = 1.14               # Safety multiplier when enemy medic can reach target
    healer_hp_pad: float = 40.0                    # Extra HP pad (<=50) against incoming single-target heal
    healer_target_bonus: float = 1.0               # Multiplier on enemy medic target_value (>1 prioritizes killing medics)

    # 2. Shooter Sort & Turret Rotation Awareness
    # Modes: "v2_default", "ready_exact", "ttf_exact"
    shooter_sort_mode: str = "v2_default"
    turret_turn_weight: float = 0.0                # 0.0 => legacy (turreted=1.0); >0 => continuous extra_wait / rof penalty

    # 3. Friendly-Fire & Execution Override
    ff_penalty_scale: float = K_FRIENDLY_FIRE_PENALTY_SCALE  # V2 default 1.35
    ff_high_val_cease_ratio: float = -1.0          # <0 => legacy never cease high-val; >0 => V2.1 strict cease
    lethal_aware_ff: bool = False                  # Distinguish ally kill vs ally chip damage
    ff_chip_mult: float = 0.85                     # Penalty multiplier for non-lethal chip on healthy ally
    ff_wounded_ally_mult: float = 1.45             # Penalty multiplier for non-lethal hit on wounded (<40%) ally
    ff_lethal_mult: float = 2.60                   # Penalty multiplier when splash would KILL an ally
    exec_override: bool = False                    # Allow chipping allies to FINISH-KILL a high-value enemy before retreat
    exec_chip_discount: float = 0.45               # Discount on non-lethal chip penalty during clean execution
    exec_min_enemy_cost: float = 400.0             # Minimum enemy cost eligible for execution override

    # 4. Anti-chatter hysteresis (keep V2 robust values by default)
    hyst_tier1: float = K_HYSTERESIS_TIER1         # 1.25
    cooling_hyst: float = 1.60                     # 1.60


# ============================================================================
# Preset Configurations for Systematic Comparison
# ============================================================================

CFG_FULL_V2 = RealisticParams(name="Full_V2")

CFG_V21_SIMOPT = RealisticParams(
    name="V2.1_SimOpt",
    safety_tier1=1.03,
    shooter_sort_mode="ready_exact",
    ff_penalty_scale=2.40,
    ff_high_val_cease_ratio=1.15,
)

# Safety sweep presets for R1 (Healer + Retreat)
CFG_SAFETY_103 = RealisticParams(name="Safety_1.03", safety_tier1=1.03)
CFG_SAFETY_107 = RealisticParams(name="Safety_1.07", safety_tier1=1.07)
CFG_SAFETY_118 = RealisticParams(name="Safety_1.18", safety_tier1=1.18)

CFG_HEALER_AWARE = RealisticParams(
    name="V2.2_HealerAware",
    safety_tier1=1.05,
    healer_aware=True,
    healer_safety_mult=1.12,
    healer_hp_pad=45.0,
    healer_target_bonus=1.0,
)

CFG_HEALER_PLUS_FOCUS = RealisticParams(
    name="V2.2_Healer+SnipeMedic",
    safety_tier1=1.05,
    healer_aware=True,
    healer_safety_mult=1.12,
    healer_hp_pad=45.0,
    healer_target_bonus=1.45,
)

# Turret-rotation presets for R2
CFG_SORT_READY = RealisticParams(
    name="Sort_ReadyExact",
    shooter_sort_mode="ready_exact",
)

CFG_TTF_TURRET = RealisticParams(
    name="V2.2_TTF+TurretTurn",
    shooter_sort_mode="ttf_exact",
    turret_turn_weight=0.70,
)

CFG_TURRET_TURN_ONLY = RealisticParams(
    name="TurretTurnOnly",
    shooter_sort_mode="v2_default",
    turret_turn_weight=0.70,
)

# Friendly-fire & Execution Override presets for R3
CFG_FF_STRICT_V21 = RealisticParams(
    name="FF_Strict_V2.1",
    ff_penalty_scale=2.40,
    ff_high_val_cease_ratio=1.15,
)

CFG_EXEC_OVERRIDE = RealisticParams(
    name="V2.2_ExecOverride",
    ff_penalty_scale=1.35,
    ff_high_val_cease_ratio=1.50,  # Still stops pointless non-kill friendly fire
    lethal_aware_ff=True,
    ff_chip_mult=0.80,
    ff_wounded_ally_mult=1.45,
    ff_lethal_mult=2.60,
    exec_override=True,
    exec_chip_discount=0.40,
    exec_min_enemy_cost=400.0,
)

# Combined V2.2 Realistic Champions
CFG_V22_CORE = RealisticParams(
    name="V2.2_Realistic_Core",
    safety_tier1=1.05,
    healer_aware=True,
    healer_safety_mult=1.12,
    healer_hp_pad=45.0,
    healer_target_bonus=1.0,
    shooter_sort_mode="ttf_exact",
    turret_turn_weight=0.70,
    ff_penalty_scale=1.35,
    ff_high_val_cease_ratio=1.50,
    lethal_aware_ff=True,
    ff_chip_mult=0.80,
    ff_wounded_ally_mult=1.45,
    ff_lethal_mult=2.60,
    exec_override=True,
    exec_chip_discount=0.40,
    exec_min_enemy_cost=400.0,
)

CFG_V22_FULL = RealisticParams(
    name="V2.2_Realistic_Full",
    safety_tier1=1.05,
    healer_aware=True,
    healer_safety_mult=1.12,
    healer_hp_pad=45.0,
    healer_target_bonus=1.45,
    shooter_sort_mode="ttf_exact",
    turret_turn_weight=0.70,
    ff_penalty_scale=1.35,
    ff_high_val_cease_ratio=1.50,
    lethal_aware_ff=True,
    ff_chip_mult=0.80,
    ff_wounded_ally_mult=1.45,
    ff_lethal_mult=2.60,
    exec_override=True,
    exec_chip_discount=0.40,
    exec_min_enemy_cost=400.0,
)


# ============================================================================
# Extended Snapshots & Realistic Solver Pipeline
# ============================================================================

class _RealFriendMeta:
    __slots__ = ("turret_facing_raw", "rot_per_frame", "min_turn_frames", "cur_turn_frames")

    def __init__(self, turret_facing_raw: int, rot_per_frame: int) -> None:
        self.turret_facing_raw = turret_facing_raw
        self.rot_per_frame = max(200, rot_per_frame)
        self.min_turn_frames = 0.0
        self.cur_turn_frames = 0.0


class _RealEnemyMeta:
    __slots__ = ("is_healer", "medic_covered", "is_retreating")

    def __init__(self, is_healer: bool, medic_covered: bool, is_retreating: bool) -> None:
        self.is_healer = is_healer
        self.medic_covered = medic_covered
        self.is_retreating = is_retreating


def _turn_frames_to(cur_facing: int, fx: int, fy: int, ex: int, ey: int, rot_per_frame: int) -> float:
    des = _desired_facing_raw(float(fx), float(fy), float(ex), float(ey))
    diff = _angle_diff_raw(cur_facing, des)
    if diff <= 0x0800:  # Already aligned within fire tolerance
        return 0.0
    return float(diff - 0x0800) / float(max(200, rot_per_frame))


def _compute_realistic_turn_factor(
    f: FriendSnap, fm: _RealFriendMeta, e: EnemySnap, wpn: ResolvedWeapon, p: RealisticParams
) -> float:
    if p.turret_turn_weight <= 0.0:
        return compute_turn_factor(FULL_V2_FLAGS, f, wpn, e)

    # Continuous physical turn-time model for BOTH turreted and turretless units!
    # Crucially, turret rotation overlaps with weapon reload (`rearm_left`), so only
    # the *excess* wait beyond reload (`max(0, turn_frames - rearm_left)`) wastes DPS!
    t_frames = _turn_frames_to(fm.turret_facing_raw, f.x, f.y, e.x, e.y, fm.rot_per_frame)
    extra_wait = max(0.0, t_frames - float(f.rearm_left))
    if extra_wait <= 0.5:
        return 1.0
    eff_rof = max(25.0, wpn.eff_rof)
    # Slow turretless hulls still suffer stronger turn overhead (movement/facing commit)
    mult = p.turret_turn_weight * (1.35 if not f.has_turret else 1.0)
    return 1.0 / (1.0 + mult * (extra_wait / eff_rof))


def _estimate_realistic_aoe_score(
    ctx: SolverContext,
    wpn: ResolvedWeapon,
    e_idx: int,
    direct_dmg: float,
    p: RealisticParams,
) -> Tuple[float, float, bool, int]:
    """Return (net_score_gain, raw_ff_loss, is_clean_exec, ally_kills_caused)."""
    e_primary = ctx.enemies[e_idx]
    is_exec = (
        direct_dmg >= e_primary.alloc_hp * 0.92
        and e_primary.base_cost >= p.exec_min_enemy_cost
    )
    if not wpn.is_aoe or wpn.splash_radius < K_AOE_MIN_RADIUS_LEPTONS:
        return direct_dmg * e_primary.target_value, 0.0, is_exec, 0

    r = float(wpn.splash_radius)
    r_sq = float(wpn.splash_radius_sq)
    pct_min = wpn.percent_at_max

    gain = 0.0
    for oe in ctx.enemies:
        dx = float(oe.x - e_primary.x)
        dy = float(oe.y - e_primary.y)
        d2 = dx * dx + dy * dy
        if d2 > r_sq:
            continue
        dist = math.sqrt(d2)
        falloff = max(pct_min, 1.0 - (1.0 - pct_min) * (dist / max(1.0, r)))
        verses = ctx.verses.query(wpn.warhead_id, oe.armor_idx).verses
        if verses <= 0.0:
            continue
        dmg = (wpn.base_volley_dmg * falloff * verses) / max(0.1, oe.effective_armor_mult)
        eff = min(dmg, max(0.0, oe.alloc_hp))
        gain += eff * oe.target_value

    ff_loss = 0.0
    ally_kills = 0
    if wpn.affects_allies:
        for a in ctx.allies:
            dx = float(a.x - e_primary.x)
            dy = float(a.y - e_primary.y)
            d2 = dx * dx + dy * dy
            if d2 > r_sq:
                continue
            dist = math.sqrt(d2)
            falloff = max(pct_min, 1.0 - (1.0 - pct_min) * (dist / max(1.0, r)))
            verses = ctx.verses.query(wpn.warhead_id, a.armor_idx).verses
            if verses <= 0.0:
                continue
            # Both raw_dmg and a.real_raw_hp are in raw-HP units (pre-armor_mult division)
            dmg = wpn.base_volley_dmg * falloff * verses
            ally_val = max(1.0, a.target_value)
            if p.lethal_aware_ff:
                if dmg >= a.real_raw_hp * 0.98:
                    # Lethal friendly fire: huge penalty (killing our own unit!)
                    ally_kills += 1
                    ff_loss += (min(dmg, a.real_raw_hp) + a.max_raw_hp * 0.35) * ally_val * p.ff_lethal_mult
                else:
                    # Non-lethal chip: lighter if healthy, heavier if already low HP
                    ally_hp_frac = a.real_raw_hp / max(1.0, a.max_raw_hp)
                    chip_w = p.ff_wounded_ally_mult if ally_hp_frac < 0.40 else p.ff_chip_mult
                    ff_loss += dmg * ally_val * chip_w
            else:
                ff_loss += dmg * ally_val * p.ff_penalty_scale

    # Execution Override: if this shot cleanly kills a valuable enemy BEFORE they can
    # pull back to medics, and causes ZERO friendly kills, discount non-lethal chip!
    eff_ff_loss = ff_loss
    if p.exec_override and is_exec and ally_kills == 0 and ff_loss > 0.0:
        eff_ff_loss = ff_loss * p.exec_chip_discount

    return gain - eff_ff_loss, eff_ff_loss, is_exec, ally_kills


def _score_realistic_direct(
    ctx: SolverContext,
    f: FriendSnap,
    fm: _RealFriendMeta,
    e: EnemySnap,
    em: _RealEnemyMeta,
    wpn: ResolvedWeapon,
    p: RealisticParams,
) -> float:
    verses = ctx.verses.query(wpn.warhead_id, e.armor_idx).verses
    if verses <= 0.0:
        return 0.0
    shot_dmg = wpn.base_volley_dmg * verses
    if shot_dmg <= 0.0:
        return 0.0
    eff_dps = shot_dmg / max(1.0, wpn.eff_rof)
    denom = max(12.0, e.alloc_hp)
    base_score = (e.target_value * eff_dps) / denom
    # Mild execution bonus if target is actively retreating with medic support
    if p.healer_aware and em.is_retreating and shot_dmg >= e.alloc_hp * 0.85:
        base_score *= 1.25
    eff_ratio = min(1.0, e.alloc_hp / max(1.0, shot_dmg))
    base_score *= fast_overkill_penalty(eff_ratio)
    base_score *= _compute_realistic_turn_factor(f, fm, e, wpn, p)
    return base_score


def run_realistic_solver_for_team(
    w: RealisticWorld,
    team: int,
    ctx: SolverContext,
    retarget_frames: Dict[int, int],
    frame: int,
    p: RealisticParams,
) -> None:
    ctx.clear_tick()

    # 1. Collect enemy healers first (for medic-coverage check)
    enemy_healer_coords: List[Tuple[float, float, float]] = []
    for u in w.units:
        if u.alive and u.team != team:
            ext = get_unit_ext(u.kind)
            if ext.is_healer:
                enemy_healer_coords.append((u.x, u.y, float(ext.heal_range)))

    # 2. Build EnemySnap & AllySnap
    enemy_to_unit: List[int] = []
    unit_to_enemy: Dict[int, int] = {}
    enemy_metas: List[_RealEnemyMeta] = []

    for i, u in enumerate(w.units):
        if not u.alive:
            continue
        a = REAL_ARCHETYPES[u.kind]
        ext = get_unit_ext(u.kind)
        if u.team != team:
            e = EnemySnap()
            e.uid = u.uid
            e.x = int(u.x)
            e.y = int(u.y)
            e.z = u.cell_level * 104
            e.cell_level = u.cell_level
            e.armor_idx = a.armor_idx
            e.effective_armor_mult = u.armor_mult
            e.real_raw_hp = max(1.0, u.hp * u.armor_mult)
            e.est_raw_hp = e.real_raw_hp
            e.base_cost = a.cost
            e.live_threat = a.static_threat_dps
            e.health_ratio = max(0.0, min(1.0, u.hp / max(1.0, u.max_hp)))
            e.is_armed = (len(a.weapons) > 0) or ext.is_healer
            e.is_building = a.is_building
            e.is_suicide = a.is_suicide

            # Check whether this enemy is within heal range (+350 chase margin) of any enemy medic
            covered = False
            if not ext.is_healer and a.armor_idx != 1:  # vehicles/armor can be healed by repair vehicles
                for hx, hy, hr in enemy_healer_coords:
                    if _dist2d(u.x, u.y, hx, hy) <= hr + 350.0:
                        covered = True
                        break

            e_idx = len(ctx.enemies)
            ctx.enemies.append(e)
            ctx.enemy_grid.insert(e_idx, e.x, e.y)
            enemy_to_unit.append(i)
            unit_to_enemy[i] = e_idx
            enemy_metas.append(_RealEnemyMeta(ext.is_healer, covered, u.is_retreating))
        else:
            al = AllySnap()
            al.uid = u.uid
            al.x = int(u.x)
            al.y = int(u.y)
            al.z = u.cell_level * 104
            al.armor_idx = a.armor_idx
            al.max_raw_hp = u.max_hp * u.armor_mult
            al.real_raw_hp = u.hp * u.armor_mult
            al.target_value = a.cost * 0.01 + a.static_threat_dps * 0.35
            al.is_armed_player_unit = (len(a.weapons) > 0) or ext.is_healer
            a_idx = len(ctx.allies)
            ctx.allies.append(al)
            ctx.ally_grid.insert(a_idx, al.x, al.y)

    if not ctx.enemies:
        return

    # 3. Accumulate in-flight bullets toward enemy snapshots
    for b in w.bullets:
        if b.team != team:
            continue
        e_idx = unit_to_enemy.get(b.target_idx, -1)
        if e_idx >= 0:
            e = ctx.enemies[e_idx]
            v = w.verses.query(b.warhead_id, e.armor_idx).verses
            e.incoming_raw_dmg += b.damage * v

    # 4. Enemy Semantic Preprocess (with optional Healer-Aware Dynamic Safety)
    for idx, e in enumerate(ctx.enemies):
        em = enemy_metas[idx]
        e.est_raw_hp = max(0.0, e.real_raw_hp - e.incoming_raw_dmg)
        e.tier = 1
        base_val = e.base_cost * 0.01 + e.live_threat * 0.35
        if em.is_healer and p.healer_target_bonus != 1.0:
            base_val *= p.healer_target_bonus
        e.target_value = max(0.5, base_val)

        if p.healer_aware and (em.medic_covered or em.is_retreating):
            # Target is protected by enemy repair vehicles or retreating toward medics!
            # Pad alloc_hp against an incoming +50 HP single-target repair pulse while shells fly.
            pad = p.healer_hp_pad if (e.health_ratio < 0.92 or e.incoming_raw_dmg > 0.0) else 0.0
            e.alloc_hp = max(0.0, e.est_raw_hp * p.healer_safety_mult + pad)
        else:
            e.alloc_hp = e.est_raw_hp * p.safety_tier1

    # 5. Build FriendSnap & Realistic Turret Meta
    friend_to_unit: List[int] = []
    friend_metas: List[_RealFriendMeta] = []

    for i, u in enumerate(w.units):
        if not u.alive or u.team != team:
            continue
        a = REAL_ARCHETYPES[u.kind]
        ext = get_unit_ext(u.kind)
        if ext.is_healer or len(a.weapons) == 0:
            continue

        f = FriendSnap()
        f.uid = u.uid
        f.x = int(u.x)
        f.y = int(u.y)
        f.z = u.cell_level * 104
        f.cell_level = u.cell_level
        f.facing_raw = u.facing_raw
        f.rearm_left = u.rearm
        f.has_turret = a.has_turret
        f.is_turretless_slow_turn = a.is_turretless_slow_turn
        f.active_channel = a.channel
        f.cur_enemy_idx = unit_to_enemy.get(u.target_idx, -1)
        f.weapons = [build_resolved_weapon(wdef, s) for s, wdef in enumerate(a.weapons)]

        rot_spd = ext.turret_rot_per_frame if a.has_turret else ext.hull_rot_per_frame
        cur_f = u.turret_facing_raw if a.has_turret else u.facing_raw
        fm = _RealFriendMeta(cur_f, rot_spd)

        # Estimate minimum turret turn frames to an in-range enemy (for TTF shooter sorting!)
        w0 = f.weapons[0]
        best_tf = 999.0
        for e in ctx.enemies:
            if is_enemy_in_resolved_weapon_range(ctx.range_params, f, w0, e):
                tf = _turn_frames_to(cur_f, f.x, f.y, e.x, e.y, rot_spd)
                if tf < best_tf:
                    best_tf = tf
        fm.min_turn_frames = 0.0 if best_tf >= 999.0 else best_tf
        if f.cur_enemy_idx >= 0:
            ce = ctx.enemies[f.cur_enemy_idx]
            fm.cur_turn_frames = _turn_frames_to(cur_f, f.x, f.y, ce.x, ce.y, rot_spd)
        else:
            fm.cur_turn_frames = fm.min_turn_frames

        f_idx = len(ctx.friends)
        ctx.friends.append(f)
        ctx.friend_order.append(f_idx)
        friend_to_unit.append(i)
        friend_metas.append(fm)

    if not ctx.friends:
        return

    # 6. Shooter Sorting (V2 Default vs ReadyExact vs TTF_Exact!)
    def peak_dmg(f: FriendSnap) -> float:
        return max((wdef.base_volley_dmg for wdef in f.weapons), default=0.0)

    if p.shooter_sort_mode == "ready_exact":
        ctx.friend_order.sort(key=lambda idx: (
            ctx.friends[idx].rearm_left,
            -peak_dmg(ctx.friends[idx]),
            ctx.friends[idx].uid,
        ))
    elif p.shooter_sort_mode == "ttf_exact":
        # True Time-To-Fire = max(rearm_left, min_turn_frames)!
        # Shooters whose barrel is ALREADY pointed at a target AND reloaded go FIRST!
        ctx.friend_order.sort(key=lambda idx: (
            int(round(max(float(ctx.friends[idx].rearm_left), friend_metas[idx].min_turn_frames))),
            -peak_dmg(ctx.friends[idx]),
            ctx.friends[idx].uid,
        ))
    else:
        # V2 default bucketed sort
        ctx.friend_order.sort(key=lambda idx: (
            0 if ctx.friends[idx].rearm_left <= 10 else 1,
            -peak_dmg(ctx.friends[idx]),
            ctx.friends[idx].uid,
        ))

    # 7. Per-shooter Greedy Target Allocation + Execution-Aware AOE + Hysteresis
    for f_idx in ctx.friend_order:
        f = ctx.friends[f_idx]
        fm = friend_metas[f_idx]
        u = w.units[friend_to_unit[f_idx]]
        wpn = f.weapons[0]
        is_aoe_ff = wpn.is_aoe and wpn.affects_allies

        best_e = -1
        best_score = -1e18
        best_clean_exec = False
        best_ally_kills = 0
        best_ff_loss = 0.0
        best_raw_gain = 0.0

        cur_score = -1e18
        cur_valid = False
        cur_e = f.cur_enemy_idx

        if is_aoe_ff:
            top_cands: List[TargetCand] = []
            for e_idx, e in enumerate(ctx.enemies):
                if e.alloc_hp <= 0.0:
                    continue
                if not is_enemy_in_resolved_weapon_range(ctx.range_params, f, wpn, e):
                    continue
                sc = _score_realistic_direct(ctx, f, fm, e, enemy_metas[e_idx], wpn, p)
                if sc > 0.0:
                    v_c = ctx.verses.query(wpn.warhead_id, e.armor_idx).verses
                    _insert_top_k(top_cands, K_AOE_TOP_K, TargetCand(e_idx, 0, sc, wpn.base_volley_dmg * v_c))

            for cand in top_cands:
                e = ctx.enemies[cand.enemy_idx]
                verses = ctx.verses.query(wpn.warhead_id, e.armor_idx).verses
                direct_dmg = wpn.base_volley_dmg * verses
                net_aoe, ff_loss, is_exec, ally_kills = _estimate_realistic_aoe_score(
                    ctx, wpn, cand.enemy_idx, direct_dmg, p
                )
                raw_gain = net_aoe + ff_loss
                tf = _compute_realistic_turn_factor(f, fm, e, wpn, p)
                adj = net_aoe * tf
                if cand.enemy_idx == cur_e:
                    cur_valid = True
                    cur_score = adj
                if adj > best_score:
                    best_score = adj
                    best_e = cand.enemy_idx
                    best_clean_exec = is_exec
                    best_ally_kills = ally_kills
                    best_ff_loss = ff_loss
                    best_raw_gain = raw_gain

            # Friendly-fire cease-fire check (respecting Execution Override!)
            if best_e >= 0:
                e_best = ctx.enemies[best_e]
                is_high_val = e_best.target_value >= K_HIGH_VALUE_TARGET_THRESHOLD
                severe_neg = (best_score < K_AOE_SEVERE_FF_CEASE_THRESHOLD)
                # Execution Override: if killing a high-value enemy without killing allies, DO NOT cease fire!
                exec_protected = (p.exec_override and best_clean_exec and best_ally_kills == 0)

                must_cease = False
                if not exec_protected:
                    if severe_neg and not is_high_val:
                        must_cease = True
                    elif p.ff_high_val_cease_ratio > 0.0 and best_ff_loss > 0.0:
                        if best_ally_kills > 0 and best_ff_loss > best_raw_gain * 0.90:
                            must_cease = True
                        elif best_ff_loss > best_raw_gain * p.ff_high_val_cease_ratio:
                            must_cease = True

                if must_cease:
                    u.target_idx = -1
                    w.cease_fires[team] += 1
                    continue
        else:
            # Standard direct-fire pass
            for e_idx, e in enumerate(ctx.enemies):
                if e.alloc_hp <= 0.0:
                    continue
                if not is_enemy_in_resolved_weapon_range(ctx.range_params, f, wpn, e):
                    continue
                sc = _score_realistic_direct(ctx, f, fm, e, enemy_metas[e_idx], wpn, p)
                if e_idx == cur_e:
                    cur_valid = True
                    cur_score = sc
                if sc > best_score:
                    best_score = sc
                    best_e = e_idx

            # Fallback if all in-range enemies have alloc_hp <= 0 (finish lowest est_raw_hp)
            if best_e < 0:
                best_fb_score = -1e18
                for e_idx, e in enumerate(ctx.enemies):
                    if not is_enemy_in_resolved_weapon_range(ctx.range_params, f, wpn, e):
                        continue
                    verses = ctx.verses.query(wpn.warhead_id, e.armor_idx).verses
                    if verses <= 0.0:
                        continue
                    tf = _compute_realistic_turn_factor(f, fm, e, wpn, p)
                    fb = (e.target_value * verses * tf) / max(15.0, e.est_raw_hp)
                    if fb > best_fb_score:
                        best_fb_score = fb
                        best_e = e_idx
                        best_score = fb

        if best_e < 0:
            continue

        # Anti-chatter hysteresis & cooldown
        chosen_e = best_e
        if cur_valid and cur_e >= 0 and cur_e != best_e:
            cur_enemy = ctx.enemies[cur_e]
            if cur_enemy.alloc_hp > 0.0 and cur_score > 0.0:
                last_f = retarget_frames.get(f.uid, -9999)
                in_cd = (frame - last_f) < K_AUTO_RETARGET_COOLDOWN_FRAMES
                if in_cd:
                    chosen_e = cur_e
                else:
                    req = p.hyst_tier1
                    if f.rearm_left > 10:
                        req = max(req, p.cooling_hyst)
                    if f.is_turretless_slow_turn and f.rearm_left <= 6:
                        req = max(req, K_SLOW_TURN_PRE_FIRE_HYSTERESIS)
                    if best_score < cur_score * req:
                        chosen_e = cur_e

        # Apply target & deduct alloc_hp
        if chosen_e != cur_e:
            u.target_idx = enemy_to_unit[chosen_e]
            u.target_wpn_idx = 0
            retarget_frames[f.uid] = frame
            w.retargets[team] += 1
        else:
            u.target_idx = enemy_to_unit[chosen_e]
            u.target_wpn_idx = 0

        chosen_enemy = ctx.enemies[chosen_e]
        v_ded = ctx.verses.query(wpn.warhead_id, chosen_enemy.armor_idx).verses
        deduct_enemy_alloc_hp(FULL_V2_FLAGS, chosen_enemy, wpn.base_volley_dmg * v_ded)


# ============================================================================
# Match Runners: (A) vs Realistic Vanilla AI, (B) Head-to-Head Mirror Duel
# ============================================================================

@dataclass
class RealisticMatchMetrics:
    scenario_idx: int
    seed: int
    side_swapped: bool
    own_win: bool
    draw: bool
    frames: int
    net_econ_advantage: float      # (own_surv - own_loss) - (opp_surv - opp_loss)
    own_surv_value: float
    opp_surv_value: float
    own_ff_damage: float
    own_ff_kills: int
    own_heals: float
    opp_heals: float
    own_retreats_recovered: int
    opp_retreats_recovered: int
    own_turret_wait_frames: int
    own_overkill_dmg: float


def run_realistic_vs_vanilla(
    scenario_idx: int,
    seed: int,
    p: RealisticParams,
    swap_sides: bool = False,
) -> RealisticMatchMetrics:
    spec = REALISTIC_SCENARIOS[scenario_idx]
    w = RealisticWorld(seed, spec)
    setup_realistic_scenario(w, scenario_idx)

    own_team = 1 if swap_sides else 0
    opp_team = 0 if swap_sides else 1
    ctx = SolverContext(w.verses)
    retarget_frames: Dict[int, int] = {}

    frames = K_MAX_FRAMES
    for frame in range(1, K_MAX_FRAMES + 1):
        if frame == 1 or (frame % K_SOLVE_INTERVAL == 0):
            run_realistic_solver_for_team(w, own_team, ctx, retarget_frames, frame, p)
            run_realistic_vanilla_ai(w, opp_team)
        step_realistic_world(w)
        if w.count_combat_alive(0) == 0 or w.count_combat_alive(1) == 0:
            frames = frame
            break

    own_surv = w.surviving_value(own_team)
    opp_surv = w.surviving_value(opp_team)
    own_loss = w.total_cost(own_team) - own_surv
    opp_loss = w.total_cost(opp_team) - opp_surv
    net_econ = (own_surv - own_loss) - (opp_surv - opp_loss)

    own_c = w.count_combat_alive(own_team)
    opp_c = w.count_combat_alive(opp_team)
    if own_c > 0 and opp_c == 0:
        win, draw = True, False
    elif opp_c > 0 and own_c == 0:
        win, draw = False, False
    elif abs(own_surv - opp_surv) < 1e-3:
        win, draw = False, True
    else:
        win, draw = (own_surv > opp_surv), False

    return RealisticMatchMetrics(
        scenario_idx=scenario_idx,
        seed=seed,
        side_swapped=swap_sides,
        own_win=win,
        draw=draw,
        frames=frames,
        net_econ_advantage=net_econ,
        own_surv_value=own_surv,
        opp_surv_value=opp_surv,
        own_ff_damage=w.ff_damage[own_team],
        own_ff_kills=w.ff_kills[own_team],
        own_heals=w.total_heals[own_team],
        opp_heals=w.total_heals[opp_team],
        own_retreats_recovered=w.retreats_recovered[own_team],
        opp_retreats_recovered=w.retreats_recovered[opp_team],
        own_turret_wait_frames=w.turret_wait_frames[own_team],
        own_overkill_dmg=w.overkill_dmg[own_team],
    )


def run_realistic_h2h(
    scenario_idx: int,
    seed: int,
    p_cand: RealisticParams,
    p_base: RealisticParams = CFG_FULL_V2,
    swap_sides: bool = False,
) -> RealisticMatchMetrics:
    """Head-to-Head mirror duel: Candidate vs Baseline (alternating solve order every cycle)."""
    spec = REALISTIC_SCENARIOS[scenario_idx]
    w = RealisticWorld(seed, spec)
    setup_realistic_scenario(w, scenario_idx)

    cand_team = 1 if swap_sides else 0
    base_team = 0 if swap_sides else 1
    ctx_cand = SolverContext(w.verses)
    ctx_base = SolverContext(w.verses)
    rf_cand: Dict[int, int] = {}
    rf_base: Dict[int, int] = {}

    frames = K_MAX_FRAMES
    cycle = 0
    for frame in range(1, K_MAX_FRAMES + 1):
        if frame == 1 or (frame % K_SOLVE_INTERVAL == 0):
            if cycle % 2 == 0:
                run_realistic_solver_for_team(w, cand_team, ctx_cand, rf_cand, frame, p_cand)
                run_realistic_solver_for_team(w, base_team, ctx_base, rf_base, frame, p_base)
            else:
                run_realistic_solver_for_team(w, base_team, ctx_base, rf_base, frame, p_base)
                run_realistic_solver_for_team(w, cand_team, ctx_cand, rf_cand, frame, p_cand)
            cycle += 1
        step_realistic_world(w)
        if w.count_combat_alive(0) == 0 or w.count_combat_alive(1) == 0:
            frames = frame
            break

    cand_surv = w.surviving_value(cand_team)
    base_surv = w.surviving_value(base_team)
    cand_loss = w.total_cost(cand_team) - cand_surv
    base_loss = w.total_cost(base_team) - base_surv
    net_econ = (cand_surv - cand_loss) - (base_surv - base_loss)

    c_alive = w.count_combat_alive(cand_team)
    b_alive = w.count_combat_alive(base_team)
    if c_alive > 0 and b_alive == 0:
        win, draw = True, False
    elif b_alive > 0 and c_alive == 0:
        win, draw = False, False
    elif abs(cand_surv - base_surv) < 1e-3:
        win, draw = False, True
    else:
        win, draw = (cand_surv > base_surv), False

    return RealisticMatchMetrics(
        scenario_idx=scenario_idx,
        seed=seed,
        side_swapped=swap_sides,
        own_win=win,
        draw=draw,
        frames=frames,
        net_econ_advantage=net_econ,
        own_surv_value=cand_surv,
        opp_surv_value=base_surv,
        own_ff_damage=w.ff_damage[cand_team],
        own_ff_kills=w.ff_kills[cand_team],
        own_heals=w.total_heals[cand_team],
        opp_heals=w.total_heals[base_team],
        own_retreats_recovered=w.retreats_recovered[cand_team],
        opp_retreats_recovered=w.retreats_recovered[base_team],
        own_turret_wait_frames=w.turret_wait_frames[cand_team],
        own_overkill_dmg=w.overkill_dmg[cand_team],
    )


if __name__ == "__main__":
    # Quick smoke sanity check across all 4 realistic scenarios
    print("Running realistic suite sanity check...")
    for s in REALISTIC_SCENARIOS:
        m = run_realistic_vs_vanilla(s.idx, 50001, CFG_FULL_V2, swap_sides=False)
        m2 = run_realistic_h2h(s.idx, 50001, CFG_V22_FULL, CFG_FULL_V2, swap_sides=False)
        print(
            f"[{s.name}] V2 vs Vanilla: win={m.own_win} econ={m.net_econ_advantage:+.0f} "
            f"heals=({m.own_heals:.0f}/{m.opp_heals:.0f}) retreats_rec=({m.own_retreats_recovered}/{m.opp_retreats_recovered}) "
            f"ff={m.own_ff_damage:.0f}(k={m.own_ff_kills}) turWait={m.own_turret_wait_frames} | "
            f"H2H V2.2 vs V2: win={m2.own_win} econ={m2.net_econ_advantage:+.0f}"
        )
