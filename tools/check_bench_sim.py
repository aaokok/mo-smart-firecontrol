"""Check archived wave results or run --wave regressions without launching the game."""
import argparse
from collections import Counter
import csv
from pathlib import Path
import statistics
import subprocess
import tempfile

from bench_sim import ROOT, FRAMES, check_physics, digest, measure, paired_deltas


def check_results():
    data = ROOT / "docs/bench"
    opening = digest(data / "contact_opening.csv")

    def read(name):
        with (data / f"{name}.csv").open(newline="", encoding="ascii") as f:
            return list(csv.DictReader(f))

    for batch, models, splits in [
        ("sim05", ("legacy", "squad"), {"calibration": 1, "holdout": 10}),
        ("sim06", ("squad", "flight", "routing", "combined"), {"holdout": 16, "confirmation": 8}),
    ]:
        rows = read(batch)
        runs = {}
        expected = Counter({(m, s): n for m in models for s, n in splits.items()})
        if Counter((r["model"], r["split"]) for r in rows) != expected:
            raise ValueError(f"{batch}: unexpected model or split counts")
        for r in rows:
            live = {k: v for k, v in r.items() if k.startswith("live_") or k in
                    ("seed", "roster", "spawn", "sfc", "split", "units_sha256", "sfc_sha256")}
            if runs.setdefault(r["run"], live) != live or r["opening_sha256"] != opening:
                raise ValueError(f"{batch}: inconsistent input for {r['run']}")
            if batch == "sim06":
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
        for model in models:
            group = [p for p in pairs if p["model"] == model]
            errors = [statistics.mean(abs(p[f"sim_gain_{f}"] - p[f"live_gain_{f}"]) for p in group)
                      for f in (301, 601, 901, 1501)]
            print(f"{batch} {model}: {len(group)} pairs, gain MAE", *(round(v, 1) for v in errors))


def check_flights(flights, runs):
    keys = {(r["run"], r["projectile"], r["rules_speed"]) for r in flights}
    if {r["run"] for r in flights} != runs or len(keys) != len(flights) or len(keys) != 144:
        raise ValueError("Missing, duplicate or unknown flight groups")
    count = sum(int(r["n"]) for r in flights)
    if count != 25925:
        raise ValueError("Unexpected visible flight count")
    print(f"sim06: {count} visible flights, frame MAE",
          *(round(sum(int(r[m + "_abs_frames"]) for r in flights) / count, 3) for m in ("squad", "flight")))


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
        for model in ("squad", "flight", "routing", "combined"):
            flags = ["--seed", "72213", "--smart", "--wave-model", model]
            trace = run(*flags)
            if trace != run(*flags) or (model == "squad" and trace != smart):
                raise AssertionError(f"{model}: unstable trace or default changed")
            if measure(out)[91] != actual[91]:
                raise AssertionError(f"{model}: changed the common opening")
            outputs.add(trace)
        if len(outputs) != 4:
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
    print("[PASS] Wave parsing, opening fidelity, seed variation, deterministic solver, pairing")


if __name__ == "__main__":
    main()
