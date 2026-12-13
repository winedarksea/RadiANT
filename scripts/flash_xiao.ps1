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
    The SAMD11 probe's USB serial number. Default: the bench board.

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
    [string]$Serial = '36356CFE',
    [switch]$Erase,
    [switch]$NoReset
)

$ErrorActionPreference = 'Stop'
$py = 'C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe'
$tool = Join-Path $PSScriptRoot 'flash_xiao.py'
if (-not (Test-Path $HexPath)) { throw "No such hex: $HexPath" }
$hex = (Resolve-Path $HexPath).Path

$args2 = @('--probe', $Serial, 'flash', '--hex', $hex)
if ($Erase) { $args2 += '--erase' }
if ($NoReset) { $args2 += '--no-reset' }
& $py $tool @args2
if ($LASTEXITCODE -ne 0) { throw "flash_xiao.py flash failed ($LASTEXITCODE)" }
