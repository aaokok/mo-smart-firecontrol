"""Recheck successful Auto retargets against the non-instrumented paired runs."""
import argparse
import csv
from pathlib import Path
import re

from run_bench_matrix import audit, digest, dll_for, launch

VARIANTS = ("v21", "order", "finish", "order_finish")
FIELDS = ("frame rank shooter unit rearm soon peak direct target enemy tier real "
          "estimated allocated volley candidate").split()


def read_orders(out, count):
    log = (out / "SmartFireControl.log").read_text(encoding="utf-8", errors="replace")
    orders = {}
    for line in log.splitlines():
        if "[BENCH-AIM] " in line:
            row = dict(zip(FIELDS, line.split("[BENCH-AIM] ")[1].split(), strict=True))
            key = (int(row["frame"]), int(row["shooter"]))
            if key in orders:
                raise ValueError(f"{out}: duplicate retarget at {key}")
            orders[key] = row
    if len(orders) != count:
        raise ValueError(f"{out}: {len(orders)} retargets vs {count}")
    return orders


def compare(seed, orders):
    for other in ("order", "finish"):
        a, b = orders["v21"], orders[other]
        # Compare target IDs by frame and shooter, ignoring dispatch order alone.
        changes = [k for k in sorted(a.keys() | b.keys())
                   if a.get(k, {}).get("target") != b.get(k, {}).get("target")]
        if not changes:
            continue
        first = changes[0][0]
        for key in changes:
            if key[0] != first:
                break
            for name, log in (("v21", a), (other, b)):
                yield dict(seed=seed, compared_to=other, variant=name,
                           **log.get(key, dict(frame=key[0], shooter=key[1])))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sandbox", type=Path, required=True)
    parser.add_argument("--tag", required=True, help="Existing forward run tag")
    parser.add_argument("--seeds", type=int, nargs="+", required=True)
    parser.add_argument("--audit-only", action="store_true")
    parser.add_argument("--csv", type=Path, required=True)
    args = parser.parse_args()
    if not re.fullmatch(r"[a-zA-Z0-9_-]{1,30}", args.tag) or args.csv.exists():
        parser.error("invalid tag or output already exists")
    if len(set(args.seeds)) != len(args.seeds) or any(not 0 <= s <= 0x7fffffff for s in args.seeds):
        parser.error("invalid or duplicate seeds")
    root = args.sandbox.resolve() / "bench_out"
    rows = []
    for seed in args.seeds:
        orders = {}
        for name in VARIANTS:
            base = root / f"{args.tag}_{seed}_{name}"
            reference, _ = audit(base, seed, name)
            variant = "trace_" + name
            out = root / f"{args.tag}_{seed}_{variant}"
            if not out.exists() and not args.audit_only:
                launch(root.parent, out.name, seed, dll_for(variant))
            run, _ = audit(out, seed, variant)
            for key in ("trace_sha256", "retargets", "cease_fire", "cycles"):
                if run[key] != reference[key]:
                    raise ValueError(f"{out}: diagnostic changed {key}")
            if digest(out / "spawn.ini") != digest(base / "spawn.ini"):
                raise ValueError(f"{out}: spawn mismatch")
            orders[name] = read_orders(out, run["retargets"])
            # Proxy based on the final assigned volley, not a count of bonus applications.
            covered = [r for r in orders[name].values()
                       if r["direct"] == "1" and float(r["allocated"]) > 0
                       and float(r["volley"]) >= max(1, float(r["allocated"]))]
            short = sum(float(r["volley"]) < float(r["real"]) for r in covered)
            print(out.name, run["retargets"], "matched, cover budget:", len(covered),
                  "of which below real HP:", short, flush=True)
        rows.extend(compare(seed, orders))
    with args.csv.open("x", encoding="utf-8", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=["seed", "compared_to", "variant", *FIELDS], lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


if __name__ == "__main__":
    main()
