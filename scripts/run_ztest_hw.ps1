# SPDX-License-Identifier: Apache-2.0

<#
.SYNOPSIS
    Build, flash and run the radiant ztest suite on a development kit.

.DESCRIPTION
    native_sim does not build on Windows - no host C compiler, no QEMU - so
    for a long time the only place any C assertion in this project executed
    was CI on Linux, and a broken suite cost a push and a round trip to
    discover.

    It does not have to. The suites in radiant/tests touch no hardware at
    all: they drive the module against tests/fake_radio.c, a mock HAL with a
    virtual clock. So the board is not the thing under test, it is merely a C
    runtime with a UART - and an attached DK is one that is available now.
    ztest's output over VCOM is the same output twister parses.

    This does not replace the CI job: CI runs native_sim at 32 bits, which
    catches struct-packing assumptions a 64-bit host would hide; this runs on
    the real target width instead. Two different checks.

.PARAMETER App
    Which ztest application to build, relative to the repository root. Three,
    each separate because its prj.conf cannot be reconciled with the others':

      radiant\tests       the suites over the module's lower half, driven
                               against tests\fake_radio.c.
      radiant\tests\api   CONFIG_RADIANT_ANT_API=y, which cannot be
                               flipped in the first one - both it and
                               test_event.c/test_channel.c define the same
                               four radiant_event_*/radiant_channel_event_out()
                               symbols, so the two would collide at link.
      radiant\tests\gate  the MPSL timeslot gate, compiled against fakes
                               for MPSL, MPSL_TIMER0 and the five
                               radiant_nrf_gate_* callbacks. Separate because
                               it SHADOWS <mpsl_timeslot.h>, <mpsl_hwres.h> and
                               <hal/nrf_timer.h> for its own app target.

    BuildDir follows App (and Board, for any board but the default) unless
    given explicitly, so all three can be run back to back without any of
    them rebuilding the others. A build directory made for another board is
    refused before flashing.

.PARAMETER Board
    Zephyr board target. Defaults to the nRF5340 DK's application core.
    xiao_nrf54lm20a/nrf54lm20a/cpuapp builds with this repository as
    BOARD_ROOT (boards/seeed/xiao_nrf54lm20a) and flashes through the board's
    own SAMD11 CMSIS-DAP with scripts\flash_xiao.py instead of J-Link; Port
    and Serial then default to that board's (COM13, probe 36356CFE), and Dtr
    defaults on (the SAMD11 bridge is silent without it).

.PARAMETER Port
    VCOM carrying the console. On the nRF5340 DK this is the SECOND enumerated
    port, not the first - see the note below.

.PARAMETER Serial
    J-Link probe serial number. With two probes attached every non-interactive
    JLink command fails with "Cannot connect to the probe/programmer" unless
    one is named.

.PARAMETER Device
    J-Link device name for the target core.

.PARAMETER NcsVersion
    NCS version whose zephyr tree builds the suite. Defaults to v3.4.0, as
    scripts\env.ps1 does. The two must match: a mismatch fails with a
    Zephyr-SDK error that reads like a broken toolchain.

.PARAMETER SkipBuild
    Flash and run whatever is already in the build directory.

.EXAMPLE
    . .\scripts\env.ps1
    .\scripts\run_ztest_hw.ps1
    .\scripts\run_ztest_hw.ps1 -App radiant\tests\api
    .\scripts\run_ztest_hw.ps1 -App radiant\tests\gate

.NOTES
    Finding the port and the probe serial:

        Get-PnpDevice -Class Ports -Status OK | Select-Object FriendlyName, InstanceId

    The InstanceId carries the probe's USB PID - 1061 is the nRF5340 DK, 1069
    the nRF54L15 DK - and the composite device's InstanceId carries its serial.
    The console is on the port whose interface is MI_02, which enumerates as the
    higher-numbered COM port on some machines and the lower on others. If a run
    captures zero bytes, try the other one before suspecting the firmware.
#>
[CmdletBinding()]
param(
    [string]$App        = 'radiant\tests',
    [string]$Board      = 'nrf5340dk/nrf5340/cpuapp',
    [string]$Port       = 'COM9',
    [string]$Serial     = '1050006310',
    [string]$Device     = 'nRF5340_xxAA_APP',
    [string]$NcsVersion = 'v3.4.0',
    [string]$BuildDir   = '',
    # How long to listen for the run to finish. docs/radiant-security-compat.md
    # section 11.3's epoch-recovery cost table (50/1 000/65 536 CMAC ops) is
    # exercised by test_sec_compat_attest.c and costs about 45 s on the
    # software AES backend, so the application takes under a minute total.
    # The loop stops on ztest's own completion line, so this is a ceiling on
    # a hang, not a delay anybody waits out.
    [int]$Seconds       = 240,
    # Kconfig overrides, as twister's extra_configs give them, e.g.
    # 'CONFIG_RADIANT_SEC=y'. Use a separate -BuildDir per combination.
    [string[]]$ExtraConfig = @(),
    [switch]$SkipBuild,
    # Assert DTR and RTS before releasing the core. Not the default: some
    # USB-CDC consoles treat the DTR edge as a reset request, landing mid-run.
    # The J-Link OB VCOM on both DKs does not, and a CDC stack that gates TX
    # on DTR produces zero bytes on the *right* port. Try the other VCOM
    # first, this second, before suspecting the firmware.
    [switch]$Dtr
)

$ErrorActionPreference = 'Stop'

$repo = Split-Path $PSScriptRoot -Parent

# The XIAO nRF54LM20A has no J-Link: its debugger is a SAMD11 CMSIS-DAP, and
# its board definition lives in this repository.
$isXiao = $Board -like 'xiao_nrf54lm20a/*'
if ($isXiao) {
    if (-not $PSBoundParameters.ContainsKey('Port'))   { $Port   = 'COM13' }
    if (-not $PSBoundParameters.ContainsKey('Serial')) { $Serial = '36356CFE' }
    # The SAMD11's CDC bridge sends nothing to a host that has not raised
    # DTR: measured, a run without it captured zero bytes.
    if (-not $PSBoundParameters.ContainsKey('Dtr'))    { $Dtr = [switch]$true }
}
$python = 'C:\ncs\toolchains\dcbdc366a1\opt\bin\python.exe'
$flashXiao = Join-Path $PSScriptRoot 'flash_xiao.py'

$appPath = Join-Path $repo $App
if (-not (Test-Path (Join-Path $appPath 'CMakeLists.txt'))) {
    throw "no ztest application at $appPath (App is relative to the repo root)"
}

# One build directory per application. Sharing one would make every alternation
# between the two suites a full -p always rebuild of the other, which is exactly
# the round trip this script exists to remove. Likewise one per board: a board
# other than the default nRF5340 DK gets its name in the directory, so both
# builds stay available and -SkipBuild cannot pick up the other board's image.
if (-not $BuildDir) {
    $leaf = Split-Path $App -Leaf
    $BuildDir = if ($leaf -eq 'tests') { 'build\ztest_hw' }
                else { "build\ztest_hw_$leaf" }
    if ($Board -ne 'nrf5340dk/nrf5340/cpuapp') {
        $BuildDir += '_' + ($Board -split '/')[0]
    }
}

$out  = Join-Path $repo $BuildDir
$hex  = Join-Path $out 'zephyr\zephyr.hex'

if (-not $SkipBuild) {
    if (-not (Get-Command west -ErrorAction SilentlyContinue)) {
        throw "west is not on PATH. Dot-source the environment first:`n" +
              "  . .\scripts\env.ps1 -NcsVersion $NcsVersion"
    }

    # `west build` is an extension command discovered through the workspace
    # manifest, so west must run with its cwd inside the workspace.
    #
    # Both streams go to the log file, not just stdout: west writes progress
    # to stderr, PowerShell wraps native stderr in ErrorRecords, and with
    # $ErrorActionPreference = 'Stop' the first ordinary progress line -
    # "Loading Zephyr default modules" - becomes a NativeCommandError that
    # kills the run and reads exactly like a broken toolchain. `2>&1` folds
    # stderr into the log too, and $LASTEXITCODE is the only verdict trusted.
    $buildLog = Join-Path $repo "$BuildDir-build.log"
    New-Item -ItemType Directory -Force (Split-Path $buildLog) | Out-Null
    Push-Location "C:\ncs\$NcsVersion"
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $defs = @($ExtraConfig | ForEach-Object { "-D$_" })
    if ($isXiao) { $defs += "-DBOARD_ROOT=$($repo -replace '\\','/')" }
    $cmakeArgs = @()
    if ($defs.Count -gt 0) { $cmakeArgs = @('--') + $defs }
    try {
        west -z "C:\ncs\$NcsVersion\zephyr" build `
            -s $appPath -b $Board -d $out -p always --no-sysbuild `
            @cmakeArgs > $buildLog 2>&1
        if ($LASTEXITCODE -ne 0) { throw "build failed; log at $buildLog" }
    } finally {
        $ErrorActionPreference = $prevEap
        Pop-Location
    }
    Write-Host "built (log: $buildLog)"
}

if (-not (Test-Path $hex)) { throw "no image at $hex" }

# An explicit -BuildDir (or an old one from before the board suffix) can still
# hold another board's image, and flashing it is never what was meant.
$cache = Join-Path $out 'CMakeCache.txt'
if (Test-Path $cache) {
    $line = Select-String -Path $cache -Pattern '^CACHED_BOARD:STRING=(.*)$' |
            Select-Object -First 1
    if ($line) {
        $built = $line.Matches[0].Groups[1].Value
        if ($built -ne $Board -and -not $built.StartsWith("$Board/")) {
            throw "$out was built for $built, not $Board; rebuild without " +
                  "-SkipBuild or pass a -BuildDir for $Board"
        }
    }
}

$jlink = 'C:\Program Files\SEGGER\JLink_V966\JLink.exe'
if (-not $isXiao -and -not (Test-Path $jlink)) { throw "no JLink.exe at $jlink" }

$tmp = Join-Path ([IO.Path]::GetTempPath()) 'radiant_ztest'
New-Item -ItemType Directory -Force $tmp | Out-Null

# DisableAutoUpdateFW first, always. This JLink carries newer OB firmware than
# these probes do, its upgrade attempt fails at "Emulator did not re-enumerate"
# every single time, and it leaves the probe in bootloader until somebody
# physically replugs it. Losing that first line is how a probe gets bricked.
function New-JLinkScript([string]$path, [string]$tail) {
    @"
exec DisableAutoUpdateFW
si SWD
speed 4000
device $Device
connect
r
h
$tail
q
"@ | Out-File -FilePath $path -Encoding ascii
}

$flashScript = Join-Path $tmp 'flash.jlink'
$goScript    = Join-Path $tmp 'go.jlink'
New-JLinkScript $flashScript "loadfile $hex"
New-JLinkScript $goScript    "g"

Write-Host "flashing $hex -> $Board ($Serial)" -ForegroundColor Cyan
if ($isXiao) {
    # Leave the core halted: the console must be open before it runs.
    & $python $flashXiao --probe $Serial flash --hex $hex --no-reset > (Join-Path $tmp 'flash.log') 2>&1
    if ($LASTEXITCODE -ne 0) { throw "flash_xiao.py failed; see $tmp\flash.log" }
} else {
    & $jlink -NoGui 1 -SelectEmuBySN $Serial -CommanderScript $flashScript > (Join-Path $tmp 'flash.log')
    if ($LASTEXITCODE -ne 0) { throw "JLink flash failed; see $tmp\flash.log" }
}

# Open the console BEFORE releasing the core. ztest starts running microseconds
# after reset and the whole run takes under a second, so a listener that opens
# afterwards captures nothing and looks exactly like a hung board.
$serialPort = New-Object System.IO.Ports.SerialPort $Port, 115200, 'None', 8, 'One'
if ($Dtr) {
    $serialPort.DtrEnable = $true
    $serialPort.RtsEnable = $true
}
$serialPort.Open()
# The image starts running as soon as the flash script quits, and the go script
# below resets it again - that first, killed run used to be a second boot line
# in the capture. Let it start, discard what it printed, then reset. The
# discard is not what makes the verdict safe, though: if the killed run got
# as far as its own PROJECT EXECUTION line before the discard, or kept
# printing after it, that line would still be in the capture. Get-LastRun
# below is what keeps it out of the verdict.
Start-Sleep -Milliseconds 1000
$serialPort.DiscardInBuffer()

# Everything from the LAST boot banner on, or '' with no banner at all. Only
# the run the go script started counts; whatever precedes its banner is the
# tail of the run it killed, and a SUCCESSFUL line there would otherwise end
# the wait loop and pass a run that never finished. No ztest conf in this
# repo sets CONFIG_BOOT_BANNER=n, so a capture with no banner is a fault.
function Get-LastRun([string]$s) {
    $i = $s.LastIndexOf('*** Booting')
    if ($i -lt 0) { return '' }
    return $s.Substring($i)
}

# Get-LastRun does not close every gap: if the killed run's banner and its
# PROJECT EXECUTION line both land after the discard, before the reset run's
# banner is read, the wait ends on the killed run. That run is the image just
# flashed, run to completion, so its verdict is still this image's verdict.
# A go script that failed was never checked: it is a probe fault, reported as
# itself rather than as whatever the console happened to show.
try {
    if ($isXiao) {
        & $python $flashXiao --probe $Serial reset > (Join-Path $tmp 'go.log') 2>&1
        if ($LASTEXITCODE -ne 0) { throw "flash_xiao.py reset failed; see $tmp\go.log" }
    } else {
        & $jlink -NoGui 1 -SelectEmuBySN $Serial -CommanderScript $goScript > (Join-Path $tmp 'go.log')
        if ($LASTEXITCODE -ne 0) { throw "JLink go (reset and run) failed; see $tmp\go.log" }
    }

    $sb = New-Object System.Text.StringBuilder
    $deadline = (Get-Date).AddSeconds($Seconds)
    while ((Get-Date) -lt $deadline) {
        [void]$sb.Append($serialPort.ReadExisting())
        if ((Get-LastRun $sb.ToString()) -match 'PROJECT EXECUTION (SUCCESSFUL|FAILED)') { break }
        Start-Sleep -Milliseconds 200
    }
    $text = $sb.ToString()
} finally {
    $serialPort.Close()
}

# The full capture goes to the log, killed-run tail included; only the
# verdict and the summary below are restricted to the last run.
$log = Join-Path $out 'ztest-console.txt'
[IO.File]::WriteAllText($log, $text)

if ($text.Length -eq 0) {
    throw "nothing arrived on $Port. The console is on the OTHER VCOM of the " +
          "pair more often than it is a firmware fault - see the notes in this " +
          "script's help."
}

$run = Get-LastRun $text
if ($run.Length -eq 0) {
    throw "no boot banner arrived on $Port ($($text.Length) bytes captured, " +
          "none of them '*** Booting'); the reset run never started or its " +
          "start was lost. Full capture: $log"
}

$run -split "`r?`n" | Where-Object { $_ -match 'SUITE (PASS|FAIL)' } |
    ForEach-Object { Write-Host $_.Trim() }

# Every failure with the three lines before it, which is where ztest puts the
# assertion text and the message. Without this the summary says which test
# failed and nothing about why.
$lines = $run -split "`r?`n"
for ($i = 0; $i -lt $lines.Count; $i++) {
    if ($lines[$i] -match '^\s*FAIL - test_') {
        Write-Host ''
        $lines[[Math]::Max(0, $i - 4)..$i] |
            Where-Object { $_ -match '\S' } |
            ForEach-Object { Write-Host ("  " + $_.Trim()) -ForegroundColor Red }
    }
}

Write-Host "`nfull console log: $log"

if ($run -match 'PROJECT EXECUTION SUCCESSFUL') {
    Write-Host "PROJECT EXECUTION SUCCESSFUL" -ForegroundColor Green
    exit 0
}
throw "ztest run failed (or did not finish within $Seconds s)"
