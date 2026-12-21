"""Compare only the scripted reinforcements in 1500-frame test/contact runs."""
import argparse
from collections import Counter, defaultdict
import csv
import json
from pathlib import Path
import re
import sys


PER_SIDE = Counter(E2=120, SHOCK=50, YURI=8, AERO2=8, MAMM=16, PANTHER=16,
                   ABRM=12, TTNK=12, CHRTNK=4, COON=4, JUMPJET=50, CRYO=6,
                   COMA=12, EMPR=8, SEITAAD=8)
FRAMES = range(91, 1502, 30)


def summarize(folder, roster=PER_SIDE):
    meta = json.loads((folder / "runner_result.json").read_bytes())
    if (meta["run_id"] != folder.name or meta["launcher_exit_code"] != 0
            or meta["forced_reason"] or meta["validation_error"]):
        raise ValueError(f"{folder}: failed run")
    seeds = re.findall(rb"Seed is ([\da-fA-F]+)", (folder / "debug.log").read_bytes())
    if [int(s, 16) for s in seeds] != [meta["seed"]] * 2:
        raise ValueError(f"{folder}: wrong seed")
    samples = [json.loads(line) for line in (folder / "bench_trace.jsonl").read_bytes().splitlines()]
    if ([s["frame"] for s in samples] != list(range(1, 1502, 30))
            or (samples[3]["f_units"], samples[3]["e_units"]) != (sum(roster.values()) + 1,) * 2):
        raise ValueError(f"{folder}: bad frame sequence or wave")
    spawn = {(21376, 3968): "A", (3968, 21376): "B"}[samples[0]["f_cy"], samples[0]["e_cy"]]
    units = defaultdict(dict)
    with (folder / "bench_units.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            frame = int(row["frame"])
            if frame < 91:
                continue
            uid = row["id"]
            if uid in units[frame]:
                raise ValueError(f"{folder}: duplicate {uid} at {frame}")
            units[frame][uid] = row
    if sorted(units) != list(FRAMES):
        raise ValueError(f"{folder}: incomplete unit trace")
    wave = {uid: r for uid, r in units[91].items() if r["type"] != "AMCV"}
    for side in ("0", "1"):
        if Counter(r["type"] for r in wave.values() if r["side"] == side) != roster:
            raise ValueError(f"{folder}: unexpected roster on side {side}")

    # Follow the original IDs even when mind control changes ownership.
    seen = {uid for group in units.values() for uid, r in group.items()
            if uid in wave and r["target"] == "1"}
    early = sum(units[181][k]["target"] == "1" for k in wave.keys() & units[181].keys())
    result = dict(run=folder.name, seed=meta["seed"], spawn=spawn, sfc=int(meta["with_sfc"]),
                  wave=len(wave), target_181=early, ever_target=len(seen),
                  cryo_target=sum(wave[k]["type"] == "CRYO" for k in seen))
    result["first_one_side"] = next(
        (f for f in FRAMES if len({units[f][k]["side"] for k in wave.keys() & units[f].keys()}) < 2), "")
    for end in (601, 901, 1201, 1501):
        present = wave.keys() & units[end].keys()
        idle = 0
        for uid in present:
            last = units[end][uid]
            if all((r := units[f].get(uid)) and r["target"] == "0" and r["rearm"] == "0"
                   and (r["x"], r["y"]) == (last["x"], last["y"])
                   for f in range(end - 300, end + 1, 30)):
                idle += 1
        result[f"present_{end}"] = len(present)
        result[f"idle_{end}"] = idle
    result["map_sha256"] = meta["map_sha256"]
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", type=Path, nargs="+")
    args = parser.parse_args()
    rows = [summarize(path) for path in args.folders]
    writer = csv.DictWriter(sys.stdout, fieldnames=list(rows[0]), lineterminator="\n")
    writer.writeheader()
    writer.writerows(rows)
