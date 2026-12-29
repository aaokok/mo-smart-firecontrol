"""Recreate the seven isolated hit-audit fixtures without starting the game."""
import argparse
import hashlib
from pathlib import Path

from bench.bench_sim import ROOT, ground_map


def fixtures():
    aegis = (ROOT / "tools/maps/test_aegis.map").read_bytes()
    ground = ground_map().replace(b"\n", b"\r\n")
    overrides = {
        "crawl": "[E2]\nImage=RIOT\nFearless=no\nStrength=180\n[SA]\nProneDamage=50%",
        "category": ("[UnitedStates]\nArmorInfantryMult=2.0\nArmorUnitsMult=1.5\n"
                     "[Easy]\nArmor=2.0\n[Normal]\nArmor=2.0\n[Difficult]\nArmor=2.0"),
        "rad0": "[MedusaWH]\nRadiation=yes\n[JUMPJET]\nImmuneToRadiation=no",
        "rad1": "[MedusaWH]\nRadiation=yes\n[JUMPJET]\nImmuneToRadiation=yes",
        "poison": "[MedusaWH]\nPoison=yes\n[JUMPJET]\nImmuneToPoison=yes",
        "psy": "[MedusaWH]\nPsychicDamage=yes\n[JUMPJET]\nImmuneToPsionicWeapons=yes",
    }
    # Use identical maps for the native and Auto radiation immunity controls.
    overrides["rad2"] = overrides["rad1"]
    for label, ini in overrides.items():
        base = ground if label == "crawl" else aegis
        yield label, base.rstrip() + b"\r\n\r\n" + ini.replace("\n", "\r\n").encode("ascii") + b"\r\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=ROOT / "build/hit-audit/maps")
    out = parser.parse_args().out
    out.mkdir(parents=True, exist_ok=True)
    for label, data in fixtures():
        dest = out / f"test_hit_{label}.map"
        if not dest.exists():
            with dest.open("xb") as stream:
                stream.write(data)
        if dest.read_bytes() != data:
            raise ValueError(f"Refusing to replace a different fixture: {dest}")
        print(hashlib.sha256(data).hexdigest(), dest.name)


if __name__ == "__main__":
    main()
