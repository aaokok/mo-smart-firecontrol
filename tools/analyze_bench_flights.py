"""Audit visible projectile lifetimes. This is not a hit or damage detector."""
import argparse
from collections import defaultdict
import csv
import json
import math
from pathlib import Path
import statistics
import sys

# Comparison restricted to unsplit projectiles of the stage-one weapons modeled
# by the Contact arena. Match by projectile type and (for guided shots) speed.
# Tuples: rules Speed, acceleration or None for arcs. See MO 3.3.6 rulesmo.ini.
BALLISTICS = {
    ("CannonAbrams", 102): (40, 60),
    ("CannonAbrams", 255): (100, 60),
    ("CannonInviso", 255): (100, 40),
    ("MammothTuskProj", 204): (80, 30),
    ("NuwaProj", None): (40, None),
    ("SeitaadEMPCannonProj", None): (100, None),
    ("ComaStrike", None): (80, None),
}


def times(key, distance):
    # Independent static-endpoint check at measured distance. Does not use future
    # target positions, reroll scatter or assume every disappearance is a hit.
    speed, accel = BALLISTICS[key]
    old = 0 if speed >= 100 else max(1, math.ceil(distance / (speed * 2.5)))
    if accel is None:
        return old, max(1, math.ceil(math.sqrt(distance / 6)))
    frame = 0
    while frame == 0 or distance > 0:
        frame += 1
        distance -= min(frame * accel, key[1])
    return old, frame


def sample(folder):
    meta = json.loads((folder / "runner_result.json").read_bytes())
    if (meta["run_id"] != folder.name or meta["validation_error"] or meta["forced_reason"]
            or meta["launcher_exit_code"] != 0):
        raise ValueError(f"{folder}: failed run")
    by_id = {}
    with (folder / "bench_projectiles.csv").open(newline="") as stream:
        for r in csv.DictReader(stream):
            name, speed = r["type"], int(r["speed"])
            if speed <= 0:
                continue
            key = (name, None) if (name, None) in BALLISTICS else (name, speed)
            if key not in BALLISTICS:
                continue
            uid, frame = int(r["id"]), int(r["frame"])
            if uid not in by_id:
                distance = math.hypot(int(r["sx"]) - int(r["tx"]), int(r["sy"]) - int(r["ty"]))
                by_id[uid] = [key, frame, frame - 1, distance, True]
            record = by_id[uid]
            if record[0] != key or record[2] + 1 != frame:
                record[4] = False
            record[2] = frame
    groups = defaultdict(list)
    for key, first, last, dist, continuous in by_id.values():
        if continuous and 91 < first <= last < 1501 and 0 < dist < 131072:
            old, new = times(key, dist)
            observed = last - first + 1
            groups[key].append((observed, abs(old - observed), abs(new - observed)))
    if not groups:
        raise ValueError(f"{folder}: no complete flights")
    for key, data in sorted(groups.items()):
        obs, before, after = zip(*data)
        yield dict(run=folder.name, projectile=key[0], rules_speed=BALLISTICS[key][0],
                   n=len(data), median_visible=statistics.median(obs),
                   squad_abs_frames=sum(before), flight_abs_frames=sum(after))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", nargs="+", type=Path)
    args = parser.parse_args()
    rows = [row for folder in args.folders for row in sample(folder)]
    writer = csv.DictWriter(sys.stdout, fieldnames=list(rows[0]), lineterminator="\n")
    writer.writeheader()
    writer.writerows(rows)
