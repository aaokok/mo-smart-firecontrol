"""Reconcile optional engine HP writes with offline payloads, by warhead and run."""
import argparse
from collections import Counter, defaultdict
import csv
import math
from pathlib import Path
import re
import statistics
import sys

TOOLS_DIR = Path(__file__).resolve().parents[1]
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from bench.analyze_bench_flights import BALLISTICS
from bench.bench_sim import check_physics, digest, paired_deltas, validate, write


INFANTRY = {"SHOCK", "E2", "YURI"}
WINDOWS = (601, 901, 1501)


def read(path):
    with path.open(newline="", encoding="ascii") as f:
        yield from csv.DictReader(f)


def roster(path):
    wave = {}
    stats = {f"inf_{f}": 0 for f in (301, *WINDOWS)}
    for f in WINDOWS:
        stats[f"frag_assigned_{f}"] = stats[f"frag_inf_{f}"] = 0
    for r in read(path):
        if r["frame"] == "91" and r["type"] != "AMCV":
            wave[r["id"]] = r["type"]
        key = "inf_" + r["frame"]
        if key in stats and wave.get(r["id"]) in INFANTRY:
            stats[key] += 1
    return wave, stats


def count_targets(group, wave, target, stats, wh, frame):
    # Diagnostic grouping of the Contact roster only. Never passed to the simulator.
    group["resolved"] += 1
    if target not in wave:
        group["unassigned"] += 1
        return
    infantry = wave[target] in INFANTRY
    if infantry:
        group["infantry"] += 1
    if wh == "SEITAADMISSILEFRAGWH":
        end = next(f for f in WINDOWS if frame <= f)
        stats[f"frag_assigned_{end}"] += 1
        stats[f"frag_inf_{end}"] += int(infantry)


def live_damage(folder, direct=None):
    wave, stats = roster(folder / "bench_units.csv")
    visible = {r["id"] for r in read(folder / "bench_projectiles.csv")
               if int(r["speed"]) > 0 and ((r["type"], int(r["speed"])) in BALLISTICS
                                         or (r["type"], None) in BALLISTICS)}
    launches, contexts, exploded = {}, {}, set()
    by_wh = defaultdict(Counter)
    credited, primary = set(), set()
    applied, excess, hits = Counter(), Counter(), Counter()
    outside = unattributed = 0
    last = count = 0
    path = folder / "bench_damage.csv"
    for count, r in enumerate(read(path), 1):
        tick, event, b, ctx = int(r["tick"]), r["event"], r["bullet"], r["context"]
        if not last <= tick < 1501 or tick != int(r["frame"]):
            raise ValueError(f"{folder}: unordered event at {count}")
        last = tick
        if event == "L":
            if b in launches or b == "0" or ctx != "0":
                raise ValueError(f"{folder}: bad launch {count}")
            launches[b] = r
        elif event == "D":
            if (b not in launches or b in exploded or r["type"] != launches[b]["type"]
                    or int(ctx) != len(contexts) + 1):
                raise ValueError(f"{folder}: bad detonation {count}")
            contexts[ctx] = r
            exploded.add(b)
            if int(launches[b]["tick"]) >= 91:
                wh = r["wh"].upper()
                count_targets(by_wh[wh], wave, launches[b]["target"], stats, wh, tick + 1)
        elif event == "H":
            det = contexts.get(ctx)
            if ((ctx == "0" and b != "0") or
                    (ctx != "0" and (not det or det["bullet"] != b or det["tick"] != r["tick"]))):
                raise ValueError(f"{folder}: wrong damage context {count}")
            before, after, amount = (int(r[k]) for k in ("before", "after", "amount"))
            # This audit only accepts ordinary positive HP writes, not death saves.
            if before <= 0 or amount <= 0 or max(0, before - amount) != after:
                raise ValueError(f"{folder}: exceptional HP write {count}")
            if tick < 91 or r["victim"] not in wave:
                continue
            loss, wh = before - after, r["wh"].upper()
            applied[wh] += loss
            excess[wh] += amount - loss
            hits[wh] += 1
            if not det:
                outside += loss
            elif (r["wh"] == det["wh"] and r["attacker"] != "0"
                  and r["attacker"] == det["attacker"] == launches[b]["attacker"]):
                credited.add(b)
                if r["victim"] == launches[b]["target"]:
                    primary.add(b)
                    # Compare uncapped damage requests on original, zero-distance
                    # hits only. A low-HP target may absorb much less than this.
                    launch = launches[b]
                    if (direct is not None and int(launch["tick"]) >= 91 and r["distance"] == "0"
                            and r["attacker"] in wave and launch["wh"] == det["wh"]
                            and launch["amount"] == det["amount"]):
                        direct[wave[r["attacker"]], wave[r["victim"]], wh, int(det["amount"]), amount] += 1
            else:
                unattributed += loss
        else:
            raise ValueError(f"{folder}: unknown event {event}")
    log = (folder / "bench_harness.log").read_text(encoding="utf-8")
    if not hits or re.findall(r"\[DAMAGE\] rows=(\d+)", log) != [str(count)]:
        raise ValueError(f"{folder}: missing or truncated damage log")

    # Use only visible, launched and detonated projectiles from a wave unit
    # to a wave target. Unconfirmed includes ambiguous damage and control fire.
    eligible = {b for b in visible & exploded if int(launches[b]["tick"]) >= 91
                and launches[b]["attacker"] in wave and launches[b]["target"] in wave}
    for b in eligible:
        key = launches[b]["wh"].upper()
        by_wh[key]["visible"] += 1
        by_wh[key]["credited"] += int(b in credited)
        by_wh[key]["original"] += int(b in primary)
    result = dict(live_hits=hits.total(), live_applied=applied.total(), live_excess=excess.total(),
                  outside_hp=outside, ambiguous_hp=unattributed, visible=len(eligible),
                  credited=len(eligible & credited), original=len(eligible & primary),
                  damage_sha256=digest(path))
    for key in applied:
        by_wh[key].update(live_hits=hits[key], live_applied=applied[key], live_excess=excess[key])
    result.update({"live_" + k: v for k, v in stats.items()})
    return result, by_wh


def sim_damage(path, row, wave, stats):
    applied, excess = Counter(), Counter()
    targets = defaultdict(Counter)
    check_physics(row, row["run"])
    for r in read(path):
        wh = r["wh"].upper()
        dmg, over, rad, over_rad = (float(r[k]) for k in ("applied", "excess", "rad", "rad_excess"))
        if (not all(map(math.isfinite, (dmg, over, rad, over_rad))) or
                not 92 <= int(r["frame"]) <= 1501 or not 0 <= rad <= dmg + 1e-7
                or not 0 <= over_rad <= over + 1e-7 or not 0 <= float(r["primary"]) <= dmg + 1e-7):
            raise ValueError(f"{path}: invalid payload")
        count_targets(targets[wh], wave, r["target"], stats, wh, int(r["frame"]))
        applied[wh] += dmg - rad
        excess[wh] += over - over_rad
        applied["RADSITE"] += rad
        excess["RADSITE"] += over_rad
    if (abs(applied.total() - float(row["applied"])) > 0.002
            or abs(excess.total() - float(row["excess"])) > 0.002):
        raise ValueError(f"{path}: payload totals disagree")
    return applied, excess, targets


def audit(scores, root, output, split=None, direct_hits=False):
    games = defaultdict(dict)
    builds = set()
    for folder in scores:
        for row in read(folder / "summary.csv"):
            name = row["run"]
            if (not re.fullmatch(r"[a-zA-Z0-9_-]{1,63}", name) or not row["model"].isalnum()
                    or row["model"] in games[name]):
                raise ValueError(f"Invalid or duplicate result {name}")
            games[name][row["model"]] = (folder, row)
    if not games:
        raise ValueError("Empty score set")
    models = list(next(iter(games.values())))
    rows, details = [], []
    direct = Counter() if direct_hits else None
    solvers = set()
    for name, group in games.items():
        if set(group) != set(models):
            raise ValueError(f"{name}: different model set")
        folder = root / name
        first = group[models[0]][1]
        info, meta = validate(folder, first["roster"] == "ground")
        if not meta["trace_damage"]:
            raise ValueError(f"{name}: missing damage option")
        builds.add((meta["harness_sha256"], first["opening_sha256"]))
        if info["sfc"]:
            solvers.add(meta["sfc_sha256"])
        if len(builds) != 1 or len(solvers) > 1:
            raise ValueError("Mixed builds or openings")
        totals, by_wh = live_damage(folder, direct)
        case = {k: first[k] for k in ("run", "roster", "seed", "spawn", "sfc")}
        uid = digest(folder / "bench_units.csv")
        measured = {}
        for model, (source, r) in group.items():
            if (any(r[k] != v for k, v in case.items()) or r["units_sha256"] != uid
                    or r["sfc_sha256"] != (meta["sfc_sha256"] or "")
                    or r["opening_sha256"] != first["opening_sha256"]
                    or any(r[k] != str(info[k]) for k in ("seed", "spawn", "sfc"))):
                raise ValueError(f"{name}: score/engine mismatch")
            state = "on" if info["sfc"] else "off"
            stem = f"{info['seed']}_{info['spawn']}_{state}_{model}"
            wave, stats = roster(source / (stem + ".csv"))
            measured[model] = sim_damage(source / (stem + "_damage.csv"), r, wave, stats)
            r.update({"sim_" + k: v for k, v in stats.items()})
        keys = set(by_wh).union(*(x for x, _, _ in measured.values()))
        for wh in sorted(keys):
            d = dict(case, wh=wh)
            for k in ("live_hits", "live_applied", "live_excess", "visible", "credited", "original"):
                d[k] = by_wh[wh][k]
            for k in ("resolved", "infantry", "unassigned"):
                d["live_" + k] = by_wh[wh][k]
            for model, (applied, excess, targets) in measured.items():
                d[model + "_applied"] = round(applied[wh], 4)
                d[model + "_excess"] = round(excess[wh], 4)
                for k in ("resolved", "infantry", "unassigned"):
                    d[model + "_" + k] = targets[wh][k]
            details.append(d)
        for model, (applied, _, _) in measured.items():
            error = sum(abs(applied[k] - by_wh[k]["live_applied"]) for k in keys)
            rows.append(dict(group[model][1], **totals, wh_abs=round(error, 4)))
            if split:
                rows[-1]["split"] = split
    pairs = paired_deltas(rows)
    if len(pairs) * 2 != len(rows):
        raise ValueError("Incomplete on/off pairs")
    output.mkdir(exist_ok=True, parents=True)
    write(output / "summary.csv", rows)
    write(output / "pairs.csv", pairs)
    write(output / "damage.csv", details)
    if direct is not None:
        fields = ["attacker", "victim", "wh", "raw", "amount", "hits"]
        write(output / "direct.csv", [dict(zip(fields, (*key, n))) for key, n in sorted(direct.items())], fields)
    for model in models:
        values = [r["wh_abs"] for r in rows if r["model"] == model]
        print(f"{model}: {len(values)} games, mean summed absolute warhead error {statistics.mean(values):.1f}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scores", type=Path, nargs="+", required=True)
    parser.add_argument("--bench-out", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--split", choices=["calibration", "holdout", "confirmation"],
                        help="label the whole batch; keep calibration runs separate")
    parser.add_argument("--direct-hits", action="store_true",
                        help="also group zero-distance original-target damage requests in direct.csv")
    args = parser.parse_args()
    audit(args.scores, args.bench_out, args.out, args.split, args.direct_hits)
