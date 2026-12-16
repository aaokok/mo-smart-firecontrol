"""Faithful Python port of MO Smart Fire-Control V2 pure-data solver pipeline.

Mirrors the production C++ sources:
  - src/solver/solver_types.h
  - src/solver/solver_context.h
  - src/solver/spatial_grid.h/.cpp
  - src/solver/target_scoring.cpp
  - src/solver/special_channels.cpp
  - src/solver/solver_pipeline.h
  - src/control/fire_control_state.h/.cpp

Instrumented with orthogonal AblationFlags (all True == exact C++ V2 behavior).
"""

from __future__ import annotations

import math
from typing import Dict, List, Optional, Tuple

from ablation_config import AblationFlags, FULL_V2_FLAGS

# ============================================================================
# Constants & Enums (aligned with C++ solver_cfg / solver_types.h)
# ============================================================================

class FireError:
    NONE = -1
    OK = 0
    AMMO = 1
    FACING = 2
    REARM = 3
    ROTATING = 4
    ILLEGAL = 5
    CANT = 6
    MOVING = 7
    RANGE = 8
    CLOAKED = 9
    BUSY = 10
    MUST_DEPLOY = 11


class ChannelBits:
    NONE = 0
    DIRECT = 1 << 0
    CONTROL = 1 << 1
    MIND_CONTROL = 1 << 2
    TEMPORAL = 1 << 3


class ControlBits:
    NONE = 0
    EMP = 1 << 0
    ARMOR_SHRED = 1 << 1
    FIREPOWER_DOWN = 1 << 2
    SPEED_DOWN = 1 << 3
    MIND_CONTROL = 1 << 4


class NavalTargetingType:
    UNDERWATER_NEVER = 0
    UNDERWATER_SECONDARY = 1
    UNDERWATER_ONLY = 2
    ORGANIC_SECONDARY = 3
    SEAL_SPECIAL = 4
    NAVAL_ALL = 5
    NAVAL_NONE = 6
    NAVAL_PRIMARY = 7


# solver_cfg hyperparameters (exact match to solver_context.h)
K_ELEV_LUT_SIZE = 32
K_DEFAULT_RANGE_MARGIN_LEPTONS = 80
K_AOE_MIN_RADIUS_LEPTONS = 128
K_AOE_TOP_K = 5
K_FALLBACK_TOP_K = 3
K_MAX_LOS_CHECKS_PER_CYCLE = 32
K_MAX_LAZY_LOS_CHECKS_PER_CYCLE = 12
K_MAX_ENGINE_PROBES_PER_CYCLE = 64
K_LOS_MEMO_TTL_FRAMES = 75
K_LOS_MEMO_MOVE_TOLERANCE_LEPTONS = 192
K_LEVEL_LEPTON_HEIGHT = 104
K_RESCUE_RADIUS_LEPTONS = 3584
K_RESCUE_RADIUS_SQ = K_RESCUE_RADIUS_LEPTONS * K_RESCUE_RADIUS_LEPTONS
K_TIER0_MIN_REAL_HP_RATIO = 0.85
K_SAFETY_TIER0 = 1.60
K_SAFETY_TIER1 = 1.12
K_SAFETY_TIER2 = 1.00
K_HYSTERESIS_TIER1 = 1.25
K_HYSTERESIS_TIER2 = 1.40
K_SLOW_TURN_PRE_FIRE_HYSTERESIS = 1.80
K_BUILDING_DISCOUNT = 0.35
K_ARMED_HOSTAGE_MULT = 0.06
K_UNARMED_HOSTAGE_MULT = 0.025
K_MIND_PENDING_DIRECT_MULT = 0.30
K_HIGH_VALUE_TARGET_THRESHOLD = 15.0
K_FRIENDLY_FIRE_PENALTY_SCALE = 1.35
K_AOE_SPLASH_DEDUCT_FACTOR = 0.85
K_AOE_SEVERE_FF_CEASE_THRESHOLD = -0.50
K_EMP_BONUS_DIRECT_MULT = 1.15
K_MIND_SAFE_DEFAULT_NODES = 3
K_MIND_OVERLOAD_MIN_HP_RATIO = 0.70
K_MIND_OVERLOAD_MIN_TARGET_COST = 1500.0
K_AUTO_RETARGET_COOLDOWN_FRAMES = 12
K_PI = math.pi


# ============================================================================
# Verses / Damage Matrix Cache (mirrors offline_ares_stub + DamageMatrixCache)
# ============================================================================

class CachedVerses:
    __slots__ = ("verses", "passive_acquire", "valid")

    def __init__(self, verses: float = 0.0, passive_acquire: bool = False, valid: bool = False) -> None:
        self.verses = verses
        self.passive_acquire = passive_acquire
        self.valid = valid


INVALID_VERSES = CachedVerses(0.0, False, False)


class VersesTable:
    """Direct port of offline_ares_stub.cpp + DamageMatrixCache::Query."""

    def __init__(self) -> None:
        self._table: Dict[Tuple[int, int], CachedVerses] = {}

    def reset(self) -> None:
        self._table.clear()

    def set_verses(self, wh_id: int, armor_idx: int, verses: float, passive_acquire: Optional[bool] = None) -> None:
        if passive_acquire is None:
            passive_acquire = verses > 0.001
        self._table[(wh_id, armor_idx)] = CachedVerses(float(verses), bool(passive_acquire), True)

    def query(self, wh_id: int, armor_idx: int) -> CachedVerses:
        if wh_id <= 0:
            return INVALID_VERSES
        return self._table.get((wh_id, armor_idx), INVALID_VERSES)


# ============================================================================
# SpatialGrid (64x64 buckets, 2048 leptons per bucket, mirrors spatial_grid.h)
# ============================================================================

class SpatialGrid:
    __slots__ = ("_buckets",)
    K_GRID_DIM = 64
    K_COORD_SHIFT = 11

    def __init__(self) -> None:
        self._buckets: Dict[int, List[int]] = {}

    def clear(self) -> None:
        self._buckets.clear()

    @staticmethod
    def to_bucket(coord: int) -> int:
        b = int(coord) >> 11
        if b < 0:
            return 0
        if b >= 64:
            return 63
        return b

    def insert(self, item_idx: int, x: int, y: int) -> None:
        bx = self.to_bucket(x)
        by = self.to_bucket(y)
        key = (by << 6) | bx
        lst = self._buckets.get(key)
        if lst is None:
            self._buckets[key] = [item_idx]
        else:
            # Mirror intrusive linked-list head insertion order
            lst.append(item_idx)

    def iter_range(self, x: int, y: int, radius: int):
        bx0 = self.to_bucket(x - radius)
        bx1 = self.to_bucket(x + radius)
        by0 = self.to_bucket(y - radius)
        by1 = self.to_bucket(y + radius)
        buckets = self._buckets
        for by in range(by0, by1 + 1):
            row = by << 6
            for bx in range(bx0, bx1 + 1):
                lst = buckets.get(row | bx)
                if lst:
                    # Head-inserted linked list iterates newest-first
                    for idx in reversed(lst):
                        yield idx


# ============================================================================
# Auto-retarget Cooldown Registry (mirrors FireControlState)
# ============================================================================

class AutoCooldownTable:
    __slots__ = ("_until",)

    def __init__(self) -> None:
        self._until: Dict[int, int] = {}

    def reset(self) -> None:
        self._until.clear()

    def is_in_cooldown(self, uid: int, current_frame: int) -> bool:
        return current_frame < self._until.get(uid, -1)

    def record(self, uid: int, current_frame: int, extra_pad: int = 0) -> None:
        pad = extra_pad if extra_pad > 0 else 0
        self._until[uid] = current_frame + K_AUTO_RETARGET_COOLDOWN_FRAMES + pad


# ============================================================================
# RulesRangeParams & Snapshots (exact field parity with solver_context.h)
# ============================================================================

class RulesRangeParams:
    __slots__ = (
        "elevation_increment",
        "elevation_increment_bonus",
        "elevation_bonus_cap",
        "max_elev_bonus_leptons",
        "elev_bonus_direct",
        "elev_bonus_arcing",
        "overload_safe_count",
        "ballistic_scatter_leptons",
        "rad_site_warhead_id",
        "rad_level_factor",
    )

    def __init__(self) -> None:
        self.elevation_increment = 1
        self.elevation_increment_bonus = 1.0
        self.elevation_bonus_cap = 4.0
        self.max_elev_bonus_leptons = 1024
        self.elev_bonus_direct = [0] * K_ELEV_LUT_SIZE
        self.elev_bonus_arcing = [0] * K_ELEV_LUT_SIZE
        self.overload_safe_count = K_MIND_SAFE_DEFAULT_NODES
        self.ballistic_scatter_leptons = 256
        self.rad_site_warhead_id = 0
        self.rad_level_factor = 0.2
        self.init_default()

    def init_default(self) -> None:
        for lvl in range(K_ELEV_LUT_SIZE):
            bonus = 0
            if lvl > 0:
                capped = lvl if lvl < 4 else 4
                bonus = capped << 8
            self.elev_bonus_arcing[lvl] = bonus
            h = lvl * K_LEVEL_LEPTON_HEIGHT
            self.elev_bonus_direct[lvl] = int(math.sqrt(bonus * bonus + h * h)) if lvl > 0 else 0


class EnemySnap:
    __slots__ = (
        "uid", "x", "y", "z", "armor_idx", "effective_armor_mult",
        "real_raw_hp", "incoming_raw_dmg", "est_raw_hp", "alloc_hp",
        "target_value", "live_threat", "base_cost", "building_range_bonus",
        "warp_remaining", "health_ratio", "master_idx", "carrier_idx", "cell_level",
        "tier", "control_status_mask", "pending_control_mask",
        "already_lethal", "is_in_air", "is_on_water", "is_building",
        "is_hostage", "is_hostage_master", "is_armed", "is_suicide",
        "is_missile_spawn", "is_organic", "is_unnatural", "is_underwater",
        "is_hover", "is_mind_controllable", "is_warpable", "is_being_warped",
        "pending_warp",
    )

    def __init__(self) -> None:
        self.uid = 0
        self.x = 0
        self.y = 0
        self.z = 0
        self.armor_idx = 0
        self.effective_armor_mult = 1.0
        self.real_raw_hp = 1.0
        self.incoming_raw_dmg = 0.0
        self.est_raw_hp = 1.0
        self.alloc_hp = 1.0
        self.target_value = 10.0
        self.live_threat = 0.0
        self.base_cost = 200.0
        self.building_range_bonus = 0
        self.warp_remaining = 0
        self.health_ratio = 1.0
        self.master_idx = -1
        self.carrier_idx = -1
        self.cell_level = 0
        self.tier = 1
        self.control_status_mask = 0
        self.pending_control_mask = 0
        self.already_lethal = False
        self.is_in_air = False
        self.is_on_water = False
        self.is_building = False
        self.is_hostage = False
        self.is_hostage_master = False
        self.is_armed = False
        self.is_suicide = False
        self.is_missile_spawn = False
        self.is_organic = False
        self.is_unnatural = False
        self.is_underwater = False
        self.is_hover = False
        self.is_mind_controllable = False
        self.is_warpable = False
        self.is_being_warped = False
        self.pending_warp = False


class AllySnap:
    __slots__ = (
        "uid", "x", "y", "z", "armor_idx", "real_raw_hp", "max_raw_hp",
        "target_value", "is_in_air", "is_armed_player_unit",
    )

    def __init__(self) -> None:
        self.uid = 0
        self.x = 0
        self.y = 0
        self.z = 0
        self.armor_idx = 0
        self.real_raw_hp = 1.0
        self.max_raw_hp = 1.0
        self.target_value = 10.0
        self.is_in_air = False
        self.is_armed_player_unit = False


class ResolvedWeapon:
    __slots__ = (
        "warhead_id", "min_range", "eff_max_range", "min_range_sq", "eff_max_range_sq",
        "splash_radius", "splash_radius_sq", "rad_level", "percent_at_max",
        "base_volley_dmg", "eff_rof", "slot_idx", "control_mask",
        "can_ag", "can_aa", "omni_fire", "affects_allies", "has_radiation",
        "is_aoe", "is_locomotor", "is_arcing", "is_inaccurate", "flak_scatter",
        "subject_to_elevation", "subject_to_obstacles", "is_mind_control",
        "is_temporal", "is_control_only",
    )

    def __init__(self) -> None:
        self.warhead_id = 0
        self.min_range = 0
        self.eff_max_range = 0
        self.min_range_sq = 0
        self.eff_max_range_sq = 0
        self.splash_radius = 0
        self.splash_radius_sq = 0
        self.rad_level = 0
        self.percent_at_max = 1.0
        self.base_volley_dmg = 0.0
        self.eff_rof = 30.0
        self.slot_idx = 0
        self.control_mask = 0
        self.can_ag = True
        self.can_aa = False
        self.omni_fire = False
        self.affects_allies = False
        self.has_radiation = False
        self.is_aoe = False
        self.is_locomotor = False
        self.is_arcing = False
        self.is_inaccurate = False
        self.flak_scatter = False
        self.subject_to_elevation = True
        self.subject_to_obstacles = False
        self.is_mind_control = False
        self.is_temporal = False
        self.is_control_only = False


class FriendSnap:
    __slots__ = (
        "uid", "x", "y", "z", "facing_raw", "cur_enemy_idx", "rearm_left",
        "los_blocked_enemy_idx", "max_query_radius", "air_range_bonus",
        "extra_range_bonus", "cell_level", "peak_shot_dmg", "eff_firepower_mult",
        "weapons", "active_channel", "naval_targeting", "profile_control_mask",
        "cur_control_nodes", "max_control_nodes", "self_health_ratio",
        "infinite_mind_control", "is_turretless_slow_turn", "has_emp_effect",
        "damage_self", "uses_passenger_weapon", "has_current_target",
        "is_in_air", "is_moving", "has_turret", "is_gattling",
        "prefer_secondary_on_ground", "is_overpowered_building", "is_ready_soon",
        "has_aoe_weapon", "needs_obstacle_fallback", "hard_locked",
        "cur_target_invuln", "cur_target_los_blocked", "is_infantry_firing",
    )

    def __init__(self) -> None:
        self.uid = 0
        self.x = 0
        self.y = 0
        self.z = 0
        self.facing_raw = 0
        self.cur_enemy_idx = -1
        self.rearm_left = 0
        self.los_blocked_enemy_idx = [-1, -1]
        self.max_query_radius = 0
        self.air_range_bonus = 0
        self.extra_range_bonus = 0
        self.cell_level = 0
        self.peak_shot_dmg = 0.0
        self.eff_firepower_mult = 1.0
        self.weapons: List[ResolvedWeapon] = []
        self.active_channel = ChannelBits.DIRECT
        self.naval_targeting = 0
        self.profile_control_mask = 0
        self.cur_control_nodes = 0
        self.max_control_nodes = 0
        self.self_health_ratio = 1.0
        self.infinite_mind_control = False
        self.is_turretless_slow_turn = False
        self.has_emp_effect = False
        self.damage_self = False
        self.uses_passenger_weapon = False
        self.has_current_target = False
        self.is_in_air = False
        self.is_moving = False
        self.has_turret = True
        self.is_gattling = False
        self.prefer_secondary_on_ground = False
        self.is_overpowered_building = False
        self.is_ready_soon = True
        self.has_aoe_weapon = False
        self.needs_obstacle_fallback = False
        self.hard_locked = False
        self.cur_target_invuln = False
        self.cur_target_los_blocked = False
        self.is_infantry_firing = False

    def is_enemy_los_memo_blocked(self, e_idx: int) -> bool:
        return e_idx >= 0 and (
            e_idx == self.los_blocked_enemy_idx[0] or e_idx == self.los_blocked_enemy_idx[1]
        )


class LosMemoSlot:
    __slots__ = ("target_uid", "target_x", "target_y", "until_frame")

    def __init__(self, target_uid: int = 0, tx: int = 0, ty: int = 0, until: int = -1) -> None:
        self.target_uid = target_uid
        self.target_x = tx
        self.target_y = ty
        self.until_frame = until


class LosMemoEntry:
    __slots__ = ("shooter_uid", "shooter_x", "shooter_y", "last_touched_frame", "next_slot", "slots")

    def __init__(self, shooter_uid: int = 0) -> None:
        self.shooter_uid = shooter_uid
        self.shooter_x = 0
        self.shooter_y = 0
        self.last_touched_frame = -999
        self.next_slot = 0
        self.slots = [LosMemoSlot(), LosMemoSlot()]


class SolverContext:
    """Per-match & per-tick solver workspace mirroring C++ SolverContext."""

    def __init__(self, verses: VersesTable, flags: AblationFlags = FULL_V2_FLAGS) -> None:
        self.verses = verses
        self.flags = flags
        self.range_params = RulesRangeParams()
        self.cooldowns = AutoCooldownTable()
        self.enemies: List[EnemySnap] = []
        self.enemy_grid = SpatialGrid()
        self.allies: List[AllySnap] = []
        self.ally_grid = SpatialGrid()
        self.friends: List[FriendSnap] = []
        self.friend_order: List[int] = []
        self.los_memo: Dict[int, LosMemoEntry] = {}

    def reset_all(self) -> None:
        self.enemies.clear()
        self.enemy_grid.clear()
        self.allies.clear()
        self.ally_grid.clear()
        self.friends.clear()
        self.friend_order.clear()
        self.los_memo.clear()
        self.cooldowns.reset()

    def clear_tick(self) -> None:
        self.enemies.clear()
        self.enemy_grid.clear()
        self.allies.clear()
        self.ally_grid.clear()
        self.friends.clear()
        self.friend_order.clear()

    @staticmethod
    def _is_slot_valid(s: LosMemoSlot, current_frame: int) -> bool:
        if s.target_uid == 0 or current_frame >= s.until_frame:
            return False
        rem = s.until_frame - current_frame
        return 0 < rem <= (K_LOS_MEMO_TTL_FRAMES + 8)

    def record_los_blocked(
        self, shooter_uid: int, sx: int, sy: int, target_uid: int, tx: int, ty: int, current_frame: int
    ) -> None:
        if not self.flags.use_los_memo_fallback:
            return
        if shooter_uid == 0 or target_uid == 0:
            return
        entry = self.los_memo.get(shooter_uid)
        if entry is None:
            entry = LosMemoEntry(shooter_uid)
            self.los_memo[shooter_uid] = entry

        shooter_moved = (
            entry.last_touched_frame > -900
            and (
                abs(sx - entry.shooter_x) > K_LOS_MEMO_MOVE_TOLERANCE_LEPTONS
                or abs(sy - entry.shooter_y) > K_LOS_MEMO_MOVE_TOLERANCE_LEPTONS
            )
        )
        if shooter_moved:
            entry.slots[0] = LosMemoSlot()
            entry.slots[1] = LosMemoSlot()
            entry.next_slot = 0

        entry.shooter_x = sx
        entry.shooter_y = sy
        entry.last_touched_frame = current_frame
        until = current_frame + K_LOS_MEMO_TTL_FRAMES

        for s in entry.slots:
            if s.target_uid == target_uid:
                s.target_x = tx
                s.target_y = ty
                s.until_frame = until
                return

        dst = -1
        for i in range(2):
            if not self._is_slot_valid(entry.slots[i], current_frame):
                dst = i
                break
        if dst < 0:
            dst = entry.next_slot & 1
            entry.next_slot ^= 1
        entry.slots[dst] = LosMemoSlot(target_uid, tx, ty, until)

    def resolve_los_blocked_for_shooter(
        self, shooter_uid: int, sx: int, sy: int, current_frame: int
    ) -> List[int]:
        out = [-1, -1]
        if not self.flags.use_los_memo_fallback:
            return out
        if shooter_uid == 0 or not self.enemies:
            return out
        entry = self.los_memo.get(shooter_uid)
        if entry is None:
            return out
        if (
            abs(sx - entry.shooter_x) > K_LOS_MEMO_MOVE_TOLERANCE_LEPTONS
            or abs(sy - entry.shooter_y) > K_LOS_MEMO_MOVE_TOLERANCE_LEPTONS
        ):
            entry.slots[0] = LosMemoSlot()
            entry.slots[1] = LosMemoSlot()
            return out

        out_cnt = 0
        for s in entry.slots:
            if not self._is_slot_valid(s, current_frame):
                s.target_uid = 0
                continue
            found = -1
            for ei, e in enumerate(self.enemies):
                if e.uid == s.target_uid:
                    found = ei
                    break
            if found < 0:
                continue
            e = self.enemies[found]
            if (
                abs(e.x - s.target_x) > K_LOS_MEMO_MOVE_TOLERANCE_LEPTONS
                or abs(e.y - s.target_y) > K_LOS_MEMO_MOVE_TOLERANCE_LEPTONS
            ):
                s.target_uid = 0
                continue
            out[out_cnt] = found
            out_cnt += 1
        return out


# ============================================================================
# Helper Math & Range Checks
# ============================================================================

def fast_overkill_penalty(eff_ratio: float) -> float:
    if eff_ratio <= 0.0:
        return 0.0
    if eff_ratio >= 1.0:
        return 1.0
    s = math.sqrt(eff_ratio)
    return s * math.sqrt(s)


def compute_turn_factor(flags: AblationFlags, f: FriendSnap, rw: ResolvedWeapon, e: EnemySnap, special: bool = False) -> float:
    if not flags.use_anti_chatter:
        return 1.0
    if f.has_turret or rw.omni_fire:
        return 1.0
    dx = float(e.x - f.x)
    dy = float(e.y - f.y)
    if dx * dx + dy * dy < 1.0:
        return 1.0
    desired_rad = math.atan2(dx, -dy)
    desired_raw = desired_rad * (32768.0 / K_PI)
    if desired_raw < 0.0:
        desired_raw += 65536.0
    diff = abs(desired_raw - float(f.facing_raw))
    if diff > 32768.0:
        diff = 65536.0 - diff
    norm = diff / 32768.0
    if special:
        scale = 0.45 if f.is_turretless_slow_turn else 0.18
    else:
        scale = 0.60 if f.is_turretless_slow_turn else 0.22
    return 1.0 - scale * norm


def is_enemy_in_resolved_weapon_range(
    rp: RulesRangeParams, f: FriendSnap, rw: ResolvedWeapon, e: EnemySnap
) -> bool:
    dx = f.x - e.x
    dy = f.y - e.y
    dz = f.z - e.z
    dist2d_sq = dx * dx + dy * dy
    dist3d_sq = dist2d_sq + dz * dz

    if rw.min_range_sq > 0 and dist3d_sq < rw.min_range_sq:
        return False

    total = rw.eff_max_range + f.extra_range_bonus
    if e.is_in_air and f.air_range_bonus != 0:
        total += f.air_range_bonus

    if rw.subject_to_elevation and not f.is_in_air and not e.is_in_air:
        lvl_diff = f.cell_level - e.cell_level
        if lvl_diff > 0:
            clamped = lvl_diff if lvl_diff < K_ELEV_LUT_SIZE else (K_ELEV_LUT_SIZE - 1)
            total += rp.elev_bonus_arcing[clamped] if rw.is_arcing else rp.elev_bonus_direct[clamped]

    if e.is_building and not rw.is_arcing and e.building_range_bonus > 0:
        total += e.building_range_bonus

    if total <= 0:
        return False
    max_sq = total * total
    if rw.is_arcing:
        return dist2d_sq <= max_sq
    return dist3d_sq <= max_sq


def deduct_enemy_alloc_hp(flags: AblationFlags, e: EnemySnap, shot_dmg: float) -> None:
    if not flags.use_alloc_hp:
        return
    if shot_dmg <= 0.0:
        return
    e.alloc_hp -= shot_dmg
    if e.alloc_hp <= 0.0:
        e.alloc_hp = 0.0
        e.already_lethal = True


def effective_verses_for_score(flags: AblationFlags, cv: CachedVerses) -> float:
    """When use_verses_counter is False, legality is already checked, but scoring treats Verses as 1.0."""
    return cv.verses if flags.use_verses_counter else 1.0


# ============================================================================
# Step 1: Enemy Semantic Preprocessing O(M)
# ============================================================================

def is_master_reachable_for_rescue(ctx: SolverContext, master_idx: int) -> bool:
    if master_idx < 0 or master_idx >= len(ctx.enemies) or not ctx.allies:
        return False
    mc = ctx.enemies[master_idx]
    mx, my = mc.x, mc.y
    for a_idx in ctx.ally_grid.iter_range(mx, my, K_RESCUE_RADIUS_LEPTONS):
        a = ctx.allies[a_idx]
        if not a.is_armed_player_unit:
            continue
        dx = a.x - mx
        dy = a.y - my
        if dx * dx + dy * dy <= K_RESCUE_RADIUS_SQ:
            return True
    return False


def run_enemy_semantic_preprocess(ctx: SolverContext) -> None:
    flags = ctx.flags
    enemies = ctx.enemies

    for e in enemies:
        inc = e.incoming_raw_dmg if flags.use_inflight_ledger else 0.0
        e.est_raw_hp = max(0.0, e.real_raw_hp - inc)
        role_mult = 1.0
        e.tier = 1
        e.is_hostage_master = False
        e.pending_control_mask = ControlBits.NONE
        e.pending_warp = False

        if flags.use_semantic_tiers:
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

        base_val = (e.base_cost * 0.01 + e.live_threat * 0.35) if flags.use_target_value else 10.0
        e.target_value = max(0.5, base_val * role_mult)

    # Hostage rescue bounty redirection -> elevate reachable master to Tier 0
    if flags.use_semantic_tiers:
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
            bounty = 1.5 * (hostage_cost * 0.01 + hostage.live_threat * 0.35)
            master.target_value = max(40.0, master.target_value + bounty)

    # Initialize AllocHp & AlreadyLethal
    for e in enemies:
        if e.tier == 0:
            floor_hp = e.real_raw_hp * K_TIER0_MIN_REAL_HP_RATIO
            base_hp = e.est_raw_hp if e.est_raw_hp > floor_hp else floor_hp
            e.alloc_hp = base_hp * K_SAFETY_TIER0
            e.already_lethal = False
        else:
            if e.est_raw_hp <= 0.0:
                e.alloc_hp = 0.0
                e.already_lethal = True
            else:
                safety = K_SAFETY_TIER1 if e.tier == 1 else K_SAFETY_TIER2
                e.alloc_hp = e.est_raw_hp * safety
                e.already_lethal = False


# ============================================================================
# Step 2: Shooter Priority Sorting
# ============================================================================

def _channel_sort_priority(ch: int) -> int:
    if ch == ChannelBits.MIND_CONTROL:
        return 3
    if ch == ChannelBits.CONTROL:
        return 2
    if ch == ChannelBits.TEMPORAL:
        return 1
    return 0


def sort_friend_shooters(ctx: SolverContext) -> None:
    if not ctx.flags.use_shooter_sort:
        return
    friends = ctx.friends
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


# ============================================================================
# Step 3 Direct: Dual-Weapon Prediction, Base Scoring, Two-Stage AOE, Hysteresis
# ============================================================================

def predict_dual_weapon_index(
    verses_tbl: VersesTable, f: FriendSnap, e: EnemySnap
) -> Tuple[int, Optional[CachedVerses]]:
    w_cnt = len(f.weapons)
    if w_cnt <= 1:
        return (0 if w_cnt == 1 else -1), None

    w0 = f.weapons[0]
    w1 = f.weapons[1]

    if f.is_gattling:
        return (1 if (e.is_in_air and w1.can_aa) else 0), None
    if w0.is_locomotor and e.is_building:
        return 1, None
    if f.is_overpowered_building:
        return 1, None

    if w0.warhead_id > 0:
        cv0 = verses_tbl.query(w0.warhead_id, e.armor_idx)
        if not cv0.valid or cv0.verses <= 0.0001:
            return 1, None
    else:
        return 1, None

    if w1.warhead_id > 0:
        cv1 = verses_tbl.query(w1.warhead_id, e.armor_idx)
        if not cv1.valid or cv1.verses <= 0.0001:
            return 0, cv0
    else:
        return 0, cv0

    if e.is_on_water:
        nt = f.naval_targeting
        if nt == NavalTargetingType.UNDERWATER_NEVER:
            return (-1, None) if e.is_underwater else (0, cv0)
        if nt == NavalTargetingType.UNDERWATER_SECONDARY:
            return (1, cv1) if e.is_underwater else (0, cv0)
        if nt == NavalTargetingType.UNDERWATER_ONLY:
            return (0, cv0) if e.is_underwater else (-1, None)
        if nt == NavalTargetingType.ORGANIC_SECONDARY:
            return (1, cv1) if (e.is_organic or e.is_unnatural) else (0, cv0)
        if nt == NavalTargetingType.SEAL_SPECIAL:
            return (1, cv1) if (not e.is_hover and not e.is_organic) else (0, cv0)
        if nt == NavalTargetingType.NAVAL_NONE:
            return -1, None
        if nt == NavalTargetingType.NAVAL_PRIMARY:
            return 0, cv0

    if not e.is_in_air and f.prefer_secondary_on_ground:
        return 1, cv1
    if e.is_in_air and w1.can_aa:
        return 1, cv1
    return 0, cv0


def score_friend_vs_enemy_internal(
    ctx: SolverContext,
    f: FriendSnap,
    e: EnemySnap,
    wi: int,
    pre_cv: Optional[CachedVerses],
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

    flags = ctx.flags
    v_eff = effective_verses_for_score(flags, cv)
    shot_dmg = rw.base_volley_dmg * v_eff
    if shot_dmg <= 0.5:
        return False, -1.0, 0.0

    eff_dps = shot_dmg * (30.0 / rw.eff_rof)

    if not fallback_mode:
        alloc_hp = e.alloc_hp if e.alloc_hp > 1.0 else 1.0
        if flags.use_overkill_penalty:
            denom = alloc_hp if alloc_hp > shot_dmg else shot_dmg
            score = (eff_dps * e.target_value) / denom
            if e.tier >= 1 and shot_dmg > alloc_hp:
                eff_ratio = alloc_hp / shot_dmg
                if e.target_value >= K_HIGH_VALUE_TARGET_THRESHOLD:
                    score *= (0.72 + 0.28 * eff_ratio)
                else:
                    score *= fast_overkill_penalty(eff_ratio)
        else:
            # Pure continuous Lanchester: no discrete shot clamp or overkill penalty
            score = (eff_dps * e.target_value) / alloc_hp
    else:
        real_hp = e.real_raw_hp if e.real_raw_hp > 1.0 else 1.0
        if flags.use_overkill_penalty:
            denom = real_hp if real_hp > shot_dmg else shot_dmg
            score = (eff_dps * e.target_value) / denom
            if e.tier >= 1 and shot_dmg > real_hp:
                eff_ratio = real_hp / shot_dmg
                if e.target_value >= K_HIGH_VALUE_TARGET_THRESHOLD:
                    score *= (0.72 + 0.28 * eff_ratio)
                else:
                    score *= fast_overkill_penalty(eff_ratio)
        else:
            score = (eff_dps * e.target_value) / real_hp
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

    score *= compute_turn_factor(flags, f, rw, e, special=False)
    if score <= 0.0:
        return False, -1.0, 0.0
    return True, score, shot_dmg


def score_friend_vs_enemy_base(
    ctx: SolverContext, f: FriendSnap, e: EnemySnap, fallback_mode: bool
) -> Tuple[bool, float, float, int]:
    if not f.weapons:
        return False, -1.0, 0.0, 0
    wi, cv = predict_dual_weapon_index(ctx.verses, f, e)
    if wi < 0:
        return False, -1.0, 0.0, 0
    ok, s, dmg = score_friend_vs_enemy_internal(ctx, f, e, wi, cv, fallback_mode)
    return ok, s, dmg, wi


def evaluate_aoe_total_score(
    ctx: SolverContext,
    f: FriendSnap,
    rw: ResolvedWeapon,
    center_idx: int,
    base_score: float,
) -> Tuple[float, float]:
    """Return (total_score, ff_loss). Respects use_aoe_splash & use_ff_guard orthogonally."""
    flags = ctx.flags
    if rw.splash_radius < K_AOE_MIN_RADIUS_LEPTONS or rw.warhead_id <= 0:
        return base_score, 0.0
    if not flags.use_aoe_splash and not flags.use_ff_guard:
        return base_score, 0.0

    center_e = ctx.enemies[center_idx]
    cx, cy = center_e.x, center_e.y
    c_air = center_e.is_in_air
    wh_id = rw.warhead_id
    inv_r = 1.0 / float(rw.splash_radius)
    falloff_span = 1.0 - rw.percent_at_max
    rof_scale = 30.0 / rw.eff_rof
    turn_factor = compute_turn_factor(flags, f, rw, center_e, special=False)

    splash_gain = 0.0
    if flags.use_aoe_splash:
        for j_idx in ctx.enemy_grid.iter_range(cx, cy, rw.splash_radius):
            if j_idx == center_idx:
                continue
            j = ctx.enemies[j_idx]
            if j.is_in_air != c_air:
                continue
            if flags.use_semantic_tiers and j.is_hostage and j.tier >= 2:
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
            splash_dmg = rw.base_volley_dmg * effective_verses_for_score(flags, cv) * falloff
            if splash_dmg <= 1.0:
                continue
            splash_dps = splash_dmg * rof_scale
            if not j.already_lethal:
                alloc_hp = j.alloc_hp if j.alloc_hp > 1.0 else 1.0
                if flags.use_overkill_penalty:
                    denom = alloc_hp if alloc_hp > splash_dmg else splash_dmg
                    term = (splash_dps * j.target_value) / denom
                    if j.tier >= 1 and splash_dmg > alloc_hp:
                        eff_ratio = alloc_hp / splash_dmg
                        if j.target_value >= K_HIGH_VALUE_TARGET_THRESHOLD:
                            term *= (0.72 + 0.28 * eff_ratio)
                        else:
                            term *= fast_overkill_penalty(eff_ratio)
                else:
                    term = (splash_dps * j.target_value) / alloc_hp
                if rw.has_radiation:
                    term *= 1.15
                splash_gain += term
            else:
                real_hp = j.real_raw_hp if j.real_raw_hp > 1.0 else 1.0
                denom = real_hp if real_hp > splash_dmg else splash_dmg
                splash_gain += 0.08 * (splash_dps * j.target_value) / denom

    ff_loss = 0.0
    if flags.use_ff_guard and (rw.affects_allies or rw.rad_level > 0) and ctx.allies:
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
                    ff_dmg += rw.base_volley_dmg * effective_verses_for_score(flags, cv) * falloff
            if rad_wh > 0 and not a.is_in_air:
                rcv = ctx.verses.query(rad_wh, a.armor_idx)
                if rcv.valid and rcv.verses > 0.001:
                    ff_dmg += float(rw.rad_level) * rad_factor * effective_verses_for_score(flags, rcv) * 3.5 * falloff
            if ff_dmg <= 1.0:
                continue
            ff_dps = ff_dmg * rof_scale
            ref_hp = a.real_raw_hp if a.real_raw_hp > a.max_raw_hp * 0.50 else a.max_raw_hp * 0.50
            denom = ref_hp if ref_hp > ff_dmg else ff_dmg
            ff_loss += K_FRIENDLY_FIRE_PENALTY_SCALE * (ff_dps * a.target_value) / denom

    return base_score + (splash_gain - ff_loss) * turn_factor, ff_loss


def is_severe_aoe_friendly_fire(
    ctx: SolverContext, f: FriendSnap, enemy_idx: int, wi: int, base_score: float
) -> bool:
    if not ctx.flags.use_ff_guard:
        return False
    if enemy_idx < 0 or enemy_idx >= len(ctx.enemies) or wi < 0 or wi >= len(f.weapons):
        return False
    rw = f.weapons[wi]
    if not rw.is_aoe:
        return False
    if ctx.enemies[enemy_idx].target_value >= K_HIGH_VALUE_TARGET_THRESHOLD:
        return False
    total, _ = evaluate_aoe_total_score(ctx, f, rw, enemy_idx, base_score)
    return total < K_AOE_SEVERE_FF_CEASE_THRESHOLD


def deduct_aoe_splash_alloc_hp(ctx: SolverContext, rw: ResolvedWeapon, center_idx: int) -> None:
    flags = ctx.flags
    if not flags.use_alloc_hp or not flags.use_aoe_splash:
        return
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
        splash_dmg = rw.base_volley_dmg * effective_verses_for_score(flags, cv) * falloff * (
            0.50 if rw.is_inaccurate else 1.0
        )
        if splash_dmg > 1.0:
            deduct_enemy_alloc_hp(flags, j, splash_dmg * K_AOE_SPLASH_DEDUCT_FACTOR)


class TargetCand:
    __slots__ = ("enemy_idx", "weapon_idx", "score", "shot_dmg")

    def __init__(self, enemy_idx: int, weapon_idx: int, score: float, shot_dmg: float) -> None:
        self.enemy_idx = enemy_idx
        self.weapon_idx = weapon_idx
        self.score = score
        self.shot_dmg = shot_dmg


class TargetChoiceResult:
    __slots__ = (
        "cands", "cur_score", "cur_shot_dmg", "cur_wpn_idx",
        "cur_target_invalid", "must_clear_current", "los_memo_skips",
    )

    def __init__(self) -> None:
        self.cands: List[TargetCand] = []
        self.cur_score = -1.0
        self.cur_shot_dmg = 0.0
        self.cur_wpn_idx = 0
        self.cur_target_invalid = True
        self.must_clear_current = False
        self.los_memo_skips = 0


def _insert_top_k(arr: List[TargetCand], max_k: int, cand: TargetCand) -> None:
    if len(arr) < max_k:
        arr.append(cand)
    elif cand.score <= arr[-1].score:
        return
    else:
        arr[-1] = cand
    i = len(arr) - 1
    while i > 0 and arr[i].score > arr[i - 1].score:
        arr[i], arr[i - 1] = arr[i - 1], arr[i]
        i -= 1


def _should_prefer_alive_armed_fallback_over_tier2(
    ctx: SolverContext, best_norm_idx: int, best_fall_idx: int
) -> bool:
    if best_fall_idx < 0:
        return False
    if best_norm_idx >= 0 and ctx.enemies[best_norm_idx].tier < 2:
        return False
    fe = ctx.enemies[best_fall_idx]
    return (
        fe.tier == 1
        and fe.is_armed
        and not fe.is_hostage
        and fe.est_raw_hp > 0.0
        and fe.target_value >= K_HIGH_VALUE_TARGET_THRESHOLD
    )


def _should_keep_current_target(
    ctx: SolverContext,
    f: FriendSnap,
    res: TargetChoiceResult,
    top_cand: TargetCand,
    in_auto_cooldown: bool,
    cur_has_aoe_ff: bool,
) -> bool:
    if not ctx.flags.use_anti_chatter:
        return False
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
    if in_auto_cooldown:
        return True

    hyst = K_HYSTERESIS_TIER1
    if best_e.tier >= 2 and cur_e.tier < 2:
        hyst = K_HYSTERESIS_TIER2
    elif cur_e.tier >= 2 and best_e.tier < 2:
        hyst = 1.10
    elif cur_e.tier >= 2 and best_e.tier >= 2 and cur_e.is_building and not cur_e.is_armed:
        hyst = 1.60
    if not f.is_ready_soon and not cur_has_aoe_ff and not cur_e.is_hostage and best_e.tier >= 1:
        hyst = max(hyst, 1.60)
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


def select_best_target_for_friend(
    ctx: SolverContext, f: FriendSnap, in_auto_cooldown: bool
) -> TargetChoiceResult:
    flags = ctx.flags
    res = TargetChoiceResult()
    cur_idx = f.cur_enemy_idx
    cur_has_aoe_ff = False

    if cur_idx >= 0 and not f.cur_target_los_blocked:
        cur_e = ctx.enemies[cur_idx]
        if cur_e.already_lethal:
            is_unarmed_bld = cur_e.is_building and not cur_e.is_armed
            hold_cooling = (
                flags.use_anti_chatter
                and not f.is_ready_soon
                and not cur_e.is_hostage
                and cur_e.est_raw_hp > 0.0
                and ((cur_e.pending_control_mask & ControlBits.MIND_CONTROL) == 0)
                and (in_auto_cooldown or is_unarmed_bld)
            )
            if hold_cooling:
                ok, s, dmg, wi = score_friend_vs_enemy_base(ctx, f, cur_e, True)
                if ok:
                    res.cur_score = s
                    res.cur_shot_dmg = dmg
                    res.cur_wpn_idx = wi
                    res.cur_target_invalid = False
                    if f.weapons[wi].is_aoe:
                        total, cur_ff = evaluate_aoe_total_score(ctx, f, f.weapons[wi], cur_idx, s)
                        res.cur_score = total
                        cur_has_aoe_ff = cur_ff > 0.0
                        if (
                            flags.use_ff_guard
                            and cur_e.target_value < K_HIGH_VALUE_TARGET_THRESHOLD
                            and total < K_AOE_SEVERE_FF_CEASE_THRESHOLD
                        ):
                            res.cur_target_invalid = True
                            res.must_clear_current = True
            else:
                res.cur_target_invalid = True
                if flags.use_ff_guard and f.has_aoe_weapon and cur_e.target_value < K_HIGH_VALUE_TARGET_THRESHOLD:
                    ok, fb_s, _, fb_wi = score_friend_vs_enemy_base(ctx, f, cur_e, True)
                    if ok and f.weapons[fb_wi].is_aoe:
                        total, _ = evaluate_aoe_total_score(ctx, f, f.weapons[fb_wi], cur_idx, fb_s)
                        if total < K_AOE_SEVERE_FF_CEASE_THRESHOLD:
                            res.must_clear_current = True
        else:
            ok, s, dmg, wi = score_friend_vs_enemy_base(ctx, f, cur_e, False)
            if not ok:
                res.cur_target_invalid = True
            else:
                res.cur_score = s
                res.cur_shot_dmg = dmg
                res.cur_wpn_idx = wi
                res.cur_target_invalid = False
                if f.weapons[wi].is_aoe:
                    total, cur_ff = evaluate_aoe_total_score(ctx, f, f.weapons[wi], cur_idx, s)
                    res.cur_score = total
                    cur_has_aoe_ff = cur_ff > 0.0
                    if (
                        flags.use_ff_guard
                        and cur_e.target_value < K_HIGH_VALUE_TARGET_THRESHOLD
                        and total < K_AOE_SEVERE_FF_CEASE_THRESHOLD
                    ):
                        res.cur_target_invalid = True
                        res.must_clear_current = True
    else:
        res.cur_target_invalid = True

    needs_fb = f.needs_obstacle_fallback and flags.use_los_memo_fallback
    aoe_active = f.has_aoe_weapon and (flags.use_aoe_splash or flags.use_ff_guard)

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
                ok, fs, fdmg, fwi = score_friend_vs_enemy_base(ctx, f, e, True)
                if ok and fs > fb_score:
                    fb_score = fs
                    fb_dmg = fdmg
                    fb_wi = fwi
                    fb_idx = e_idx
                continue
            ok, s, dmg, wi = score_friend_vs_enemy_base(ctx, f, e, False)
            if ok and s > best_score:
                best_score = s
                best_dmg = dmg
                best_wi = wi
                best_idx = e_idx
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
                ok, fs, fdmg, fwi = score_friend_vs_enemy_base(ctx, f, e, True)
                if ok:
                    _insert_top_k(fall_top, K_FALLBACK_TOP_K, TargetCand(e_idx, fwi, fs, fdmg))
                continue
            ok, s, dmg, wi = score_friend_vs_enemy_base(ctx, f, e, False)
            if ok:
                _insert_top_k(norm_top, K_FALLBACK_TOP_K, TargetCand(e_idx, wi, s, dmg))

        prefer_fall = (not norm_top) or (
            bool(fall_top) and _should_prefer_alive_armed_fallback_over_tier2(ctx, norm_top[0].enemy_idx, fall_top[0].enemy_idx)
        )
        if prefer_fall:
            for c in fall_top:
                if len(res.cands) < K_FALLBACK_TOP_K:
                    res.cands.append(c)
            for c in norm_top:
                if len(res.cands) < K_FALLBACK_TOP_K:
                    res.cands.append(c)
        else:
            res.cands.extend(norm_top)
    else:
        norm_top = []
        fall_top = []
        for e_idx in ctx.enemy_grid.iter_range(f.x, f.y, f.max_query_radius):
            if f.cur_target_los_blocked and e_idx == cur_idx:
                continue
            if f.is_enemy_los_memo_blocked(e_idx):
                res.los_memo_skips += 1
                continue
            e = ctx.enemies[e_idx]
            if e.already_lethal:
                ok, fs, fdmg, fwi = score_friend_vs_enemy_base(ctx, f, e, True)
                if ok:
                    _insert_top_k(fall_top, K_AOE_TOP_K, TargetCand(e_idx, fwi, fs, fdmg))
                continue
            ok, s, dmg, wi = score_friend_vs_enemy_base(ctx, f, e, False)
            if ok:
                _insert_top_k(norm_top, K_AOE_TOP_K, TargetCand(e_idx, wi, s, dmg))

        keep_max = K_FALLBACK_TOP_K if needs_fb else 1

        def fill_from_aoe(arr: List[TargetCand]) -> None:
            any_aoe = any(f.weapons[c.weapon_idx].is_aoe for c in arr)
            if not any_aoe:
                for c in arr[:keep_max]:
                    res.cands.append(c)
                return
            for c in arr:
                rw = f.weapons[c.weapon_idx]
                total = evaluate_aoe_total_score(ctx, f, rw, c.enemy_idx, c.score)[0] if rw.is_aoe else c.score
                veto_fodder = (
                    flags.use_ff_guard
                    and rw.is_aoe
                    and total < K_AOE_SEVERE_FF_CEASE_THRESHOLD
                    and ctx.enemies[c.enemy_idx].target_value < K_HIGH_VALUE_TARGET_THRESHOLD
                )
                if not veto_fodder:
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

    if _should_keep_current_target(ctx, f, res, res.cands[0], in_auto_cooldown, cur_has_aoe_ff):
        res.cands = [TargetCand(cur_idx, res.cur_wpn_idx, res.cur_score, res.cur_shot_dmg)]
    return res


def reevaluate_direct_candidate_for_weapon(
    ctx: SolverContext, f: FriendSnap, enemy_idx: int, wi: int, fallback_mode: bool
) -> Tuple[bool, float, float]:
    if enemy_idx < 0 or enemy_idx >= len(ctx.enemies) or wi < 0 or wi >= len(f.weapons):
        return False, -1.0, 0.0
    e = ctx.enemies[enemy_idx]
    ok, base_s, shot_dmg = score_friend_vs_enemy_internal(ctx, f, e, wi, None, fallback_mode)
    if not ok:
        return False, -1.0, 0.0
    rw = f.weapons[wi]
    total = evaluate_aoe_total_score(ctx, f, rw, enemy_idx, base_s)[0] if rw.is_aoe else base_s
    if (
        ctx.flags.use_ff_guard
        and rw.is_aoe
        and e.target_value < K_HIGH_VALUE_TARGET_THRESHOLD
        and total < K_AOE_SEVERE_FF_CEASE_THRESHOLD
    ):
        return False, -1.0, 0.0
    return True, total, shot_dmg


# ============================================================================
# Step 3 Special Channels: Channel M (MindControl), Channel C (Control), Channel T (Temporal)
# ============================================================================

def _score_special_ablation_nearest(
    ctx: SolverContext, f: FriendSnap, e: EnemySnap, wi: int
) -> Tuple[bool, float]:
    """Fallback scoring when use_special_channels is disabled: vanilla nearest valid target."""
    if wi < 0 or wi >= len(f.weapons):
        return False, -1.0
    rw = f.weapons[wi]
    if rw.warhead_id <= 0:
        return False, -1.0
    if e.is_in_air:
        if not rw.can_aa:
            return False, -1.0
    else:
        if not rw.can_ag:
            return False, -1.0
    if f.active_channel == ChannelBits.MIND_CONTROL and (not e.is_mind_controllable or e.is_hostage):
        return False, -1.0
    if f.active_channel == ChannelBits.TEMPORAL and not e.is_warpable:
        return False, -1.0
    if not is_enemy_in_resolved_weapon_range(ctx.range_params, f, rw, e):
        return False, -1.0
    cv = ctx.verses.query(rw.warhead_id, e.armor_idx)
    if not cv.valid or not cv.passive_acquire or cv.verses <= 0.001:
        return False, -1.0
    dx = f.x - e.x
    dy = f.y - e.y
    d = math.sqrt(dx * dx + dy * dy)
    return True, 1.0 / (1.0 + d * 0.001)


def score_mind_control_for_weapon(
    ctx: SolverContext, f: FriendSnap, e: EnemySnap, wi: int
) -> Tuple[bool, float]:
    if not ctx.flags.use_special_channels:
        return _score_special_ablation_nearest(ctx, f, e, wi)
    if wi < 0 or wi >= len(f.weapons) or not e.is_mind_controllable or e.is_hostage:
        return False, -1.0
    if f.infinite_mind_control and f.cur_control_nodes >= ctx.range_params.overload_safe_count:
        if (
            f.self_health_ratio <= K_MIND_OVERLOAD_MIN_HP_RATIO
            or e.base_cost < K_MIND_OVERLOAD_MIN_TARGET_COST
            or e.health_ratio < 0.45
            or e.is_building
            or e.already_lethal
        ):
            return False, -1.0
    rw = f.weapons[wi]
    if rw.warhead_id <= 0 or not rw.is_mind_control:
        return False, -1.0
    if e.is_in_air:
        if not rw.can_aa:
            return False, -1.0
    else:
        if not rw.can_ag:
            return False, -1.0
    if not is_enemy_in_resolved_weapon_range(ctx.range_params, f, rw, e):
        return False, -1.0
    cv = ctx.verses.query(rw.warhead_id, e.armor_idx)
    if not cv.valid or not cv.passive_acquire or cv.verses <= 0.001:
        return False, -1.0

    hp_factor = 0.25 + 0.75 * e.health_ratio
    val_term = (e.base_cost * 0.015 + e.live_threat * 0.50) if ctx.flags.use_target_value else 15.0
    score = val_term * hp_factor
    if e.is_building:
        score *= 0.20
    if e.already_lethal or e.est_raw_hp <= 0.0:
        score *= 0.10
    if e.tier == 0:
        score *= 1.35
    if (e.pending_control_mask & ControlBits.MIND_CONTROL) != 0:
        score *= 0.05
    score *= compute_turn_factor(ctx.flags, f, rw, e, special=True)
    return (score > 0.0), score


def score_control_channel_for_weapon(
    ctx: SolverContext, f: FriendSnap, e: EnemySnap, wi: int, pre_cv: Optional[CachedVerses]
) -> Tuple[bool, float]:
    if not ctx.flags.use_special_channels:
        return _score_special_ablation_nearest(ctx, f, e, wi)
    if wi < 0 or wi >= len(f.weapons):
        return False, -1.0
    rw = f.weapons[wi]
    if rw.warhead_id <= 0:
        return False, -1.0
    if e.is_in_air:
        if not rw.can_aa:
            return False, -1.0
    else:
        if not rw.can_ag:
            return False, -1.0
    if not is_enemy_in_resolved_weapon_range(ctx.range_params, f, rw, e):
        return False, -1.0
    cv = pre_cv if pre_cv is not None else ctx.verses.query(rw.warhead_id, e.armor_idx)
    if not cv.valid or not cv.passive_acquire or cv.verses <= 0.001:
        return False, -1.0

    eff_mask = rw.control_mask if rw.control_mask != ControlBits.NONE else f.profile_control_mask
    existing = e.control_status_mask | e.pending_control_mask
    if (eff_mask & ControlBits.ARMOR_SHRED) != 0:
        toughness = math.sqrt(max(100.0, e.real_raw_hp)) * 0.12
        base = (e.target_value * 1.2 + e.base_cost * 0.01) if ctx.flags.use_target_value else 15.0
        score = base * toughness
        if (existing & ControlBits.ARMOR_SHRED) != 0:
            score *= 0.25
    elif (eff_mask & ControlBits.FIREPOWER_DOWN) != 0:
        dps_w = e.live_threat * 1.15 if e.live_threat > 1.0 else 0.0
        cost_w = (e.base_cost * 0.008) if e.is_armed else (e.base_cost * 0.0005)
        score = (dps_w + cost_w) if ctx.flags.use_target_value else 15.0
        if (existing & ControlBits.FIREPOWER_DOWN) != 0:
            score *= 0.12
    else:
        score = (e.live_threat * 0.85 + e.base_cost * 0.012 + e.target_value * 0.6) if ctx.flags.use_target_value else 15.0
        if (eff_mask & ControlBits.EMP) != 0 and (existing & ControlBits.EMP) != 0:
            score *= 0.15
        elif (eff_mask & ControlBits.SPEED_DOWN) != 0 and (existing & ControlBits.SPEED_DOWN) != 0:
            score *= 0.20

    score *= (0.35 + 0.65 * e.health_ratio)
    if e.tier == 0:
        score *= 1.40
    elif e.is_building and not e.is_armed:
        score *= 0.10
    if e.is_hostage and e.is_armed and e.tier >= 2:
        score = max(score, e.live_threat * 0.45)
    if e.already_lethal or e.est_raw_hp <= 0.0:
        score *= 0.15
    score *= compute_turn_factor(ctx.flags, f, rw, e, special=True)
    return (score > 0.0), score


def score_temporal_channel_for_weapon(
    ctx: SolverContext, f: FriendSnap, e: EnemySnap, wi: int
) -> Tuple[bool, float]:
    if not ctx.flags.use_special_channels:
        return _score_special_ablation_nearest(ctx, f, e, wi)
    if wi < 0 or wi >= len(f.weapons) or not e.is_warpable:
        return False, -1.0
    rw = f.weapons[wi]
    if rw.warhead_id <= 0 or not rw.is_temporal:
        return False, -1.0
    if e.is_in_air:
        if not rw.can_aa:
            return False, -1.0
    else:
        if not rw.can_ag:
            return False, -1.0
    if not is_enemy_in_resolved_weapon_range(ctx.range_params, f, rw, e):
        return False, -1.0
    cv = ctx.verses.query(rw.warhead_id, e.armor_idx)
    if not cv.valid or not cv.passive_acquire or cv.verses <= 0.001:
        return False, -1.0

    warp_remain = max(10.0, float(e.warp_remaining))
    warp_rate = max(1.0, rw.base_volley_dmg) * effective_verses_for_score(ctx.flags, cv)
    score = (e.target_value * warp_rate * 100.0) / warp_remain
    if e.is_being_warped or e.pending_warp:
        score *= 1.35
    if e.tier == 0:
        score *= 1.50
    elif e.is_hostage and e.tier >= 2:
        score *= 0.05
    if e.already_lethal:
        score *= 0.35
    score *= compute_turn_factor(ctx.flags, f, rw, e, special=True)
    return (score > 0.0), score


def score_special_by_channel(ctx: SolverContext, f: FriendSnap, e: EnemySnap) -> Tuple[bool, float, int]:
    ch = f.active_channel
    if ch == ChannelBits.MIND_CONTROL:
        ok, s = score_mind_control_for_weapon(ctx, f, e, 0)
        return ok, s, 0
    if ch == ChannelBits.CONTROL:
        if not f.weapons:
            return False, -1.0, 0
        wi, cv = predict_dual_weapon_index(ctx.verses, f, e)
        if wi < 0:
            return False, -1.0, 0
        ok, s = score_control_channel_for_weapon(ctx, f, e, wi, cv)
        return ok, s, wi
    if ch == ChannelBits.TEMPORAL:
        ok, s = score_temporal_channel_for_weapon(ctx, f, e, 0)
        return ok, s, 0
    return False, -1.0, 0


def select_best_target_for_special_channel(
    ctx: SolverContext, f: FriendSnap, in_auto_cooldown: bool
) -> TargetChoiceResult:
    flags = ctx.flags
    res = TargetChoiceResult()
    cur_idx = f.cur_enemy_idx

    if cur_idx >= 0 and not f.cur_target_los_blocked:
        ok, s, wi = score_special_by_channel(ctx, f, ctx.enemies[cur_idx])
        if ok:
            res.cur_score = s
            res.cur_wpn_idx = wi
            res.cur_target_invalid = False
        else:
            res.cur_target_invalid = True
    else:
        res.cur_target_invalid = True

    if (
        flags.use_special_channels
        and f.active_channel == ChannelBits.MIND_CONTROL
        and f.infinite_mind_control
        and f.cur_control_nodes >= ctx.range_params.overload_safe_count
        and f.has_current_target
        and res.cur_target_invalid
    ):
        res.must_clear_current = True

    max_cands = K_FALLBACK_TOP_K if (f.needs_obstacle_fallback and flags.use_los_memo_fallback) else 1
    for e_idx in ctx.enemy_grid.iter_range(f.x, f.y, f.max_query_radius):
        if f.cur_target_los_blocked and e_idx == cur_idx:
            continue
        if f.is_enemy_los_memo_blocked(e_idx):
            res.los_memo_skips += 1
            continue
        ok, s, wi = score_special_by_channel(ctx, f, ctx.enemies[e_idx])
        if ok:
            _insert_top_k(res.cands, max_cands, TargetCand(e_idx, wi, s, 0.0))

    if not res.cands:
        return res

    if flags.use_anti_chatter and not res.cur_target_invalid and cur_idx >= 0 and res.cands[0].enemy_idx != cur_idx:
        cur_e = ctx.enemies[cur_idx]
        best_e = ctx.enemies[res.cands[0].enemy_idx]
        urgent = (best_e.tier == 0 and cur_e.tier > 0) or (cur_e.is_hostage and cur_e.tier >= 2 and not best_e.is_hostage)
        if not urgent:
            if in_auto_cooldown or res.cands[0].score < res.cur_score * K_HYSTERESIS_TIER1:
                res.cands = [TargetCand(cur_idx, res.cur_wpn_idx, res.cur_score, 0.0)]
    return res


def commit_special_channel_target(ctx: SolverContext, f: FriendSnap, enemy_idx: int, wi: int) -> None:
    if not ctx.flags.use_special_channels:
        return
    if enemy_idx < 0 or enemy_idx >= len(ctx.enemies):
        return
    e = ctx.enemies[enemy_idx]
    if f.active_channel == ChannelBits.MIND_CONTROL:
        e.pending_control_mask |= ControlBits.MIND_CONTROL
    elif f.active_channel == ChannelBits.CONTROL:
        mask = f.weapons[wi].control_mask if (0 <= wi < len(f.weapons)) else ControlBits.NONE
        if mask == ControlBits.NONE:
            mask = f.profile_control_mask
        e.pending_control_mask |= mask if mask != ControlBits.NONE else ControlBits.ARMOR_SHRED
    elif f.active_channel == ChannelBits.TEMPORAL:
        e.pending_warp = True


# ============================================================================
# Step 3 & Step 4: Full Pipeline RunSolveAndDispatch
# ============================================================================

class SolveCycleTelemetry:
    __slots__ = (
        "retargets", "engine_probes", "los_checks", "los_blocked",
        "los_memo_skips", "special_orders", "cease_fires", "budget_hit",
    )

    def __init__(self) -> None:
        self.retargets = 0
        self.engine_probes = 0
        self.los_checks = 0
        self.los_blocked = 0
        self.los_memo_skips = 0
        self.special_orders = 0
        self.cease_fires = 0
        self.budget_hit = False

    def try_probe(self) -> bool:
        if self.engine_probes >= K_MAX_ENGINE_PROBES_PER_CYCLE:
            self.budget_hit = True
            return False
        self.engine_probes += 1
        return True


def is_fire_error_acceptable(fe: int, is_moving: bool) -> bool:
    if fe in (FireError.OK, FireError.FACING, FireError.REARM, FireError.ROTATING, FireError.BUSY):
        return True
    if fe == FireError.CLOAKED:
        return not is_moving
    return False


def is_fire_error_hard_blocked(fe: int) -> bool:
    return fe in (FireError.RANGE, FireError.ILLEGAL, FireError.CANT)


def needs_range_recheck(fe: int) -> bool:
    return fe in (FireError.REARM, FireError.BUSY)


def resolve_native_weapon_index(f: FriendSnap, native_slot: int) -> int:
    if f.uses_passenger_weapon:
        return 0 if f.weapons else -1
    for i, w in enumerate(f.weapons):
        if w.slot_idx == native_slot:
            return i
    return -1


def run_solve_and_dispatch(
    ctx: SolverContext,
    current_frame: int,
    max_orders_per_frame: int,
    ops,
    record_auto_cooldown: bool = True,
    auto_cooldown_pad: int = 0,
) -> SolveCycleTelemetry:
    flags = ctx.flags
    tel = SolveCycleTelemetry()
    los_checks_this_cycle = 0
    lazy_los_checks = 0
    stagger_bucket = ((current_frame >> 2) % 3)

    for oi in ctx.friend_order:
        f = ctx.friends[oi]
        cur_idx = f.cur_enemy_idx
        is_direct = (f.active_channel == ChannelBits.DIRECT)

        if f.hard_locked:
            if cur_idx >= 0:
                if is_direct:
                    ok, s, dmg, wi = score_friend_vs_enemy_base(ctx, f, ctx.enemies[cur_idx], False)
                    if ok:
                        if is_severe_aoe_friendly_fire(ctx, f, cur_idx, wi, s):
                            ops.cease_fire(f)
                            tel.cease_fires += 1
                        else:
                            deduct_enemy_alloc_hp(flags, ctx.enemies[cur_idx], dmg)
                            if f.weapons[wi].is_aoe:
                                deduct_aoe_splash_alloc_hp(ctx, f.weapons[wi], cur_idx)
                else:
                    lock_wi = 0
                    if f.active_channel == ChannelBits.CONTROL:
                        pred_wi, _ = predict_dual_weapon_index(ctx.verses, f, ctx.enemies[cur_idx])
                        lock_wi = pred_wi if pred_wi >= 0 else 0
                    commit_special_channel_target(ctx, f, cur_idx, lock_wi)
            continue

        # Staggered lazy LOS probe on current target
        if (
            flags.use_los_memo_fallback
            and cur_idx >= 0
            and f.needs_obstacle_fallback
            and f.rearm_left == 0
            and not f.is_moving
            and not f.cur_target_los_blocked
            and lazy_los_checks < K_MAX_LAZY_LOS_CHECKS_PER_CYCLE
            and los_checks_this_cycle < K_MAX_LOS_CHECKS_PER_CYCLE
            and ((f.uid & 0xFF) % 3) == stagger_bucket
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

        in_cooldown = flags.use_anti_chatter and ctx.cooldowns.is_in_cooldown(f.uid, current_frame)
        choice = (
            select_best_target_for_friend(ctx, f, in_cooldown)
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
                    deduct_enemy_alloc_hp(flags, ctx.enemies[cur_idx], choice.cur_shot_dmg)
                    if f.weapons[choice.cur_wpn_idx].is_aoe:
                        deduct_aoe_splash_alloc_hp(ctx, f.weapons[choice.cur_wpn_idx], cur_idx)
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
                        heavy_exhausted = los_checks_this_cycle >= K_MAX_LOS_CHECKS_PER_CYCLE
                        unit_fair_cap = (
                            los_checks_this_cycle >= (K_MAX_LOS_CHECKS_PER_CYCLE // 2) and unit_heavy_los_used >= 1
                        )
                        if heavy_exhausted or unit_fair_cap:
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
                            re_ok, re_score, eff_shot_dmg = reevaluate_direct_candidate_for_weapon(
                                ctx, f, cand.enemy_idx, actual_wi, cand_e.already_lethal
                            )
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
                        heavy_exhausted = los_checks_this_cycle >= K_MAX_LOS_CHECKS_PER_CYCLE
                        unit_fair_cap = (
                            los_checks_this_cycle >= (K_MAX_LOS_CHECKS_PER_CYCLE // 2) and unit_heavy_los_used >= 1
                        )
                        if heavy_exhausted or unit_fair_cap:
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
                            if record_auto_cooldown and flags.use_anti_chatter:
                                ctx.cooldowns.record(f.uid, current_frame, auto_cooldown_pad)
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
                    deduct_enemy_alloc_hp(flags, ctx.enemies[committed_idx], committed_dmg)
                    if f.weapons[committed_wi].is_aoe:
                        deduct_aoe_splash_alloc_hp(ctx, f.weapons[committed_wi], committed_idx)
            else:
                commit_special_channel_target(ctx, f, committed_idx, committed_wi)

    return tel
