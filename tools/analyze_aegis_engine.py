"""Check headless Aegis matches and replay both planned and observed formations."""
import argparse
from collections import Counter
import csv
import hashlib
import json
from pathlib import Path
import re
from statistics import mean, median
import subprocess

from bench_aegis import FIELDS, ROOT, START, measure, opening, write_rows


def engine(folder, policy, seed, hashes):
    def check(condition, message):
        if not condition:
            raise ValueError(f"{folder.name}: {message}")

    meta = json.loads((folder / "runner_result.json").read_bytes())
    result = json.loads((folder / "bench_summary.json").read_bytes())
    check(not meta["forced_reason"] and not meta["validation_error"] and
          meta["trace_damage"] and meta["game_speed"] == 0 and meta["launcher_exit_code"] == 0 and
          result["headless"] and result["fast_forward"] and result["game_mode"] == 5 and
          result["exit_reason"] == "frame_cap" and (result["start_frame"], result["end_frame"]) == (1, 1501) and
          meta["run_id"] == result["run_id"] == folder.name and meta["seed"] == result["seed"] == seed,
          "incomplete or mismatched match")
    for key in ("map_sha256", "harness_sha256", "sfc_sha256"):
        label = policy if key == "sfc_sha256" else key
        check(hashes.setdefault(label, meta[key]) == meta[key], f"{key} changed")
    enabled = policy != "off"
    loaded = b'Recognized DLL: "SmartFireControl.dll"' in (folder / "syringe.log").read_bytes()
    check(meta["with_sfc"] == loaded == bool(meta["sfc_sha256"]) == enabled, "wrong DLL state")
    harness = (folder / "bench_harness.log").read_bytes()
    check(re.findall(rb"\[SEED\] GameMode=5 seed=(\d+)", harness) == [str(seed).encode()],
          "wrong in-game seed")
    if enabled:
        log = (folder / "SmartFireControl.log").read_bytes()
        check(re.search(rb"\[SOLVER\] Mode=2 .*SilentRetargets=[1-9]", log), "no solver activity")

    # Ignore the starting bases and subsequent AI construction. Follow the
    # original reinforcements by ID, including launches after the shooter dies.
    with (folder / "bench_units.csv").open(encoding="ascii") as f:
        units = [r for r in csv.DictReader(f) if int(r["frame"]) in (START, 1501)]
    start = [r for r in units if int(r["frame"]) == START and r["type"] in ("AEGIS", "JUMPJET")]
    ships = {r["id"] for r in start if r["type"] == "AEGIS" and r["side"] == "0"}
    jets = {r["id"] for r in start if r["type"] == "JUMPJET" and r["side"] == "1"}
    check(len(ships) == 9 and len(jets) == 33 and len(start) == 42 and
          all(r["hp"] == r["max_hp"] and r["rearm"] == "0" for r in start), "bad reinforcements")
    survivors = [r for r in units if r["frame"] == "1501" and r["id"] in ships]
    damage = 9 * 720 - sum(int(r["hp"]) for r in survivors)
    with (folder / "bench_damage.csv").open(encoding="ascii") as f:
        events = list(csv.DictReader(f))
    # Row order resolves kills and later detonations within the same frame.
    launched, detonated, killed, first = {}, {}, {}, {}
    useful = set()
    fired, intervals, repeats = [], [], []
    previous = {}
    ship_loss = air_loss = 0
    for index, r in enumerate(events):
        event, uid, frame = r["event"], r["bullet"], int(r["frame"])
        if r["wh"] == "JumpjetSSA" and event == "L" and r["attacker"] in jets:
            fired.append(frame)
        if event == "H" and r["victim"] in ships:
            ship_loss += int(r["before"]) - int(r["after"])
        if r["wh"] != "MedusaWH":
            continue
        if event == "L":
            check(r["attacker"] in ships and r["target"] in jets and uid not in launched, "foreign shot")
            launched[uid] = r["target"]
            first.setdefault(r["attacker"], r["target"])
            if r["attacker"] in previous:
                prev, when = previous[r["attacker"]]
                intervals.append(frame - when)
                if prev not in detonated and launched[prev] == r["target"]:
                    repeats.append(uid)
            previous[r["attacker"]] = (uid, frame)
            fired.append(frame)
        elif event == "D":
            check(uid in launched and uid not in detonated, "unmatched detonation")
            detonated[uid] = index
        elif event == "H" and r["victim"] in jets:
            check(uid in detonated, "unmatched damage")
            air_loss += int(r["before"]) - int(r["after"])
            if int(r["before"]) > int(r["after"]):
                useful.add(uid)
            if int(r["after"]) == 0:
                killed[r["victim"]] = (index, frame)
    check(len(first) == 9 and launched.keys() == detonated.keys(), "incomplete missile trace")
    check(killed.keys() == jets and air_loss == 33 * 135 and ship_loss == damage, "HP mismatch or timeout")
    flights = [int(events[detonated[r["bullet"]]]["frame"]) - int(r["frame"]) for r in events
               if r["wh"] == "MedusaWH" and r["event"] == "L"]
    lost = sum(uid not in useful and killed[target][0] < detonated[uid] for uid, target in launched.items())
    begin = min(fired)
    first_aa = next(int(r["frame"]) for r in events if r["event"] == "L" and r["wh"] == "MedusaWH")
    kills = {f"kills_{t}": sum(f < begin + t for _, f in killed.values())
             for t in (30, 60, 90, 120, 180, 240)}
    metrics = dict(launched=len(launched), lost=lost, no_damage=len(launched) - len(useful),
                   clear_frames=max(f for _, f in killed.values()) - begin + 1, damage_taken=damage,
                   ships_left=len(survivors), first_peak=max(Counter(first.values()).values()),
                   aa_delay=first_aa - begin, **kills)
    detail = dict(seed=seed, policy=policy, first_split="+".join(map(str, sorted(
        Counter(first.values()).values(), reverse=True))), first_frame=begin, first_aa=first_aa,
        last_kill=max(f for _, f in killed.values()), median_flight=median(flights),
        median_interval=median(intervals), repeat_before_detonation=len(repeats),
        repeats_no_damage=len(set(repeats) - useful))
    return start, metrics, detail


def replay(args, seed, policy, formation, sim):
    name = f"{formation}_{seed}_{policy}"
    trace = args.out / (name + ".csv")
    cmd = [sim.resolve(), "--wave", f"{formation}_{seed}.csv", "--wave-model", "nearest",
           "--seed", str(seed), "--damage-events", "--csv", trace.name]
    if args.rules:
        cmd.extend(["--rules", args.rules.resolve()])
    if policy != "off":
        cmd.append("--smart")
    log = subprocess.check_output(cmd, cwd=args.out, text=True, timeout=30)
    sim_row = measure(log, trace, formation, seed, policy)
    # The benchmark requires all Medusa rounds to be either harmful or lost.
    if f"harmful={sim_row['hits']} " not in log or not log.startswith(f"Launch {START+1},"):
        raise ValueError(f"Unexpected missile or timing model: {name}")
    return dict(sim_row, no_damage=sim_row["lost"], aa_delay=0)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="sandbox bench_out directory")
    parser.add_argument("--prefix", required=True)
    parser.add_argument("--out", type=Path, default=ROOT / "build/aegis-engine")
    parser.add_argument("--sim", type=Path, default=ROOT / "build/x86-release/sfc_sim.exe")
    parser.add_argument("--previous-sim", type=Path, help="include _old runs with the pre-armor simulator")
    parser.add_argument("--rules", type=Path)
    parser.add_argument("--seed", type=int, default=1337)
    parser.add_argument("--seeds", type=int, default=20)
    args = parser.parse_args()
    if args.seeds < 1:
        parser.error("Expected a positive seed count")
    args.out.mkdir(parents=True, exist_ok=True)
    policies = ("off", "old", "on") if args.previous_sim else ("off", "on")
    hashes, rows, details = {}, [], []
    for seed in range(args.seed, args.seed + args.seeds):
        opening(args.out / f"compact_{seed}.csv", "compact")
        for policy in policies:
            folder = args.folder / f"{args.prefix}_{seed}_{policy}"
            start, actual, detail = engine(folder, policy, seed, hashes)
            details.append(detail)
            if policy == "off":
                reference = start
                # Keep the same synthetic IDs as compact so per-shooter RNG
                # stays fixed when substituting the engine's opening positions.
                roster = sorted(start, key=lambda r: (r["side"], int(r["id"])))
                units = [dict((k, r[k]) for k in FIELDS[:-2]) for r in roster]
                for i, row in enumerate(units):
                    row.update(id=i + 1 if i < 9 else 101 + i - 9, way_x=-1, way_y=-1)
                write_rows(args.out / f"observed_{seed}.csv", units)
            elif start != reference:
                raise ValueError(f"Initial state changed: {folder}")
            sim = args.previous_sim if policy == "old" else args.sim
            for model in ("engine", "compact", "observed"):
                metrics = actual if model == "engine" else replay(args, seed, policy, model, sim)
                rows.append(dict(seed=seed, policy=policy, model=model, **{k: metrics[k] for k in actual}))
    data = (ROOT / "tools/Game Map/test_aegis.map").read_bytes().replace(b"\r\n", b"\n")
    if hashes["map_sha256"] not in {hashlib.sha256(s).hexdigest() for s in (data, data.replace(b"\n", b"\r\n"))}:
        raise ValueError("Unexpected map")
    if args.previous_sim and hashes["on"] == hashes["old"]:
        raise ValueError("Identical DLLs")
    hashes["sim"] = hashlib.sha256(args.sim.read_bytes()).hexdigest()
    if args.previous_sim:
        hashes["previous_sim"] = hashlib.sha256(args.previous_sim.read_bytes()).hexdigest()
        if hashes["sim"] == hashes["previous_sim"]:
            raise ValueError("Identical simulators")
    summary = []
    for policy in policies:
        for model in ("engine", "compact", "observed"):
            group = [r for r in rows if r["policy"] == policy and r["model"] == model]
            avg = {k: round(mean(r[k] for r in group), 3) for k in actual}
            pct = 100 * sum(r["lost"] for r in group) / sum(r["launched"] for r in group)
            summary.append(dict(policy=policy, model=model, runs=len(group), **avg, lost_pct=round(pct, 2)))
    write_rows(args.out / "runs.csv", rows)
    write_rows(args.out / "engine_shots.csv", details)
    write_rows(args.out / "summary.csv", summary)
    (args.out / "hashes.json").write_text(json.dumps(hashes, indent=2), encoding="ascii")
    print((args.out / "summary.csv").read_text(encoding="ascii"))


if __name__ == "__main__":
    main()
