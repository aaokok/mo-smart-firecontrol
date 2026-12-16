"""Ablation configuration flags and experiment suite definitions for MO Smart Fire-Control V2."""

from dataclasses import dataclass, replace
from typing import List, Tuple


@dataclass(frozen=True)
class AblationFlags:
    """Fine-grained orthogonal toggles for each solver V2 module.

    All flags default to True, matching the production C++ SmartFire V2 solver.
    """
    # 1. Core Lanchester & Focus-Fire Layer
    use_verses_counter: bool = True      # A1: Warhead vs Armor Verses multiplier in scoring & ledger
    use_target_value: bool = True        # A2: Cost + LiveThreat target valuation (vs uniform value)
    use_alloc_hp: bool = True            # A3: Greedy virtual AllocHp deduction & AlreadyLethal skip
    use_inflight_ledger: bool = True     # A4: In-flight projectile ledger (IncomingRawDmg)
    use_overkill_penalty: bool = True    # A5: Discrete shot overkill clamp & x^0.75 efficiency penalty

    # 2. Scheduling & Stability Layer
    use_shooter_sort: bool = True        # B1: Priority sorting (HardLock -> Special -> ReadySoon -> PeakShotDmg desc)
    use_anti_chatter: bool = True        # B2: Switch hysteresis + AutoRetargetCooldown + TurnFactor

    # 3. AOE & Friendly-Fire Layer
    use_aoe_splash: bool = True          # C1: Two-Stage Top-5 AOE enemy splash gain & splash AllocHp deduction
    use_ff_guard: bool = True            # C2: AOE friendly-fire penalty & severe-FF ceasefire veto

    # 4. MO Semantics, Special Channels & Terrain Layer
    use_semantic_tiers: bool = True      # D1: Tier 0 suicide/hostage-master + 1.6x safety + hostage/building Tier 2
    use_special_channels: bool = True    # D2: Dedicated Channel C/M/T scoring, anti-collision & overload safety
    use_los_memo_fallback: bool = True   # D3: 2-slot LosMemo + Top-3 obstacle fallback + lazy LOS probe

    # Policy override for vanilla baseline
    vanilla_nearest: bool = False


@dataclass(frozen=True)
class ExperimentVariant:
    key: str
    group: str          # "baseline", "full", "loo", "cumulative"
    cn_name: str
    short_label: str
    module_category: str
    description: str
    flags: AblationFlags


FULL_V2_FLAGS = AblationFlags()

ALL_OFF_LANCHESTER = AblationFlags(
    use_verses_counter=False,
    use_target_value=True,
    use_alloc_hp=False,
    use_inflight_ledger=False,
    use_overkill_penalty=False,
    use_shooter_sort=False,
    use_anti_chatter=False,
    use_aoe_splash=False,
    use_ff_guard=False,
    use_semantic_tiers=False,
    use_special_channels=False,
    use_los_memo_fallback=False,
)


def build_ablation_suite() -> List[ExperimentVariant]:
    """Return the complete bidirectional ablation experiment matrix."""
    variants: List[ExperimentVariant] = [
        ExperimentVariant(
            key="VanillaNearest",
            group="baseline",
            cn_name="原版就近索敌 (Baseline)",
            short_label="原版就近",
            module_category="基线",
            description="原版引擎粘性就近索敌策略（下限对照组）",
            flags=AblationFlags(vanilla_nearest=True),
        ),
        ExperimentVariant(
            key="Full_V2",
            group="full",
            cn_name="完整版 SmartFire V2",
            short_label="完整 V2",
            module_category="完整版",
            description="开启全部 12 个算法模块的生产级 V2 求解器（上限基准）",
            flags=FULL_V2_FLAGS,
        ),
    ]

    # --- Leave-One-Out (LOO): disable exactly 1 module at a time ---
    loo_specs: List[Tuple[str, str, str, str, str, dict]] = [
        (
            "LOO_no_verses",
            "去护甲克制 (Verses)",
            "护甲克制",
            "核心评分",
            "保留可攻击门禁，但打分忽略弹头对护甲倍率（视所有合法目标克制为 1.0）",
            {"use_verses_counter": False},
        ),
        (
            "LOO_no_target_value",
            "去目标价值模型",
            "目标价值",
            "核心评分",
            "所有敌人基础价值设为统一常量，不区分高造价/高输出威胁与炮灰",
            {"use_target_value": False},
        ),
        (
            "LOO_no_alloc_hp",
            "去虚拟血量分配 (AllocHp)",
            "虚拟血量",
            "核心评分",
            "同周期选中目标后不扣减 AllocHp，允许全军火力堆积到同一目标",
            {"use_alloc_hp": False},
        ),
        (
            "LOO_no_inflight_ledger",
            "去在飞弹丸账本",
            "在飞账本",
            "核心评分",
            "忽略已在空中的在飞炮弹伤害（IncomingRawDmg = 0）",
            {"use_inflight_ledger": False},
        ),
        (
            "LOO_no_overkill_penalty",
            "去溢出惩罚模型",
            "溢出惩罚",
            "核心评分",
            "移除离散单发分母钳制与 x^0.75 溢出效率折减，退化为连续兰彻斯特公式",
            {"use_overkill_penalty": False},
        ),
        (
            "LOO_no_shooter_sort",
            "去射手优先级排序",
            "射手排序",
            "调度防抖",
            "取消特种优先 + 高单发先选 + 速射补刀排序，按默认顺序分配",
            {"use_shooter_sort": False},
        ),
        (
            "LOO_no_anti_chatter",
            "去切靶防抖与转向成本",
            "防抖转向",
            "调度防抖",
            "关闭切靶迟滞门槛、12 帧冷却与无炮塔/慢转向角度惩罚",
            {"use_anti_chatter": False},
        ),
        (
            "LOO_no_aoe_splash",
            "去 AOE 溅射收益评估",
            "AOE 溅射",
            "AOE 与友伤",
            "AOE 单位仅评估主目标单伤，不计算溅射周边敌军收益与溅射扣血",
            {"use_aoe_splash": False},
        ),
        (
            "LOO_no_ff_guard",
            "去友军误伤防护",
            "友伤防护",
            "AOE 与友伤",
            "移除 AOE 友伤惩罚系数与严重误伤自动停火熔断",
            {"use_ff_guard": False},
        ),
        (
            "LOO_no_semantic_tiers",
            "去敌方语义分级 (Tier)",
            "语义分级",
            "MO 特色",
            "取消 Tier 0 自爆绝杀、心控人质保护/悬赏与无武装建筑降权",
            {"use_semantic_tiers": False},
        ),
        (
            "LOO_no_special_channels",
            "去特种三通道 (C/M/T)",
            "特种通道",
            "MO 特色",
            "关闭控制/破甲、心控、时空专属打分、防撞车与主脑过载安全停火",
            {"use_special_channels": False},
        ),
        (
            "LOO_no_los_memo_fallback",
            "去地形 LOS 记忆与回退",
            "LOS 回退",
            "MO 特色",
            "关闭 2 槽悬崖阻挡记忆表、Top-3 障碍回退与懒 LOS 破僵",
            {"use_los_memo_fallback": False},
        ),
    ]

    for key, cn_name, short_label, cat, desc, overrides in loo_specs:
        variants.append(
            ExperimentVariant(
                key=key,
                group="loo",
                cn_name=cn_name,
                short_label=short_label,
                module_category=cat,
                description=desc,
                flags=replace(FULL_V2_FLAGS, **overrides),
            )
        )

    # --- Cumulative Ablation Ladder (Step-by-step build-up from Vanilla to Full V2) ---
    cum_specs: List[Tuple[str, str, str, str, AblationFlags]] = [
        (
            "Cum_L1_LanchesterBase",
            "L1: 基础兰彻斯特 (仅价值+射程)",
            "L1 基础评分",
            "仅启用目标价值与基础 DPS/HP 评分",
            ALL_OFF_LANCHESTER,
        ),
        (
            "Cum_L2_PlusVerses",
            "L2: + 护甲克制矩阵 (Verses)",
            "L2 +护甲克制",
            "在 L1 基础上开启弹头对护甲克制感知",
            replace(ALL_OFF_LANCHESTER, use_verses_counter=True),
        ),
        (
            "Cum_L3_PlusFocusOverkill",
            "L3: + 虚拟血量/溢出惩罚/排序",
            "L3 +集火防溢",
            "在 L2 基础上开启 AllocHp 防鞭尸、离散溢出惩罚与高单发优先排序",
            replace(
                ALL_OFF_LANCHESTER,
                use_verses_counter=True,
                use_alloc_hp=True,
                use_overkill_penalty=True,
                use_shooter_sort=True,
            ),
        ),
        (
            "Cum_L4_PlusInflight",
            "L4: + 在飞弹丸账本",
            "L4 +在飞账本",
            "在 L3 基础上开启真实在飞弹丸伤害预扣",
            replace(
                ALL_OFF_LANCHESTER,
                use_verses_counter=True,
                use_alloc_hp=True,
                use_overkill_penalty=True,
                use_shooter_sort=True,
                use_inflight_ledger=True,
            ),
        ),
        (
            "Cum_L5_PlusAoeFF",
            "L5: + AOE 溅射与友伤防护",
            "L5 +AOE防误伤",
            "在 L4 基础上开启 Two-Stage AOE 溅射评估与友伤熔断",
            replace(
                ALL_OFF_LANCHESTER,
                use_verses_counter=True,
                use_alloc_hp=True,
                use_overkill_penalty=True,
                use_shooter_sort=True,
                use_inflight_ledger=True,
                use_aoe_splash=True,
                use_ff_guard=True,
            ),
        ),
        (
            "Cum_L6_PlusSemanticsSpecial",
            "L6: + MO 语义分级与特种三通道",
            "L6 +语义特种",
            "在 L5 基础上开启 Tier 0/人质/建筑分级与 Channel C/M/T",
            replace(
                ALL_OFF_LANCHESTER,
                use_verses_counter=True,
                use_alloc_hp=True,
                use_overkill_penalty=True,
                use_shooter_sort=True,
                use_inflight_ledger=True,
                use_aoe_splash=True,
                use_ff_guard=True,
                use_semantic_tiers=True,
                use_special_channels=True,
            ),
        ),
    ]

    for key, cn_name, short_label, desc, fl in cum_specs:
        variants.append(
            ExperimentVariant(
                key=key,
                group="cumulative",
                cn_name=cn_name,
                short_label=short_label,
                module_category="渐进叠加",
                description=desc,
                flags=fl,
            )
        )

    return variants
