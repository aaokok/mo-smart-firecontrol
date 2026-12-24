#!/usr/bin/env python3
"""
Isolated Windows Job Object Headless Benchmark Runner for Mental Omega 3.3.6.

Runs Syringe.exe ("gamemd.exe" -SPAWN ...) strictly inside an isolated standalone
sandbox directory (default: D:\\MO336_HeadlessSandbox), never touching d:\\心灵终结.

Safety guarantees:
  - L1/L2: In-DLL hard frame cap & no-contact/stalemate early exit (SfcBenchHarness.dll)
  - L3:    Heartbeat watchdog + Win32 modal popup detector
  - L4:    Windows Job Object (JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE) kills the entire
           Syringe.exe -> gamemd.exe process tree on timeout or runner exit.
"""

from __future__ import annotations

import argparse
import ctypes
from contextlib import contextmanager
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import sys
import time
import uuid

TOOLS_DIR = Path(__file__).resolve().parents[1]
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from bench.bench_sandbox_guard import WRITABLE_FILES, require_sandbox


REPO_ROOT = TOOLS_DIR.parent
DEFAULT_SANDBOX = Path(r"D:\MO336_HeadlessSandbox")
DEFAULT_BUILD_DIR = REPO_ROOT / "build" / "x86-release-bench"
DEFAULT_SFC_DLL = DEFAULT_BUILD_DIR / "SmartFireControl_Auto.dll"
TEST_MAP_SHA256 = "ad4a07f37815eaad7a0282ba0bdf98039802b10c0ddb90615f19da8028a2fc1b"

# Contact has the same two 334-unit waves as test.map. Git checkouts can use CRLF or LF.
CONTACT_MAP_HASHES = {
    "6f91c7c88ff09a120da945b13c470702207b8291da106d254a33a2d7e463648b",
    "a00469a0a6b39e8ffeb30fde3210c9ecefc7d9e25bc768285210462231f177eb",
}

# Win32 constants
CREATE_SUSPENDED = 0x00000004
CREATE_UNICODE_ENVIRONMENT = 0x00000400
WAIT_OBJECT_0 = 0x00000000
WAIT_TIMEOUT = 0x00000102
JOB_OBJECT_EXTENDED_LIMIT_INFORMATION = 9
JOB_OBJECT_BASIC_PROCESS_ID_LIST = 3
JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE = 0x00002000
STILL_ACTIVE = 259


class STARTUPINFOW(ctypes.Structure):
    _fields_ = [
        ("cb", wintypes.DWORD),
        ("lpReserved", wintypes.LPWSTR),
        ("lpDesktop", wintypes.LPWSTR),
        ("lpTitle", wintypes.LPWSTR),
        ("dwX", wintypes.DWORD),
        ("dwY", wintypes.DWORD),
        ("dwXSize", wintypes.DWORD),
        ("dwYSize", wintypes.DWORD),
        ("dwXCountChars", wintypes.DWORD),
        ("dwYCountChars", wintypes.DWORD),
        ("dwFillAttribute", wintypes.DWORD),
        ("dwFlags", wintypes.DWORD),
        ("wShowWindow", wintypes.WORD),
        ("cbReserved2", wintypes.WORD),
        ("lpReserved2", ctypes.c_void_p),
        ("hStdInput", wintypes.HANDLE),
        ("hStdOutput", wintypes.HANDLE),
        ("hStdError", wintypes.HANDLE),
    ]


class PROCESS_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("hProcess", wintypes.HANDLE),
        ("hThread", wintypes.HANDLE),
        ("dwProcessId", wintypes.DWORD),
        ("dwThreadId", wintypes.DWORD),
    ]


class IO_COUNTERS(ctypes.Structure):
    _fields_ = [
        ("ReadOperationCount", ctypes.c_uint64),
        ("WriteOperationCount", ctypes.c_uint64),
        ("OtherOperationCount", ctypes.c_uint64),
        ("ReadTransferCount", ctypes.c_uint64),
        ("WriteTransferCount", ctypes.c_uint64),
        ("OtherTransferCount", ctypes.c_uint64),
    ]


class JOBOBJECT_BASIC_LIMIT_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("PerProcessUserTimeLimit", ctypes.c_int64),
        ("PerJobUserTimeLimit", ctypes.c_int64),
        ("LimitFlags", wintypes.DWORD),
        ("MinimumWorkingSetSize", ctypes.c_size_t),
        ("MaximumWorkingSetSize", ctypes.c_size_t),
        ("ActiveProcessLimit", wintypes.DWORD),
        ("Affinity", ctypes.c_size_t),
        ("PriorityClass", wintypes.DWORD),
        ("SchedulingClass", wintypes.DWORD),
    ]


class JOBOBJECT_EXTENDED_LIMIT_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("BasicLimitInformation", JOBOBJECT_BASIC_LIMIT_INFORMATION),
        ("IoInfo", IO_COUNTERS),
        ("ProcessMemoryLimit", ctypes.c_size_t),
        ("JobMemoryLimit", ctypes.c_size_t),
        ("PeakProcessMemoryUsed", ctypes.c_size_t),
        ("PeakJobMemoryUsed", ctypes.c_size_t),
    ]


class JOBOBJECT_BASIC_PROCESS_ID_LIST(ctypes.Structure):
    _fields_ = [
        ("NumberOfAssignedProcesses", wintypes.DWORD),
        ("NumberOfProcessIdsInList", wintypes.DWORD),
        ("ProcessIdList", ctypes.c_size_t * 64),
    ]


class STARTUPINFO(ctypes.Structure):
    _fields_ = STARTUPINFOW._fields_


kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
user32 = ctypes.WinDLL("user32", use_last_error=True)

kernel32.CreateJobObjectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
kernel32.CreateJobObjectW.restype = wintypes.HANDLE
kernel32.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
kernel32.SetInformationJobObject.restype = wintypes.BOOL
kernel32.QueryInformationJobObject.argtypes = [
    wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD)
]
kernel32.QueryInformationJobObject.restype = wintypes.BOOL
kernel32.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
kernel32.AssignProcessToJobObject.restype = wintypes.BOOL
kernel32.CreateProcessW.argtypes = [
    wintypes.LPCWSTR, wintypes.LPWSTR, ctypes.c_void_p, ctypes.c_void_p,
    wintypes.BOOL, wintypes.DWORD, ctypes.c_void_p, wintypes.LPCWSTR,
    ctypes.POINTER(STARTUPINFOW), ctypes.POINTER(PROCESS_INFORMATION),
]
kernel32.CreateProcessW.restype = wintypes.BOOL
kernel32.ResumeThread.argtypes = [wintypes.HANDLE]
kernel32.ResumeThread.restype = wintypes.DWORD
kernel32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
kernel32.WaitForSingleObject.restype = wintypes.DWORD
kernel32.GetExitCodeProcess.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
kernel32.GetExitCodeProcess.restype = wintypes.BOOL
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
kernel32.CloseHandle.restype = wintypes.BOOL


user32.CreateDesktopW.argtypes = [
    wintypes.LPCWSTR, ctypes.c_void_p, ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p
]
user32.CreateDesktopW.restype = wintypes.HANDLE
user32.CloseDesktop.argtypes = [wintypes.HANDLE]
user32.CloseDesktop.restype = wintypes.BOOL
WNDENUMPROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
user32.EnumDesktopWindows.argtypes = [wintypes.HANDLE, WNDENUMPROC, wintypes.LPARAM]
user32.EnumDesktopWindows.restype = wintypes.BOOL


@contextmanager
def game_desktop(headless: bool):
    # Keep the legacy DirectDraw window, splash and mouse capture off the user's desktop.
    # Do not switch desktops or change global display settings.
    if not headless:
        yield None, None
        return
    name = "SfcBench_" + uuid.uuid4().hex
    handle = user32.CreateDesktopW(name, None, None, 0, 0x01FF, None)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        yield name, handle
    finally:
        user32.CloseDesktop(handle)


def get_job_pids(h_job: int) -> list[int]:
    pid_list = JOBOBJECT_BASIC_PROCESS_ID_LIST()
    ret_len = wintypes.DWORD(0)
    ok = kernel32.QueryInformationJobObject(
        h_job, JOB_OBJECT_BASIC_PROCESS_ID_LIST,
        ctypes.byref(pid_list), ctypes.sizeof(pid_list), ctypes.byref(ret_len)
    )
    if not ok:
        return []
    return [int(pid_list.ProcessIdList[i]) for i in range(pid_list.NumberOfProcessIdsInList)]


def describe_windows_for_pids(pids: set[int], desktop: int | None = None) -> list[str]:
    found: list[str] = []

    def cb(hwnd, _lparam):
        if not user32.IsWindowVisible(hwnd):
            return True
        pid = wintypes.DWORD(0)
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value in pids:
            tbuf = ctypes.create_unicode_buffer(256)
            cbuf = ctypes.create_unicode_buffer(256)
            user32.GetWindowTextW(hwnd, tbuf, 256)
            user32.GetClassNameW(hwnd, cbuf, 256)
            found.append(f"pid={pid.value} class={cbuf.value!r} title={tbuf.value!r}")
        return True

    user32.EnumDesktopWindows(desktop, WNDENUMPROC(cb), 0)
    return found


def write_spawn_ini(sandbox: Path, map_name: str, seed: int, game_speed: int = 0,
                    swap_spawns: bool = False) -> None:
    src_map = sandbox / map_name
    if not src_map.exists():
        raise FileNotFoundError(f"Map not found in sandbox: {src_map}")
    shutil.copy2(src_map, sandbox / "spawnmap.ini")

    # Local skirmish uses GameMode 5. IsSinglePlayer=yes selects the campaign path.
    # [OtherN] is for remote humans. Slot B is a local AI, with its own start location.
    spawn_ini = (
        "[Settings]\n"
        "Name=BENCH_P1\n"
        "Scenario=spawnmap.ini\n"
        "UIGameMode=Standard\n"
        f"UIMapName={src_map.name}\n"
        "PlayerCount=2\n"
        "Side=0\n"
        "IsSpectator=False\n"
        "IsSinglePlayer=no\n"
        "Color=4\n"
        "CustomLoadScreen=Resources/l600s02.pcx\n"
        "AIPlayers=1\n"
        "AIDifficulty=1\n"
        f"Seed={seed}\n"
        "FrameSendRate=7\n"
        "Protocol=2\n"
        "Port=1234\n"
        "GameID=1612216\n"
        "Host=True\n"
        "ShortGame=True\n"
        "NoGarrisons=False\n"
        "MCVRedeploy=True\n"
        "BuildOffAlly=True\n"
        "Crates=False\n"
        "NavalCombat=False\n"
        "AlliesAllowed=True\n"
        "StolenTech=True\n"
        "MentalAI=False\n"
        "LimitedMCV=False\n"
        "ImmuneDerricks=False\n"
        "FreeRadar=yes\n"
        "NoSpawnPreviews=False\n"
        "ConYardStart=False\n"
        "NerfEights=False\n"
        "UnitCount=0\n"
        f"GameSpeed={game_speed}\n"
        "Credits=50000\n"
        "TechLevel=10\n"
        "FogOfWar=No\n"
        "MultiEngineer=Yes\n"
        "\n"
        "[HouseHandicaps]\n"
        "Multi2=1\n"
        "[HouseCountries]\n"
        "Multi2=0\n"
        "[HouseColors]\n"
        "Multi2=10\n"
        "[SpawnLocations]\n"
        f"Multi1={int(swap_spawns)}\n"
        f"Multi2={int(not swap_spawns)}\n"
    )
    (sandbox / "spawn.ini").write_text(spawn_ini, encoding="ascii")


def write_bench_config(out_dir: Path, args: argparse.Namespace) -> Path:
    cfg_path = out_dir / "bench_config.ini"
    cfg_text = (
        "[Bench]\n"
        f"RunId={args.run_id}\n"
        f"OutputDir={out_dir}\n"
        f"Headless={1 if args.headless else 0}\n"
        f"FastForward={1 if args.fast_forward else 0}\n"
        f"Seed={args.seed}\n"
        f"ProbeSfc={int(args.with_sfc)}\n"
        f"TraceUnits={int(args.trace_units)}\n"
        f"TraceProjectiles={int(getattr(args, 'trace_projectiles', False))}\n"
        f"TraceDamage={int(getattr(args, 'trace_damage', False))}\n"
        f"StrictFrames={1 if args.strict_frames else 0}\n"
        f"MaxFrames={args.max_frames}\n"
        f"NoContactFrames={args.no_contact_frames}\n"
        f"StalemateFrames={args.stalemate_frames}\n"
        f"SampleInterval={args.sample_interval}\n"
        "HeartbeatInterval=50\n"
    )
    cfg_path.write_text(cfg_text, encoding="ascii")
    return cfg_path


def validate_run(out_dir: Path, args: argparse.Namespace, map_hash: str) -> None:
    """Require actual local play and a complete trace, not just a DLL attachment."""
    s = json.loads((out_dir / "bench_summary.json").read_text(encoding="utf-8"))
    if (s["run_id"], s["game_mode"], s["seed"], s["headless"], s["fast_forward"]) != (
            args.run_id, 5, args.seed, args.headless, args.fast_forward):
        raise ValueError("unexpected run, mode, seed or options")
    if (out_dir / "bench_done.flag").read_text().strip() != "DONE":
        raise ValueError("missing completion signal")
    if b"Done with exit code 0 (0)" not in (out_dir / "syringe.log").read_bytes():
        raise ValueError("game did not report clean exit")
    log = (out_dir / "bench_harness.log").read_text(encoding="utf-8", errors="replace")
    houses = re.findall(r"\[HOUSE\] index=\d+ spawn=(-?\d+) human=(\d) local=(\d) defeated=(\d)", log)
    human, ai = ("1", "0") if args.swap_spawns else ("0", "1")
    if sorted(houses) != sorted([(human, "1", "1", "0"), (ai, "0", "0", "0")]):
        raise ValueError(f"expected player at {human} and AI at {ai}, got {houses}")
    start, end = s["start_frame"], s["end_frame"]
    if end <= start or s["sim_frames"] != end - start:
        raise ValueError("invalid frame range")
    if args.strict_frames and (s["exit_reason"] != "frame_cap" or end - start != args.max_frames):
        raise ValueError("strict frame budget not reached")
    hb = dict(row.split("=", 1) for row in (out_dir / "bench_heartbeat.txt").read_text().splitlines())
    if (int(hb["pid"]), int(hb["frame"])) != (s["pid"], end):
        raise ValueError("stale heartbeat")
    trace = [json.loads(line) for line in (out_dir / "bench_trace.jsonl").read_text().splitlines()]
    if [t["frame"] for t in trace] != [*range(start, end, args.sample_interval), end]:
        raise ValueError("incomplete trace")
    if not any(t["f_units"] and t["e_units"] for t in trace):
        raise ValueError("no simultaneous units on both sides")
    if getattr(args, "trace_units", False):
        with (out_dir / "bench_units.csv").open(encoding="ascii") as stream:
            frames = {int(line.split(",", 1)[0]) for line in stream if not line.startswith("frame,")}
        if not frames or not frames.issubset({t["frame"] for t in trace}):
            raise ValueError("missing or inconsistent mobile unit samples")
    if getattr(args, "trace_projectiles", False):
        with (out_dir / "bench_projectiles.csv").open(encoding="ascii") as stream:
            if not stream.readline().startswith("frame,id,type,x,y,z,"):
                raise ValueError("missing projectile trace header")
    if getattr(args, "trace_damage", False):
        count = re.findall(r"\[DAMAGE\] rows=(\d+)", log)
        with (out_dir / "bench_damage.csv").open(encoding="ascii") as stream:
            if (not stream.readline().startswith("tick,frame,event,bullet,context,")
                    or count != [str(sum(1 for _ in stream))]):
                raise ValueError("unbalanced callbacks or incomplete damage trace")
    # Both fixtures add 334 reinforcements to each side in the same spawn window.
    if map_hash == TEST_MAP_SHA256 or map_hash in CONTACT_MAP_HASHES:
        wave = [t for t in trace if 91 <= t["frame"] <= 121]
        if wave and not any(t["f_units"] == t["e_units"] == 335 for t in wave):
            raise ValueError("missing scripted reinforcements on benchmark map")
        if not wave:
            print("[WARN] No sample in frames 91-121, scripted reinforcements unverified")
    if args.with_sfc:
        sfc = (out_dir / "SmartFireControl.log").read_text(encoding="utf-8", errors="replace")
        if f"[PROBE] Trigger=CommandClass Frame={end} " not in sfc or "[SOLVER] Mode=2 " not in sfc:
            raise ValueError("SFC did not report AllUnits mode at the final frame")


def run_once(args: argparse.Namespace) -> int:
    try:
        sandbox = require_sandbox(args.sandbox)
    except (OSError, ValueError, RuntimeError) as exc:
        print(f"[ERROR] {exc}")
        return 2

    src_map = (sandbox / args.map).resolve()
    inputs = [args.harness_dll]
    if args.mute_audio:
        inputs.append(args.dsound_dll)
    if args.with_sfc:
        inputs.append(args.sfc_dll)
    for dll in inputs:
        if not dll.is_file() or dll.resolve().parent == sandbox:
            print(f"[ERROR] Missing DLL or staging from the game root: {dll}")
            return 2
    if args.trace_damage:
        from checks.check_ares_hooks import PE32, parse_syhks00
        if (not args.harness_dll.is_file() or len([h for h in parse_syhks00(PE32(args.harness_dll), "bench")
                                                   if h.name.startswith("Bench_D")]) != 6):
            print("[ERROR] --trace-damage requires a harness built with -DSFC_BENCH_DAMAGE=ON")
            return 2
        if hashlib.sha256((sandbox / "gamemd.exe").read_bytes()).hexdigest() != (
                "7b8a068535d6af06845edf95ae829b113d00c02909330e16f197426cd7db94b6"):
            print("[ERROR] Unverified game version for damage probes")
            return 2
    if (not src_map.is_relative_to(sandbox) or not src_map.is_file()
            or any(src_map == sandbox / name for name in WRITABLE_FILES)):
        print("[ERROR] Expected a map inside the sandbox")
        return 2
    if not re.fullmatch(r"[A-Za-z0-9_-]{1,63}", args.run_id):
        print("[ERROR] Invalid run ID")
        return 2
    out_dir = sandbox / "bench_out" / args.run_id
    if out_dir.exists() or out_dir.resolve().parent != sandbox / "bench_out":
        print(f"[ERROR] Use a fresh run ID inside the sandbox: {out_dir}")
        return 2
    out_dir.mkdir(parents=True)
    with game_desktop(args.headless) as (name, desktop):
        return launch(args, sandbox, out_dir, name, desktop)


def launch(args: argparse.Namespace, sandbox: Path, out_dir: Path,
           desktop_name: str | None, desktop: int | None) -> int:
    # Stage SfcBenchHarness.dll
    harness_src = args.harness_dll.resolve()
    if not harness_src.exists():
        print(f"[ERROR] Missing SfcBenchHarness.dll: {harness_src}")
        return 2
    shutil.copy2(harness_src, sandbox / "SfcBenchHarness.dll")

    # Stage or remove optional dsound.dll stub
    dsound_dst = sandbox / "dsound.dll"
    if args.mute_audio:
        dsound_src = args.dsound_dll.resolve()
        if not dsound_src.exists():
            print(f"[ERROR] Missing dsound.dll stub: {dsound_src}")
            return 2
        shutil.copy2(dsound_src, dsound_dst)
    else:
        dsound_dst.unlink(missing_ok=True)

    # Stage or remove SmartFireControl.dll for coexistence verification
    sfc_dst = sandbox / "SmartFireControl.dll"
    sfc_ini_dst = sandbox / "SmartFireControl.ini"
    sfc_log_dst = sandbox / "SmartFireControl.log"
    if args.with_sfc:
        sfc_src = args.sfc_dll.resolve()
        if not sfc_src.exists():
            print(f"[ERROR] Missing SmartFireControl DLL: {sfc_src}")
            return 2
        shutil.copy2(sfc_src, sfc_dst)
        sfc_ini_dst.write_text(
            "[SmartFireControl]\n"
            "ExperimentalLAN=0\n"
            "DefaultMode=2\n"
            "RememberMode=0\n"
            "HudVisible=0\n"
            "HudCompact=1\n"
            "LogEnabled=1\n"
            "LogMaxSizeKB=2048\n"
            "LogHumanOrders=0\n",
            encoding="ascii",
        )
        sfc_log_dst.unlink(missing_ok=True)
    else:
        sfc_dst.unlink(missing_ok=True)
        sfc_log_dst.unlink(missing_ok=True)

    # Clean old syringe.log
    (sandbox / "syringe.log").unlink(missing_ok=True)

    cfg_path = write_bench_config(out_dir, args)
    write_spawn_ini(sandbox, args.map, args.seed, game_speed=args.game_speed, swap_spawns=args.swap_spawns)
    shutil.copy2(sandbox / "spawn.ini", out_dir / "spawn.ini")

    # Pass explicit config & output dir via Unicode environment block (inherited by child gamemd.exe)
    env = os.environ.copy()
    env["SFC_BENCH_CONFIG"] = str(cfg_path)
    env["SFC_BENCH_OUTPUT_DIR"] = str(out_dir)
    env_block = ctypes.create_unicode_buffer("\0".join(f"{k}={v}" for k, v in sorted(env.items())) + "\0\0")

    # Create Windows Job Object with KILL_ON_JOB_CLOSE
    h_job = kernel32.CreateJobObjectW(None, None)
    if not h_job:
        print(f"[ERROR] CreateJobObjectW failed: {ctypes.get_last_error()}")
        return 3

    info = JOBOBJECT_EXTENDED_LIMIT_INFORMATION()
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    if not kernel32.SetInformationJobObject(
        h_job, JOB_OBJECT_EXTENDED_LIMIT_INFORMATION,
        ctypes.byref(info), ctypes.sizeof(info)
    ):
        err = ctypes.get_last_error()
        kernel32.CloseHandle(h_job)
        print(f"[ERROR] SetInformationJobObject failed: {err}")
        return 3

    cmd = f'"{sandbox / "Syringe.exe"}" "gamemd.exe" -SPAWN -CD -SPEEDCONTROL -LOG -NOLOGO'
    print(f"[LAUNCH] CWD={sandbox}")
    print(f"[LAUNCH] CMD={cmd}")
    print(f"[CONFIG] Map={args.map} Seed={args.seed} Headless={args.headless} FastForward={args.fast_forward} "
          f"MuteAudio={args.mute_audio} WithSFC={args.with_sfc} MaxFrames={args.max_frames}")

    si = STARTUPINFOW()
    si.cb = ctypes.sizeof(si)
    si.lpDesktop = desktop_name
    pi = PROCESS_INFORMATION()

    t0 = time.perf_counter()
    ok = kernel32.CreateProcessW(
        None, ctypes.create_unicode_buffer(cmd),
        None, None, False, CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, env_block, str(sandbox),
        ctypes.byref(si), ctypes.byref(pi),
    )
    if not ok:
        err = ctypes.get_last_error()
        kernel32.CloseHandle(h_job)
        print(f"[ERROR] CreateProcessW failed: {err}")
        return 3

    if not kernel32.AssignProcessToJobObject(h_job, pi.hProcess):
        err = ctypes.get_last_error()
        print(f"[ERROR] AssignProcessToJobObject failed: {err}")
        kernel32.CloseHandle(pi.hThread)
        kernel32.CloseHandle(pi.hProcess)
        kernel32.CloseHandle(h_job)
        return 3

    kernel32.ResumeThread(pi.hThread)
    kernel32.CloseHandle(pi.hThread)

    done_flag = out_dir / "bench_done.flag"
    heartbeat = out_dir / "bench_heartbeat.txt"
    summary_path = out_dir / "bench_summary.json"

    done_at: float | None = None
    first_frame_at: float | None = None
    last_hb_mtime: float = 0.0
    last_hb_change_at: float = t0
    forced_reason: str | None = None
    exit_code = STILL_ACTIVE

    try:
        while True:
            now = time.perf_counter()
            elapsed = now - t0

            wait_res = kernel32.WaitForSingleObject(pi.hProcess, 0)
            if wait_res == WAIT_OBJECT_0:
                ec = wintypes.DWORD(0)
                kernel32.GetExitCodeProcess(pi.hProcess, ctypes.byref(ec))
                exit_code = int(ec.value)
                break

            if done_flag.exists() and done_at is None:
                done_at = now
                print(f"[EVENT] bench_done.flag observed at +{elapsed:.2f}s (waiting up to 2.5s for graceful exit)")

            if done_at is not None and (now - done_at) >= 2.5:
                forced_reason = "job_cleanup_after_done"
                print(f"[WATCHDOG] Graceful exit did not finish within 2.5s after DONE; closing Job Object.")
                break

            if heartbeat.exists():
                mt = heartbeat.stat().st_mtime
                if mt != last_hb_mtime:
                    last_hb_mtime = mt
                    last_hb_change_at = now
                    if first_frame_at is None:
                        first_frame_at = now

            if first_frame_at is None and elapsed > 20.0:
                forced_reason = "startup_timeout_20s"
                pids = set(get_job_pids(h_job)) | {int(pi.dwProcessId)}
                wins = describe_windows_for_pids(pids, desktop)
                print(f"[WATCHDOG] Startup timeout (>20s). Visible windows: {wins}")
                break

            if first_frame_at is not None and done_at is None and (now - last_hb_change_at) > 10.0:
                forced_reason = "heartbeat_stall_10s"
                pids = set(get_job_pids(h_job)) | {int(pi.dwProcessId)}
                wins = describe_windows_for_pids(pids, desktop)
                print(f"[WATCHDOG] Heartbeat stall (>10s). Visible windows: {wins}")
                break

            if elapsed > args.timeout:
                forced_reason = f"wall_timeout_{args.timeout:.0f}s"
                pids = set(get_job_pids(h_job)) | {int(pi.dwProcessId)}
                wins = describe_windows_for_pids(pids, desktop)
                print(f"[WATCHDOG] Wall timeout ({args.timeout:.0f}s). Visible windows: {wins}")
                break

            time.sleep(0.05)
    finally:
        # Closing the Job Object with KILL_ON_JOB_CLOSE atomically reaps Syringe + gamemd + any children
        kernel32.CloseHandle(h_job)
        if kernel32.WaitForSingleObject(pi.hProcess, 1500) == WAIT_OBJECT_0:
            ec = wintypes.DWORD(0)
            kernel32.GetExitCodeProcess(pi.hProcess, ctypes.byref(ec))
            exit_code = int(ec.value)
        kernel32.CloseHandle(pi.hProcess)

    total_wall = time.perf_counter() - t0
    print(f"\n[FINISHED] wall={total_wall:.2f}s exit_code=0x{exit_code:X} forced_reason={forced_reason}")

    for log in (sandbox / "syringe.log", sandbox / "Debug" / "debug.log", sfc_log_dst):
        if log.is_file():
            shutil.copy2(log, out_dir / log.name)

    if args.with_sfc and sfc_log_dst.is_file():
        shutil.copy2(sfc_ini_dst, out_dir / sfc_ini_dst.name)
        sfc_log = sfc_log_dst.read_text(encoding="utf-8", errors="replace")
        for snapshot in re.findall(r"Exported (?:dry-run )?'(SmartFireControl_snapshot_f\d+\.json)'", sfc_log):
            shutil.copy2(sandbox / snapshot, out_dir / snapshot)

    if summary_path.exists():
        print("\n=== Tier 1 Benchmark Summary (bench_summary.json) ===")
        print(summary_path.read_text(encoding="utf-8", errors="replace"))
    else:
        print("[WARN] No bench_summary.json produced! Inspecting logs:")

    harness_log = out_dir / "bench_harness.log"
    if harness_log.exists():
        print("\n=== bench_harness.log ===")
        print(harness_log.read_text(encoding="utf-8", errors="replace").strip())

    syringe_log = sandbox / "syringe.log"
    if syringe_log.exists():
        lines = syringe_log.read_text(encoding="utf-8", errors="replace").splitlines()
        print(f"\n=== syringe.log ({len(lines)} lines) ===")
        for l in lines[:25]:
            print(" ", l)
        if len(lines) > 25:
            print("  ...")
            for l in lines[-10:]:
                print(" ", l)

    if args.with_sfc and sfc_log_dst.exists():
        lines = sfc_log_dst.read_text(encoding="utf-8", errors="replace").splitlines()
        print(f"\n=== SmartFireControl.log ({len(lines)} lines, tail 20) ===")
        for l in lines[-20:]:
            print(" ", l)

    trace_path = out_dir / "bench_trace.jsonl"
    if trace_path.exists():
        tlines = trace_path.read_text(encoding="utf-8", errors="replace").splitlines()
        print(f"\n=== bench_trace.jsonl ({len(tlines)} samples) ===")
        for l in tlines[:5]:
            print(" ", l)
        if len(tlines) > 10:
            print("  ...")
        for l in tlines[max(5, len(tlines) - 5):]:
            print(" ", l)

    map_hash = hashlib.sha256((sandbox / "spawnmap.ini").read_bytes()).hexdigest()
    error = None
    try:
        if forced_reason or exit_code != 0:
            raise ValueError(f"abnormal termination: {forced_reason}, launcher={exit_code}")
        validate_run(out_dir, args, map_hash)
    except (ValueError, KeyError, OSError, TypeError) as exc:
        error = str(exc)
    report = {
        "run_id": args.run_id, "map_sha256": map_hash, "seed": args.seed,
        "game_speed": args.game_speed, "with_sfc": args.with_sfc,
        "trace_damage": args.trace_damage,
        "harness_sha256": hashlib.sha256(harness_src.read_bytes()).hexdigest(),
        "sfc_sha256": hashlib.sha256(sfc_dst.read_bytes()).hexdigest() if args.with_sfc else None,
        "wall_seconds": round(total_wall, 3), "launcher_exit_code": exit_code,
        "forced_reason": forced_reason, "validation_error": error,
    }
    (out_dir / "runner_result.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"[FAIL] {error}" if error else "[PASS] Two local slots, trace and clean exit verified")
    return int(error is not None)


def main() -> int:
    parser = argparse.ArgumentParser(description="Run MO 3.3.6 headless sandbox benchmark")
    parser.add_argument("--sandbox", type=Path, default=DEFAULT_SANDBOX)
    parser.add_argument("--harness-dll", type=Path, default=DEFAULT_BUILD_DIR / "SfcBenchHarness.dll")
    parser.add_argument("--dsound-dll", type=Path, default=DEFAULT_BUILD_DIR / "dsound.dll")
    parser.add_argument("--sfc-dll", type=Path, default=DEFAULT_SFC_DLL)
    parser.add_argument("--map", type=str, default=r"Maps\Custom\test_contact.map")
    parser.add_argument("--run-id", type=str, default=time.strftime("bench_%Y%m%d_%H%M%S"))
    parser.add_argument("--game-speed", type=int, choices=range(7), default=0)
    parser.add_argument("--seed", type=int, default=1039655866)
    parser.add_argument("--max-frames", type=int, default=1500)
    parser.add_argument("--no-contact-frames", type=int, default=900)
    parser.add_argument("--stalemate-frames", type=int, default=1200)
    parser.add_argument("--sample-interval", type=int, default=30)
    parser.add_argument("--timeout", type=float, default=45.0)
    parser.add_argument("--headless", action=argparse.BooleanOptionalAction, default=True)
    parser.add_argument("--fast-forward", action=argparse.BooleanOptionalAction, default=True)
    parser.add_argument("--mute-audio", action=argparse.BooleanOptionalAction, default=True)
    parser.add_argument("--trace-units", action="store_true", help="Sample mobile unit state, squads and targets into bench_units.csv")
    parser.add_argument("--trace-projectiles", action="store_true", help="Trace active projectiles every game frame")
    parser.add_argument("--trace-damage", action="store_true",
                        help="Record launches, detonations and HP writes (also enables unit and projectile traces)")
    parser.add_argument("--strict-frames", action="store_true", default=False)
    parser.add_argument("--swap-spawns", action="store_true", help="Start the local player at B and AI at A")
    parser.add_argument("--with-sfc", action="store_true", default=False)
    args = parser.parse_args()
    if args.trace_damage:
        args.trace_units = args.trace_projectiles = True
    if not 0 <= args.seed <= 0x7fffffff:
        parser.error("--seed must be between 0 and 2147483647")
    if args.max_frames < 1 or args.sample_interval < 1 or args.timeout <= 0:
        parser.error("frame budget, sample interval and timeout must be positive")
    return run_once(args)


if __name__ == "__main__":
    sys.exit(main())
