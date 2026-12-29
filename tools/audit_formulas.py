"""Replay local engine observations against independent arithmetic and the phase-two forecast."""

import argparse
import hashlib
import json
import math
import struct
from collections import Counter, defaultdict
from fractions import Fraction
from itertools import pairwise
from pathlib import Path

from audit_hit_damage import metadata
from audit_impacts import warp_samples
from audit_infantry_armor import require, rows
from bench_formulas import ENGINE, PREFIX, scenarios
from bench.bench_sim import ROOT, digest, write


def chop(x, precision=53):
    """x87 truncation of a rational to the specified number of significant bits."""
    if not x:
        return Fraction()
    x = Fraction(x)
    bits = abs(x.numerator).bit_length() - x.denominator.bit_length()
    if abs(x) < Fraction(2) ** bits:
        bits -= 1
    step = Fraction(2) ** (bits + 1 - precision)
    return int(x / step) * step


def warp_initial(hp, strength, factor):
    ratio = chop(Fraction(hp, strength))
    lost = chop(chop(1 - ratio) * factor)
    return max(1, int(chop(chop(1 - lost) * (10 * strength))))


def single(value):
    # Recover the engine's binary32 from the nine significant digits in the log.
    return Fraction(struct.unpack("<f", struct.pack("<f", float(value)))[0])


def armored(row):
    # No prone or deployed targets in this fixture set. Check the two integer
    # boundaries independently, starting with the measured detonation damage.
    require(not int(row["flags"]) & 64, "needs a prone-specific audit")
    base = int(chop(Fraction(int(row["raw"])) / Fraction(float(row["armor"]))))
    return max(1, int(chop(Fraction(base) / Fraction(float(row["stronger"])))))


def after_armor(base, row, distance):
    # Ordinary positive damage in these fixtures, below MaxDamage.
    radius = int(single(row["spread"]) * 256)
    if radius:
        edge = chop(chop(base * single(row["percent"])), 24)
        if edge != base:
            base = max(
                0,
                int(
                    chop(
                        chop(chop(chop(base - edge) * (radius - distance)) / radius)
                        + edge
                    )
                ),
            )
    return int(chop(base * Fraction(float(row["verses"]))))


def norm(row):
    square = sum(int(row[axis]) ** 2 for axis in ("dx", "dy", "dz"))
    require(square <= 2**24, "outside integer shortcut")
    k = max(0, square.bit_length() - 14)
    return math.isqrt((square >> k) << k), math.isqrt(square)


def check_hits(label, folder, events):
    hit = {}
    launches = {}
    for r in events:
        if r["event"] == "H" and r["context"] != "0":
            key = r["context"], r["bullet"], r["victim"], r["wh"]
            require(key not in hit, key)
            hit[key] = r
        if r["event"] == "L":
            launches[r["bullet"]] = r
    summary = {
        "case": label,
        "launch_checks": 0,
        "launch_miss": 0,
        "hits": 0,
        "off_center": 0,
        "armor_miss": 0,
        "distance_miss": 0,
        "sqrt_miss": 0,
        "sqrt_damage_change": 0,
        "formula_miss": 0,
        "phase2_miss": 0,
        "native_miss": 0,
        "hp_miss": 0,
        "medusa_h": 0,
        "medusa_hp": 0,
        "medusa_l": 0,
        "medusa_d": 0,
        "medusa_center": 0,
        "medusa_center_miss": 0,
    }
    for e in events:
        if e["wh"] == "MedusaWH":
            summary["medusa_" + e["event"].lower()] += 1
            if e["event"] == "H":
                summary["medusa_hp"] += int(e["before"]) - int(e["after"])
    for r in rows(folder / "bench_damage.csv.check.csv"):
        require(r["x87"] == "0x0E7F", (label, r))
        if r["event"] == "L":
            e = launches[r["bullet"]]
            require(e["attacker"] == r["id"] and e["amount"] == r["observed"], r)
            summary["launch_checks"] += 1
            summary["launch_miss"] += r["expected"] != r["observed"]
            continue
        e = hit[r["context"], r["bullet"], r["id"], r["wh"]]
        require(e["amount"] == r["observed"] and e["distance"] == r["distance"], r)
        actual, before = int(e["amount"]), int(e["before"])
        d, sqrt = norm(r)
        base = armored(r)
        summary["armor_miss"] += base != int(r["armored"])
        if label.startswith("relative_") and r["wh"] == "MedusaWH":
            require(r["unit"] == "JUMPJET", e)
            base = (before if label == "relative_current" else 135) // 2
        computed = after_armor(base, r, d)
        wrong = int(r["expected"]) != actual
        summary["hits"] += 1
        summary["off_center"] += int(e["distance"]) != 0
        summary["distance_miss"] += d != int(e["distance"])
        summary["sqrt_miss"] += sqrt != int(e["distance"])
        summary["sqrt_damage_change"] += (
            sqrt != d and after_armor(base, r, sqrt) != computed
        )
        summary["formula_miss"] += computed != actual
        summary["phase2_miss"] += wrong
        summary["native_miss"] += int(r["native"]) != actual
        summary["hp_miss"] += max(0, before - actual) != int(e["after"])
        if r["wh"] == "MedusaWH" and d == 0:
            summary["medusa_center"] += 1
            summary["medusa_center_miss"] += wrong
    require(summary["hits"] > 0 or label.startswith("beam_"), label)
    return summary


def splits(label, events):
    parent, child, k, amount = (
        ("UraganPunchesP", "UraganP", 2, 65)
        if label == "uragan"
        else ("SeitaadMissileP", "SeitaadMissileFragP", 12, 80)
    )
    groups, children, ids = defaultdict(list), defaultdict(list), set()
    for r in events:
        group = r["frame"], r["attacker"]
        if r["event"] == "D" and r["type"] == parent:
            groups[group].append(r)
        if r["event"] == "L" and r["type"] == child:
            require(int(r["amount"]) == amount, r)
            children[group].append(r["target"])
            ids.add(r["bullet"])
    data = {
        "case": label,
        "parent_d": sum(map(len, groups.values())),
        "child_l": len(ids),
        "groups": 0,
        "children": 0,
        "center": 0,
        "noncenter": 0,
        "unregistered": 0,
        "multi_center": 0,
        "duplicate_other": 0,
        "child_hp": 0,
    }
    for group, mothers in groups.items():
        targets = children[group]
        if (
            len(mothers) != 1
            or group[1] == "0"
            or mothers[0]["target"] == "0"
            or len(targets) != k
        ):
            continue
        center = mothers[0]["target"]
        other = [t for t in targets if t not in (center, "0")]
        data["groups"] += 1
        data["children"] += k
        data["center"] += targets.count(center)
        data["noncenter"] += len(other)
        data["unregistered"] += targets.count("0")
        data["multi_center"] += targets.count(center) > 1
        data["duplicate_other"] += len(other) != len(set(other))
    detonations = {
        (r["bullet"], r["context"]): r["type"] for r in events if r["event"] == "D"
    }
    aimed = {
        r["bullet"]: r["target"]
        for r in events
        if r["event"] == "L" and r["type"] == child
    }
    data.update(parent_hp=0, direct_hp=0, other_hp=0, child_hits=0, damaging_children=0)
    damaging = set()
    for r in events:
        if r["event"] != "H":
            continue
        kind = detonations.get((r["bullet"], r["context"]))
        loss = int(r["before"]) - int(r["after"])
        if kind == parent and r["wh"] == (
            "Uragan1WH" if label == "uragan" else "SeitaadMissileWH"
        ):
            data["parent_hp"] += loss
        if (
            kind == child
            and r["bullet"] in ids
            and loss > 0
            and r["wh"]
            == ("Uragan2WH" if label == "uragan" else "SeitaadMissileFragWH")
        ):
            data["child_hp"] += loss
            data["child_hits"] += 1
            damaging.add(r["bullet"])
            data["direct_hp" if aimed[r["bullet"]] == r["victim"] else "other_hp"] += (
                loss
            )
    data["damaging_children"] = len(damaging)
    require(data["groups"], label)
    return data


def cadence(label, folder, events):
    # The frame sample precedes the launches on that frame. Read the very next
    # sample to check timers, independent of target switching or movement.
    checks = {
        r["bullet"]: r
        for r in rows(folder / "bench_damage.csv.check.csv")
        if r["event"] == "L" and r["unit"] == "ABRM" and r["wh"] == "AbramsCannonWH"
    }
    units = {
        (int(r["frame"]), r["id"]): r
        for r in rows(folder / "bench_units.csv")
        if r["type"] == "ABRM"
    }
    cost = {"burst_free": 0, "burst_reload": 2}.get(label, 1)
    summary = {
        "case": label,
        "launches": len(checks),
        "pairs": 0,
        "index_miss": 0,
        "ammo_miss": 0,
        "reload_miss": 0,
        "rearm_miss": 0,
        "refill": 0,
        "refill_miss": 0,
    }
    hist = [Counter(), Counter(), Counter()]
    for e in events:
        if e["event"] != "L" or e["bullet"] not in checks:
            continue
        r = checks[e["bullet"]]
        f, uid = int(e["frame"]), e["attacker"]
        if (f + 1, uid) not in units:
            continue
        u = units[f + 1, uid]
        index, ammo = int(r["burst"]), int(r["ammo"]) - cost
        delay = int(u["rearm"]) + 1
        hist[index][delay] += 1
        allowed = [
            range(3, 6) if label == "burst_random" else (7,),
            (11,),
            range(40, 43),
        ]
        summary["pairs"] += 1
        summary["index_miss"] += int(u["burst"]) != (index + 1) % 3
        summary["ammo_miss"] += int(u["ammo"]) != ammo
        summary["rearm_miss"] += delay not in allowed[index]
        reload_time = 0 if not cost else 5000
        if label == "burst_reload":
            reload_time = 90 if ammo else 120
            if not ammo and (f + 121, uid) in units:
                summary["refill"] += 1
                summary["refill_miss"] += (
                    units[f + 120, uid]["ammo"] != "0"
                    or units[f + 121, uid]["ammo"] != "6"
                )
        summary["reload_miss"] += int(u["reload"]) != max(0, reload_time - 1)
    require(summary["pairs"] and all(hist), label)
    for index, counter in enumerate(hist):
        summary[f"timer_{index}"] = " ".join(
            f"{v}={n}" for v, n in sorted(counter.items())
        )
    return summary


def beam_limit(label, folder, events):
    # The observer stops traversing at 52. Thus "52" means >=52. All beams
    # in these four maps use the same 8-point weapon so the head 51 suffice.
    records = list(rows(folder / "bench_damage.csv.warp.csv"))
    require({e["amount"] for e in events if e["event"] == "L"} == {"8"}, label)
    require(
        len(records) >= 2
        and all(
            r["id"] == records[0]["id"]
            and r["type"] == "MAMM"
            and r["x87"] == "0x0E7F"
            and int(r["total_step"]) == 8 * int(r["beams"])
            for r in records
        ),
        label,
    )
    summary = {
        "case": label,
        "first_frame": records[0]["frame"],
        "first_beams": records[0]["beams"],
        "next_beams": records[1]["beams"],
        "first_drop": int(records[0]["remaining"]) - int(records[1]["remaining"]),
        "intervals": 0,
        "match_51": 0,
        "match_52": 0,
        "saturated": 0,
        "sat_match_51": 0,
        "sat_match_52": 0,
    }
    for a, b in pairwise(records):
        require(int(a["frame"]) + 1 == int(b["frame"]), label)
        count = int(a["beams"])
        drop = int(a["remaining"]) - int(b["remaining"])
        summary["intervals"] += 1
        saturated = count == int(b["beams"]) == 52
        summary["saturated"] += saturated
        for cap in (51, 52):
            exact = drop == min(cap, count) * 8
            summary[f"match_{cap}"] += exact
            summary[f"sat_match_{cap}"] += exact and saturated
    return summary


def audit(sb, out, prefix, compare, verify):
    for name, sha in ENGINE.items():
        require(digest(sb / name) == sha, name)
    out.mkdir(parents=True, exist_ok=True)
    archive = sb / "bench_out"
    tables = {
        name: [] for name in ("runs", "hits", "warp", "split", "cadence", "limit")
    }
    old = {"aegis": "vol28_1337_on", "air_base": "aa27_1337_off", "beam": "p2diag_beam"}
    old.update(
        {f"ground_{s}": f"volbeam_{s}" for s in (529691503, 632961443, 668780043)}
    )
    factors = {
        "warp_0": Fraction(0),
        "warp_025": Fraction(1, 4),
        "warp_05": Fraction(1, 2),
    }
    builds = set()
    for label, seed, data, interval, enabled in scenarios():
        folder = archive / (prefix + "_" + label)
        m = metadata(folder)
        end = json.loads((folder / "bench_summary.json").read_bytes())
        require(
            m["map_sha256"] == hashlib.sha256(data).hexdigest()
            and m["seed"] == seed
            and m["trace_damage"]
            and m["with_sfc"] == enabled
            and m["game_speed"] == 0,
            folder,
        )
        require(
            end["exit_reason"] == "frame_cap"
            and end["sim_frames"] == 1500
            and end["start_frame"] == 1
            and end["end_frame"] == 1501
            and end["headless"],
            folder,
        )
        require(
            [
                json.loads(line)["frame"]
                for line in (folder / "bench_trace.jsonl").read_bytes().splitlines()
            ]
            == list(range(1, 1502, interval)),
            folder,
        )
        require(b"Applying Ares 3.0" in (folder / "syringe.log").read_bytes(), folder)
        builds.add(m["harness_sha256"])
        row = {
            "case": label,
            "seed": seed,
            "interval": interval,
            "map_sha256": m["map_sha256"],
            "harness": m["harness_sha256"],
            "auto": m["sfc_sha256"],
            "reference": old.get(label, ""),
        }
        for key, file in (
            ("units", "bench_units.csv"),
            ("trace", "bench_trace.jsonl"),
            ("damage", "bench_damage.csv"),
            ("checks", "bench_damage.csv.check.csv"),
            ("beam", "bench_damage.csv.warp.csv"),
        ):
            row[key] = digest(folder / file)
            if compare and label in old and key in ("units", "trace", "damage"):
                ref = archive / old[label]
                previous = metadata(ref)
                require(
                    all(
                        previous[k] == m[k]
                        for k in ("seed", "sfc_sha256", "map_sha256")
                    ),
                    folder,
                )
                require(row[key] == digest(ref / file), (folder, ref, key))
        tables["runs"].append(row)
        events = list(rows(folder / "bench_damage.csv"))
        tables["hits"].append(check_hits(label, folder, events))
        if label.startswith(("ground_", "warp_")) or label == "beam":
            factor = factors.get(label, Fraction(1))
            require(
                all(
                    r["x87"] == "0x0E7F"
                    for r in rows(folder / "bench_damage.csv.warp.csv")
                ),
                label,
            )
            for record in warp_samples(folder):
                h, maximum = record["hp"], int(record["max_hp"])
                predicted = warp_initial(h, maximum, factor)
                tables["warp"].append(
                    dict(
                        case=label,
                        factor=float(factor),
                        predicted=predicted,
                        simplified=int(10 * (maximum + factor * (h - maximum))),
                        **{
                            k: v for k, v in record.items() if k not in ("run", "error")
                        },
                    )
                )
        if label.startswith("split_") or label == "uragan":
            tables["split"].append(splits(label, events))
        if label.startswith("burst_"):
            tables["cadence"].append(cadence(label, folder, events))
        if label.startswith("beam_"):
            tables["limit"].append(beam_limit(label, folder, events))
    require(len(builds) == 1, builds)
    for name, table in tables.items():
        report = out / f"formula_{name}.csv"
        if verify:
            reference = ROOT / "docs/bench" / report.name
            require(
                reference.resolve() != report.resolve(),
                "Choose a separate output directory",
            )
        write(report, table)
        if verify:
            require(
                report.read_text() == reference.read_text(),
                f"Changed evidence: {report.name}",
            )
    print(len(tables["runs"]), "runs")
    for item in tables["hits"]:
        if any(
            item[k]
            for k in (
                "formula_miss",
                "phase2_miss",
                "distance_miss",
                "launch_miss",
                "hp_miss",
            )
        ):
            print(item)
    for item in tables["warp"]:
        if item["start"] != item["predicted"] or item["exact"] != item["intervals"]:
            print(item)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sandbox", required=True, type=Path)
    parser.add_argument("--prefix", default=PREFIX)
    parser.add_argument("--compare-archive", action="store_true")
    parser.add_argument(
        "--verify-recorded",
        action="store_true",
        help="Compare with all six recorded CSVs",
    )
    parser.add_argument("--out", type=Path, default=ROOT / "build/formula/results")
    args = parser.parse_args()
    audit(
        args.sandbox, args.out, args.prefix, args.compare_archive, args.verify_recorded
    )
