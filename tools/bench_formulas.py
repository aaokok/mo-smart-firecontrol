"""Run controlled calculations in the registered local MO 3.3.6 copy only."""

import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

from bench_pressure import beam_fixture, fixture
from bench.bench_sandbox_guard import check_entry, require_sandbox
from bench.bench_sim import ROOT, digest, ground_map

ENGINE = {
    "gamemd.exe": "7b8a068535d6af06845edf95ae829b113d00c02909330e16f197426cd7db94b6",
    "Ares.dll": "93ce890f387a6c1b3240a2dd7b674f25fec5a0e96f0b0d0306796b2edf7b5b83",
    "Ares.dll.inj": "8877f21a2e4de10cb3612a4a97e801e057489b6a15d39bfd3706ea58c05ed5c4",
}
AUTO = ROOT / "build/release/auto/SmartFireControl.dll"
HARNESS = ROOT / "build/formula/bench/SfcBenchHarness.dll"
PREFIX = "formula28"


def extra(data, ini):
    return (
        data.rstrip()
        + b"\r\n\r\n"
        + ini.replace("\n", "\r\n").encode("ascii")
        + b"\r\n"
    )


def scenarios():
    # label, seed, map, sample interval, use phase-two Auto
    ground = ground_map().replace(b"\n", b"\r\n")
    for seed in (529691503, 632961443, 668780043, 730239, 928371):
        yield f"ground_{seed}", seed, ground, 30, True
    for factor in ("0", "0.25", "0.5"):
        ini = "\n".join(
            f"[{wh}]\nTemporal.HealthFactor={factor}"
            for wh in ("ChronoWarpWH", "ChronoBeam", "ChronoBlasterWH")
        )
        yield "warp_" + factor.replace(".", ""), 632961443, extra(ground, ini), 30, True
    yield "beam", 314159, beam_fixture(), 30, False
    aa = (ROOT / "tools/maps/test_aegis.map").read_bytes()
    yield "aegis", 1337, aa, 5, True
    for label, value in (
        ("base", ""),
        ("high", "DamageAirThreshold=9999"),
        ("wide", "CellSpread=1.25\nPercentAtMax=0.37"),
    ):
        data = extra(aa, "[MedusaWH]\n" + value) if value else aa
        yield "air_" + label, 1337, data, 5, False
    for label, p, enemies in (
        ("zero", 0, "yes"),
        ("half", 0.5, "yes"),
        ("one", 1, "yes"),
        ("block", 0, "no"),
        ("lock", 1, "no"),
    ):
        ini = (
            f"[SeitaadMissileP]\nRetargetAccuracy={p}\n"
            f"[SeitaadMissileFragWH]\nAffectsEnemies={enemies}"
        )
        yield "split_" + label, 529691503, extra(ground, ini), 30, False
    armor = fixture("armor", "A", ({"ABRM": 3}, {"ABRM": 3}))
    for label, delay, cost in (
        ("fixed", "7", 1),
        ("random", "-1", 1),
        ("free", "7", 0),
    ):
        ini = (
            f"[ABRM]\nAmmo=200\nReload=5000\nEmptyReload=5000\nBurstDelay0={delay}\n"
            "BurstDelay1=11\nStrength=30000\n[145mm]\nBurst=3\nROF=40\n"
            f"Ammo={cost}\n[AbramsCannonWH]\nCellSpread=2.25\nPercentAtMax=0.37"
        )
        yield "burst_" + label, 314159, extra(armor, ini), 1, False
    for label, percent in (("current", -50), ("maximum", 50)):
        ini = f"[MedusaWH]\nRelativeDamage=yes\nRelativeDamage.Infantry={percent}"
        yield "relative_" + label, 1337, extra(aa, ini), 5, False
    uragan = fixture("uragan", "A", ({"URAGAN": 1}, {"MAMM": 4}))
    yield "uragan", 314159, uragan, 5, False
    ini = (
        "[ABRM]\nAmmo=6\nReload=90\nEmptyReload=120\nReloadAmount=6\n"
        "NoAmmoWeapon=-1\nBurstDelay0=7\nBurstDelay1=11\nStrength=30000\n"
        "[145mm]\nBurst=3\nROF=40\nAmmo=2"
    )
    yield "burst_reload", 314159, extra(armor, ini), 1, False
    ini = "[MedusaWH]\nCellSpread=0.265625\nPercentAtMax=0.22"
    yield "air_round", 1337, extra(aa, ini), 5, False
    # Two wings share one high-HP target. Fire from range to avoid crowding.
    mass = fixture("convergence", "A", ({"CLEG": 36}, {"MAMM": 1}))
    mass = mass.replace(b"04000000=4,107", b"04000000=3,107").replace(
        b",107,1,03000003,0,0,0,0,AF", b""
    )
    ini = (
        "[MAMM]\nIsGattling=no\nPrimary=none\nSecondary=none\nStrength=30000\n"
        "[NeutronRifle]\nRange=24\n[NeutronRifleE]\nRange=24\nDamage=8"
    )
    yield "beam_cap", 314159, extra(mass, ini), 5, False
    first = mass.replace(
        b"107,1,03000000,0,0,0,0,U,107,1,03000001,0,0,0,0,AE",
        b"107,1,03000001,0,0,0,0,AE,107,1,03000000,0,0,0,0,U",
    )
    yield "beam_first", 314159, extra(first, ini), 5, False
    foot = first.replace(b"36,CLEG", b"36,E2")
    yield (
        "beam_foot",
        314159,
        extra(foot, ini + "\n[E2]\nPrimary=NeutronRifle\nElitePrimary=NeutronRifleE"),
        5,
        False,
    )
    guard = mass.replace(b"0=0,1\r\n1=6,1", b"0=5,100\r\n1=6,1")
    ini += (
        "\n[CLEG]\nGuardRange=26\nSight=10\n"
        "[NeutronRifle2]\nRange=24\nDamage=8\n[NeutronRifle2E]\nRange=24\nDamage=8"
    )
    yield "beam_guard", 314159, extra(guard, ini), 5, False


# Finish with a live decision while the first URAGAN carrier is still in flight.
FOCUS = {
    "air_base": 170,
    "air_high": 170,
    "relative_current": 170,
    "relative_maximum": 170,
    "uragan": 220,
}


def owner_cases():
    armor = fixture("armor", "A", ({"ABRM": 3}, {"ABRM": 3}))
    for tag, allies, owner in (("allow", "no", "yes"), ("deny", "yes", "no")):
        ini = (
            "[ABRM]\nStrength=30000\n[145mm]\nAmmo=0\nDamage=20\n[AbramsCannonWH]\n"
            f"CellSpread=10\nPercentAtMax=1\nAffectsAllies={allies}\nAffectsOwner={owner}"
        )
        yield "owner10_" + tag, 314159, extra(armor, ini), 5, True


def run(sb, harness, prefix, selected, focus=False, auto=AUTO, owners=False):
    for name, sha in ENGINE.items():
        if digest(sb / name) != sha:
            raise ValueError(f"Unsupported engine file: {name}")
    for sub in ("Maps", "Maps/Custom"):
        check_entry(sb / sub, directory=True)
    for label, seed, data, interval, enabled in (
        owner_cases() if owners else scenarios()
    ):
        if focus and label not in FOCUS:
            continue
        if selected and label not in selected:
            continue
        case = prefix + "_" + label
        path = sb / "Maps/Custom" / f"test_formula_{label}.map"
        check_entry(path)
        if not path.exists():
            with path.open("xb") as stream:
                stream.write(data)
        if path.read_bytes() != data:
            raise ValueError(f"Different fixture already present: {path}")
        args = [
            sys.executable,
            "-B",
            "tools/bench/run_bench_sandbox.py",
            "--sandbox",
            str(sb),
            "--run-id",
            case,
            "--map",
            path.relative_to(sb).as_posix(),
            "--seed",
            str(seed),
            "--strict-frames",
            "--max-frames",
            str(FOCUS[label] if focus else 1500),
            "--sample-interval",
            str(interval),
            "--timeout",
            "90",
            "--harness-dll",
            str(harness),
            "--trace-damage",
        ]
        if enabled or focus:
            args += ["--with-sfc", "--sfc-dll", str(auto)]
        log = ROOT / "build/formula" / (case + ".txt")
        log.parent.mkdir(parents=True, exist_ok=True)
        with log.open("xb") as stream:
            proc = subprocess.run(
                args, stdout=stream, stderr=subprocess.STDOUT, cwd=ROOT, check=False
            )
        print(case, proc.returncode, flush=True)
        if proc.returncode:
            raise RuntimeError(log)
        meta = json.loads((sb / "bench_out" / case / "runner_result.json").read_bytes())
        if meta["map_sha256"] != hashlib.sha256(data).hexdigest():
            raise ValueError(case)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sandbox", required=True, type=Path)
    parser.add_argument("--harness", default=HARNESS, type=Path)
    parser.add_argument("--prefix", default=PREFIX)
    parser.add_argument("--auto", default=AUTO, type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--only", choices=[s[0] for s in scenarios()], nargs="+")
    mode.add_argument(
        "--focus", action="store_true", help="capture five in-combat Auto snapshots"
    )
    mode.add_argument(
        "--owners", action="store_true", help="test explicit same-house overrides"
    )
    args = parser.parse_args()
    if not args.prefix.isalnum() or not args.prefix.isascii():
        parser.error("Use an alphanumeric prefix")
    run(
        require_sandbox(args.sandbox),
        args.harness.resolve(),
        args.prefix,
        args.only,
        args.focus,
        args.auto.resolve(),
        args.owners,
    )
