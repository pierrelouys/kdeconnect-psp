param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^[0-9]+-[0-9]+$')]
    [string]$BusId
)

$ErrorActionPreference = 'Stop'

function Resolve-Usbipd {
    $cmd = Get-Command usbipd.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $candidates = @(
        (Join-Path $env:ProgramFiles 'usbipd-win\usbipd.exe'),
        (Join-Path ${env:ProgramFiles(x86)} 'usbipd-win\usbipd.exe'),
        (Join-Path $env:LOCALAPPDATA 'Programs\usbipd-win\usbipd.exe')
    )
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path -LiteralPath $candidate -PathType Leaf)) { return $candidate }
    }
    throw 'usbipd.exe was not found. Install usbipd-win, close and reopen PowerShell, then retry.'
}

$usbipd = Resolve-Usbipd
Write-Host "Using usbipd at $usbipd"
$rows = & $usbipd list
if ($LASTEXITCODE -ne 0) {
    throw "usbipd list failed with exit code $LASTEXITCODE"
}
$row = $rows | Where-Object { $_ -match "^\s*$([regex]::Escape($BusId))\s" } | Select-Object -First 1
if (-not $row) {
    throw "USB BUSID $BusId disappeared from usbipd list."
}

if ($row -match '\bNot shared\b') {
    Write-Host "Binding PSP USB device $BusId..."
    & $usbipd bind --busid $BusId
    if ($LASTEXITCODE -ne 0) {
        throw "usbipd bind failed with exit code $LASTEXITCODE"
    }
}

if ($row -match '\bAttached\b') {
    Write-Host "PSP USB device $BusId is already attached according to usbipd."
    exit 0
}

Write-Host "Attaching PSP USB device $BusId to WSL (auto-reattach enabled)..."
& $usbipd attach --wsl --busid $BusId
if ($LASTEXITCODE -ne 0) {
    throw "usbipd attach failed with exit code $LASTEXITCODE"
}
Write-Host 'PSP USB device attached to WSL.'
exit 0
