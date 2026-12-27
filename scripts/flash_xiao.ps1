# SPDX-License-Identifier: Apache-2.0

<#
.SYNOPSIS
    Flash a hex onto a Seeed XIAO nRF54LM20A through its SAMD11 debugger.

.DESCRIPTION
    A thin wrapper around scripts/flash_xiao.py, which does the work through
    pyOCD. The NCS toolchain ships no OpenOCD and pyOCD has no nRF54LM20A
    target, so the script writes RRAM itself (see docs/gotchas.md, section
    xiao-nrf54lm20a).

    A new board ships an APPROTECT-locked demo. Pass -Erase once to unlock it;
    that is a full chip erase, so it also wipes any Matter fabric or settings.

    ASCII only: Windows PowerShell 5.1 reads .ps1 as ANSI without a BOM.

.PARAMETER HexPath
    The Intel hex to program. For a Matter release build that is merged.hex.

.PARAMETER Serial
    The SAMD11 probe's USB serial number. Default: the one XIAO attached; with
    none or several the script stops, and with several it lists their serials.

.PARAMETER Erase
    CTRL-AP ERASEALL before programming: all of RRAM and UICR. Needed once on
    a factory-locked board.

.PARAMETER NoReset
    Leave the core halted after programming.

.EXAMPLE
    .\scripts\flash_xiao.ps1 dist\radiant_dongle_xiao_nrf54lm20a.hex
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true, Position = 0)][string]$HexPath,
    [string]$Serial,
    [switch]$Erase,
    [switch]$NoReset
)

$ErrorActionPreference = 'Stop'
$tool = Join-Path $PSScriptRoot 'flash_xiao.py'
if (-not (Test-Path $HexPath)) { throw "No such hex: $HexPath" }
$hex = (Resolve-Path $HexPath).Path

if (-not $Serial) {
    # 2886:0068 is this board's debugger. The \MI_nn children have no serial.
    $found = @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | ForEach-Object {
        if ($_.InstanceId -match '^USB\\VID_2886&PID_0068\\([^\\&]+)$') { $Matches[1] }
    })
    if ($found.Count -eq 0) { throw 'No XIAO nRF54LM20A found. Plug it in, or name it with -Serial.' }
    if ($found.Count -gt 1) { throw "Several XIAOs found: $($found -join ', '). Pick one with -Serial." }
    $Serial = $found[0]
    Write-Host "XIAO $Serial"
}

# The toolchain's Python has pyOCD.
. (Join-Path $PSScriptRoot 'env.ps1')

$args2 = @('--probe', $Serial, 'flash', '--hex', $hex)
if ($Erase) { $args2 += '--erase' }
if ($NoReset) { $args2 += '--no-reset' }
& python $tool @args2
if ($LASTEXITCODE -ne 0) { throw "flash_xiao.py flash failed ($LASTEXITCODE)" }
