"""Phase 1: Single-axis tuning sweep (17 candidates) on Dual Tracks:
  Track A: All 8 scenarios vs VanillaNearest (paired seeds matching ablation baseline)
  Track B: 4 symmetric scenarios Head-to-Head vs Full_V2 (side-swapped mirror duel!)
"""

from __future__ import annotations

import json
import os
import time
from concurrent.futures import ProcessPoolExecutor
from dataclasses import asdict
from typing import Dict, List, Optional, Tuple

import numpy as np

from ablation_config import FULL_V2_FLAGS
from sim_arena import SCENARIOS, run_arena_scenario
from tuning_lab import DEFAULT_V2_PARAMS, MatchSummary, TuningParams, run_match

SYMMETRIC_SCENARIOS = [s for s in SCENARIOS if s.symmetric]  # S1, S2, S5, S8


def build_phase1_candidates() -> List[TuningParams]:
    return [
        DEFAULT_V2_PARAMS,
        # Axis 1: Tier-1 safety margin (discrete volley overkill boundary)
        TuningParams(name="T1_Safety_1.03", safety_tier1=1.03),
        TuningParams(name="T1_Safety_1.00", safety_tier1=1.00),
        # Axis 2: Tier-0 suicide/high-risk safety & inflight credit
        TuningParams(name="T0_Trust85_1.20", tier0_inflight_trust=0.85, tier0_min_real_hp_ratio=0.0, safety_tier0=1.20),
        TuningParams(name="T0_Trust90_1.10", tier0_inflight_trust=0.90, tier0_min_real_hp_ratio=0.0, safety_tier0=1.10),
        TuningParams(name="T0_Floor35_1.25", tier0_inflight_trust=0.85, tier0_min_real_hp_ratio=0.35, safety_tier0=1.25),
        # Axis 3: Shooter priority sorting
        TuningParams(name="Sort_ReadyExact", shooter_sort_mode="ready_exact_then_dmg"),
        TuningParams(name="Sort_RangeAsc", shooter_sort_mode="range_asc_then_dmg"),
        TuningParams(name="Sort_Specialist", shooter_sort_mode="specialist_first"),
        TuningParams(name="Sort_Scarcity", shooter_sort_mode="scarcity_first"),
        # Axis 4: Turret-aware dynamic anti-chatter
        TuningParams(
            name="Hyst_TurretSoft",
            turret_hyst_tier1=1.10,
            turret_cooling_hyst=1.20,
            turret_soft_cooldown_hyst=1.35,
            turret_cooldown_frames=8,
        ),
        TuningParams(
            name="Hyst_TurretAgile",
            turret_hyst_tier1=1.08,
            turret_cooling_hyst=1.12,
            turret_soft_cooldown_hyst=1.25,
            turret_cooldown_frames=4,
        ),
        # Axis 5: Lanchester threat weighting & finish-kill focus
        TuningParams(name="Score_ThreatFocus", cost_weight=0.005, threat_weight=0.55),
        TuningParams(name="Score_KillShot", finish_kill_bonus=0.25),
        TuningParams(name="Score_SharpFocus", low_hp_focus_exp=1.15),
        # Axis 6: LOS fast fallback & Strict FF Guard
        TuningParams(name="LOS_FastTop5", fallback_top_k=5, lazy_los_stagger_mod=1, max_lazy_los_checks=24),
        TuningParams(name="FF_StrictGuard", ff_penalty_scale=2.40, ff_high_val_cease_ratio=1.15),
    ]


def verify_exact_parity() -> None:
    for s in SCENARIOS:
        seed = 10000 + s.idx * 100 + 3
        ref = run_arena_scenario(s, "Full_V2", FULL_V2_FLAGS, seed, controlled_team=0)
        got = run_match(s, DEFAULT_V2_PARAMS, None, seed, controlled_team=0)
        assert ref.own_won == got.own_won and abs(ref.net_econ - got.net_econ) < 1e-6, (
            f"Parity mismatch on {s.name}: ref={ref.net_econ} vs got={got.net_econ}"
        )
    print("[PARITY] tuning_lab.DEFAULT_V2_PARAMS == sim_arena.Full_V2 (8/8 scenarios exact bit-match!)")


def _worker_eval_candidate(args: Tuple[TuningParams, int, int]) -> Dict:
    cand, n_vanilla_per_scen, n_h2h_pairs = args

    # Track A: vs VanillaNearest (8 scenarios x n_vanilla_per_scen)
    van_rows: Dict[str, List[MatchSummary]] = {}
    for s in SCENARIOS:
        lst: List[MatchSummary] = []
        if s.symmetric:
            half = n_vanilla_per_scen // 2
            for k in range(half):
                seed = 10000 + s.idx * 100 + k
                lst.append(run_match(s, cand, None, seed, controlled_team=0))
                lst.append(run_match(s, cand, None, seed, controlled_team=1))
        else:
            for k in range(n_vanilla_per_scen):
                seed = 10000 + s.idx * 100 + k
                lst.append(run_match(s, cand, None, seed, controlled_team=0))
        van_rows[s.name] = lst

    # Track B: Head-to-Head vs Full_V2 on symmetric scenarios (side-swapped pairs)
    h2h_rows: Dict[str, List[MatchSummary]] = {}
    for s in SYMMETRIC_SCENARIOS:
        lst = []
        for k in range(n_h2h_pairs):
            seed = 20000 + s.idx * 100 + k
            lst.append(run_match(s, cand, DEFAULT_V2_PARAMS, seed, controlled_team=0))
            lst.append(run_match(s, cand, DEFAULT_V2_PARAMS, seed, controlled_team=1))
        h2h_rows[s.name] = lst

    # Summarize
    all_van = [r for lst in van_rows.values() for r in lst]
    all_h2h = [r for lst in h2h_rows.values() for r in lst]

    van_by_scen = {
        sn: {
            "wr": 100.0 * sum(r.own_won for r in lst) / len(lst),
            "econ": float(np.mean([r.net_econ for r in lst])),
            "ok": float(np.mean([r.overkill_pct for r in lst])),
            "ff": float(np.mean([r.ff_dmg for r in lst])),
            "ret": float(np.mean([r.retargets for r in lst])),
        }
        for sn, lst in van_rows.items()
    }
    h2h_by_scen = {
        sn: {
            "wr": 100.0 * sum(r.own_won for r in lst) / len(lst),
            "draw": 100.0 * sum(r.draw for r in lst) / len(lst),
            "econ": float(np.mean([r.net_econ for r in lst])),
        }
        for sn, lst in h2h_rows.items()
    }
    return {
        "name": cand.name,
        "params": asdict(cand),
        "van_wr": 100.0 * sum(r.own_won for r in all_van) / len(all_van),
        "van_econ": float(np.mean([r.net_econ for r in all_van])),
        "van_ok": float(np.mean([r.overkill_pct for r in all_van])),
        "van_ff": float(np.mean([r.ff_dmg for r in all_van])),
        "van_by_scen": van_by_scen,
        "h2h_wr": 100.0 * sum(r.own_won for r in all_h2h) / len(all_h2h),
        "h2h_econ": float(np.mean([r.net_econ for r in all_h2h])),
        "h2h_by_scen": h2h_by_scen,
    }


def main() -> None:
    verify_exact_parity()
    cands = build_phase1_candidates()
    t0 = time.perf_counter()
    workers = min(len(cands), os.cpu_count() or 8)
    print(f"Running Phase 1 sweep: {len(cands)} candidates on {workers} cores...")
    with ProcessPoolExecutor(max_workers=workers) as ex:
        results = list(ex.map(_worker_eval_candidate, [(c, 30, 15) for c in cands]))
    dt = time.perf_counter() - t0
    print(f"Done in {dt:.1f}s!\n")

    base = results[0]
    print("=" * 118)
    print(
        f"{'Candidate':<20} | {'vsVan WR':>8} {'vsVan Econ':>10} {'Delta':>8} {'OK%':>6} {'FF':>6} | "
        f"{'H2H WR':>7} {'H2H Econ':>9} | {'S1':>7} {'S2':>7} {'S3':>7} {'S5':>7} {'S7':>7} {'S8':>7}"
    )
    print("-" * 118)
    for r in results:
        de = r["van_econ"] - base["van_econ"]
        bs = r["van_by_scen"]
        b0 = base["van_by_scen"]
        d1 = bs["S1_ArmorSkirmish"]["econ"] - b0["S1_ArmorSkirmish"]["econ"]
        d2 = bs["S2_MixedArms_AOE"]["econ"] - b0["S2_MixedArms_AOE"]["econ"]
        d3 = bs["S3_SuicideRush"]["econ"] - b0["S3_SuicideRush"]["econ"]
        d5 = bs["S5_CliffStandoff"]["econ"] - b0["S5_CliffStandoff"]["econ"]
        d7 = bs["S7_ArmorCounter_Bld"]["econ"] - b0["S7_ArmorCounter_Bld"]["econ"]
        d8 = bs["S8_MeleeFF_SlowTurn"]["econ"] - b0["S8_MeleeFF_SlowTurn"]["econ"]
        print(
            f"{r['name']:<20} | {r['van_wr']:>7.1f}% {r['van_econ']:>10.0f} {de:>+8.0f} "
            f"{r['van_ok']:>5.1f}% {r['van_ff']:>6.0f} | "
            f"{r['h2h_wr']:>6.1f}% {r['h2h_econ']:>+9.0f} | "
            f"{d1:>+7.0f} {d2:>+7.0f} {d3:>+7.0f} {d5:>+7.0f} {d7:>+7.0f} {d8:>+7.0f}"
        )
    print("=" * 118)

    out_path = os.path.join(os.path.dirname(__file__), "results", "tuning_phase1.json")
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump(results, f, indent=2, ensure_ascii=False)
    print(f"Saved -> {out_path}")


if __name__ == "__main__":
    main()
