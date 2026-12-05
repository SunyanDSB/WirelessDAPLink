#requires -Version 5.1
<#
.SYNOPSIS
    Configure the RP2040 project if needed, then build it.

.DESCRIPTION
    Used by the "Compile Project" VS Code task so the extension's Compile
    button also works after build/ was deleted. Configuration only runs when
    build/CMakeCache.txt is missing.

.PARAMETER Source
    Project directory (default: current directory).

.PARAMETER Build
    Build directory (default: build, relative to Source).
#>
[CmdletBinding()]
param(
    [string]$Source = ".",
    [string]$Build = "build"
)

$ErrorActionPreference = 'Stop'

function Resolve-Tool {
    param([string]$Name, [string]$Fallback)
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    if (Test-Path -LiteralPath $Fallback) { return $Fallback }
    throw "找不到 $Name，请把它加入 PATH"
}

$cmake = Resolve-Tool -Name 'cmake' -Fallback 'C:\Program Files\CMake\bin\cmake.exe'

if (-not [System.IO.Path]::IsPathRooted($Build)) {
    $Build = Join-Path $Source $Build
}

$cache = Join-Path $Build 'CMakeCache.txt'
if (-not (Test-Path -LiteralPath $cache)) {
    Write-Host "配置: $Source -> $Build"
    & $cmake -S $Source -B $Build -G Ninja
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

& $cmake --build $Build -j
exit $LASTEXITCODE
