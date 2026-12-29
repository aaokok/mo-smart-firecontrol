"""Pair the sim08/09 archive with new Auto runs and check rank-dependent launches."""
import argparse
from collections import Counter, defaultdict
import csv
import json
from pathlib import Path
from statistics import mean

from bench.bench_sim import ROOT, digest, measure, simulate, validate, write


def rows(path):
    with path.open(newline="", encoding="ascii") as stream:
        yield from csv.DictReader(stream)


def require(ok, message):
    if not ok:
        raise ValueError(message)


def launches(folder, counts=None):
    # Keep the same rank and neutral personal modifiers at both ends of a sample.
    snapshot = folder / "SmartFireControl_snapshot_f1501.json"
    if counts is None and not snapshot.exists():
        return []
    primary = {"E2": "SA", "JUMPJET": "JumpjetSSA", "SHOCK": "ShockTrooper", "COMA": "ComancheWH"}
    observed = defaultdict(Counter)
    units = {(int(u["frame"]), u["id"]): (u["type"], u["rank"], u["side"], u["armor"], u["firepower"])
             for u in rows(folder / "bench_units.csv")}
    for r in rows(folder / "bench_damage.csv"):
        if r["event"] != "L" or int(r["frame"]) < 91:
            continue
        frame, uid = (int(r["frame"]) - 1) // 30 * 30 + 1, r["attacker"]
        unit = units.get((frame, uid))
        if (unit and unit == units.get((frame + 30, uid)) and unit[3:] == ("1", "1")
                and unit[0] in primary):
            if counts is not None:
                counts[unit[0], unit[1], r["wh"], int(r["amount"])] += 1
            elif unit[1:3] == ("1", "0") and r["wh"] == primary[unit[0]]:
                observed[uid, unit[0]][int(r["amount"])] += 1
    if counts is not None:
        return []

    # A final dry run gives the live adapter's estimate, not a record of orders.
    data = json.loads(snapshot.read_bytes())
    require(data["frame"] == 1501 and data["dry_run"] and not data["truncated"], snapshot)
    matches = []
    for f in data["friends"]:
        uid, name = str(f["uid"]), f["name"]
        if name not in primary or units.get((1501, uid)) != (name, "1", "0", "1", "1"):
            continue
        for raw, count in sorted(observed[uid, name].items()):
            matches.append(dict(run=folder.name, uid=uid, unit=name, wh=primary[name],
                                snapshot_fp=round(f["fp"], 6), snapshot_peak=round(f["peak"], 6),
                                raw=raw, launches=count))
    return matches


def run(args):
    table = ROOT / "docs/bench"
    args.opening = table / "contact_opening.csv"
    args.trace_damage = False
    args.out.mkdir(parents=True, exist_ok=True)
    cases = defaultdict(dict)
    for batch in ("08", "09"):
        for r in rows(table / f"sim{batch}.csv"):
            if r["model"] != "cycle":
                continue
            key = r["roster"], int(r["seed"]), r["spawn"]
            require(r["sfc"] not in cases[key], f"duplicate {key}")
            cases[key][r["sfc"]] = r
    require(len(cases) == 28 and all(set(pair) == {"0", "1"} for pair in cases.values()), "bad archive")
    builds, counts, results, matches = {}, Counter(), [], []
    for (roster, seed, spawn), pair in sorted(cases.items()):
        args.ground = roster == "ground"
        old = pair["1"]["run"]
        folders = {"off": pair["0"]["run"], "old": old, "new": f"{args.prefix}_new_{old}"}
        check = f"{args.prefix}_prev_{old}"
        if (args.bench_out / check).exists():
            folders["prev"] = check
        live, sim, starts, hashes = {}, {}, set(), {}
        for variant, name in folders.items():
            path = args.bench_out / name
            info, meta = validate(path, args.ground)
            require((info["seed"], info["spawn"], bool(info["sfc"])) == (seed, spawn, variant != "off"), name)
            build = meta["harness_sha256"], meta["sfc_sha256"]
            require(builds.setdefault(variant, build) == build, f"mixed builds {name}")
            starts.add((meta["map_sha256"], digest(path / "spawn.ini"),
                        tuple((path / "bench_trace.jsonl").read_bytes().splitlines()[:4])))
            hashes[variant] = digest(path / "bench_units.csv")
            live[variant] = measure(path / "bench_units.csv", args.ground)[1501]["net"]
            if variant == "new":
                matches.extend(launches(path))
            if variant != "new":
                ref = pair["0" if variant == "off" else "1"]
                require(hashes[variant] == ref["units_sha256"] and live[variant] == int(ref["live_net_1501"])
                        and digest(path / "bench_damage.csv") == ref["damage_sha256"], f"archive mismatch {name}")
                if variant != "prev":
                    require((meta["sfc_sha256"] or "") == ref["sfc_sha256"], name)
                    launches(path, counts)
            if variant in ("off", "new"):
                require(digest(args.opening) == pair["1"]["opening_sha256"], "opening changed")
                prediction, _, _ = simulate(args, seed, spawn, variant == "new", "cycle")
                sim[variant] = prediction[1501]["net"]
        require(len(starts) == 1, f"different starts {old}")
        require(sim["off"] == int(pair["0"]["sim_net_1501"]), f"offline control drift {old}")
        sim["old"] = int(pair["1"]["sim_net_1501"])
        result = dict(roster=roster, seed=seed, spawn=spawn, archive=old,
                      control_reproduced=int("prev" in folders), new_units_sha256=hashes["new"])
        for source, values in (("live", live), ("sim", sim)):
            for variant in ("off", "old", "new"):
                result[f"{source}_{variant}"] = values[variant]
            result[f"{source}_delta"] = values["new"] - values["old"]
        results.append(result)
    require(builds["new"][1] != builds["old"][1], "new DLL matches old DLL")
    if "prev" in builds:
        require(builds["prev"][0] == builds["new"][0] and builds["prev"][1] != builds["new"][1],
                "incorrect control builds")
    write(args.out / "armor_pairs.csv", results)
    require(matches, "no veteran primary fire matched live snapshots")
    write(args.out / "armor_veterans.csv", matches)
    write(args.out / "armor_launches.csv", [
        dict(unit=u, rank=rank, wh=wh, raw=dmg, launches=n) for (u, rank, wh, dmg), n in sorted(counts.items())
    ])
    print("Harness and Auto hashes", builds)
    for roster in ("contact", "ground", "all"):
        group = [r for r in results if roster in ("all", r["roster"])]
        for source in ("live", "sim"):
            delta = [r[source + "_delta"] for r in group]
            gains = [mean(r[source + "_" + v] - r[source + "_off"] for r in group) for v in ("old", "new")]
            print(roster, source, "mean gains", *gains, "mean delta", mean(delta),
                  "mean absolute change", mean(map(abs, delta)), "higher", sum(x > 0 for x in delta), "/", len(delta))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bench_out", type=Path)
    parser.add_argument("--prefix", default="arm27")
    parser.add_argument("--out", type=Path, default=ROOT / "build/armor-audit")
    parser.add_argument("--sim", type=Path, default=ROOT / "build/x86-release/sfc_sim.exe")
    parser.add_argument("--rules", type=Path)
    run(parser.parse_args())
