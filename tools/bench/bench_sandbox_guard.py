"""Register one independent game copy for the writable headless runner."""
import argparse
import json
from pathlib import Path
import stat


MARKER = ".sfc-bench-sandbox.json"
ORIGINAL = Path(r"D:\心灵终结")
EXECUTABLES = ("Syringe.exe", "gamemd.exe")
WRITABLE_FILES = (
    "spawn.ini", "spawnmap.ini", "SfcBenchHarness.dll", "dsound.dll",
    "SmartFireControl.dll", "SmartFireControl.ini", "SmartFireControl.log",
    "syringe.log", "Debug/debug.log", MARKER,
)


def check_entry(path, directory=False):
    # lstat also catches dangling links. A junction or hard link could send a
    # write outside the copy even when the sandbox root itself is independent.
    try:
        info = path.lstat()
    except FileNotFoundError:
        return
    kind = stat.S_ISDIR if directory else stat.S_ISREG
    if (not kind(info.st_mode)
            or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
            or (not directory and info.st_nlink > 1)):
        raise ValueError(f"Expected a private, unlinked sandbox entry: {path}")


def separate(root, source):
    if root.is_relative_to(source) or source.is_relative_to(root):
        raise ValueError(f"Sandbox and game installation must be separate: {root} / {source}")


def checked_root(path):
    root = path.resolve(strict=True)
    if root == root.parent or not root.is_dir():
        raise ValueError(f"Expected a dedicated game copy: {root}")
    separate(root, ORIGINAL.resolve())
    for name in EXECUTABLES:
        if not (root / name).is_file():
            raise ValueError(f"Missing sandbox executable: {root / name}")
        check_entry(root / name)
    for name in ("Debug", "bench_out"):
        check_entry(root / name, directory=True)
    for name in WRITABLE_FILES:
        check_entry(root / name)
    return root


def identity(root):
    info = root.stat()
    return {"schema": 1, "directory": str(root), "device": info.st_dev, "inode": info.st_ino}


def register_copy(path, source):
    root = checked_root(path)
    source = source.resolve(strict=True)
    separate(root, source)
    for name in EXECUTABLES:
        original = source / name
        if not original.is_file() or original.samefile(root / name):
            raise ValueError(f"Provide a distinct installed game and a full copy: {name}")
    marker = root / MARKER
    data = identity(root)
    if marker.exists():
        require_sandbox(root)
    else:
        with marker.open("x", encoding="utf-8") as stream:
            json.dump(data, stream, indent=2)
    return root


def require_sandbox(path):
    root = checked_root(path)
    marker = root / MARKER
    if not marker.is_file() or json.loads(marker.read_text(encoding="utf-8")) != identity(root):
        raise ValueError(f"Unregistered sandbox or copied marker at {root}. "
                         "Register the independent copy with tools/bench/bench_sandbox_guard.py first.")
    return root


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sandbox", type=Path, required=True, help="Dedicated writable copy")
    parser.add_argument("--source", type=Path, required=True, help="Read-only original installation")
    args = parser.parse_args()
    try:
        print("Registered sandbox:", register_copy(args.sandbox, args.source))
    except (OSError, ValueError, RuntimeError) as exc:
        parser.error(str(exc))
