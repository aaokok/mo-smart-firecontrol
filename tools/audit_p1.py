"""Feed archived engine measurements and new P1 games through the shared C++ formulas."""

import argparse
import hashlib
import json
import subprocess
from itertools import pairwise
from pathlib import Path

from audit_formulas import norm, single
from audit_hit_damage import metadata
from audit_impacts import warp_samples
from audit_infantry_armor import require, rows
from bench_formulas import AUTO, ENGINE, scenarios
from bench.bench_sim import ROOT, digest, write

FACTORS = {"warp_0": 0, "warp_025": 0.25, "warp_05": 0.5}
KEYS = [
    "hits",
    "distance_errors",
    "loss_errors",
    "starts",
    "start_errors",
    "saturated",
    "drop_errors",
]


def measure(folder, label):
    lines = []
    center_differences = []
    before = {}
    if label.startswith("relative_"):
        before = {
            (r["context"], r["victim"]): r["before"]
            for r in rows(folder / "bench_damage.csv")
            if r["event"] == "H"
        }
    for r in rows(folder / "bench_damage.csv.check.csv"):
        if r["event"] != "H":
            continue
        require(r["x87"] == "0x0E7F", folder)
        square = sum(int(r[key]) ** 2 for key in ("dx", "dy", "dz"))
        # The recorder samples the object center. G 48976B instead measures
        # buildings at occupied cells. Preserve every discrepancy in the report.
        predicted, _ = norm(r)
        if predicted != int(r["distance"]):
            center_differences.append(
                (r["unit"], r["context"], predicted, int(r["distance"]))
            )
        pct = hp = 0
        if before and r["wh"] == "MedusaWH":
            hp = before[r["context"], r["id"]]
            pct = -50 if label == "relative_current" else 50
        radius = int(single(r["spread"]) * 256)
        lines.append(
            f"H {square} {r['distance']} {r['raw']} {r['armor']} {r['stronger']} {r['verses']} {radius} {r['percent']} {hp} {pct} {r['observed']}"
        )
    if label.startswith("ground_") or label in FACTORS:
        for r in warp_samples(folder):
            lines.append(
                f"W {r['hp']} {r['max_hp']} {FACTORS.get(label, 1)} {r['start']}"
            )
    if label == "beam_foot":
        for a, b in pairwise(rows(folder / "bench_damage.csv.warp.csv")):
            if a["beams"] == b["beams"] == "52":
                require(
                    a["id"] == b["id"]
                    and int(b["frame"]) == int(a["frame"]) + 1
                    and a["total_step"] == "416",
                    folder,
                )
                lines.append(f"B 52 8 {int(a['remaining']) - int(b['remaining'])}")
    run = subprocess.run(
        [ROOT / "build/p1/check_p1.exe"],
        input="\n".join(lines),
        text=True,
        capture_output=True,
        check=False,
    )
    values = dict(zip(KEYS, map(int, run.stdout.split()), strict=True))
    if center_differences:
        print(folder.name, "center vs observed", center_differences)
    require(
        run.returncode in (0, 1)
        and values["distance_errors"] == len(center_differences)
        and not any(values[k] for k in ("loss_errors", "start_errors", "drop_errors")),
        (folder, values, run.stderr),
    )
    return values


def audit(sb, prefix, out):
    for name, sha in ENGINE.items():
        require(digest(sb / name) == sha, name)
    results = []
    recorded = {r["case"]: r for r in rows(ROOT / "docs/bench/formula_runs.csv")}
    for tag in ("formula28", prefix):
        archived = tag == "formula28"
        for label, seed, data, _, enabled in scenarios():
            if not archived and not (enabled or label in ("air_round", "beam_foot")):
                continue
            folder = sb / "bench_out" / (tag + "_" + label)
            meta = metadata(folder)
            end = json.loads((folder / "bench_summary.json").read_bytes())
            require(
                meta["map_sha256"] == hashlib.sha256(data).hexdigest()
                and meta["seed"] == seed
                and meta["with_sfc"] == enabled
                and meta["trace_damage"]
                and meta["game_speed"] == 0,
                folder,
            )
            require(
                end["headless"]
                and end["exit_reason"] == "frame_cap"
                and end["start_frame"] == 1
                and end["end_frame"] == 1501,
                folder,
            )
            require(
                b"Applying Ares 3.0" in (folder / "syringe.log").read_bytes(), folder
            )
            if enabled and not archived:
                require(meta["sfc_sha256"] == digest(AUTO), folder)
            hashes = {
                k: digest(folder / f)
                for k, f in (
                    ("damage", "bench_damage.csv"),
                    ("units", "bench_units.csv"),
                    ("trace", "bench_trace.jsonl"),
                    ("checks", "bench_damage.csv.check.csv"),
                    ("beam", "bench_damage.csv.warp.csv"),
                )
            }
            same = {k: int(v == recorded[label][k]) for k, v in hashes.items()}
            if archived:
                require(all(same.values()), folder)
            values = measure(folder, label)
            results.append(
                {
                    "series": tag,
                    "case": label,
                    **values,
                    "same_logs": sum(same[k] for k in ("damage", "units", "trace")),
                    "auto": meta["sfc_sha256"] or "",
                    "harness": meta["harness_sha256"],
                    **hashes,
                }
            )
        part = [r for r in results if r["series"] == tag]
        counts = [sum(r[k] for r in part) for k in KEYS]
        print(tag, len(part), dict(zip(KEYS, counts, strict=True)), flush=True)
        if archived:
            require(len(part) == 30 and counts == [75466, 0, 0, 52, 0, 705, 0], tag)
        else:
            require(
                len(part) == 11
                and counts[3] > 0
                and counts[5] == 705
                and len({r["harness"] for r in part}) == 1,
                tag,
            )
    out.parent.mkdir(parents=True, exist_ok=True)
    write(out, results)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sandbox", type=Path, required=True)
    parser.add_argument("--prefix", default="p1math")
    parser.add_argument("--out", type=Path, default=ROOT / "build/p1/results.csv")
    args = parser.parse_args()
    audit(args.sandbox, args.prefix, args.out)
