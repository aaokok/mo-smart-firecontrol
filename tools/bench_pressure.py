"""Generate equal and outnumbered scenarios on the existing Contact terrain."""

import argparse
import csv
import re
from collections import Counter
from pathlib import Path

from bench.bench_sim import ROOT, ground_map

SEEDS = (314159, 271828, 161803, 141421)
SCENARIOS = ("armor", "armor_short", "mixed", "mixed_short", "armor_edge", "mixed_edge")


def wing(case, short):
    if short and case == "armor_edge":
        return {"MAMM": 3, "TTNK": 3, "ABRM": 2}
    if short and case == "mixed_edge":
        return {"E2": 13, "SHOCK": 6, "MAMM": 3, "TTNK": 2, "SEITAAD": 1}
    if case.startswith("armor"):
        return (
            {"MAMM": 2, "TTNK": 2, "ABRM": 2}
            if short
            else {"MAMM": 3, "TTNK": 3, "ABRM": 3}
        )
    if short:
        return {"E2": 10, "SHOCK": 5, "MAMM": 2, "TTNK": 2, "SEITAAD": 1}
    return {"E2": 15, "SHOCK": 7, "MAMM": 3, "TTNK": 3, "SEITAAD": 2}


def fixture(case, spawn, wings=None):
    # Two wings per side. Player @ A/B are map positions, including after a swap.
    text = ground_map().decode()
    team = text.split("[03000000]\n", 1)[1].split("\n[", 1)[0]
    text = text.split("[TaskForces]", 1)[0].replace("SFC - Ground", f"SFC - {case}")
    text += """[Triggers]
01000019=Neutral,<none>,Reveal,0,1,1,1,0
04000000=Neutral,<none>,Wave,0,1,1,1,0
[Events]
01000019=1,13,0,1
04000000=1,13,0,5
[Tags]
01000023=0,Map,01000019
05000000=0,Wave,04000000
[ScriptTypes]
0=01000038
[01000038]
Name=Attack any - repeat
0=0,1
1=6,1
[TaskForces]
0=02000000
1=02000001
[TeamTypes]
0=03000000
1=03000001
2=03000002
3=03000003
[Actions]
01000019=1,16,0,0,0,0,0,0,A
04000000=4"""
    points = ("U", "AE", "V", "AF")
    for i, point in enumerate(points):
        text += f",107,1,0300000{i},0,0,0,0,{point}"
    for i, side in enumerate("AB"):
        units = (
            wings[i]
            if wings
            else wing(case, case.endswith(("_short", "_edge")) and side == spawn)
        )
        text += f"\n\n[0200000{i}]\nName=Wave {side}\nGroup=-1\n"
        text += "".join(
            f"{j}={n},{unit}\n" for j, (unit, n) in enumerate(units.items())
        )
    for i, point in enumerate(points):
        body = re.sub(r"Name=.*", f"Name=Wave {point}", team)
        body = body.replace("Waypoint=U", f"Waypoint={point}")
        if i % 2:
            body = body.replace("Player @ A", "Player @ B").replace(
                "02000000", "02000001"
            )
        text += f"\n[0300000{i}]\n{body}\n"
    return text.replace("\n", "\r\n").encode()


def beam_fixture():
    # Separate mechanics probe. Neither side of the pressure matrix uses these overrides.
    text = fixture("mixed", "A", ({"CLEG": 8}, {"MAMM": 1})).decode().replace("\r", "")
    # Preserve the exact line breaks of the archived probe.
    text = text.replace("0=8,CLEG\n\n\n", "0=8,CLEG\n\n")
    text += "\n[MAMM]\nPrimary=none\nSecondary=none\nStrength=5000\n"
    return text.replace("\n", "\r\n").encode()


def measure(folder, case):
    roster = {}
    end = []
    with (folder / "bench_units.csv").open(newline="") as stream:
        for r in csv.DictReader(stream):
            if r["type"] == "AMCV":
                continue
            if r["frame"] == "91":
                roster[r["id"]] = (r["side"], r["type"], int(r["cost"]))
            if r["frame"] == "1501" and r["id"] in roster:
                end.append(r)
    result = {}
    for side, team in (("0", "own"), ("1", "enemy")):
        actual = Counter(u for s, u, _ in roster.values() if s == side)
        expected = Counter(
            wing(case, case.endswith(("_short", "_edge")) and side == "0")
        )
        if actual != expected + expected:
            raise ValueError(f"{folder}: {side} {actual}")
        result[f"{team}_start"] = sum(c for s, _, c in roster.values() if s == side)
        result[f"{team}_left"] = sum(int(r["cost"]) for r in end if r["side"] == side)
    result["net"] = result["own_left"] - result["enemy_left"]
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=ROOT / "build/pressure/maps")
    out = parser.parse_args().out
    out.mkdir(parents=True, exist_ok=True)
    maps = {
        f"test_p2_{case}_{pos}": fixture(case, pos)
        for case in SCENARIOS
        for pos in "AB"
    }
    maps["test_p2_beam"] = beam_fixture()
    for name, data in maps.items():
        path = out / f"{name}.map"
        if not path.exists():
            with path.open("xb") as stream:
                stream.write(data)
        if path.read_bytes() != data:
            raise ValueError(f"Refusing to overwrite {path}")
