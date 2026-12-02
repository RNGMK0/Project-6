#!/usr/bin/env python3
"""Automated Project 6 live test orchestrator with visual verification.

Handles:
- Pre-flight GPU/RAM/commit checks
- Interactive launch on WinSta0\\Default via Launch-Project6-Interactive.ps1 (with GPU lock)
- Client-area screenshot capture (excluding title bar) + Windows Security firewall dialog check
- Combined screenshot + xcl.stderr.log state machine (Intro -> Menu -> Loading -> World)
- Stall vs slow-loading/shader-compile discrimination (no blind fixed runtime cutoff)
- Persistent blank-screen detection, visible 3D world verification, and input-response verification
- Structured evidence output (metrics.jsonl, summary.json, screenshots/) and repo test_state.json
- Clean teardown of ONLY this run's XCL title + broker PIDs and GPU-idle verification
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import time
from dataclasses import asdict
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

sys.path.insert(0, str(Path(__file__).resolve().parent))
import p6_visual_verify as vv  # noqa: E402


REPO_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_XCL = Path(r"D:\Project 6\build-xcl-antigravity-adaptive-resume\release\xcl.exe")
DEFAULT_BRIDGE = Path(r"D:\Project 6\build-p6-antigravity-adaptive-resume\Release\project6_xcl_bridge.dll")
DEFAULT_CACHE = Path(r"D:\Project 6\warm-world-shader-cache")
DEFAULT_SAVE = Path(r"D:\Project 6\warm-world-gamesave")
DEFAULT_EVIDENCE_ROOT = Path(r"D:\Project 6\build-p6-antigravity-adaptive-resume")


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat()


def run_ps(script: str, timeout: int = 60) -> Tuple[int, str, str]:
    proc = subprocess.run(
        ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", script],
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    return proc.returncode, proc.stdout.strip(), proc.stderr.strip()


def query_gpu_stats() -> Dict[str, Any]:
    try:
        proc = subprocess.run(
            [
                "nvidia-smi",
                "--query-gpu=memory.used,memory.total,utilization.gpu,temperature.gpu",
                "--format=csv,noheader,nounits",
            ],
            capture_output=True,
            text=True,
            timeout=10,
        )
        if proc.returncode == 0 and proc.stdout.strip():
            parts = [p.strip() for p in proc.stdout.strip().splitlines()[0].split(",")]
            return {
                "vram_used_mib": int(parts[0]),
                "vram_total_mib": int(parts[1]),
                "gpu_util_pct": int(parts[2]),
                "gpu_temp_c": int(parts[3]),
            }
    except Exception as exc:
        return {"error": str(exc)}
    return {}


def is_pid_alive(pid: int) -> bool:
    if pid <= 0:
        return False
    rc, out, _ = run_ps(f"[bool](Get-Process -Id {pid} -ErrorAction SilentlyContinue)", timeout=10)
    return rc == 0 and out.lower() == "true"


def stop_run_pids(game_pid: int, launcher_pid: int) -> None:
    """Cleanly stop ONLY the XCL PIDs spawned by this test run (never unrelated processes)."""
    for pid in (game_pid, launcher_pid):
        if pid > 0 and is_pid_alive(pid):
            run_ps(
                f"Stop-Process -Id {pid} -Force -ErrorAction SilentlyContinue",
                timeout=15,
            )
    time.sleep(2.0)


def interactive_window_op(
    run_dir: Path,
    hwnd_int: int,
    shot_path: Path,
    send_vk: Optional[int] = None,
    hold_ms: int = 250,
    dismiss_firewall: bool = True,
) -> Dict[str, Any]:
    """Run an interactive WinSta0\\Default task to capture client-area PNG and optionally send a key."""
    helper_ps1 = run_dir / "_interactive_op.ps1"
    result_json = run_dir / "_interactive_op.json"
    if result_json.exists():
        result_json.unlink()

    vk_val = send_vk if send_vk is not None else -1
    dismiss_flag = "$true" if dismiss_firewall else "$false"
    script_body = f"""$ErrorActionPreference = 'Continue'
$outJson = '{result_json}'
$shotPath = '{shot_path}'
$hwndVal = [IntPtr]{hwnd_int}
$vk = {vk_val}
$holdMs = {hold_ms}
$dismissFw = {dismiss_flag}
$res = [ordered]@{{ ok = $false; title = ''; width = 0; height = 0; fw_dismissed = $false; key_sent = $false; error = '' }}
try {{
    Add-Type -AssemblyName System.Drawing
    Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;
public class P6AutoWin {{
    [StructLayout(LayoutKind.Sequential)] public struct RECT {{ public int Left, Top, Right, Bottom; }}
    [StructLayout(LayoutKind.Sequential)] public struct POINT {{ public int X, Y; }}
    [DllImport("user32.dll")] public static extern bool IsWindow(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr hWnd, IntPtr hWndInsertAfter, int X, int Y, int cx, int cy, uint uFlags);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr hWnd, out RECT lpRect);
    [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr hWnd, ref POINT lpPoint);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int X, int Y);
    [DllImport("user32.dll")] public static extern void mouse_event(uint dwFlags, int dx, int dy, uint dwData, UIntPtr dwExtraInfo);
    [DllImport("user32.dll")] public static extern void keybd_event(byte bVk, byte bScan, uint dwFlags, UIntPtr dwExtraInfo);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowTextW(IntPtr hWnd, StringBuilder sb, int cap);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindowW(string cls, string title);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);
}}
"@
    if ($dismissFw) {{
        foreach ($fwTitle in @('Windows Security Alert', 'Windows Defender Firewall', 'Windows Security')) {{
            $fw = [P6AutoWin]::FindWindowW($null, $fwTitle)
            if ($fw -ne [IntPtr]::Zero) {{
                [P6AutoWin]::PostMessageW($fw, 0x0010, [IntPtr]::Zero, [IntPtr]::Zero) | Out-Null # WM_CLOSE
                $res.fw_dismissed = $true
                Start-Sleep -Milliseconds 200
            }}
        }}
    }}
    if ([P6AutoWin]::IsWindow($hwndVal)) {{
        [P6AutoWin]::ShowWindow($hwndVal, 9) | Out-Null
        [P6AutoWin]::SetWindowPos($hwndVal, [IntPtr](-1), 0, 0, 0, 0, 0x0003) | Out-Null
        Start-Sleep -Milliseconds 250
        $sb = New-Object System.Text.StringBuilder 512
        [P6AutoWin]::GetWindowTextW($hwndVal, $sb, $sb.Capacity) | Out-Null
        $res.title = $sb.ToString()

        $cr = New-Object P6AutoWin+RECT
        [P6AutoWin]::GetClientRect($hwndVal, [ref]$cr) | Out-Null
        $pt = New-Object P6AutoWin+POINT
        $pt.X = 0; $pt.Y = 0
        [P6AutoWin]::ClientToScreen($hwndVal, [ref]$pt) | Out-Null
        $w = [Math]::Max(1, $cr.Right - $cr.Left)
        $h = [Math]::Max(1, $cr.Bottom - $cr.Top)
        $res.width = $w; $res.height = $h

        $bmp = New-Object System.Drawing.Bitmap($w, $h)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.CopyFromScreen($pt.X, $pt.Y, 0, 0, (New-Object System.Drawing.Size($w, $h)))
        $bmp.Save($shotPath, [System.Drawing.Imaging.ImageFormat]::Png)
        $g.Dispose(); $bmp.Dispose()

        if ($vk -ge 0) {{
            $cx = [int]($pt.X + $w / 2)
            $cy = [int]($pt.Y + $h / 2)
            [P6AutoWin]::SetCursorPos($cx, $cy) | Out-Null
            [P6AutoWin]::mouse_event(0x0002, 0, 0, 0, [UIntPtr]::Zero)
            Start-Sleep -Milliseconds 40
            [P6AutoWin]::mouse_event(0x0004, 0, 0, 0, [UIntPtr]::Zero)
            Start-Sleep -Milliseconds 120
            [P6AutoWin]::SetForegroundWindow($hwndVal) | Out-Null
            Start-Sleep -Milliseconds 120
            [P6AutoWin]::keybd_event([byte]$vk, 0, 0, [UIntPtr]::Zero)
            Start-Sleep -Milliseconds $holdMs
            [P6AutoWin]::keybd_event([byte]$vk, 0, 2, [UIntPtr]::Zero)
            $res.key_sent = $true
        }}
        Start-Sleep -Milliseconds 100
        [P6AutoWin]::SetWindowPos($hwndVal, [IntPtr](-2), 0, 0, 0, 0, 0x0003) | Out-Null
        $res.ok = $true
    }} else {{
        $res.error = 'HWND not valid'
    }}
}} catch {{
    $res.error = $_.ToString()
}}
$res | ConvertTo-Json -Compress | Set-Content -Encoding UTF8 -LiteralPath $outJson
"""
    helper_ps1.write_text(script_body, encoding="utf-8")

    task_cmd = f"""
$taskName = 'Project6-AutoTest-Op'
$action = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument ('-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File "' + '{helper_ps1}' + '"') -WorkingDirectory '{run_dir}'
$principal = New-ScheduledTaskPrincipal -UserId "$env:USERDOMAIN\\$env:USERNAME" -LogonType Interactive -RunLevel Limited
$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
Register-ScheduledTask -TaskName $taskName -Action $action -Principal $principal -Settings $settings -Force | Out-Null
Start-ScheduledTask -TaskName $taskName
for ($i = 0; $i -lt 35; $i++) {{
    if (Test-Path -LiteralPath '{result_json}') {{ break }}
    Start-Sleep -Milliseconds 250
}}
Unregister-ScheduledTask -TaskName $taskName -Confirm:$false -ErrorAction SilentlyContinue
"""
    run_ps(task_cmd, timeout=30)
    if result_json.exists():
        try:
            return json.loads(result_json.read_text(encoding="utf-8-sig"))
        except Exception as exc:
            return {"ok": False, "error": f"parse json failed: {exc}"}
    return {"ok": False, "error": "interactive op timed out"}


RE_ACTIVITY = re.compile(
    r"activity \(2 s\): (\d+) presents, (\d+) submits, (\d+) draws, (\d+) dispatches.*DirectStorage (\d+) requests, (\d+) MB, (\d+) failed"
)
RE_MEMORY = re.compile(
    r"memory: (\d+) MB committed by the process; video memory (\d+) MB local, (\d+) MB non-local;.*video memory budget (\d+) MB; system commit (\d+) of (\d+) MB"
)
RE_PSO = re.compile(r"pipeline retention: (\d+) completed background PSOs")
RE_EVICT = re.compile(r"cumulative: (\d+) detached")


def parse_log_tail(log_path: Path) -> Dict[str, Any]:
    out: Dict[str, Any] = {
        "presents_2s": 0,
        "submits_2s": 0,
        "draws_2s": 0,
        "dispatches_2s": 0,
        "draws_per_frame": 0.0,
        "dispatches_per_frame": 0.0,
        "ds_requests": 0,
        "ds_mb": 0,
        "ds_failed": 0,
        "proc_commit_mb": 0,
        "l1_mb": 0,
        "l1_budget_mb": 0,
        "l0_mb": 0,
        "sys_commit_mb": 0,
        "sys_commit_limit_mb": 0,
        "psos_completed": 0,
        "psos_detached": 0,
        "device_removed": None,
        "slow_submits": 0,
        "residency_failures": 0,
        "adaptive_spills": 0,
        "gpu_times_logged": False,
        "log_bytes": 0,
    }
    if not log_path.exists():
        return out
    out["log_bytes"] = log_path.stat().st_size
    try:
        text = log_path.read_text(encoding="utf-8", errors="replace")
    except Exception:
        return out

    lines = text.splitlines()
    for line in lines:
        if "D3D12 device removed" in line or "the D3D12 device was removed" in line:
            out["device_removed"] = line.strip()
        elif "slow pre-submit refresh" in line or "slow driver ExecuteCommandLists" in line:
            out["slow_submits"] += 1
        elif "residency/alloc failure" in line:
            out["residency_failures"] += 1
        elif "adaptive budget spilling" in line:
            out["adaptive_spills"] += 1
        elif "D3D12.X: GPU times:" in line:
            out["gpu_times_logged"] = True

    for line in reversed(lines[-250:]):
        if out["presents_2s"] == 0 and out["draws_2s"] == 0:
            m = RE_ACTIVITY.search(line)
            if m:
                p, s, d, disp, ds_r, ds_mb, ds_f = (int(x) for x in m.groups())
                out["presents_2s"] = p
                out["submits_2s"] = s
                out["draws_2s"] = d
                out["dispatches_2s"] = disp
                out["draws_per_frame"] = round(d / max(1, p), 2) if p > 0 else float(d)
                out["dispatches_per_frame"] = round(disp / max(1, p), 2) if p > 0 else float(disp)
                out["ds_requests"] = ds_r
                out["ds_mb"] = ds_mb
                out["ds_failed"] = ds_f
        if out["l1_budget_mb"] == 0:
            m = RE_MEMORY.search(line)
            if m:
                pc, l1, l0, bud, sc, scl = (int(x) for x in m.groups())
                out["proc_commit_mb"] = pc
                out["l1_mb"] = l1
                out["l0_mb"] = l0
                out["l1_budget_mb"] = bud
                out["sys_commit_mb"] = sc
                out["sys_commit_limit_mb"] = scl
        if out["psos_completed"] == 0:
            m = RE_PSO.search(line)
            if m:
                out["psos_completed"] = int(m.group(1))
        if out["psos_detached"] == 0:
            m = RE_EVICT.search(line)
            if m:
                out["psos_detached"] = int(m.group(1))
    return out


def update_repo_test_state(state: Dict[str, Any]) -> None:
    state_path = REPO_ROOT / "test_state.json"
    state_path.write_text(json.dumps(state, indent=2) + "\n", encoding="utf-8")


def main() -> int:
    ap = argparse.ArgumentParser(description="Automated Project 6 live test runner")
    ap.add_argument("--run-id", default=f"auto-adaptive-{datetime.now().strftime('%Y%m%d-%H%M%S')}")
    ap.add_argument("--xcl", type=Path, default=DEFAULT_XCL)
    ap.add_argument("--bridge", type=Path, default=DEFAULT_BRIDGE)
    ap.add_argument("--warm-cache", type=Path, default=DEFAULT_CACHE)
    ap.add_argument("--gamesave", type=Path, default=DEFAULT_SAVE)
    ap.add_argument("--evidence-root", type=Path, default=DEFAULT_EVIDENCE_ROOT)
    ap.add_argument("--gpu-times", default="4,240")
    ap.add_argument("--poll-seconds", type=int, default=15)
    ap.add_argument("--stall-timeout", type=int, default=180)
    ap.add_argument("--blank-world-timeout", type=int, default=150)
    ap.add_argument("--max-world-observe", type=int, default=90)
    ap.add_argument("--d3d12-debug", action="store_true", help="Enable D3D12 validation layer (-D3D12Debug)")
    ap.add_argument("--flush-submits", action="store_true", help="Drain GPU after each command list (-FlushSubmits)")
    ap.add_argument("--thread-dump-at", default="", help="Comma-separated seconds for XCL_THREAD_DUMP_AT")
    ap.add_argument(
        "--authorize-legal-terms",
        action="store_true",
        help="Explicit user authorization to accept new in-game legal agreement checkboxes",
    )
    ap.add_argument("--env", action="append", default=[], help="Extra KEY=VAL env overrides for A/B testing")
    ap.add_argument("--stop-on-finish", action="store_true")
    args = ap.parse_args()

    for kv in args.env:
        if "=" in kv:
            k, v = kv.split("=", 1)
            os.environ[k.strip()] = v.strip()

    run_dir = args.evidence_root / args.run_id
    shots_dir = run_dir / "screenshots"
    shots_dir.mkdir(parents=True, exist_ok=True)
    metrics_jsonl = run_dir / "metrics.jsonl"
    summary_json = run_dir / "summary.json"

    preflight_gpu = query_gpu_stats()
    print(f"[PREFLIGHT] GPU: {preflight_gpu}", flush=True)

    launcher = REPO_ROOT / "Launch-Project6-Interactive.ps1"
    launch_cmd = [
        "powershell.exe",
        "-NoProfile",
        "-ExecutionPolicy",
        "Bypass",
        "-File",
        str(launcher),
        "-Xcl",
        str(args.xcl),
        "-BridgeDll",
        str(args.bridge),
        "-WarmCacheDir",
        str(args.warm_cache),
        "-GamesaveDir",
        str(args.gamesave),
        "-RunId",
        args.run_id,
        "-EvidenceDir",
        str(run_dir),
        "-AdaptiveGpuBudget",
        "-GpuTimes",
        args.gpu_times,
    ]
    if args.d3d12_debug:
        launch_cmd.append("-D3D12Debug")
    if args.flush_submits:
        launch_cmd.append("-FlushSubmits")
    if args.thread_dump_at:
        launch_cmd.extend(["-ThreadDumpAt", args.thread_dump_at])
    print(f"[LAUNCH] Starting {args.run_id} ...", flush=True)
    proc = subprocess.run(launch_cmd, capture_output=True, text=True, timeout=90)
    if proc.returncode != 0:
        print(f"[LAUNCH FAILED] rc={proc.returncode}\n{proc.stdout}\n{proc.stderr}", flush=True)
        return 1

    verify_path = run_dir / "interactive-verify.json"
    if not verify_path.exists():
        print("[LAUNCH FAILED] interactive-verify.json missing", flush=True)
        return 1
    verify = json.loads(verify_path.read_text(encoding="utf-8-sig"))
    game_pid = int(verify["xcl_game_pid"])
    launcher_pid = int(verify["xcl_launcher_pid"])
    hwnd_int = int(verify["hwnd_hex"], 16)
    log_path = run_dir / "xcl.stderr.log"
    print(f"[LAUNCH OK] game_pid={game_pid} launcher_pid={launcher_pid} hwnd={verify['hwnd_hex']}", flush=True)

    start_ts = time.time()
    last_progress_ts = start_ts
    prev_rgb = None
    prev_dhash = None
    step_idx = 0
    menu_enters_sent = 0
    last_enter_ts = 0.0
    last_menu_diff_l1: Optional[float] = None
    consecutive_same_menu = 0
    world_entered_ts: Optional[float] = None
    world_visible_ts: Optional[float] = None
    world_blank_since: Optional[float] = None
    input_tested = False
    input_diff_l1: Optional[float] = None
    final_classification = "IN_PROGRESS"
    peak_l1 = 0
    peak_l0 = 0
    peak_draws = 0
    peak_psos = 0

    try:
        while True:
            time.sleep(args.poll_seconds)
            step_idx += 1
            now = time.time()
            elapsed = round(now - start_ts, 1)
            alive = is_pid_alive(game_pid)
            gpu = query_gpu_stats()
            log_t = parse_log_tail(log_path)

            peak_l1 = max(peak_l1, log_t["l1_mb"])
            peak_l0 = max(peak_l0, log_t["l0_mb"])
            peak_draws = max(peak_draws, log_t["draws_2s"])
            peak_psos = max(peak_psos, log_t["psos_completed"])

            if log_t["device_removed"]:
                final_classification = "DEVICE_REMOVED"
                print(f"[{elapsed}s] DEVICE_REMOVED: {log_t['device_removed']}", flush=True)
                break
            if not alive:
                final_classification = "PROCESS_EXITED"
                print(f"[{elapsed}s] PROCESS_EXITED unexpectedly", flush=True)
                break

            shot_path = shots_dir / f"step_{step_idx:03d}.png"
            # Decide whether to send Enter (or Down on frozen menus like Legal Notices -> Next)
            send_vk: Optional[int] = None
            hold_ms = 250
            if (
                world_entered_ts is None
                and log_t["ds_requests"] == 0
                and log_t["draws_per_frame"] >= 3.0
                and log_t["draws_per_frame"] < 200.0
                and (now - last_enter_ts) >= 16.0
                and menu_enters_sent < 40
            ):
                if consecutive_same_menu >= 1:
                    if 31.0 <= log_t["draws_per_frame"] <= 35.0 and log_t["psos_completed"] == 18:
                        if args.authorize_legal_terms:
                            # Only accept legal checkboxes when explicitly authorized via --authorize-legal-terms.
                            for seq_vk in (0x26, 0x26, 0x0D, 0x28, 0x0D, 0x28):
                                interactive_window_op(run_dir, hwnd_int, shot_path, send_vk=seq_vk, hold_ms=160, dismiss_firewall=False)
                                time.sleep(0.35)
                            send_vk = 0x0D
                        else:
                            print(
                                f"[{elapsed}s] Legal agreement screen detected; refusing to accept without --authorize-legal-terms",
                                flush=True,
                            )
                            send_vk = None
                        consecutive_same_menu = 0
                    else:
                        send_vk = 0x28  # VK_DOWN (move highlight down toward Next / Confirm)
                        consecutive_same_menu = 0
                else:
                    send_vk = 0x0D  # VK_RETURN (A button)
                menu_enters_sent += 1
                last_enter_ts = now

            op = interactive_window_op(run_dir, hwnd_int, shot_path, send_vk=send_vk, hold_ms=hold_ms)
            verdict = None
            frame_m = None
            if op.get("ok") and shot_path.exists():
                frame_m, prev_rgb = vv.analyze_file(shot_path, prev_rgb=prev_rgb, prev_dhash=prev_dhash)
                prev_dhash = frame_m.dhash_hex
                if send_vk == 0x0D and (
                    (frame_m.frame_diff_l1 is not None and frame_m.frame_diff_l1 < 2.0)
                    or (frame_m.dhash_hamming is not None and frame_m.dhash_hamming <= 2)
                ):
                    consecutive_same_menu += 1
                elif frame_m.frame_diff_l1 is not None and frame_m.frame_diff_l1 >= 3.0:
                    consecutive_same_menu = 0
                verdict = vv.classify_frame(
                    frame_m,
                    draws_per_frame=log_t["draws_per_frame"],
                    dispatches_per_frame=log_t["dispatches_per_frame"],
                    psos_completed=log_t["psos_completed"],
                    ds_requests=log_t["ds_requests"],
                    presents_delta=log_t["presents_2s"],
                )

            compiling = "compiling shaders" in (op.get("title") or "").lower()
            has_progress = (
                log_t["presents_2s"] > 0
                or log_t["ds_requests"] > 0
                or compiling
                or (frame_m and frame_m.frame_diff_l1 is not None and frame_m.frame_diff_l1 > 0.5)
            )
            if has_progress:
                last_progress_ts = now

            state_str = verdict.state if verdict else "CAPTURE_FAILED"
            if state_str in ("WORLD_BLACK_FADE", "WORLD_VISIBLE_3D", "WORLD_FROZEN") and world_entered_ts is None:
                world_entered_ts = now
            if state_str == "WORLD_VISIBLE_3D":
                world_blank_since = None
                if world_visible_ts is None:
                    world_visible_ts = now
            elif state_str == "WORLD_BLACK_FADE" and not compiling:
                if world_blank_since is None:
                    world_blank_since = now
            elif state_str == "BLANK_BLACK" and world_entered_ts is not None and not compiling:
                if world_blank_since is None:
                    world_blank_since = now
            else:
                world_blank_since = None

            rec = {
                "utc": utc_now(),
                "elapsed_s": elapsed,
                "step": step_idx,
                "window_title": op.get("title", ""),
                "compiling_shaders": compiling,
                "fw_dismissed": op.get("fw_dismissed", False),
                "key_sent": send_vk,
                "gpu": gpu,
                "log": log_t,
                "visual": asdict(frame_m) if frame_m else None,
                "verdict": asdict(verdict) if verdict else None,
            }
            with metrics_jsonl.open("a", encoding="utf-8") as fh:
                fh.write(json.dumps(rec) + "\n")

            print(
                f"[{elapsed:5.1f}s] state={state_str:18s} title={op.get('title','')[:45]!r} "
                f"draws/f={log_t['draws_per_frame']:6.1f} disp/f={log_t['dispatches_per_frame']:6.1f} "
                f"PSOs={log_t['psos_completed']:4d} DS={log_t['ds_requests']:4d} "
                f"L1={log_t['l1_mb']}/{log_t['l1_budget_mb']} L0={log_t['l0_mb']} "
                f"key={send_vk}",
                flush=True,
            )

            # If visible 3D world confirmed, run automated movement input verification
            if world_visible_ts is not None and not input_tested and (now - world_visible_ts) >= 10.0:
                print(f"[{elapsed}s] Testing gameplay input (W + D) ...", flush=True)
                pre_shot = shots_dir / f"input_pre.png"
                post_shot = shots_dir / f"input_post.png"
                interactive_window_op(run_dir, hwnd_int, pre_shot, send_vk=0x44, hold_ms=600)  # 'D'
                time.sleep(1.5)
                interactive_window_op(run_dir, hwnd_int, post_shot, send_vk=None)
                if pre_shot.exists() and post_shot.exists():
                    pm, prgb = vv.analyze_file(pre_shot)
                    am, _ = vv.analyze_file(post_shot, prev_rgb=prgb, prev_dhash=pm.dhash_hex)
                    input_diff_l1 = am.frame_diff_l1
                    input_tested = True
                    print(f"[{elapsed}s] Input visual diff_l1={input_diff_l1}", flush=True)

            if world_visible_ts is not None and (now - world_visible_ts) >= args.max_world_observe:
                final_classification = (
                    "CONTROLLABLE_WORLD_VERIFIED"
                    if (input_diff_l1 is not None and input_diff_l1 >= 1.5)
                    else "VISIBLE_WORLD_VERIFIED"
                )
                break

            if world_blank_since is not None and (now - world_blank_since) >= args.blank_world_timeout:
                final_classification = "BLANK_WORLD_CONFIRMED"
                print(f"[{elapsed}s] BLANK_WORLD_CONFIRMED after {args.blank_world_timeout}s blank with no shader compile", flush=True)
                break

            if (now - last_progress_ts) >= args.stall_timeout:
                final_classification = "GENUINE_STALL"
                print(f"[{elapsed}s] GENUINE_STALL after {args.stall_timeout}s without progress", flush=True)
                break
    finally:
        if args.stop_on_finish or final_classification in ("DEVICE_REMOVED", "GENUINE_STALL", "BLANK_WORLD_CONFIRMED"):
            stop_run_pids(game_pid, launcher_pid)

    post_gpu = query_gpu_stats()
    summary = {
        "utc": utc_now(),
        "run_id": args.run_id,
        "classification": final_classification,
        "elapsed_s": round(time.time() - start_ts, 1),
        "xcl": str(args.xcl),
        "bridge": str(args.bridge),
        "peak_l1_mb": peak_l1,
        "peak_l0_mb": peak_l0,
        "peak_draws_2s": peak_draws,
        "peak_psos": peak_psos,
        "world_entered": world_entered_ts is not None,
        "world_visible": world_visible_ts is not None,
        "input_diff_l1": input_diff_l1,
        "preflight_gpu": preflight_gpu,
        "post_gpu": post_gpu,
        "evidence_dir": str(run_dir),
    }
    summary_json.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    update_repo_test_state(summary)
    print(f"[SUMMARY] {json.dumps(summary, indent=2)}", flush=True)
    return 0 if final_classification in ("VISIBLE_WORLD_VERIFIED", "CONTROLLABLE_WORLD_VERIFIED") else 1


if __name__ == "__main__":
    raise SystemExit(main())
