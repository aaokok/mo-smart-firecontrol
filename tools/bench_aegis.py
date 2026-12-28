"""Paired MO 3.3.6 Aegis vs Rocketeer stress test, using the offline simulator."""
import argparse
from collections import Counter
import csv
from pathlib import Path
from statistics import mean
import subprocess

ROOT = Path(__file__).resolve().parents[1]
FIELDS = "id side type x y hp max_hp cost ammo reload rearm team_id way_x way_y".split()
CASES = ("compact", "staggered", "wide")
START = 91  # kWaveStart, the initial sample before either team fires


def opening(path, case):
    # Coordinates in leptons (256 per cell). All ships can see the lead unit.
    with path.open("w", newline="", encoding="ascii") as f:
        w = csv.writer(f)
        w.writerow(FIELDS)
        for i in range(9):
            x, y = -288 * (i // 3), 320 * (i % 3 - 1)
            if case == "wide":
                x, y = 0, 256 * (i - 4)
            rearm = 1 + (i * 7) % 15 if case == "staggered" else 0
            w.writerow([1 + i, 0, "AEGIS", 16384 + x, 16384 + y, 720, 720, 1650,
                        -1, 0, rearm, 1, -1, -1])
        for i in range(33):
            if case == "wide":
                x, y = 1024 + 256 * (i // 11), 224 * (i % 11 - 5)
            elif i == 0:
                x, y = 768, 0
            else:
                row, col = divmod(i - 1, 8)
                x, y = 1056 + 160 * row, 224 * col - 784
            w.writerow([101 + i, 1, "JUMPJET", 16384 + x, 16384 + y, 135, 135, 450,
                        -1, 0, 0, 2, -1, -1])


def measure(log, trace, case, seed, policy):
    # 20mm is instant, so the global projectile counters must be Medusa only.
    # An impact can splash multiple targets after flyers move to a new ship.
    first = {}
    hits = 0
    launched = incoming = excess = applied = 0
    last_hit = None
    stats = {}
    remaining = None
    for line in log.splitlines():
        kind, _, body = line.partition(" ")
        if kind == "Launch":
            frame, src, dst, weapon = body.split(",")
            if weapon != "Medusa" or not 1 <= int(src) <= 9:
                raise ValueError(line)
            first.setdefault(src, dst)
            launched += 1
        elif kind == "Payload":
            frame, src, dst, wh, direct, dmg, over, _, _ = body.split(",")
            if wh == "JumpjetSSA":
                incoming += float(dmg)
            elif wh == "MedusaWH":
                if not 0 < float(direct) <= 41 or (float(dmg) + float(over)) % 41:
                    raise ValueError(f"Unexpected damage or armor: {line}")
                hits += 1
                applied += float(dmg)
                excess += float(over)
                last_hit = int(frame)
            else:
                raise ValueError(line)
        elif kind == "Physics":
            stats = dict(item.split("=") for item in body.split())
        elif kind == "Wave":
            remaining = dict(item.split("=") for item in body.split())["remaining"]
    if (not remaining or remaining.split("/")[1] != "0" or len(first) != 9 or
            applied != 33 * 135 or excess != 33 * 29 or
            launched != int(stats["launched"]) or launched != int(stats["resolved"]) or
            hits != int(stats["primary"]) or launched - hits != int(stats["lost"])):
        raise ValueError(f"Unexpected fight or unresolved missiles: {trace}\n{log[-350:]}")
    # Cross-check damage against the independent survivor samples and retain
    # early kills: a distributed volley can leave several targets barely alive.
    with trace.open(encoding="ascii", newline="") as f:
        samples = list(csv.DictReader(f))
    end = samples[-1]["frame"]
    ships = [r for r in samples if r["frame"] == end and r["side"] == "0"]
    if (len(ships) != int(remaining.split("/")[0]) or
            sum(float(r["hp"]) for r in ships) + incoming != 9 * 720):
        raise ValueError(f"Inconsistent ship losses: {trace}")
    alive = Counter(int(r["frame"]) - START for r in samples if r["side"] == "1")
    kills = {f"kills_{t}": 33 - alive[t] for t in (30, 60, 90, 120, 180, 240)}
    spread = Counter(first.values())
    return dict(case=case, seed=seed, policy=policy,
                first_targets=len(spread), first_peak=max(spread.values()), launched=launched, hits=hits,
                splash_hits=int((applied + excess) / 41) - hits,
                lost=int(stats["lost"]), excess_hp=int(excess), clear_frames=last_hit - START,
                damage_taken=int(incoming), ships_left=len(ships), **kills)


def write_rows(path, rows):
    with path.open("w", encoding="ascii", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        w.writeheader()
        w.writerows(rows)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--sim", type=Path, default=ROOT / "build/x86-release/sfc_sim.exe")
    p.add_argument("--rules", type=Path)
    p.add_argument("--out", type=Path, default=ROOT / "build/aegis")
    p.add_argument("--seed", type=int, default=1337)
    p.add_argument("--seeds", type=int, default=20)
    args = p.parse_args()
    if args.seeds < 1 or args.seed < 1 or args.seed + args.seeds - 1 > 0xffffffff:
        p.error("Expected a nonempty range of positive uint32 seeds")
    args.out.mkdir(parents=True, exist_ok=True)
    rows = []
    summary = []
    for case in CASES:
        start = f"{case}.csv"
        opening(args.out / start, case)
        for seed in range(args.seed, args.seed + args.seeds):
            for policy in ("nearest", "smart"):
                name = f"{case}_{seed}_{policy}"
                cmd = [args.sim.resolve(), "--wave", start, "--wave-model", "nearest",
                       "--damage-events", "--seed", str(seed), "--csv", name + ".csv"]
                if args.rules:
                    cmd += ["--rules", args.rules.resolve()]
                if policy == "smart":
                    cmd.append("--smart")
                log = subprocess.check_output(cmd, cwd=args.out, text=True, timeout=30)
                (args.out / (name + ".log")).write_text(log, encoding="utf-8")
                rows.append(measure(log, args.out / (name + ".csv"), case, seed, policy))
        for policy in ("nearest", "smart"):
            group = [r for r in rows if r["case"] == case and r["policy"] == policy]
            avg = {k: round(mean(r[k] for r in group), 2) for k in group[0]
                   if k not in ("case", "seed", "policy")}
            lost_pct = 100 * sum(r["lost"] for r in group) / sum(r["launched"] for r in group)
            summary.append(dict(case=case, policy=policy, runs=len(group), **avg, lost_pct=round(lost_pct, 2)))
    write_rows(args.out / "runs.csv", rows)
    write_rows(args.out / "summary.csv", summary)
    print((args.out / "summary.csv").read_text(encoding="ascii"))


if __name__ == "__main__":
    main()
