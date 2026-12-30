#!/usr/bin/env python3
"""
Four-way Hook & Patch collision verifier for MO 3.3.6 (YR 1.001 + Ares 3.0 + cncnet5/mo).

Checks candidate hook ranges (or a compiled SmartFireControl.dll's .syhks00 section) against:
  1. Ares.dll       (.syhks00 section — authoritative active hooks)
  2. Ares.dll.inj   (text superset — redundancy check)
  3. cncnet5.dll    (.patch & .syhks00 sections)
  4. cncnet5mo.dll  (.patch & .syhks00 sections)

Also inspects gamemd.exe raw bytes at each hook address to flag relative CALL/JMP/Jcc opcodes
that are unsafe under MO's native Syringe 0.7.3.0 mo (which lacks Zydis instruction fixup).
"""

from __future__ import annotations

import argparse
import dataclasses
import re
import struct
import sys
from pathlib import Path
from typing import Iterable


DEFAULT_GAME_DIR = Path(r"d:\心灵终结")

# L4 skips the SetDestination block and returns via the original success epilogue.
# Verify the entire path, including bytes beyond the six relocated by Syringe.
REVERT_DESTINATION = 0x004D8F8C
REVERT_PATH = bytes.fromhex("8B 8E A8 05 00 00 8B 06 6A 01 51 8B CE FF 90 80 04 00 00 B0 01 5E C3")

# Pre-verified candidate hooks from docs/02-mo-mechanics-and-hooks.md
DEFAULT_CANDIDATES: list[tuple[int, int, str]] = [
    (0x0055DE3A, 0x6, "HookA_MainLoop_PreQueueAI"),
    (0x00533066, 0x6, "HookB_CommandClass_Register"),
    (0x006FFBE0, 0x6, "HookC1_Techno_ClickedMission"),
    (0x006FFE00, 0x6, "HookC2_Techno_ClickedEvent"),
    (0x00683E7F, 0x7, "HookL1_Scenario_Start"),
    (0x00685651, 0x6, "HookL2_Scenario_ClearClasses"),
    (0x00689669, 0x6, "HookL3_Scenario_Load"),
    (REVERT_DESTINATION, 0x6, "HookL4_Foot_RevertDestination"),
    (0x004F4583, 0x6, "HookD_GScreen_DrawText"),
    (0x004C6CB0, 0x6, "HookE_EventClass_Execute"),
]


@dataclasses.dataclass(frozen=True)
class Section:
    name: str
    va: int
    vsize: int
    raw_ptr: int
    raw_size: int


@dataclasses.dataclass(frozen=True)
class HookRange:
    source: str
    addr: int
    size: int
    name: str

    @property
    def end(self) -> int:
        # Syringe always patches at least 5 bytes (E9 rel32) at hookAddr
        effective = max(self.size, 5) if self.source.endswith((".syhks00", ".inj")) else max(self.size, 1)
        return self.addr + effective


class PE32:
    def __init__(self, path: Path) -> None:
        self.path = path
        self.data = path.read_bytes()
        if self.data[:2] != b"MZ":
            raise ValueError(f"{path}: not a valid MZ executable")
        pe_off = struct.unpack_from("<I", self.data, 0x3C)[0]
        if self.data[pe_off : pe_off + 4] != b"PE\0\0":
            raise ValueError(f"{path}: missing PE signature")
        (
            self.machine,
            num_sections,
            self.timestamp,
            _,
            _,
            opt_size,
            _,
        ) = struct.unpack_from("<HHIIIHH", self.data, pe_off + 4)
        opt_off = pe_off + 24
        magic = struct.unpack_from("<H", self.data, opt_off)[0]
        if magic != 0x10B:
            raise ValueError(f"{path}: not PE32 (magic=0x{magic:X})")
        self.image_base = struct.unpack_from("<I", self.data, opt_off + 28)[0]
        self.export_rva, self.export_size = struct.unpack_from("<II", self.data, opt_off + 96)

        sec_off = opt_off + opt_size
        self.sections: list[Section] = []
        for i in range(num_sections):
            off = sec_off + i * 40
            raw_name = self.data[off : off + 8].split(b"\0", 1)[0].decode("latin-1")
            vsize, va, raw_size, raw_ptr = struct.unpack_from("<IIII", self.data, off + 8)
            self.sections.append(Section(raw_name, va, vsize, raw_ptr, raw_size))

    def get_section(self, name: str) -> Section | None:
        for s in self.sections:
            if s.name == name:
                return s
        return None

    def rva_to_offset(self, rva: int) -> int | None:
        for s in self.sections:
            span = max(s.vsize, s.raw_size)
            if s.va <= rva < s.va + span:
                delta = rva - s.va
                if delta < s.raw_size:
                    return s.raw_ptr + delta
        return None

    def va_to_offset(self, va: int) -> int | None:
        if va < self.image_base:
            return None
        return self.rva_to_offset(va - self.image_base)

    def read_bytes_va(self, va: int, size: int) -> bytes | None:
        off = self.va_to_offset(va)
        if off is None or off + size > len(self.data):
            return None
        return self.data[off : off + size]

    def read_cstr_va(self, va: int, max_len: int = 256) -> str:
        off = self.va_to_offset(va)
        if off is None:
            return f"<va:0x{va:08X}>"
        end = self.data.find(b"\0", off, min(len(self.data), off + max_len))
        if end == -1:
            end = min(len(self.data), off + max_len)
        return self.data[off:end].decode("latin-1", errors="replace")

    def exports(self) -> list[str]:
        if self.export_rva == 0:
            return []
        off = self.rva_to_offset(self.export_rva)
        if off is None:
            return []
        _, _, _, _, _, _, num_names, _, _, names_rva, _ = struct.unpack_from("<IIIIHHIIIII", self.data, off)
        names_off = self.rva_to_offset(names_rva)
        if names_off is None:
            return []
        result: list[str] = []
        for i in range(num_names):
            str_rva = struct.unpack_from("<I", self.data, names_off + i * 4)[0]
            str_off = self.rva_to_offset(str_rva)
            if str_off is not None:
                end = self.data.find(b"\0", str_off, min(len(self.data), str_off + 256))
                result.append(self.data[str_off:end].decode("latin-1", errors="replace"))
        return result


def parse_syhks00(pe: PE32, label: str) -> list[HookRange]:
    sec = pe.get_section(".syhks00")
    if sec is None:
        return []
    hooks: list[HookRange] = []
    # Syringe hookdecl is 16-byte aligned: { uint32 addr, uint32 size, uint32 name_va, uint32 pad }
    limit = min(sec.raw_size, sec.vsize if sec.vsize > 0 else sec.raw_size)
    pos = 0
    while pos + 12 <= limit:
        addr, size, name_va = struct.unpack_from("<III", pe.data, sec.raw_ptr + pos)
        if addr != 0 and name_va != 0:
            name = pe.read_cstr_va(name_va)
            hooks.append(HookRange(f"{label}.syhks00", addr, size, name))
            pos += 16
        else:
            # Skip zero padding (4 or 16 bytes)
            pos += 4
    return hooks


def parse_patch_section(pe: PE32, label: str) -> list[HookRange]:
    sec = pe.get_section(".patch")
    if sec is None:
        return []
    patches: list[HookRange] = []
    # CnCNet/PETool inline .patch format: repeated { uint32 addr; uint32 size; uint8 data[size]; }, terminated by addr==0.
    limit = min(sec.raw_size, sec.vsize if sec.vsize > 0 else sec.raw_size)
    pos = 0
    while pos + 8 <= limit:
        offset, size = struct.unpack_from("<II", pe.data, sec.raw_ptr + pos)
        if offset == 0 and size == 0:
            break
        if offset == 0 or pos + 8 + size > limit:
            break
        if size > 0:
            patches.append(HookRange(f"{label}.patch", offset, size, f"patch@0x{offset:08X}({size}B)"))
        pos += 8 + size
    return patches


def parse_inj_file(path: Path) -> list[HookRange]:
    hooks: list[HookRange] = []
    line_re = re.compile(r"^\s*([0-9A-Fa-f]+)\s*=\s*([^,\s;]+)\s*,\s*([0-9A-Fa-f]+)")
    for raw in path.read_text(encoding="latin-1").splitlines():
        clean = raw.split(";", 1)[0].strip()
        if not clean:
            continue
        m = line_re.match(clean)
        if m:
            addr = int(m.group(1), 16)
            name = m.group(2)
            size = int(m.group(3), 16)
            hooks.append(HookRange(path.name, addr, size, name))
    return hooks


def check_relative_branch_risk(raw_bytes: bytes) -> list[str]:
    """Quick opcode-level guard for x86 relative branch/call opcodes inside hook prologue."""
    warnings: list[str] = []
    if not raw_bytes:
        return ["unable to read target bytes from gamemd.exe"]
    b0 = raw_bytes[0]
    if b0 == 0xE8:
        warnings.append("starts with E8 (near relative CALL) — UNSAFE on Syringe 0.7.3.0 mo")
    elif b0 == 0xE9:
        warnings.append("starts with E9 (near relative JMP) — UNSAFE on Syringe 0.7.3.0 mo")
    elif b0 == 0xEB:
        warnings.append("starts with EB (short relative JMP) — UNSAFE on Syringe 0.7.3.0 mo")
    elif 0x70 <= b0 <= 0x7F:
        warnings.append(f"starts with {b0:02X} (short Jcc) — UNSAFE on Syringe 0.7.3.0 mo")
    elif b0 == 0x0F and len(raw_bytes) >= 2 and 0x80 <= raw_bytes[1] <= 0x8F:
        warnings.append(f"starts with 0F {raw_bytes[1]:02X} (near Jcc) — UNSAFE on Syringe 0.7.3.0 mo")
    elif 0xE0 <= b0 <= 0xE3:
        warnings.append(f"starts with {b0:02X} (LOOP/JECXZ) — UNSAFE on Syringe 0.7.3.0 mo")
    return warnings


def ranges_overlap(a_start: int, a_end: int, b_start: int, b_end: int) -> bool:
    return a_start < b_end and b_start < a_end


def load_occupied_ranges(game_dir: Path) -> list[HookRange]:
    occupied: list[HookRange] = []

    ares_dll = game_dir / "Ares.dll"
    if ares_dll.exists():
        pe = PE32(ares_dll)
        hooks = parse_syhks00(pe, "Ares.dll")
        print(f"[INFO] Ares.dll       : Timestamp=0x{pe.timestamp:08X}, .syhks00={len(hooks)} hooks")
        occupied.extend(hooks)
    else:
        print(f"[WARN] Missing {ares_dll}")

    ares_inj = game_dir / "Ares.dll.inj"
    if ares_inj.exists():
        hooks = parse_inj_file(ares_inj)
        print(f"[INFO] Ares.dll.inj   : {len(hooks)} entries (superset)")
        occupied.extend(hooks)
    else:
        print(f"[WARN] Missing {ares_inj}")

    for dll_name in ("cncnet5.dll", "cncnet5mo.dll"):
        dll_path = game_dir / dll_name
        if dll_path.exists():
            pe = PE32(dll_path)
            s_hooks = parse_syhks00(pe, dll_name)
            p_hooks = parse_patch_section(pe, dll_name)
            print(f"[INFO] {dll_name:14s} : Timestamp=0x{pe.timestamp:08X}, .syhks00={len(s_hooks)}, .patch={len(p_hooks)}")
            occupied.extend(s_hooks)
            occupied.extend(p_hooks)
        else:
            print(f"[WARN] Missing {dll_path}")

    return occupied


def verify_candidates(
    candidates: Iterable[tuple[int, int, str]],
    occupied: list[HookRange],
    gamemd: PE32 | None,
) -> bool:
    all_ok = True
    cand_list = list(candidates)
    print(f"\n[CHECK] Verifying {len(cand_list)} hook(s) against {len(occupied)} occupied ranges:")

    # Self-overlap check
    for i in range(len(cand_list)):
        a_addr, a_sz, a_name = cand_list[i]
        a_end = a_addr + max(a_sz, 5)
        for j in range(i + 1, len(cand_list)):
            b_addr, b_sz, b_name = cand_list[j]
            b_end = b_addr + max(b_sz, 5)
            if ranges_overlap(a_addr, a_end, b_addr, b_end):
                print(f"  [FAIL] Self-overlap: {a_name} [0x{a_addr:08X}, 0x{a_end:08X}) vs {b_name} [0x{b_addr:08X}, 0x{b_end:08X})")
                all_ok = False

    for addr, size, name in cand_list:
        eff_end = addr + max(size, 5)
        raw_bytes = gamemd.read_bytes_va(addr, size) if gamemd else None
        branch_warns = check_relative_branch_risk(raw_bytes) if raw_bytes is not None else []
        if addr == REVERT_DESTINATION:
            eff_end = max(eff_end, addr + len(REVERT_PATH))
            if not gamemd or gamemd.read_bytes_va(addr, len(REVERT_PATH)) != REVERT_PATH:
                branch_warns.append("Cannot verify FootClass::Mission_Revert and its success epilogue")
        hits = [h for h in occupied if ranges_overlap(addr, eff_end, h.addr, h.end)]
        hex_str = " ".join(f"{b:02X}" for b in raw_bytes) if raw_bytes else "<no gamemd>"

        if hits or size < 5 or branch_warns:
            all_ok = False
            print(f"  [FAIL] 0x{addr:08X} (sz=0x{size:X}) {name:32s} | bytes=[{hex_str}]")
            if size < 5:
                print(f"         -> hookSize < 5 (Syringe needs at least 5 bytes for E9 JMP)")
            for h in hits:
                print(f"         -> COLLISION with {h.source}: 0x{h.addr:08X}..0x{h.end:08X} ({h.name})")
            for w in branch_warns:
                print(f"         -> {w}")
        else:
            print(f"  [PASS] 0x{addr:08X} (sz=0x{size:X}) {name:32s} | bytes=[{hex_str}]")

    return all_ok


def main() -> int:
    parser = argparse.ArgumentParser(description="Four-way MO 3.3.6 Hook collision & Syringe safety verifier")
    parser.add_argument("--game-dir", type=Path, default=DEFAULT_GAME_DIR, help="Path to MO 3.3.6 directory")
    parser.add_argument("--verify-dll", type=Path, default=None, help="Verify a compiled SmartFireControl.dll")
    parser.add_argument(
        "--check",
        nargs="*",
        default=None,
        help="Explicit candidate hooks in ADDR:SIZE[:NAME] hex format (e.g. 0x55DE3A:6:MainLoop)",
    )
    args = parser.parse_args()

    occupied = load_occupied_ranges(args.game_dir)
    gamemd_path = args.game_dir / "gamemd.exe"
    gamemd = PE32(gamemd_path) if gamemd_path.exists() else None
    if gamemd:
        print(f"[INFO] gamemd.exe     : Size=0x{len(gamemd.data):X}, Timestamp=0x{gamemd.timestamp:08X}")

    candidates: list[tuple[int, int, str]] = []
    dll_ok = True

    if args.verify_dll is not None:
        print(f"\n[DLL] Inspecting {args.verify_dll}")
        dll_pe = PE32(args.verify_dll)
        if dll_pe.machine != 0x14C:
            print(f"  [FAIL] Expected x86 machine (0x14C), got 0x{dll_pe.machine:X}")
            dll_ok = False
        else:
            print(f"  [PASS] PE32 x86 (0x14C), Timestamp=0x{dll_pe.timestamp:08X}")

        exp = set(dll_pe.exports())
        if "SyringeHandshake" not in exp:
            print("  [FAIL] Missing export 'SyringeHandshake'")
            dll_ok = False
        else:
            print(f"  [PASS] Export 'SyringeHandshake' present (total exports: {len(exp)})")

        dll_hooks = parse_syhks00(dll_pe, args.verify_dll.name)
        if not dll_hooks:
            print("  [FAIL] .syhks00 section missing or contains 0 hooks (check /OPT:REF / _YR_LINKER_FORCE_INCLUDE)")
            dll_ok = False
        else:
            print(f"  [PASS] .syhks00 section contains {len(dll_hooks)} hook(s)")
            for h in dll_hooks:
                if h.name not in exp:
                    print(f"  [FAIL] Hook target '{h.name}' @ 0x{h.addr:08X} is NOT exported!")
                    dll_ok = False
                candidates.append((h.addr, h.size, h.name))
    elif args.check:
        for item in args.check:
            parts = item.split(":")
            addr = int(parts[0], 16)
            size = int(parts[1], 16) if len(parts) >= 2 else 5
            name = parts[2] if len(parts) >= 3 else f"Hook_{addr:08X}"
            candidates.append((addr, size, name))
    else:
        candidates = list(DEFAULT_CANDIDATES)

    hooks_ok = verify_candidates(candidates, occupied, gamemd)
    ok = dll_ok and hooks_ok
    print("\n[RESULT]", "ALL CHECKS PASSED" if ok else "VERIFICATION FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
