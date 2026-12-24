"""Check archived wave results or run --wave regressions without launching the game."""
import argparse
from collections import Counter, defaultdict
import csv
from pathlib import Path
import statistics
import subprocess
import sys
import tempfile

TOOLS_DIR = Path(__file__).resolve().parents[1]
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from bench.bench_sim import ROOT, FRAMES, MODELS, check_physics, digest, measure, paired_deltas
from bench.analyze_bench_damage import live_damage


def check_results():
    data = ROOT / "docs/bench"
    opening = digest(data / "contact_opening.csv")

    def read(name):
        with (data / f"{name}.csv").open(newline="", encoding="ascii") as f:
            return list(csv.DictReader(f))

    seen_seeds = set()
    for batch, models, splits in [
        ("sim05", ("legacy", "squad"), {"calibration": 1, "holdout": 10}),
        ("sim06", ("squad", "flight", "routing", "combined"), {"holdout": 16, "confirmation": 8}),
        ("sim07", ("squad", "flight", "reload", "split", "payload"), {"holdout": 24}),
        ("sim08", ("flight", "payload", "armor", "cadence", "staged", "cycle"),
         {"holdout": 24, "confirmation": 8}),
        ("sim09", ("flight", "payload", "armor", "cycle", "chain", "retaliate", "chainretaliate"),
         {"holdout": 24}),
    ]:
        rows = read(batch)
        runs = {}
        expected = Counter({(m, s): n for m in models for s, n in splits.items()})
        if Counter((r["model"], r["split"]) for r in rows) != expected:
            raise ValueError(f"{batch}: unexpected model or split counts")
        for r in rows:
            live = {k: v for k, v in r.items() if k.startswith("live_") or k in
                    ("seed", "roster", "spawn", "sfc", "split", "units_sha256", "sfc_sha256", "damage_sha256")}
            if runs.setdefault(r["run"], live) != live or r["opening_sha256"] != opening:
                raise ValueError(f"{batch}: inconsistent input for {r['run']}")
            if batch != "sim05":
                check_physics(r, r["run"])
        pairs = paired_deltas(rows)
        archived = read(batch + "_pairs")
        if batch == "sim05":
            for p in archived:
                p["split"] = "holdout"  # The single calibration game has no partner.
        scored = len(rows) - splits.get("calibration", 0) * len(models)
        def records(table):
            return Counter(tuple(sorted((k, str(v)) for k, v in p.items())) for p in table)

        if (len(runs) != sum(splits.values()) or len(pairs) * 2 != scored
                or any(p["split"] == "calibration" for p in pairs)
                or records(pairs) != records(archived)):
            raise ValueError(f"{batch}: inconsistent archived pairs")
        if batch == "sim06":
            check_flights(read("sim06_flights"), runs.keys())
        seeds = {r["seed"] for r in rows}
        if batch in ("sim07", "sim08", "sim09"):
            if seeds & seen_seeds:
                raise ValueError(f"{batch}: repeated seeds {seeds & seen_seeds}")
            details = read(batch + "_damage")
            check_damage(details, rows, batch)
            if batch == "sim08":
                check_direct(read("sim08_direct"), details)
                check_recheck(read("sim09_recheck"), rows)
        seen_seeds.update(seeds)
        for model in models:
            group = [p for p in pairs if p["model"] == model]
            errors = [statistics.mean(abs(p[f"sim_gain_{f}"] - p[f"live_gain_{f}"]) for p in group)
                      for f in (301, 601, 901, 1501)]
            print(f"{batch} {model}: {len(group)} pairs, gain MAE", *(round(v, 1) for v in errors))
            if batch in ("sim08", "sim09"):
                subset = [r for r in rows if r["model"] == model]
                by_seed = defaultdict(list)
                for p in group:
                    by_seed[p["seed"]].append(p["sim_gain_1501"] - p["live_gain_1501"])
                swapped = statistics.mean(abs(statistics.mean(v)) for v in by_seed.values())
                infantry = [statistics.mean(abs(int(r[f"sim_inf_{f}"]) - int(r[f"live_inf_{f}"]))
                                            for r in subset) for f in (301, 601, 901)]
                print("  HP/net MAE", *(round(statistics.mean(float(r[k]) for r in subset), 1)
                                         for k in ("mae_hp", "mae_net")),
                      "infantry MAE", *(round(v, 1) for v in infantry), "swap-mean gain MAE", round(swapped, 1))


def check_flights(flights, runs):
    keys = {(r["run"], r["projectile"], r["rules_speed"]) for r in flights}
    if {r["run"] for r in flights} != runs or len(keys) != len(flights) or len(keys) != 144:
        raise ValueError("Missing, duplicate or unknown flight groups")
    count = sum(int(r["n"]) for r in flights)
    if count != 25925:
        raise ValueError("Unexpected visible flight count")
    print(f"sim06: {count} visible flights, frame MAE",
          *(round(sum(int(r[m + "_abs_frames"]) for r in flights) / count, 3) for m in ("squad", "flight")))


def check_recheck(rows, original):
    # Retrospective reuse of the 08 traces. Keep these out of the 09 holdout.
    baseline = {r["run"]: r for r in original if r["model"] == "cycle"}
    models = ("cycle", "chain", "retaliate", "chainretaliate")
    expected = Counter((name, model) for name in baseline for model in models)
    if Counter((r["run"], r["model"]) for r in rows) != expected:
        raise ValueError("Incomplete retrospective sample")
    merged = []
    for r in rows:
        old = baseline[r["run"]]
        if r["model"] == "cycle" and any(old[k] != v for k, v in r.items()):
            raise ValueError(f"Changed baseline in {r['run']}")
        merged.append({**{k: old[k] for k in ("roster", "seed", "spawn", "sfc", "live_net_1501")}, **r})
    pairs = paired_deltas(merged)
    for model in models:
        errors = [abs(p["live_gain_1501"] - p["sim_gain_1501"]) for p in pairs if p["model"] == model]
        print(f"sim09 on sim08 (retrospective) {model}: final gain MAE {statistics.mean(errors):.1f}")


def check_direct(samples, details):
    totals, direct = Counter(), Counter()
    for r in details:
        totals[r["wh"]] += int(r["live_hits"])
    unique = set()
    for r in samples:
        key = (r["attacker"], r["victim"], r["wh"], int(r["raw"]), int(r["amount"]))
        if key in unique or int(r["hits"]) <= 0 or key[-1] <= 0:
            raise ValueError("Duplicate or invalid direct-hit bin")
        unique.add(key)
        direct[r["wh"]] += int(r["hits"])
    if direct.total() != 151921 or direct - totals:
        raise ValueError("Direct hits inconsistent with engine damage writes")
    print(f"sim08: {direct.total()} original-target hits at zero distance")


def check_damage(details, rows, batch):
    groups = defaultdict(dict)
    for d in details:
        if d["wh"] in groups[d["run"]] or not 0 <= int(d["original"]) <= int(d["credited"]) <= int(d["visible"]):
            raise ValueError(f"Duplicate or invalid damage group {d['run']}")
        groups[d["run"]][d["wh"]] = d
    if set(groups) != {r["run"] for r in rows}:
        raise ValueError("Inconsistent damage run set")
    cases = defaultdict(list)
    for r in rows:
        if r["model"] == "flight":
            cases[r["seed"]].append(r)
    expected = {("A", "0"), ("A", "1"), ("B", "0"), ("B", "1")}
    for seed, group in cases.items():
        if (len(group) != 4 or {(r["spawn"], r["sfc"]) for r in group} != expected
                or len({(r["split"], r["roster"]) for r in group}) != 1):
            raise ValueError(f"{batch}: inconsistent paired games for {seed}")
    errors = defaultdict(list)
    for r in rows:
        items = groups[r["run"]].values()
        if any(x[key] != r[key] for x in items for key in ("seed", "spawn", "roster", "sfc")):
            raise ValueError(f"Wrong damage group for {r['run']}")
        for key in ("live_hits", "live_applied", "live_excess", "visible", "credited", "original"):
            if sum(int(x[key]) for x in items) != int(r[key]):
                raise ValueError(f"{r['run']}: {key} does not reconcile")
        model = r["model"]
        fragments = groups[r["run"]]["SEITAADMISSILEFRAGWH"]
        for src, m in (("live", "live"), ("sim", model)):
            counts = [(int(r[f"{src}_frag_inf_{f}"]), int(r[f"{src}_frag_assigned_{f}"]))
                      for f in (601, 901, 1501)]
            if (any(not 0 <= i <= n for i, n in counts)
                    or sum(i for i, n in counts) != int(fragments[m + "_infantry"])
                    or sum(n for i, n in counts) != int(fragments[m + "_resolved"]) - int(fragments[m + "_unassigned"])):
                raise ValueError(f"{r['run']}: inconsistent fragment target groups")
        for x in items:
            for m in ("live", model):
                n, infantry, unknown = (int(x[m + "_" + k]) for k in ("resolved", "infantry", "unassigned"))
                if min(n, infantry, unknown) < 0 or infantry + unknown > n:
                    raise ValueError(f"{r['run']}: invalid target counts for {m}")
        for key in ("applied", "excess"):
            if not abs(sum(float(x[f"{model}_{key}"]) for x in items) - float(r[key])) < 0.003:
                raise ValueError(f"{r['run']}: {model} {key} does not reconcile")
        error = sum(abs(float(x[f"{model}_applied"]) - int(x["live_applied"])) for x in items)
        if not abs(error - float(r["wh_abs"])) < 0.003:
            raise ValueError(f"{r['run']}: incorrect summed warhead error")
        errors[model].append(error)
    for model, values in errors.items():
        print(f"{batch} {model}: mean summed absolute warhead error {statistics.mean(values):.1f}")


def check_damage_trace(folder):
    (folder / "bench_units.csv").write_text("frame,id,type\n91,10,ABRM\n91,20,E2\n", encoding="ascii")
    (folder / "bench_projectiles.csv").write_text("id,speed,type\n100,102,CannonAbrams\n", encoding="ascii")
    log = folder / "bench_harness.log"
    log.write_text("[DAMAGE] rows=5\n", encoding="ascii")
    path = folder / "bench_damage.csv"
    events = ("tick,frame,event,bullet,context,type,attacker,target,wh,victim,before,after,amount,distance\n"
              "98,98,L,100,0,CannonAbrams,10,20,WH,0,0,0,30,0\n"
              "99,99,D,100,1,CannonAbrams,10,20,WH,0,0,0,30,0\n"
              "99,99,H,100,1,-,10,0,WH,20,15,0,30,0\n"
              "99,99,H,100,1,-,0,0,Other,10,50,48,2,0\n"
              "100,100,H,0,0,-,0,0,RadSite,10,48,47,1,0\n")
    path.write_text(events, encoding="ascii")
    direct = Counter()
    totals, _ = live_damage(folder, direct)
    if direct != Counter({("ABRM", "E2", "WH", 30, 30): 1}):
        raise AssertionError("Incorrect direct-hit sample or uncapped hit amount")
    if [totals[k] for k in ("live_applied", "live_excess", "outside_hp", "ambiguous_hp",
                            "visible", "credited", "original")] != [18, 15, 1, 2, 1, 1, 1]:
        raise AssertionError("Incorrect attribution of damage, overkill or radiation")
    for bad in (events.replace(",15,0,30,", ",15,3,30,"), events.replace("H,100,1", "H,100,2"),
                events.replace("99,99,D", "99,98,D"), events[:events.index("100,100,H")]):
        path.write_text(bad, encoding="ascii")
        try:
            live_damage(folder)
        except ValueError:
            continue
        raise AssertionError("Accepted invalid engine damage events")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sim", type=Path, default=ROOT / "build/x86-release/sfc_sim.exe")
    parser.add_argument("--rules", type=Path)
    parser.add_argument("--results-only", action="store_true", help="Audit committed CSVs without a simulator or rules")
    args = parser.parse_args()
    if args.results_only:
        return check_results()
    cmd = [args.sim.resolve()]
    if args.rules:
        cmd.extend(["--rules", args.rules.resolve()])
    base = (ROOT / "docs/bench/contact_opening.csv").read_text().splitlines()
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder)
        check_damage_trace(path)
        opening = path / "opening.csv"
        out = path / "trace.csv"

        def run(*flags, valid=True):
            result = subprocess.run([*cmd, "--wave", "opening.csv", "--csv", "trace.csv", *flags],
                                    cwd=path, capture_output=True, timeout=30)
            if result.returncode not in ([0] if valid else [1, 2]):
                raise AssertionError(f"{flags} returned {result.returncode}: {result.stderr}")
            if valid:
                return out.read_bytes()

        for bad in (base + [base[1]], base[:2], base[:1] + ["1,0,unknown"],
                    base[:1] + [base[1].replace(",E2,", ",UNKNOWN_TYPE,")] + base[2:],
                    [base[0].replace("hp", "wrong")] + base[1:]):
            opening.write_text("\n".join(bad) + "\n")
            run(valid=False)
        opening.write_text("\n".join(base) + "\n")
        for flags in (["--synthetic"], ["--seed", "bogus"], ["--seeds", "2"],
                      ["--wave-model", "bogus"], ["--wave-model", "flight", "--legacy-wave"],
                      ["--no-swap"], ["--csv", "./opening.csv"]):
            run(*flags, valid=False)
        vanilla = run("--seed", "72213")
        actual = measure(out)
        with out.open(newline="") as stream:
            first = [r for r in csv.DictReader(stream) if int(r["frame"]) == 91]
        for r, initial in zip(first, csv.DictReader(base), strict=True):
            for k in ("id", "side", "type", "x", "y", "cost", "ammo", "rearm"):
                if r[k] != initial[k]:
                    raise AssertionError(f"Changed opening {k}")
        smart = run("--seed", "72213", "--smart")
        if smart != run("--seed", "72213", "--smart") or smart == vanilla:
            raise AssertionError("Non-determinism or inactive solver")
        if vanilla == run("--seed", "72214") or vanilla == run("--legacy-wave"):
            raise AssertionError("Model selection or seed ignored")
        outputs = set()
        models = [model for model in MODELS if model != "legacy"]
        for model in models:
            flags = ["--seed", "72213", "--smart", "--wave-model", model]
            trace = run(*flags)
            if trace != run(*flags, "--damage-events") or (model == "squad" and trace != smart):
                raise AssertionError(f"{model}: unstable trace or default changed")
            if measure(out)[91] != actual[91]:
                raise AssertionError(f"{model}: changed the common opening")
            outputs.add(trace)
        if len(outputs) != len(models):
            raise AssertionError("Two wave models produced identical traces")
        if list(actual) != list(FRAMES) or actual[91]["units"] != 668 or actual[91]["net"] != 0:
            raise AssertionError("Unexpected frame sequence or roster")
        rows = [dict(model="squad", roster="contact", seed=1, spawn=side, sfc=flag,
                     sim_net_1501=value) for side, flag, value in (("A", 1, 31), ("B", 0, 5), ("A", 0, -2))]
        rows.extend([dict(rows[1], roster="ground", sfc=1), dict(rows[1], split="holdout", sfc=1)])
        pairs = paired_deltas(rows)
        if len(pairs) != 1 or pairs[0]["sim_gain_1501"] != 33:
            raise AssertionError("Incorrect pairing across spawns, rosters or splits")
        try:
            paired_deltas(rows + [rows[0]])
        except ValueError:
            pass
        else:
            raise AssertionError("Accepted duplicate simulation result")
    print("[PASS] Wave parsing, opening fidelity, seeds, deterministic solver, pairing and damage traces")


if __name__ == "__main__":
    main()
