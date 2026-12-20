"""Regression checks for --wave against real rules, without launching the game."""
import argparse
import csv
from pathlib import Path
import subprocess
import tempfile

from bench_sim import ROOT, FRAMES, measure, paired_deltas


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sim", type=Path, default=ROOT / "build/x86-release/sfc_sim.exe")
    parser.add_argument("--rules", type=Path)
    args = parser.parse_args()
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
        if list(actual) != list(FRAMES) or actual[91]["units"] != 668 or actual[91]["net"] != 0:
            raise AssertionError("Unexpected frame sequence or roster")
        rows = [dict(model="squad", roster="contact", seed=1, spawn=side, sfc=flag,
                     sim_net_1501=value) for side, flag, value in (("A", 1, 31), ("B", 0, 5), ("A", 0, -2))]
        pairs = paired_deltas(rows)
        if len(pairs) != 1 or pairs[0]["sim_gain_1501"] != 33:
            raise AssertionError("Incorrect pairing across spawns")
    print("[PASS] Wave parsing, opening fidelity, seed variation, deterministic solver, pairing")


if __name__ == "__main__":
    main()
