"""Smoke-test the built simulator's CLI and replay contract without a game install."""

import copy
import json
import subprocess
import tempfile
from pathlib import Path

SIM = Path(__file__).resolve().parents[2] / "build/x86-release/sfc_sim.exe"


def fixture():
    # Shooter 0 covers the low-HP target. Shooter 1 must see that reservation.
    return {
        "version": 2, "frame": 100, "max_orders": 20, "stagger_seed": 0,
        "dry_run": 1, "truncated": 0, "live_mode": 2, "solve_mode": 2,
        "range_params": {"elev_direct": [0] * 32, "elev_arcing": [0] * 32, "rad_wh_id": 0},
        "warheads": [{"id": 1, "name": "example"}],
        "verses": [{"wh": 1, "arm": 3, "v": 1.1, "pa": 1}],
        "allies": [],
        "enemies": [
            {"idx": i, "uid": 101 + i, "x": 1400 + i * 100, "y": 1000, "arm": 3,
             "hp": hp, "master": -1, "carrier": -1, "armed": 1, "cost": 900, "threat": 95}
            for i, hp in enumerate([150, 450])
        ],
        "friends": [
            {"idx": i, "uid": 200 + i, "x": 1000, "y": 1000, "ch": 1,
             "cur_e": -1, "los0": -1, "los1": -1, "ally_idx": -1, "max_q": 1584, "obs": 1,
             "weapons": [{"wh": 1, "slot": 0, "max_r": 1584, "dmg": 180, "rof": 55, "obs": 1}]}
            for i in range(2)
        ],
        "probes": [{"fi": i, "ei": i, "slot": 0, "fe": 0, "close": -1, "sg": -1} for i in range(2)],
        "decisions": [{"fi": i, "act": 1, "ei": i, "wi": 0} for i in range(2)],
    }


def main():
    checks = 0
    with tempfile.TemporaryDirectory() as work:
        def run(args, expected, marker):
            nonlocal checks
            proc = subprocess.run([SIM, *args], cwd=work, capture_output=True, check=False, timeout=20)
            text = (proc.stdout + proc.stderr).decode(errors="replace")
            if proc.returncode != expected or marker not in text:
                raise AssertionError(f"{args} returned {proc.returncode}, expected {expected} / {marker}\n{text}")
            checks += 1
            return text

        def replay(data, expected=0, marker="2/2 exact matches", strict=True):
            Path(work, "case.json").write_text(json.dumps(data), encoding="utf-8")
            args = ["--synthetic", "--replay", "case.json", "--explain", "all"]
            if strict:
                args.append("--strict")
            return run(args, expected, marker)

        base = fixture()
        text = replay(base)
        if "#1: E#1(" not in text.split("F#01")[-1]:
            raise AssertionError("explanation lost the first shooter's allocation")
        old = copy.deepcopy(base)
        old["version"] = 1
        for key in ("elev_direct", "elev_arcing"):
            old["range_params"][key] = [0] * 8
        replay(old)

        shot = copy.deepcopy(base)
        shot["version"] = 3
        shot["range_params"]["max_damage"] = 10000
        for enemy in shot["enemies"]:
            enemy.update(armor_base=1.3, stronger=1, immunity=0, type_immune=0)
        for friend in shot["friends"]:
            friend["weapons"][0].update(rounds=2, hit_flags=16, source_type=15, prone=0.5)
        replay(shot)
        for section, field, value in (("enemies", "armor_base", 0), ("enemies", "stronger", -1),
                                      ("enemies", "immunity", 65536), ("friends", "rounds", -1),
                                      ("friends", "hit_flags", 0.5), ("friends", "prone", "x")):
            data = copy.deepcopy(shot)
            obj = data[section][0]
            if section == "friends":
                obj = obj["weapons"][0]
            obj[field] = value
            replay(data, 1, "Invalid snapshot")
        volley = copy.deepcopy(shot)
        volley["version"] = 4
        for enemy in volley["enemies"]:
            enemy["aircraft"] = 0
        for friend in volley["friends"]:
            friend["weapons"][0].update(burst_index=1, cluster=0, keep=0, child_aa=0,
                                         profile_fallback=0, health_factor=0)
        replay(volley)
        for key, value in (("burst_index", -1), ("cluster", 0.5), ("keep", 1.1), ("child_aa", 3),
                           ("profile_fallback", None), ("health_factor", -1)):
            data = copy.deepcopy(volley)
            data["friends"][0]["weapons"][0][key] = value
            replay(data, 1, "Invalid snapshot")
        effects = copy.deepcopy(volley)
        effects["version"] = 5
        for enemy in effects["enemies"]:
            enemy.update(current_hp=enemy["hp"], strength=450, damage_kind=3,
                         blast_height=0, air=0, house=1)
        for friend in effects["friends"]:
            friend["weapons"][0].update(retarget_self=1, source_house=0, allies_mask=0,
                                        aff_owner=-1, aff_enemy=1, air_threshold=0, relative=0,
                                        rel_b=0, rel_a=0, rel_i=-50, rel_v=0, rel_t=0)
        replay(effects)
        exact = copy.deepcopy(effects)
        exact["version"] = 6
        exact["friends"][0]["weapons"][0]["health_factor"] = 1.25
        replay(exact)
        for field, value in (("aff_owner", 2), ("rel_i", 0.5), ("source_house", 32)):
            data = copy.deepcopy(effects)
            data["friends"][0]["weapons"][0][field] = value
            replay(data, 1, "Invalid snapshot")
        for field, value in (("damage_kind", 5), ("blast_height", None), ("current_hp", -1)):
            data = copy.deepcopy(effects)
            data["enemies"][0][field] = value
            replay(data, 1, "Invalid snapshot")
        del volley["enemies"][0]["aircraft"]
        replay(volley, 1, "Invalid snapshot")
        # With an immune first target, neither shooter may reserve HP on it.
        shot["enemies"][0]["immunity"] = 32
        shot["decisions"][0]["ei"] = shot["probes"][0]["ei"] = 1
        replay(shot)

        for bad in (2, -2, 65535, 65536, 0.5, "0", None):
            data = copy.deepcopy(base)
            data["friends"][0]["cur_e"] = bad
            replay(data, 1, "Invalid snapshot: cur_e", strict=False)
        for section, field, bad in [
            ("friends", "los1", 2), ("friends", "ally_idx", 0), ("enemies", "master", 2),
            ("enemies", "carrier", 65535), ("probes", "fi", 2), ("probes", "ei", 2),
            ("decisions", "wi", 1), ("decisions", "fi", 1),
        ]:
            data = copy.deepcopy(base)
            data[section][0][field] = bad
            replay(data, 1, "Invalid snapshot")
        replay(dict(base, truncated=1), 1, "Invalid snapshot")
        replay(dict(base, range_params=old["range_params"]), 1, "elevation table length")
        replay(dict(base, probes=[]), 1, "Strict replay failed")

        changed = copy.deepcopy(base)
        changed["decisions"][1]["ei"] = 0
        replay(changed, 0, "Diffs=1", strict=False)
        replay(changed, 1, "Strict replay failed")
        run(["--arena-only", "--synthetic", "--scenario", "does-not-exist"], 1, "No matching scenarios")
        run(["--tests-only", "--rules", "missing.ini"], 1, "Cannot load required rules")
        run(["--replay"], 2, "missing argument")
    print(f"[PASS] {checks} simulator CLI checks")


if __name__ == "__main__":
    main()
