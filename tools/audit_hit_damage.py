"""Validate sandbox hit probes, or compare phase-one runs with the armor-only archive."""
import argparse
import hashlib
import json
import re
import struct
from collections import Counter, defaultdict
from pathlib import Path
from statistics import mean

from analyze_aegis_engine import engine
from audit_infantry_armor import require, rows
from bench.bench_sim import ROOT, digest, measure, simulate, validate, write
from prepare_hit_maps import fixtures

TABLE = ROOT / "docs/bench"


def metadata(folder):
    meta = json.loads((folder / "runner_result.json").read_bytes())
    require(meta["run_id"] == folder.name and meta["launcher_exit_code"] == 0 and
            not meta["validation_error"] and not meta["forced_reason"], folder)
    return meta


def check_hits(folder):
    """Join to the actual HP write, retaining overkill as a separate quantity."""
    meta = metadata(folder)
    require(meta["trace_damage"], folder)
    raw = defaultdict(list)
    for r in rows(folder / "bench_damage.csv"):
        if r["event"] in ("L", "H"):
            uid = r["attacker"] if r["event"] == "L" else r["victim"]
            raw[r["event"], r["bullet"], r["context"], uid, r["wh"]].append(r)
    counters = defaultdict(Counter)
    for r in rows(folder / "bench_damage.csv.check.csv"):
        k = r["event"], r["bullet"], r["context"], r["id"], r["wh"]
        require(raw[k], f"unmatched probe {k}")
        original = raw[k].pop(0)
        require(original["amount"] == r["observed"], f"wrong damage {k}")
        c = counters[r["event"], int(r["rank"])]
        c["samples"] += 1
        c["exact"] += r["expected"] == r["observed"]
        if r["event"] == "H":
            c["native"] += r["native"] == r["observed"]
            c["center"] += r["distance"] == "0"
            if r["distance"] == "0":
                # Isolate the old continuous receive calculation. Hold the
                # observed projectile, rank and armor constant for both.
                v32 = struct.unpack("f", struct.pack("f", float(r["verses"])))[0]
                continuous = int(r["raw"]) * v32 / (float(r["armor"]) * float(r["stronger"]))
                c["continuous_abs_error"] += abs(continuous - int(r["observed"]))
                c["continuous_over_half"] += abs(continuous - int(r["observed"])) > 0.5
            c["prone"] += bool(int(r["flags"]) & 64)
            c["stronger"] += float(r["stronger"]) != 1
            c["hp_exact"] += min(int(original["before"]), int(r["expected"])) == (
                int(original["before"]) - int(original["after"]))
    require(counters, f"empty sample {folder}")
    fields = ["samples", "exact", "native", "center", "prone", "stronger", "hp_exact",
              "continuous_abs_error", "continuous_over_half"]
    return [dict(run=folder.name, event=event, rank=rank, **{k: c[k] for k in fields})
            for (event, rank), c in sorted(counters.items())]


def check_immunity(root, prefix):
    """Check zero-damage cases from detonation logs, which don't emit H rows."""
    maps = {label: hashlib.sha256(data).hexdigest() for label, data in fixtures()}
    results = []
    for label in ("rad0", "rad1", "rad2", "poison", "psy"):
        folder = root / f"{prefix}_{label}"
        meta = metadata(folder)
        require(meta["map_sha256"] == maps[label] and meta["trace_damage"] and meta["seed"] == 1337 and
                meta["with_sfc"] == (label == "rad2"), folder)
        end = json.loads((folder / "bench_summary.json").read_bytes())
        require(end["end_frame"] == 451, folder)
        events = Counter(r["event"] for r in rows(folder / "bench_damage.csv")
                         if r["wh"] == "MedusaWH")
        require(events["L"] >= events["D"] > 0, f"no missile sample: {folder}")
        require((events["H"] > 0) == (label == "rad0"), f"immunity mismatch: {folder}")
        results.append({"run": folder.name, "auto": int(meta["with_sfc"]), "launches": events["L"],
                        "detonations": events["D"], "hits": events["H"], "map_sha256": meta["map_sha256"]})
    require(results[1]["map_sha256"] == results[2]["map_sha256"], "different radiation maps")
    return results


def paired(before, after, seed, builds):
    for label, path in (("before", before), ("after", after)):
        m = metadata(path)
        require(m["seed"] == seed and m["with_sfc"] and m["game_speed"] == 0, path)
        require(builds.setdefault(label, m["sfc_sha256"]) == m["sfc_sha256"], path)
        require(m["harness_sha256"] == builds["harness_sha256"], path)
        start = (m["map_sha256"], digest(path / "spawn.ini"),
                 (path / "bench_trace.jsonl").read_bytes().splitlines()[:4])
        if label == "before":
            reference = start
        else:
            require(start == reference, f"opening changed {path}")
    require(builds["after"] != builds["before"], "identical solver binaries")


def compare_pairs(args, builds):
    root = args.bench_out
    result = []
    args.opening = TABLE / "contact_opening.csv"
    args.trace_damage = False
    for ref in rows(TABLE / "armor_pairs.csv"):
        seed, spawn = int(ref["seed"]), ref["spawn"]
        args.ground = ref["roster"] == "ground"
        name = ref["archive"]
        before, after = root / f"arm27_new_{name}", root / f"{args.prefix}_{name}"
        paired(before, after, seed, builds)
        require(digest(before / "bench_units.csv") == ref["new_units_sha256"], before)
        row = {"roster": ref["roster"], "seed": seed, "spawn": spawn, "run": after.name,
               "live_off": int(ref["live_off"]), "sim_off_before": int(ref["sim_off"]),
               "sim_before": int(ref["sim_new"])}
        for label, folder in (("before", before), ("after", after)):
            info, _ = validate(folder, args.ground)
            require((info["seed"], info["spawn"]) == (seed, spawn), folder)
            row[f"live_{label}"] = measure(folder / "bench_units.csv", args.ground)[1501]["net"]
            log = (folder / "SmartFireControl.log").read_bytes()
            perf = re.findall(rb"Perf\(Cyc=\d+ Avg=([\d.]+) Max=[\d.]+ ActN=\d+ ActAvg=([\d.]+)", log)
            row[f"active_us_{label}"] = float(perf[-1][1])
        require(row["live_before"] == int(ref["live_new"]), before)
        for smart, key in ((False, "sim_off_after"), (True, "sim_after")):
            sim, _, _ = simulate(args, seed, spawn, smart, "cycle")
            row[key] = sim[1501]["net"]
        row["live_delta"] = row["live_after"] - row["live_before"]
        row["sim_delta"] = row["sim_after"] - row["sim_before"]
        row["units_sha256"] = digest(after / "bench_units.csv")
        result.append(row)
    require(len({(r["roster"], r["seed"], r["spawn"]) for r in result}) == 28, "incomplete matrix")
    write(args.out / "hit_pairs.csv", result)
    for roster in ("contact", "ground", "all"):
        group = [r for r in result if roster in ("all", r["roster"])]
        print(roster, "live net gain before/after", *(mean(r["live_" + k] - r["live_off"] for r in group)
                                                      for k in ("before", "after")))


def compare_aegis(args, builds, archive):
    root = args.bench_out
    hashes, aa = {}, []
    for seed in range(1337, 1357):
        before, after = root / f"aa27_{seed}_on", root / f"{args.prefix}_{seed}_on"
        paired(before, after, seed, builds)
        for label, folder in (("before", before), ("after", after)):
            start, metrics, detail = engine(folder, label, seed, hashes)
            if label == "before":
                reference = start
            else:
                require(start == reference, folder)
            aa.append(dict(seed=seed, version=label, split=detail["first_split"], **metrics,
                           units_sha256=digest(folder / "bench_units.csv")))
    require(hashes["map_sha256"] == archive["map_sha256"], "Aegis map changed")
    write(args.out / "hit_aegis.csv", aa)


def compare_history(args, builds):
    root = args.bench_out
    history = []
    for ref in rows(TABLE / "armor_history.csv"):
        seed = int(ref["seed"])
        before, after = root / f"arm27_hist_{seed}_new21", root / f"{args.prefix}_hist_{seed}"
        paired(before, after, seed, builds)
        require(digest(before / "bench_trace.jsonl") == ref["new21_sha256"], before)
        for folder in (before, after):
            log = (folder / "SmartFireControl.log").read_bytes()
            require(re.search(rb"\[SOLVER\] Mode=2 .*?SilentRetargets=[1-9]", log), folder)
            seeds = re.findall(rb"Seed is ([\da-fA-F]+)", (folder / "debug.log").read_bytes())
            require([int(s, 16) for s in seeds] == [seed, seed], folder)
        end = json.loads((after / "bench_trace.jsonl").read_bytes().splitlines()[-1])
        require(end["frame"] == 1501, after)
        history.append({"seed": seed, "off": ref["off"], "before": ref["new21"],
                        "after": end["f_cost"] - end["e_cost"],
                        "trace_sha256": digest(after / "bench_trace.jsonl")})
    write(args.out / "hit_history.csv", history)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bench_out", type=Path)
    parser.add_argument("--prefix", default="hit27")
    parser.add_argument("--out", type=Path, default=ROOT / "build/hit-audit")
    parser.add_argument("--sim", type=Path, default=ROOT / "build/x86-release/sfc_sim.exe")
    parser.add_argument("--rules", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--probes", nargs="+", help="Only check the listed hit-audit run IDs")
    mode.add_argument("--immunity", metavar="PREFIX", help="Check the five Aegis immunity runs")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    if args.immunity:
        write(args.out / "hit_immunity.csv", check_immunity(args.bench_out, args.immunity))
        return
    if args.probes:
        data = [r for name in args.probes for r in check_hits(args.bench_out / name)]
        write(args.out / "hit_probes.csv", data)
        for event in ("L", "H"):
            selected = [r for r in data if r["event"] == event]
            print(event, sum(r["exact"] for r in selected), "/", sum(r["samples"] for r in selected))
        for row in data:
            require(row["exact"] == row["samples"], f"damage mismatch: {row}")
            if row["event"] == "H":
                require(row["hp_exact"] == row["samples"], f"health mismatch: {row}")
        return
    archive = json.loads((TABLE / "aegis_hashes.json").read_bytes())
    builds = {"before": archive["on"], "harness_sha256": archive["harness_sha256"], "sim": digest(args.sim)}
    compare_pairs(args, builds)
    compare_aegis(args, builds, archive)
    compare_history(args, builds)
    (args.out / "hit_hashes.json").write_text(json.dumps(builds, indent=2) + "\n", encoding="ascii")


if __name__ == "__main__":
    main()
