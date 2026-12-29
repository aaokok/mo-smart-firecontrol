"""Compare direct victims, splash and split allocations in recorded headless matches."""

import argparse
import hashlib
from collections import Counter, defaultdict
from pathlib import Path

from audit_hit_damage import TABLE, metadata
from audit_infantry_armor import require, rows
from bench_pressure import beam_fixture
from bench.bench_sim import ROOT, digest, write


def distance_sq(t, u):
    return sum((int(t[key]) - int(u[key])) ** 2 for key in "xyz")


def events(folder, aa):
    metadata(folder)
    # At most 5 (Aegis) or 30 (waves) frames of movement between samples.
    snapshots = defaultdict(dict)
    for u in rows(folder / "bench_units.csv"):
        snapshots[int(u["frame"])][u["id"]] = u
    roster = snapshots[91]
    launches, impacts = {}, {}
    children, hits = defaultdict(list), defaultdict(list)
    parents = Counter()
    for e in rows(folder / "bench_damage.csv"):
        k = e["bullet"]
        group = e["attacker"], e["frame"]
        if e["event"] == "L":
            launches[k] = e
            if e["type"] == "SeitaadMissileFragP":
                children[group].append(e)
        elif e["event"] == "D":
            impacts[k] = e
            if e["type"] == "SeitaadMissileP":
                parents[group] += 1
        elif e["event"] == "H" and int(e["before"]) > int(e["after"]):
            hits[k].append(e)
    totals = defaultdict(Counter)
    for k, shot in launches.items():
        target, shooter, kind = shot["target"], shot["attacker"], shot["type"]
        if (
            kind
            not in (
                "MedusaProjectile",
                "CannonAbrams",
                "Electricmouse",
                "SeitaadMissileP",
            )
            or target not in roster
            or shooter not in roster
            or int(shot["frame"]) < 91
        ):
            continue
        d = impacts.get(k)
        if (
            not d
            or d["attacker"] != shooter
            or d["wh"] != shot["wh"]
            or d["type"] != kind
        ):
            continue
        data = totals[kind]
        data["detonations"] += 1
        if d["target"] != target:
            data["target_lost"] += 1
            continue
        frame = int(d["frame"])
        step = 5 if aa else 30
        sample = 1 + ((frame - 2) // step) * step
        current = snapshots[sample]
        center = current.get(target)
        if kind == "SeitaadMissileP":
            group = shooter, d["frame"]
            cohort = children[group]
            if (
                parents[group] != 1
                or len(cohort) != 12
                or not center
                or any(
                    c["amount"] != "80" or c["wh"] != "SeitaadMissileFragWH"
                    for c in cohort
                )
            ):
                continue
            n = sum(
                u["side"] == center["side"]
                and not int(u["air"])
                and distance_sq(center, u) < 1280**2
                for u in current.values()
            )
            aimed = sum(c["target"] == target for c in cohort)
            expected = 12 / max(12, n)
            data["samples"] += 1
            data["aimed"] += aimed
            data["multi_aim"] += aimed >= 2
            data["expected_aim"] += expected
            data["old_abs_error"] += abs(2 - aimed)
            data["new_abs_error"] += abs(expected - aimed)
            continue
        victims = Counter()
        for h in hits[k]:
            if (
                h["context"] == d["context"]
                and h["wh"] == shot["wh"]
                and h["attacker"] == shooter
                and h["victim"] in roster
            ):
                victims[h["victim"]] += int(h["before"]) - int(h["after"])
        data["samples"] += 1
        data["multi_hit"] += len(victims) > 1
        data["direct_hp"] += victims.pop(target, 0)
        data["other_hp"] += sum(victims.values())
        if aa and center and sample >= int(shot["frame"]):
            # Last regular sample while still airborne. Compare IDs, not damage totals.
            forecast = {
                uid
                for uid, u in current.items()
                if uid != target
                and u["type"] == "JUMPJET"
                and u["air"] == center["air"]
                and distance_sq(center, u) < 77**2
            }
            actual = set(victims)
            data["in_flight"] += 1
            data["correct"] += len(forecast & actual)
            data["extra"] += len(forecast - actual)
            data["missed"] += len(actual - forecast)
    return totals


def summarize(root, prefix):
    totals = defaultdict(Counter)
    names = [
        r["run"].replace("hit27_", prefix + "_") for r in rows(TABLE / "hit_pairs.csv")
    ]
    names += [f"{prefix}_{seed}_on" for seed in range(1337, 1357)]
    for i, name in enumerate(names):
        for kind, stats in events(root / name, i >= 28).items():
            totals[kind].update(stats)
    require(len(totals) == 4, prefix)
    return [
        {"version": prefix, "projectile": kind, **stats}
        for kind, stats in sorted(totals.items())
    ]


def warp_samples(folder):
    # Each row represents a continuous lock on a target. Check the next frame
    # against the sum of the individual steps recorded on the previous frame.
    meta = metadata(folder)
    beam = folder.name == "p2diag_beam"
    if beam:
        require(
            meta["map_sha256"] == hashlib.sha256(beam_fixture()).hexdigest(), folder
        )
    if folder.name.startswith("volbeam_"):
        parent = folder.parent / f"vol28_ground08_{meta['seed']}_A_on"
        baseline = metadata(parent)
        for k in ("sfc_sha256", "seed", "map_sha256"):
            require(meta[k] == baseline[k], folder)
        for file in ("bench_units.csv", "bench_trace.jsonl", "bench_damage.csv"):
            require(digest(folder / file) == digest(parent / file), folder)
    last, active = {}, {}
    result = []
    for r in rows(folder / "bench_damage.csv.warp.csv"):
        if beam and r["type"] != "MAMM":
            continue
        uid = r["id"]
        frame, hp, remaining, count = (
            int(r[k]) for k in ("frame", "hp", "remaining", "beams")
        )
        prev = last.get(uid)
        if prev and int(prev["frame"]) == frame - 1:
            record = active[uid]
            expected = int(prev["total_step"])
            observed = int(prev["remaining"]) - remaining
            record["intervals"] += 1
            record["exact"] += expected == observed
            record["stable_mismatch"] += (
                expected != observed and int(prev["beams"]) == count
            )
            record["peak_beams"] = max(record["peak_beams"], count)
        else:
            record = {
                "run": folder.name,
                "unit": r["type"],
                "id": uid,
                "frame": frame,
                "hp": hp,
                "max_hp": r["max_hp"],
                "start": remaining,
                "error": remaining - 10 * hp,
                "step": r["step"],
                "peak_beams": count,
                "intervals": 0,
                "exact": 0,
                "stable_mismatch": 0,
            }
            result.append(record)
            active[uid] = record
        last[uid] = r
    require(result, folder)
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bench_out", type=Path)
    parser.add_argument("--out", type=Path, default=ROOT / "build/volley-audit")
    parser.add_argument("--warp", nargs="+", help="Check only these beam diagnostics")
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    if args.warp:
        data = [r for name in args.warp for r in warp_samples(args.bench_out / name)]
        write(args.out / "volley_warp.csv", data)
        raise SystemExit(0)
    data = summarize(args.bench_out, "hit27") + summarize(args.bench_out, "vol28")
    write(
        args.out / "volley_impacts.csv",
        data,
        list(dict.fromkeys(k for r in data for k in r)),
    )
