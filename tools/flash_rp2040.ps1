#requires -Version 5.1
<#
.SYNOPSIS
    Flash an RP2040 over USB without pressing BOOTSEL.

.DESCRIPTION
    Two paths are supported:
      1. Device running the dev firmware: touch the log CDC at 1200 baud,
         which resets it into BOOTSEL mode.
      2. Device already in BOOTSEL: the RPI-RP2 volume is used directly.

    Then the .uf2 is copied to the RPI-RP2 volume and the script waits for
    the device to reboot.

.PARAMETER File
    Path to the .uf2 file (build/wireless_daplink_rp2040.uf2).

.PARAMETER Port
    Optional COM port of the log CDC, e.g. COM7. If omitted, the script
    looks for VID_1209&PID_0001.

.PARAMETER TimeoutSec
    Seconds to wait for the BOOTSEL volume to appear/reboot.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\flash_rp2040.ps1 `
        -File firmware\rp2040\build\wireless_daplink_rp2040.uf2
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$File,

    [string]$Port,

    [int]$TimeoutSec = 20
)

$ErrorActionPreference = 'Stop'

function Find-BootselVolume {
    Get-CimInstance Win32_LogicalDisk |
        Where-Object { $_.VolumeName -eq 'RPI-RP2' } |
        Select-Object -First 1
}

function Find-DevCdcPort {
    $dev = Get-CimInstance Win32_PnPEntity |
        Where-Object {
            $_.PNPDeviceID -match 'VID_1209&PID_0001' -and
            $_.Name -match '\(COM(\d+)\)'
        } |
        Select-Object -First 1

    if ($dev -and $dev.Name -match '\(COM(\d+)\)') {
        return "COM$($Matches[1])"
    }
    return $null
}

function Touch-1200 {
    param([string]$ComPort)

    Write-Host "Resetting $ComPort at 1200 baud..."
    $openError = $null
    $sp = [System.IO.Ports.SerialPort]::new(
        $ComPort, 1200,
        [System.IO.Ports.Parity]::None, 8,
        [System.IO.Ports.StopBits]::One)
    try {
        # The device resets as soon as SET_LINE_CODING arrives, so Open()
        # may fail because the port disappeared mid-call. That is expected.
        $sp.Open()
    } catch {
        $openError = $_
    } finally {
        Start-Sleep -Milliseconds 200
        try { if ($sp.IsOpen) { $sp.Close() } } catch { }
        $sp.Dispose()
    }
    return $openError
}

$File = (Resolve-Path -LiteralPath $File).Path
if ([System.IO.Path]::GetExtension($File) -ne '.uf2') {
    throw "Only .uf2 files are supported: $File"
}

$vol = Find-BootselVolume
if (-not $vol) {
    $com = if ($Port) { $Port } else { Find-DevCdcPort }
    if (-not $com) {
        throw @"
No device found.
- If the board is running the app, make sure the log CDC is enumerated.
- If this is the first flash of a blank chip, hold BOOTSEL while plugging in.
"@
    }

    $touchError = $null
    try {
        $touchError = Touch-1200 -ComPort $com
    } catch {
        $touchError = $_
    }

    for ($i = 0; $i -lt ($TimeoutSec * 10) -and -not $vol; $i++) {
        Start-Sleep -Milliseconds 100
        $vol = Find-BootselVolume
    }
}

if (-not $vol) {
    $detail = if ($touchError) { " Touch error: $($touchError.Exception.Message)" } else { "" }
    throw "BOOTSEL volume (RPI-RP2) did not appear within $TimeoutSec s.$detail"
}

$dest = "$($vol.DeviceID)\"
Write-Host "Copying $(Split-Path -Leaf $File) to $dest"
Copy-Item -LiteralPath $File -Destination $dest -Force

for ($i = 0; $i -lt 100; $i++) {
    Start-Sleep -Milliseconds 100
    if (-not (Find-BootselVolume)) { break }
}

Write-Host "Done."
