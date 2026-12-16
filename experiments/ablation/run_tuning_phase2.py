"""Phase 2: Fine-grained sweet-spot scan + V2.1 Combined Candidates on FRESH Holdout Seeds!

Uses brand-new unseen seed pools (30000+ for Track A vs Vanilla, 40000+ for Track B H2H vs Full_V2)
with 40 matches/scenario (320 vs-Vanilla + 160 H2H = 480 matches per candidate) and paired Wilcoxon
significance tests so zero seed overfitting can occur!
"""

from __future__ import annotations

import json
import math
import os
import time
from concurrent.futures import ProcessPoolExecutor
from dataclasses import asdict
from typing import Dict, List, Tuple

import numpy as np

from sim_arena import SCENARIOS
from tuning_lab import DEFAULT_V2_PARAMS, MatchSummary, TuningParams, run_match

SYMMETRIC_SCENARIOS = [s for s in SCENARIOS if s.symmetric]


def wilcoxon_signed_rank_p(diffs: np.ndarray) -> float:
    nz = diffs[np.abs(diffs) > 1e-12]
    n = len(nz)
    if n < 5:
        return 1.0
    abs_d = np.abs(nz)
    order = np.argsort(abs_d)
    ranks = np.empty(n, dtype=np.float64)
    i = 0
    while i < n:
        j = i
        while j + 1 < n and abs(abs_d[order[j + 1]] - abs_d[order[i]]) < 1e-12:
            j += 1
        avg_r = 0.5 * (i + j) + 1.0
        for k in range(i, j + 1):
            ranks[order[k]] = avg_r
        i = j + 1
    w_plus = float(np.sum(ranks[nz > 0]))
    mean_w = n * (n + 1) / 4.0
    # Tie correction
    _, counts = np.unique(ranks, return_counts=True)
    tie_corr = float(np.sum(counts * (counts * counts - 1))) / 48.0
    var_w = n * (n + 1) * (2 * n + 1) / 24.0 - tie_corr
    if var_w <= 1e-12:
        return 1.0
    z = (abs(w_plus - mean_w) - 0.5) / math.sqrt(var_w)
    if z <= 0.0:
        return 1.0
    return math.erfc(z / math.sqrt(2.0))


def sig_stars(p: float) -> str:
    if p < 0.001:
        return "***"
    if p < 0.01:
        return "**"
    if p < 0.05:
        return "*"
    return "ns"


def build_phase2_candidates() -> List[TuningParams]:
    return [
        DEFAULT_V2_PARAMS,
        # Fine-grained sweet-spot checks
        TuningParams(name="T1_Safety_1.02", safety_tier1=1.02),
        TuningParams(name="T1_Safety_1.03", safety_tier1=1.03),
        TuningParams(name="T1_Safety_1.05", safety_tier1=1.05),
        TuningParams(name="T1_Safety_1.07", safety_tier1=1.07),
        TuningParams(name="Sort_ReadyBucket", shooter_sort_mode="ready_bucket_then_dmg"),
        TuningParams(name="Sort_ReadyExact", shooter_sort_mode="ready_exact_then_dmg"),
        TuningParams(
            name="T0_RoleSplit",
            safety_tier0=1.20,
            safety_tier0_suicide=1.25,
            tier0_min_real_hp_ratio=0.0,
            tier0_suicide_min_floor=0.35,
            tier0_inflight_trust=0.85,
        ),
        # Combined V2.1 candidates
        TuningParams(
            name="V2.1_Lite",
            safety_tier1=1.03,
            shooter_sort_mode="ready_bucket_then_dmg",
        ),
        TuningParams(
            name="V2.1_Core4",
            safety_tier1=1.03,
            safety_tier0=1.20,
            safety_tier0_suicide=1.25,
            tier0_min_real_hp_ratio=0.0,
            tier0_suicide_min_floor=0.35,
            tier0_inflight_trust=0.85,
            shooter_sort_mode="ready_bucket_then_dmg",
            fallback_top_k=5,
            lazy_los_stagger_mod=1,
            max_lazy_los_checks=24,
        ),
        TuningParams(
            name="V2.1_Full_Bucket",
            safety_tier1=1.03,
            safety_tier0=1.20,
            safety_tier0_suicide=1.25,
            tier0_min_real_hp_ratio=0.0,
            tier0_suicide_min_floor=0.35,
            tier0_inflight_trust=0.85,
            shooter_sort_mode="ready_bucket_then_dmg",
            fallback_top_k=5,
            lazy_los_stagger_mod=1,
            max_lazy_los_checks=24,
            ff_penalty_scale=2.40,
            ff_high_val_cease_ratio=1.15,
        ),
        TuningParams(
            name="V2.1_Full_Exact",
            safety_tier1=1.03,
            safety_tier0=1.20,
            safety_tier0_suicide=1.25,
            tier0_min_real_hp_ratio=0.0,
            tier0_suicide_min_floor=0.35,
            tier0_inflight_trust=0.85,
            shooter_sort_mode="ready_exact_then_dmg",
            fallback_top_k=5,
            lazy_los_stagger_mod=1,
            max_lazy_los_checks=24,
            ff_penalty_scale=2.40,
            ff_high_val_cease_ratio=1.15,
        ),
        TuningParams(
            name="V2.1_Full_KillShot",
            safety_tier1=1.03,
            safety_tier0=1.20,
            safety_tier0_suicide=1.25,
            tier0_min_real_hp_ratio=0.0,
            tier0_suicide_min_floor=0.35,
            tier0_inflight_trust=0.85,
            shooter_sort_mode="ready_bucket_then_dmg",
            finish_kill_bonus=0.20,
            fallback_top_k=5,
            lazy_los_stagger_mod=1,
            max_lazy_los_checks=24,
            ff_penalty_scale=2.40,
            ff_high_val_cease_ratio=1.15,
        ),
        TuningParams(
            name="V2.1_Full_Safe105",
            safety_tier1=1.05,
            safety_tier0=1.20,
            safety_tier0_suicide=1.25,
            tier0_min_real_hp_ratio=0.0,
            tier0_suicide_min_floor=0.35,
            tier0_inflight_trust=0.85,
            shooter_sort_mode="ready_bucket_then_dmg",
            finish_kill_bonus=0.20,
            fallback_top_k=5,
            lazy_los_stagger_mod=1,
            max_lazy_los_checks=24,
            ff_penalty_scale=2.40,
            ff_high_val_cease_ratio=1.15,
        ),
    ]


def _worker_eval(args: Tuple[TuningParams, int, int]) -> Dict:
    cand, n_van, n_h2h_pairs = args
    van_rows: Dict[str, List[MatchSummary]] = {}
    van_econs_flat: List[float] = []
    for s in SCENARIOS:
        lst: List[MatchSummary] = []
        if s.symmetric:
            half = n_van // 2
            for k in range(half):
                seed = 30000 + s.idx * 100 + k
                lst.append(run_match(s, cand, None, seed, controlled_team=0))
                lst.append(run_match(s, cand, None, seed, controlled_team=1))
        else:
            for k in range(n_van):
                seed = 30000 + s.idx * 100 + k
                lst.append(run_match(s, cand, None, seed, controlled_team=0))
        van_rows[s.name] = lst
        van_econs_flat.extend(r.net_econ for r in lst)

    h2h_rows: Dict[str, List[MatchSummary]] = {}
    h2h_econs_flat: List[float] = []
    for s in SYMMETRIC_SCENARIOS:
        lst = []
        for k in range(n_h2h_pairs):
            seed = 40000 + s.idx * 100 + k
            lst.append(run_match(s, cand, DEFAULT_V2_PARAMS, seed, controlled_team=0))
            lst.append(run_match(s, cand, DEFAULT_V2_PARAMS, seed, controlled_team=1))
        h2h_rows[s.name] = lst
        h2h_econs_flat.extend(r.net_econ for r in lst)

    all_van = [r for lst in van_rows.values() for r in lst]
    all_h2h = [r for lst in h2h_rows.values() for r in lst]
    van_by_scen = {
        sn: {
            "wr": 100.0 * sum(r.own_won for r in lst) / len(lst),
            "econ": float(np.mean([r.net_econ for r in lst])),
            "econs": [r.net_econ for r in lst],
            "ok": float(np.mean([r.overkill_pct for r in lst])),
            "ff": float(np.mean([r.ff_dmg for r in lst])),
            "ret": float(np.mean([r.retargets for r in lst])),
            "hk": float(np.mean([r.hostages_killed for r in lst])),
        }
        for sn, lst in van_rows.items()
    }
    h2h_by_scen = {
        sn: {
            "wr": 100.0 * sum(r.own_won for r in lst) / len(lst),
            "draw": 100.0 * sum(r.draw for r in lst) / len(lst),
            "loss": 100.0 * sum((not r.own_won and not r.draw) for r in lst) / len(lst),
            "econ": float(np.mean([r.net_econ for r in lst])),
            "econs": [r.net_econ for r in lst],
        }
        for sn, lst in h2h_rows.items()
    }
    return {
        "name": cand.name,
        "params": asdict(cand),
        "van_wr": 100.0 * sum(r.own_won for r in all_van) / len(all_van),
        "van_econ": float(np.mean(van_econs_flat)),
        "van_econs_flat": van_econs_flat,
        "van_ok": float(np.mean([r.overkill_pct for r in all_van])),
        "van_ff": float(np.mean([r.ff_dmg for r in all_van])),
        "van_ret": float(np.mean([r.retargets for r in all_van])),
        "van_by_scen": van_by_scen,
        "h2h_wr": 100.0 * sum(r.own_won for r in all_h2h) / len(all_h2h),
        "h2h_draw": 100.0 * sum(r.draw for r in all_h2h) / len(all_h2h),
        "h2h_loss": 100.0 * sum((not r.own_won and not r.draw) for r in all_h2h) / len(all_h2h),
        "h2h_econ": float(np.mean(h2h_econs_flat)),
        "h2h_econs_flat": h2h_econs_flat,
        "h2h_by_scen": h2h_by_scen,
    }


def main() -> None:
    cands = build_phase2_candidates()
    t0 = time.perf_counter()
    workers = min(len(cands), os.cpu_count() or 8)
    print(f"Running Phase 2 Holdout Evaluation: {len(cands)} candidates x 480 matches = {len(cands)*480} matches on {workers} cores...")
    with ProcessPoolExecutor(max_workers=workers) as ex:
        results = list(ex.map(_worker_eval, [(c, 40, 20) for c in cands]))
    dt = time.perf_counter() - t0
    print(f"Done in {dt:.1f}s!\n")

    base = results[0]
    base_van_arr = np.array(base["van_econs_flat"], dtype=np.float64)

    print("=" * 128)
    print(
        f"{'Candidate':<20} | {'vsVan WR':>8} {'Econ':>7} {'Delta':>7} {'Sig':>4} {'OK%':>6} {'FF':>5} | "
        f"{'H2H W/D/L':>14} {'H2H Econ':>9} {'Sig':>4} | "
        f"{'S1':>6} {'S2':>6} {'S3':>6} {'S5':>6} {'S6':>6} {'S7':>6} {'S8':>6}"
    )
    print("-" * 128)
    for r in results:
        van_diff = np.array(r["van_econs_flat"], dtype=np.float64) - base_van_arr
        p_van = wilcoxon_signed_rank_p(van_diff)
        h2h_arr = np.array(r["h2h_econs_flat"], dtype=np.float64)
        p_h2h = wilcoxon_signed_rank_p(h2h_arr)
        r["p_van_wilcoxon"] = p_van
        r["sig_van"] = sig_stars(p_van)
        r["p_h2h_wilcoxon"] = p_h2h
        r["sig_h2h"] = sig_stars(p_h2h)

        de = r["van_econ"] - base["van_econ"]
        bs, b0 = r["van_by_scen"], base["van_by_scen"]
        wdl = f"{r['h2h_wr']:4.0f}/{r['h2h_draw']:2.0f}/{r['h2h_loss']:2.0f}%"
        print(
            f"{r['name']:<20} | {r['van_wr']:>7.1f}% {r['van_econ']:>7.0f} {de:>+7.0f} {r['sig_van']:>4} "
            f"{r['van_ok']:>5.1f}% {r['van_ff']:>5.0f} | "
            f"{wdl:>14} {r['h2h_econ']:>+9.0f} {r['sig_h2h']:>4} | "
            f"{bs['S1_ArmorSkirmish']['econ']-b0['S1_ArmorSkirmish']['econ']:>+6.0f} "
            f"{bs['S2_MixedArms_AOE']['econ']-b0['S2_MixedArms_AOE']['econ']:>+6.0f} "
            f"{bs['S3_SuicideRush']['econ']-b0['S3_SuicideRush']['econ']:>+6.0f} "
            f"{bs['S5_CliffStandoff']['econ']-b0['S5_CliffStandoff']['econ']:>+6.0f} "
            f"{bs['S6_HostageRescue']['econ']-b0['S6_HostageRescue']['econ']:>+6.0f} "
            f"{bs['S7_ArmorCounter_Bld']['econ']-b0['S7_ArmorCounter_Bld']['econ']:>+6.0f} "
            f"{bs['S8_MeleeFF_SlowTurn']['econ']-b0['S8_MeleeFF_SlowTurn']['econ']:>+6.0f}"
        )
    print("=" * 128)

    # Also print H2H per-scenario win rates for combined V2.1 candidates
    print("\n=== Head-to-Head vs Full_V2 Per-Scenario Breakdown (40 matches/scen, side-swapped) ===")
    for r in results:
        if r["name"].startswith("V2.1") or r["name"] in ("Full_V2", "T1_Safety_1.03", "T1_Safety_1.05"):
            parts = []
            for k, v in r["h2h_by_scen"].items():
                parts.append(f"{k[:2]}: W{v['wr']:4.0f}% D{v['draw']:2.0f}% L{v['loss']:2.0f}% ({v['econ']:+6.0f})")
            print(f"{r['name']:<20} | " + " | ".join(parts))

    # Strip raw arrays before saving compact JSON
    save_data = []
    for r in results:
        rc = dict(r)
        rc.pop("van_econs_flat", None)
        rc.pop("h2h_econs_flat", None)
        rc["van_by_scen"] = {k: {kk: vv for kk, vv in v.items() if kk != "econs"} for k, v in r["van_by_scen"].items()}
        rc["h2h_by_scen"] = {k: {kk: vv for kk, vv in v.items() if kk != "econs"} for k, v in r["h2h_by_scen"].items()}
        save_data.append(rc)

    out_path = os.path.join(os.path.dirname(__file__), "results", "tuning_phase2.json")
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump(save_data, f, indent=2, ensure_ascii=False)
    print(f"\nSaved -> {out_path}")


if __name__ == "__main__":
    main()
