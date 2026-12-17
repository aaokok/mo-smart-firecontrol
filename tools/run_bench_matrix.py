"""Run and audit strictly paired 1500-frame test.map matches. Windows only."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import re
import statistics
import subprocess
import sys

from build_bench_variants import BUILD, COMBOS, HISTORY, REVERT, ROOT
from run_bench_sandbox import TEST_MAP_SHA256, validate_run

SEEDS = [172903, 284117, 396221, 407339, 518453, 629567, 730679, 841793]
VARIANTS = ["off", "v21", "v20", *[v for v in HISTORY if v != "v20"], *REVERT]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def dll_for(name):
    if name == "off":
        return None
    return BUILD / ("SmartFireControl_Auto.dll" if name == "v21" else f"Sfc_{name}.dll")


def launch(sandbox, run_id, seed, dll, swap=False):
    cmd = [sys.executable, "-B", ROOT / "tools/run_bench_sandbox.py",
           "--sandbox", sandbox, "--run-id", run_id, "--seed", str(seed),
           "--strict-frames", "--max-frames", "1500", "--sample-interval", "30", "--timeout", "90"]
    if swap:
        cmd.append("--swap-spawns")
    if dll:
        cmd += ["--with-sfc", "--sfc-dll", dll]
    run = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if run.returncode:
        sys.stdout.buffer.write(run.stdout)
        run.check_returncode()


def audit(out, seed, variant, swap=False):
    dll = dll_for(variant)
    meta = json.loads((out / "runner_result.json").read_bytes())
    expected = dict(run_id=out.name, map_sha256=TEST_MAP_SHA256, seed=seed, game_speed=0,
                    with_sfc=bool(dll), launcher_exit_code=0, forced_reason=None, validation_error=None,
                    harness_sha256=digest(BUILD / "SfcBenchHarness.dll"),
                    sfc_sha256=digest(dll) if dll else None)
    for key, value in expected.items():
        if meta[key] != value:
            raise ValueError(f"{out.name}: inconsistent {key}")
    opts = argparse.Namespace(run_id=out.name, swap_spawns=swap, seed=seed, headless=True, fast_forward=True,
                              strict_frames=True, max_frames=1500, sample_interval=30, with_sfc=bool(dll))
    validate_run(out, opts, TEST_MAP_SHA256)
    seeds = re.findall(rb"Seed is ([\da-fA-F]+)", (out / "debug.log").read_bytes())
    if [int(s, 16) for s in seeds] != [seed, seed]:
        raise ValueError(f"{out.name}: engine seed mismatch")
    loaded = b'Recognized DLL: "SmartFireControl.dll"' in (out / "syringe.log").read_bytes()
    if loaded != bool(dll):
        raise ValueError(f"{out.name}: unexpected DLL state")
    trace = out / "bench_trace.jsonl"
    samples = [json.loads(line) for line in trace.read_bytes().splitlines()]
    end = samples[-1]
    wave = samples[3]
    if (wave["frame"], wave["f_units"], wave["e_units"]) != (91, 335, 335):
        raise ValueError(f"{out.name}: missing wave")
    # Verify actual starting coordinates and which scripted wave we control.
    opening = samples[0]
    coords = (opening["f_cy"], opening["e_cy"])
    expected_y = (3968, 21376) if swap else (21376, 3968)
    wave_offset = wave["f_cy"] - wave["e_cy"]
    if coords != expected_y or (wave_offset >= 0 if swap else wave_offset <= 0):
        raise ValueError(f"{out.name}: unexpected starting positions or wave sides")
    summary = json.loads((out / "bench_summary.json").read_bytes())
    metrics = ["friendly_units", "enemy_units", "friendly_hp", "enemy_hp", "friendly_cost", "enemy_cost"]
    for metric in metrics:
        field = metric.replace("friendly_", "f_").replace("enemy_", "e_")
        if summary[metric] != end[field]:
            raise ValueError(f"{out.name}: inconsistent {metric}")
    if end["f_cost"] - end["e_cost"] != summary["net_econ"]:
        raise ValueError(f"{out.name}: inconsistent net value")
    row = dict(run_id=out.name, seed=seed, variant=variant,
               **{k: summary[k] for k in metrics + ["net_econ", "sim_fps"]},
               wall_seconds=meta["wall_seconds"], retargets=0, cease_fire=0, cycles=0, avg_us="")
    for frame in (301, 601, 901, 1201):
        sample = samples[(frame - 1) // 30]
        row[f"net_f{frame}"] = sample["f_cost"] - sample["e_cost"]
    if dll:
        log = (out / "SmartFireControl.log").read_text(encoding="utf-8", errors="replace")
        match = re.search(r"\[SOLVER\] Mode=2 .*?SilentRetargets=(\d+).*?CeaseFire=(\d+).*?"
                          r"Perf\(Cyc=(\d+) Avg=([\d.]+)", log)
        if not match or int(match[1]) == 0 or int(match[3]) == 0:
            raise ValueError(f"{out.name}: no active solver telemetry")
        row.update(retargets=int(match[1]), cease_fire=int(match[2]), cycles=int(match[3]),
                   avg_us=float(match[4]))
    row.update(trace_sha256=digest(trace), sfc_sha256=meta["sfc_sha256"],
               harness_sha256=meta["harness_sha256"], map_sha256=meta["map_sha256"])
    return row, samples


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sandbox", type=Path, required=True)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--variants", nargs="+", choices=[*VARIANTS, *COMBOS], default=VARIANTS)
    parser.add_argument("--seeds", type=int, nargs="+", default=SEEDS)
    parser.add_argument("--swap-spawns", action="store_true")
    parser.add_argument("--resume", action="store_true", help="Revalidate existing runs and run missing ones")
    parser.add_argument("--audit-only", action="store_true", help="Require all runs to exist")
    parser.add_argument("--late-samples", action="store_true", help="Include all net values after frame 1201")
    parser.add_argument("--csv", type=Path)
    args = parser.parse_args()
    if not re.fullmatch(r"[a-zA-Z0-9_-]{1,40}", args.tag):
        parser.error("invalid tag")
    if len(set(args.seeds)) != len(args.seeds) or len(set(args.variants)) != len(args.variants):
        parser.error("duplicate seeds or variants")
    if any(not 0 <= seed <= 0x7fffffff for seed in args.seeds):
        parser.error("invalid seed")
    if any(len(f"{args.tag}_{seed}_{v}") > 63 for seed in args.seeds for v in args.variants):
        parser.error("tag too long for selected seeds and variants")
    if "off" not in args.variants or "v21" not in args.variants:
        parser.error("include off and v21 as controls")
    sandbox = args.sandbox.resolve()
    if digest(sandbox / "Maps/Custom/test.map") != TEST_MAP_SHA256:
        parser.error("expected the original test.map")
    for name in args.variants:
        dll = dll_for(name)
        if dll and not dll.is_file():
            parser.error(f"missing {dll}")
    if args.csv and args.csv.exists():
        parser.error("choose a fresh CSV path")
    rows = []
    for i, seed in enumerate(args.seeds):
        traces, results = {}, {}
        shift = i % len(args.variants)
        for name in args.variants[shift:] + args.variants[:shift]:
            run_id = f"{args.tag}_{seed}_{name}"
            out = sandbox / "bench_out" / run_id
            if not args.audit_only and not (args.resume and out.exists()):
                launch(sandbox, run_id, seed, dll_for(name), args.swap_spawns)
            row, samples = audit(out, seed, name, args.swap_spawns)
            if args.late_samples:
                for t in samples:
                    if 1201 < t["frame"] < 1501:
                        row[f"net_f{t['frame']}"] = t["f_cost"] - t["e_cost"]
            results[name], traces[name] = row, samples
            print(run_id, row["net_econ"], flush=True)
        if len({digest(sandbox / "bench_out" / r["run_id"] / "spawn.ini")
                for r in results.values()}) != 1:
            raise ValueError(f"{seed}: spawn settings differ")
        if any(samples[:4] != traces["off"][:4] for samples in traces.values()):
            raise ValueError(f"{seed}: opening trace differs before or at the wave")
        for name in args.variants:
            row = results[name]
            for ref in ("off", "v21"):
                row[f"delta_vs_{ref}"] = row["net_econ"] - results[ref]["net_econ"]
                row[f"first_diff_vs_{ref}"] = next(
                    (a["frame"] for a, b in zip(traces[name], traces[ref]) if a != b), "")
            rows.append(row)
    if args.csv:
        with args.csv.open("x", encoding="utf-8", newline="") as stream:
            writer = csv.DictWriter(stream, fieldnames=rows[0], lineterminator="\n")
            writer.writeheader()
            writer.writerows(rows)
    for name in args.variants:
        values = [r["delta_vs_off"] for r in rows if r["variant"] == name]
        print(name, "vs off: mean", statistics.mean(values), "median", statistics.median(values),
              "positive", sum(x > 0 for x in values), "/", len(values))


if __name__ == "__main__":
    main()
