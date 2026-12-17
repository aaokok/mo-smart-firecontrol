"""Rebuild the fixed historical Auto DLLs and V2.1 ablations (MSVC x86)."""
import argparse
from io import BytesIO
from pathlib import Path
import shutil
import subprocess
import sys
from zipfile import ZipFile

from check_ares_hooks import PE32, parse_syhks00

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build/x86-release-bench"
CURRENT = "4b7ab8d60dbc3d22172936c4fed560c4f042b659"
HISTORY = {
    "auto": "b46ed04a34abaf16a55d59ac7ba9dfa3e33164d2",
    "carrier": "6efc59acf312b2d8fcfd53bbc723c1b16f7364cf",
    "routing": "857c1e0bc55a975f80de528af14321ac94dd4b33",
    "airburst": "58d3a2fda687e3435eae787d1aba681f36a243c9",
    "v20": "2851a74502563f56a501aa04851270245ec2fe40",
}
# Each range is [start, stop). Restore just that block from the pre-tuning source.
REVERT = {
    "top3": ("solver_context.h", "constexpr int     kFallbackTopK", "constexpr int     kMaxLosChecks"),
    "safety": ("solver_context.h", "constexpr double  kSafetyTier1 ", "constexpr double  kSafetyTier2 "),
    "master": ("solver_pipeline.h", "        if (e.Tier == 0) {\n", "        } else {\n            if (e.EstRawHp"),
    "order": ("solver_pipeline.h", "        if (pa != pb)", "        if (fa.PeakShotDmg"),
    "finish": ("target_scoring.cpp", "            const double effRatio = allocHp / shotDmg;",
               "    } else {\n        const double realHp = (e.RealRawHp"),
}

# Names refer to settings in effect. On the V2.0 background only the
# named V2.1 features are enabled. Other variants are named by removal.
OLD_BACKGROUND = ("top3", "safety", "master")
COMBOS = {
    "order_finish": ("order", "finish"),
    "v20_both": OLD_BACKGROUND,
    "v20_order": (*OLD_BACKGROUND, "finish"),
    "v20_finish": (*OLD_BACKGROUND, "order"),
}


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT)


def block(text, start, stop):
    if text.count(start) != 1:
        raise ValueError(f"ambiguous source marker {start!r}")
    a = text.index(start)
    return text[a:text.index(stop, a)]


def extract(name, src):
    archive = git("archive", "--format=zip", HISTORY.get(name, CURRENT),
                  "CMakeLists.txt", "src", "third_party/YRpp", "sim")
    with ZipFile(BytesIO(archive)) as z:
        z.extractall(src)
    for change in COMBOS.get(name, (name,) if name in REVERT else ()):
        filename, start, stop = REVERT[change]
        rel = "src/solver/" + filename
        old = git("show", HISTORY["v20"] + ":" + rel).decode("utf-8").replace("\r\n", "\n")
        path = src / rel
        new = path.read_text(encoding="utf-8")
        before, after = block(new, start, stop), block(old, start, stop)
        if before == after:
            raise ValueError(f"{name}: {change} would not change the solver")
        path.write_text(new.replace(before, after), encoding="utf-8", newline="\n")


def instrument(src):
    """Log only successful live retargets in a separate, diagnostic build."""
    path = src / "src/solver/solver_pipeline.h"
    text = path.read_text(encoding="utf-8")
    anchor = "                            ++outTel.Retargets;"
    if text.count(anchor) != 1:
        raise ValueError("unexpected dispatch code")
    text = text.replace("#pragma once", '#pragma once\n#include "bridge/logger.h"\n#include <TechnoTypeClass.h>')
    trace = """
                            if (recordAutoCooldown) {
                                Logger::Log("[BENCH-AIM] %d %d %u %s %d %d %.2f %d %u %s %d %.2f %.2f %.2f %.2f %d",
                                    currentFrame, oi, f.UniqueId, f.Type ? f.Type->ID : "-", f.RearmLeft,
                                    int(f.IsReadySoon), f.PeakShotDmg, int(isDirect),
                                    candE.UniqueId, candE.Type ? candE.Type->ID : "-", int(candE.Tier),
                                    candE.RealRawHp, candE.EstRawHp, candE.AllocHp, effShotDmg, ci);
                            }"""
    path.write_text(text.replace(anchor, anchor + trace), encoding="utf-8", newline="\n")


def verify(dll, sandbox):
    subprocess.run([sys.executable, ROOT / "tools/check_ares_hooks.py",
                    "--game-dir", sandbox, "--verify-dll", dll], check=True)
    return parse_syhks00(PE32(dll), dll.name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sandbox", type=Path, required=True)
    parser.add_argument("--variants", nargs="+", choices=[*HISTORY, *REVERT, *COMBOS, "v21"],
                        default=[*HISTORY, *REVERT])
    parser.add_argument("--trace-orders", action="store_true",
                        help="Create separate trace_ DLLs with successful dispatch logs")
    args = parser.parse_args()
    if "v21" in args.variants and not args.trace_orders:
        parser.error("use the standard SmartFireControl_Auto build for v21")
    bench = verify(BUILD / "SfcBenchHarness.dll", args.sandbox)
    if len(bench) != 5:
        raise ValueError("unexpected harness")
    for name in args.variants:
        output = "trace_" + name if args.trace_orders else name
        print(f"Building {output}", flush=True)
        base = ROOT / "build/bench-variants" / output
        src, out = base / "source", base / "release"
        extract(name, src)
        if args.trace_orders:
            instrument(src)
        subprocess.run(["cmake", "-S", src, "-B", out, "-G", "Ninja",
                        "-DCMAKE_BUILD_TYPE=Release", "-DSFC_BUILD_SIM=OFF"], check=True)
        subprocess.run(["cmake", "--build", out, "--target", "SmartFireControl_Auto",
                        "--parallel", "6"], check=True)
        dll = out / "SmartFireControl_Auto.dll"
        hooks = verify(dll, args.sandbox)
        if len(hooks) != 9 or any(a.addr < b.addr + b.size and b.addr < a.addr + a.size
                                  for a in hooks for b in bench):
            raise ValueError(f"unexpected or overlapping hooks in {name}")
        shutil.copy2(dll, BUILD / f"Sfc_{output}.dll")


if __name__ == "__main__":
    main()
