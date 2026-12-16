"""V2.1 Algorithm Tuning & Head-to-Head Arena Lab.

Keeps the committed V2 ablation baseline (`solver_core.py`, `sim_arena.py`) completely
untouched, and provides a parameterized `TuningParams` layer + a dual-solver
Head-to-Head (V2.1 vs Full_V2) arena runner so every tweak can be rigorously
tested both against VanillaNearest (all 8 scenarios) and directly against Full_V2
in side-swapped mirror combat!
"""

from __future__ import annotations

import math
import time
from dataclasses import dataclass
from typing import Dict, List, Optional, Tuple

from ablation_config import FULL_V2_FLAGS
from sim_arena import (
    ARCHETYPES,
    K_MAX_FRAMES,
    K_SOLVE_INTERVAL,
    SCENARIOS,
    ArenaWorld,
    ScenarioSpec,
    SimBullet,
    SimUnit,
    _angle_diff_raw,
    _desired_facing_raw,
    _dist2d,
    _segment_hits_cliff,
    _step_facing_towards,
    build_resolved_weapon,
    init_default_mo_verses_table,
    run_vanilla_nearest_ai,
    setup_scenario,
)
from solver_core import (
    AllySnap,
    ChannelBits,
    ControlBits,
    EnemySnap,
    FireError,
    FriendSnap,
    K_AOE_MIN_RADIUS_LEPTONS,
    K_AOE_SEVERE_FF_CEASE_THRESHOLD,
    K_AOE_SPLASH_DEDUCT_FACTOR,
    K_AOE_TOP_K,
    K_ARMED_HOSTAGE_MULT,
    K_AUTO_RETARGET_COOLDOWN_FRAMES,
    K_BUILDING_DISCOUNT,
    K_ELEV_LUT_SIZE,
    K_EMP_BONUS_DIRECT_MULT,
    K_FALLBACK_TOP_K,
    K_FRIENDLY_FIRE_PENALTY_SCALE,
    K_HIGH_VALUE_TARGET_THRESHOLD,
    K_HYSTERESIS_TIER1,
    K_HYSTERESIS_TIER2,
    K_LEVEL_LEPTON_HEIGHT,
    K_MAX_ENGINE_PROBES_PER_CYCLE,
    K_MAX_LAZY_LOS_CHECKS_PER_CYCLE,
    K_MAX_LOS_CHECKS_PER_CYCLE,
    K_MIND_PENDING_DIRECT_MULT,
    K_SAFETY_TIER0,
    K_SAFETY_TIER1,
    K_SAFETY_TIER2,
    K_SLOW_TURN_PRE_FIRE_HYSTERESIS,
    K_TIER0_MIN_REAL_HP_RATIO,
    K_UNARMED_HOSTAGE_MULT,
    ResolvedWeapon,
    SolveCycleTelemetry,
    SolverContext,
    TargetCand,
    TargetChoiceResult,
    _channel_sort_priority,
    _insert_top_k,
    _should_prefer_alive_armed_fallback_over_tier2,
    commit_special_channel_target,
    compute_turn_factor,
    deduct_enemy_alloc_hp,
    fast_overkill_penalty,
    is_enemy_in_resolved_weapon_range,
    is_fire_error_acceptable,
    is_fire_error_hard_blocked,
    is_master_reachable_for_rescue,
    needs_range_recheck,
    predict_dual_weapon_index,
    resolve_native_weapon_index,
    score_control_channel_for_weapon,
    score_mind_control_for_weapon,
    score_temporal_channel_for_weapon,
    select_best_target_for_special_channel,
)


@dataclass(frozen=True)
class TuningParams:
    name: str = "Full_V2_Default"

    # 1. Safety / AllocHp margins
    safety_tier0: float = K_SAFETY_TIER0                  # Default 1.60
    safety_tier0_suicide: float = -1.0                    # <0 => use safety_tier0; >0 => dedicated suicide safety
    tier0_min_real_hp_ratio: float = K_TIER0_MIN_REAL_HP_RATIO  # Default 0.85
    tier0_suicide_min_floor: float = -1.0                 # <0 => use tier0_min_real_hp_ratio
    tier0_inflight_trust: float = -1.0                    # <0 => legacy floor_hp mode; >=0 => real - trust*inc
    safety_tier1: float = K_SAFETY_TIER1                  # Default 1.12
    safety_tier2: float = K_SAFETY_TIER2                  # Default 1.00

    # 2. Target value & Lanchester threat balance
    cost_weight: float = 0.01                             # Default 0.01
    threat_weight: float = 0.35                           # Default 0.35
    finish_kill_bonus: float = 0.0                        # Bonus multiplier when shot_dmg >= alloc_hp (clean finish)
    low_hp_focus_exp: float = 1.0                         # Exponent on denom (1.0 = classic Lanchester, >1 = sharper focus)

    # 3. Shooter priority sort policy
    # "v2_default", "ready_exact_then_dmg", "range_asc_then_dmg", "specialist_first", "low_dmg_first"
    shooter_sort_mode: str = "v2_default"
    ready_soon_threshold: int = 10                        # Default 10

    # 4. Anti-chatter / Hysteresis (turret vs turretless)
    turret_hyst_tier1: float = K_HYSTERESIS_TIER1         # Default 1.25
    turret_cooling_hyst: float = 1.60                     # Default 1.60
    turret_soft_cooldown_hyst: float = -1.0               # <0 => hard lock during cooldown; >0 => require this ratio
    turret_cooldown_frames: int = K_AUTO_RETARGET_COOLDOWN_FRAMES  # Default 12
    turretless_hyst_tier1: float = K_HYSTERESIS_TIER1     # Default 1.25

    # 5. AOE & Friendly-Fire Guard
    ff_penalty_scale: float = K_FRIENDLY_FIRE_PENALTY_SCALE  # Default 1.35
    ff_high_val_cease_ratio: float = -1.0                 # <0 => never cease-fire high-value; >0 => cease if ff_loss > ratio * gain
    aoe_splash_deduct_factor: float = K_AOE_SPLASH_DEDUCT_FACTOR  # Default 0.85

    # 6. LOS Fallback & Stagger probing
    fallback_top_k: int = K_FALLBACK_TOP_K                # Default 3
    lazy_los_stagger_mod: int = 3                         # Default 3 (1 = check every solve cycle)
    max_lazy_los_checks: int = K_MAX_LAZY_LOS_CHECKS_PER_CYCLE  # Default 12


DEFAULT_V2_PARAMS = TuningParams(name="Full_V2")


# ============================================================================
# Parameterized Solver Pipeline (exact match to solver_core.py under DEFAULT_V2_PARAMS)
# ============================================================================

def tuned_enemy_semantic_preprocess(ctx: SolverContext, p: TuningParams) -> None:
    enemies = ctx.enemies
    for e in enemies:
        inc = e.incoming_raw_dmg
        e.est_raw_hp = max(0.0, e.real_raw_hp - inc)
        role_mult = 1.0
        e.tier = 1
        e.is_hostage_master = False
        e.pending_control_mask = ControlBits.NONE
        e.pending_warp = False

        if e.is_building and not e.is_armed:
            role_mult = K_BUILDING_DISCOUNT
            e.tier = 2
        if e.is_suicide:
            role_mult = 2.2
            e.tier = 0
        if e.is_hostage:
            if is_master_reachable_for_rescue(ctx, e.master_idx):
                role_mult = K_ARMED_HOSTAGE_MULT if e.is_armed else K_UNARMED_HOSTAGE_MULT
                e.tier = 2
            else:
                role_mult *= 0.75
        if e.tier != 0 and e.carrier_idx >= 0 and not e.is_missile_spawn:
            role_mult *= 0.30
            e.tier = 2

        base_val = e.base_cost * p.cost_weight + e.live_threat * p.threat_weight
        e.target_value = max(0.5, base_val * role_mult)

    for hostage in enemies:
        if not hostage.is_hostage or hostage.tier < 2:
            continue
        m_idx = hostage.master_idx
        if m_idx < 0 or m_idx >= len(enemies):
            continue
        master = enemies[m_idx]
        master.is_hostage_master = True
        master.tier = 0
        hostage_cost = hostage.base_cost if hostage.base_cost > 0.0 else 500.0
        bounty = 1.5 * (hostage_cost * p.cost_weight + hostage.live_threat * p.threat_weight)
        master.target_value = max(40.0, master.target_value + bounty)

    for e in enemies:
        if e.tier == 0:
            s_t0 = p.safety_tier0_suicide if (e.is_suicide and p.safety_tier0_suicide > 0.0) else p.safety_tier0
            f_ratio = (
                p.tier0_suicide_min_floor
                if (e.is_suicide and p.tier0_suicide_min_floor >= 0.0)
                else p.tier0_min_real_hp_ratio
            )
            if p.tier0_inflight_trust >= 0.0:
                eff_rem = max(0.0, e.real_raw_hp - e.incoming_raw_dmg * p.tier0_inflight_trust)
                floor_hp = e.real_raw_hp * f_ratio
                base_hp = eff_rem if eff_rem > floor_hp else floor_hp
                if eff_rem <= 0.0 and f_ratio <= 0.0:
                    e.alloc_hp = 0.0
                    e.already_lethal = True
                else:
                    e.alloc_hp = base_hp * s_t0
                    e.already_lethal = False
            else:
                floor_hp = e.real_raw_hp * f_ratio
                base_hp = e.est_raw_hp if e.est_raw_hp > floor_hp else floor_hp
                e.alloc_hp = base_hp * s_t0
                e.already_lethal = False
        else:
            if e.est_raw_hp <= 0.0:
                e.alloc_hp = 0.0
                e.already_lethal = True
            else:
                safety = p.safety_tier1 if e.tier == 1 else p.safety_tier2
                e.alloc_hp = e.est_raw_hp * safety
                e.already_lethal = False


def _shooter_specialization_score(ctx: SolverContext, f: FriendSnap) -> float:
    """Higher score => narrower/more specialized weapon (e.g. anti-infantry SA vs versatile AP)."""
    if not f.weapons:
        return 0.0
    rw = f.weapons[0]
    if rw.warhead_id <= 0:
        return 0.0
    # Measure contrast across the 5 standard armor classes (1..5)
    vals = []
    for a_idx in (1, 2, 3, 4, 5):
        cv = ctx.verses.query(rw.warhead_id, a_idx)
        vals.append(cv.verses if cv.valid else 0.0)
    mx = max(vals) if vals else 1.0
    if mx <= 1e-4:
        return 0.0
    mean_ratio = sum(vals) / (len(vals) * mx)
    # 1.0 - mean_ratio: high for pure specialists (SA/RIOT), low for generalists (ARTY/SHOCK)
    return 1.0 - mean_ratio


def tuned_sort_friend_shooters(ctx: SolverContext, p: TuningParams) -> None:
    friends = ctx.friends
    mode = p.shooter_sort_mode
    if mode == "v2_default":
        ctx.friend_order.sort(
            key=lambda idx: (
                0 if friends[idx].hard_locked else 1,
                -_channel_sort_priority(friends[idx].active_channel),
                0 if friends[idx].is_ready_soon else 1,
                friends[idx].rearm_left if not friends[idx].is_ready_soon else 0,
                -friends[idx].peak_shot_dmg,
                friends[idx].uid,
            )
        )
    elif mode == "ready_exact_then_dmg":
        # Strictly prioritize rearm_left == 0 first, then exact rearm_left, then peak_shot_dmg
        ctx.friend_order.sort(
            key=lambda idx: (
                0 if friends[idx].hard_locked else 1,
                -_channel_sort_priority(friends[idx].active_channel),
                friends[idx].rearm_left,
                -friends[idx].peak_shot_dmg,
                friends[idx].uid,
            )
        )
    elif mode == "ready_bucket_then_dmg":
        # 3-tier readiness: (0) fire-now rearm==0, (1) next-tick rearm<=4, (2) cooling rearm>4
        # Preserves big-gun-first packing within same firing wave while preventing cooling guns from stealing fire-now targets!
        def _ready_bucket(r: int) -> Tuple[int, int]:
            if r <= 0:
                return (0, 0)
            if r <= 4:
                return (1, 0)
            return (2, r)

        ctx.friend_order.sort(
            key=lambda idx: (
                0 if friends[idx].hard_locked else 1,
                -_channel_sort_priority(friends[idx].active_channel),
                _ready_bucket(friends[idx].rearm_left),
                -friends[idx].peak_shot_dmg,
                friends[idx].uid,
            )
        )
    elif mode == "range_asc_then_dmg":
        # Short-range constrained units pick first so long-range units don't steal their only targets!
        ctx.friend_order.sort(
            key=lambda idx: (
                0 if friends[idx].hard_locked else 1,
                -_channel_sort_priority(friends[idx].active_channel),
                0 if friends[idx].is_ready_soon else 1,
                friends[idx].rearm_left if not friends[idx].is_ready_soon else 0,
                friends[idx].max_query_radius,
                -friends[idx].peak_shot_dmg,
                friends[idx].uid,
            )
        )
    elif mode == "specialist_first":
        # Specialists (high verses contrast, e.g., anti-infantry / anti-armor) + shorter range pick before generalists
        spec_cache = [_shooter_specialization_score(ctx, f) for f in friends]
        ctx.friend_order.sort(
            key=lambda idx: (
                0 if friends[idx].hard_locked else 1,
                -_channel_sort_priority(friends[idx].active_channel),
                0 if friends[idx].is_ready_soon else 1,
                friends[idx].rearm_left if not friends[idx].is_ready_soon else 0,
                -round(spec_cache[idx], 2),
                -friends[idx].peak_shot_dmg,
                friends[idx].uid,
            )
        )
    elif mode == "scarcity_first":
        # Units with fewer valid targets in range pick first (classic MRV / minimum-remaining-values heuristic!)
        deg_cache = []
        for f in friends:
            cnt = 0
            for e_idx in ctx.enemy_grid.iter_range(f.x, f.y, f.max_query_radius):
                e = ctx.enemies[e_idx]
                if f.weapons and is_enemy_in_resolved_weapon_range(ctx.range_params, f, f.weapons[0], e):
                    cnt += 1
            deg_cache.append(cnt)
        ctx.friend_order.sort(
            key=lambda idx: (
                0 if friends[idx].hard_locked else 1,
                -_channel_sort_priority(friends[idx].active_channel),
                0 if friends[idx].is_ready_soon else 1,
                friends[idx].rearm_left if not friends[idx].is_ready_soon else 0,
                deg_cache[idx] // 3,
                -friends[idx].peak_shot_dmg,
                friends[idx].uid,
            )
        )


def tuned_score_internal(
    ctx: SolverContext,
    p: TuningParams,
    f: FriendSnap,
    e: EnemySnap,
    wi: int,
    pre_cv,
    fallback_mode: bool,
) -> Tuple[bool, float, float]:
    if wi < 0 or wi >= len(f.weapons):
        return False, -1.0, 0.0
    rw = f.weapons[wi]
    if rw.warhead_id <= 0:
        return False, -1.0, 0.0
    if e.is_in_air:
        if not rw.can_aa:
            return False, -1.0, 0.0
    else:
        if not rw.can_ag:
            return False, -1.0, 0.0
    if not is_enemy_in_resolved_weapon_range(ctx.range_params, f, rw, e):
        return False, -1.0, 0.0

    cv = pre_cv if pre_cv is not None else ctx.verses.query(rw.warhead_id, e.armor_idx)
    if not cv.valid or not cv.passive_acquire or cv.verses <= 0.001:
        return False, -1.0, 0.0

    shot_dmg = rw.base_volley_dmg * cv.verses
    if shot_dmg <= 0.5:
        return False, -1.0, 0.0
    eff_dps = shot_dmg * (30.0 / rw.eff_rof)

    if not fallback_mode:
        alloc_hp = e.alloc_hp if e.alloc_hp > 1.0 else 1.0
        denom = alloc_hp if alloc_hp > shot_dmg else shot_dmg
        if p.low_hp_focus_exp != 1.0:
            denom = denom ** p.low_hp_focus_exp
        score = (eff_dps * e.target_value) / denom
        if e.tier >= 1 and shot_dmg > alloc_hp:
            eff_ratio = alloc_hp / shot_dmg
            if e.target_value >= K_HIGH_VALUE_TARGET_THRESHOLD:
                score *= (0.72 + 0.28 * eff_ratio)
            else:
                score *= fast_overkill_penalty(eff_ratio)
        elif p.finish_kill_bonus > 0.0 and e.tier >= 1 and shot_dmg >= alloc_hp * 0.85:
            # Clean kill-shot bonus (no severe overkill, guarantees instant enemy DPS removal!)
            score *= (1.0 + p.finish_kill_bonus)
    else:
        real_hp = e.real_raw_hp if e.real_raw_hp > 1.0 else 1.0
        denom = real_hp if real_hp > shot_dmg else shot_dmg
        if p.low_hp_focus_exp != 1.0:
            denom = denom ** p.low_hp_focus_exp
        score = (eff_dps * e.target_value) / denom
        if e.tier >= 1 and shot_dmg > real_hp:
            eff_ratio = real_hp / shot_dmg
            if e.target_value >= K_HIGH_VALUE_TARGET_THRESHOLD:
                score *= (0.72 + 0.28 * eff_ratio)
            else:
                score *= fast_overkill_penalty(eff_ratio)
        if e.est_raw_hp <= 0.0 and e.target_value < K_HIGH_VALUE_TARGET_THRESHOLD:
            score *= 0.25

    if (e.pending_control_mask & ControlBits.MIND_CONTROL) != 0 and e.tier != 0:
        score *= K_MIND_PENDING_DIRECT_MULT

    if (
        f.has_emp_effect
        and not e.is_organic
        and not e.is_building
        and e.live_threat > 25.0
        and ((e.control_status_mask | e.pending_control_mask) & ControlBits.EMP) == 0
    ):
        score *= K_EMP_BONUS_DIRECT_MULT

    score *= compute_turn_factor(ctx.flags, f, rw, e, special=False)
    if score <= 0.0:
        return False, -1.0, 0.0
    return True, score, shot_dmg


def tuned_score_base(
    ctx: SolverContext, p: TuningParams, f: FriendSnap, e: EnemySnap, fallback_mode: bool
) -> Tuple[bool, float, float, int]:
    if not f.weapons:
        return False, -1.0, 0.0, 0
    wi, cv = predict_dual_weapon_index(ctx.verses, f, e)
    if wi < 0:
        return False, -1.0, 0.0, 0
    ok, s, dmg = tuned_score_internal(ctx, p, f, e, wi, cv, fallback_mode)
    return ok, s, dmg, wi


def tuned_evaluate_aoe(
    ctx: SolverContext, p: TuningParams, f: FriendSnap, rw: ResolvedWeapon, center_idx: int, base_score: float
) -> Tuple[float, float, float]:
    """Return (total_score, ff_loss, gross_gain)."""
    if rw.splash_radius < K_AOE_MIN_RADIUS_LEPTONS or rw.warhead_id <= 0:
        return base_score, 0.0, base_score

    center_e = ctx.enemies[center_idx]
    cx, cy = center_e.x, center_e.y
    c_air = center_e.is_in_air
    wh_id = rw.warhead_id
    inv_r = 1.0 / float(rw.splash_radius)
    falloff_span = 1.0 - rw.percent_at_max
    rof_scale = 30.0 / rw.eff_rof
    turn_factor = compute_turn_factor(ctx.flags, f, rw, center_e, special=False)

    splash_gain = 0.0
    for j_idx in ctx.enemy_grid.iter_range(cx, cy, rw.splash_radius):
        if j_idx == center_idx:
            continue
        j = ctx.enemies[j_idx]
        if j.is_in_air != c_air or (j.is_hostage and j.tier >= 2):
            continue
        dx = j.x - cx
        dy = j.y - cy
        d2 = dx * dx + dy * dy
        if d2 > rw.splash_radius_sq:
            continue
        cv = ctx.verses.query(wh_id, j.armor_idx)
        if not cv.valid or cv.verses <= 0.001:
            continue
        dist = math.sqrt(d2)
        falloff = 1.0 - falloff_span * (dist * inv_r)
        splash_dmg = rw.base_volley_dmg * cv.verses * falloff
        if splash_dmg <= 1.0:
            continue
        splash_dps = splash_dmg * rof_scale
        if not j.already_lethal:
            alloc_hp = j.alloc_hp if j.alloc_hp > 1.0 else 1.0
            denom = alloc_hp if alloc_hp > splash_dmg else splash_dmg
            term = (splash_dps * j.target_value) / denom
            if j.tier >= 1 and splash_dmg > alloc_hp:
                eff_ratio = alloc_hp / splash_dmg
                if j.target_value >= K_HIGH_VALUE_TARGET_THRESHOLD:
                    term *= (0.72 + 0.28 * eff_ratio)
                else:
                    term *= fast_overkill_penalty(eff_ratio)
            if rw.has_radiation:
                term *= 1.15
            splash_gain += term
        else:
            real_hp = j.real_raw_hp if j.real_raw_hp > 1.0 else 1.0
            denom = real_hp if real_hp > splash_dmg else splash_dmg
            splash_gain += 0.08 * (splash_dps * j.target_value) / denom

    ff_loss = 0.0
    if (rw.affects_allies or rw.rad_level > 0) and ctx.allies:
        rad_wh = ctx.range_params.rad_site_warhead_id if rw.rad_level > 0 else 0
        rad_factor = ctx.range_params.rad_level_factor
        for a_idx in ctx.ally_grid.iter_range(cx, cy, rw.splash_radius):
            a = ctx.allies[a_idx]
            if a.is_in_air != c_air:
                continue
            dx = a.x - cx
            dy = a.y - cy
            d2 = dx * dx + dy * dy
            if d2 > rw.splash_radius_sq:
                continue
            dist = math.sqrt(d2)
            falloff = 1.0 - falloff_span * (dist * inv_r)
            skip_self = (a.uid == f.uid and not f.damage_self)
            ff_dmg = 0.0
            if rw.affects_allies and not skip_self:
                cv = ctx.verses.query(wh_id, a.armor_idx)
                if cv.valid and cv.verses > 0.001:
                    ff_dmg += rw.base_volley_dmg * cv.verses * falloff
            if rad_wh > 0 and not a.is_in_air:
                rcv = ctx.verses.query(rad_wh, a.armor_idx)
                if rcv.valid and rcv.verses > 0.001:
                    ff_dmg += float(rw.rad_level) * rad_factor * rcv.verses * 3.5 * falloff
            if ff_dmg <= 1.0:
                continue
            ff_dps = ff_dmg * rof_scale
            ref_hp = a.real_raw_hp if a.real_raw_hp > a.max_raw_hp * 0.50 else a.max_raw_hp * 0.50
            denom = ref_hp if ref_hp > ff_dmg else ff_dmg
            ff_loss += p.ff_penalty_scale * (ff_dps * a.target_value) / denom

    gross_gain = base_score + splash_gain * turn_factor
    return base_score + (splash_gain - ff_loss) * turn_factor, ff_loss * turn_factor, gross_gain


def _aoe_should_veto(p: TuningParams, e: EnemySnap, total: float, ff_loss: float, gross_gain: float) -> bool:
    if e.target_value < K_HIGH_VALUE_TARGET_THRESHOLD:
        return total < K_AOE_SEVERE_FF_CEASE_THRESHOLD
    if p.ff_high_val_cease_ratio > 0.0 and ff_loss > gross_gain * p.ff_high_val_cease_ratio:
        return True
    return False


def tuned_deduct_aoe_splash(ctx: SolverContext, p: TuningParams, rw: ResolvedWeapon, center_idx: int) -> None:
    if rw.splash_radius < K_AOE_MIN_RADIUS_LEPTONS or rw.warhead_id <= 0:
        return
    center_e = ctx.enemies[center_idx]
    cx, cy = center_e.x, center_e.y
    c_air = center_e.is_in_air
    wh_id = rw.warhead_id
    inv_r = 1.0 / float(rw.splash_radius)
    falloff_span = 1.0 - rw.percent_at_max
    for j_idx in ctx.enemy_grid.iter_range(cx, cy, rw.splash_radius):
        if j_idx == center_idx:
            continue
        j = ctx.enemies[j_idx]
        if j.is_in_air != c_air or j.already_lethal:
            continue
        dx = j.x - cx
        dy = j.y - cy
        d2 = dx * dx + dy * dy
        if d2 > rw.splash_radius_sq:
            continue
        cv = ctx.verses.query(wh_id, j.armor_idx)
        if not cv.valid or cv.verses <= 0.001:
            continue
        dist = math.sqrt(d2)
        falloff = 1.0 - falloff_span * (dist * inv_r)
        splash_dmg = rw.base_volley_dmg * cv.verses * falloff * (0.50 if rw.is_inaccurate else 1.0)
        if splash_dmg > 1.0:
            deduct_enemy_alloc_hp(ctx.flags, j, splash_dmg * p.aoe_splash_deduct_factor)


def _tuned_should_keep_current(
    ctx: SolverContext,
    p: TuningParams,
    f: FriendSnap,
    res: TargetChoiceResult,
    top_cand: TargetCand,
    in_auto_cooldown: bool,
    cur_has_aoe_ff: bool,
) -> bool:
    cur_idx = f.cur_enemy_idx
    if res.cur_target_invalid or cur_idx < 0 or top_cand.enemy_idx == cur_idx:
        return False
    cur_e = ctx.enemies[cur_idx]
    best_e = ctx.enemies[top_cand.enemy_idx]

    urgent_switch = (
        (best_e.tier == 0 and cur_e.tier > 0)
        or (cur_e.is_hostage and cur_e.tier >= 2 and not best_e.is_hostage)
        or (
            (f.weapons[res.cur_wpn_idx].is_aoe or f.weapons[top_cand.weapon_idx].is_aoe)
            and res.cur_score <= 0.0
            and top_cand.score > 0.0
        )
    )
    if urgent_switch:
        return False

    hyst = p.turret_hyst_tier1 if f.has_turret else p.turretless_hyst_tier1
    if in_auto_cooldown:
        if f.has_turret and p.turret_soft_cooldown_hyst > 0.0:
            hyst = max(hyst, p.turret_soft_cooldown_hyst)
        else:
            return True

    if best_e.tier >= 2 and cur_e.tier < 2:
        hyst = max(hyst, K_HYSTERESIS_TIER2)
    elif cur_e.tier >= 2 and best_e.tier < 2:
        hyst = min(hyst, 1.10)
    elif cur_e.tier >= 2 and best_e.tier >= 2 and cur_e.is_building and not cur_e.is_armed:
        hyst = max(hyst, 1.60)
    if not f.is_ready_soon and not cur_has_aoe_ff and not cur_e.is_hostage and best_e.tier >= 1:
        cool_h = p.turret_cooling_hyst if f.has_turret else 1.60
        hyst = max(hyst, cool_h)
    if f.rearm_left == 0 and not f.has_turret:
        hyst += 0.15
    if ((f.is_turretless_slow_turn and f.rearm_left <= 18) or f.is_infantry_firing) and res.cur_score > 0.0:
        hyst = max(hyst, K_SLOW_TURN_PRE_FIRE_HYSTERESIS)

    required = (
        res.cur_score * hyst
        if res.cur_score > 0.0
        else (res.cur_score + abs(res.cur_score) * (hyst - 1.0) + 0.15)
    )
    return top_cand.score < required


def tuned_select_best_target(
    ctx: SolverContext, p: TuningParams, f: FriendSnap, in_auto_cooldown: bool
) -> TargetChoiceResult:
    res = TargetChoiceResult()
    cur_idx = f.cur_enemy_idx
    cur_has_aoe_ff = False

    if cur_idx >= 0 and not f.cur_target_los_blocked:
        cur_e = ctx.enemies[cur_idx]
        if cur_e.already_lethal:
            is_unarmed_bld = cur_e.is_building and not cur_e.is_armed
            hold_cooling = (
                not f.is_ready_soon
                and not cur_e.is_hostage
                and cur_e.est_raw_hp > 0.0
                and ((cur_e.pending_control_mask & ControlBits.MIND_CONTROL) == 0)
                and (in_auto_cooldown or is_unarmed_bld)
            )
            if hold_cooling:
                ok, s, dmg, wi = tuned_score_base(ctx, p, f, cur_e, True)
                if ok:
                    res.cur_score = s
                    res.cur_shot_dmg = dmg
                    res.cur_wpn_idx = wi
                    res.cur_target_invalid = False
                    if f.weapons[wi].is_aoe:
                        total, cur_ff, gross = tuned_evaluate_aoe(ctx, p, f, f.weapons[wi], cur_idx, s)
                        res.cur_score = total
                        cur_has_aoe_ff = cur_ff > 0.0
                        if _aoe_should_veto(p, cur_e, total, cur_ff, gross):
                            res.cur_target_invalid = True
                            res.must_clear_current = True
            else:
                res.cur_target_invalid = True
                if f.has_aoe_weapon:
                    ok, fb_s, _, fb_wi = tuned_score_base(ctx, p, f, cur_e, True)
                    if ok and f.weapons[fb_wi].is_aoe:
                        total, cur_ff, gross = tuned_evaluate_aoe(ctx, p, f, f.weapons[fb_wi], cur_idx, fb_s)
                        if _aoe_should_veto(p, cur_e, total, cur_ff, gross):
                            res.must_clear_current = True
        else:
            ok, s, dmg, wi = tuned_score_base(ctx, p, f, cur_e, False)
            if not ok:
                res.cur_target_invalid = True
            else:
                res.cur_score = s
                res.cur_shot_dmg = dmg
                res.cur_wpn_idx = wi
                res.cur_target_invalid = False
                if f.weapons[wi].is_aoe:
                    total, cur_ff, gross = tuned_evaluate_aoe(ctx, p, f, f.weapons[wi], cur_idx, s)
                    res.cur_score = total
                    cur_has_aoe_ff = cur_ff > 0.0
                    if _aoe_should_veto(p, cur_e, total, cur_ff, gross):
                        res.cur_target_invalid = True
                        res.must_clear_current = True
    else:
        res.cur_target_invalid = True

    needs_fb = f.needs_obstacle_fallback
    aoe_active = f.has_aoe_weapon
    fb_k = p.fallback_top_k

    if not aoe_active and not needs_fb:
        best_idx = -1
        best_score = -1.0
        best_dmg = 0.0
        best_wi = 0
        fb_idx = -1
        fb_score = -1.0
        fb_dmg = 0.0
        fb_wi = 0
        for e_idx in ctx.enemy_grid.iter_range(f.x, f.y, f.max_query_radius):
            if f.is_enemy_los_memo_blocked(e_idx):
                res.los_memo_skips += 1
                continue
            e = ctx.enemies[e_idx]
            if e.already_lethal:
                ok, fs, fdmg, fwi = tuned_score_base(ctx, p, f, e, True)
                if ok and fs > fb_score:
                    fb_score, fb_dmg, fb_wi, fb_idx = fs, fdmg, fwi, e_idx
                continue
            ok, s, dmg, wi = tuned_score_base(ctx, p, f, e, False)
            if ok and s > best_score:
                best_score, best_dmg, best_wi, best_idx = s, dmg, wi, e_idx
        if fb_idx >= 0 and (best_idx < 0 or _should_prefer_alive_armed_fallback_over_tier2(ctx, best_idx, fb_idx)):
            best_idx, best_score, best_dmg, best_wi = fb_idx, fb_score, fb_dmg, fb_wi
        if best_idx >= 0:
            res.cands.append(TargetCand(best_idx, best_wi, best_score, best_dmg))

    elif not aoe_active:
        norm_top: List[TargetCand] = []
        fall_top: List[TargetCand] = []
        for e_idx in ctx.enemy_grid.iter_range(f.x, f.y, f.max_query_radius):
            if f.cur_target_los_blocked and e_idx == cur_idx:
                continue
            if f.is_enemy_los_memo_blocked(e_idx):
                res.los_memo_skips += 1
                continue
            e = ctx.enemies[e_idx]
            if e.already_lethal:
                ok, fs, fdmg, fwi = tuned_score_base(ctx, p, f, e, True)
                if ok:
                    _insert_top_k(fall_top, fb_k, TargetCand(e_idx, fwi, fs, fdmg))
                continue
            ok, s, dmg, wi = tuned_score_base(ctx, p, f, e, False)
            if ok:
                _insert_top_k(norm_top, fb_k, TargetCand(e_idx, wi, s, dmg))

        prefer_fall = (not norm_top) or (
            bool(fall_top) and _should_prefer_alive_armed_fallback_over_tier2(ctx, norm_top[0].enemy_idx, fall_top[0].enemy_idx)
        )
        if prefer_fall:
            for c in fall_top:
                if len(res.cands) < fb_k:
                    res.cands.append(c)
            for c in norm_top:
                if len(res.cands) < fb_k:
                    res.cands.append(c)
        else:
            res.cands.extend(norm_top)
    else:
        norm_top = []
        fall_top = []
        aoe_k = max(K_AOE_TOP_K, fb_k)
        for e_idx in ctx.enemy_grid.iter_range(f.x, f.y, f.max_query_radius):
            if f.cur_target_los_blocked and e_idx == cur_idx:
                continue
            if f.is_enemy_los_memo_blocked(e_idx):
                res.los_memo_skips += 1
                continue
            e = ctx.enemies[e_idx]
            if e.already_lethal:
                ok, fs, fdmg, fwi = tuned_score_base(ctx, p, f, e, True)
                if ok:
                    _insert_top_k(fall_top, aoe_k, TargetCand(e_idx, fwi, fs, fdmg))
                continue
            ok, s, dmg, wi = tuned_score_base(ctx, p, f, e, False)
            if ok:
                _insert_top_k(norm_top, aoe_k, TargetCand(e_idx, wi, s, dmg))

        keep_max = fb_k if needs_fb else 1

        def fill_from_aoe(arr: List[TargetCand]) -> None:
            any_aoe = any(f.weapons[c.weapon_idx].is_aoe for c in arr)
            if not any_aoe:
                for c in arr[:keep_max]:
                    res.cands.append(c)
                return
            for c in arr:
                rw = f.weapons[c.weapon_idx]
                if rw.is_aoe:
                    total, ff_l, gross = tuned_evaluate_aoe(ctx, p, f, rw, c.enemy_idx, c.score)
                    if _aoe_should_veto(p, ctx.enemies[c.enemy_idx], total, ff_l, gross):
                        continue
                else:
                    total = c.score
                _insert_top_k(res.cands, keep_max, TargetCand(c.enemy_idx, c.weapon_idx, total, c.shot_dmg))

        prefer_fall = (not norm_top) or (
            bool(fall_top) and _should_prefer_alive_armed_fallback_over_tier2(ctx, norm_top[0].enemy_idx, fall_top[0].enemy_idx)
        )
        if prefer_fall:
            if fall_top:
                fill_from_aoe(fall_top)
            if not res.cands and norm_top:
                fill_from_aoe(norm_top)
        else:
            if norm_top:
                fill_from_aoe(norm_top)
            if not res.cands and fall_top:
                fill_from_aoe(fall_top)

    if not res.cands:
        return res

    if _tuned_should_keep_current(ctx, p, f, res, res.cands[0], in_auto_cooldown, cur_has_aoe_ff):
        res.cands = [TargetCand(cur_idx, res.cur_wpn_idx, res.cur_score, res.cur_shot_dmg)]
    return res


def tuned_run_solve_and_dispatch(
    ctx: SolverContext,
    p: TuningParams,
    current_frame: int,
    max_orders_per_frame: int,
    ops,
) -> SolveCycleTelemetry:
    tel = SolveCycleTelemetry()
    los_checks_this_cycle = 0
    lazy_los_checks = 0
    stagger_mod = max(1, p.lazy_los_stagger_mod)
    stagger_bucket = ((current_frame >> 2) % stagger_mod)

    for oi in ctx.friend_order:
        f = ctx.friends[oi]
        cur_idx = f.cur_enemy_idx
        is_direct = (f.active_channel == ChannelBits.DIRECT)

        if f.hard_locked:
            if cur_idx >= 0 and is_direct:
                ok, s, dmg, wi = tuned_score_base(ctx, p, f, ctx.enemies[cur_idx], False)
                if ok:
                    deduct_enemy_alloc_hp(ctx.flags, ctx.enemies[cur_idx], dmg)
                    if f.weapons[wi].is_aoe:
                        tuned_deduct_aoe_splash(ctx, p, f.weapons[wi], cur_idx)
            continue

        if (
            cur_idx >= 0
            and f.needs_obstacle_fallback
            and f.rearm_left == 0
            and not f.is_moving
            and not f.cur_target_los_blocked
            and lazy_los_checks < p.max_lazy_los_checks
            and los_checks_this_cycle < K_MAX_LOS_CHECKS_PER_CYCLE
            and ((f.uid & 0xFF) % stagger_mod) == stagger_bucket
        ):
            cur_e = ctx.enemies[cur_idx]
            if len(f.weapons) > 1:
                pred_wi, _ = predict_dual_weapon_index(ctx.verses, f, cur_e)
                cur_needs_los = (pred_wi >= 0) and f.weapons[pred_wi].subject_to_obstacles
            else:
                cur_needs_los = bool(f.weapons) and f.weapons[0].subject_to_obstacles
            if cur_needs_los and tel.try_probe():
                cur_wpn = ops.select_weapon(f, cur_e)
                lazy_los_checks += 1
                if cur_wpn >= 0 and tel.try_probe():
                    cur_fe = ops.get_fire_error(f, cur_e, cur_wpn)
                    if not needs_range_recheck(cur_fe):
                        los_checks_this_cycle += 1
                        tel.los_checks += 1
                    if is_fire_error_hard_blocked(cur_fe):
                        f.cur_target_los_blocked = True
                        tel.los_blocked += 1
                        ctx.record_los_blocked(f.uid, f.x, f.y, cur_e.uid, cur_e.x, cur_e.y, current_frame)

        in_cooldown = ctx.cooldowns.is_in_cooldown(f.uid, current_frame)
        choice = (
            tuned_select_best_target(ctx, p, f, in_cooldown)
            if is_direct
            else select_best_target_for_special_channel(ctx, f, in_cooldown)
        )
        tel.los_memo_skips += choice.los_memo_skips

        if not choice.cands:
            if f.cur_target_invuln or choice.must_clear_current or f.cur_target_los_blocked:
                ops.cease_fire(f)
                tel.cease_fires += 1
            elif not choice.cur_target_invalid and cur_idx >= 0:
                if is_direct and choice.cur_shot_dmg > 0.0:
                    deduct_enemy_alloc_hp(ctx.flags, ctx.enemies[cur_idx], choice.cur_shot_dmg)
                    if f.weapons[choice.cur_wpn_idx].is_aoe:
                        tuned_deduct_aoe_splash(ctx, p, f.weapons[choice.cur_wpn_idx], cur_idx)
                elif not is_direct:
                    commit_special_channel_target(ctx, f, cur_idx, choice.cur_wpn_idx)
            continue

        committed_idx = -1
        committed_dmg = 0.0
        committed_wi = 0

        if choice.cands[0].enemy_idx == cur_idx and not f.cur_target_los_blocked and not choice.must_clear_current:
            committed_idx = cur_idx
            committed_dmg = choice.cands[0].shot_dmg
            committed_wi = choice.cands[0].weapon_idx
        else:
            dispatched = False
            unit_heavy_los_used = 0
            if tel.retargets < max_orders_per_frame:
                for cand in choice.cands:
                    if cand.enemy_idx == cur_idx and not f.cur_target_los_blocked and not choice.must_clear_current:
                        committed_idx = cur_idx
                        committed_dmg = cand.shot_dmg
                        committed_wi = cand.weapon_idx
                        dispatched = True
                        break

                    pred_heavy_los = f.weapons[cand.weapon_idx].subject_to_obstacles
                    if pred_heavy_los:
                        if los_checks_this_cycle >= K_MAX_LOS_CHECKS_PER_CYCLE or (
                            los_checks_this_cycle >= (K_MAX_LOS_CHECKS_PER_CYCLE // 2) and unit_heavy_los_used >= 1
                        ):
                            tel.budget_hit = True
                            continue

                    cand_e = ctx.enemies[cand.enemy_idx]
                    if not is_direct:
                        if not tel.try_probe():
                            break
                        if not ops.verify_special_gate(f, cand_e):
                            continue

                    if not tel.try_probe():
                        break
                    native_slot = ops.select_weapon(f, cand_e)
                    actual_wi = resolve_native_weapon_index(f, native_slot)
                    if native_slot < 0 or actual_wi < 0:
                        continue

                    eff_shot_dmg = cand.shot_dmg
                    if actual_wi != cand.weapon_idx:
                        if is_direct:
                            re_ok, base_s, eff_shot_dmg = tuned_score_internal(
                                ctx, p, f, cand_e, actual_wi, None, cand_e.already_lethal
                            )
                            if not re_ok:
                                continue
                            rw = f.weapons[actual_wi]
                            if rw.is_aoe:
                                re_score, ff_l, gross = tuned_evaluate_aoe(ctx, p, f, rw, cand.enemy_idx, base_s)
                                if _aoe_should_veto(p, cand_e, re_score, ff_l, gross):
                                    continue
                            else:
                                re_score = base_s
                        else:
                            if f.active_channel == ChannelBits.MIND_CONTROL:
                                re_ok, re_score = score_mind_control_for_weapon(ctx, f, cand_e, actual_wi)
                            elif f.active_channel == ChannelBits.CONTROL:
                                re_ok, re_score = score_control_channel_for_weapon(ctx, f, cand_e, actual_wi, None)
                            elif f.active_channel == ChannelBits.TEMPORAL:
                                re_ok, re_score = score_temporal_channel_for_weapon(ctx, f, cand_e, actual_wi)
                            else:
                                re_ok, re_score = False, -1.0
                            if not re_ok:
                                continue
                        if not choice.cur_target_invalid and cur_idx >= 0 and re_score < choice.cur_score:
                            continue

                    actual_heavy_los = f.weapons[actual_wi].subject_to_obstacles
                    if actual_heavy_los:
                        if los_checks_this_cycle >= K_MAX_LOS_CHECKS_PER_CYCLE or (
                            los_checks_this_cycle >= (K_MAX_LOS_CHECKS_PER_CYCLE // 2) and unit_heavy_los_used >= 1
                        ):
                            tel.budget_hit = True
                            continue

                    if not tel.try_probe():
                        break
                    fe = ops.get_fire_error(f, cand_e, native_slot)
                    rearm_short = needs_range_recheck(fe)
                    if actual_heavy_los and not rearm_short:
                        los_checks_this_cycle += 1
                        tel.los_checks += 1
                        unit_heavy_los_used += 1

                    if actual_heavy_los and rearm_short:
                        if f.uses_passenger_weapon:
                            continue
                        if not tel.try_probe():
                            break
                        in_range_los = ops.is_close_enough(f, cand_e, native_slot)
                        los_checks_this_cycle += 1
                        tel.los_checks += 1
                        unit_heavy_los_used += 1
                        if not in_range_los:
                            fe = FireError.RANGE

                    if is_fire_error_acceptable(fe, f.is_moving):
                        if ops.assign_target(f, cand_e, cand.enemy_idx, actual_wi):
                            cd_frames = p.turret_cooldown_frames if f.has_turret else K_AUTO_RETARGET_COOLDOWN_FRAMES
                            if cd_frames > 0:
                                ctx.cooldowns._until[f.uid] = current_frame + cd_frames
                            tel.retargets += 1
                            if not is_direct:
                                tel.special_orders += 1
                            committed_idx = cand.enemy_idx
                            committed_dmg = eff_shot_dmg
                            committed_wi = actual_wi
                            dispatched = True
                            break
                    elif actual_heavy_los and is_fire_error_hard_blocked(fe):
                        tel.los_blocked += 1
                        ctx.record_los_blocked(f.uid, f.x, f.y, cand_e.uid, cand_e.x, cand_e.y, current_frame)

            if not dispatched:
                if f.cur_target_invuln or f.cur_target_los_blocked or choice.must_clear_current:
                    ops.cease_fire(f)
                    tel.cease_fires += 1
                elif not choice.cur_target_invalid and cur_idx >= 0:
                    committed_idx = cur_idx
                    committed_dmg = choice.cur_shot_dmg
                    committed_wi = choice.cur_wpn_idx

        if committed_idx >= 0:
            if is_direct:
                if committed_dmg > 0.0:
                    deduct_enemy_alloc_hp(ctx.flags, ctx.enemies[committed_idx], committed_dmg)
                    if f.weapons[committed_wi].is_aoe:
                        tuned_deduct_aoe_splash(ctx, p, f.weapons[committed_wi], committed_idx)
            else:
                commit_special_channel_target(ctx, f, committed_idx, committed_wi)

    return tel


# ============================================================================
# Dual-Team Arena Runner (supports Tuned vs Vanilla AND Tuned vs Full_V2 H2H!)
# ============================================================================

class _DualOps:
    __slots__ = ("w", "ctx", "enemy_to_unit")

    def __init__(self, w: ArenaWorld, ctx: SolverContext, enemy_to_unit: List[int]) -> None:
        self.w = w
        self.ctx = ctx
        self.enemy_to_unit = enemy_to_unit

    def select_weapon(self, f: FriendSnap, e: EnemySnap) -> int:
        return self.w.pick_weapon(self.w.units[f.uid - 1000], self.w.units[e.uid - 1000])

    def get_fire_error(self, f: FriendSnap, e: EnemySnap, native_slot: int) -> int:
        su = self.w.units[f.uid - 1000]
        eu = self.w.units[e.uid - 1000]
        sa = ARCHETYPES[su.kind]
        if native_slot < 0 or native_slot >= len(sa.weapons):
            return FireError.ILLEGAL
        wp = sa.weapons[native_slot]
        d = _dist2d(su.x, su.y, eu.x, eu.y)
        elev_diff = (su.cell_level - eu.cell_level) if su.cell_level > eu.cell_level else 0
        elev_bonus = 0
        if 0 < elev_diff < K_ELEV_LUT_SIZE:
            elev_bonus = (
                self.ctx.range_params.elev_bonus_arcing[elev_diff]
                if wp.is_arcing
                else self.ctx.range_params.elev_bonus_direct[elev_diff]
            )
        if d > float(wp.range_leptons + elev_bonus) or d < float(wp.min_range):
            return FireError.RANGE
        if wp.subject_to_obstacles and _segment_hits_cliff(self.w.cliff, su.x, su.y, eu.x, eu.y):
            return FireError.RANGE
        if su.rearm > 0:
            return FireError.REARM
        return FireError.OK

    def is_close_enough(self, f: FriendSnap, e: EnemySnap, native_slot: int) -> bool:
        su = self.w.units[f.uid - 1000]
        eu = self.w.units[e.uid - 1000]
        sa = ARCHETYPES[su.kind]
        if native_slot < 0 or native_slot >= len(sa.weapons):
            return False
        wp = sa.weapons[native_slot]
        d = _dist2d(su.x, su.y, eu.x, eu.y)
        elev_diff = (su.cell_level - eu.cell_level) if su.cell_level > eu.cell_level else 0
        elev_bonus = 0
        if 0 < elev_diff < K_ELEV_LUT_SIZE:
            elev_bonus = (
                self.ctx.range_params.elev_bonus_arcing[elev_diff]
                if wp.is_arcing
                else self.ctx.range_params.elev_bonus_direct[elev_diff]
            )
        if d > float(wp.range_leptons + elev_bonus) or d < float(wp.min_range):
            return False
        if wp.subject_to_obstacles and _segment_hits_cliff(self.w.cliff, su.x, su.y, eu.x, eu.y):
            return False
        return True

    def verify_special_gate(self, f: FriendSnap, e: EnemySnap) -> bool:
        eu = self.w.units[e.uid - 1000]
        ea = ARCHETYPES[eu.kind]
        if f.active_channel == ChannelBits.MIND_CONTROL:
            return ea.is_mind_controllable and eu.master_unit_idx < 0
        if f.active_channel == ChannelBits.TEMPORAL:
            return ea.is_warpable
        return True

    def assign_target(self, f: FriendSnap, _e: EnemySnap, enemy_idx: int, wi: int) -> bool:
        u = self.w.units[f.uid - 1000]
        u.target_idx = self.enemy_to_unit[enemy_idx]
        u.target_wpn_idx = wi
        return True

    def cease_fire(self, f: FriendSnap) -> None:
        self.w.units[f.uid - 1000].target_idx = -1


def run_tuned_solver_for_team(
    w: ArenaWorld, ctx: SolverContext, p: TuningParams, team: int, frame: int, record_telemetry: bool
) -> None:
    ctx.clear_tick()
    n_units = len(w.units)
    unit_to_enemy = [-1] * n_units
    enemy_to_unit: List[int] = []

    for i, u in enumerate(w.units):
        if not u.alive:
            continue
        a = ARCHETYPES[u.kind]
        ix, iy, iz = int(u.x), int(u.y), u.cell_level * K_LEVEL_LEPTON_HEIGHT
        if u.team == team:
            al = AllySnap()
            al.uid = u.uid
            al.x, al.y, al.z = ix, iy, iz
            al.armor_idx = a.armor_idx
            al.max_raw_hp = u.max_hp * u.armor_mult
            al.real_raw_hp = u.hp * u.armor_mult
            al.target_value = a.cost * p.cost_weight + a.static_threat_dps * p.threat_weight
            al.is_armed_player_unit = a.static_threat_dps > 0.0
            a_idx = len(ctx.allies)
            ctx.allies.append(al)
            ctx.ally_grid.insert(a_idx, ix, iy)
        else:
            e = EnemySnap()
            e.uid = u.uid
            e.x, e.y, e.z = ix, iy, iz
            e.armor_idx = a.armor_idx
            e.cell_level = u.cell_level
            e.effective_armor_mult = u.armor_mult
            e.real_raw_hp = max(1.0, u.hp * u.armor_mult)
            e.est_raw_hp = e.real_raw_hp
            e.health_ratio = min(1.0, max(0.0, u.hp / u.max_hp))
            e.base_cost = a.cost
            e.live_threat = a.static_threat_dps
            e.is_building = a.is_building
            e.is_armed = a.static_threat_dps > 0.0
            e.is_suicide = a.is_suicide
            e.is_hostage = (u.original_team == team and u.master_unit_idx >= 0)
            e.is_mind_controllable = a.is_mind_controllable and (u.master_unit_idx < 0)
            e.is_warpable = a.is_warpable
            e.is_being_warped = u.being_warped
            e.warp_remaining = max(1, u.warp_remaining)
            if u.armor_debuff_frames > 0:
                e.control_status_mask |= ControlBits.ARMOR_SHRED
            if u.speed_debuff_frames > 0:
                e.control_status_mask |= ControlBits.SPEED_DOWN
            e_idx = len(ctx.enemies)
            unit_to_enemy[i] = e_idx
            enemy_to_unit.append(i)
            ctx.enemies.append(e)
            ctx.enemy_grid.insert(e_idx, ix, iy)

    if not ctx.enemies:
        return

    for ei, ui in enumerate(enemy_to_unit):
        m_idx = w.units[ui].master_unit_idx
        if 0 <= m_idx < n_units:
            ctx.enemies[ei].master_idx = unit_to_enemy[m_idx]

    for b in w.bullets:
        if 0 <= b.target_idx < n_units:
            e_idx = unit_to_enemy[b.target_idx]
            if e_idx >= 0:
                cv = w.verses.query(b.warhead_id, ctx.enemies[e_idx].armor_idx)
                if cv.valid and cv.verses > 0.0:
                    ctx.enemies[e_idx].incoming_raw_dmg += b.damage * cv.verses

    tuned_enemy_semantic_preprocess(ctx, p)

    for i, u in enumerate(w.units):
        if not u.alive or u.team != team:
            continue
        a = ARCHETYPES[u.kind]
        if a.is_suicide or not a.weapons:
            continue
        f = FriendSnap()
        f.uid = u.uid
        f.x, f.y, f.z = int(u.x), int(u.y), u.cell_level * K_LEVEL_LEPTON_HEIGHT
        f.facing_raw = u.facing_raw
        f.cell_level = u.cell_level
        f.rearm_left = u.rearm
        f.is_ready_soon = u.rearm <= p.ready_soon_threshold
        f.cur_enemy_idx = unit_to_enemy[u.target_idx] if (0 <= u.target_idx < n_units) else -1
        f.has_current_target = u.target_idx >= 0
        f.active_channel = a.channel
        f.has_turret = a.has_turret
        f.is_turretless_slow_turn = a.is_turretless_slow_turn
        f.damage_self = a.damage_self
        f.cur_control_nodes = u.controlled_count
        f.max_control_nodes = a.max_control_nodes
        f.self_health_ratio = min(1.0, max(0.0, u.hp / u.max_hp))
        f.infinite_mind_control = a.infinite_mind_control
        for wi, wp in enumerate(a.weapons):
            rw = build_resolved_weapon(wp, wi)
            f.weapons.append(rw)
            if rw.eff_max_range > f.max_query_radius:
                f.max_query_radius = rw.eff_max_range
            if rw.base_volley_dmg > f.peak_shot_dmg:
                f.peak_shot_dmg = rw.base_volley_dmg
            if rw.is_aoe:
                f.has_aoe_weapon = True
            if rw.subject_to_obstacles:
                f.needs_obstacle_fallback = True
            f.profile_control_mask |= rw.control_mask

        f.los_blocked_enemy_idx = ctx.resolve_los_blocked_for_shooter(f.uid, f.x, f.y, frame)
        if f.cur_enemy_idx >= 0 and f.is_enemy_los_memo_blocked(f.cur_enemy_idx):
            f.cur_target_los_blocked = True

        f_idx = len(ctx.friends)
        ctx.friends.append(f)
        ctx.friend_order.append(f_idx)

    tuned_sort_friend_shooters(ctx, p)
    ops = _DualOps(w, ctx, enemy_to_unit)
    tel = tuned_run_solve_and_dispatch(ctx, p, frame, 64, ops)
    if record_telemetry:
        w.own_retargets += tel.retargets
        w.own_cease_fires += tel.cease_fires
        w.own_los_checks += tel.los_checks
        w.own_los_blocked += tel.los_blocked
        w.own_los_memo_skips += tel.los_memo_skips


@dataclass
class MatchSummary:
    scenario: str
    own_won: bool
    draw: bool
    net_econ: float
    overkill_pct: float
    ff_dmg: float
    retargets: int
    hostages_killed: int
    duration_frames: int


def run_match(
    spec: ScenarioSpec,
    own_params: TuningParams,
    opp_params: Optional[TuningParams],   # None => VanillaNearest; TuningParams => Head-to-Head!
    seed: int,
    controlled_team: int = 0,
) -> MatchSummary:
    verses = init_default_mo_verses_table()
    own_team = 1 if controlled_team == 1 else 0
    opp_team = 1 - own_team

    w = ArenaWorld(verses, FULL_V2_FLAGS, seed, own_team, enable_turn_physics=spec.enable_turn_physics)
    setup_scenario(w, spec.idx)

    own_ctx = SolverContext(verses, FULL_V2_FLAGS)
    opp_ctx = SolverContext(verses, FULL_V2_FLAGS) if opp_params is not None else None

    units = w.units
    n_units = len(units)
    final_frame = K_MAX_FRAMES

    for frame in range(K_MAX_FRAMES):
        own_alive = 0
        opp_alive = 0
        own_armed = 0
        opp_armed = 0
        for u in units:
            if not u.alive:
                continue
            armed = len(ARCHETYPES[u.kind].weapons) > 0
            if u.team == own_team:
                own_alive += 1
                if armed:
                    own_armed += 1
            else:
                opp_alive += 1
                if armed:
                    opp_armed += 1
            if u.rearm > 0:
                u.rearm -= 1
            if u.armor_debuff_frames > 0:
                u.armor_debuff_frames -= 1
                if u.armor_debuff_frames == 0:
                    u.armor_mult = 1.0
            if u.speed_debuff_frames > 0:
                u.speed_debuff_frames -= 1
                if u.speed_debuff_frames == 0:
                    u.speed_mult = 1.0
            u.being_warped = False

        if own_alive == 0 or opp_alive == 0 or (own_armed == 0 and opp_armed == 0):
            final_frame = frame
            break

        if w.bullets:
            next_bullets: List[SimBullet] = []
            for b in w.bullets:
                b.frames_left -= 1
                if b.frames_left <= 0:
                    if 0 <= b.target_idx < n_units:
                        w.detonate_payload(
                            b.team, b.shooter_idx, b.target_idx, b.warhead_id,
                            b.damage, b.splash_radius, b.percent_at_max, b.affects_allies,
                        )
                else:
                    next_bullets.append(b)
            w.bullets = next_bullets

        if (frame % K_SOLVE_INTERVAL) == 0:
            for u in units:
                if u.alive and u.target_idx >= 0:
                    if not units[u.target_idx].alive or units[u.target_idx].team == u.team:
                        u.target_idx = -1
            # Fair alternating execution order in H2H to eliminate any order bias
            if opp_params is None:
                run_tuned_solver_for_team(w, own_ctx, own_params, own_team, frame, True)
                run_vanilla_nearest_ai(w, opp_team)
            else:
                if ((frame // K_SOLVE_INTERVAL) % 2) == 0:
                    run_tuned_solver_for_team(w, own_ctx, own_params, own_team, frame, True)
                    run_tuned_solver_for_team(w, opp_ctx, opp_params, opp_team, frame, False)
                else:
                    run_tuned_solver_for_team(w, opp_ctx, opp_params, opp_team, frame, False)
                    run_tuned_solver_for_team(w, own_ctx, own_params, own_team, frame, True)

        for i, u in enumerate(units):
            if not u.alive:
                continue
            ua = ARCHETYPES[u.kind]
            if not ua.weapons:
                continue
            move_goal = u.target_idx
            if move_goal < 0 or not units[move_goal].alive or units[move_goal].team == u.team:
                u.target_idx = -1
                best_d = 1e18
                for j, e in enumerate(units):
                    if e.alive and e.team != u.team:
                        d = _dist2d(u.x, u.y, e.x, e.y)
                        if d < best_d:
                            best_d = d
                            move_goal = j
            if move_goal < 0:
                continue

            goal = units[move_goal]
            wi = u.target_wpn_idx if u.target_idx >= 0 else w.pick_weapon(u, goal)
            if wi < 0 or wi >= len(ua.weapons):
                continue
            wp = ua.weapons[wi]
            dist = _dist2d(u.x, u.y, goal.x, goal.y)
            elev_diff = (u.cell_level - goal.cell_level) if u.cell_level > goal.cell_level else 0
            elev_bonus = 0
            if 0 < elev_diff < K_ELEV_LUT_SIZE:
                elev_bonus = (
                    own_ctx.range_params.elev_bonus_arcing[elev_diff]
                    if wp.is_arcing
                    else own_ctx.range_params.elev_bonus_direct[elev_diff]
                )
            eff_max = float(wp.range_leptons + elev_bonus)
            blocked = wp.subject_to_obstacles and _segment_hits_cliff(w.cliff, u.x, u.y, goal.x, goal.y)
            in_range_and_los = (u.target_idx >= 0) and (dist <= eff_max) and (dist >= float(wp.min_range)) and not blocked

            if in_range_and_los:
                if w.enable_turn_physics and not ua.has_turret:
                    desired = _desired_facing_raw(u.x, u.y, goal.x, goal.y)
                    u.facing_raw = _step_facing_towards(u.facing_raw, desired, ua.turn_rate_raw_per_frame)
                    if _angle_diff_raw(u.facing_raw, desired) <= 1024 and u.rearm <= 0:
                        w.spawn_bullet_or_instant(i, u.target_idx, wi)
                else:
                    if u.rearm <= 0:
                        w.spawn_bullet_or_instant(i, u.target_idx, wi)
            elif ua.speed > 0.0:
                tx, ty = goal.x, goal.y
                if blocked and w.cliff.enabled:
                    mid_y = 0.5 * (w.cliff.y_min + w.cliff.y_max)
                    ty = (w.cliff.y_min - 96.0) if u.y < mid_y else (w.cliff.y_max + 96.0)
                    tx = w.cliff.x + (-64.0 if u.team == 0 else 64.0)
                dx = tx - u.x
                dy = ty - u.y
                d = math.hypot(dx, dy)
                if d > 1.0:
                    step = ua.speed * u.speed_mult
                    s = step if step < d else d
                    u.x += (dx / d) * s
                    u.y += (dy / d) * s
                    if w.enable_turn_physics:
                        u.facing_raw = _step_facing_towards(
                            u.facing_raw, _desired_facing_raw(u.x, u.y, tx, ty), ua.turn_rate_raw_per_frame
                        )

    own_rem = 0.0
    opp_rem = 0.0
    own_alive_end = 0
    opp_alive_end = 0
    for u in units:
        if not u.alive:
            continue
        c = ARCHETYPES[u.kind].cost
        if u.team == own_team:
            own_alive_end += 1
            own_rem += c
        else:
            opp_alive_end += 1
            opp_rem += c

    own_won = (own_alive_end > 0 and opp_alive_end == 0)
    draw = (own_alive_end > 0 and opp_alive_end > 0) or (own_alive_end == 0 and opp_alive_end == 0)
    ok_pct = (100.0 * w.own_overkill_dmg / w.own_total_dmg) if w.own_total_dmg > 1.0 else 0.0

    return MatchSummary(
        scenario=spec.name,
        own_won=own_won,
        draw=draw,
        net_econ=own_rem - opp_rem,
        overkill_pct=ok_pct,
        ff_dmg=w.own_ff_dmg,
        retargets=w.own_retargets,
        hostages_killed=w.own_hostages_killed_by_own,
        duration_frames=final_frame,
    )
