param(
    [Parameter(Mandatory)][string]$Xcl,
    [Parameter(Mandatory)][string]$Title,
    [Parameter(Mandatory)][string]$EvidenceDir,
    [switch]$Observe,
    [ValidateRange(0, 100000)][int]$CaptureWork = 0
)

$ErrorActionPreference = 'Stop'
$Xcl = (Resolve-Path -LiteralPath $Xcl).Path
$Title = (Resolve-Path -LiteralPath $Title).Path
$EvidenceDir = [IO.Path]::GetFullPath($EvidenceDir)
$root = Split-Path -LiteralPath $Title
$titlePrefix = $root.TrimEnd('\') + '\'
if ($EvidenceDir -eq $root -or $EvidenceDir.StartsWith($titlePrefix, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Choose a local evidence directory outside the title directory.'
}
if (Test-Path -LiteralPath $EvidenceDir) {
    throw 'Choose a fresh evidence directory for this run.'
}

$sha = (Get-FileHash -LiteralPath $Title -Algorithm SHA256).Hash
if ($sha -ne 'E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993') {
    throw "Pinned title hash mismatch ($sha)"
}

[void][IO.Directory]::CreateDirectory($EvidenceDir)
$env:XCL_NETWORK = '0'
$env:XCL_PREPARE = '0'
$env:XCL_DATA_ROOT = Join-Path $EvidenceDir 'xcl-data'
$env:P6_XCL_OBSERVE = if ($Observe) { '1' } else { '0' }
Remove-Item Env:XCL_RUN_SECONDS, Env:XCL_P6_COOPERATIVE_HOST, Env:XCL_CAPTURE_FRAME -ErrorAction SilentlyContinue
if ($CaptureWork -gt 0) { $env:XCL_CAPTURE_FRAME = "$CaptureWork" }

$status = Join-Path $EvidenceDir 'status.txt'
$launch = @{
    FilePath = $Xcl
    ArgumentList = 'run "' + $Title + '"'
    WorkingDirectory = $root
    NoNewWindow = $true
    PassThru = $true
    RedirectStandardOutput = Join-Path $EvidenceDir 'xcl.stdout.log'
    RedirectStandardError = Join-Path $EvidenceDir 'xcl.stderr.log'
}
$process = Start-Process @launch
"launcher_pid=$($process.Id) sha=$sha observed=$Observe capture_work=$CaptureWork" | Set-Content -LiteralPath $status
$process.WaitForExit()
$code = $process.ExitCode
"exit=$code (0x$('{0:X8}' -f $code))" | Add-Content -LiteralPath $status
exit $code
