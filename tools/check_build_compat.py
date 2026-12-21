"""Check the LAN fingerprint inputs in an isolated MSVC x86 configure tree."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def configure(root, *flags):
    result = subprocess.run(["cmake", "-S", root, "-B", root / "build", "-G", "Ninja",
                             "-DCMAKE_BUILD_TYPE=Release", *flags],
                            stdout=subprocess.PIPE, text=True, errors="replace", check=True)
    match = re.search(r"LAN build ID: ([0-9a-f]{8})", result.stdout)
    if not match:
        raise RuntimeError(result.stdout)
    return match[1]


def main():
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        shutil.copyfile(ROOT / "CMakeLists.txt", root / "CMakeLists.txt")
        for name in ("cmake", "src", "sim", "third_party/YRpp"):
            shutil.copytree(ROOT / name, root / name)
        baseline = configure(root)
        with (root / "cmake/Offline.cmake").open("a", encoding="ascii") as f:
            f.write("\n# Optional bench configuration\n")
        (root / "src/bench/extra.h").write_text("// diagnostic only\n", encoding="ascii")
        if configure(root, "-DSFC_BUILD_BENCH=ON", "-DSFC_BENCH_DAMAGE=ON") != baseline:
            raise AssertionError("An offline-only change affected LAN compatibility")
        header = root / "src/bridge/session_policy.h"
        data = header.read_bytes()
        header.write_bytes(data.replace(b"\r\n", b"\n") if b"\r\n" in data else data.replace(b"\n", b"\r\n"))
        if configure(root) != baseline:
            raise AssertionError("Text checkout line endings affected LAN compatibility")
        header.write_bytes(data + b"\n// production change\n")
        if configure(root) == baseline:
            raise AssertionError("A production header change was ignored")
        print(f"[PASS] LAN build ID {baseline}: offline isolation, LF/CRLF, production sensitivity")


if __name__ == "__main__":
    main()
