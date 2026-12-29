"""Verify pinned PE32 code ranges, constants and Ares hook destinations locally."""

import argparse
import csv
import hashlib
import json
import math
import re
import struct
from pathlib import Path

import capstone
import pefile
from bench_formulas import ENGINE
from bench.bench_sim import ROOT, digest

EVIDENCE = ROOT / "docs/evidence"
INDEX = EVIDENCE / "index.json"
AREAS = ("engine-damage", "ares-splits", "temporal", "cadence")


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def verify(root, show=None):
    for name, sha in ENGINE.items():
        require(digest(root / name) == sha, f"Unrecognized game file: {name}")
    game = pefile.PE(str(root / "gamemd.exe"), fast_load=True)
    ares = pefile.PE(str(root / "Ares.dll"))
    modules = {"gamemd.exe": game, "Ares.dll": ares}
    bases = {m: p.OPTIONAL_HEADER.ImageBase for m, p in modules.items()}
    exports = {
        e.name.decode(): e.address + bases["Ares.dll"]
        for e in ares.DIRECTORY_ENTRY_EXPORT.symbols
        if e.name
    }
    hooks = []
    for line in (root / "Ares.dll.inj").read_text(encoding="latin1").splitlines():
        match = re.match(r"^\s*([\dA-Fa-f]+)\s*=\s*(\w+)\s*,\s*([\dA-Fa-f]+)", line)
        if match:
            va, name, size = match.groups()
            hooks.append((int(va, 16), name, int(size, 16), exports.get(name)))
    constants = {}
    table = game.get_data(0x4650BC, 0x10000)
    for j, observed in enumerate(struct.unpack("<16384I", table)):
        mantissa = math.isqrt((8192 + j % 8192) << (33 + (j >> 13))) - (1 << 23)
        require(observed == mantissa, f"Distance table mismatch at {j}")
    constants["gamemd.exe+0x4650BC"] = hashlib.sha256(table).hexdigest()
    for module, rva, fmt, value in [
        ("gamemd.exe", 0x422D80, "H", 0x0E7F),
        ("gamemd.exe", 0x3E48D4, "I", 0x468670),
        ("Ares.dll", 0x95188, "d", 0.0),
        ("Ares.dll", 0x97DB0, "d", 1280.0),
        ("Ares.dll", 0x954C8, "d", 2**-31),
        ("Ares.dll", 0x95EC0, "d", 0.5),
        ("Ares.dll", 0x9E578, "d", 0.01),
        ("Ares.dll", 0x97AE8, "d", 1.5),
        ("Ares.dll", 0x97DA8, "d", 0.99),
    ]:
        (actual,) = struct.unpack(
            "<" + fmt, modules[module].get_data(rva, struct.calcsize("<" + fmt))
        )
        require(actual == value, f"{module} RVA {rva:X}: {actual} != {value}")
        constants[f"{module}+0x{rva:X}"] = actual
    decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    records, selected, claims = {}, {}, {}
    for area in AREAS:
        path = EVIDENCE / (area + ".csv")
        with path.open(encoding="utf-8-sig", newline="") as stream:
            rows = list(csv.DictReader(stream))
        require(rows, path)
        claims[area] = hashlib.sha256(
            json.dumps(rows, sort_keys=True).encode()
        ).hexdigest()
        for row in rows:
            code, name = row["id"], row["module"]
            require(
                code and code not in records and row["claim"] and None not in row, row
            )
            start, end = (int(row[key], 16) for key in ("start_va", "end_va"))
            rva = start - bases[name]
            section = modules[name].get_section_by_rva(rva)
            require(
                section
                and section.IMAGE_SCN_MEM_EXECUTE
                and section.contains_rva(end - bases[name] - 1)
                and 0 < end - start <= 1024,
                code,
            )
            data = modules[name].get_data(rva, end - start)
            instructions = list(decoder.disasm_lite(data, start))
            require(
                instructions and sum(i[1] for i in instructions) == end - start,
                f"{code}: truncated or undecodable range",
            )
            records[code] = [
                name,
                f"0x{rva:X}",
                len(data),
                len(instructions),
                hashlib.sha256(data).hexdigest(),
            ]
            if code == show:
                print(area, code, name, row["claim"])
                for va, _, mnemonic, op in instructions:
                    print(f"{va:08X}  {mnemonic:8} {op}")
            for site, export, size, dest in hooks:
                if (name == "gamemd.exe" and start <= site < end) or (
                    name == "Ares.dll" and dest and start <= dest < end
                ):
                    require(dest, export)
                    selected[f"0x{site:X}"] = [export, size, f"0x{dest:X}"]
    require(not show or show in records, f"Unknown evidence ID {show}")
    return {
        "sha256": ENGINE,
        "preferred_bases": bases,
        "constants_by_rva": constants,
        "claims_sha256": claims,
        "hooks": selected,
        "columns": ["module", "rva", "bytes", "instructions", "sha256"],
        "ranges": records,
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path, help="Game directory (read only)")
    parser.add_argument("--show", help="Disassemble one evidence ID locally")
    parser.add_argument(
        "--write-index",
        type=Path,
        help="Write a new index instead of checking the existing one",
    )
    args = parser.parse_args()
    index = verify(args.root, args.show)
    if args.write_index:
        with args.write_index.open("x", encoding="utf-8", newline="\n") as stream:
            json.dump(index, stream, indent=2)
            stream.write("\n")
    else:
        require(
            index == json.loads(INDEX.read_bytes()),
            "Evidence differs from the reviewed index",
        )
    print(len(index["ranges"]), "ranges,", len(index["hooks"]), "hook sites")
