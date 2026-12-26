# SPDX-License-Identifier: Apache-2.0

<#
.SYNOPSIS
    Flash the ANT+ sensor simulator onto an nRF54L15 DK through J-Link.

.DESCRIPTION
    The nRF54L15 DK has neither a UF2 bootloader nor a working mass-storage
    drag-and-drop path: copying a hex to the JLINK volume is rejected with
    "The currently active SWD interface does not support MSD drag and drop".
    That is harmless, but it is not a route to a flashed board. J-Link Commander
    is.

    The first line of the script it generates is the whole trick.
    `exec DisableAutoUpdateFW` stops J-Link from trying to upgrade the onboard
    debugger's firmware. V9.66 carries newer OB firmware than these probes ship
    with and attempts the upgrade on every single connect; the upgrade fails at
    "Communication timeout. Emulator did not re-enumerate" every time and leaves
    the probe stuck in its bootloader (VID_1366&PID_0101) until it is physically
    replugged. Without that line this script does not flash a board, it breaks
    one.

    nRF54L15_M33 is the application core. nRF54L15_RV32 is the flexible
    peripheral processor, and pointing this at it silently programs the wrong
    target.

    ASCII only: Windows PowerShell 5.1 reads .ps1 as ANSI without a BOM, so an
    em-dash in this file is a parse error rather than a typo.

.PARAMETER HexPath
    Image to flash. Defaults to the newest merged.hex under build\sim*.

.PARAMETER JLinkExe
    Path to JLink.exe.

.PARAMETER Device
    J-Link device name. The application core unless you know otherwise.

.PARAMETER Speed
    SWD clock in kHz.

.PARAMETER ReadbackPath
    Instead of flashing, save the whole application-core flash (nRF54L15:
    1524 KB of RRAM from 0x0) to this .bin, behind the same guard, and leave
    the board running. Restore it later with -HexPath <that .bin>: a .bin is
    programmed at address 0 (loadbin). Take one before borrowing a board whose
    image is not on disk.

.PARAMETER ReadbackBytes
    How much to save with -ReadbackPath. Default 0x17D000 (nRF54L15 RRAM).

.PARAMETER BaseAddress
    Flash start for -ReadbackPath and for programming a .bin. Default 0x0.
    The nRF5340 network core's flash starts at 0x01000000: with
    -Device nRF5340_xxAA_NET pass -BaseAddress 0x01000000, or the readback
    silently returns the application core's flash.

.PARAMETER Serial
    Probe serial number, for when more than one J-Link is attached. With two
    DKs on the bench J-Link cannot choose and fails every command with
    "Cannot connect to the probe/programmer" - which reads like a dead probe
    and is not one. Get-PnpDevice shows the serials as the tail of the
    VID_1366 composite-device InstanceIds.

.EXAMPLE
    .\scripts\flash_sim_jlink.ps1
    .\scripts\flash_sim_jlink.ps1 -HexPath build\sim_l15\merged.hex
    .\scripts\flash_sim_jlink.ps1 -HexPath build\l15dbg\merged.hex -Serial 001057737173
    .\scripts\flash_sim_jlink.ps1 -ReadbackPath build\l15_backup.bin -Serial 1057737173
    .\scripts\flash_sim_jlink.ps1 -HexPath build\l15_backup.bin -Serial 1057737173

.NOTES
    Afterwards the simulator logs on the DK's first VCOM (COM7 here) and
    transmits on the ANT+ network. Point tools\ant_verify.py at the dongle
    under test, not at this board - a board cannot hear itself.
#>
[CmdletBinding()]
param(
    [string]$HexPath,
    [string]$JLinkExe = 'C:\Program Files\SEGGER\JLink_V966\JLink.exe',
    [string]$Device = 'nRF54L15_M33',
    [int]$Speed = 4000,
    [string]$Serial,
    [switch]$Erase,
    [string]$ReadbackPath,
    [int]$ReadbackBytes = 0x17D000,
    [int]$BaseAddress = 0
)

$ErrorActionPreference = 'Stop'

if ($ReadbackPath) {
    if ($HexPath -or $Erase) {
        throw "-ReadbackPath reads the board; it takes neither -HexPath nor -Erase."
    }
    # A second attempt would save the bench image that the first one flashed.
    if (Test-Path -LiteralPath $ReadbackPath) {
        throw "$ReadbackPath exists and is not overwritten: it may be the only copy of what the board held."
    }
} elseif (-not $HexPath) {
    # sysbuild writes merged.hex at the top of the build directory and
    # zephyr.hex one level further in. merged.hex is the one to program: it
    # carries every image sysbuild produced, not just the application.
    $buildRoot = Join-Path $PSScriptRoot '..\build'
    $candidate = Get-ChildItem -Path $buildRoot -Filter merged.hex -Recurse -File -ErrorAction SilentlyContinue |
        Where-Object { $_.DirectoryName -match 'sim' } |
        Sort-Object LastWriteTime -Descending |
        Select-Object -First 1

    if (-not $candidate) {
        throw @"
No merged.hex found under $buildRoot for a sim build. Build first:

  . .\scripts\env.ps1 -NcsVersion v3.2.4
  Push-Location C:\ncs\v3.2.4
  west -z C:\ncs\v3.2.4\zephyr build -s <repo>\sim -d <repo>\build\sim_l15 ``
       -b nrf54l15dk/nrf54l15/cpuapp --sysbuild -p always
  Pop-Location
"@
    }

    $HexPath = $candidate.FullName
    Write-Host "Using newest image: $HexPath"
}

if (-not $ReadbackPath) {
    if (-not (Test-Path $HexPath)) {
        throw "No image at $HexPath. Build first (see README.md)."
    }
    $HexPath = (Resolve-Path $HexPath).Path
}

if (-not (Test-Path $JLinkExe)) {
    throw @"
No JLink.exe at $JLinkExe.
Install SEGGER J-Link, or pass -JLinkExe <path>.
"@
}

$script = Join-Path ([System.IO.Path]::GetTempPath()) "ant_sim_flash_$PID.jlink"

# exec DisableAutoUpdateFW must be first: see the note above. The rest is
# reset, halt, program, reset, run, quit.
$lines = @('exec DisableAutoUpdateFW')

# After the guard, never before it: selecting an emulator connects to it, and a
# connect without the guard is the thing that drops the probe into bootloader.
if ($Serial) {
    $lines += "SelectEmuBySN $Serial"
}

$lines += @(
    'si SWD',
    "speed $Speed",
    "device $Device",
    'connect',
    'r',
    'h'
)

# -Erase is NOT the default. `loadfile` programs only the sectors the hex
# covers and leaves the rest as-is, which is right almost always: faster,
# spares the flash, and preserves the node identity and NVM pages this
# project deliberately keeps across reflashes. It is wrong when the board's
# previous contents are UNKNOWN - the failure is an image that boots into
# whatever a different application left behind, e.g. a fresh image producing
# a boot banner from the wrong NCS version followed by a bus fault. Pass
# -Erase when taking over a board from someone else; not routinely.
if ($Erase) {
    Write-Host "Erasing $Device first (-Erase): the previous contents of any" `
               "region this image does not cover will be lost, including NVM."
    $lines += 'erase'
}

if ($ReadbackPath) {
    $ReadbackPath = [System.IO.Path]::GetFullPath($ReadbackPath)
    $lines += @(
        ('savebin {0} 0x{2:X} 0x{1:X}' -f $ReadbackPath, $ReadbackBytes, $BaseAddress),
        'r',
        'g',
        'q'
    )
} elseif ($HexPath -like '*.bin') {
    # A readback (above) restores at the address it was read from.
    $lines += @(('loadbin {0} 0x{1:X}' -f $HexPath, $BaseAddress), 'r', 'g', 'q')
} else {
    $lines += @(
        "loadfile $HexPath",
        'r',
        'g',
        'q'
    )
}

Set-Content -Path $script -Value $lines -Encoding ascii

if ($ReadbackPath) {
    Write-Host ('Reading 0x{0:X} bytes at 0x{3:X} of {1} into {2}' -f $ReadbackBytes, $Device, $ReadbackPath, $BaseAddress)
} else {
    $sizeKb = [math]::Round((Get-Item $HexPath).Length / 1KB, 1)
    Write-Host "Flashing $HexPath ($sizeKb KB) to $Device at $Speed kHz"
}

& $JLinkExe -NoGui 1 -CommanderScript $script
$code = $LASTEXITCODE

Remove-Item $script -ErrorAction SilentlyContinue

if ($code -ne 0) {
    throw @"
J-Link exited with $code.

If it reported a firmware update, the probe is now in its bootloader
(VID_1366&PID_0101, status Error) and has to be physically unplugged and
replugged. That should not happen - the script disables the auto-update - but
it is what the symptom looks like.
"@
}

if ($ReadbackPath) {
    if (-not (Test-Path $ReadbackPath) -or (Get-Item $ReadbackPath).Length -ne $ReadbackBytes) {
        throw "J-Link exited 0 but $ReadbackPath is missing or short; read the J-Link lines above."
    }
    Write-Host "Saved $ReadbackPath; the board was reset and is running."
    return
}

Write-Host ''
Write-Host 'Flashed. The simulator starts transmitting immediately.'
Write-Host '  logs:   COM7 at 115200 (the DK VCOM)'
Write-Host '  verify: python tools\ant_verify.py --expect-watts 100 --expect-rpm 80 --seconds 60'
Write-Host '          run that against the *dongle*, on a second board.'
