"""Realistic MO 3.3.6 Combat Arena Suite (R1~R4).

Standalone realistic simulator built under `experiments/ablation/` without modifying
the committed `sim_arena.py` / `solver_core.py` baseline.

Key realistic MO 3.3.6 combat mechanics added:
  1. Single-target mobile repair vehicles ("Medic/Repair Vehicles"):
     - `REPAIR_IFV` (aligned with MO 3.3.6 Engineer-loaded Stinger / Stryker IFV):
       HP=320, Cost=900, Range=1152 leptons (4.5 cells), Heal=+50 HP/shot, ROF=75f,
       stackable multi-medic repair, follows friendly armor safely from the rear.
     - `REPAIR_DRONE` (exact MO 3.3.6 Wiki Repair Drone stats):
       HP=280, Cost=800, Range=1536 leptons (6.0 cells), Heal=+50 HP/shot, ROF=80f.
  2. Enemy/Player-style wounded-unit Retreat Micro AI:
     - High-value units (Cost >= 800) below 38% HP pull back toward rear repair
       vehicles / safe zone to get healed back above 72% HP before re-engaging!
     - OpportunityFire tanks can keep firing while retreating; makes "killing vs
       wounding" drastically different from static stand-and-shoot tests.
  3. Full Turret & Hull Rotation Physics (`turret_facing_raw` + per-unit ROT):
     - Every unit (turreted & turretless) physically rotates its turret or hull
       toward its assigned target at realistic MO turn speeds and can ONLY fire
       once aligned within aiming tolerance.
  4. Artillery `Inaccurate` scatter:
     - Optional realistic landing offset for siege/artillery projectiles.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from typing import Callable, Dict, List, Optional, Tuple

from sim_arena import (
    ARCHETYPES,
    K_ARMOR_HEAVY,
    K_ARMOR_INFANTRY,
    K_ARMOR_LIGHT,
    K_MAX_FRAMES,
    K_SOLVE_INTERVAL,
    K_WH_AP,
    K_WH_ARTILLERY_HE,
    K_WH_HEAVY_AP,
    K_WH_SA,
    K_WH_SHOCK,
    SimUnitArchetype,
    SimWeaponArchetype,
    UNIT_ARTY,
    UNIT_E2,
    UNIT_MAMMOTH,
    UNIT_PANTHER,
    UNIT_SHOCK,
    UNIT_SLOW_HEAVY_ARTY,
    _angle_diff_raw,
    _desired_facing_raw,
    _dist2d,
    _step_facing_towards,
    build_resolved_weapon,
    init_default_mo_verses_table,
)
from solver_core import ChannelBits, VersesTable

# ============================================================================
# Realistic Archetypes Extension (keeps sim_arena.ARCHETYPES untouched)
# ============================================================================

UNIT_REPAIR_IFV = 101      # Engineer-loaded IFV / Stinger repair vehicle (+50 HP / 75f / 4.5 cells)
UNIT_REPAIR_DRONE = 102    # Soviet Repair Drone (+50 HP / 80f / 6.0 cells, MO 3.3.6 Wiki exact)
UNIT_HEAVY_TANK_SLOW = 103 # Heavy turreted tank with slow turret ROT (e.g. Apocalypse/Mammoth-class turret lag)

@dataclass(frozen=True)
class RealisticUnitExt:
    is_healer: bool = False
    heal_amount: float = 0.0
    heal_range: int = 0
    heal_rof: int = 75
    turret_rot_per_frame: int = 2600   # 16-bit raw DirStruct units/frame (65536 = 360 deg)
    hull_rot_per_frame: int = 2400
    opportunity_fire: bool = False     # Can fire while moving/retreating (MO OpportunityFire=yes)
    can_retreat_micro: bool = False    # High-value unit that human players pull back when wounded
    inaccurate_scatter: float = 0.0    # Max random landing scatter radius in leptons


REAL_ARCHETYPES: Dict[int, SimUnitArchetype] = dict(ARCHETYPES)
REAL_ARCHETYPES[UNIT_REPAIR_IFV] = SimUnitArchetype(
    "REP_IFV", K_ARMOR_LIGHT, 320.0, 900.0, 22.0, 55.0, ChannelBits.DIRECT,
    (), has_turret=True, turn_rate_raw_per_frame=3600,
)
REAL_ARCHETYPES[UNIT_REPAIR_DRONE] = SimUnitArchetype(
    "REP_DRONE", K_ARMOR_LIGHT, 280.0, 800.0, 24.0, 50.0, ChannelBits.DIRECT,
    (), has_turret=True, turn_rate_raw_per_frame=4096,
)
# Slow-turret heavy main battle tank (mirrors slow heavy turrets in MO 3.3.6)
REAL_ARCHETYPES[UNIT_HEAVY_TANK_SLOW] = SimUnitArchetype(
    "APOC_SLOW", K_ARMOR_HEAVY, 900.0, 1700.0, 15.0, 145.0, ChannelBits.DIRECT,
    (SimWeaponArchetype(K_WH_HEAVY_AP, 260.0, 58, 0, 1792, 110, 0.4, 170, 0, 0, 1.0, subject_to_obstacles=True),),
    has_turret=True, turn_rate_raw_per_frame=1100,
)

# Realistic per-kind physics & behavior metadata
UNIT_EXT: Dict[int, RealisticUnitExt] = {
    UNIT_E2: RealisticUnitExt(
        turret_rot_per_frame=8192, hull_rot_per_frame=8192,
        opportunity_fire=False, can_retreat_micro=False,
    ),
    UNIT_SHOCK: RealisticUnitExt(
        turret_rot_per_frame=6144, hull_rot_per_frame=6144,
        opportunity_fire=False, can_retreat_micro=False,
    ),
    UNIT_PANTHER: RealisticUnitExt(
        turret_rot_per_frame=2400, hull_rot_per_frame=2600,
        opportunity_fire=True, can_retreat_micro=True,
    ),
    UNIT_MAMMOTH: RealisticUnitExt(
        turret_rot_per_frame=1300, hull_rot_per_frame=1600,
        opportunity_fire=True, can_retreat_micro=True,
    ),
    UNIT_HEAVY_TANK_SLOW: RealisticUnitExt(
        turret_rot_per_frame=950, hull_rot_per_frame=1400,
        opportunity_fire=True, can_retreat_micro=True,
    ),
    UNIT_ARTY: RealisticUnitExt(
        turret_rot_per_frame=1050, hull_rot_per_frame=1050,
        opportunity_fire=False, can_retreat_micro=True,
        inaccurate_scatter=140.0,
    ),
    UNIT_SLOW_HEAVY_ARTY: RealisticUnitExt(
        turret_rot_per_frame=680, hull_rot_per_frame=680,
        opportunity_fire=False, can_retreat_micro=True,
        inaccurate_scatter=150.0,
    ),
    UNIT_REPAIR_IFV: RealisticUnitExt(
        is_healer=True, heal_amount=50.0, heal_range=1152, heal_rof=75,
        turret_rot_per_frame=4096, hull_rot_per_frame=3200,
        opportunity_fire=False, can_retreat_micro=True,
    ),
    UNIT_REPAIR_DRONE: RealisticUnitExt(
        is_healer=True, heal_amount=50.0, heal_range=1536, heal_rof=80,
        turret_rot_per_frame=4096, hull_rot_per_frame=3600,
        opportunity_fire=False, can_retreat_micro=True,
    ),
}

DEFAULT_EXT = RealisticUnitExt()


def get_unit_ext(kind: int) -> RealisticUnitExt:
    return UNIT_EXT.get(kind, DEFAULT_EXT)


# ============================================================================
# Realistic World State
# ============================================================================

class RealUnit:
    __slots__ = (
        "uid", "kind", "team", "original_team", "x", "y", "home_x", "home_y",
        "cell_level", "facing_raw", "turret_facing_raw", "hp", "max_hp",
        "rearm", "target_idx", "target_wpn_idx", "master_unit_idx",
        "controlled_count", "armor_debuff_frames", "armor_mult",
        "speed_debuff_frames", "speed_mult", "warp_remaining", "being_warped",
        "alive", "is_retreating", "retreat_cd", "total_healed_received",
        "heals_performed", "retreats_triggered", "survived_after_retreat",
    )

    def __init__(self, uid: int, kind: int, team: int, x: float, y: float, cell_level: int = 0) -> None:
        a = REAL_ARCHETYPES[kind]
        self.uid = uid
        self.kind = kind
        self.team = team
        self.original_team = team
        self.x = x
        self.y = y
        self.home_x = x
        self.home_y = y
        self.cell_level = cell_level
        init_dir = 0x4000 if team == 0 else 0xC000
        self.facing_raw = init_dir
        self.turret_facing_raw = init_dir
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
        self.is_retreating = False
        self.retreat_cd = 0
        self.total_healed_received = 0.0
        self.heals_performed = 0
        self.retreats_triggered = 0
        self.survived_after_retreat = False


class RealBullet:
    __slots__ = (
        "team", "shooter_idx", "target_idx", "warhead_id", "damage",
        "splash_radius", "percent_at_max", "affects_allies", "frames_left",
        "impact_offset_x", "impact_offset_y", "is_inaccurate",
    )

    def __init__(
        self, team: int, shooter_idx: int, target_idx: int, wh_id: int,
        damage: float, splash_radius: int, pct_at_max: float, affects_allies: bool,
        frames_left: int, impact_offset_x: float = 0.0, impact_offset_y: float = 0.0,
        is_inaccurate: bool = False,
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
        self.impact_offset_x = impact_offset_x
        self.impact_offset_y = impact_offset_y
        self.is_inaccurate = is_inaccurate


@dataclass(frozen=True)
class RealisticScenarioSpec:
    idx: int
    name: str
    cn_title: str
    symmetric: bool
    enable_healers: bool
    enable_retreat_micro: bool
    enable_turret_physics: bool
    enable_scatter: bool
    retreat_hp_enter: float = 0.38
    retreat_hp_exit: float = 0.72
    retreat_teams: Tuple[int, ...] = (0, 1)  # Which teams use retreat micro


REALISTIC_SCENARIOS: List[RealisticScenarioSpec] = [
    RealisticScenarioSpec(
        0, "R1_MedicArmoredPush", "R1 奶妈车+残血拉扯装甲战",
        symmetric=True, enable_healers=True, enable_retreat_micro=True,
        enable_turret_physics=True, enable_scatter=False,
    ),
    RealisticScenarioSpec(
        1, "R2_TurretRotationChaos", "R2 多向包夹+真实炮塔转向",
        symmetric=True, enable_healers=False, enable_retreat_micro=False,
        enable_turret_physics=True, enable_scatter=False,
    ),
    RealisticScenarioSpec(
        2, "R3_ArtilleryExecuteVsFF", "R3 重炮斩杀与友伤博弈(含拉扯+奶妈)",
        symmetric=True, enable_healers=True, enable_retreat_micro=True,
        enable_turret_physics=True, enable_scatter=True,
        retreat_hp_enter=0.42, retreat_hp_exit=0.68,
    ),
    RealisticScenarioSpec(
        3, "R4_FullRealisticChaos", "R4 全拟真混战(奶妈+拉扯+炮塔+散射)",
        symmetric=True, enable_healers=True, enable_retreat_micro=True,
        enable_turret_physics=True, enable_scatter=True,
        retreat_hp_enter=0.40, retreat_hp_exit=0.68,
    ),
]


class RealisticWorld:
    def __init__(self, seed: int, spec: RealisticScenarioSpec) -> None:
        self.rng_state: int = seed if seed != 0 else 1337
        self.spec = spec
        self.verses: VersesTable = init_default_mo_verses_table()
        self.units: List[RealUnit] = []
        self.bullets: List[RealBullet] = []
        self.next_uid: int = 1

        # Telemetry per team [team0, team1]
        self.ff_damage: List[float] = [0.0, 0.0]
        self.ff_kills: List[int] = [0, 0]
        self.total_heals: List[float] = [0.0, 0.0]
        self.heal_casts: List[int] = [0, 0]
        self.retreats_started: List[int] = [0, 0]
        self.retreats_recovered: List[int] = [0, 0]
        self.shots_fired: List[int] = [0, 0]
        self.turret_wait_frames: List[int] = [0, 0]
        self.retargets: List[int] = [0, 0]
        self.cease_fires: List[int] = [0, 0]
        self.overkill_dmg: List[float] = [0.0, 0.0]

    def rand_u32(self) -> int:
        x = self.rng_state & 0xFFFFFFFF
        x ^= (x << 13) & 0xFFFFFFFF
        x ^= (x >> 17) & 0xFFFFFFFF
        x ^= (x << 5) & 0xFFFFFFFF
        self.rng_state = x
        return x

    def rand_unit(self) -> float:
        return (self.rand_u32() & 0xFFFFFF) / float(0x1000000)

    def add_unit(self, team: int, kind: int, x: float, y: float,
                 init_turret_facing: Optional[int] = None) -> int:
        idx = len(self.units)
        u = RealUnit(self.next_uid, kind, team, x, y)
        if init_turret_facing is not None:
            u.turret_facing_raw = init_turret_facing & 0xFFFF
            if not REAL_ARCHETYPES[kind].has_turret:
                u.facing_raw = u.turret_facing_raw
        self.next_uid += 1
        self.units.append(u)
        return idx

    def count_alive(self, team: int) -> int:
        return sum(1 for u in self.units if u.alive and u.team == team)

    def count_combat_alive(self, team: int) -> int:
        return sum(
            1 for u in self.units
            if u.alive and u.team == team and len(REAL_ARCHETYPES[u.kind].weapons) > 0
        )

    def surviving_value(self, team: int) -> float:
        total = 0.0
        for u in self.units:
            if u.alive and u.team == team:
                a = REAL_ARCHETYPES[u.kind]
                hp_frac = max(0.0, min(1.0, u.hp / a.max_hp))
                total += a.cost * (0.4 + 0.6 * hp_frac)
        return total

    def total_cost(self, team: int) -> float:
        return sum(REAL_ARCHETYPES[u.kind].cost for u in self.units if u.team == team)

    def apply_damage_to_unit(self, target_idx: int, attacker_team: int, wh_id: int, raw_dmg: float) -> None:
        if target_idx < 0 or target_idx >= len(self.units):
            return
        u = self.units[target_idx]
        if not u.alive or raw_dmg <= 0.0:
            return
        a = REAL_ARCHETYPES[u.kind]
        v = self.verses.query(wh_id, a.armor_idx).verses
        if v <= 0.0:
            return
        eff_dmg = (raw_dmg * v) / max(0.1, u.armor_mult)
        if eff_dmg <= 0.0:
            return
        was_alive = u.alive
        hp_before = u.hp
        if eff_dmg > hp_before:
            self.overkill_dmg[attacker_team] += (eff_dmg - hp_before)
        if u.team == attacker_team:
            self.ff_damage[attacker_team] += min(hp_before, eff_dmg)
        u.hp -= eff_dmg
        if u.hp <= 0.0:
            u.hp = 0.0
            u.alive = False
            if was_alive and u.team == attacker_team:
                self.ff_kills[attacker_team] += 1

    def resolve_bullet_impact(self, b: RealBullet) -> None:
        if b.target_idx < 0 or b.target_idx >= len(self.units):
            return
        primary = self.units[b.target_idx]
        cx = primary.x + b.impact_offset_x
        cy = primary.y + b.impact_offset_y

        if b.splash_radius < 48:
            if not b.is_inaccurate or math.hypot(b.impact_offset_x, b.impact_offset_y) < 110.0:
                self.apply_damage_to_unit(b.target_idx, b.team, b.warhead_id, b.damage)
            return

        r_sq = float(b.splash_radius * b.splash_radius)
        for i, u in enumerate(self.units):
            if not u.alive:
                continue
            if u.team == b.team and not b.affects_allies:
                continue
            dx = u.x - cx
            dy = u.y - cy
            d2 = dx * dx + dy * dy
            if d2 > r_sq:
                continue
            dist = math.sqrt(d2)
            frac = dist / max(1.0, float(b.splash_radius))
            falloff = max(b.percent_at_max, 1.0 - (1.0 - b.percent_at_max) * frac)
            self.apply_damage_to_unit(i, b.team, b.warhead_id, b.damage * falloff)


# ============================================================================
# Realistic Scenarios Setup (R1~R4)
# ============================================================================

def setup_realistic_scenario(w: RealisticWorld, scenario_idx: int) -> None:
    def jit(scale: float = 36.0) -> float:
        return (w.rand_unit() - 0.5) * scale

    if scenario_idx == 0:
        # R1_MedicArmoredPush:
        # 10 Panthers + 4 Mammoths + 3 Repair IFVs (+50/75f) + 1 Repair Drone (+50/80f) per side!
        # Heavy focus-fire vs repair race + wounded tanks pulling back to get healed!
        for i in range(10):
            y = 950.0 + (i % 5) * 165.0 + jit()
            dx = (i // 5) * 160.0
            w.add_unit(0, UNIT_PANTHER, 1280.0 - dx + jit(), y)
            w.add_unit(1, UNIT_PANTHER, 2620.0 + dx + jit(), y)
        for i in range(4):
            y = 1020.0 + i * 200.0 + jit()
            w.add_unit(0, UNIT_MAMMOTH, 1440.0 + jit(), y)
            w.add_unit(1, UNIT_MAMMOTH, 2460.0 + jit(), y)
        # Rear single-target repair vehicles (3 IFV medics + 1 Repair Drone per side)
        for i in range(3):
            y = 1050.0 + i * 240.0 + jit(20.0)
            w.add_unit(0, UNIT_REPAIR_IFV, 860.0 + jit(20.0), y)
            w.add_unit(1, UNIT_REPAIR_IFV, 3040.0 + jit(20.0), y)
        w.add_unit(0, UNIT_REPAIR_DRONE, 720.0, 1290.0 + jit(20.0))
        w.add_unit(1, UNIT_REPAIR_DRONE, 3180.0, 1290.0 + jit(20.0))

    elif scenario_idx == 1:
        # R2_TurretRotationChaos:
        # Multi-directional engagement (north/south flank + center clash) with
        # fast-turret Panthers + slow-turret heavy tanks (APOC_SLOW) + turretless ARTY!
        # Initial turrets start pointed at realistic varied directions so rotation time matters!
        for i in range(6):
            # Center slow-turret heavy tanks facing varied flanking angles
            y = 950.0 + i * 160.0 + jit()
            ang0 = (0x4000 + int((w.rand_unit() - 0.5) * 0xA000)) & 0xFFFF
            ang1 = (0xC000 + int((w.rand_unit() - 0.5) * 0xA000)) & 0xFFFF
            w.add_unit(0, UNIT_HEAVY_TANK_SLOW, 1420.0 + jit(), y, init_turret_facing=ang0)
            w.add_unit(1, UNIT_HEAVY_TANK_SLOW, 2480.0 + jit(), y, init_turret_facing=ang1)
        # North & South flanking Panthers creating wide angular spread (>90 deg swaps!)
        for flank_idx, fy in enumerate((520.0, 2180.0)):
            for i in range(4):
                x_off = i * 140.0 + jit()
                ang0 = 0x2000 if flank_idx == 0 else 0x6000
                ang1 = 0xE000 if flank_idx == 0 else 0xA000
                w.add_unit(0, UNIT_PANTHER, 1520.0 + x_off, fy + jit(), init_turret_facing=ang0)
                w.add_unit(1, UNIT_PANTHER, 2380.0 - x_off, fy + jit(), init_turret_facing=ang1)
        # Rear turretless heavy cannons
        for i in range(2):
            y = 1150.0 + i * 380.0 + jit()
            w.add_unit(0, UNIT_SLOW_HEAVY_ARTY, 1080.0 + jit(), y)
            w.add_unit(1, UNIT_SLOW_HEAVY_ARTY, 2820.0 + jit(), y)

    elif scenario_idx == 2:
        # R3_ArtilleryExecuteVsFF:
        # Close armored melee + heavy friendly-fire artillery + medics + wounded retreat!
        # Directly tests: "Kill enemy before they pull back to heal" vs "Avoid killing own frontline"
        for i in range(8):
            y = 950.0 + i * 115.0 + jit()
            w.add_unit(0, UNIT_PANTHER, 1740.0 + jit(), y)
            w.add_unit(1, UNIT_PANTHER, 2140.0 + jit(), y)
        for i in range(6):
            y = 1000.0 + i * 135.0 + jit()
            w.add_unit(0, UNIT_SHOCK, 1820.0 + jit(), y)
            w.add_unit(1, UNIT_SHOCK, 2060.0 + jit(), y)
        for i in range(4):
            y = 1020.0 + i * 210.0 + jit()
            w.add_unit(0, UNIT_MAMMOTH, 1580.0 + jit(), y)
            w.add_unit(1, UNIT_MAMMOTH, 2300.0 + jit(), y)
        # Heavy friendly-fire artillery in back
        for i in range(4):
            y = 1020.0 + i * 220.0 + jit()
            w.add_unit(0, UNIT_SLOW_HEAVY_ARTY, 1020.0 + jit(), y)
            w.add_unit(1, UNIT_SLOW_HEAVY_ARTY, 2860.0 + jit(), y)
        # 3 Repair IFVs per side ready to heal any unit that escapes alive!
        for i in range(3):
            y = 1050.0 + i * 260.0 + jit(20.0)
            w.add_unit(0, UNIT_REPAIR_IFV, 1180.0 + jit(20.0), y)
            w.add_unit(1, UNIT_REPAIR_IFV, 2700.0 + jit(20.0), y)

    elif scenario_idx == 3:
        # R4_FullRealisticChaos:
        # Everything combined: close infantry/tank clash, slow-turret heavies,
        # flanking squads, friendly-fire artillery with scatter, Repair IFVs + Drone,
        # full turret ROT, and wounded retreat micro!
        for i in range(8):
            y = 920.0 + i * 115.0 + jit()
            w.add_unit(0, UNIT_E2, 1810.0 + jit(), y)
            w.add_unit(1, UNIT_E2, 2090.0 + jit(), y)
        for i in range(6):
            y = 950.0 + i * 150.0 + jit()
            ang0 = (0x4000 + int((w.rand_unit() - 0.5) * 0x6000)) & 0xFFFF
            ang1 = (0xC000 + int((w.rand_unit() - 0.5) * 0x6000)) & 0xFFFF
            w.add_unit(0, UNIT_PANTHER, 1620.0 + jit(), y, init_turret_facing=ang0)
            w.add_unit(1, UNIT_PANTHER, 2280.0 + jit(), y, init_turret_facing=ang1)
        for i in range(4):
            y = 1000.0 + i * 210.0 + jit()
            ang0 = (0x4000 + int((w.rand_unit() - 0.5) * 0x8000)) & 0xFFFF
            ang1 = (0xC000 + int((w.rand_unit() - 0.5) * 0x8000)) & 0xFFFF
            w.add_unit(0, UNIT_HEAVY_TANK_SLOW, 1460.0 + jit(), y, init_turret_facing=ang0)
            w.add_unit(1, UNIT_HEAVY_TANK_SLOW, 2440.0 + jit(), y, init_turret_facing=ang1)
        # Flanking Panthers on north/south wings
        for fy in (620.0, 2020.0):
            for k in range(2):
                w.add_unit(0, UNIT_PANTHER, 1600.0 + k * 140.0 + jit(), fy + jit())
                w.add_unit(1, UNIT_PANTHER, 2300.0 - k * 140.0 + jit(), fy + jit())
        # Artillery with scatter
        for i in range(3):
            y = 1080.0 + i * 250.0 + jit()
            w.add_unit(0, UNIT_ARTY, 1020.0 + jit(), y)
            w.add_unit(1, UNIT_ARTY, 2880.0 + jit(), y)
        # Medics (3 Repair IFV + 1 Repair Drone)
        for i in range(3):
            y = 1020.0 + i * 280.0 + jit(20.0)
            w.add_unit(0, UNIT_REPAIR_IFV, 1180.0 + jit(20.0), y)
            w.add_unit(1, UNIT_REPAIR_IFV, 2720.0 + jit(20.0), y)
        w.add_unit(0, UNIT_REPAIR_DRONE, 1040.0, 1310.0 + jit(20.0))
        w.add_unit(1, UNIT_REPAIR_DRONE, 2860.0, 1310.0 + jit(20.0))


# ============================================================================
# Realistic Per-Frame Physics, Healers, Retreat Micro & Firing
# ============================================================================

def _find_team_medic_anchor(w: RealisticWorld, team: int) -> Tuple[float, float]:
    """Return average position of alive repair vehicles on `team`, or fallback home line."""
    sx = 0.0
    sy = 0.0
    cnt = 0
    for u in w.units:
        if u.alive and u.team == team and get_unit_ext(u.kind).is_healer:
            sx += u.x
            sy += u.y
            cnt += 1
    if cnt > 0:
        return sx / cnt, sy / cnt
    return (700.0 if team == 0 else 3200.0), 1300.0


def _find_team_combat_centroid(w: RealisticWorld, team: int) -> Tuple[float, float]:
    sx = 0.0
    sy = 0.0
    cnt = 0
    for u in w.units:
        if u.alive and u.team == team and not get_unit_ext(u.kind).is_healer:
            sx += u.x
            sy += u.y
            cnt += 1
    if cnt > 0:
        return sx / cnt, sy / cnt
    return (1400.0 if team == 0 else 2500.0), 1300.0


def step_realistic_world(w: RealisticWorld) -> None:
    spec = w.spec

    # 1. Advance in-flight bullets
    remaining_bullets: List[RealBullet] = []
    for b in w.bullets:
        b.frames_left -= 1
        if b.frames_left <= 0:
            w.resolve_bullet_impact(b)
        else:
            remaining_bullets.append(b)
    w.bullets = remaining_bullets

    # Precompute team anchors for medics and retreating units
    medic_anchor = [_find_team_medic_anchor(w, 0), _find_team_medic_anchor(w, 1)]
    combat_center = [_find_team_combat_centroid(w, 0), _find_team_combat_centroid(w, 1)]

    # 2. Update unit timers, healers, retreat micro, movement, rotation & firing
    for i, u in enumerate(w.units):
        if not u.alive:
            continue
        a = REAL_ARCHETYPES[u.kind]
        ext = get_unit_ext(u.kind)

        if u.rearm > 0:
            u.rearm -= 1
        if u.retreat_cd > 0:
            u.retreat_cd -= 1
        if u.armor_debuff_frames > 0:
            u.armor_debuff_frames -= 1
            if u.armor_debuff_frames == 0:
                u.armor_mult = 1.0
        if u.speed_debuff_frames > 0:
            u.speed_debuff_frames -= 1
            if u.speed_debuff_frames == 0:
                u.speed_mult = 1.0

        # ---- A. Single-target Repair Vehicle / Repair Drone logic ----
        if ext.is_healer:
            if not spec.enable_healers:
                continue
            # Pick most endangered wounded friendly vehicle (or self-excluded) within heal_range,
            # or move toward wounded friendly unit while staying behind front line.
            best_heal_idx = -1
            best_heal_prio = -1e18
            best_chase_idx = -1
            best_chase_prio = -1e18

            for j, ally in enumerate(w.units):
                if j == i or not ally.alive or ally.team != u.team:
                    continue
                ally_a = REAL_ARCHETYPES[ally.kind]
                # Repair vehicles heal vehicles/heavy/light armor (not infantry E2/SHOCK)
                if ally_a.armor_idx == K_ARMOR_INFANTRY:
                    continue
                missing_hp = ally.max_hp - ally.hp
                if missing_hp <= 1.0:
                    continue
                hp_frac = ally.hp / max(1.0, ally.max_hp)
                d = _dist2d(u.x, u.y, ally.x, ally.y)
                # Prioritize low-HP high-value friendly units (especially retreating ones!)
                prio = (1.0 - hp_frac) * (ally_a.cost * 0.01) + (20.0 if ally.is_retreating else 0.0) - d * 0.002
                if d <= float(ext.heal_range):
                    if prio > best_heal_prio:
                        best_heal_prio = prio
                        best_heal_idx = j
                elif d <= float(ext.heal_range) * 2.4:
                    if prio > best_chase_prio:
                        best_chase_prio = prio
                        best_chase_idx = j

            if best_heal_idx >= 0:
                # In range: cast single-target +50 HP repair beam when off cooldown
                patient = w.units[best_heal_idx]
                if u.rearm == 0:
                    actual_heal = min(ext.heal_amount, patient.max_hp - patient.hp)
                    if actual_heal > 0.0:
                        patient.hp += actual_heal
                        patient.total_healed_received += actual_heal
                        u.heals_performed += 1
                        w.total_heals[u.team] += actual_heal
                        w.heal_casts[u.team] += 1
                        u.rearm = ext.heal_rof
                # Gentle kiting if enemy gets too close (< 1300 leptons)
                nearest_enemy_d = 1e18
                nx = 0.0
                for other in w.units:
                    if other.alive and other.team != u.team and len(REAL_ARCHETYPES[other.kind].weapons) > 0:
                        dd = _dist2d(u.x, u.y, other.x, other.y)
                        if dd < nearest_enemy_d:
                            nearest_enemy_d = dd
                            nx = other.x
                if nearest_enemy_d < 1250.0 and a.speed > 0.0:
                    retreat_dir = -1.0 if u.team == 0 else 1.0
                    # Stay behind frontline, away from enemy
                    step = a.speed * u.speed_mult * 0.75
                    if (nx - u.x) * (-retreat_dir) > 0.0:
                        u.x = max(220.0, min(3680.0, u.x + retreat_dir * step))
            elif best_chase_idx >= 0 and a.speed > 0.0:
                patient = w.units[best_chase_idx]
                dx = patient.x - u.x
                dy = patient.y - u.y
                d = math.hypot(dx, dy)
                if d > ext.heal_range * 0.85:
                    step = min(a.speed * u.speed_mult, d - ext.heal_range * 0.80)
                    u.x += (dx / d) * step
                    u.y += (dy / d) * step
            else:
                # Follow combat centroid from a safe rear offset (480 leptons behind)
                cx, cy = combat_center[u.team]
                rear_offset = -520.0 if u.team == 0 else 520.0
                tx = max(260.0, min(3640.0, cx + rear_offset))
                ty = cy
                dx = tx - u.x
                dy = ty - u.y
                d = math.hypot(dx, dy)
                if d > 180.0 and a.speed > 0.0:
                    step = min(a.speed * u.speed_mult * 0.7, d)
                    u.x += (dx / d) * step
                    u.y += (dy / d) * step
            continue

        # ---- B. Combat units: Retreat Micro state machine ----
        if len(a.weapons) == 0:
            continue

        hp_frac = u.hp / max(1.0, u.max_hp)
        if spec.enable_retreat_micro and ext.can_retreat_micro and (u.team in spec.retreat_teams):
            if not u.is_retreating and u.retreat_cd == 0 and hp_frac < spec.retreat_hp_enter:
                # Only retreat if there is still at least one alive ally or medic to retreat behind
                if w.count_alive(u.team) >= 3:
                    u.is_retreating = True
                    u.retreats_triggered += 1
                    w.retreats_started[u.team] += 1
            elif u.is_retreating:
                # Re-enter battle once healed above exit threshold (or if all medics died and safe)
                has_alive_medic = any(
                    m.alive and m.team == u.team and get_unit_ext(m.kind).is_healer
                    for m in w.units
                )
                if hp_frac >= spec.retreat_hp_exit:
                    u.is_retreating = False
                    u.retreat_cd = 45
                    if not u.survived_after_retreat:
                        u.survived_after_retreat = True
                    w.retreats_recovered[u.team] += 1
                elif not has_alive_medic and hp_frac >= 0.50:
                    u.is_retreating = False
                    u.retreat_cd = 60

        # Validate current target
        if u.target_idx >= 0:
            if u.target_idx >= len(w.units) or not w.units[u.target_idx].alive or w.units[u.target_idx].team == u.team:
                u.target_idx = -1

        wpn_idx = u.target_wpn_idx if (0 <= u.target_wpn_idx < len(a.weapons)) else 0
        wdef = a.weapons[wpn_idx]

        # ---- C. Movement (Retreating vs Attack-Move) ----
        is_moving = False
        if u.is_retreating and a.speed > 0.0:
            # Pull back toward team's rear repair vehicles (with slight spread by uid)
            mx, my = medic_anchor[u.team]
            back_bias = -180.0 if u.team == 0 else 180.0
            rx = max(240.0, min(3660.0, mx + back_bias))
            ry = my + ((u.uid % 5) - 2) * 75.0
            dx = rx - u.x
            dy = ry - u.y
            d = math.hypot(dx, dy)
            if d > 110.0:
                step = min(a.speed * u.speed_mult, d)
                u.x += (dx / d) * step
                u.y += (dy / d) * step
                is_moving = True
                if not a.has_turret:
                    # Turretless units turn hull toward retreat direction when moving
                    des_move = _desired_facing_raw(u.x, u.y, rx, ry)
                    u.facing_raw = _step_facing_towards(u.facing_raw, des_move, ext.hull_rot_per_frame)
                    u.turret_facing_raw = u.facing_raw
        else:
            # Normal A-Move approach toward target or nearest enemy
            if u.target_idx >= 0:
                tgt = w.units[u.target_idx]
                dx = tgt.x - u.x
                dy = tgt.y - u.y
                d = math.hypot(dx, dy)
                if d > float(wdef.range_leptons) and a.speed > 0.0:
                    step = min(a.speed * u.speed_mult, d - float(wdef.range_leptons) + 16.0)
                    if step > 0.0:
                        u.x += (dx / d) * step
                        u.y += (dy / d) * step
                        is_moving = True
                        if not a.has_turret:
                            des = _desired_facing_raw(u.x, u.y, tgt.x, tgt.y)
                            u.facing_raw = _step_facing_towards(u.facing_raw, des, ext.hull_rot_per_frame)
                            u.turret_facing_raw = u.facing_raw
                elif wdef.min_range > 0 and d < float(wdef.min_range) and a.speed > 0.0 and d > 1.0:
                    step = a.speed * u.speed_mult
                    u.x -= (dx / d) * step
                    u.y -= (dy / d) * step
                    is_moving = True
            else:
                # March toward nearest alive combat/any enemy
                best_d = 1e18
                best_e = -1
                for j, e in enumerate(w.units):
                    if not e.alive or e.team == u.team:
                        continue
                    d = _dist2d(u.x, u.y, e.x, e.y)
                    if d < best_d:
                        best_d = d
                        best_e = j
                if best_e >= 0 and best_d > float(wdef.range_leptons) * 0.85 and a.speed > 0.0:
                    tgt = w.units[best_e]
                    dx = tgt.x - u.x
                    dy = tgt.y - u.y
                    step = min(a.speed * u.speed_mult, best_d)
                    u.x += (dx / best_d) * step
                    u.y += (dy / best_d) * step
                    is_moving = True

        # ---- D. Turret / Hull Rotation + Firing ----
        if u.target_idx < 0:
            continue
        # Non-OpportunityFire units cannot fire while actively retreating/moving
        if is_moving and not ext.opportunity_fire:
            continue

        tgt = w.units[u.target_idx]
        d = _dist2d(u.x, u.y, tgt.x, tgt.y)
        if d > float(wdef.range_leptons) or d < float(wdef.min_range):
            continue

        des_dir = _desired_facing_raw(u.x, u.y, tgt.x, tgt.y)
        if spec.enable_turret_physics:
            rot_speed = ext.turret_rot_per_frame if a.has_turret else ext.hull_rot_per_frame
            cur_dir = u.turret_facing_raw if a.has_turret else u.facing_raw
            diff_before = _angle_diff_raw(cur_dir, des_dir)
            new_dir = _step_facing_towards(cur_dir, des_dir, rot_speed)
            if a.has_turret:
                u.turret_facing_raw = new_dir
            else:
                u.facing_raw = new_dir
                u.turret_facing_raw = new_dir
            if _angle_diff_raw(new_dir, des_dir) > 0x0800:  # > ~11.25 deg
                if u.rearm == 0 and diff_before > 0x0800:
                    w.turret_wait_frames[u.team] += 1
                continue
        else:
            u.facing_raw = des_dir
            u.turret_facing_raw = des_dir

        if u.rearm > 0:
            continue

        # Fire!
        u.rearm = wdef.rof
        w.shots_fired[u.team] += 1

        # Compute scatter offset for Inaccurate artillery weapons
        off_x = 0.0
        off_y = 0.0
        is_inacc = False
        if spec.enable_scatter and ext.inaccurate_scatter > 0.0:
            is_inacc = True
            ang = w.rand_unit() * (2.0 * math.pi)
            rad = math.sqrt(w.rand_unit()) * ext.inaccurate_scatter
            off_x = math.cos(ang) * rad
            off_y = math.sin(ang) * rad

        if wdef.projectile_speed <= 0:
            if wdef.splash_radius < 48:
                w.apply_damage_to_unit(u.target_idx, u.team, wdef.warhead_id, wdef.damage)
            else:
                w.resolve_bullet_impact(RealBullet(
                    u.team, i, u.target_idx, wdef.warhead_id, wdef.damage,
                    wdef.splash_radius, wdef.percent_at_max, wdef.affects_allies,
                    0, off_x, off_y, is_inacc,
                ))
        else:
            flight = max(1, int(math.ceil(d / float(wdef.projectile_speed))))
            w.bullets.append(RealBullet(
                u.team, i, u.target_idx, wdef.warhead_id, wdef.damage,
                wdef.splash_radius, wdef.percent_at_max, wdef.affects_allies,
                flight, off_x, off_y, is_inacc,
            ))


def run_realistic_vanilla_ai(w: RealisticWorld, team: int) -> None:
    """Vanilla nearest-enemy sticky AI (ignores medics' own attack, focuses nearest enemy)."""
    for u in w.units:
        if not u.alive or u.team != team:
            continue
        a = REAL_ARCHETYPES[u.kind]
        if len(a.weapons) == 0:
            continue
        if u.target_idx >= 0 and u.target_idx < len(w.units):
            cur = w.units[u.target_idx]
            if cur.alive and cur.team != team:
                continue
        best_idx = -1
        best_d = 1e18
        for j, e in enumerate(w.units):
            if not e.alive or e.team == team:
                continue
            d = _dist2d(u.x, u.y, e.x, e.y)
            if d < best_d:
                best_d = d
                best_idx = j
        u.target_idx = best_idx
        u.target_wpn_idx = 0
