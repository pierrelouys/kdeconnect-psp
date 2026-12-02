#!/usr/bin/env bash
# WSL2 helper: make the PSP (USB 054c:01c9) visible inside WSL via usbipd-win.
# Sourced by test-psplink.sh. Needs die/say/warn and SCRIPT_DIR to be defined.
is_wsl() {
    [[ -r /proc/sys/kernel/osrelease ]] && grep -qiE 'microsoft|wsl' /proc/sys/kernel/osrelease
}

psp_usb_visible_in_linux() {
    local root="${PSP_USB_SYSFS_ROOT:-/sys/bus/usb/devices}" dev vendor product
    [[ -d "$root" ]] || return 1
    for dev in "$root"/*; do
        [[ -r "$dev/idVendor" && -r "$dev/idProduct" ]] || continue
        vendor="$(tr '[:upper:]' '[:lower:]' < "$dev/idVendor" | tr -d '[:space:]')"
        product="$(tr '[:upper:]' '[:lower:]' < "$dev/idProduct" | tr -d '[:space:]')"
        if [[ "$vendor:$product" == "054c:01c9" ]]; then
            return 0
        fi
    done
    return 1
}

ensure_wsl_psp_attached() {
    local powershell output row busid state win_script attach_script ps1_path attempt

    is_wsl || return 0
    if psp_usb_visible_in_linux; then
        say "PSP Type-B USB device is visible inside WSL (054c:01c9)."
        return 0
    fi

    powershell="${POWERSHELL_BIN:-powershell.exe}"
    command -v "$powershell" >/dev/null 2>&1 || die "WSL cannot see the PSP USB device, and $powershell is unavailable. Install usbipd-win on Windows, then run this script again."

    say "WSL detected: checking Windows USB passthrough (usbipd-win)."
    # Do not assume usbipd-win is already installed or that this PowerShell
    # process inherited its updated PATH. Resolve the executable explicitly;
    # when missing, offer the official interactive winget installation.
    if ! output="$("$powershell" -NoProfile -ExecutionPolicy Bypass -Command '
$ErrorActionPreference = "Stop"
function Find-Usbipd {
    $cmd = Get-Command usbipd.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $candidates = @(
        (Join-Path $env:ProgramFiles "usbipd-win\usbipd.exe"),
        (Join-Path ${env:ProgramFiles(x86)} "usbipd-win\usbipd.exe"),
        (Join-Path $env:LOCALAPPDATA "Programs\usbipd-win\usbipd.exe")
    )
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path -LiteralPath $candidate -PathType Leaf)) { return $candidate }
    }
    return $null
}
$usbipd = Find-Usbipd
if (-not $usbipd) {
    $winget = Get-Command winget.exe -ErrorAction SilentlyContinue
    if (-not $winget) {
        Write-Error "usbipd-win is not installed and winget is unavailable. Install it from https://github.com/dorssel/usbipd-win/releases, then rerun this script."
        exit 127
    }
    Write-Host "[setup] usbipd-win is missing. Installing the official package with winget; approve any installer/UAC prompts..."
    & $winget.Source install --interactive --exact dorssel.usbipd-win
    if ($LASTEXITCODE -ne 0) {
        Write-Error "winget could not install usbipd-win (exit $LASTEXITCODE). Install it manually from https://github.com/dorssel/usbipd-win/releases."
        exit $LASTEXITCODE
    }
    $usbipd = Find-Usbipd
}
if (-not $usbipd) {
    Write-Error "usbipd-win installation finished, but usbipd.exe is still not on PATH or in its standard install directory. Close/reopen Windows terminals and rerun this script."
    exit 127
}
Write-Host "[setup] Using usbipd at $usbipd"
& $usbipd list
exit $LASTEXITCODE
' 2>&1)"; then
        printf '%s\n' "$output" >&2
        die "Could not run usbipd. The diagnostic above explains whether installation failed or the Windows USBIPD service/tool is unavailable."
    fi
    output="$(printf '%s\n' "$output" | tr -d '\r')"
    # Only a row with a real BUSID counts: a saved (persisted) entry for a PSP that is not plugged in has none.
    row="$(printf '%s\n' "$output" | awk 'tolower($0) ~ /054c:01c9|psp type b|sony psp/ { for (i=1; i<=NF; i++) if ($i ~ /^[0-9]+-[0-9]+$/) { print; exit } }')"
    if [[ -z "$row" ]]; then
        printf '%s\n' "$output" >&2
        if grep -qiE '054c:01c9|psp type b|sony psp' <<< "$output"; then
            die "usbipd only lists a saved PSP entry with no BUSID, so the PSP is not connected right now. Start PSPLINK on the PSP, connect the USB cable, and retry."
        fi
        die "Windows usbipd does not list a PSP Type-B device (054c:01c9). Make sure the PSP is running PSPLink, install the PSP Type-B libusb-win32 driver with Zadig as described in the PSPDEV WSL guide, reconnect it, then rerun this script."
    fi

    busid="$(awk '{ for (i=1; i<=NF; i++) if ($i ~ /^[0-9]+-[0-9]+$/) { print $i; exit } }' <<< "$row")"
    [[ -n "$busid" ]] || { printf '%s\n' "$row" >&2; die "Found a PSP row in usbipd output but could not parse its BUSID."; }
    if grep -qiE '\bNot shared\b' <<< "$row"; then
        state="Not shared"
    elif grep -qiE '\bAttached\b' <<< "$row"; then
        state="Attached"
    elif grep -qiE '\bShared\b' <<< "$row"; then
        state="Shared"
    else
        state="Unknown"
    fi

    if [[ "$state" == "Attached" ]]; then
        warn "usbipd reports $busid as attached, but Linux cannot see it yet. Checking WSL USB/IP visibility..."
    else
        say "PSP found in Windows as BUSID $busid ($state). Requesting Windows elevation to attach it to WSL."
    fi

    ps1_path="$SCRIPT_DIR/attach-psp-wsl.ps1"
    [[ -f "$ps1_path" ]] || die "Missing WSL helper: $ps1_path"
    command -v wslpath >/dev/null 2>&1 || die "wslpath is required to invoke the WSL USB attach helper."
    win_script="$(wslpath -w "$ps1_path")"
    # The helper is run in one elevated PowerShell process so first-time bind
    # and attach need only one UAC confirmation.
    attach_script="$(cat <<PSCMD
\$argLine = '-NoProfile -ExecutionPolicy Bypass -File "$win_script" -BusId $busid'
\$p = Start-Process -FilePath 'powershell.exe' -ArgumentList \$argLine -Verb RunAs -Wait -PassThru
exit \$p.ExitCode
PSCMD
)"
    if ! "$powershell" -NoProfile -Command "$attach_script"; then
        die "Windows refused or failed to attach PSP BUSID $busid. See the elevated PowerShell error and usbipd list output."
    fi

    for attempt in $(seq 1 20); do
        if psp_usb_visible_in_linux; then
            say "PSP USB passthrough is now visible inside WSL."
            return 0
        fi
        sleep 1
    done

    printf '%s\n' "$output" >&2
    die "usbipd attach returned, but WSL still cannot see 054c:01c9. Check that usbipd shows Attached and that this WSL2 distro has USB/IP support."
}

