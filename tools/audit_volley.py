"""Compare completed MO 3.3.6 headless archives with the frozen stage-one results."""

import argparse
import hashlib
import json
import re
from collections import defaultdict
from pathlib import Path
from statistics import mean, stdev

from analyze_aegis_engine import engine
from audit_hit_damage import TABLE, metadata, paired
from audit_infantry_armor import require, rows
from bench_pressure import SCENARIOS, SEEDS, fixture
from bench_pressure import measure as pressure_net
from bench.bench_sim import ROOT, digest, measure, simulate, validate, write


def active(folder):
    log = (folder / "SmartFireControl.log").read_bytes()
    stats = re.findall(
        rb"\[SOLVER\] Mode=2 .*?SilentRetargets=(\d+).*?ActN=(\d+) ActAvg=([\d.]+)", log
    )
    require(stats and int(stats[-1][1]) > 0, folder)
    return float(stats[-1][2])


def summarize(label, group):
    # Swap halves share a seed. Treat each seed as a single observation.
    pairs = defaultdict(list)
    for r in group:
        pairs[r["seed"]].append(r["delta"])
    m = [mean(x) for x in pairs.values()]
    n = len(m)
    half = {4: 3.1824, 7: 2.4469, 8: 2.3646, 14: 2.1604}[n] * stdev(m) / n**0.5

    def avg(key):
        return round(mean(r[key] for r in group), 2)

    result = {
        "case": label,
        "runs": len(group),
        "seeds": n,
        "off": avg("off"),
        "p1": avg("p1"),
        "p2": avg("p2"),
        "gain1": round(mean(r["p1"] - r["off"] for r in group), 2),
        "gain2": round(mean(r["p2"] - r["off"] for r in group), 2),
        "delta": avg("delta"),
        "lo": round(mean(m) - half, 2),
        "hi": round(mean(m) + half, 2),
        "better": sum(r["delta"] > 0 for r in group),
        "worse": sum(r["delta"] < 0 for r in group),
        "same_trace": sum(r["same_trace"] for r in group),
    }
    for v in ("off", "p1", "p2"):
        result[f"ahead_{v}"] = sum(r[v] > 0 for r in group)
    print(
        label,
        result["gain1"],
        result["gain2"],
        result["delta"],
        result["better"],
        result["worse"],
    )
    return result


def compare_waves(root, builds):
    results = []
    for ref in rows(TABLE / "hit_pairs.csv"):
        seed, spawn = int(ref["seed"]), ref["spawn"]
        ground = ref["roster"] == "ground"
        before, after = root / ref["run"], root / ref["run"].replace("hit27_", "vol28_")
        paired(before, after, seed, builds)
        require(digest(before / "bench_units.csv") == ref["units_sha256"], before)
        r = {
            "case": ref["roster"],
            "seed": seed,
            "spawn": spawn,
            "off": int(ref["live_off"]),
        }
        for label, folder in (("p1", before), ("p2", after)):
            info, _ = validate(folder, ground)
            require((info["seed"], info["spawn"]) == (seed, spawn), folder)
            r[label] = measure(folder / "bench_units.csv", ground)[1501]["net"]
            r[label + "_us"] = active(folder)
            r[label + "_hash"] = digest(folder / "bench_units.csv")
        require(r["p1"] == int(ref["live_after"]), before)
        results.append(
            dict(
                **r,
                delta=r["p2"] - r["p1"],
                same_trace=int(r["p1_hash"] == r["p2_hash"]),
            )
        )
    require(
        len({(r["case"], r["seed"], r["spawn"]) for r in results}) == 28,
        "wave coverage",
    )
    return results


def compare_aa(root, builds):
    archive = json.loads((TABLE / "aegis_hashes.json").read_bytes())
    hashes = {"map_sha256": archive["map_sha256"]}
    result = []
    refs = {
        int(r["seed"]): r
        for r in rows(TABLE / "hit_aegis.csv")
        if r["version"] == "after"
    }
    for seed in range(1337, 1357):
        before, after = root / f"hit27_{seed}_on", root / f"vol28_{seed}_on"
        paired(before, after, seed, builds)
        require(
            digest(before / "bench_units.csv") == refs[seed]["units_sha256"], before
        )
        for label, folder in (("p1", before), ("p2", after)):
            start, metrics, detail = engine(folder, label, seed, hashes)
            if label == "p1":
                opening = start
            else:
                require(opening == start, folder)
            result.append(
                dict(
                    seed=seed,
                    version=label,
                    split=detail["first_split"],
                    **metrics,
                    units_sha256=digest(folder / "bench_units.csv"),
                )
            )
    return result


def compare_history(root, builds):
    result = []
    for ref in rows(TABLE / "hit_history.csv"):
        seed = int(ref["seed"])
        before, after = root / f"hit27_hist_{seed}", root / f"vol28_hist_{seed}"
        paired(before, after, seed, builds)
        require(digest(before / "bench_trace.jsonl") == ref["trace_sha256"], before)
        r = {"case": "history", "seed": seed, "spawn": "A", "off": int(ref["off"])}
        for label, folder in (("p1", before), ("p2", after)):
            frames = (folder / "bench_trace.jsonl").read_bytes().splitlines()
            end = json.loads(frames[-1])
            seeds = re.findall(
                rb"Seed is ([\da-fA-F]+)", (folder / "debug.log").read_bytes()
            )
            require(
                [int(s, 16) for s in seeds] == [seed, seed] and end["frame"] == 1501,
                folder,
            )
            r[label] = end["f_cost"] - end["e_cost"]
            r[label + "_hash"] = digest(folder / "bench_trace.jsonl")
            r[label + "_us"] = active(folder)
        require(r["p1"] == int(ref["after"]), before)
        result.append(
            dict(
                **r,
                delta=r["p2"] - r["p1"],
                same_trace=int(r["p1_hash"] == r["p2_hash"]),
            )
        )
    require(len(result) == 8, "history coverage")
    return result


def pressure_sample(folder, case, pos, seed, dll, harness):
    m = metadata(folder)
    summary = json.loads((folder / "bench_summary.json").read_bytes())
    require(
        m["trace_damage"]
        and m["game_speed"] == 0
        and m["map_sha256"] == hashlib.sha256(fixture(case, pos)).hexdigest()
        and m["sfc_sha256"] == dll
        and m["harness_sha256"] == harness
        and m["seed"] == summary["seed"] == seed
        and summary["exit_reason"] == "frame_cap"
        and summary["headless"]
        and summary["fast_forward"]
        and summary["game_mode"] == 5
        and summary["start_frame"] == 1
        and summary["end_frame"] == 1501,
        folder,
    )
    log = (folder / "bench_harness.log").read_bytes()
    require(
        re.findall(rb"\[SEED\] GameMode=5 seed=(\d+)", log) == [str(seed).encode()],
        folder,
    )
    loaded = (
        b'Recognized DLL: "SmartFireControl.dll"'
        in (folder / "syringe.log").read_bytes()
    )
    require(loaded == bool(dll) == m["with_sfc"], folder)
    spawn = (folder / "spawn.ini").read_text()
    require(
        f"[SpawnLocations]\nMulti1={int(pos == 'B')}\nMulti2={int(pos == 'A')}"
        in spawn,
        folder,
    )
    return pressure_net(folder, case), (
        spawn,
        (folder / "bench_trace.jsonl").read_bytes().splitlines()[:4],
    )


def compare_pressure(root, builds):
    result = []
    for case in SCENARIOS:
        for seed in SEEDS:
            for spawn in "AB":
                r = {"case": case, "seed": seed, "spawn": spawn}
                for label, dll in (
                    ("off", None),
                    ("p1", builds["before"]),
                    ("p2", builds["after"]),
                ):
                    folder = root / f"press28_{case}_{spawn}_{seed}_{label}"
                    net, start = pressure_sample(
                        folder, case, spawn, seed, dll, builds["harness_sha256"]
                    )
                    if label == "off":
                        opening = start
                    else:
                        require(start == opening, folder)
                        r[label + "_us"] = active(folder)
                    r[label] = net["net"]
                    for side in ("own", "enemy"):
                        key = side + "_start"
                        require(r.setdefault(key, net[key]) == net[key], folder)
                        r[label + "_" + side] = net[side + "_left"]
                    r[label + "_hash"] = digest(folder / "bench_units.csv")
                result.append(
                    dict(
                        **r,
                        delta=r["p2"] - r["p1"],
                        same_trace=int(r["p1_hash"] == r["p2_hash"]),
                    )
                )
    return result


def compare_cycle(args):
    args.opening = TABLE / "contact_opening.csv"
    args.trace_damage = False
    results = []
    for ref in rows(TABLE / "hit_pairs.csv"):
        seed, spawn = int(ref["seed"]), ref["spawn"]
        args.ground = ref["roster"] == "ground"
        r = {
            "case": ref["roster"],
            "seed": seed,
            "spawn": spawn,
            "p1_off": int(ref["sim_off_after"]),
            "p1": int(ref["sim_after"]),
        }
        for smart, key in ((False, "p2_off"), (True, "p2")):
            sim, _, _ = simulate(args, seed, spawn, smart, "cycle")
            r[key] = sim[1501]["net"]
        r["delta"] = (r["p2"] - r["p2_off"]) - (r["p1"] - r["p1_off"])
        results.append(r)
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bench_out", type=Path)
    parser.add_argument("--out", type=Path, default=ROOT / "build/volley-audit")
    parser.add_argument(
        "--sim",
        type=Path,
        help="Also reproduce the cycle comparison with this executable",
    )
    parser.add_argument("--rules", type=Path)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    baseline = json.loads((TABLE / "hit_hashes.json").read_bytes())
    builds = {"before": baseline["after"], "harness_sha256": baseline["harness_sha256"]}
    waves = compare_waves(args.bench_out, builds)
    write(args.out / "volley_waves.csv", waves)
    summaries = [
        summarize(case, [r for r in waves if r["case"] == case])
        for case in ("contact", "ground")
    ]
    summaries.append(summarize("both", waves))
    write(args.out / "volley_aegis.csv", compare_aa(args.bench_out, builds))
    history = compare_history(args.bench_out, builds)
    write(args.out / "volley_history.csv", history)
    summaries.append(summarize("history", history))
    pressure = compare_pressure(args.bench_out, builds)
    write(args.out / "volley_pressure.csv", pressure)
    summaries.extend(
        summarize(case, [r for r in pressure if r["case"] == case])
        for case in SCENARIOS
    )
    write(args.out / "volley_summary.csv", summaries)
    if args.sim:
        builds["sim"] = digest(args.sim)
        write(args.out / "volley_cycle.csv", compare_cycle(args))
    (args.out / "volley_hashes.json").write_text(
        json.dumps(builds, indent=2) + "\n", encoding="ascii"
    )


if __name__ == "__main__":
    main()
