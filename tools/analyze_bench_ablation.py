"""Summarize the paired Auto ablation CSVs without game files or dependencies."""
import argparse
import csv
import random
from itertools import permutations
from statistics import mean, median

# Index bits: 1 = exact rearm order, 2 = finish bonus, 4 = V2.1 background.
# 'order' on the new background means REMOVE order. 'v20_order' means ADD it.
CELLS = ("v20", "v20_order", "v20_finish", "v20_both",
         "order_finish", "finish", "order", "v21")
CORE = {"v20", "off", *CELLS[4:]}


def read_pairs(stream, block="all"):
    pairs, hashes = {}, {}
    for row in csv.DictReader(stream):
        seed, variant = int(row["seed"]), row["variant"]
        group = pairs.setdefault(seed, {})
        if variant in group:
            raise ValueError(f"duplicate {seed} {variant}")
        if int(row["friendly_cost"]) - int(row["enemy_cost"]) != int(row["net_econ"]):
            raise ValueError(f"inconsistent net value: {row['run_id']}")
        for key in ("map_sha256", "harness_sha256", "sfc_sha256"):
            scope = (key, variant if key == "sfc_sha256" else "")
            if hashes.setdefault(scope, row[key]) != row[key]:
                raise ValueError(f"mixed {key}: {row['run_id']}")
        group[variant] = row
    if any(not CORE <= g.keys() for g in pairs.values()):
        raise ValueError("missing primary control or combination")
    if block == "primary":
        pairs = {s: {k: row for k, row in g.items() if k not in CELLS[1:3]}
                 for s, g in pairs.items()}
    if block == "complete":
        missing = [s for s, g in pairs.items() if not set(CELLS) <= g.keys()]
        print("Excluded incomplete factorial seeds:", missing)
        pairs = {s: g for s, g in pairs.items() if s not in missing}
    if len(pairs) < 2:
        raise ValueError("need at least two paired seeds")
    variants = set(next(iter(pairs.values())))
    if any(set(g) != variants for g in pairs.values()):
        raise ValueError("incomplete blocks or missing controls")
    if variants.intersection(CELLS[1:3]) and not set(CELLS) <= variants:
        raise ValueError("incomplete V2.0 factorial")
    return pairs


def contrasts(v):
    """Compute every contrast within ONE seed before taking summary statistics."""
    result = {"v21-v20": v["v21"] - v["v20"], "v21-off": v["v21"] - v["off"]}
    for name in ("order", "finish", "order_finish", "master", "safety", "top3"):
        if name in v:
            result[name + "-v21"] = v[name] - v["v21"]
    for start, label in ((4, "new"), (0, "old")):
        names = CELLS[start:start + 4]
        if all(name in v for name in names):
            a, b, c, d = (v[name] for name in names)
            result.update({
                label + ":order|bonus=0": b - a, label + ":order|bonus=1": d - c,
                label + ":bonus|order=0": c - a, label + ":bonus|order=1": d - b,
                label + ":interaction": d - c - b + a, label + ":both": d - a,
            })
    if "v20_both" in v:
        result["v20_both-v21"] = v["v20_both"] - v["v21"]
        result["v20_both-v20"] = v["v20_both"] - v["v20"]
    if all(name in v for name in CELLS):
        result["interaction:diff"] = result["new:interaction"] - result["old:interaction"]
        # Average each change over the 6 possible upgrade paths (Shapley).
        cell = [v[name] for name in CELLS]
        contributions = {1: 0, 2: 0, 4: 0}
        for path in permutations(contributions):
            mask = 0
            for bit in path:
                contributions[bit] += cell[mask | bit] - cell[mask]
                mask |= bit
        for key, total in zip(("order", "bonus", "background"), contributions.values()):
            result["share:" + key] = total / 6
    return result


def summarize(pairs, metric):
    def value(row):
        if metric == "late_mean":
            return mean([int(row[f"net_f{f}"]) for f in range(1201, 1501, 30)] + [int(row["net_econ"])])
        return float(row[metric])

    values = [{k: value(row) for k, row in g.items()} for g in pairs.values()]
    print(f"{len(values)} seeds, {metric}")
    print("Means:", "  ".join(f"{k}={mean(g[k] for g in values):.2f}" for k in values[0]))
    effects = [contrasts(g) for g in values]
    # Resample complete seed blocks. All contrasts share the same draws.
    rng = random.Random(20261218)
    n = len(effects)
    draws = [rng.choices(range(n), k=n) for _ in range(10000)]
    print("contrast                  mean     median    +/-/=      bootstrap 95%     leave-one-out means")
    for key in effects[0]:
        x = [g[key] for g in effects]
        pos, neg = sum(a > 0 for a in x), sum(a < 0 for a in x)
        boots = sorted(sum(map(x.__getitem__, draw)) / n for draw in draws)
        low, high = (sum(x) - max(x)) / (n - 1), (sum(x) - min(x)) / (n - 1)
        print(f"{key:20s} {mean(x):9.2f} {median(x):9.2f} {pos:2}/{neg:2}/{n-pos-neg:2}"
              f" [{boots[249]:9.1f},{boots[9749]:9.1f}] [{low:9.1f},{high:9.1f}]")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=argparse.FileType("r", encoding="utf-8"))
    parser.add_argument("--block", choices=["all", "primary", "complete"], default="all",
                        help="primary drops v20_order and v20_finish, complete requires all eight cells per seed")
    parser.add_argument("--metric", default="net_econ",
                        choices=["net_econ", "friendly_cost", "enemy_cost", "retargets",
                                 "net_f301", "net_f601", "net_f901", "net_f1201", "late_mean"])
    args = parser.parse_args()
    summarize(read_pairs(args.csv, args.block), args.metric)
