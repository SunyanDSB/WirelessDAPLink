#requires -Version 5.1
<#
.SYNOPSIS
    Give the WirelessDAPLink USB serial ports distinguishable FriendlyNames.

.DESCRIPTION
    Windows shows every CDC child as "USB 串行设备 (COMx)". The USB interface
    strings (Config / Channel1..5 / Log) are visible as BusReportedDeviceDesc
    but not as the FriendlyName, so Device Manager and most terminal tools look
    identical.

    This script sets the per-instance FriendlyName, for example:
        WL Config (COM52)
        WL Channel1 (COM51)
        WL Log (COM48)

    It also names the WinUSB children:
        WL CMSIS-DAP
        WL Reset

    Requires administrator rights (writes under HKLM\SYSTEM\CurrentControlSet).
    Re-run after a PID change or when COM numbers are reassigned.

.PARAMETER Log
    Optional log file; used when the script relaunches itself elevated.
#>
[CmdletBinding()]
param(
    [string]$Log
)

$ErrorActionPreference = 'Stop'

function Write-Result {
    param([string]$Text)
    Write-Host $Text
    if ($Log) {
        Add-Content -LiteralPath $Log -Value $Text -Encoding UTF8
    }
}

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)

if (-not $isAdmin) {
    $logPath = if ($Log) { $Log } else { Join-Path $env:TEMP 'wl_rename_ports.log' }
    if (Test-Path -LiteralPath $logPath) { Remove-Item -LiteralPath $logPath -Force }
    Write-Host "Requesting administrator rights (UAC)..."
    $args = @(
        '-NoProfile',
        '-ExecutionPolicy', 'Bypass',
        '-File', "`"$PSCommandPath`"",
        '-Log', "`"$logPath`""
    )
    Start-Process -FilePath 'powershell.exe' -Verb RunAs -Wait -ArgumentList $args
    if (Test-Path -LiteralPath $logPath) {
        Get-Content -LiteralPath $logPath -Encoding UTF8
    }
    exit
}

$base = 'HKLM:\SYSTEM\CurrentControlSet\Enum\USB'
$miRoles = @{
    'MI_00' = 'Config'
    'MI_02' = 'Channel1'
    'MI_04' = 'Channel2'
    'MI_06' = 'Channel3'
    'MI_08' = 'Channel4'
    'MI_0A' = 'Channel5'
    'MI_0C' = 'CMSIS-DAP'
    'MI_0D' = 'Log'
    'MI_0F' = 'Reset'
}

$changed = 0

Get-ChildItem -Path $base -ErrorAction SilentlyContinue |
    Where-Object { $_.PSChildName -like 'VID_1209&PID_*&MI_*' } |
    ForEach-Object {
        $miName = $_.PSChildName
        $mi = ($miName -split '&')[-1]
        $role = $miRoles[$mi]
        if (-not $role) { return }

        Get-ChildItem -Path $_.PSPath -ErrorAction SilentlyContinue | ForEach-Object {
            $instKey = $_.PSPath
            $instName = $_.PSChildName
            $instanceId = "USB\$miName\$instName"

            $busDesc = $null
            try {
                $busDesc = (Get-PnpDeviceProperty -InstanceId $instanceId `
                        -KeyName 'DEVPKEY_Device_BusReportedDeviceDesc' -ErrorAction Stop).Data
            } catch { }

            if ($busDesc -and $busDesc -match '^(Config|Channel[1-5]|Log)$') {
                $role = $busDesc
            }

            $port = $null
            try {
                $params = Get-ItemProperty -Path (Join-Path $instKey 'Device Parameters') `
                    -Name PortName -ErrorAction Stop
                $port = $params.PortName
            } catch { }

            $newName = if ($port) { "WL $role ($port)" } else { "WL $role" }

            $oldName = $null
            try {
                $oldName = (Get-ItemProperty -Path $instKey -Name FriendlyName -ErrorAction Stop).FriendlyName
            } catch { }

            if ($oldName -ne $newName) {
                New-ItemProperty -Path $instKey -Name FriendlyName -Value $newName `
                    -PropertyType String -Force | Out-Null
                Write-Result ("{0}: '{1}' -> '{2}'" -f $instanceId, $oldName, $newName)
                $changed++
            } else {
                Write-Result ("{0}: already '{1}'" -f $instanceId, $newName)
            }
        }
    }

Write-Result ("Done. {0} device(s) updated." -f $changed)
