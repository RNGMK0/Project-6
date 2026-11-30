param(
    [Parameter(Mandatory, Position = 0)]
    [string] $Executable,

    [Parameter(Position = 1, ValueFromRemainingArguments)]
    [string[]] $ArgumentList = @()
)

$ErrorActionPreference = 'Stop'
$lockDirectory = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'Project6'
$lockPath = Join-Path $lockDirectory 'gpu-hardware-validation.lock'
[void][IO.Directory]::CreateDirectory($lockDirectory)

try {
    $lease = [IO.File]::Open($lockPath, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite,
        [IO.FileShare]::None)
} catch [IO.IOException] {
    $win32Error = $_.Exception.HResult -band 0xffff
    if ($win32Error -ne 32 -and $win32Error -ne 33) { throw }
    Write-Error -ErrorAction Continue 'The Project 6 GPU lock is held. Retry from an idle test session.'
    exit 75
}

try {
    $LASTEXITCODE = 0
    & $Executable @ArgumentList
    $childExitCode = $LASTEXITCODE
} finally {
    $lease.Dispose()
}
exit $childExitCode
