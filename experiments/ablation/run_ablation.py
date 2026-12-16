"""Full bidirectional ablation experiment runner with paired statistical significance tests.

Runs 20 variants x 8 scenarios x 30 paired matches = 4,800 30-FPS simulations in parallel.
Outputs raw CSV, per-scenario CSV, overall summary CSV, and JSON statistics for plotting/reporting.
"""

from __future__ import annotations

import concurrent.futures
import csv
import json
import math
import os
import time
from dataclasses import asdict
from pathlib import Path
from typing import Dict, List, Tuple

import numpy as np
import pandas as pd

from ablation_config import ExperimentVariant, build_ablation_suite
from sim_arena import ArenaResult, SCENARIOS, ScenarioSpec, run_arena_scenario

BASE_SEED = 1337
SEED_STRIDE = 7919
RUNS_PER_SCENARIO = 30  # Symmetric: 15 seeds x 2 sides; Asymmetric: 30 seeds x 1 side


def build_match_schedule() -> List[Tuple[int, int, int]]:
    """Return list of (scenario_idx, seed, controlled_team) paired match keys."""
    schedule: List[Tuple[int, int, int]] = []
    for spec in SCENARIOS:
        if spec.symmetric:
            n_seeds = RUNS_PER_SCENARIO // 2
            for k in range(n_seeds):
                seed = BASE_SEED + k * SEED_STRIDE
                schedule.append((spec.idx, seed, 0))
                schedule.append((spec.idx, seed, 1))
        else:
            for k in range(RUNS_PER_SCENARIO):
                seed = BASE_SEED + k * SEED_STRIDE
                schedule.append((spec.idx, seed, 0))
    return schedule


def _run_variant_chunk(args: Tuple[ExperimentVariant, List[Tuple[int, int, int]]]) -> List[dict]:
    variant, jobs = args
    rows: List[dict] = []
    for s_idx, seed, team in jobs:
        spec = SCENARIOS[s_idx]
        r: ArenaResult = run_arena_scenario(spec, variant.key, variant.flags, seed, team)
        d = asdict(r)
        d["group"] = variant.group
        d["cn_name"] = variant.cn_name
        d["short_label"] = variant.short_label
        d["module_category"] = variant.module_category
        d["pair_id"] = f"{spec.name}|{seed}|{team}"
        rows.append(d)
    return rows


# ============================================================================
# Exact Pure-NumPy Statistical Tests (No SciPy Required)
# ============================================================================

def _norm_sf(z: float) -> float:
    return 0.5 * math.erfc(z / math.sqrt(2.0))


def paired_t_test(diffs: np.ndarray) -> Tuple[float, float]:
    n = len(diffs)
    if n < 2:
        return 0.0, 1.0
    mean = float(np.mean(diffs))
    std = float(np.std(diffs, ddof=1))
    if std < 1e-12:
        return (0.0, 1.0) if abs(mean) < 1e-12 else (float("inf"), 0.0)
    t_stat = mean / (std / math.sqrt(n))
    # For n >= 30 normal approximation to t-distribution is very accurate; refine slightly with Cornish-Fisher
    df = n - 1
    z = abs(t_stat) * (1.0 - 1.0 / (4.0 * df)) / math.sqrt(1.0 + (t_stat * t_stat) / (2.0 * df))
    p_val = min(1.0, 2.0 * _norm_sf(z))
    return t_stat, p_val


def wilcoxon_signed_rank_test(diffs: np.ndarray) -> Tuple[float, float]:
    """Two-sided Wilcoxon signed-rank test with tie correction (normal approximation)."""
    nz = diffs[np.abs(diffs) > 1e-9]
    n = len(nz)
    if n == 0:
        return 0.0, 1.0
    abs_d = np.abs(nz)
    order = np.argsort(abs_d)
    sorted_abs = abs_d[order]

    # Average ranks for ties
    ranks = np.empty(n, dtype=float)
    tie_corr = 0.0
    i = 0
    while i < n:
        j = i + 1
        while j < n and abs(sorted_abs[j] - sorted_abs[i]) <= 1e-9:
            j += 1
        avg_rank = 0.5 * (i + 1 + j)
        ranks[order[i:j]] = avg_rank
        t = j - i
        if t > 1:
            tie_corr += t * (t * t - 1)
        i = j

    w_pos = float(np.sum(ranks[nz > 0]))
    w_neg = float(np.sum(ranks[nz < 0]))
    w_stat = min(w_pos, w_neg)
    mean_w = n * (n + 1) / 4.0
    var_w = (n * (n + 1) * (2 * n + 1) - 0.5 * tie_corr) / 24.0
    if var_w <= 1e-12:
        return w_stat, 1.0
    z = (abs(w_pos - mean_w) - 0.5) / math.sqrt(var_w)
    p_val = min(1.0, 2.0 * _norm_sf(max(0.0, z)))
    return w_stat, p_val


def bootstrap_ci(diffs: np.ndarray, n_boot: int = 10000, seed: int = 2026) -> Tuple[float, float]:
    if len(diffs) == 0:
        return 0.0, 0.0
    rng = np.random.default_rng(seed)
    idx = rng.integers(0, len(diffs), size=(n_boot, len(diffs)))
    means = diffs[idx].mean(axis=1)
    lo, hi = np.percentile(means, [2.5, 97.5])
    return float(lo), float(hi)


def sig_stars(p: float) -> str:
    if p < 0.001:
        return "***"
    if p < 0.01:
        return "**"
    if p < 0.05:
        return "*"
    return "ns"


def compute_suite_summary(df: pd.DataFrame, variants: List[ExperimentVariant], suite_filter: str) -> List[dict]:
    if suite_filter == "all":
        sub = df
    else:
        sub = df[df["suite"] == suite_filter]

    full_df = sub[sub["variant_key"] == "Full_V2"].set_index("pair_id")
    van_df = sub[sub["variant_key"] == "VanillaNearest"].set_index("pair_id")

    out: List[dict] = []
    for v in variants:
        vdf = sub[sub["variant_key"] == v.key].set_index("pair_id").loc[full_df.index]
        # Contribution of the ablated module = Full_V2 - Variant (positive means Full_V2 is better!)
        econ_contrib = (full_df["net_econ"] - vdf["net_econ"]).to_numpy(dtype=float)
        win_contrib = (full_df["own_won"].astype(float) - vdf["own_won"].astype(float)).to_numpy(dtype=float) * 100.0
        ok_delta = (vdf["overkill_pct"] - full_df["overkill_pct"]).to_numpy(dtype=float)
        ff_delta = (vdf["own_ff_dmg"] - full_df["own_ff_dmg"]).to_numpy(dtype=float)
        ret_delta = (vdf["own_retargets"] - full_df["own_retargets"]).to_numpy(dtype=float)
        vs_van = (vdf["net_econ"] - van_df["net_econ"]).to_numpy(dtype=float)

        t_stat, p_t = paired_t_test(econ_contrib)
        w_stat, p_w = wilcoxon_signed_rank_test(econ_contrib)
        ci_lo, ci_hi = bootstrap_ci(econ_contrib)
        win_ci_lo, win_ci_hi = bootstrap_ci(win_contrib)

        out.append({
            "suite": suite_filter,
            "variant_key": v.key,
            "group": v.group,
            "cn_name": v.cn_name,
            "short_label": v.short_label,
            "module_category": v.module_category,
            "n_runs": int(len(vdf)),
            "win_rate_pct": float(vdf["own_won"].mean() * 100.0),
            "avg_net_econ": float(vdf["net_econ"].mean()),
            "std_net_econ": float(vdf["net_econ"].std(ddof=1)),
            "gain_vs_vanilla": float(vs_van.mean()),
            "econ_contrib_mean": float(econ_contrib.mean()),
            "econ_contrib_ci_lo": ci_lo,
            "econ_contrib_ci_hi": ci_hi,
            "econ_p_ttest": p_t,
            "econ_p_wilcoxon": p_w,
            "sig": sig_stars(p_w),
            "win_contrib_pp": float(win_contrib.mean()),
            "win_contrib_ci_lo": win_ci_lo,
            "win_contrib_ci_hi": win_ci_hi,
            "avg_overkill_pct": float(vdf["overkill_pct"].mean()),
            "overkill_increase_pp": float(ok_delta.mean()),
            "avg_ff_dmg": float(vdf["own_ff_dmg"].mean()),
            "ff_increase": float(ff_delta.mean()),
            "avg_retargets": float(vdf["own_retargets"].mean()),
            "retarget_increase": float(ret_delta.mean()),
            "avg_cease_fires": float(vdf["own_cease_fires"].mean()),
            "avg_los_checks": float(vdf["own_los_checks"].mean()),
            "avg_los_memo_skips": float(vdf["own_los_memo_skips"].mean()),
            "avg_hostages_rescued": float(vdf["own_hostages_rescued"].mean()),
            "avg_hostages_killed": float(vdf["own_hostages_killed_by_own"].mean()),
            "avg_duration_frames": float(vdf["duration_frames"].mean()),
            "avg_solve_us": float(vdf["avg_solve_us"].mean()),
        })
    return out


def main() -> None:
    t_start = time.perf_counter()
    out_dir = Path(__file__).resolve().parent / "results"
    out_dir.mkdir(parents=True, exist_ok=True)

    variants = build_ablation_suite()
    schedule = build_match_schedule()
    total_matches = len(variants) * len(schedule)
    max_workers = max(1, min(os.cpu_count() or 4, 12))

    print("=" * 76)
    print(f" [MO SmartFire V2 Ablation] {len(variants)} variants x {len(schedule)} paired matches = {total_matches} runs")
    print(f" Workers: {max_workers} | Scenarios: {len(SCENARIOS)} (Core S1~S5 + Stress S6~S8)")
    print("=" * 76)

    # Split work into balanced chunks (one variant per task for crisp progress reporting)
    tasks = [(v, schedule) for v in variants]
    all_rows: List[dict] = []
    done = 0
    with concurrent.futures.ProcessPoolExecutor(max_workers=max_workers) as pool:
        future_map = {pool.submit(_run_variant_chunk, task): task[0].key for task in tasks}
        for fut in concurrent.futures.as_completed(future_map):
            vkey = future_map[fut]
            rows = fut.result()
            all_rows.extend(rows)
            done += 1
            print(f"  [{done:2d}/{len(variants)}] Finished {vkey:28s} ({len(rows)} matches)", flush=True)

    df = pd.DataFrame(all_rows)
    raw_csv = out_dir / "raw_runs.csv"
    df.to_csv(raw_csv, index=False, encoding="utf-8-sig")

    # Overall summaries for all / core / stress
    summary_all = compute_suite_summary(df, variants, "all")
    summary_core = compute_suite_summary(df, variants, "core")
    summary_stress = compute_suite_summary(df, variants, "stress")
    summary_df = pd.DataFrame(summary_all + summary_core + summary_stress)
    summary_df.to_csv(out_dir / "summary_overall.csv", index=False, encoding="utf-8-sig")

    # Per-scenario breakdown relative to Full_V2
    scen_rows: List[dict] = []
    for spec in SCENARIOS:
        sdf = df[df["scenario_name"] == spec.name]
        full_s = sdf[sdf["variant_key"] == "Full_V2"].set_index("pair_id")
        for v in variants:
            vs = sdf[sdf["variant_key"] == v.key].set_index("pair_id").loc[full_s.index]
            econ_contrib = (full_s["net_econ"] - vs["net_econ"]).to_numpy(dtype=float)
            _, p_w = wilcoxon_signed_rank_test(econ_contrib)
            scen_rows.append({
                "scenario_name": spec.name,
                "cn_title": spec.cn_title,
                "suite": spec.suite,
                "variant_key": v.key,
                "group": v.group,
                "short_label": v.short_label,
                "win_rate_pct": float(vs["own_won"].mean() * 100.0),
                "avg_net_econ": float(vs["net_econ"].mean()),
                "econ_contrib_mean": float(econ_contrib.mean()),
                "econ_p_wilcoxon": p_w,
                "sig": sig_stars(p_w),
                "avg_overkill_pct": float(vs["overkill_pct"].mean()),
                "avg_ff_dmg": float(vs["own_ff_dmg"].mean()),
                "avg_retargets": float(vs["own_retargets"].mean()),
                "avg_hostages_killed": float(vs["own_hostages_killed_by_own"].mean()),
                "avg_los_memo_skips": float(vs["own_los_memo_skips"].mean()),
            })
    scen_df = pd.DataFrame(scen_rows)
    scen_df.to_csv(out_dir / "summary_by_scenario.csv", index=False, encoding="utf-8-sig")

    elapsed = time.perf_counter() - t_start
    meta = {
        "total_matches": total_matches,
        "runs_per_scenario": RUNS_PER_SCENARIO,
        "elapsed_seconds": round(elapsed, 2),
        "summary_all": summary_all,
        "summary_core": summary_core,
        "summary_stress": summary_stress,
    }
    with open(out_dir / "summary_stats.json", "w", encoding="utf-8") as f:
        json.dump(meta, f, ensure_ascii=False, indent=2)

    # Print crisp console leaderboard
    print("\n" + "=" * 96)
    print(f" COMPLETED {total_matches} MATCHES in {elapsed:.1f}s!  [ALL 8 SCENARIOS SUMMARY (n=240/variant)]")
    print("=" * 96)
    print(f"{'Variant':28s} | {'WinRate':>7s} | {'AvgNetEcon':>10s} | {'Contrib(V2-X)':>13s} | {'95% CI':>17s} | {'Sig':>3s} | {'OK%':>5s} | {'AvgFF':>5s} | {'Retgt':>5s}")
    print("-" * 106)
    for row in summary_all:
        ci_str = f"[{row['econ_contrib_ci_lo']:+6.0f},{row['econ_contrib_ci_hi']:+6.0f}]"
        print(
            f"{row['variant_key']:28s} | {row['win_rate_pct']:6.1f}% | {row['avg_net_econ']:+10.0f} | "
            f"{row['econ_contrib_mean']:+13.0f} | {ci_str:>17s} | {row['sig']:>3s} | "
            f"{row['avg_overkill_pct']:5.1f} | {row['avg_ff_dmg']:5.0f} | {row['avg_retargets']:5.0f}"
        )


if __name__ == "__main__":
    main()
