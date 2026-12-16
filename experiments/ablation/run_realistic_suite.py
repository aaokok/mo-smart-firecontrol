"""Phase 1 Systematic Evaluation on the Realistic MO 3.3.6 Combat Suite (R1~R4).

Runs 16 solver configurations (Full_V2 baseline, V2.1_SimOpt static champion,
and single-factor sweeps across Healer Safety, Turret TTF/Rotation, and
Execution-Override Friendly Fire) over:
  - Track A: vs Realistic Vanilla AI (4 scenarios x 40 side-swapped matches = 160/cfg)
  - Track B: Head-to-Head Mirror Duel vs Full_V2 (4 scenarios x 40 side-swapped = 160/cfg)

Saves full results to `results/realistic_suite_phase1.json`.
"""

from __future__ import annotations

import json
import math
import os
import sys
import time
from typing import Any, Dict, List

from realistic_arena import REALISTIC_SCENARIOS
from realistic_solver import (
    CFG_FULL_V2,
    CFG_V21_SIMOPT,
    RealisticMatchMetrics,
    RealisticParams,
    run_realistic_h2h,
    run_realistic_vs_vanilla,
)

# ============================================================================
# Statistics Helper (Wilcoxon Signed-Rank / Normal Approx)
# ============================================================================

def _wilcoxon_p(diffs: List[float]) -> float:
    nz = [d for d in diffs if abs(d) > 1e-9]
    n = len(nz)
    if n < 6:
        return 1.0
    indexed = sorted(enumerate(nz), key=lambda kv: abs(kv[1]))
    ranks = [0.0] * n
    i = 0
    while i < n:
        j = i
        while j + 1 < n and abs(abs(indexed[j + 1][1]) - abs(indexed[i][1])) < 1e-9:
            j += 1
        avg_rank = 0.5 * (i + j) + 1.0
        for k in range(i, j + 1):
            ranks[indexed[k][0]] = avg_rank
        i = j + 1
    w_plus = sum(ranks[idx] for idx, val in enumerate(nz) if val > 0.0)
    mu = n * (n + 1) / 4.0
    sigma = math.sqrt(n * (n + 1) * (2 * n + 1) / 24.0)
    if sigma <= 1e-9:
        return 1.0
    z = (abs(w_plus - mu) - 0.5) / sigma
    return max(0.0, min(1.0, math.erfc(z / math.sqrt(2.0))))


def _sig_stars(p: float) -> str:
    if p < 0.001:
        return "***"
    if p < 0.01:
        return "**"
    if p < 0.05:
        return "*"
    return "ns"


# ============================================================================
# 16 Configurations to Evaluate
# ============================================================================

CONFIGS: List[RealisticParams] = [
    # 0. Baselines
    CFG_FULL_V2,
    CFG_V21_SIMOPT,

    # 1. Dimension A: Safety Tier 1 static sweep & Healer-Aware dynamics (R1 focus)
    RealisticParams(name="Safety_1.00", safety_tier1=1.00),
    RealisticParams(name="Safety_1.03", safety_tier1=1.03),
    RealisticParams(name="Safety_1.07", safety_tier1=1.07),
    RealisticParams(name="Safety_1.18", safety_tier1=1.18),
    RealisticParams(
        name="Healer_Dyn_NoPad",
        safety_tier1=1.05,
        healer_aware=True,
        healer_safety_mult=1.12,
        healer_hp_pad=0.0,
    ),
    RealisticParams(
        name="Healer_Dyn_Pad25",
        safety_tier1=1.05,
        healer_aware=True,
        healer_safety_mult=1.08,
        healer_hp_pad=25.0,
    ),
    RealisticParams(
        name="SnipeMedic_1.45",
        safety_tier1=1.12,
        healer_target_bonus=1.45,
    ),

    # 2. Dimension B: Turret Rotation & True Time-To-Fire (R2 focus)
    RealisticParams(name="Sort_ReadyExact", shooter_sort_mode="ready_exact"),
    RealisticParams(name="Sort_TTF_Exact", shooter_sort_mode="ttf_exact"),
    RealisticParams(name="TurretTurn_0.50", turret_turn_weight=0.50),
    RealisticParams(
        name="TTF+TurretTurn_0.50",
        shooter_sort_mode="ttf_exact",
        turret_turn_weight=0.50,
    ),

    # 3. Dimension C: Friendly Fire vs Execution Override (R3 focus)
    RealisticParams(
        name="FF_Strict_V2.1",
        ff_penalty_scale=2.40,
        ff_high_val_cease_ratio=1.15,
    ),
    RealisticParams(
        name="FF_Aggressive_0.85",
        ff_penalty_scale=0.85,
        ff_high_val_cease_ratio=-1.0,
    ),
    RealisticParams(
        name="FF_ExecOverride",
        ff_penalty_scale=1.35,
        ff_high_val_cease_ratio=1.50,
        lethal_aware_ff=True,
        ff_chip_mult=0.80,
        ff_wounded_ally_mult=1.45,
        ff_lethal_mult=2.60,
        exec_override=True,
        exec_chip_discount=0.40,
        exec_min_enemy_cost=400.0,
    ),
]


def _summarize_matches(matches: List[RealisticMatchMetrics]) -> Dict[str, Any]:
    n = len(matches)
    wins = sum(1 for m in matches if m.own_win)
    draws = sum(1 for m in matches if m.draw)
    losses = n - wins - draws
    mean_econ = sum(m.net_econ_advantage for m in matches) / max(1, n)
    mean_ff = sum(m.own_ff_damage for m in matches) / max(1, n)
    mean_ff_k = sum(m.own_ff_kills for m in matches) / max(1, n)
    mean_heals = sum(m.own_heals for m in matches) / max(1, n)
    mean_opp_heals = sum(m.opp_heals for m in matches) / max(1, n)
    mean_twait = sum(m.own_turret_wait_frames for m in matches) / max(1, n)
    mean_ok = sum(m.own_overkill_dmg for m in matches) / max(1, n)
    mean_opp_rec = sum(m.opp_retreats_recovered for m in matches) / max(1, n)
    return {
        "n": n,
        "wins": wins,
        "draws": draws,
        "losses": losses,
        "win_rate": wins / max(1, n),
        "mean_econ": mean_econ,
        "mean_ff": mean_ff,
        "mean_ff_kills": mean_ff_k,
        "mean_own_heals": mean_heals,
        "mean_opp_heals": mean_opp_heals,
        "mean_turret_wait": mean_twait,
        "mean_overkill": mean_ok,
        "mean_opp_retreat_rec": mean_opp_rec,
    }


def main() -> None:
    t0 = time.perf_counter()
    seeds_per_side = 20  # 20 seeds x 2 sides = 40 matches per scenario
    base_seed_van = 60000
    base_seed_h2h = 70000

    all_results: Dict[str, Any] = {
        "meta": {
            "seeds_per_side": seeds_per_side,
            "matches_per_scenario": seeds_per_side * 2,
            "scenarios": [s.name for s in REALISTIC_SCENARIOS],
        },
        "configs": {},
    }

    baseline_van_econs: Dict[int, List[float]] = {s.idx: [] for s in REALISTIC_SCENARIOS}

    print(
        f"=== Realistic MO 3.3.6 Suite Phase 1: {len(CONFIGS)} configs x "
        f"{len(REALISTIC_SCENARIOS)} scenarios x {seeds_per_side*2} matches (Track A + Track B) ==="
    )
    sys.stdout.flush()

    for cfg in CONFIGS:
        ct0 = time.perf_counter()
        van_all: List[RealisticMatchMetrics] = []
        h2h_all: List[RealisticMatchMetrics] = []
        van_by_sc: Dict[str, Any] = {}
        h2h_by_sc: Dict[str, Any] = {}

        for s in REALISTIC_SCENARIOS:
            s_van: List[RealisticMatchMetrics] = []
            s_h2h: List[RealisticMatchMetrics] = []
            for k in range(seeds_per_side):
                seed_v = base_seed_van + s.idx * 1000 + k
                seed_h = base_seed_h2h + s.idx * 1000 + k
                for swap in (False, True):
                    s_van.append(run_realistic_vs_vanilla(s.idx, seed_v, cfg, swap_sides=swap))
                    s_h2h.append(run_realistic_h2h(s.idx, seed_h, cfg, CFG_FULL_V2, swap_sides=swap))

            if cfg.name == "Full_V2":
                baseline_van_econs[s.idx] = [m.net_econ_advantage for m in s_van]

            van_sum = _summarize_matches(s_van)
            h2h_sum = _summarize_matches(s_h2h)
            if cfg.name != "Full_V2":
                diffs_v = [
                    m.net_econ_advantage - b
                    for m, b in zip(s_van, baseline_van_econs[s.idx])
                ]
                van_sum["delta_econ_vs_v2"] = sum(diffs_v) / len(diffs_v)
                van_sum["p_vs_v2"] = _wilcoxon_p(diffs_v)
            else:
                van_sum["delta_econ_vs_v2"] = 0.0
                van_sum["p_vs_v2"] = 1.0

            h2h_econs = [m.net_econ_advantage for m in s_h2h]
            h2h_sum["p_vs_zero"] = _wilcoxon_p(h2h_econs) if cfg.name != "Full_V2" else 1.0

            van_by_sc[s.name] = van_sum
            h2h_by_sc[s.name] = h2h_sum
            van_all.extend(s_van)
            h2h_all.extend(s_h2h)

        ov_van = _summarize_matches(van_all)
        ov_h2h = _summarize_matches(h2h_all)
        if cfg.name != "Full_V2":
            base_flat = [x for s in REALISTIC_SCENARIOS for x in baseline_van_econs[s.idx]]
            diffs_all = [m.net_econ_advantage - b for m, b in zip(van_all, base_flat)]
            ov_van["delta_econ_vs_v2"] = sum(diffs_all) / len(diffs_all)
            ov_van["p_vs_v2"] = _wilcoxon_p(diffs_all)
            ov_h2h["p_vs_zero"] = _wilcoxon_p([m.net_econ_advantage for m in h2h_all])
        else:
            ov_van["delta_econ_vs_v2"] = 0.0
            ov_van["p_vs_v2"] = 1.0
            ov_h2h["p_vs_zero"] = 1.0

        all_results["configs"][cfg.name] = {
            "overall_van": ov_van,
            "overall_h2h": ov_h2h,
            "van_by_sc": van_by_sc,
            "h2h_by_sc": h2h_by_sc,
        }

        dt = time.perf_counter() - ct0
        r1h = h2h_by_sc["R1_MedicArmoredPush"]["mean_econ"]
        r2h = h2h_by_sc["R2_TurretRotationChaos"]["mean_econ"]
        r3h = h2h_by_sc["R3_ArtilleryExecuteVsFF"]["mean_econ"]
        r4h = h2h_by_sc["R4_FullRealisticChaos"]["mean_econ"]
        print(
            f"[{cfg.name:20s}] ({dt:4.1f}s) | "
            f"vsVan: WR={ov_van['win_rate']*100:5.1f}% dEcon={ov_van['delta_econ_vs_v2']:+6.0f}({_sig_stars(ov_van['p_vs_v2']):3s}) | "
            f"H2H vs V2: WR={ov_h2h['win_rate']*100:5.1f}% Econ={ov_h2h['mean_econ']:+6.0f}({_sig_stars(ov_h2h['p_vs_zero']):3s}) "
            f"[R1:{r1h:+6.0f} R2:{r2h:+6.0f} R3:{r3h:+6.0f} R4:{r4h:+6.0f}] "
            f"FF={ov_h2h['mean_ff']:5.0f}(k={ov_h2h['mean_ff_kills']:.2f}) TW={ov_h2h['mean_turret_wait']:4.0f}"
        )
        sys.stdout.flush()

    out_dir = os.path.join(os.path.dirname(__file__), "results")
    os.makedirs(out_dir, exist_ok=True)
    out_path = os.path.join(out_dir, "realistic_suite_phase1.json")
    with open(out_path, "w", encoding="utf-8") as fp:
        json.dump(all_results, fp, indent=2, ensure_ascii=False)
    print(f"\nSaved {out_path} in {time.perf_counter() - t0:.1f}s.")


if __name__ == "__main__":
    main()
