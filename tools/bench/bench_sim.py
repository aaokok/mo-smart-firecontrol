"""Export a clean Contact opening, run offline pairs or score against independent games."""
import argparse
from collections import Counter, defaultdict
import configparser
import csv
import hashlib
import json
import math
from pathlib import Path
import re
import statistics
import subprocess
import sys
import time

TOOLS_DIR = Path(__file__).resolve().parents[1]
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from bench.analyze_bench_activity import FRAMES, PER_SIDE, summarize

ROOT = TOOLS_DIR.parent
MAP = ROOT / "tools/maps/test_contact.map"
FIELDS = "id side type x y hp max_hp cost ammo reload rearm team_id way_x way_y".split()
METRICS = "units hp cost net rearming targets hp_loss ground_speed".split()
MODELS = ("legacy", "squad", "flight", "routing", "combined", "reload", "split", "payload",
          "armor", "cadence", "staged", "cycle", "chain", "retaliate", "chainretaliate", "nearest")
AIR = {"JUMPJET", "COMA", "CRYO"}
GROUND = Counter({k: v for k, v in PER_SIDE.items() if k not in AIR})


def ground_map():
    """Strip air-team spawn actions from Contact, preserving all ground orders."""
    lines = []
    for line in MAP.read_text(encoding="utf-8").splitlines():
        if line.startswith(("04000016=", "05000016=")):  # entirely airborne wave
            continue
        if re.match(r"040000\d\d=\d+,107,", line):
            key, payload = line.split("=", 1)
            parts = payload.split(",")
            if len(parts) != 1 + 8 * int(parts[0]):
                raise ValueError("Unexpected Contact action format")
            kept = [parts[i:i+8] for i in range(1, len(parts), 8)
                    if not "03000008" <= parts[i+2] <= "03000015"]
            line = f"{key}={len(kept)}," + ",".join(",".join(a) for a in kept)
        lines.append(line.replace("Name=[2] SFC - Contact", "Name=[2] SFC - Ground"))
    return ("\n".join(lines) + "\n").encode()


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def validate(folder, ground=False):
    info = summarize(folder, GROUND if ground else PER_SIDE)
    meta = json.loads((folder / "runner_result.json").read_bytes())
    summary = json.loads((folder / "bench_summary.json").read_bytes())
    data = ground_map() if ground else MAP.read_bytes().replace(b"\r\n", b"\n")
    if info["map_sha256"] not in {hashlib.sha256(b).hexdigest()
                                  for b in (data, data.replace(b"\n", b"\r\n"))}:
        raise ValueError(f"{folder}: not the Contact map")
    if (summary["exit_reason"], summary["game_mode"], summary["end_frame"], summary["seed"],
            summary["run_id"], meta["game_speed"]) != ("frame_cap", 5, 1501, info["seed"], folder.name, 0):
        raise ValueError(f"{folder}: invalid match")
    loaded = b'Recognized DLL: "SmartFireControl.dll"' in (folder / "syringe.log").read_bytes()
    if loaded != bool(info["sfc"]) or loaded != bool(meta["sfc_sha256"]):
        raise ValueError(f"{folder}: unexpected solver state")
    if loaded:
        log = (folder / "SmartFireControl.log").read_bytes()
        if not re.search(rb"\[SOLVER\] Mode=2 .*?SilentRetargets=[1-9]\d*.*?Perf\(Cyc=[1-9]\d*", log):
            raise ValueError(f"{folder}: solver inactive")
    return info, meta


def routes():
    # Associate map orders with a squad composition, never an engine array index.
    cfg = configparser.ConfigParser(interpolation=None, strict=False)
    cfg.read(MAP, encoding="utf-8")
    result = {}
    for section in cfg["TeamTypes"].values():
        team = cfg[section]
        task = cfg[team["TaskForce"]]
        roster = tuple(sorted((name, int(count)) for key, value in task.items() if key.isdigit()
                              for count, name in [value.split(",")]))
        script = cfg[team["Script"]]
        dest = (-1, -1)
        if script["0"].startswith("3,"):
            cell = int(cfg["Waypoints"][script["0"].split(",")[1]])
            dest = (cell % 1000 * 256 + 128, cell // 1000 * 256 + 128)
        elif script["0"] != "0,1":
            raise ValueError(f"Unsupported script {team['Script']}")
        if result.setdefault(roster, dest) != dest:
            raise ValueError("Ambiguous squad route")
    return result


def prepare(folder, output):
    info, _ = validate(folder)
    if info["sfc"] or info["spawn"] != "A":
        raise ValueError("Use a vanilla A opening, before any solver assignments")
    rows = []
    teams = defaultdict(Counter)
    with (folder / "bench_units.csv").open(newline="") as stream:
        for r in csv.DictReader(stream):
            if int(r["frame"]) != 91 or r["type"] == "AMCV":
                continue
            if (r["hp"] != r["max_hp"] or any(int(r[k]) for k in
                    ("target", "master_id", "rearm", "emp", "rank", "burst")) or int(r["team_id"]) <= 0):
                raise ValueError("Expected fresh squads before engagement")
            teams[r["team_id"]][r["type"]] += 1
            rows.append(r)
    if len(teams) != 52 or len(rows) != 668:
        raise ValueError("Incomplete Contact opening")
    orders = routes()
    for r in rows:
        roster = tuple(sorted(teams[r["team_id"]].items()))
        r["way_x"], r["way_y"] = orders[roster]
    write(output, rows, FIELDS)
    print(f"Exported {len(rows)} units in {len(teams)} squads to {output}")


def write(path, rows, fields=None):
    with path.open("w", newline="", encoding="ascii") as stream:
        writer = csv.DictWriter(stream, fieldnames=fields or list(rows[0]),
                                extrasaction="ignore", lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


def measure(path, ground=False):
    frames = defaultdict(dict)
    with path.open(newline="") as stream:
        for row in csv.DictReader(stream):
            f, uid = int(row["frame"]), int(row["id"])
            if f not in FRAMES or row["type"] == "AMCV":
                continue
            if uid in frames[f] or row["side"] not in ("0", "1"):
                raise ValueError(f"{path}: invalid unit {uid} at {f}")
            frames[f][uid] = row
    if sorted(frames) != list(FRAMES):
        raise ValueError(f"{path}: incomplete sample sequence")
    for side in ("0", "1"):
        if Counter(r["type"] for r in frames[91].values() if r["side"] == side) != (GROUND if ground else PER_SIDE):
            raise ValueError(f"{path}: invalid opening")
    result = {}
    for f in FRAMES:
        # Follow the same reinforcement IDs through mind control. No bases or later production.
        units = [r for uid, r in frames[f].items() if uid in frames[91]]
        result[f] = dict(units=len(units), hp=round(sum(float(r["hp"]) for r in units), 2),
                         cost=sum(int(r["cost"]) for r in units),
                         net=sum(int(r["cost"]) * (1 if r["side"] == "0" else -1) for r in units),
                         rearming=sum(int(r["rearm"]) > 0 for r in units),
                         targets=len({int(r["target_id"]) for r in units if int(r["target_id"])}))
        # Diff aggregate HP so control transfers cannot masquerade as damage.
        prev = f - FRAMES.step
        if prev in result:
            result[f]["hp_loss"] = result[prev]["hp"] - result[f]["hp"]
            speeds = [math.hypot(int(r["x"]) - int(old["x"]), int(r["y"]) - int(old["y"])) / FRAMES.step
                      for r in units if r["type"] in GROUND and (old := frames[prev].get(int(r["id"])))]
            # No surviving ground units means zero movement, not a dropped late sample.
            result[f]["ground_speed"] = statistics.mean(speeds) if speeds else 0.0
    return result


def check_physics(row, name):
    """Use the same accounting checks for simulator output and the archived CSV."""
    counts = [float(row[k]) for k in ("launched", "resolved", "primary", "lost", "harmful", "detours", "waits")]
    launched, resolved, primary, lost, harmful, _, _ = counts
    effective, applied, excess, delayed = amounts = [float(row[k]) for k in
                                                   ("effective", "applied", "excess", "delayed")]
    if (not all(v.is_integer() and v >= 0 for v in counts)
            or not all(math.isfinite(v) and v >= 0 for v in amounts)
            or not harmful <= resolved <= launched or primary + lost > resolved
            or delayed > applied or abs(effective - excess - applied) > 0.002):
        raise ValueError(f"{name}: inconsistent damage accounting")


def simulate(args, seed, spawn, smart, model):
    name = f"{seed}_{spawn}_{'on' if smart else 'off'}_{model}"
    start = args.opening.resolve()
    if spawn == "B" or args.ground:
        with start.open(newline="") as stream:
            rows = [r for r in csv.DictReader(stream) if not args.ground or r["type"] not in AIR]
        if spawn == "B":
            for r in rows:
                r["side"] = 1 - int(r["side"])
        start = args.out / f"opening_{spawn}.csv"
        if start.resolve() == args.opening.resolve():
            raise ValueError("Choose a different opening path")
        write(start, rows, FIELDS)
    path = args.out / (name + ".csv")
    cmd = [args.sim, "--wave", start, "--csv", path, "--seed", str(seed)]
    if args.rules:
        cmd += ["--rules", args.rules]
    if smart:
        cmd.append("--smart")
    if args.trace_damage:
        cmd.append("--damage-events")
    if model == "legacy":
        cmd.append("--legacy-wave")
    elif model != "squad":
        cmd += ["--wave-model", model]
    begin = time.perf_counter()
    proc = subprocess.run(cmd, check=True, timeout=60, stdout=subprocess.PIPE, text=True)
    elapsed = round(time.perf_counter() - begin, 3)
    physics = {}
    for line in proc.stdout.splitlines():
        if line.startswith("Physics "):
            physics = {k: float(v) for k, v in (tok.split("=") for tok in line.split()[1:])}
            check_physics(physics, name)
    if model not in ("legacy", "squad") and not physics:
        raise ValueError(f"{name}: missing model telemetry")
    if args.trace_damage:
        events = [line.removeprefix("Payload ") for line in proc.stdout.splitlines() if line.startswith("Payload ")]
        fields = "frame,attacker,target,wh,primary,applied,excess,rad,rad_excess"
        payloads = list(csv.DictReader([fields, *events]))
        for key in ("applied", "excess"):
            if not physics or abs(sum(float(e[key]) for e in payloads) - physics[key]) > 0.002:
                raise ValueError(f"{name}: inconsistent {key} in damage trace")
        (args.out / (name + "_damage.csv")).write_text("\n".join([fields, *events]) + "\n", encoding="ascii")
    return measure(path, args.ground), elapsed, physics


def paired_deltas(rows):
    grouped = defaultdict(dict)
    for row in rows:
        key = row["roster"], row["model"], row["seed"], row["spawn"], row.get("split")
        group = grouped[key]
        flag = int(row["sfc"])
        if flag not in (0, 1) or flag in group:
            raise ValueError(f"Invalid or duplicate SFC state {flag} for {key}")
        group[flag] = row
    pairs = []
    for (roster, model, seed, spawn, split), group in grouped.items():
        if group.keys() != {0, 1}:
            continue
        off, on = group[0], group[1]
        pair = dict(roster=roster, model=model, seed=seed, spawn=spawn)
        for f in (301, 601, 901, 1501):
            for prefix in ("sim", "live"):
                key = f"{prefix}_net_{f}"
                if key in on:
                    pair[f"{prefix}_gain_{f}"] = int(on[key]) - int(off[key])
        if split is not None:
            pair["split"] = split
        pairs.append(pair)
    return pairs


def evaluate(args):
    args.out.mkdir(exist_ok=True, parents=True)
    if args.opening.resolve() in {(args.out / name).resolve() for name in ("summary.csv", "pairs.csv")}:
        raise ValueError("Keep the opening separate from result files")
    rows = []
    if args.command == "run":
        games = [(seed, side, smart, None) for seed in dict.fromkeys(args.seeds)
                 for side in ("A", "B") for smart in (False, True)]
    else:
        games = []
        seen = set()
        harnesses, solvers = set(), set()
        for folder in args.folders:
            info, meta = validate(folder, args.ground)
            harnesses.add(meta["harness_sha256"])
            if info["sfc"]:
                solvers.add(meta["sfc_sha256"])
            if len(harnesses) > 1 or len(solvers) > 1:
                raise ValueError("Score different harness/solver builds separately")
            key = info["seed"], info["spawn"], bool(info["sfc"])
            if key in seen:
                raise ValueError(f"Duplicate case {key}")
            seen.add(key)
            games.append((*key, (folder, meta)))
    for seed, spawn, smart, source in games:
        if not 0 < seed <= 0x7fffffff:
            raise ValueError("Use a positive engine seed")
        if source:
            folder, meta = source
            live = measure(folder / "bench_units.csv", args.ground)
        models = args.models or (("legacy", "squad") if source else ("squad",))
        for model in dict.fromkeys(models):
            pred, elapsed, physics = simulate(args, seed, spawn, smart, model)
            row = dict(roster="ground" if args.ground else "contact",
                       seed=seed, spawn=spawn, sfc=int(smart), model=model,
                       sim_sec=elapsed, opening_sha256=digest(args.opening))
            row.update(physics)
            if source:
                row.update(run=folder.name, live_sec=meta["wall_seconds"],
                           units_sha256=digest(folder / "bench_units.csv"), sfc_sha256=meta["sfc_sha256"])
                for key in METRICS:
                    row["mae_" + key] = round(statistics.mean(
                        abs(live[f][key] - pred[f][key]) for f in FRAMES if f > 91), 4)
            for f in (301, 601, 901, 1501):
                for key in ("units", "hp", "cost", "net"):
                    row[f"sim_{key}_{f}"] = pred[f][key]
                    if source:
                        row[f"live_{key}_{f}"] = live[f][key]
            rows.append(row)
    pairs = paired_deltas(rows)
    write(args.out / "summary.csv", rows)
    if pairs:
        write(args.out / "pairs.csv", pairs)
        for model in sorted({p["model"] for p in pairs}):
            chosen = [p for p in pairs if p["model"] == model]
            for key in ("sim_gain_1501", "live_gain_1501"):
                if key in chosen[0]:
                    print(f"{model} {key} mean={statistics.mean(p[key] for p in chosen):+.0f}"
                          f" ({len(chosen)} paired cases)")
    print(f"Wrote {len(rows)} results to {args.out / 'summary.csv'}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    ground = commands.add_parser("ground-map", help="create the ground-only validation fixture")
    ground.add_argument("path", type=Path)
    export = commands.add_parser("prepare", help="export only frame 91 from a vanilla A capture")
    export.add_argument("folder", type=Path)
    export.add_argument("opening", type=Path)
    run = commands.add_parser("run", help="offline pairs on both sides, no game needed")
    run.add_argument("--seeds", type=int, nargs="+", required=True)
    score = commands.add_parser("score", help="compare wave models with separate live traces")
    score.add_argument("folders", type=Path, nargs="+")
    for child in (run, score):
        child.add_argument("--models", nargs="+", choices=MODELS,
                           help="Models on the same opening (run default: squad, score default: legacy squad)")
        child.add_argument("--ground", action="store_true", help="omit all air squads")
        child.add_argument("--trace-damage", action="store_true", help="save ordinary damage totals per detonation")
        child.add_argument("--opening", type=Path, default=ROOT / "docs/bench/contact_opening.csv")
        child.add_argument("--sim", type=Path, default=ROOT / "build/x86-release/sfc_sim.exe")
        child.add_argument("--rules", type=Path)
        child.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    if args.command == "ground-map":
        with args.path.open("xb") as stream:
            stream.write(ground_map().replace(b"\n", b"\r\n"))
    elif args.command == "prepare":
        prepare(args.folder, args.opening)
    else:
        evaluate(args)


if __name__ == "__main__":
    main()
