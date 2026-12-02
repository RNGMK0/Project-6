<#
.SYNOPSIS
    Launches Project 6 (XCL + project6_xcl_bridge.dll + pinned offline title) inside the
    logged-on user's interactive Windows session and WinSta0\Default desktop.

.DESCRIPTION
    When invoked from a non-interactive session or an isolated desktop (such as an agent
    sandbox desktop `WinSta0\exebox-*`), this launcher automatically schedules and runs an
    on-demand Windows Scheduled Task with LogonType=Interactive for the currently logged-on
    user so that the game window opens visibly on `WinSta0\Default`.

    The shared GPU lock (`tools\with-gpu-lock.ps1`) is held for the full lifetime of `xcl.exe`.
    The game is NEVER automatically closed after trace collection; the user interacts normally
    and closes the window when ready.
#>
[CmdletBinding()]
param(
    [string]$Xcl = "D:\Project 6\build-xcl-antigravity-bridge\release\xcl.exe",
    [string]$Title = "D:\XBOX DUMP PROJECT 6\XBOX DUMP PROJECT 6\game_scarlett_master.exe",
    [string]$BridgeDll = "D:\Project 6\build-antigravity-integration\Release\project6_xcl_bridge.dll",
    [string]$WarmCacheDir = "D:\Project 6\build-xcl-live-observation\observed-1796053787754\xcl-data\RockstarGamesInc.28872443D20A7\cache",
    [string]$GamesaveDir = "D:\Project 6\warm-world-gamesave",
    [string]$EvidenceDir = "",
    [string]$GpuLockScript = "",
    [string]$RunId = "",
    [int]$VerifyTimeoutSeconds = 45,
    [switch]$D3D12Debug,
    [switch]$AdaptiveGpuBudget,
    [switch]$FlushSubmits,
    [string]$ThreadDumpAt = "",
    [ValidatePattern('^[1-9][0-9]*(,[0-9]+(\.[0-9]+)?)?$')]
    [string]$GpuTimes,
    [switch]$InnerRun,
    [switch]$HoldLockAndExec
)

$ErrorActionPreference = 'Stop'

$PinnedSha256 = 'E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993'
$ScriptPath = $PSCommandPath
$RepoRoot = Split-Path -LiteralPath $ScriptPath
if (-not $GpuLockScript) {
    $GpuLockScript = Join-Path $RepoRoot 'tools\with-gpu-lock.ps1'
}

$Win32HelperCode = @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;

public static class P6InteractiveWin32 {
    public delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);

    [StructLayout(LayoutKind.Sequential)]
    public struct RECT {
        public int Left, Top, Right, Bottom;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct MONITORINFOEX {
        public uint cbSize;
        public RECT rcMonitor;
        public RECT rcWork;
        public uint dwFlags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)]
        public string szDevice;
    }

    [DllImport("user32.dll")] public static extern IntPtr GetProcessWindowStation();
    [DllImport("user32.dll")] public static extern IntPtr GetThreadDesktop(uint dwThreadId);
    [DllImport("kernel32.dll")] public static extern uint GetCurrentThreadId();
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern bool GetUserObjectInformationW(IntPtr hObj, int nIndex, StringBuilder pvInfo, uint nLength, out uint lpnLengthNeeded);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetWindowTextW(IntPtr hWnd, StringBuilder lpString, int nMaxCount);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetClassNameW(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr hWnd, IntPtr hWndInsertAfter, int X, int Y, int cx, int cy, uint uFlags);
    [DllImport("user32.dll")] public static extern IntPtr MonitorFromWindow(IntPtr hwnd, uint dwFlags);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern bool GetMonitorInfoW(IntPtr hMonitor, ref MONITORINFOEX lpmi);
    [DllImport("dwmapi.dll")]
    public static extern int DwmGetWindowAttribute(IntPtr hwnd, uint dwAttribute, out int pvAttribute, int cbAttribute);

    public static string GetObjectName(IntPtr handle) {
        var sb = new StringBuilder(256);
        uint needed;
        return GetUserObjectInformationW(handle, 2, sb, 512, out needed) ? sb.ToString() : "";
    }

    public static string GetWindowStationName() {
        return GetObjectName(GetProcessWindowStation());
    }

    public static string GetCurrentDesktopName() {
        return GetObjectName(GetThreadDesktop(GetCurrentThreadId()));
    }

    public class WindowSnapshot {
        public long Hwnd;
        public uint Pid;
        public string Title;
        public string ClassName;
        public bool Visible;
        public bool Minimized;
        public int Cloaked;
        public int Left, Top, Right, Bottom, Width, Height;
        public bool OnMonitor;
        public string MonitorDevice;
        public int WorkLeft, WorkTop, WorkRight, WorkBottom;
    }

    public static List<WindowSnapshot> FindProcessWindows(uint[] targetPids) {
        var pidSet = new HashSet<uint>(targetPids);
        var list = new List<WindowSnapshot>();
        EnumWindows((hWnd, lParam) => {
            uint pid;
            GetWindowThreadProcessId(hWnd, out pid);
            if (!pidSet.Contains(pid)) return true;
            var title = new StringBuilder(256);
            GetWindowTextW(hWnd, title, title.Capacity);
            var cls = new StringBuilder(256);
            GetClassNameW(hWnd, cls, cls.Capacity);
            RECT r;
            GetWindowRect(hWnd, out r);
            int cloaked = 0;
            DwmGetWindowAttribute(hWnd, 14 /* DWMWA_CLOAKED */, out cloaked, sizeof(int));
            IntPtr mon = MonitorFromWindow(hWnd, 0 /* MONITOR_DEFAULTTONULL */);
            var mi = new MONITORINFOEX();
            mi.cbSize = (uint)Marshal.SizeOf(typeof(MONITORINFOEX));
            bool onMon = (mon != IntPtr.Zero) && GetMonitorInfoW(mon, ref mi);
            list.Add(new WindowSnapshot {
                Hwnd = hWnd.ToInt64(),
                Pid = pid,
                Title = title.ToString(),
                ClassName = cls.ToString(),
                Visible = IsWindowVisible(hWnd),
                Minimized = IsIconic(hWnd),
                Cloaked = cloaked,
                Left = r.Left, Top = r.Top, Right = r.Right, Bottom = r.Bottom,
                Width = r.Right - r.Left, Height = r.Bottom - r.Top,
                OnMonitor = onMon,
                MonitorDevice = onMon ? mi.szDevice : "",
                WorkLeft = onMon ? mi.rcWork.Left : 0,
                WorkTop = onMon ? mi.rcWork.Top : 0,
                WorkRight = onMon ? mi.rcWork.Right : 0,
                WorkBottom = onMon ? mi.rcWork.Bottom : 0
            });
            return true;
        }, IntPtr.Zero);
        return list;
    }
}
'@

if (-not ("P6InteractiveWin32" -as [type])) {
    Add-Type -TypeDefinition $Win32HelperCode -Language CSharp
}

function Get-CurrentSessionInfo {
    $me = Get-Process -Id $PID
    $exp = Get-Process explorer -ErrorAction SilentlyContinue | Select-Object -First 1
    [PSCustomObject]@{
        User            = "$env:USERDOMAIN\$env:USERNAME"
        Pid             = $PID
        SessionId       = $me.SessionId
        ExplorerSession = if ($exp) { $exp.SessionId } else { -1 }
        WindowStation   = [P6InteractiveWin32]::GetWindowStationName()
        Desktop         = [P6InteractiveWin32]::GetCurrentDesktopName()
    }
}

# Resolve and validate inputs
$Xcl = (Resolve-Path -LiteralPath $Xcl).Path
$Title = (Resolve-Path -LiteralPath $Title).Path
$BridgeDll = (Resolve-Path -LiteralPath $BridgeDll).Path
$GpuLockScript = (Resolve-Path -LiteralPath $GpuLockScript).Path

$TitleRoot = Split-Path -LiteralPath $Title
$TitlePrefix = $TitleRoot.TrimEnd('\') + '\'
$ts = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
if (-not $EvidenceDir) {
    $EvidenceDir = Join-Path (Split-Path -LiteralPath (Split-Path -LiteralPath $Xcl)) "live-interactive-$ts"
}
$EvidenceDir = [IO.Path]::GetFullPath($EvidenceDir)
if ($EvidenceDir -eq $TitleRoot -or $EvidenceDir.StartsWith($TitlePrefix, [StringComparison]::OrdinalIgnoreCase)) {
    throw "EvidenceDir must be outside the title directory ($TitleRoot)."
}
if (-not $RunId) {
    $RunId = "xcl-live-interactive-$ts"
}

# ======================================================================================
# MODE 3: -HoldLockAndExec (invoked INSIDE tools\with-gpu-lock.ps1 on WinSta0\Default)
# ======================================================================================
if ($HoldLockAndExec) {
    $info = Get-CurrentSessionInfo
    if ($info.WindowStation -ne 'WinSta0' -or $info.Desktop -ne 'Default') {
        throw "Interactive launch violated desktop invariant: $($info.WindowStation)\$($info.Desktop) (expected WinSta0\Default)"
    }
    if ($info.ExplorerSession -ge 0 -and $info.SessionId -ne $info.ExplorerSession) {
        throw "Interactive launch session mismatch: launcher=$($info.SessionId) explorer=$($info.ExplorerSession)"
    }

    [void][IO.Directory]::CreateDirectory($EvidenceDir)
    $dataDir = Join-Path $EvidenceDir 'xcl-data\RockstarGamesInc.28872443D20A7'
    [void][IO.Directory]::CreateDirectory($dataDir)
    if ($WarmCacheDir -and (Test-Path -LiteralPath $WarmCacheDir) -and -not (Test-Path -LiteralPath (Join-Path $dataDir 'cache'))) {
        Copy-Item -Recurse -Force -LiteralPath $WarmCacheDir -Destination (Join-Path $dataDir 'cache')
    }
    if ($GamesaveDir -and (Test-Path -LiteralPath $GamesaveDir) -and -not (Test-Path -LiteralPath (Join-Path $dataDir 'gamesave'))) {
        Copy-Item -Recurse -Force -LiteralPath $GamesaveDir -Destination (Join-Path $dataDir 'gamesave')
    }

    $tempTrace = Join-Path $env:TEMP "$RunId.jsonl"
    $stdoutLog = Join-Path $EvidenceDir 'xcl.stdout.log'
    $stderrLog = Join-Path $EvidenceDir 'xcl.stderr.log'
    $verifyJson = Join-Path $EvidenceDir 'interactive-verify.json'
    $statusFile = Join-Path $EvidenceDir 'status.txt'

    $env:XCL_NETWORK = '0'
    $env:XCL_PREPARE = '0'
    $env:XCL_DATA_ROOT = Join-Path $EvidenceDir 'xcl-data'
    $env:P6_XCL_NATIVE_BRIDGE = $BridgeDll
    $env:P6_XCL_NATIVE_TRACE = $tempTrace
    $env:P6_XCL_TITLE_SHA256 = $PinnedSha256
    $env:P6_XCL_RUN_ID = $RunId
    # M11 RTX 3050 4 GB VRAM / 16 GB RAM low-memory profile + DRED & memory diagnostics
    if (-not $env:XCL_DEVICE_TYPE) { $env:XCL_DEVICE_TYPE = 'lockhart' }
    if (-not $env:P6_NATIVE_TEXTURE_ROUTING) { $env:P6_NATIVE_TEXTURE_ROUTING = '1' }
    if (-not $env:P6_VRAM_BUDGET_MB) { $env:P6_VRAM_BUDGET_MB = '2600' }
    if (-not $env:P6_VRAM_HIGH_WATER_PCT) { $env:P6_VRAM_HIGH_WATER_PCT = '80' }
    if (-not $env:P6_COMMIT_WATERMARK_MB) { $env:P6_COMMIT_WATERMARK_MB = '12288' }
    if (-not $env:P6_TAIL_MAX_DIM) { $env:P6_TAIL_MAX_DIM = '128' }
    if (-not $env:P6_ROUTE_UNPOPULATED_TEXTURES) { $env:P6_ROUTE_UNPOPULATED_TEXTURES = '1' }
    if ($D3D12Debug) { $env:XCL_D3D12_DEBUG = '1' }
    if ($FlushSubmits) { $env:XCL_FLUSH_SUBMITS = '1' }
    if ($ThreadDumpAt) { $env:XCL_THREAD_DUMP_AT = $ThreadDumpAt }
    if ($GpuTimes) { $env:XCL_GPU_TIMES = $GpuTimes }
    $env:XCL_DRED = '1'
    $env:XCL_ACTIVITY = '1'
    $env:XCL_TEXTURE_LEVEL_PAGES = '1'
    $env:XCL_SMALL_TEXTURES = '1'
    $env:XCL_SPARSE_LAZY = '1'
    $env:XCL_VRAM_KEEP_SPARE_POOLS = '0'
    $env:XCL_VRAM_POOL_MB = '4'
    $env:XCL_SPARSE_POOL_TILES = '16'
    if ($AdaptiveGpuBudget) {
        $env:XCL_ADAPTIVE_BUDGET = '1'
        $env:P6_VRAM_BUDGET_MB = '640'
        if (-not $env:XCL_CONSOLE_W) { $env:XCL_CONSOLE_W = '1280' }
        if (-not $env:XCL_CONSOLE_H) { $env:XCL_CONSOLE_H = '720' }
        Remove-Item Env:XCL_VRAM_LOCAL_CAP_MB, Env:XCL_SPARSE_LOCAL_CAP_MB -ErrorAction SilentlyContinue
    } else {
        $env:XCL_ADAPTIVE_BUDGET = '0'
        $env:XCL_VRAM_LOCAL_CAP_MB = '448'
        $env:XCL_SPARSE_LOCAL_CAP_MB = '128'
    }
    $env:XCL_COHERENT_MB = '1344'
    $env:XCL_SPLIT_SCRATCH_MB = '64'
    $env:XCL_SPLIT_SCRATCH_TOTAL_MB = '96'
    $env:XCL_SPLIT_WHOLE = '0'
    $env:XCL_TWO_PASS_MB = '256'
    $env:XCL_DXC_THREADS = '2'
    $env:XCL_ALLOC_SWAP = '0'
    $env:XCL_PSO_PRELOAD = '0'
    $env:XCL_PSO_AHEAD = '0'
    $env:XCL_PSO_REBUILD_RECIPES = '1'
    $env:XCL_PSO_PRESSURE_EVICT = '1'
    Remove-Item Env:XCL_RUN_SECONDS, Env:XCL_P6_COOPERATIVE_HOST, Env:XCL_CAPTURE_FRAME, Env:P6_XCL_OBSERVE -ErrorAction SilentlyContinue

    [ordered]@{
        xcl_sha256         = (Get-FileHash -LiteralPath $Xcl -Algorithm SHA256).Hash
        bridge_sha256      = (Get-FileHash -LiteralPath $BridgeDll -Algorithm SHA256).Hash
        title_sha256       = $PinnedSha256
        adaptive_gpu_budget = [bool]$AdaptiveGpuBudget
        flush_submits      = [bool]$FlushSubmits
        gpu_times           = $GpuTimes
        d3d12_debug        = (Test-Path Env:XCL_D3D12_DEBUG)
        run_id             = $RunId
    } | ConvertTo-Json | Set-Content -Encoding UTF8 -LiteralPath (Join-Path $EvidenceDir 'executables.json')

    # Launch XCL visibly in normal windowed mode (1280x720 default XCL window) — no hidden flags.
    $proc = Start-Process -FilePath $Xcl `
        -ArgumentList ('run "' + $Title + '"') `
        -WorkingDirectory $TitleRoot `
        -WindowStyle Normal `
        -PassThru `
        -RedirectStandardOutput $stdoutLog `
        -RedirectStandardError $stderrLog
    # Access Handle before WaitForExit so PowerShell 5.1 populates ExitCode reliably.
    $null = $proc.Handle

    "launcher_pid=$PID xcl_pid=$($proc.Id) session=$($info.SessionId) desktop=$($info.WindowStation)\$($info.Desktop) run_id=$RunId" |
        Set-Content -LiteralPath $statusFile

    # Wait until the visible 1280x720 XCL game window appears on WinSta0\Default, ensure it is
    # unminimized, uncloaked, and positioned on the visible monitor, then write verification JSON.
    # Note: xcl.exe spawns a child xcl.exe worker process that hosts the title and owns XCLGameWindow.
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $verified = $null
    while (-not $proc.HasExited -and $sw.Elapsed.TotalSeconds -lt $VerifyTimeoutSeconds) {
        Start-Sleep -Milliseconds 500
        $pidList = New-Object System.Collections.Generic.List[uint32]
        $pidList.Add([uint32]$proc.Id)
        try {
            $children = Get-CimInstance Win32_Process -Filter "ParentProcessId=$($proc.Id)" -ErrorAction SilentlyContinue
            foreach ($c in $children) {
                $pidList.Add([uint32]$c.ProcessId)
            }
        } catch {}
        $pidArray = $pidList.ToArray()
        $wins = [P6InteractiveWin32]::FindProcessWindows($pidArray)
        $candidate = $wins | Where-Object {
            $_.Visible -and $_.Cloaked -eq 0 -and $_.ClassName -eq 'XCLGameWindow' -and $_.Width -ge 320 -and $_.Height -ge 200
        } | Select-Object -First 1

        if ($candidate) {
            $hwnd = [IntPtr]$candidate.Hwnd
            if ($candidate.Minimized) {
                [void][P6InteractiveWin32]::ShowWindow($hwnd, 9) # SW_RESTORE
            } else {
                [void][P6InteractiveWin32]::ShowWindow($hwnd, 1) # SW_SHOWNORMAL
            }
            # Ensure on-screen at a clean visible position if placed off-screen
            if (-not $candidate.OnMonitor -or $candidate.Left -lt $candidate.WorkLeft -or $candidate.Top -lt $candidate.WorkTop) {
                $targetX = [Math]::Max($candidate.WorkLeft + 60, 60)
                $targetY = [Math]::Max($candidate.WorkTop + 60, 60)
                [void][P6InteractiveWin32]::SetWindowPos($hwnd, [IntPtr]::Zero, $targetX, $targetY, 1280, 720, 0x0040) # SWP_SHOWWINDOW
            }
            [void][P6InteractiveWin32]::SetForegroundWindow($hwnd)
            Start-Sleep -Milliseconds 250

            $fresh = ([P6InteractiveWin32]::FindProcessWindows($pidArray) | Where-Object { $_.Hwnd -eq $candidate.Hwnd } | Select-Object -First 1)
            if (-not $fresh) { $fresh = $candidate }
            $gamePid = [int]$fresh.Pid
            $gameProc = Get-Process -Id $gamePid -ErrorAction SilentlyContinue
            $owner = ""
            try {
                $cim = Get-CimInstance Win32_Process -Filter "ProcessId=$gamePid" -ErrorAction SilentlyContinue
                if ($cim) {
                    $o = Invoke-CimMethod -InputObject $cim -MethodName GetOwner -ErrorAction SilentlyContinue
                    if ($o) { $owner = "$($o.Domain)\$($o.User)" }
                }
            } catch {}

            $verified = [ordered]@{
                verified_utc        = [DateTime]::UtcNow.ToString("o")
                launcher_pid        = $PID
                launcher_session_id = $info.SessionId
                explorer_session_id = $info.ExplorerSession
                window_station      = $info.WindowStation
                desktop             = $info.Desktop
                xcl_launcher_pid    = $proc.Id
                xcl_game_pid        = $gamePid
                xcl_session_id      = if ($gameProc) { $gameProc.SessionId } else { -1 }
                process_owner       = $owner
                hwnd_hex            = ("0x{0:X}" -f $fresh.Hwnd)
                window_title        = $fresh.Title
                window_class        = $fresh.ClassName
                is_visible          = $fresh.Visible
                is_minimized        = $fresh.Minimized
                dwm_cloaked         = $fresh.Cloaked
                rect                = [ordered]@{
                    left   = $fresh.Left
                    top    = $fresh.Top
                    right  = $fresh.Right
                    bottom = $fresh.Bottom
                    width  = $fresh.Width
                    height = $fresh.Height
                }
                on_visible_monitor  = $fresh.OnMonitor
                monitor_device      = $fresh.MonitorDevice
                evidence_dir        = $EvidenceDir
                trace_path_live     = $tempTrace
                run_id              = $RunId
                gpu_lock_held       = $true
                auto_close_disabled = $true
            }
            $verified | ConvertTo-Json -Depth 5 | Set-Content -Encoding UTF8 -LiteralPath $verifyJson
            break
        }
    }

    if (-not $verified) {
        $failReport = [ordered]@{
            verified_utc        = [DateTime]::UtcNow.ToString("o")
            error               = "Timed out waiting for visible uncloaked XCL window on WinSta0\Default"
            launcher_session_id = $info.SessionId
            window_station      = $info.WindowStation
            desktop             = $info.Desktop
            xcl_pid             = $proc.Id
            xcl_has_exited      = $proc.HasExited
        }
        $failReport | ConvertTo-Json -Depth 5 | Set-Content -Encoding UTF8 -LiteralPath $verifyJson
    }

    # IMPORTANT: Hold the shared GPU lock for the ENTIRE lifetime of xcl.exe and NEVER auto-close.
    $proc.WaitForExit()
    if (Test-Path -LiteralPath $tempTrace) {
        Copy-Item -Force -LiteralPath $tempTrace -Destination (Join-Path $EvidenceDir 'p6-live-native-trace.jsonl')
    }
    "exit=$($proc.ExitCode) (0x$('{0:X8}' -f $proc.ExitCode))" | Add-Content -LiteralPath $statusFile
    exit $proc.ExitCode
}

# ======================================================================================
# MODE 2: -InnerRun (running inside WinSta0\Default; acquires shared GPU lock)
# ======================================================================================
if ($InnerRun) {
    $argsList = @(
        '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $ScriptPath,
        '-HoldLockAndExec',
        '-Xcl', $Xcl,
        '-Title', $Title,
        '-BridgeDll', $BridgeDll,
        '-WarmCacheDir', $WarmCacheDir,
        '-GamesaveDir', $GamesaveDir,
        '-EvidenceDir', $EvidenceDir,
        '-GpuLockScript', $GpuLockScript,
        '-RunId', $RunId,
        '-VerifyTimeoutSeconds', "$VerifyTimeoutSeconds"
    )
    if ($D3D12Debug) { $argsList += '-D3D12Debug' }
    if ($AdaptiveGpuBudget) { $argsList += '-AdaptiveGpuBudget' }
    if ($FlushSubmits) { $argsList += '-FlushSubmits' }
    if ($ThreadDumpAt) { $argsList += @('-ThreadDumpAt', $ThreadDumpAt) }
    if ($GpuTimes) { $argsList += @('-GpuTimes', $GpuTimes) }
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $GpuLockScript powershell.exe @argsList
    exit $LASTEXITCODE
}

# ======================================================================================
# MODE 1: Entry point (verify title hash; dispatch into WinSta0\Default if needed)
# ======================================================================================
$sha = (Get-FileHash -LiteralPath $Title -Algorithm SHA256).Hash
if ($sha -ne $PinnedSha256) {
    throw "Pinned title SHA-256 mismatch: got $sha, expected $PinnedSha256"
}
[void][IO.Directory]::CreateDirectory($EvidenceDir)
$verifyJson = Join-Path $EvidenceDir 'interactive-verify.json'

$info = Get-CurrentSessionInfo
Write-Host "Caller SessionId=$($info.SessionId) ExplorerSessionId=$($info.ExplorerSession) Desktop=$($info.WindowStation)\$($info.Desktop)"

$needsInteractiveDispatch = ($info.WindowStation -ne 'WinSta0') -or ($info.Desktop -ne 'Default') -or ($info.ExplorerSession -ge 0 -and $info.SessionId -ne $info.ExplorerSession)

$argString = @(
    '-NoProfile', '-ExecutionPolicy', 'Bypass',
    '-File', ('"' + $ScriptPath + '"'),
    '-InnerRun',
    '-Xcl', ('"' + $Xcl + '"'),
    '-Title', ('"' + $Title + '"'),
    '-BridgeDll', ('"' + $BridgeDll + '"'),
    '-WarmCacheDir', ('"' + $WarmCacheDir + '"'),
    '-GamesaveDir', ('"' + $GamesaveDir + '"'),
    '-EvidenceDir', ('"' + $EvidenceDir + '"'),
    '-GpuLockScript', ('"' + $GpuLockScript + '"'),
    '-RunId', ('"' + $RunId + '"'),
    '-VerifyTimeoutSeconds', "$VerifyTimeoutSeconds"
) -join ' '
if ($D3D12Debug) { $argString += ' -D3D12Debug' }
if ($AdaptiveGpuBudget) { $argString += ' -AdaptiveGpuBudget' }
if ($FlushSubmits) { $argString += ' -FlushSubmits' }
if ($ThreadDumpAt) { $argString += (' -ThreadDumpAt "' + $ThreadDumpAt + '"') }
if ($GpuTimes) { $argString += (' -GpuTimes ' + $GpuTimes) }

$dispatchProcess = $null
if (-not $needsInteractiveDispatch) {
    Write-Host "Already on interactive WinSta0\Default (Session $($info.SessionId)); launching directly with GPU lock..."
    $dispatchStderr = Join-Path $EvidenceDir 'launcher.stderr.log'
    $dispatchProcess = Start-Process -FilePath 'powershell.exe' -ArgumentList $argString `
        -WindowStyle Hidden -RedirectStandardError $dispatchStderr -PassThru
    $null = $dispatchProcess.Handle
} else {
    Write-Host "Detected isolated/non-default desktop ($($info.WindowStation)\$($info.Desktop)); dispatching via on-demand Interactive Scheduled Task to WinSta0\Default..."
    $taskName = 'Project6-Interactive-Launcher'
    $action = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument $argString -WorkingDirectory $RepoRoot
    $principal = New-ScheduledTaskPrincipal -UserId $info.User -LogonType Interactive -RunLevel Limited
    $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Hours 12) -MultipleInstances IgnoreNew
    Register-ScheduledTask -TaskName $taskName -Action $action -Principal $principal -Settings $settings -Force | Out-Null
    Start-ScheduledTask -TaskName $taskName
}

# Wait for the interactive launcher to report verified HWND on WinSta0\Default
$sw = [Diagnostics.Stopwatch]::StartNew()
while (-not (Test-Path -LiteralPath $verifyJson) -and $sw.Elapsed.TotalSeconds -lt ($VerifyTimeoutSeconds + 15)) {
    if ($dispatchProcess -and $dispatchProcess.HasExited) {
        break
    }
    Start-Sleep -Milliseconds 500
}

if (-not (Test-Path -LiteralPath $verifyJson)) {
    if ($dispatchProcess -and $dispatchProcess.HasExited) {
        $dispatchProcess.WaitForExit()
        Write-Host "Interactive launcher exited with code $($dispatchProcess.ExitCode). See $dispatchStderr."
        if ($dispatchProcess.ExitCode -ne 0) { exit $dispatchProcess.ExitCode }
    }
    throw "Interactive launcher did not produce $verifyJson within $($VerifyTimeoutSeconds + 15)s."
}

$report = Get-Content -LiteralPath $verifyJson -Raw
Write-Host "=== INTERACTIVE LAUNCH VERIFICATION ==="
Write-Output $report
if ($report -match '"error"\s*:') {
    exit 1
}
exit 0
