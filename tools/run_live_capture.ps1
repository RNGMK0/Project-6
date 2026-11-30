param(
    [Parameter(Mandatory)][string]$EvidenceDir,
    [ValidateRange(0, 86400)][int]$Seconds = 0,
    [string]$Xcl = 'D:\Project 6\xcl-upstream-d52ff48\target\release\xcl.exe',
    [string]$Title = 'D:\XBOX DUMP PROJECT 6\XBOX DUMP PROJECT 6\game_scarlett_master.exe',
    [string]$HostDll = 'D:\Project 6\rhi-cooperative-host\build-cooperative\Release\project6_cooperative_host.dll'
)
$ErrorActionPreference = 'Stop'
$expected = 'E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993'
$sha = (Get-FileHash -LiteralPath $Title -Algorithm SHA256).Hash
if ($sha -ne $expected) { throw "Pinned title hash mismatch: $sha" }
foreach ($path in @($Xcl, $HostDll)) {
    if (-not (Test-Path -LiteralPath $path)) { throw "Missing capture input: $path" }
}
[void][IO.Directory]::CreateDirectory($EvidenceDir)
$trace = Join-Path $EvidenceDir 'renderer-trace-live.jsonl'
$log = Join-Path $EvidenceDir 'p6-cooperative-host.log'
$env:XCL_NETWORK = '0'
$env:XCL_PREPARE = '0'
if ($Seconds -gt 0) {
    $env:XCL_RUN_SECONDS = "$Seconds"
} else {
    Remove-Item Env:XCL_RUN_SECONDS -ErrorAction SilentlyContinue
}
$env:XCL_DATA_ROOT = Join-Path $EvidenceDir 'xcl-data'
$env:XCL_P6_COOPERATIVE_HOST = $HostDll
$env:P6_COOPERATIVE_TRACE = $trace
$env:P6_COOPERATIVE_LOG = $log
$env:P6_COOPERATIVE_CAPTURE_ID = 'capture-live-0001'
$env:P6_COOPERATIVE_HARDWARE = '0'
$root = Split-Path -LiteralPath $Title
$stdout = Join-Path $EvidenceDir 'xcl.stdout.log'
$stderr = Join-Path $EvidenceDir 'xcl.stderr.log'
$arguments = 'run "' + $Title + '"'
$process = Start-Process -FilePath $Xcl -ArgumentList $arguments -WorkingDirectory $root -NoNewWindow -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
"pid=$($process.Id) sha=$sha title=$Title" | Set-Content -LiteralPath (Join-Path $EvidenceDir 'status.txt')
$process.WaitForExit()
$exit = $process.ExitCode
"exit=$exit (0x$('{0:X8}' -f $exit))" | Add-Content -LiteralPath (Join-Path $EvidenceDir 'status.txt')
exit $exit
