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
from ctypes import wintypes
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time


REPO_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_SANDBOX = Path(r"D:\MO336_HeadlessSandbox")
DEFAULT_BUILD_DIR = REPO_ROOT / "build" / "x86-release-bench"
DEFAULT_SFC_DLL = REPO_ROOT / "build" / "x86-release" / "SmartFireControl_Auto.dll"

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


def describe_windows_for_pids(pids: set[int]) -> list[str]:
    found: list[str] = []
    WNDENUMPROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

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

    user32.EnumWindows(WNDENUMPROC(cb), 0)
    return found


def write_spawn_ini(sandbox: Path, map_name: str, seed: int, game_speed: int = 0) -> None:
    src_map = sandbox / map_name
    if not src_map.exists():
        raise FileNotFoundError(f"Map not found in sandbox: {src_map}")
    shutil.copy2(src_map, sandbox / "spawnmap.ini")

    # CnCNet spawner single-player + AI skirmish format:
    # - [OtherN] sections are ONLY for remote human peers; omitting them + setting AIPlayers=1
    #   starts a purely local Skirmish without waiting on UDP NET_PROGRESS_REPORT peers.
    spawn_ini = (
        "[Settings]\n"
        "Name=BENCH_P1\n"
        "Scenario=spawnmap.ini\n"
        "UIGameMode=Standard\n"
        f"UIMapName={src_map.name}\n"
        "PlayerCount=2\n"
        "Side=0\n"
        "IsSpectator=False\n"
        "IsSinglePlayer=yes\n"
        "Color=4\n"
        "CustomLoadScreen=Resources/l600s02.pcx\n"
        "AIPlayers=yes\n"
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
        "[SpawnLocations]\n"
        "Multi1=0\n"
        "Multi2=1\n"
    )
    (sandbox / "spawn.ini").write_text(spawn_ini, encoding="ascii")


def write_bench_config(out_dir: Path, args: argparse.Namespace) -> Path:
    out_dir.mkdir(parents=True, exist_ok=True)
    for fn in ("bench_summary.json", "bench_trace.jsonl", "bench_heartbeat.txt", "bench_done.flag", "bench_harness.log"):
        (out_dir / fn).unlink(missing_ok=True)

    cfg_path = out_dir / "bench_config.ini"
    cfg_text = (
        "[Bench]\n"
        f"RunId={args.run_id}\n"
        f"OutputDir={out_dir}\n"
        f"Headless={1 if args.headless else 0}\n"
        f"FastForward={1 if args.fast_forward else 0}\n"
        f"ForceMaxSpeed={1 if args.fast_forward else 0}\n"
        f"StrictFrames={1 if args.strict_frames else 0}\n"
        f"MaxFrames={args.max_frames}\n"
        f"NoContactFrames={args.no_contact_frames}\n"
        f"StalemateFrames={args.stalemate_frames}\n"
        f"SampleInterval={args.sample_interval}\n"
        "HeartbeatInterval=50\n"
    )
    cfg_path.write_text(cfg_text, encoding="ascii")
    return cfg_path


def run_once(args: argparse.Namespace) -> int:
    sandbox = args.sandbox.resolve()
    if not (sandbox / "Syringe.exe").exists() or not (sandbox / "gamemd.exe").exists():
        print(f"[ERROR] Invalid sandbox directory: {sandbox}")
        return 2

    # Safety check: never accidentally target the user's original game directory
    if sandbox == Path(r"d:\心灵终结").resolve():
        print("[ERROR] Refusing to run against original d:\\心灵终结! Use isolated sandbox.")
        return 2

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
            "[General]\n"
            "Enabled=1\n"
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

    out_dir = (sandbox / "bench_out" / args.run_id).resolve()
    cfg_path = write_bench_config(out_dir, args)
    write_spawn_ini(sandbox, args.map, args.seed, game_speed=0)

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
                wins = describe_windows_for_pids(pids)
                print(f"[WATCHDOG] Startup timeout (>20s). Visible windows: {wins}")
                break

            if first_frame_at is not None and done_at is None and (now - last_hb_change_at) > 10.0:
                forced_reason = "heartbeat_stall_10s"
                pids = set(get_job_pids(h_job)) | {int(pi.dwProcessId)}
                wins = describe_windows_for_pids(pids)
                print(f"[WATCHDOG] Heartbeat stall (>10s). Visible windows: {wins}")
                break

            if elapsed > args.timeout:
                forced_reason = f"wall_timeout_{args.timeout:.0f}s"
                pids = set(get_job_pids(h_job)) | {int(pi.dwProcessId)}
                wins = describe_windows_for_pids(pids)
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

    if summary_path.exists():
        summary = json.loads(summary_path.read_text(encoding="utf-8", errors="replace"))
        print("\n=== Tier 1 Benchmark Summary (bench_summary.json) ===")
        print(json.dumps(summary, indent=2, ensure_ascii=False))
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

    return 0 if summary_path.exists() and forced_reason is None else 1


def main() -> int:
    parser = argparse.ArgumentParser(description="Run MO 3.3.6 headless sandbox benchmark")
    parser.add_argument("--sandbox", type=Path, default=DEFAULT_SANDBOX)
    parser.add_argument("--harness-dll", type=Path, default=DEFAULT_BUILD_DIR / "SfcBenchHarness.dll")
    parser.add_argument("--dsound-dll", type=Path, default=DEFAULT_BUILD_DIR / "dsound.dll")
    parser.add_argument("--sfc-dll", type=Path, default=DEFAULT_SFC_DLL)
    parser.add_argument("--map", type=str, default=r"Maps\Custom\test.map")
    parser.add_argument("--run-id", type=str, default="proto_test_map_01")
    parser.add_argument("--seed", type=int, default=1039655866)
    parser.add_argument("--max-frames", type=int, default=1500)
    parser.add_argument("--no-contact-frames", type=int, default=900)
    parser.add_argument("--stalemate-frames", type=int, default=1200)
    parser.add_argument("--sample-interval", type=int, default=30)
    parser.add_argument("--timeout", type=float, default=45.0)
    parser.add_argument("--headless", action=argparse.BooleanOptionalAction, default=True)
    parser.add_argument("--fast-forward", action=argparse.BooleanOptionalAction, default=True)
    parser.add_argument("--mute-audio", action=argparse.BooleanOptionalAction, default=True)
    parser.add_argument("--strict-frames", action="store_true", default=False)
    parser.add_argument("--with-sfc", action="store_true", default=False)
    args = parser.parse_args()
    return run_once(args)


if __name__ == "__main__":
    sys.exit(main())
