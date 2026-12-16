"""Faithful Python port of sim/sim_unit_db.h, sim/offline_ares_stub.cpp, and sim/sim_arena.cpp.

Includes:
  - Exact S1~S5 synthetic scenarios matching C++ sim_arena.cpp
  - S6~S8 targeted stress scenarios (Hostage Rescue, Unarmed Building Decoy, Slow-Turn + Close AOE)
  - Optional realistic hull/turret turning physics (enabled for S8 to measure anti-chatter/turn-factor impact)
"""

from __future__ import annotations

import math
import time
from dataclasses import dataclass
from typing import List, Optional, Tuple

from ablation_config import AblationFlags, FULL_V2_FLAGS
from solver_core import (
    AllySnap,
    ChannelBits,
    ControlBits,
    EnemySnap,
    FireError,
    FriendSnap,
    K_AOE_MIN_RADIUS_LEPTONS,
    K_DEFAULT_RANGE_MARGIN_LEPTONS,
    K_ELEV_LUT_SIZE,
    K_LEVEL_LEPTON_HEIGHT,
    K_PI,
    ResolvedWeapon,
    SolverContext,
    VersesTable,
    run_enemy_semantic_preprocess,
    run_solve_and_dispatch,
    sort_friend_shooters,
)

# ============================================================================
# Armor & Warhead IDs (exact match to offline_ares_stub.h)
# ============================================================================

K_ARMOR_INFANTRY = 1
K_ARMOR_LIGHT = 2
K_ARMOR_HEAVY = 3
K_ARMOR_BUILDING = 4
K_ARMOR_GARRISON = 5

K_WH_NONE = 0
K_WH_SA = 1
K_WH_SHOCK = 2
K_WH_AP = 3
K_WH_HEAVY_AP = 4
K_WH_ARTILLERY_HE = 5
K_WH_RIOT_GUN = 6
K_WH_RIOT_GRENADE = 7
K_WH_CRYO_SHRED = 8
K_WH_MIND_CONTROL = 9
K_WH_TEMPORAL = 10
K_WH_SUICIDE_BOMB = 11


def init_default_mo_verses_table() -> VersesTable:
    tbl = VersesTable()

    def set_row(wh: int, inf: float, light: float, heavy: float, bld: float, garr: float) -> None:
        tbl.set_verses(wh, K_ARMOR_INFANTRY, inf)
        tbl.set_verses(wh, K_ARMOR_LIGHT, light)
        tbl.set_verses(wh, K_ARMOR_HEAVY, heavy)
        tbl.set_verses(wh, K_ARMOR_BUILDING, bld)
        tbl.set_verses(wh, K_ARMOR_GARRISON, garr)

    set_row(K_WH_SA,           1.00, 0.35, 0.20, 0.25, 0.20)
    set_row(K_WH_SHOCK,        0.85, 0.90, 0.95, 0.65, 0.50)
    set_row(K_WH_AP,           0.25, 0.85, 1.10, 0.70, 0.60)
    set_row(K_WH_HEAVY_AP,     0.40, 0.95, 1.05, 0.85, 0.75)
    set_row(K_WH_ARTILLERY_HE, 0.90, 0.85, 0.85, 1.00, 0.90)
    set_row(K_WH_RIOT_GUN,     1.00, 0.45, 0.15, 0.20, 0.00)
    set_row(K_WH_RIOT_GRENADE, 0.80, 0.55, 0.35, 0.50, 1.50)
    set_row(K_WH_CRYO_SHRED,   1.00, 1.00, 1.00, 0.50, 0.00)
    set_row(K_WH_MIND_CONTROL, 1.00, 1.00, 1.00, 0.00, 0.00)
    set_row(K_WH_TEMPORAL,     1.00, 1.00, 1.00, 0.80, 0.00)
    set_row(K_WH_SUICIDE_BOMB, 1.00, 1.00, 1.00, 1.00, 1.00)
    return tbl


# ============================================================================
# Unit & Weapon Archetypes (exact match to sim_unit_db.h + 2 stress units)
# ============================================================================

@dataclass(frozen=True)
class SimWeaponArchetype:
    warhead_id: int
    damage: float
    rof: int
    min_range: int
    range_leptons: int
    splash_radius: int
    percent_at_max: float
    projectile_speed: int
    control_mask: int
    debuff_duration: int
    debuff_armor_mult: float
    can_ag: bool = True
    can_aa: bool = False
    affects_allies: bool = False
    is_arcing: bool = False
    subject_to_obstacles: bool = False
    is_mind_control: bool = False
    is_temporal: bool = False
    is_control_only: bool = False


@dataclass(frozen=True)
class SimUnitArchetype:
    name: str
    armor_idx: int
    max_hp: float
    cost: float
    speed: float
    static_threat_dps: float
    channel: int
    weapons: Tuple[SimWeaponArchetype, ...]
    has_turret: bool = True
    is_building: bool = False
    is_suicide: bool = False
    is_mind_controllable: bool = True
    is_warpable: bool = True
    damage_self: bool = False
    infinite_mind_control: bool = False
    max_control_nodes: int = 0
    is_turretless_slow_turn: bool = False
    turn_rate_raw_per_frame: int = 4096  # 16-bit DirStruct units/frame (only used when turn physics enabled)


UNIT_E2 = 0
UNIT_SHOCK = 1
UNIT_PANTHER = 2
UNIT_MAMMOTH = 3
UNIT_ARTY = 4
UNIT_DEMO = 5
UNIT_CRYO = 6
UNIT_MIND = 7
UNIT_CLEG = 8
UNIT_RIOT = 9
UNIT_GARRISON_BLD = 10
# Stress-suite extension units (only used in S7 / S8)
UNIT_UNARMED_BLD = 11
UNIT_SLOW_HEAVY_ARTY = 12

ARCHETYPES = {
    UNIT_E2: SimUnitArchetype(
        "E2", K_ARMOR_INFANTRY, 125.0, 100.0, 14.0, 24.0, ChannelBits.DIRECT,
        (SimWeaponArchetype(K_WH_SA, 16.0, 20, 0, 1280, 0, 1.0, 0, 0, 0, 1.0),),
        turn_rate_raw_per_frame=8192,
    ),
    UNIT_SHOCK: SimUnitArchetype(
        "SHOCK", K_ARMOR_INFANTRY, 280.0, 400.0, 13.0, 48.0, ChannelBits.DIRECT,
        (SimWeaponArchetype(K_WH_SHOCK, 85.0, 50, 0, 1408, 76, 0.5, 0, 0, 0, 1.0),),
        turn_rate_raw_per_frame=6144,
    ),
    UNIT_PANTHER: SimUnitArchetype(
        "PANTHER", K_ARMOR_HEAVY, 450.0, 900.0, 22.0, 95.0, ChannelBits.DIRECT,
        (SimWeaponArchetype(K_WH_AP, 180.0, 55, 0, 1664, 64, 0.5, 160, 0, 0, 1.0, subject_to_obstacles=True),),
        turn_rate_raw_per_frame=3200,
    ),
    UNIT_MAMMOTH: SimUnitArchetype(
        "MAMM", K_ARMOR_HEAVY, 950.0, 1750.0, 15.0, 145.0, ChannelBits.DIRECT,
        (SimWeaponArchetype(K_WH_HEAVY_AP, 260.0, 58, 0, 1792, 110, 0.4, 170, 0, 0, 1.0, subject_to_obstacles=True),),
        turn_rate_raw_per_frame=2400,
    ),
    UNIT_ARTY: SimUnitArchetype(
        "ARTY", K_ARMOR_LIGHT, 320.0, 1200.0, 13.0, 115.0, ChannelBits.DIRECT,
        (SimWeaponArchetype(K_WH_ARTILLERY_HE, 240.0, 85, 512, 2560, 420, 0.25, 95, 0, 0, 1.0,
                            affects_allies=True, is_arcing=True, subject_to_obstacles=True),),
        has_turret=False, damage_self=True, turn_rate_raw_per_frame=1200,
    ),
    UNIT_DEMO: SimUnitArchetype(
        "DEMO", K_ARMOR_LIGHT, 300.0, 1500.0, 28.0, 220.0, ChannelBits.DIRECT,
        (SimWeaponArchetype(K_WH_SUICIDE_BOMB, 650.0, 30, 0, 384, 512, 0.3, 0, 0, 0, 1.0, affects_allies=True),),
        is_suicide=True, is_mind_controllable=False, damage_self=True,
    ),
    UNIT_CRYO: SimUnitArchetype(
        "CRYO", K_ARMOR_LIGHT, 380.0, 1100.0, 20.0, 20.0, ChannelBits.CONTROL,
        (SimWeaponArchetype(K_WH_CRYO_SHRED, 5.0, 35, 0, 1792, 0, 1.0, 0,
                            ControlBits.ARMOR_SHRED | ControlBits.SPEED_DOWN, 90, 0.50, is_control_only=True),),
    ),
    UNIT_MIND: SimUnitArchetype(
        "MIND", K_ARMOR_LIGHT, 500.0, 1750.0, 16.0, 90.0, ChannelBits.MIND_CONTROL,
        (SimWeaponArchetype(K_WH_MIND_CONTROL, 1.0, 60, 0, 1920, 0, 1.0, 0,
                            ControlBits.MIND_CONTROL, 0, 1.0, is_mind_control=True, is_control_only=True),),
        is_mind_controllable=False, infinite_mind_control=True, max_control_nodes=3,
    ),
    UNIT_CLEG: SimUnitArchetype(
        "CLEG", K_ARMOR_INFANTRY, 220.0, 1500.0, 16.0, 75.0, ChannelBits.TEMPORAL,
        (SimWeaponArchetype(K_WH_TEMPORAL, 55.0, 20, 0, 1664, 0, 1.0, 0, 0, 0, 1.0,
                            is_temporal=True, is_control_only=True),),
    ),
    UNIT_RIOT: SimUnitArchetype(
        "RIOT", K_ARMOR_INFANTRY, 260.0, 450.0, 15.0, 42.0, ChannelBits.DIRECT,
        (
            SimWeaponArchetype(K_WH_RIOT_GUN, 45.0, 25, 0, 1408, 0, 1.0, 0, 0, 0, 1.0),
            SimWeaponArchetype(K_WH_RIOT_GRENADE, 80.0, 45, 0, 1408, 128, 0.5, 110, 0, 0, 1.0,
                               is_arcing=True, subject_to_obstacles=True),
        ),
    ),
    UNIT_GARRISON_BLD: SimUnitArchetype(
        "GARR_BLD", K_ARMOR_GARRISON, 1200.0, 800.0, 0.0, 65.0, ChannelBits.DIRECT,
        (SimWeaponArchetype(K_WH_SA, 48.0, 22, 0, 1664, 0, 1.0, 0, 0, 0, 1.0),),
        is_building=True, is_mind_controllable=False, is_warpable=False,
    ),
    # Unarmed high-HP decoy building (power plant / barracks) for S7_BuildingDecoy
    UNIT_UNARMED_BLD: SimUnitArchetype(
        "POWER_BLD", K_ARMOR_BUILDING, 1200.0, 800.0, 0.0, 0.0, ChannelBits.DIRECT,
        (),
        is_building=True, is_mind_controllable=False, is_warpable=False,
    ),
    # Slow-turning turretless heavy siege cannon (mirrors EMPR ROT=3 + heavy friendly-fire AOE) for S8
    UNIT_SLOW_HEAVY_ARTY: SimUnitArchetype(
        "NUWA_SIEGE", K_ARMOR_HEAVY, 750.0, 1600.0, 12.0, 155.0, ChannelBits.DIRECT,
        (SimWeaponArchetype(K_WH_ARTILLERY_HE, 290.0, 75, 256, 2200, 450, 0.28, 105, 0, 0, 1.0,
                            affects_allies=True, is_arcing=False, subject_to_obstacles=True),),
        has_turret=False, damage_self=True, is_turretless_slow_turn=True, turn_rate_raw_per_frame=680,
    ),
}


def build_resolved_weapon(w: SimWeaponArchetype, slot_idx: int) -> ResolvedWeapon:
    rw = ResolvedWeapon()
    rw.warhead_id = w.warhead_id
    rw.min_range = w.min_range
    margin = (w.range_leptons // 4) if w.range_leptons <= 384 else K_DEFAULT_RANGE_MARGIN_LEPTONS
    rw.eff_max_range = (w.range_leptons - margin) if w.range_leptons > margin else w.range_leptons
    rw.min_range_sq = rw.min_range * rw.min_range
    rw.eff_max_range_sq = rw.eff_max_range * rw.eff_max_range
    rw.splash_radius = w.splash_radius
    rw.splash_radius_sq = w.splash_radius * w.splash_radius
    rw.percent_at_max = w.percent_at_max
    rw.base_volley_dmg = w.damage
    rw.eff_rof = float(w.rof) if w.rof > 0 else 15.0
    rw.slot_idx = slot_idx
    rw.control_mask = w.control_mask
    rw.can_ag = w.can_ag
    rw.can_aa = w.can_aa
    rw.omni_fire = False
    rw.affects_allies = w.affects_allies
    rw.has_radiation = False
    rw.is_aoe = w.splash_radius >= K_AOE_MIN_RADIUS_LEPTONS
    rw.is_locomotor = False
    rw.is_arcing = w.is_arcing
    rw.subject_to_elevation = True
    rw.subject_to_obstacles = w.subject_to_obstacles
    rw.is_mind_control = w.is_mind_control
    rw.is_temporal = w.is_temporal
    rw.is_control_only = w.is_control_only
    return rw


# ============================================================================
# Simulation World Entities & Helpers
# ============================================================================

K_MAX_FRAMES = 3600
K_SOLVE_INTERVAL = 4


class SimUnit:
    __slots__ = (
        "uid", "kind", "team", "original_team", "x", "y", "cell_level",
        "facing_raw", "hp", "max_hp", "rearm", "target_idx", "target_wpn_idx",
        "master_unit_idx", "controlled_count", "armor_debuff_frames", "armor_mult",
        "speed_debuff_frames", "speed_mult", "warp_remaining", "being_warped", "alive",
    )

    def __init__(self, uid: int, kind: int, team: int, x: float, y: float, cell_level: int = 0) -> None:
        a = ARCHETYPES[kind]
        self.uid = uid
        self.kind = kind
        self.team = team
        self.original_team = team
        self.x = x
        self.y = y
        self.cell_level = cell_level
        # Blue faces East (0x4000), Red faces West (0xC000)
        self.facing_raw = 0x4000 if team == 0 else 0xC000
        self.hp = a.max_hp
        self.max_hp = a.max_hp
        self.rearm = 0
        self.target_idx = -1
        self.target_wpn_idx = 0
        self.master_unit_idx = -1
        self.controlled_count = 0
        self.armor_debuff_frames = 0
        self.armor_mult = 1.0
        self.speed_debuff_frames = 0
        self.speed_mult = 1.0
        self.warp_remaining = int(a.max_hp * 10.0)
        self.being_warped = False
        self.alive = True


class SimBullet:
    __slots__ = (
        "team", "shooter_idx", "target_idx", "warhead_id", "damage",
        "splash_radius", "percent_at_max", "affects_allies", "frames_left",
    )

    def __init__(
        self, team: int, shooter_idx: int, target_idx: int, wh_id: int,
        damage: float, splash_radius: int, pct_at_max: float, affects_allies: bool, frames_left: int
    ) -> None:
        self.team = team
        self.shooter_idx = shooter_idx
        self.target_idx = target_idx
        self.warhead_id = wh_id
        self.damage = damage
        self.splash_radius = splash_radius
        self.percent_at_max = pct_at_max
        self.affects_allies = affects_allies
        self.frames_left = frames_left


@dataclass
class CliffWall:
    enabled: bool = False
    x: float = 0.0
    y_min: float = 0.0
    y_max: float = 0.0


@dataclass
class ArenaResult:
    scenario_name: str
    suite: str                 # "core" (S1~S5) or "stress" (S6~S8)
    variant_key: str
    seed: int
    controlled_team: int
    own_won: bool
    draw: bool
    duration_frames: int
    own_init_cost: float
    opp_init_cost: float
    own_rem_cost: float
    opp_rem_cost: float
    net_econ: float
    own_total_dmg: float
    own_overkill_dmg: float
    overkill_pct: float
    own_ff_dmg: float
    own_retargets: int
    own_cease_fires: int
    own_los_checks: int
    own_los_blocked: int
    own_los_memo_skips: int
    own_hostages_rescued: int
    own_hostages_killed_by_own: int
    avg_solve_us: float


def _dist2d(x0: float, y0: float, x1: float, y1: float) -> float:
    return math.hypot(x1 - x0, y1 - y0)


def _segment_hits_cliff(c: CliffWall, x0: float, y0: float, x1: float, y1: float) -> bool:
    if not c.enabled:
        return False
    if (x0 < c.x and x1 < c.x) or (x0 > c.x and x1 > c.x):
        return False
    dx = x1 - x0
    if abs(dx) < 1e-6:
        return False
    t = (c.x - x0) / dx
    if t < 0.0 or t > 1.0:
        return False
    y_hit = y0 + t * (y1 - y0)
    return c.y_min <= y_hit <= c.y_max


def _desired_facing_raw(x0: float, y0: float, x1: float, y1: float) -> int:
    dx = x1 - x0
    dy = y1 - y0
    if dx * dx + dy * dy < 1.0:
        return 0
    rad = math.atan2(dx, -dy)
    raw = rad * (32768.0 / K_PI)
    if raw < 0.0:
        raw += 65536.0
    return int(raw) & 0xFFFF


def _angle_diff_raw(a: int, b: int) -> int:
    d = abs(a - b) & 0xFFFF
    return (65536 - d) if d > 32768 else d


def _step_facing_towards(cur: int, desired: int, rate: int) -> int:
    diff = (desired - cur) & 0xFFFF
    if diff == 0:
        return cur
    if diff <= 32768:
        return (cur + min(diff, rate)) & 0xFFFF
    else:
        ccw = 65536 - diff
        return (cur - min(ccw, rate)) & 0xFFFF


class ArenaWorld:
    def __init__(self, verses: VersesTable, flags: AblationFlags, seed: int, controlled_team: int, enable_turn_physics: bool = False) -> None:
        self.verses = verses
        self.flags = flags
        self.ctx = SolverContext(verses, flags)
        self.rng_state = (seed if seed != 0 else 1337) & 0xFFFFFFFF
        self.controlled_team = controlled_team
        self.enable_turn_physics = enable_turn_physics
        self.units: List[SimUnit] = []
        self.bullets: List[SimBullet] = []
        self.cliff = CliffWall()

        # Telemetry for controlled_team
        self.own_total_dmg = 0.0
        self.own_overkill_dmg = 0.0
        self.own_ff_dmg = 0.0
        self.own_retargets = 0
        self.own_cease_fires = 0
        self.own_los_checks = 0
        self.own_los_blocked = 0
        self.own_los_memo_skips = 0
        self.own_hostages_rescued = 0
        self.own_hostages_killed_by_own = 0
        self.solve_cycles = 0
        self.total_solve_us = 0.0

    def next_rand(self) -> int:
        x = self.rng_state
        x = (x ^ ((x << 13) & 0xFFFFFFFF)) & 0xFFFFFFFF
        x = (x ^ (x >> 17)) & 0xFFFFFFFF
        x = (x ^ ((x << 5) & 0xFFFFFFFF)) & 0xFFFFFFFF
        self.rng_state = x
        return x

    def rand_unit(self) -> float:
        return float(self.next_rand() & 0xFFFF) / 65535.0

    def add_unit(self, team: int, kind: int, x: float, y: float, cell_level: int = 0) -> int:
        idx = len(self.units)
        self.units.append(SimUnit(1000 + idx, kind, team, x, y, cell_level))
        return idx

    def query_verses_scalar(self, wh_id: int, armor_idx: int) -> float:
        cv = self.verses.query(wh_id, armor_idx)
        return cv.verses if (cv.valid and cv.verses > 0.0) else 0.0

    def pick_weapon(self, shooter: SimUnit, target: SimUnit) -> int:
        sa = ARCHETYPES[shooter.kind]
        if not sa.weapons:
            return -1
        if len(sa.weapons) == 1:
            return 0
        ta = ARCHETYPES[target.kind]
        if self.query_verses_scalar(sa.weapons[0].warhead_id, ta.armor_idx) <= 0.0001:
            return 1
        if self.query_verses_scalar(sa.weapons[1].warhead_id, ta.armor_idx) <= 0.0001:
            return 0
        return 0

    def release_mc_victims(self, master_idx: int) -> None:
        for u in self.units:
            if u.alive and u.master_unit_idx == master_idx:
                if u.original_team == self.controlled_team and u.team != self.controlled_team:
                    self.own_hostages_rescued += 1
                u.team = u.original_team
                u.master_unit_idx = -1
                u.target_idx = -1

    def kill_unit(self, idx: int, attacker_team: int = -1) -> None:
        u = self.units[idx]
        if not u.alive:
            return
        if (
            attacker_team == self.controlled_team
            and u.original_team == self.controlled_team
            and u.master_unit_idx >= 0
        ):
            self.own_hostages_killed_by_own += 1
        u.alive = False
        u.hp = 0.0
        u.target_idx = -1
        if 0 <= u.master_unit_idx < len(self.units):
            m = self.units[u.master_unit_idx]
            if m.controlled_count > 0:
                m.controlled_count -= 1
            u.master_unit_idx = -1
        if u.controlled_count > 0:
            self.release_mc_victims(idx)
            u.controlled_count = 0

    def apply_damage(self, attacker_team: int, victim_idx: int, wh_id: int, raw_dmg: float) -> None:
        v = self.units[victim_idx]
        if not v.alive or raw_dmg <= 0.0:
            return
        va = ARCHETYPES[v.kind]
        verses = self.query_verses_scalar(wh_id, va.armor_idx)
        if verses <= 0.0001:
            return
        eff_dmg = (raw_dmg * verses) / (v.armor_mult if v.armor_mult > 0.05 else 0.05)
        if eff_dmg <= 0.0:
            return

        if attacker_team == self.controlled_team:
            if v.team == self.controlled_team:
                self.own_ff_dmg += eff_dmg if eff_dmg < v.hp else v.hp
            else:
                self.own_total_dmg += eff_dmg
                if eff_dmg > v.hp:
                    self.own_overkill_dmg += (eff_dmg - v.hp)

        v.hp -= eff_dmg
        if v.hp <= 0.0:
            self.kill_unit(victim_idx, attacker_team)

    def detonate_payload(
        self, attacker_team: int, shooter_idx: int, center_idx: int,
        wh_id: int, dmg: float, splash_radius: int, pct_at_max: float, affects_allies: bool
    ) -> None:
        c = self.units[center_idx]
        cx, cy = c.x, c.y
        if c.alive:
            self.apply_damage(attacker_team, center_idx, wh_id, dmg)
        if splash_radius >= 32:
            inv_r = 1.0 / float(splash_radius)
            falloff_span = 1.0 - pct_at_max
            for i, u in enumerate(self.units):
                if i == center_idx or not u.alive:
                    continue
                if u.team == attacker_team and not affects_allies:
                    continue
                if i == shooter_idx and not ARCHETYPES[u.kind].damage_self:
                    continue
                d = _dist2d(cx, cy, u.x, u.y)
                if d <= float(splash_radius):
                    falloff = 1.0 - falloff_span * (d * inv_r)
                    self.apply_damage(attacker_team, i, wh_id, dmg * falloff)

    def spawn_bullet_or_instant(self, shooter_idx: int, target_idx: int, wpn_idx: int) -> None:
        s = self.units[shooter_idx]
        t = self.units[target_idx]
        sa = ARCHETYPES[s.kind]
        wp = sa.weapons[wpn_idx]
        s.rearm = wp.rof

        if sa.is_suicide:
            self.detonate_payload(s.team, shooter_idx, target_idx, wp.warhead_id, wp.damage,
                                  wp.splash_radius, wp.percent_at_max, wp.affects_allies)
            self.kill_unit(shooter_idx)
            return

        if wp.is_mind_control:
            ta = ARCHETYPES[t.kind]
            if ta.is_mind_controllable and t.master_unit_idx < 0 and t.team != s.team:
                t.team = s.team
                t.master_unit_idx = shooter_idx
                t.target_idx = -1
                s.controlled_count += 1
                if sa.infinite_mind_control and s.controlled_count > sa.max_control_nodes:
                    s.hp -= 110.0
                    if s.hp <= 0.0:
                        self.kill_unit(shooter_idx)
            return

        if wp.is_temporal:
            ta = ARCHETYPES[t.kind]
            if ta.is_warpable:
                v = self.query_verses_scalar(wp.warhead_id, ta.armor_idx)
                step = int(wp.damage * v * 2.5)
                t.being_warped = True
                t.warp_remaining -= step if step > 10 else 10
                if t.warp_remaining <= 0:
                    self.kill_unit(target_idx, s.team)
            return

        if wp.debuff_duration > 0:
            t.armor_debuff_frames = wp.debuff_duration
            t.armor_mult = wp.debuff_armor_mult
            t.speed_debuff_frames = wp.debuff_duration
            t.speed_mult = 0.50

        if wp.projectile_speed <= 0:
            self.detonate_payload(s.team, shooter_idx, target_idx, wp.warhead_id, wp.damage,
                                  wp.splash_radius, wp.percent_at_max, wp.affects_allies)
        else:
            d = _dist2d(s.x, s.y, t.x, t.y)
            flight = max(1, int(math.ceil(d / float(wp.projectile_speed))))
            self.bullets.append(
                SimBullet(s.team, shooter_idx, target_idx, wp.warhead_id, wp.damage,
                          wp.splash_radius, wp.percent_at_max, wp.affects_allies, flight)
            )


class _ArenaEngineOps:
    __slots__ = ("w", "enemy_to_unit")

    def __init__(self, w: ArenaWorld, enemy_to_unit: List[int]) -> None:
        self.w = w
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
                self.w.ctx.range_params.elev_bonus_arcing[elev_diff]
                if wp.is_arcing
                else self.w.ctx.range_params.elev_bonus_direct[elev_diff]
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
                self.w.ctx.range_params.elev_bonus_arcing[elev_diff]
                if wp.is_arcing
                else self.w.ctx.range_params.elev_bonus_direct[elev_diff]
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


def run_vanilla_nearest_ai(w: ArenaWorld, team: int) -> None:
    units = w.units
    for u in units:
        if not u.alive or u.team != team:
            continue
        ua = ARCHETYPES[u.kind]
        if not ua.weapons:
            continue
        if 0 <= u.target_idx < len(units) and units[u.target_idx].alive and units[u.target_idx].team != team:
            tw = ua.weapons[u.target_wpn_idx]
            tgt = units[u.target_idx]
            d = _dist2d(u.x, u.y, tgt.x, tgt.y)
            if d <= float(tw.range_leptons) + 256.0 and (
                not tw.subject_to_obstacles or not _segment_hits_cliff(w.cliff, u.x, u.y, tgt.x, tgt.y)
            ):
                continue

        best_idx = -1
        best_wpn = 0
        best_dist = 1e18
        for j, e in enumerate(units):
            if not e.alive or e.team == team:
                continue
            wi = w.pick_weapon(u, e)
            if wi < 0:
                continue
            wp = ua.weapons[wi]
            ea = ARCHETYPES[e.kind]
            if wp.is_mind_control and (not ea.is_mind_controllable or e.master_unit_idx >= 0):
                continue
            if wp.is_temporal and not ea.is_warpable:
                continue
            if w.query_verses_scalar(wp.warhead_id, ea.armor_idx) <= 0.001:
                continue
            d = _dist2d(u.x, u.y, e.x, e.y)
            if d < best_dist:
                best_dist = d
                best_idx = j
                best_wpn = wi
        if best_idx != u.target_idx and team == w.controlled_team and best_idx >= 0:
            w.own_retargets += 1
        u.target_idx = best_idx
        u.target_wpn_idx = best_wpn


def run_smart_fire_v2_for_team(w: ArenaWorld, team: int, frame: int) -> None:
    t0 = time.perf_counter()
    ctx = w.ctx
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
            al.target_value = a.cost * 0.01 + a.static_threat_dps * 0.35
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

    # Step 0b: In-flight bullet ledger
    if ctx.flags.use_inflight_ledger:
        for b in w.bullets:
            if 0 <= b.target_idx < n_units:
                e_idx = unit_to_enemy[b.target_idx]
                if e_idx >= 0:
                    cv = w.verses.query(b.warhead_id, ctx.enemies[e_idx].armor_idx)
                    if cv.valid and cv.verses > 0.0:
                        v_eff = cv.verses if ctx.flags.use_verses_counter else 1.0
                        ctx.enemies[e_idx].incoming_raw_dmg += b.damage * v_eff

    # Step 1
    run_enemy_semantic_preprocess(ctx)

    # Step 2: Build shooters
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
        f.is_ready_soon = u.rearm <= 10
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

    sort_friend_shooters(ctx)
    ops = _ArenaEngineOps(w, enemy_to_unit)
    tel = run_solve_and_dispatch(ctx, frame, 64, ops)

    dt_us = (time.perf_counter() - t0) * 1e6
    w.solve_cycles += 1
    w.total_solve_us += dt_us
    w.own_retargets += tel.retargets
    w.own_cease_fires += tel.cease_fires
    w.own_los_checks += tel.los_checks
    w.own_los_blocked += tel.los_blocked
    w.own_los_memo_skips += tel.los_memo_skips


# ============================================================================
# Scenarios: S1~S5 (Exact C++ Core Suite) + S6~S8 (Targeted Stress Suite)
# ============================================================================

@dataclass(frozen=True)
class ScenarioSpec:
    idx: int
    name: str
    cn_title: str
    suite: str             # "core" or "stress"
    symmetric: bool        # True => supports Blue/Red side swap
    enable_turn_physics: bool = False


SCENARIOS: List[ScenarioSpec] = [
    ScenarioSpec(0, "S1_ArmorSkirmish", "S1 装甲会战", "core", True, False),
    ScenarioSpec(1, "S2_MixedArms_AOE", "S2 合成军团+重炮AOE", "core", True, False),
    ScenarioSpec(2, "S3_SuicideRush", "S3 自爆卡车冲锋", "core", False, False),
    ScenarioSpec(3, "S4_SpecialSynergy", "S4 特种三通道协同", "core", False, False),
    ScenarioSpec(4, "S5_CliffStandoff", "S5 悬崖高低地对峙", "core", True, False),
    ScenarioSpec(5, "S6_HostageRescue", "S6 残血心控人质解救", "stress", False, False),
    ScenarioSpec(6, "S7_ArmorCounter_Bld", "S7 异甲克制+残血建筑干扰", "stress", False, False),
    ScenarioSpec(7, "S8_MeleeFF_SlowTurn", "S8 贴身绞肉重炮友伤+慢转向", "stress", True, True),
]


def setup_scenario(w: ArenaWorld, scenario_idx: int) -> None:
    def jit() -> float:
        return (w.rand_unit() - 0.5) * 32.0

    if scenario_idx == 0:  # S1_ArmorSkirmish
        for i in range(12):
            y = 1000.0 + (i % 6) * 140.0 + jit()
            dx = (i // 6) * 160.0
            w.add_unit(0, UNIT_PANTHER, 1200.0 - dx + jit(), y)
            w.add_unit(1, UNIT_PANTHER, 2650.0 + dx + jit(), y)
        for i in range(6):
            y = 1050.0 + i * 140.0 + jit()
            w.add_unit(0, UNIT_MAMMOTH, 1380.0 + jit(), y)
            w.add_unit(1, UNIT_MAMMOTH, 2470.0 + jit(), y)

    elif scenario_idx == 1:  # S2_MixedArms_AOE
        for i in range(14):
            y = 950.0 + (i % 7) * 110.0 + jit()
            dx = (i // 7) * 90.0
            w.add_unit(0, UNIT_E2, 1650.0 - dx + jit(), y)
            w.add_unit(1, UNIT_E2, 2250.0 + dx + jit(), y)
        for i in range(8):
            y = 1000.0 + i * 110.0 + jit()
            w.add_unit(0, UNIT_SHOCK, 1480.0 + jit(), y)
            w.add_unit(1, UNIT_SHOCK, 2420.0 + jit(), y)
        for i in range(8):
            y = 1000.0 + i * 110.0 + jit()
            w.add_unit(0, UNIT_PANTHER, 1320.0 + jit(), y)
            w.add_unit(1, UNIT_PANTHER, 2580.0 + jit(), y)
        for i in range(3):
            y = 1150.0 + i * 240.0 + jit()
            w.add_unit(0, UNIT_ARTY, 850.0 + jit(), y)
            w.add_unit(1, UNIT_ARTY, 3050.0 + jit(), y)

    elif scenario_idx == 2:  # S3_SuicideRush
        for i in range(12):
            y = 1000.0 + (i % 6) * 140.0 + jit()
            dx = (i // 6) * 140.0
            w.add_unit(0, UNIT_PANTHER, 1200.0 - dx + jit(), y)
        for i in range(6):
            w.add_unit(0, UNIT_SHOCK, 1350.0 + jit(), 1050.0 + i * 130.0 + jit())
        for i in range(10):
            y = 1020.0 + (i % 5) * 160.0 + jit()
            dx = (i // 5) * 150.0
            w.add_unit(1, UNIT_PANTHER, 2350.0 + dx + jit(), y)
        for i in range(5):
            w.add_unit(1, UNIT_DEMO, 2650.0 + jit(), 1050.0 + i * 155.0 + jit())

    elif scenario_idx == 3:  # S4_SpecialSynergy
        for i in range(8):
            w.add_unit(0, UNIT_PANTHER, 1250.0 + jit(), 1000.0 + i * 110.0 + jit())
        w.add_unit(0, UNIT_CRYO, 1120.0, 1200.0)
        w.add_unit(0, UNIT_CRYO, 1120.0, 1550.0)
        w.add_unit(0, UNIT_MIND, 1080.0, 1320.0)
        w.add_unit(0, UNIT_MIND, 1080.0, 1460.0)
        w.add_unit(0, UNIT_CLEG, 1150.0, 1100.0)
        w.add_unit(0, UNIT_CLEG, 1150.0, 1650.0)
        for i in range(6):
            w.add_unit(1, UNIT_MAMMOTH, 2450.0 + jit(), 1020.0 + i * 145.0 + jit())
        for i in range(8):
            w.add_unit(1, UNIT_PANTHER, 2620.0 + jit(), 1000.0 + i * 110.0 + jit())

    elif scenario_idx == 4:  # S5_CliffStandoff
        w.cliff = CliffWall(True, 1950.0, 1150.0, 1650.0)
        for i in range(10):
            y = 920.0 + i * 105.0 + jit()
            w.add_unit(0, UNIT_PANTHER, 1320.0 + jit(), y, 2)
            w.add_unit(1, UNIT_PANTHER, 2580.0 + jit(), y, 0)
        for i in range(4):
            y = 1000.0 + i * 250.0 + jit()
            w.add_unit(0, UNIT_MAMMOTH, 1180.0 + jit(), y, 2)
            w.add_unit(1, UNIT_MAMMOTH, 2720.0 + jit(), y, 0)

    elif scenario_idx == 5:  # S6_HostageRescue (wounded high-value hostages tempting Lanchester focus!)
        # Blue attacking force
        for i in range(10):
            w.add_unit(0, UNIT_PANTHER, 1220.0 - (i // 5) * 140.0 + jit(), 980.0 + (i % 5) * 150.0 + jit())
        for i in range(6):
            w.add_unit(0, UNIT_SHOCK, 1360.0 + jit(), 1010.0 + i * 125.0 + jit())
        # Red Masterminds positioned behind mind-controlled Blue Mammoths (hostages!)
        master_indices = []
        for i in range(3):
            y = 1080.0 + i * 220.0 + jit()
            m_idx = w.add_unit(1, UNIT_MIND, 2480.0 + jit(), y)
            master_indices.append(m_idx)
        # 3 wounded Blue Mammoths (420 HP -> super tempting to Lanchester without hostage Tier 2 protection!)
        for i, m_idx in enumerate(master_indices):
            y = 1080.0 + i * 220.0 + jit()
            h_idx = w.add_unit(1, UNIT_MAMMOTH, 2060.0 + jit(), y)
            h = w.units[h_idx]
            h.hp = 420.0
            h.original_team = 0
            h.master_unit_idx = m_idx
            w.units[m_idx].controlled_count += 1
        # Red escorting Panthers
        for i in range(8):
            w.add_unit(1, UNIT_PANTHER, 2660.0 + (i // 4) * 140.0 + jit(), 1000.0 + (i % 4) * 175.0 + jit())

    elif scenario_idx == 6:  # S7_ArmorCounter_Bld (equal-value mixed infantry/heavy armor + wounded unarmed buildings)
        # Blue mixed specialists: anti-infantry E2/RIOT + anti-armor PANTHER
        for i in range(16):
            w.add_unit(0, UNIT_E2, 1480.0 - (i // 8) * 85.0 + jit(), 940.0 + (i % 8) * 95.0 + jit())
        for i in range(8):
            w.add_unit(0, UNIT_RIOT, 1340.0 + jit(), 960.0 + i * 95.0 + jit())
        for i in range(10):
            w.add_unit(0, UNIT_PANTHER, 1200.0 - (i // 5) * 130.0 + jit(), 980.0 + (i % 5) * 145.0 + jit())
        # Red mix: high-value Infantry-armor units (SHOCK & CLEG) + Heavy-armor tanks (PANTHER & MAMMOTH)
        # Plus 6 wounded high-cost unarmed decoy buildings (350 HP) tempting non-Tier2 shooters!
        for i in range(6):
            b_idx = w.add_unit(1, UNIT_UNARMED_BLD, 2080.0 + jit(), 960.0 + i * 125.0 + jit())
            w.units[b_idx].hp = 320.0
        for i in range(10):
            w.add_unit(1, UNIT_SHOCK, 2240.0 + (i // 5) * 90.0 + jit(), 980.0 + (i % 5) * 145.0 + jit())
        for i in range(4):
            w.add_unit(1, UNIT_CLEG, 2360.0 + jit(), 1040.0 + i * 165.0 + jit())
        for i in range(8):
            w.add_unit(1, UNIT_PANTHER, 2480.0 + (i // 4) * 130.0 + jit(), 980.0 + (i % 4) * 180.0 + jit())
        for i in range(3):
            w.add_unit(1, UNIT_MAMMOTH, 2640.0 + jit(), 1080.0 + i * 200.0 + jit())

    elif scenario_idx == 7:  # S8_MeleeFF_SlowTurn (close-quarters frontline brawl + rear slow-turn heavy AOE siege)
        # Frontline units start tightly interlocked (<200 leptons apart, well inside 450-lepton siege splash!)
        for i in range(8):
            y = 960.0 + i * 105.0 + jit()
            w.add_unit(0, UNIT_E2, 1900.0 + jit(), y)
            w.add_unit(1, UNIT_E2, 2020.0 + jit(), y)
        for i in range(6):
            y = 990.0 + i * 135.0 + jit()
            w.add_unit(0, UNIT_SHOCK, 1800.0 + jit(), y)
            w.add_unit(1, UNIT_SHOCK, 2120.0 + jit(), y)
        for i in range(6):
            y = 990.0 + i * 135.0 + jit()
            w.add_unit(0, UNIT_MAMMOTH, 1720.0 + jit(), y)
            w.add_unit(1, UNIT_MAMMOTH, 2200.0 + jit(), y)
        # Rear slow-turning heavy AOE siege guns (TurretlessSlowTurn=True, affects_allies=True)
        for i in range(4):
            y = 1020.0 + i * 190.0 + jit()
            w.add_unit(0, UNIT_SLOW_HEAVY_ARTY, 1020.0 + jit(), y)
            w.add_unit(1, UNIT_SLOW_HEAVY_ARTY, 2900.0 + jit(), y)


def run_arena_scenario(
    spec: ScenarioSpec,
    variant_key: str,
    flags: AblationFlags,
    seed: int,
    controlled_team: int = 0,
) -> ArenaResult:
    verses = init_default_mo_verses_table()
    own_team = 1 if controlled_team == 1 else 0
    opp_team = 1 - own_team

    w = ArenaWorld(verses, flags, seed, own_team, enable_turn_physics=spec.enable_turn_physics)
    setup_scenario(w, spec.idx)

    own_init_cost = 0.0
    opp_init_cost = 0.0
    for u in w.units:
        c = ARCHETYPES[u.kind].cost
        if u.team == own_team:
            own_init_cost += c
        else:
            opp_init_cost += c

    final_frame = K_MAX_FRAMES
    units = w.units
    n_units = len(units)

    for frame in range(K_MAX_FRAMES):
        own_alive = 0
        opp_alive = 0
        own_armed_alive = 0
        opp_armed_alive = 0
        for u in units:
            if not u.alive:
                continue
            armed = len(ARCHETYPES[u.kind].weapons) > 0
            if u.team == own_team:
                own_alive += 1
                if armed:
                    own_armed_alive += 1
            else:
                opp_alive += 1
                if armed:
                    opp_armed_alive += 1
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

        if own_alive == 0 or opp_alive == 0 or (own_armed_alive == 0 and opp_armed_alive == 0):
            final_frame = frame
            break

        # Step in-flight bullets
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

        # Target acquisition every 4 frames
        if (frame % K_SOLVE_INTERVAL) == 0:
            if flags.vanilla_nearest:
                run_vanilla_nearest_ai(w, own_team)
            else:
                for u in units:
                    if u.alive and u.team == own_team and u.target_idx >= 0:
                        if not units[u.target_idx].alive or units[u.target_idx].team == own_team:
                            u.target_idx = -1
                run_smart_fire_v2_for_team(w, own_team, frame)
            run_vanilla_nearest_ai(w, opp_team)

        # Attack-Move, Turning & Firing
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
                    w.ctx.range_params.elev_bonus_arcing[elev_diff]
                    if wp.is_arcing
                    else w.ctx.range_params.elev_bonus_direct[elev_diff]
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

    own_rem_cost = 0.0
    opp_rem_cost = 0.0
    own_alive_end = 0
    opp_alive_end = 0
    for u in units:
        if not u.alive:
            continue
        c = ARCHETYPES[u.kind].cost
        if u.team == own_team:
            own_alive_end += 1
            own_rem_cost += c
        else:
            opp_alive_end += 1
            opp_rem_cost += c

    own_won = (own_alive_end > 0 and opp_alive_end == 0)
    draw = (own_alive_end > 0 and opp_alive_end > 0) or (own_alive_end == 0 and opp_alive_end == 0)
    ok_pct = (100.0 * w.own_overkill_dmg / w.own_total_dmg) if w.own_total_dmg > 1.0 else 0.0
    avg_us = (w.total_solve_us / w.solve_cycles) if w.solve_cycles > 0 else 0.0

    return ArenaResult(
        scenario_name=spec.name,
        suite=spec.suite,
        variant_key=variant_key,
        seed=seed,
        controlled_team=own_team,
        own_won=own_won,
        draw=draw,
        duration_frames=final_frame,
        own_init_cost=own_init_cost,
        opp_init_cost=opp_init_cost,
        own_rem_cost=own_rem_cost,
        opp_rem_cost=opp_rem_cost,
        net_econ=own_rem_cost - opp_rem_cost,
        own_total_dmg=w.own_total_dmg,
        own_overkill_dmg=w.own_overkill_dmg,
        overkill_pct=ok_pct,
        own_ff_dmg=w.own_ff_dmg,
        own_retargets=w.own_retargets,
        own_cease_fires=w.own_cease_fires,
        own_los_checks=w.own_los_checks,
        own_los_blocked=w.own_los_blocked,
        own_los_memo_skips=w.own_los_memo_skips,
        own_hostages_rescued=w.own_hostages_rescued,
        own_hostages_killed_by_own=w.own_hostages_killed_by_own,
        avg_solve_us=avg_us,
    )
