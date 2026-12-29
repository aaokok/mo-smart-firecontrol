"""Compare P0 diagnostics, live Auto ledgers, and control games to the pinned formula runs."""

import argparse
import hashlib
import json
import math
import subprocess
from pathlib import Path

from audit_formulas import check_hits, splits
from audit_hit_damage import metadata
from audit_infantry_armor import require, rows
from bench_formulas import ENGINE, FOCUS, owner_cases, scenarios
from bench.bench_sim import ROOT, digest, write

PROBE = [*FOCUS, "air_round", "split_zero", "split_half", "split_block", "split_lock"]
CONTROL = [
    name for name, *_ in scenarios() if name.startswith("ground_") or name == "aegis"
]
SIM = ROOT / "build/x86-release/sfc_sim.exe"


def replay(folder, version):
    (path,) = folder.glob("SmartFireControl_snapshot_f*.json")
    snap = json.loads(path.read_bytes())
    require(
        snap["version"] == version and snap["friends"] and not snap["truncated"], path
    )
    result = subprocess.run(
        [SIM, "--strict", "--replay", path], capture_output=True, text=True, check=False
    )
    require(result.returncode == 0, (path, result.stdout[-400:]))
    return snap


def audit(sb, prefix, out, verify=False):
    for name, sha in ENGINE.items():
        require(digest(sb / name) == sha, name)
    cases = {
        name: (seed, data, step)
        for name, seed, data, step, _ in [*scenarios(), *owner_cases()]
    }
    runs, hits, ledgers, controls, owners = [], [], [], [], []
    recorded = {r["case"]: r for r in rows(ROOT / "docs/bench/formula_runs.csv")}
    previous_auto = recorded["aegis"]["auto"]
    current_auto, harness = set(), set()

    def load(group, label, frames=1500):
        baseline = group == "reference"
        folder = (
            sb
            / "bench_out"
            / (("formula28" if baseline else prefix + group) + "_" + label)
        )
        m = metadata(folder)
        seed, data, interval = cases[label]
        summary = json.loads((folder / "bench_summary.json").read_bytes())
        enabled = group in ("before", "after", "live") or (
            baseline and label in CONTROL
        )
        require(
            m["map_sha256"] == hashlib.sha256(data).hexdigest()
            and m["seed"] == seed
            and m["game_speed"] == 0
            and m["trace_damage"]
            and m["with_sfc"] == enabled,
            folder,
        )
        require(
            summary["exit_reason"] == "frame_cap"
            and summary["headless"]
            and (summary["start_frame"], summary["sim_frames"], summary["end_frame"])
            == (1, frames, frames + 1),
            folder,
        )
        require(b"Applying Ares 3.0" in (folder / "syringe.log").read_bytes(), folder)
        trace = [
            json.loads(line)
            for line in (folder / "bench_trace.jsonl").read_bytes().splitlines()
        ]
        require(
            [r["frame"] for r in trace] == list(range(1, frames + 2, interval)), folder
        )
        row = {
            "group": group,
            "case": label,
            "frames": frames,
            "seed": seed,
            "map_sha256": m["map_sha256"],
            "harness": m["harness_sha256"],
            "auto": m["sfc_sha256"] or "",
        }
        for key, file in (
            ("damage", "bench_damage.csv"),
            ("checks", "bench_damage.csv.check.csv"),
            ("units", "bench_units.csv"),
            ("trace", "bench_trace.jsonl"),
        ):
            row[key] = digest(folder / file)
        if baseline:
            require(
                all(
                    row[k] == recorded[label][k]
                    for k in ("damage", "checks", "units", "trace", "harness")
                ),
                folder,
            )
        else:
            harness.add(row["harness"])
            runs.append(row)
        if enabled:
            if baseline or group == "before":
                require(row["auto"] == previous_auto, folder)
            else:
                current_auto.add(row["auto"])
        return folder, row, trace[-1]

    for label in PROBE:
        ref, old, _ = load("reference", label)
        folder, new, _ = load("probe", label)
        require(all(old[k] == new[k] for k in ("damage", "trace", "units")), label)
        events = list(rows(folder / "bench_damage.csv"))
        a, b = [check_hits(label, p, events) for p in (ref, folder)]
        require(
            a["hits"] == b["hits"]
            and not any(
                b[k]
                for k in ("hp_miss", "formula_miss", "launch_miss", "distance_miss")
            ),
            label,
        )
        require(b["phase2_miss"] == (128 if label == "air_round" else 0), label)
        audit_rows = list(rows(folder / "bench_damage.csv.check.csv"))
        row = {
            "case": label,
            "checks": b["hits"],
            "miss_before": a["phase2_miss"],
            "miss_after": b["phase2_miss"],
            "medusa_d": b["medusa_d"],
            "medusa_h": b["medusa_h"],
            "medusa_hp": b["medusa_hp"],
            "parent_l": "",
            "cluster": "",
            "keep": "",
            "child_dmg": "",
            "aims": "",
            "center": "",
            "child_hp": "",
        }
        if label.startswith("relative_"):
            n, p = (88, -50) if label.endswith("current") else (99, 50)
            medusa = [
                r for r in audit_rows if r["wh"] == "MedusaWH" and r["event"] == "H"
            ]
            require(
                len(medusa) == a["phase2_miss"] == n
                and all(int(r["relative"]) == p for r in medusa),
                label,
            )
        if label == "air_high":
            require(b["medusa_d"] == 273 and not b["medusa_h"], label)
        if label.startswith("split_") or label == "uragan":
            uragan = label == "uragan"
            wh, k, dmg = (
                ("Uragan1WH", 2, 65) if uragan else ("SeitaadMissileWH", 12, 80)
            )
            keep = {"uragan": 0.8, "split_half": 0.5, "split_lock": 1}.get(label, 0)
            carriers = [r for r in audit_rows if r["event"] == "L" and r["wh"] == wh]
            require(
                carriers
                and all(
                    int(r["cluster"]) == k
                    and math.isclose(float(r["keep"]), keep)
                    and int(r["child_damage"]) == dmg
                    for r in carriers
                ),
                label,
            )
            split = splits(label, events)
            if uragan:
                require(
                    len(carriers) == 4
                    and split["child_l"] == 8
                    and split["parent_hp"] == 0
                    and split["child_hp"] == 1405,
                    label,
                )
            if label in ("split_block", "split_lock"):
                require(
                    split["child_hp"] == 0
                    and split["center"] == (split["children"] if keep else 0),
                    label,
                )
            row.update(
                parent_l=len(carriers),
                cluster=k,
                keep=keep,
                child_dmg=dmg,
                aims=split["children"],
                center=split["center"],
                child_hp=split["child_hp"],
            )
        hits.append(row)
    # Compare Auto versions on the same fixtures. Incoming is forecast HP in armor-scaled units.
    for label, frames in FOCUS.items():
        for group, ver in (("before", 4), ("after", 5)):
            folder, _, _ = load(group, label, frames)
            snap = replay(folder, ver)
            require(snap["frame"] == frames + 1, folder)
            guns = [w for f in snap["friends"] for w in f["weapons"] if w["dmg"] > 0]
            wh = {a["id"]: a["name"] for a in snap["warheads"]}
            incoming = round(sum(e["inc"] for e in snap["enemies"]), 6)
            u = label == "uragan"
            profile = ("Uragan2WH" if ver == 5 else "Uragan1WH") if u else "MedusaWH"
            require(guns and all(wh[w["wh"]] == profile for w in guns), folder)
            if u:
                events = list(rows(folder / "bench_damage.csv"))
                require(
                    len(events) == 1
                    and events[0]["type"] == "UraganPunchesP"
                    and events[0]["event"] == "L",
                    folder,
                )
                if ver == 5:
                    require(
                        all(
                            w["cluster"] == 2
                            and w["dmg"] == 65 * w["rounds"]
                            and math.isclose(w["keep"], 0.8)
                            and not w["profile_fallback"]
                            for w in guns
                        ),
                        folder,
                    )
                else:
                    require(
                        all(
                            w["cluster"] == 0 and w["dmg"] == 25 * w["rounds"]
                            for w in guns
                        ),
                        folder,
                    )
            elif ver == 5:
                percent = {"relative_current": -50, "relative_maximum": 50}.get(
                    label, 0
                )
                require(
                    all(
                        w["rel_i"] == percent
                        and bool(w["relative"]) == bool(percent)
                        and w["air_threshold"] == (9999 if label == "air_high" else 0)
                        for w in guns
                    ),
                    folder,
                )
                require(
                    all(
                        e["blast_height"] == 500 and e["damage_kind"] == 2
                        for e in snap["enemies"]
                        if e["name"] == "JUMPJET"
                    ),
                    folder,
                )
            require((incoming == 0) == (label == "air_high" and ver == 5), folder)
            # These two control shots do not change the enemy roster.
            if u or label == "air_base" or (label == "air_high" and ver == 4):
                expected = (386.9 if ver == 5 else 95.0) if u else 959.4
                require(math.isclose(incoming, expected, abs_tol=0.0001), folder)
            ledgers.append(
                {
                    "case": label,
                    "group": group,
                    "frame": snap["frame"],
                    "version": ver,
                    "decisions": len(snap["friends"]),
                    "wh": profile,
                    "rounds_damage": guns[0]["dmg"] / guns[0]["rounds"],
                    "cluster": guns[0]["cluster"],
                    "keep": round(guns[0]["keep"], 6),
                    "rel_i": guns[0].get("rel_i", ""),
                    "threshold": guns[0].get("air_threshold", ""),
                    "incoming_raw": incoming,
                }
            )
    for label in CONTROL:
        _, prev, _ = load("reference", label)
        folder, now, end = load("live", label)
        identical = {
            k + "_same": int(prev[k] == now[k]) for k in ("trace", "damage", "units")
        }
        shots = sum(
            e["event"] == "L" and e["wh"] == "MedusaWH"
            for e in rows(folder / "bench_damage.csv")
        )
        controls.append(
            dict(
                case=label,
                **identical,
                f_units=end["f_units"],
                e_units=end["e_units"],
                f_hp=end["f_hp"],
                e_hp=end["e_hp"],
                medusa_l=shots,
            )
        )
    for label, *_ in owner_cases():
        folder, _, _ = load("live", label)
        allow = int(label.endswith("allow"))
        snap = replay(folder, 5)
        wh = {a["id"]: a["name"] for a in snap["warheads"]}
        guns = [
            w
            for f in snap["friends"]
            for w in f["weapons"]
            if wh.get(w["wh"]) == "AbramsCannonWH"
        ]
        require(
            guns and all(w["aff_owner"] == allow and w["aff_a"] != allow for w in guns),
            folder,
        )
        sides = {r["id"]: r["side"] for r in rows(folder / "bench_units.csv")}
        same, enemy = 0, 0
        for r in rows(folder / "bench_damage.csv"):
            if (
                r["event"] == "H"
                and r["wh"] == "AbramsCannonWH"
                and int(r["before"]) > int(r["after"])
            ):
                if sides[r["attacker"]] == sides[r["victim"]]:
                    same += 1
                else:
                    enemy += 1
        require(bool(same) == bool(allow) and enemy > 0, folder)
        owners.append(
            {
                "case": label,
                "affects_owner": allow,
                "affects_allies": 1 - allow,
                "same_house_hits": same,
                "enemy_hits": enemy,
                "decisions": len(snap["friends"]),
            }
        )
    require(
        len(current_auto) == 1
        and previous_auto not in current_auto
        and len(harness) == 1,
        "mixed DLLs",
    )
    out.mkdir(exist_ok=True, parents=True)
    for name, table in (
        ("runs", runs),
        ("hits", hits),
        ("ledgers", ledgers),
        ("control", controls),
        ("owners", owners),
    ):
        report = out / f"p0_{name}.csv"
        reference = ROOT / "docs/bench" / report.name
        if verify:
            require(
                report.resolve() != reference.resolve(),
                "Use a separate verification directory",
            )
        write(report, table)
        if verify:
            require(
                report.read_text() == reference.read_text(),
                f"Changed evidence: {report.name}",
            )
    print(
        f"{len(runs)} runs, {sum(r['checks'] for r in hits)} hit checks, {sum(r['miss_before'] for r in hits)} -> {sum(r['miss_after'] for r in hits)} mismatches"
    )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sandbox", type=Path, required=True)
    parser.add_argument("--prefix", default="p0")
    parser.add_argument("--out", type=Path, default=ROOT / "build/p0/audit")
    parser.add_argument("--verify-recorded", action="store_true")
    args = parser.parse_args()
    audit(args.sandbox, args.prefix, args.out, args.verify_recorded)
