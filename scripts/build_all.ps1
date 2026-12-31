# SPDX-License-Identifier: Apache-2.0

<#
.SYNOPSIS
    Build every target and collect the release artifacts into dist\.

.DESCRIPTION
    Mirrors the matrix in .github\workflows\release.yml, including the checks it
    makes after each build, so a local dist\ matches what CI would publish. The
    checks exist because the failures are silent: Partition Manager does not
    complain when the app's link address disagrees with CONFIG_FLASH_LOAD_OFFSET,
    the transport is defaulted from devicetree so a moved USB node silently
    compiles a different one, and the radio backend is a CMake cache variable
    decided before Kconfig runs, so a typo in -DANT_RADIO falls back to a
    default and ships the wrong backend green.

    The images a release ships are the rows of release\shipping.toml, which the
    workflow reads too: board, files, flash address, asserted settings. The rows
    written here are the images that are built and not shipped.

    THREE MATRICES, NOT ONE: $targets (the dongle, apps/dongle and
    apps/dongle_ti - a release artifact with a bootloader offset, a transport
    and a package format), $nodeTargets (apps/hrm_ble - no bootloader, no
    transport, no artifact) and $treadmillTargets (apps/treadmill - shares the
    node shape but not its Kconfig choices). Kept separate rather than folded
    into $targets with optional fields, because `if ($t.field)` would silently
    skip an assertion a row meant to have. A fourth, $sampleTargets, builds
    radiant/samples/hr_transmitter (default, lowpower.conf, one_way.conf, and
    the TI LaunchXL) for power work on the bench.

    The node, treadmill and sample rows build only under -Backend core, since
    none has an ANT_RADIO axis - all are built out of radiant with no sdk-ant
    path, which is the demonstration they exist to make.

    See docs\gotchas.md for the promicro/lm20 `radiant,radio-timer` build
    failure this matrix caught.

    The TI rows need -NcsVersion v3.4.3: hal_ti lives at
    C:\ncs\v3.4.3\modules\hal\ti and is ABSENT under v3.2.4, where the row is
    skipped with a message rather than failing.

.PARAMETER NcsVersion
    NCS version to build against. Defaults to v3.4.3, which is what the
    shipping backend tracks and what the TI rows require.

    -Backend sdk_ant NEEDS -NcsVersion v3.2.4 PASSED EXPLICITLY: sdk-ant v2.1.0
    keys ANT_LIB_DIR off CONFIG_SOC_SERIES_NRF52X, which v3.4.0's Zephyr
    renamed to CONFIG_SOC_SERIES_NRF52, so libant.a is never located.

.PARAMETER Backend
    Which implementation of radiant/include/radiant/radiant_ant.h to build against:
    core (the clean-room radiant stack, the default, and the one release
    artifacts are cut from), sdk_ant (Nordic's prebuilt libant.a) or stub.
    Passed through as -DANT_RADIO and asserted afterwards against .config.

    sdk_ant is the A/B comparison reference and nothing else: not built by CI,
    writes nothing to dist\, kept only because it is the other half of every
    gate in tools\ab_gates.toml. See
    docs\decisions\0001-backend-selection-and-release-default.md.

.PARAMETER SdkAntDir
    Path to the sdk-ant checkout, for -Backend sdk_ant. Defaults to
    $env:SDK_ANT_DIR, then to a sibling checkout beside this repository -
    passed explicitly here so the value is visible in the build log rather
    than being whatever the machine happened to have configured.

.PARAMETER RadiantBackend
    Which radiant radio HAL to compile, for -Backend core: nrf (the real
    radio) or null (an inert stub that transmits and receives nothing).
    Defaults to nrf, matching CMakeLists.txt's default. A null-radio image
    enumerates, answers every host command with OK and finds no sensors,
    which is indistinguishable from a dead antenna.

.PARAMETER HalTiDir
    Where the hal_ti Zephyr module is, for the CC26x2 target. Defaults to
    where scripts\fetch_hal_ti.ps1 puts it. NCS's west manifest filters this
    module out of its import, so the TI row is skipped with a message rather
    than failing the whole matrix when it is missing.

.PARAMETER Only
    Build just the targets whose artifact name matches this wildcard. The node
    rows (apps/hrm_ble) have no artifact, so they match on their
    build-directory name instead: -Only "node_*". The hr_transmitter sample
    rows match on their build-directory name too, never on their artifact, so
    "*nrf54l15dk*" or "*launchxl*" does not pull them in ("*promicro*" still
    matches hrtx_promicro_lp by its directory): -Only "hrtx_*", -Only ti_hr_tx.
    The power meter rows (apps/power_meter) match on directory as well:
    -Only "pm_*" (-Only "pm_dual*" for the ANT+/BLE CPS presets). So do the
    speed/cadence sample's (radiant/samples/csc_sensor): -Only "csc_*", and
    the weight scale simulator's (apps/scale): -Only "scale_*".
    And the Matter release images: -Only "matter_*". The Equipment
    Component Service rows (apps/equipment, apps/remote, apps/dongle_thread
    with ecomp.conf, and both bench image sets, staged in
    build\ecomp_<sha>\) all start with ec_: -Only "ec_*". The default
    -Only '*' builds them too (about 95 more builds). The starter bike light
    (apps/bike_light with light.conf;module.conf) is -Only "light_*". The
    bare-metal images (radiant/port) are -Only "ch572_*" and -Only "pb03f_*".

.PARAMETER Ch572SdkDir
    WCH's CH572 SDK, the EVT folder of https://github.com/openwch/ch570, for
    the ch572_* rows. Defaults to $env:CH572_SDK_DIR. With neither, the rows are
    skipped with a message; a path that is wrong fails.

.PARAMETER RiscvGccPrefix
    The RISC-V GCC for the ch572_* rows, as .../riscv64-zephyr-elf-. Defaults
    to $env:RISCV_GCC_PREFIX, then to the GCC 12.2 of a toolchain bundle under
    C:\ncs\toolchains (NCS v3.2.4's has it), the compiler ci.yml uses. With
    v3.4.3's 14.3 the trainer with encryption does not link.

.PARAMETER Phy62xxSdkDir
    The PHY62xx SDK (radiant/port/phy62xx/README.md), for the pb03f_light row.
    Defaults to $env:PHY62XX_SDK_DIR; skipped and refused as Ch572SdkDir. No
    CI job builds this row: the SDK's licence forbids copying it.

.PARAMETER SkipDfu
    Do not package the dongle DFU zip (which needs nrfutil).

.PARAMETER MatterKey
    An MCUboot signing key (PEM) for the Matter release rows. Defaults to
    $env:RADIANT_MCUBOOT_KEY; with neither, the rows use MCUboot's default
    ed25519 key, as the published release does (docs/decisions.md#adr-0027).
    A board takes OTA updates only from the key its MCUboot was built with.

.EXAMPLE
    .\scripts\build_all.ps1
    .\scripts\build_all.ps1 -Only "*promicro*"
    # The A/B comparison reference. Note the SDK pin, which is not the default.
    .\scripts\build_all.ps1 -Backend sdk_ant -NcsVersion v3.2.4
#>
[CmdletBinding()]
param(
    [string]$NcsVersion = 'v3.4.3',
    [ValidateSet('sdk_ant', 'core', 'stub')]
    [string]$Backend = 'core',
    [ValidateSet('null', 'nrf')]
    [string]$RadiantBackend = 'nrf',
    [string]$SdkAntDir = '',
    [string]$HalTiDir = '',
    [string]$Only = '*',
    [switch]$SkipDfu,
    [string]$MatterKey = '',
    [string]$Ch572SdkDir = $env:CH572_SDK_DIR,
    [string]$RiscvGccPrefix = $env:RISCV_GCC_PREFIX,
    [string]$Phy62xxSdkDir = $env:PHY62XX_SDK_DIR
)

$ErrorActionPreference = 'Stop'

# WEST MUST NOT BE CALLED DIRECTLY WITH $ErrorActionPreference = 'Stop': west
# writes ordinary progress to stderr, PowerShell 5.1 wraps a native command's
# stderr in ErrorRecords, and 'Stop' then aborts on the first progress line
# with a NativeCommandError that reads exactly like a build failure while the
# build was fine. `> $log` does not help - it only redirects stdout. So the
# preference drops to 'Continue' across the west call only, and $LASTEXITCODE
# is the sole verdict tested. scripts/build_p4.ps1 does the same for the same
# reason.
#
# -MergeStderr also puts stderr in the log, as plain UTF-8 text. The
# expected-failure rows need it: CMake writes a FATAL_ERROR's text to stderr,
# so a stdout-only log never contains the refusal those rows look for.
function Invoke-West([string[]]$BaseArgs, [string[]]$ExtraArgs, [string]$LogPath,
                     [switch]$MergeStderr) {
    $all = @($BaseArgs)
    if ($ExtraArgs) { $all += $ExtraArgs }

    $prev = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        if ($MergeStderr) {
            & west @all 2>&1 | ForEach-Object { "$_" } | Out-File -Encoding utf8 $LogPath
        } else {
            & west @all > $LogPath
        }
        return $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prev
    }
}

$repo = Split-Path $PSScriptRoot -Parent
$zephyr = "C:\ncs\$NcsVersion\zephyr"
$dist = Join-Path $repo 'dist'

# CONFIG_ANT_DONGLE_RADIO_SDK_ANT / _CORE / _STUB. The Kconfig choice arm is
# the backend name upper-cased, which is not a coincidence - CMakeLists.txt
# generates the symbol from ANT_RADIO the same way.
$backendSymbol = "CONFIG_ANT_DONGLE_RADIO_$($Backend.ToUpper())=y"

# The same trick one level down, for radiant's own HAL choice, is computed per
# target rather than once here because a row may pin its own backend
# regardless of -RadiantBackend (see the cc26x2r1_launchxl row). Only the core
# backend has such a choice at all; sdk_ant and stub never look at
# RADIANT_BACKEND.

if (-not (Get-Command west -ErrorAction SilentlyContinue)) {
    throw "west is not on PATH. Dot-source the environment first:`n" +
          "  . .\scripts\env.ps1 -NcsVersion $NcsVersion"
}

# What a release ships: release\shipping.toml, read by ship_manifest.py, which
# checks every field and prints the rows as JSON (PowerShell 5.1 has no TOML
# parser). `python` is the NCS toolchain's, which env.ps1 put on PATH.
$shipJson = & python (Join-Path $PSScriptRoot 'ship_manifest.py') --json
if ($LASTEXITCODE -ne 0) { throw 'release\shipping.toml was refused; the reason is above' }
$shipRows = ($shipJson -join "`n") | ConvertFrom-Json

# Same fields as the CI matrix: 'offset' is where the app must link and
# 'transport' is which of the three src/ transports must be compiled; both are
# asserted after the build.
#
# The shipping dongle images. Another backend (the -Backend sdk_ant comparison,
# the stub) has no RadiANT in it, so there the CONFIG_RADIANT_* lines cannot
# hold and are left out, and the security image, which is nothing else, is not
# built. Neither run writes dist\.
$targets = @(foreach ($r in $shipRows) {
    if ($r.kind -ne 'dongle') { continue }
    $want = @($r.assert_config)
    if ($Backend -ne 'core') {
        if ($want -ccontains 'CONFIG_RADIANT_SEC=y') { continue }
        $want = @($want | Where-Object { $_ -cnotmatch '^(# )?CONFIG_RADIANT_' })
    }
    @{ dir=$r.dir; board=$r.board; artifact=$r.artifact; pkg=$r.package; offset=$r.offset; transport=$r.transport
       conf=$r.conf; overlay=$r.overlay; release=$true; assert_config=$want }
})
# Built, never shipped.
$targets += @(
    @{ dir='feather_next';   board='adafruit_feather_nrf52840/nrf52840/uf2'; artifact='radiant_dongle_feather_usbd.uf2';      pkg='uf2'; offset=0x26000; transport='USB_NEXT';   conf='next.conf';   release=$false }
    @{ dir='l15';            board='nrf54l15dk/nrf54l15/cpuapp';             artifact='radiant_dongle_nrf54l15dk.hex';        pkg='hex'; offset=0x0;     transport='UART';       conf=$null;         release=$false }
    # One UART and no USB: ANT over the J-Link's COM port, no console or log.
    @{ dir='nrf52dk';        board='nrf52dk/nrf52832';                       artifact='radiant_dongle_nrf52dk.hex';           pkg='hex'; offset=0x0;     transport='UART';       conf=$null;         release=$false; assert_config=@('# CONFIG_CONSOLE is not set') }
    @{ dir='lm20';           board='nrf54lm20dk/nrf54lm20a/cpuapp';          artifact='radiant_dongle_nrf54lm20dk.hex';       pkg='hex'; offset=0x0;     transport='USB_NEXT';   conf=$null;         release=$false }
    # Seeed XIAO nRF54LM20A: the nRF's USB is not wired, so ANT leaves over
    # uart20 through the on-board SAMD11's USB serial bridge, at 57600. The
    # board definition is this repository's (board_root). The RGB LED is three
    # discrete LEDs on pwm20, so rgb.conf selects PWM, never LED_STRIP.
    @{ dir='xiao';           board='xiao_nrf54lm20a/nrf54lm20a/cpuapp';      artifact='radiant_dongle_xiao_nrf54lm20a.hex';   pkg='hex'; offset=0x0;     transport='UART';       conf='rgb.conf';    release=$false; overlay='rgb_xiao_nrf54lm20a.overlay'; board_root=$true; baud=57600; assert_config=@('CONFIG_ANT_DONGLE_RGB_LED=y', 'CONFIG_PWM=y', '# CONFIG_LED_STRIP is not set', '# CONFIG_CONSOLE is not set') }
)

# Default-off fragments, gated on core only: CONFIG_RADIANT_SEC depends on
# CONFIG_RADIANT, so a security build under -Backend sdk_ant would compile
# nothing and pass - which looks like coverage but is not.
if ($Backend -eq 'core') {
    $targets += @{ dir='feather_security';  board='adafruit_feather_nrf52840/nrf52840/uf2'; artifact='radiant_dongle_feather_security.uf2';   pkg='uf2'; offset=0x26000; transport='USB_LEGACY'; conf='security.conf';   release=$false }
    $targets += @{ dir='feather_encryption'; board='adafruit_feather_nrf52840/nrf52840/uf2'; artifact='radiant_dongle_feather_encryption.uf2'; pkg='uf2'; offset=0x26000; transport='USB_LEGACY'; conf='encryption.conf'; release=$false }
}

# ---- The second vendor ------------------------------------------------------
#
# A LAUNCHXL-CC26X2R1. Three things differ from every other row:
#
#   `radiant` overrides -RadiantBackend to cc26xx - nrf names a peripheral
#   this part does not have. Only the base row sets it; the coex arms below
#   inherit it from the base row's $t.radiant.
#
#   `baud` is asserted at 57600, not the usual 115200: the CC2652P + CP2102N
#   module impersonates a Dynastream ANT2USB. A mismatch looks like "no
#   response to reset", indistinguishable from a hung image.
#
#   `modules` names hal_ti, which NCS's west manifest filters out of its
#   import (scripts/fetch_hal_ti.ps1 fetches it); the row is skipped rather
#   than failing the matrix when it is absent.
#
# Only under -Backend core: sdk_ant is Nordic-only silicon and a stub build
# asserts nothing about the port.
#
# Four rows, an A/B/C/D read in order - see
# docs/decisions.md#adr-0015 and docs/testing.md:
#
#   ti_launchxl        arm 1  the floor
#   ti_launchxl_patch  arm 2  the CPE multi-protocol patch's PHY cost alone
#   ti_launchxl_gate   arm 3  the scheduler hooks, patch held constant
#   ti_launchxl_coex   arm 4  a real second RF client (forked 802.15.4
#                             driver), arbiter and patch held constant
#
# Arm 4 needs a devicetree overlay too: Zephyr's own cc26x2r1_launchxl.dts
# disables the 802.15.4 node.
#
# ARM 4 BUILDS BUT HAS NEVER RUN AGAINST AN 802.15.4 PEER - this bench has
# none. It stays in the matrix so the build cannot rot, not because a green
# matrix proves coexistence works. Read ti_coex.conf's header before recording
# any number off it.
if ($Backend -eq 'core') {
    if (-not $HalTiDir) { $HalTiDir = "C:\ncs\$NcsVersion\modules\hal\ti" }
    if (Test-Path (Join-Path $HalTiDir 'zephyr\module.yml')) {
        $halTiModule = ($HalTiDir -replace '\\', '/')
        # app: apps/dongle_ti, not apps/dongle - the only board with no USB
        # device peripheral to make an ANT_DONGLE-shaped image on, and the
        # only silicon radiant's cc26xx backend targets. See apps/dongle_ti's
        # own README for the "unverified pending hardware" scope of arm 4.
        $dongleTiApp = Join-Path $repo 'apps\dongle_ti'
        $targets += @{ dir='ti_launchxl';       board='cc26x2r1_launchxl'; artifact='radiant_dongle_cc26x2r1_launchxl.hex';       pkg='hex'; offset=0x0; transport='UART'; conf=$null;           release=$false; radiant='cc26xx'; baud=57600; modules=$halTiModule; app=$dongleTiApp }
        $targets += @{ dir='ti_launchxl_patch'; board='cc26x2r1_launchxl'; artifact='radiant_dongle_cc26x2r1_launchxl_patch.hex'; pkg='hex'; offset=0x0; transport='UART'; conf='ti_patch.conf'; release=$false; radiant='cc26xx'; baud=57600; modules=$halTiModule; app=$dongleTiApp }
        $targets += @{ dir='ti_launchxl_gate';  board='cc26x2r1_launchxl'; artifact='radiant_dongle_cc26x2r1_launchxl_gate.hex';  pkg='hex'; offset=0x0; transport='UART'; conf='ti_gate.conf';  release=$false; radiant='cc26xx'; baud=57600; modules=$halTiModule; app=$dongleTiApp }
        # The 0xF7 bench image (page 11 for the FE-C crossing, TODO.md item 1):
        # arm 1 plus the health and diagnostic counters, nothing else.
        $targets += @{ dir='ti_launchxl_diag';  board='cc26x2r1_launchxl'; artifact='radiant_dongle_cc26x2r1_launchxl_diag.hex';  pkg='hex'; offset=0x0; transport='UART'; conf='ti_health.conf;ti_diag.conf'; release=$false; radiant='cc26xx'; baud=57600; modules=$halTiModule; app=$dongleTiApp; assert_config=@('CONFIG_ANT_DONGLE_DIAG=y', 'CONFIG_RADIANT_DIAG_COUNTERS=y') }
        $targets += @{ dir='ti_launchxl_coex';  board='cc26x2r1_launchxl'; artifact='radiant_dongle_cc26x2r1_launchxl_coex.hex';  pkg='hex'; offset=0x0; transport='UART'; conf='ti_coex.conf';  release=$false; radiant='cc26xx'; baud=57600; modules=$halTiModule; overlay='ti_coex.overlay'; app=$dongleTiApp }
    } else {
        Write-Host "cc26x2r1_launchxl: skipped, no hal_ti module at $HalTiDir" -ForegroundColor DarkYellow
        Write-Host "  Run scripts\fetch_hal_ti.ps1 (NCS's west manifest will never fetch it)."
    }
}

# ---- The node ----------------------------------------------------------------
#
# apps/hrm_ble, the heart-rate node reference design. A separate list rather
# than more $targets rows: offset, transport and pkg have no meaning here (no
# bootloader, no ANT_DONGLE_TRANSPORT symbol, no release artifact), and
# `if ($t.field)` would silently skip an assertion a row meant to have.
#
# Asserted below: the HAL backend (RADIANT_BACKEND falls back to null on an
# unmet `depends on`, and a null-radio node boots and logs "transmitting"
# while putting nothing on the air), the HRM_SENSOR arm by name (so a
# simulator left wired in fails the build instead of shipping), and on BLE
# rows, HRM_BLE_HRS plus the symbols it `select`s/`default`s rather than sets
# directly - those defaults are silently dead if Kconfig parses them after
# the symbol's own definition, and only a .config read-back catches it.
#
# Only under -Backend core: this application has no ANT_RADIO axis at all.
#
# What the dual-radio preset must contain to be a Heart Rate Profile sensor
# beside the ANT+ HRM, asserted on both dual success rows (and mirrored in
# release.yml's build-node rows): radiant's own Heart Rate Service and NOT
# Zephyr's (which always claims contact and exposes a Control Point with no
# Energy Expended), the ANT+ heart-rate node, DIS (HRP requires it), strict
# identity, and the Heart Rate Belt appearance.
$hrmDualAsserts = @(
    'CONFIG_RADIANT_BLE_HRS=y',
    'CONFIG_HRM=y',
    '# CONFIG_BT_HRS is not set',
    'CONFIG_BT_DIS=y',
    'CONFIG_RADIANT_PRODUCT_STRICT=y',
    'CONFIG_RADIANT_PRODUCT_PRIVACY=y',
    '# CONFIG_BT_DIS_SERIAL_NUMBER is not set',
    'CONFIG_BT_DEVICE_APPEARANCE=833'
)
# The battery preset (docs/battery-builds.md), shared by the hrm_ble and
# power_meter battery rows: the sw0 sense overlay per board, the line it must
# leave in zephyr.dts (a regex inside sw0's GPIO port node: sw0 = P1.13 on the
# nRF54L15 DK, P0.11 on the nRF52840 DK), and the DC/DC main stage both DK boards already turn on (a custom
# board must do it in its own devicetree; read back so a board change shows).
$senseL15      = 'boards/sense_wake_nrf54l15dk_nrf54l15_cpuapp.overlay'
$sense52840    = 'boards/sense_wake_nrf52840dk_nrf52840.overlay'
$senseL15Dts   = 'gpio1: gpio@d8200 \{[^}]*sense-edge-mask = < 0x2000 >;'
$sense52840Dts = 'gpio0: gpio@50000000 \{[^}]*sense-edge-mask = < 0x800 >;'
$dcdcL15Dts    = 'vregmain: regulator@120600 \{[^}]*regulator-initial-mode = < 0x1 >;'
$dcdc52840Dts  = 'reg1: regulator@40000578 \{[^}]*regulator-initial-mode = < 0x1 >;'
$dcdcDts = @{ 'nrf54l15dk/nrf54l15/cpuapp' = $dcdcL15Dts; 'nrf52840dk/nrf52840' = $dcdc52840Dts }
$hrmBatteryAsserts = @('CONFIG_HRM_BATTERY=y', 'CONFIG_HRM_OFF_BODY_STANDBY=y', 'CONFIG_HRM_OFF_BODY_GRACE_S=15',
    'CONFIG_HRM_NODE_TICK_MS=500', 'CONFIG_HRM_SENSOR_SIM_CONTACT_BUTTON=y')
$nodeTargets = @(
    @{ dir='node_l15';        board='nrf54l15dk/nrf54l15/cpuapp';    sensor='SIMULATED'; conf=$null; lp=$false; assert_config=@('# CONFIG_HRM_BATTERY is not set', 'CONFIG_HRM_NODE_TICK_MS=100', '# CONFIG_HRM_OFF_BODY_STANDBY is not set') }
    # The other half of radiant/Kconfig's `SOC_COMPATIBLE_NRF52X ||
    # SOC_COMPATIBLE_NRF54LX`. Build-verified only - no nRF52 bench slot for
    # this application; on-air behaviour is predicted from nRF54L15 measurements.
    @{ dir='node_52840dk';    board='nrf52840dk/nrf52840';           sensor='SIMULATED'; conf=$null; lp=$false }
    @{ dir='node_lm20';       board='nrf54lm20dk/nrf54lm20a/cpuapp'; sensor='SIMULATED'; conf=$null }
    @{ dir='node_ble';        board='nrf54l15dk/nrf54l15/cpuapp';    sensor='SIMULATED'; conf='ble.conf';                     ble=$true; assert_config=@('# CONFIG_HRM_SUPPRESS_ANT_WHEN_CONNECTED is not set') }
    @{ dir='node_ble_sup';    board='nrf54l15dk/nrf54l15/cpuapp';    sensor='SIMULATED'; conf='ble.conf;ble_suppress.conf';   ble=$true; assert_config=@('CONFIG_HRM_SUPPRESS_ANT_WHEN_CONNECTED=y') }
    # The seam's second implementation, and the arm with no implementation:
    # a seam with only one implementation is indistinguishable from a direct
    # call, and if the empty case doesn't link, an integrator's first build
    # fails for the wrong reason.
    @{ dir='node_example';    board='nrf54l15dk/nrf54l15/cpuapp';    sensor='EXAMPLE';   conf='sensor_example.conf' }
    @{ dir='node_custom';     board='nrf54l15dk/nrf54l15/cpuapp';    sensor='CUSTOM';    conf='sensor_custom.conf' }
    # RADIANT_NRF_LOW_POWER on the MPSL gate (power plan pass B6): the TIMER
    # stopped between timeslots and started from the GRTC at each START, the
    # boot HFXO request dropped. The option must survive Kconfig (it depends
    # on the GRTC and the gate) and leave the tuning knobs of the direct
    # build's two-edge wake hidden.
    # Both LP rows are dual transmission (ANT+ stays up while a central is
    # connected) since d530eac flipped HRM_SUPPRESS_ANT_WHEN_CONNECTED's
    # default; before it they were suppressed. Power numbers from either row
    # before and after that commit are different configurations.
    #
    # Since the battery preset (lowpower.conf = HRM_BATTERY plus no log,
    # console or UART) every lowpower row also carries off-body standby, the
    # 500 ms node tick and the sw0 contact button, built with the board's
    # boards/sense_wake_<board>.overlay (sense=: the sense-edge-mask must
    # reach zephyr.dts, or sw0 holds a GPIOTE IN channel). lowpower=$true
    # asserts SERIAL and LOG off; lp= asserts RADIANT_NRF_LOW_POWER in both
    # directions on every row that names it. docs/battery-builds.md.
    @{ dir='node_ble_lp';    board='nrf54l15dk/nrf54l15/cpuapp';    sensor='SIMULATED'; conf='ble.conf;lowpower.conf';       ble=$true; lp=$true; lowpower=$true; overlay=$senseL15; sense=$senseL15Dts; assert_config=@('CONFIG_NRF_GRTC_TIMER=y', '# CONFIG_RADIANT_NRF_LP_STATS is not set') + $hrmBatteryAsserts; assert_absent=@('CONFIG_RADIANT_NRF_LP_HFXO_STARTUP_US', 'CONFIG_RADIANT_NRF_LP_KEEP_ON_US', 'CONFIG_RADIANT_NRF_LP_LINGER_MS') }
    # Its Gate G4 bench image: plus the power-diag line and
    # radiant_nrf_lp_stats (SWD, by symbol), the console back on last
    # (console_on.conf). G4 measured this without standby, the slow tick or
    # the button (contact never lost, so standby never entered).
    @{ dir='node_ble_lp_pd';  board='nrf54l15dk/nrf54l15/cpuapp';    sensor='SIMULATED'; conf='ble.conf;lowpower.conf;power_diag.conf;console_on.conf'; ble=$true; lp=$true; overlay=$senseL15; sense=$senseL15Dts; assert_config=@('CONFIG_RADIANT_POWER_DIAG=y', 'CONFIG_RADIANT_NRF_LP_STATS=y', 'CONFIG_LOG=y', 'CONFIG_SERIAL=y', 'CONFIG_UART_CONSOLE=y') + $hrmBatteryAsserts }
    # The same with no console (P1's BLE arm): the power proxy over SWD only.
    @{ dir='node_ble_lp_pdq'; board='nrf54l15dk/nrf54l15/cpuapp';    sensor='SIMULATED'; conf='ble.conf;lowpower.conf;power_diag_quiet.conf'; ble=$true; lp=$true; lowpower=$true; overlay=$senseL15; sense=$senseL15Dts; assert_config=@('CONFIG_RADIANT_POWER_DIAG=y', 'CONFIG_RADIANT_POWER_DIAG_LOG_S=0', 'CONFIG_RADIANT_NRF_LP_STATS=y') + $hrmBatteryAsserts }
    # The battery build on the nRF52840 with BLE: the MPSL gate's low-power
    # path needs the GRTC, so RADIANT_NRF_LOW_POWER must come out OFF here
    # (the imply drops it), while standby, the tick and the console-free
    # image still apply. Build-verified only.
    @{ dir='node_ble_lp_52840'; board='nrf52840dk/nrf52840';         sensor='SIMULATED'; conf='ble.conf;lowpower.conf';       ble=$true; lp=$false; lowpower=$true; overlay=$sense52840; sense=$sense52840Dts; assert_config=$hrmBatteryAsserts }
    # The ANT+-only battery build (direct backend, two-edge HFXO release) on
    # both DKs, and its power-proxy image (P1's ANT-only arm).
    @{ dir='node_lp';         board='nrf54l15dk/nrf54l15/cpuapp';    sensor='SIMULATED'; conf='lowpower.conf';                lp=$true; lowpower=$true; overlay=$senseL15; sense=$senseL15Dts; assert_config=@('# CONFIG_BT is not set') + $hrmBatteryAsserts }
    @{ dir='node_lp_52840';   board='nrf52840dk/nrf52840';           sensor='SIMULATED'; conf='lowpower.conf';                lp=$true; lowpower=$true; overlay=$sense52840; sense=$sense52840Dts; assert_config=@('# CONFIG_BT is not set', 'CONFIG_NRF_RTC_TIMER_USER_CHAN_COUNT=2') + $hrmBatteryAsserts }
    @{ dir='node_lp_pdq';     board='nrf54l15dk/nrf54l15/cpuapp';    sensor='SIMULATED'; conf='lowpower.conf;power_diag_quiet.conf'; lp=$true; lowpower=$true; overlay=$senseL15; sense=$senseL15Dts; assert_config=@('CONFIG_RADIANT_POWER_DIAG=y', 'CONFIG_RADIANT_POWER_DIAG_LOG_S=0', 'CONFIG_RADIANT_NRF_LP_STATS=y') + $hrmBatteryAsserts }
    # The named dual-radio preset (dual.conf: BLE + DIS + strict product
    # identity) with the checked-in TEST identity, on both SoC families.
    # Asserted: strict on, the shared BLE layer and DIS in, the identity
    # values landed. The 52840 row is build-verified only.
    @{ dir='node_dual';       board='nrf54l15dk/nrf54l15/cpuapp';    sensor='SIMULATED'; conf='dual.conf;../../tests/product_test.conf'; ble=$true; assert_config=@('CONFIG_RADIANT_PRODUCT_STRICT=y', 'CONFIG_RADIANT_BLE=y', 'CONFIG_BT_DIS=y', 'CONFIG_RADIANT_PRODUCT_MANUFACTURER_ID=65534', '# CONFIG_BT_DIS_PNP is not set', 'CONFIG_HRM_SENSOR_SIM_CONTACT_BUTTON=y') + $hrmDualAsserts }
    @{ dir='node_dual_52840'; board='nrf52840dk/nrf52840';           sensor='SIMULATED'; conf='dual.conf;../../tests/product_test.conf'; ble=$true; assert_config=@('CONFIG_RADIANT_PRODUCT_STRICT=y', 'CONFIG_RADIANT_BLE=y', 'CONFIG_BT_DIS=y') + $hrmDualAsserts }
    # The same preset with NO product identity must FAIL TO CONFIGURE: the
    # strict check is the only thing between a manufacturer and a shipped
    # image that says "manufacturer 255". The row passes when west fails and
    # the log names the refusal.
    @{ dir='node_dual_fail';  board='nrf54l15dk/nrf54l15/cpuapp';    sensor='SIMULATED'; conf='dual.conf'; expect_fail='CONFIG_RADIANT_PRODUCT_STRICT refuses this product identity' }
)

# ---- The treadmill -----------------------------------------------------------
#
# apps/treadmill, the fitness-equipment reference design. A third list for the
# same reason $nodeTargets isn't part of $targets, with its own fields:
# TREADMILL_SOURCE (SIMULATED/CUSTOM, not HRM_SENSOR's three arms) and its own
# BLE symbol set (TREADMILL_BLE selects RADIANT_BLE_RSCS and BT_SMP, not HRM's set).
#
# Asserted below: the HAL backend and source arm (same rationale as the node
# rows), CONFIG_TREADMILL_ANT_SDM in BOTH directions (fec_only proves the
# coexistence fallback still configures - a fallback nobody compiles is not a
# fallback), and on BLE rows, TREADMILL_BLE plus the four symbols it
# select/default rather than sets directly.
$treadmillProvAsserts = @('CONFIG_RADIANT_SEC_PROVENANCE=y', 'CONFIG_RADIANT_SEC_PROVENANCE_PSA=y',
    'CONFIG_TREADMILL_PROVENANCE_SOURCE_MOTOR=y', 'CONFIG_SHELL=y', 'CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=4',
    '# CONFIG_RADIANT_SEC_PROVENANCE_SIZE_STUB is not set', '# CONFIG_DEVMEM_SHELL is not set',
    '# CONFIG_KERNEL_SHELL is not set')
$treadmillTargets = @(
    @{ dir='tread_l15';      board='nrf54l15dk/nrf54l15/cpuapp'; source='SIMULATED'; conf=$null;                  sdm=$true }
    # The other half of radiant/Kconfig's `SOC_COMPATIBLE_NRF52X ||
    # SOC_COMPATIBLE_NRF54LX`. ANT+ only - no nRF52 bench slot for the BLE arm
    # (SDC + MPSL + gate + two GATT services + SMP, untested on that family).
    # See apps/treadmill/boards/nrf52840dk_nrf52840.overlay.
    @{ dir='tread_52840dk';  board='nrf52840dk/nrf52840';        source='SIMULATED'; conf=$null;                  sdm=$true }
    # One ANT+ master instead of two - the coexistence fallback, compiled so
    # it cannot rot. Two masters at 8192 and 8134 counts beat against each
    # other with a period of about 35 s; that mix alongside BLE is
    # measured in docs/evidence/treadmill/section7-history.md (7.6).
    @{ dir='tread_fec_only'; board='nrf54l15dk/nrf54l15/cpuapp'; source='SIMULATED'; conf='fec_only.conf';        sdm=$false }
    @{ dir='tread_ble';      board='nrf54l15dk/nrf54l15/cpuapp'; source='SIMULATED'; conf='ble.conf';             sdm=$true; ble=$true }
    # The heaviest configuration here: two masters, one slave, BLE with SMP
    # and a bonding store - the row that decides whether the RAM budget holds
    # (RAM, not flash, is the constraint on this part; see the Matter spike).
    @{ dir='tread_ble_hr';   board='nrf54l15dk/nrf54l15/cpuapp'; source='SIMULATED'; conf='ble.conf;hr_rx.conf';  sdm=$true; ble=$true; hr=$true }
    # The arm with no source: must LINK (an integrator's first build failing
    # for an unrelated reason is expensive) and report a stopped belt rather
    # than falling back to the simulator.
    @{ dir='tread_custom';   board='nrf54l15dk/nrf54l15/cpuapp'; source='CUSTOM';    conf='source_custom.conf';   sdm=$true }
    # The named dual-radio preset with the TEST identity, and without any
    # identity (must fail to configure) - see the node rows above.
    @{ dir='tread_dual';       board='nrf54l15dk/nrf54l15/cpuapp'; source='SIMULATED'; conf='dual.conf;../../tests/product_test.conf'; sdm=$true; ble=$true; assert_config=@('CONFIG_RADIANT_PRODUCT_STRICT=y', 'CONFIG_RADIANT_BLE=y', 'CONFIG_BT_DIS=y', 'CONFIG_RADIANT_PRODUCT_MANUFACTURER_ID=65534',
        # The enabled profiles: FTMS (the shared core, treadmill machine type), RSC, FE-C (always
        # built into CONFIG_TREADMILL; the arbiter gates its control pages) and SDM.
        'CONFIG_RADIANT_BLE_FTMS=y', 'CONFIG_RADIANT_BLE_FTMS_TREADMILL=y', 'CONFIG_TREADMILL=y',
        # RSC is the module's radiant_ble_rscs (Phase 4 of the BLE plan), never NCS's bt_rscs.
        'CONFIG_RADIANT_BLE_RSCS=y', 'CONFIG_RADIANT_BLE_RSCS_CONTROL_POINT=y', '# CONFIG_BT_RSCS is not set',
        'CONFIG_RADIANT_CTRL_ARBITER=y', 'CONFIG_TREADMILL_ANT_SDM=y',
        # The advertised capabilities, and the safety default that remote start stays off.
        'CONFIG_TREADMILL_CAP_SPEED_TARGET=y', 'CONFIG_TREADMILL_CAP_INCLINE_TARGET=y', '# CONFIG_TREADMILL_REMOTE_START is not set',
        # Equipment bonding.
        'CONFIG_RADIANT_BLE_PAIRING_WINDOW=y') }
    @{ dir='tread_dual_fail';  board='nrf54l15dk/nrf54l15/cpuapp'; source='SIMULATED'; conf='dual.conf'; sdm=$true; expect_fail='CONFIG_RADIANT_PRODUCT_STRICT refuses this product identity' }
    # Device provenance, the time and distance class (provision.conf, provenance
    # package 9): FE-C only - section 12 has no manifest sibling for SDM's 0x7C -
    # serving through the slot-3 seam, with the shell `prov cert` needs. Both
    # target SoCs, as release.yml's zero-cost job builds them for its size row.
    @{ dir='tread_prov_l15';   board='nrf54l15dk/nrf54l15/cpuapp'; source='SIMULATED'; conf='provision.conf'; sdm=$false; assert_config=$treadmillProvAsserts }
    @{ dir='tread_prov_52840'; board='nrf52840dk/nrf52840';        source='SIMULATED'; conf='provision.conf'; sdm=$false; assert_config=$treadmillProvAsserts }
    # The combination apps/treadmill/CMakeLists.txt refuses with it: SDM back on
    # (ruling R149: FE-C only in milestone 1). And provenance with BLE, which
    # builds: the key store keeps Zephyr's generic PSA-core default of 16 slots
    # (SMP peaks at one or two transient keys) and adds provenance's four
    # (MBEDTLS_PSA_KEY_SLOT_COUNT=20, apps/treadmill/Kconfig).
    @{ dir='tread_prov_sdm_fail'; board='nrf54l15dk/nrf54l15/cpuapp'; source='SIMULATED'; conf='provision.conf;tests/provision_sdm.conf'; sdm=$true; expect_fail='CONFIG_RADIANT_SEC_PROVENANCE with CONFIG_TREADMILL_ANT_SDM' }
    @{ dir='tread_prov_ble'; board='nrf54l15dk/nrf54l15/cpuapp'; source='SIMULATED'; conf='provision.conf;ble.conf'; sdm=$false; ble=$true; assert_config=@('CONFIG_RADIANT_SEC_PROVENANCE=y', 'CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=20', '# CONFIG_DEVMEM_SHELL is not set') }
)

$trainerDualAsserts = @('CONFIG_RADIANT_PRODUCT_STRICT=y', 'CONFIG_RADIANT_BLE=y', 'CONFIG_BT_DIS=y',
    'CONFIG_RADIANT_PRODUCT_MANUFACTURER_ID=65534',
    'CONFIG_RADIANT_BLE_FTMS=y', 'CONFIG_RADIANT_BLE_FTMS_INDOOR_BIKE=y', 'CONFIG_SMART_TRAINER=y',
    'CONFIG_RADIANT_CTRL_ARBITER=y',
    'CONFIG_SMART_TRAINER_CAP_ERG=y', 'CONFIG_SMART_TRAINER_CAP_RESISTANCE=y', 'CONFIG_SMART_TRAINER_CAP_SIM=y',
    'CONFIG_RADIANT_BLE_PAIRING_WINDOW=y')
$trainerLobjAsserts = $trainerDualAsserts + @('CONFIG_SMART_TRAINER_BLE_PROVENANCE=y',
    'CONFIG_RADIANT_SEC_PROVENANCE_BLE=y', 'CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ=y',
    'CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ_MAX_BYTES=16384')
# ---- The smart trainer ---------------------------------------------------------
#
# apps/smart_trainer, the FE-C + FTMS Indoor Bike reference design (Phase 4).
# A fifth list, shaped like $treadmillTargets: SMART_TRAINER_SOURCE and its own
# BLE symbol set. -Only matches the directory, so -Only "trainer*" builds these.
# NOT apps/trainer (the ACK-fault simulator), which has no rows here: release.yml
# builds it.
$trainerTargets = @(
    @{ dir='trainer_l15';      board='nrf54l15dk/nrf54l15/cpuapp'; source='SIMULATED'; conf=$null }
    @{ dir='trainer_52840dk';  board='nrf52840dk/nrf52840';        source='SIMULATED'; conf=$null }
    @{ dir='trainer_ble';      board='nrf54l15dk/nrf54l15/cpuapp'; source='SIMULATED'; conf='ble.conf'; ble=$true }
    @{ dir='trainer_custom';   board='nrf54l15dk/nrf54l15/cpuapp'; source='CUSTOM';    conf='source_custom.conf' }
    # The named dual-radio preset with the TEST identity, on both SoC families,
    # and without any identity (must fail to configure). Asserted: strict
    # identity, DIS, the FTMS Indoor Bike machine, the FE-C profile (always in
    # CONFIG_SMART_TRAINER) behind the arbiter, the three advertised
    # capabilities, and equipment bonding.
    @{ dir='trainer_dual';       board='nrf54l15dk/nrf54l15/cpuapp'; source='SIMULATED'; conf='dual.conf;../../tests/product_test.conf'; ble=$true; assert_config=$trainerDualAsserts }
    @{ dir='trainer_dual_52840'; board='nrf52840dk/nrf52840';        source='SIMULATED'; conf='dual.conf;../../tests/product_test.conf'; ble=$true; assert_config=$trainerDualAsserts }
    @{ dir='trainer_dual_fail';  board='nrf54l15dk/nrf54l15/cpuapp'; source='SIMULATED'; conf='dual.conf'; expect_fail='CONFIG_RADIANT_PRODUCT_STRICT refuses this product identity' }
    # Experimental large-object carriage (ADR 0030, test images only) over BLE
    # provenance, on both SoC families: the "on" image of release.yml's
    # zero-cost large-object size row, so a compile break shows up here too.
    @{ dir='trainer_lobj';       board='nrf54l15dk/nrf54l15/cpuapp'; source='SIMULATED'; conf='dual.conf;../../tests/product_test.conf;provenance_ble.conf;provenance_large_obj.conf'; ble=$true; assert_config=$trainerLobjAsserts }
    @{ dir='trainer_lobj_52840'; board='nrf52840dk/nrf52840';        source='SIMULATED'; conf='dual.conf;../../tests/product_test.conf;provenance_ble.conf;provenance_large_obj.conf'; ble=$true; assert_config=$trainerLobjAsserts }
)

# ---- The power meter -------------------------------------------------------
#
# apps/power_meter, the simulated ANT+ Bicycle Power sensor (release.yml's
# build-power-meter job builds the two plain rows too, with the provenance
# cost report). Its own list: no sensor or source choice, device provenance on
# by default. -Only matches the directory: -Only "pm_*".
#
# Asserted below: the HAL, provenance on (it stays on in the battery build;
# it costs no crypto per update), BT off (on, with the MPSL gate, in the pm_dual rows), RADIANT_NRF_LOW_POWER in both
# directions, and on the lowpower rows SERIAL, LOG and SHELL off, the sw0
# sense mask in zephyr.dts and the board's DC/DC main stage, plus each row's
# own lines. The battery preset is lowpower.conf (POWER_METER_BATTERY) with
# boards/sense_wake_<board>.overlay; see docs/battery-builds.md.
$pmBatteryAsserts = @('CONFIG_POWER_METER_BATTERY=y', 'CONFIG_POWER_METER_IDLE_SLEEP_S=120',
    'CONFIG_POWER_METER_SIM_BUTTON=y')
$pmPlainAsserts = @('CONFIG_SHELL=y', '# CONFIG_POWER_METER_BATTERY is not set', 'CONFIG_POWER_METER_IDLE_SLEEP_S=0',
    '# CONFIG_POWER_METER_SIM_BUTTON is not set')
$pmDualAsserts = @('CONFIG_POWER_METER_BLE=y', 'CONFIG_RADIANT_BLE=y', 'CONFIG_RADIANT_BLE_CPS=y',
    'CONFIG_RADIANT_BLE_SC=y', 'CONFIG_RADIANT_SENSOR_POWER=y', 'CONFIG_BT_DIS=y',
    'CONFIG_RADIANT_PRODUCT_STRICT=y', 'CONFIG_RADIANT_PRODUCT_MANUFACTURER_ID=65534',
    'CONFIG_RADIANT_NODE_IDENT=y', 'CONFIG_RADIANT_PRODUCT_APP_UNIT_BOOT=y',
    'CONFIG_BT_DEVICE_APPEARANCE=1156', 'CONFIG_RADIANT_SENSOR_SETTINGS=y',
    'CONFIG_BT_GATT_CACHING=y', 'CONFIG_BT_GATT_SERVICE_CHANGED=y', 'CONFIG_SHELL=y')
$powerMeterTargets = @(
    @{ dir='pm_l15';         board='nrf54l15dk/nrf54l15/cpuapp'; conf=$null;           lp=$false; assert_config=$pmPlainAsserts }
    @{ dir='pm_52840dk';     board='nrf52840dk/nrf52840';        conf=$null;           lp=$false; assert_config=$pmPlainAsserts }
    # The battery build on both DKs. Build-only on any board without a debug
    # probe: a console-free image leaves nothing to recover it over USB.
    @{ dir='pm_l15_lp';      board='nrf54l15dk/nrf54l15/cpuapp'; conf='lowpower.conf'; lp=$true; lowpower=$true; overlay=$senseL15;   sense=$senseL15Dts;   assert_config=$pmBatteryAsserts }
    @{ dir='pm_52840_lp';    board='nrf52840dk/nrf52840';        conf='lowpower.conf'; lp=$true; lowpower=$true; overlay=$sense52840; sense=$sense52840Dts; assert_config=@('CONFIG_NRF_RTC_TIMER_USER_CHAN_COUNT=2') + $pmBatteryAsserts }
    # The P3 bench image (idle sleep): the battery build plus the power proxy
    # over SWD (radiant_power_diag, radiant_nrf_lp_stats) and the console and
    # shell back on last, for `meter` and the sleep/wake log lines.
    @{ dir='pm_l15_lp_bench'; board='nrf54l15dk/nrf54l15/cpuapp'; conf='lowpower.conf;power_diag_quiet.conf;console_on.conf'; lp=$true; overlay=$senseL15; sense=$senseL15Dts;
       assert_config=@('CONFIG_RADIANT_POWER_DIAG=y', 'CONFIG_RADIANT_POWER_DIAG_LOG_S=0', 'CONFIG_RADIANT_NRF_LP_STATS=y', 'CONFIG_SHELL=y', 'CONFIG_LOG=y', 'CONFIG_SERIAL=y') + $pmBatteryAsserts }
    # The named dual-radio preset (dual.conf: ANT+ 0x0B + BLE CPS, strict
    # identity) with the TEST identity on both SoC families, and without any
    # identity (must fail to configure). Asserted beside the BLE interlock
    # below: the CPS and the publisher, DIS, strict identity and the node
    # identity it needs, the Cycling: Power Sensor appearance (0x0484 =
    # 1156), the persisted sensor settings, and GATT caching / Service
    # Changed (the service set varies with Kconfig, so a bonded phone needs
    # the database hash).
    @{ dir='pm_dual';        board='nrf54l15dk/nrf54l15/cpuapp'; conf='dual.conf;../../tests/product_test.conf'; lp=$false; ble=$true; assert_config=$pmDualAsserts }
    @{ dir='pm_dual_52840';  board='nrf52840dk/nrf52840';        conf='dual.conf;../../tests/product_test.conf'; lp=$false; ble=$true; assert_config=$pmDualAsserts }
    @{ dir='pm_dual_fail';   board='nrf54l15dk/nrf54l15/cpuapp'; conf='dual.conf'; expect_fail='CONFIG_RADIANT_PRODUCT_STRICT refuses this product identity' }
)

# ---- The heart-rate transmitter sample ---------------------------------------
#
# radiant/samples/hr_transmitter, the battery-node demonstration. A fourth list:
# no ANT_RADIO axis and no -DRADIANT_BACKEND (the sample has no backend-selection
# CMake; radiant/Kconfig picks the radio the SoC has), so each row names the HAL
# it must end up with and the build asserts it. Not affected by -RadiantBackend.
#
# The image goes to dist\ for bench flashing; none of these is a release
# artifact. -Only matches the build directory only, as for the node rows, so
# dongle patterns that match $targets' artifact names ("*nrf54l15dk*",
# "*launchxl*") do not also build these. "*promicro*" still matches
# hrtx_promicro_lp by its directory name. -Only "hrtx_*", -Only "ti_hr_tx*".
#
# Asserted below: CONFIG_RADIANT_NRF_LOW_POWER exactly on the lp rows
# (lowpower.conf implies it: on with the LF crystal on the nRF54L15 and, since
# power plan pass B5, the nRF52840; off on the Pro Micro's synth.conf variant,
# whose LF clock is synthesised from the HFXO the option exists to release),
# the HAL,
# CONFIG_SERIAL and CONFIG_LOG off on the lowpower.conf
# rows (no UART driver linked means no UARTE is ever enabled, which is the point
# of that fragment), CONFIG_HR_TX_ONE_WAY in both directions, on the
# DC/DC row the regulator modes read back from zephyr.dts, and each row's own
# assert_config lines (exact .config lines, for the TI rows' XOSC_HF release).
$sampleTargets = @(
    @{ dir='hrtx_l15';         board='nrf54l15dk/nrf54l15/cpuapp';     artifact='radiant_hrtx_nrf54l15dk.hex';          pkg='hex'; radiant='nrf'; conf=$null;                        lowpower=$false; one_way=$false; lp=$false }
    @{ dir='hrtx_l15_lp';      board='nrf54l15dk/nrf54l15/cpuapp';     artifact='radiant_hrtx_nrf54l15dk_lp.hex';       pkg='hex'; radiant='nrf'; conf='lowpower.conf';              lowpower=$true;  one_way=$false; lp=$true }
    # The third arm of a power A/B: lowpower plus transmit-only (MASTER_TX_ONLY).
    @{ dir='hrtx_l15_lp_1way'; board='nrf54l15dk/nrf54l15/cpuapp';     artifact='radiant_hrtx_nrf54l15dk_lp_1way.hex';  pkg='hex'; radiant='nrf'; conf='lowpower.conf;one_way.conf'; lowpower=$true;  one_way=$true;  lp=$true }
    # Plus REG1 on DC/DC (dcdc_promicro.overlay; owner confirmed the clone's
    # DCC inductors 2026-11-18). REG0 stays as the board leaves it.
    @{ dir='hrtx_promicro_lp'; board='promicro_nrf52840/nrf52840/uf2'; artifact='radiant_hrtx_promicro_lp.uf2';         pkg='uf2'; radiant='nrf'; conf='lowpower.conf';              lowpower=$true;  one_way=$false; overlay='dcdc_promicro.overlay'; dcdc=$true; lp=$true; assert_config=@('CONFIG_NRF_RTC_TIMER_USER_CHAN_COUNT=2', 'CONFIG_RADIANT_NRF_LP_HFXO_STARTUP_US=500') }
    # The same board without its 32 kHz crystal (apps/dongle's synth.conf:
    # LFCLK synthesised from the HFXO): lowpower.conf's imply must drop the
    # HFXO release there, cleanly, and leave RTC1's user channels at 0.
    @{ dir='hrtx_promicro_lp_synth'; board='promicro_nrf52840/nrf52840/uf2'; artifact='radiant_hrtx_promicro_lp_synth.uf2'; pkg='uf2'; radiant='nrf'; conf='lowpower.conf;../../../apps/dongle/synth.conf'; lowpower=$true; one_way=$false; lp=$false; assert_config=@('CONFIG_CLOCK_CONTROL_NRF_K32SRC_SYNTH=y', 'CONFIG_NRF_RTC_TIMER_USER_CHAN_COUNT=0') }
    # Its bench variant (power plan pass B5's gate): the same HFXO release plus
    # the power-diag log line and radiant_nrf_lp_stats, on the USB CDC console
    # (console_cdc_promicro.conf/.overlay come last). USB holds the HFXO while
    # it is up, so only the stack's own request duty means anything here.
    @{ dir='hrtx_promicro_lp_pd'; board='promicro_nrf52840/nrf52840/uf2'; artifact='radiant_hrtx_promicro_lp_pd.uf2'; pkg='uf2'; radiant='nrf'; conf='lowpower.conf;power_diag.conf;console_cdc_promicro.conf'; lowpower=$false; one_way=$false; overlay='dcdc_promicro.overlay;console_cdc_promicro.overlay'; dcdc=$true; lp=$true; assert_config=@('CONFIG_RADIANT_POWER_DIAG=y', 'CONFIG_RADIANT_NRF_LP_STATS=y', 'CONFIG_BOARD_SERIAL_BACKEND_CDC_ACM=y', 'CONFIG_LOG=y', 'CONFIG_SERIAL=y', 'CONFIG_UART_CONSOLE=y') }
)
# ---- The speed/cadence sensor sample -----------------------------------------
#
# radiant/samples/csc_sensor, the module-level dual-radio example: ANT+ only,
# BLE only and both, on both DKs (ANT+ only also on the nRF52 DK), with sysbuild and the image-scoped
# csc_sensor_EXTRA_CONF_FILE the README tells a user to type. Asserted below:
# the HAL (nrf with the live-radio check on the ANT+ presets; none on the BLE
# one, which links no radio backend), one channel on the ANT+ presets, the
# MPSL gate and the SoftDevice Controller on the dual ones, and the row's own
# lines. csc_nogate is CONFIG_BT reached without CSC_SENSOR_BLE, so without the
# gate: it must be refused, not built on the null radio. -Only "csc_*".
$cscAntAsserts = @('CONFIG_CSC_SENSOR_ANT=y', 'CONFIG_RADIANT_BACKEND_NRF=y', 'CONFIG_RADIANT_BACKEND_REQUIRE_LIVE=y',
    'CONFIG_RADIANT_MAX_CHANNELS=1', 'CONFIG_CSC_SENSOR_DEVICE_TYPE=0x79')
$cscBleAsserts = @('CONFIG_CSC_SENSOR_BLE=y', 'CONFIG_RADIANT_BLE_CSCS=y', 'CONFIG_RADIANT_BLE_CSCS_WHEEL=y',
    'CONFIG_RADIANT_BLE_CSCS_CRANK=y', 'CONFIG_RADIANT_SENSOR_CSC=y', 'CONFIG_BT_DEVICE_APPEARANCE=1157', 'CONFIG_BT_PERIPHERAL_PREF_TIMEOUT=400')
$cscDualAsserts = $cscAntAsserts + $cscBleAsserts + @('CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y', 'CONFIG_BT_LL_SOFTDEVICE=y', 'CONFIG_MPSL_TIMESLOT_SESSION_COUNT=2')
$cscTargets = @(
    @{ dir='csc_ant';        board='nrf54l15dk/nrf54l15/cpuapp'; conf='ant.conf';  assert_config=$cscAntAsserts + @('# CONFIG_BT is not set') }
    @{ dir='csc_ant_52840';  board='nrf52840dk/nrf52840';        conf='ant.conf';  assert_config=$cscAntAsserts + @('# CONFIG_BT is not set') }
    # The nRF52 DK, as itself and standing in for the two 192 KB / 24 KB parts.
    @{ dir='csc_ant_52832';  board='nrf52dk/nrf52832';           conf='ant.conf';  assert_config=$cscAntAsserts + @('# CONFIG_BT is not set') }
    @{ dir='csc_ant_52810';  board='nrf52dk/nrf52810';           conf='ant.conf';  assert_config=$cscAntAsserts + @('# CONFIG_BT is not set') }
    @{ dir='csc_ant_52805';  board='nrf52dk/nrf52805';           conf='ant.conf';  assert_config=$cscAntAsserts + @('# CONFIG_BT is not set') }
    @{ dir='csc_ble';        board='nrf54l15dk/nrf54l15/cpuapp'; conf='ble.conf';  assert_config=$cscBleAsserts + @('CONFIG_RADIANT_BACKEND_NONE=y', '# CONFIG_CSC_SENSOR_ANT is not set') }
    @{ dir='csc_ble_52840';  board='nrf52840dk/nrf52840';        conf='ble.conf';  assert_config=$cscBleAsserts + @('CONFIG_RADIANT_BACKEND_NONE=y', '# CONFIG_CSC_SENSOR_ANT is not set') }
    @{ dir='csc_dual';       board='nrf54l15dk/nrf54l15/cpuapp'; conf='dual.conf'; assert_config=$cscDualAsserts }
    @{ dir='csc_dual_52840'; board='nrf52840dk/nrf52840';        conf='dual.conf'; assert_config=$cscDualAsserts }
    @{ dir='csc_nogate';     board='nrf54l15dk/nrf54l15/cpuapp'; conf='ant.conf;nogate.conf'; expect_fail='building the NULL radio backend' }
)

# ---- The weight scale simulator ------------------------------------------------
#
# apps/scale: the same four builds and checks as release.yml's step "The weight
# scale simulator builds, with and without provenance", without sysbuild as its
# README builds it. `want` is the line that shows the row's option took effect.
# -Only "scale_*".
$scaleTargets = @(
    @{ dir='scale_l15';     board='nrf54l15dk/nrf54l15/cpuapp'; extra=@();                                      want='CONFIG_RADIANT_SEC_PROVENANCE=y' }
    @{ dir='scale_52840';   board='nrf52840dk/nrf52840';        extra=@();                                      want='CONFIG_RADIANT_SEC_PROVENANCE=y' }
    @{ dir='scale_l15_off'; board='nrf54l15dk/nrf54l15/cpuapp'; extra=@('-DCONFIG_RADIANT_SEC_PROVENANCE=n');   want='# CONFIG_RADIANT_SEC_PROVENANCE is not set' }
    @{ dir='scale_l15_ble'; board='nrf54l15dk/nrf54l15/cpuapp'; extra=@('-DEXTRA_CONF_FILE=ble.conf');          want='CONFIG_RADIANT_BLE_WSS=y' }
)

# The TI LaunchXL, under the same hal_ti condition as the dongle_ti rows above
# (skipped with their message when it is absent). Not in the sample's
# sample.yaml: CI has no hal_ti.
if ($Backend -eq 'core' -and $halTiModule) {
    $sampleTargets += @{ dir='ti_hr_tx'; board='cc26x2r1_launchxl'; artifact='radiant_hrtx_cc26x2r1_launchxl.hex'; pkg='hex'; radiant='cc26xx'; conf=$null; lowpower=$false; one_way=$false; modules=$halTiModule; assert_config=@('# CONFIG_RADIANT_CC26XX_XOSC_HF_RELEASE is not set') }
    # Battery build: XOSC_HF released while the RF core is off, console off
    # (ti_lowpower.conf; see radiant/src/radiant_ti_rf_hwattrs.c).
    $sampleTargets += @{ dir='ti_hr_tx_lp'; board='cc26x2r1_launchxl'; artifact='radiant_hrtx_cc26x2r1_launchxl_lp.hex'; pkg='hex'; radiant='cc26xx'; conf='ti_lowpower.conf'; lowpower=$true; one_way=$false; modules=$halTiModule; assert_config=@('CONFIG_RADIANT_CC26XX_XOSC_HF_RELEASE=y', 'CONFIG_RADIANT_CC26XX_RF_HWATTRS=y', '# CONFIG_RADIANT_POWER_DIAG is not set') }
    # Its bench variant: the same release plus the power-diag log line
    # (rfon_pm, pudur_us, cold, txl). console_on.conf comes last and turns the
    # log and console back on.
    $sampleTargets += @{ dir='ti_hr_tx_lp_pd'; board='cc26x2r1_launchxl'; artifact='radiant_hrtx_cc26x2r1_launchxl_lp_pd.hex'; pkg='hex'; radiant='cc26xx'; conf='ti_lowpower.conf;power_diag.conf;console_on.conf'; lowpower=$false; one_way=$false; modules=$halTiModule; assert_config=@('CONFIG_RADIANT_CC26XX_XOSC_HF_RELEASE=y', 'CONFIG_RADIANT_CC26XX_RF_HWATTRS=y', 'CONFIG_RADIANT_POWER_DIAG=y', 'CONFIG_LOG=y', 'CONFIG_SERIAL=y', 'CONFIG_UART_CONSOLE=y') }
}

# ---- The starter bike light --------------------------------------------------
#
# apps/bike_light with light.conf;module.conf, what a maker is told to build;
# the boards of bike_light.light in its sample.yaml. ci.yml's bike-light job
# builds the same four and reads back the same lines.
$lightTargets = @(
    @{ dir='light_feather'; board='adafruit_feather_nrf52840/nrf52840/uf2' }
    @{ dir='light_nrf52dk'; board='nrf52dk/nrf52832' }
    @{ dir='light_l15';     board='nrf54l15dk/nrf54l15/cpuapp' }
    # Without group sync across riders: two channels, no beacon and no scan.
    @{ dir='light_nrf52dk_nosync'; board='nrf52dk/nrf52832'; nosync=$true }
)
$lightAsserts = @('CONFIG_RADIANT_BACKEND_NRF=y', 'CONFIG_BIKE_LIGHT_PRODUCT=y', 'CONFIG_BIKE_LIGHT_CERTIFIED_MODULE=y',
    'CONFIG_RADIANT_NRF_TX_BLE_1MBIT=y', '# CONFIG_SHELL is not set', '# CONFIG_SERIAL is not set',
    'CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=2048')
$lightSyncAsserts = @('CONFIG_RADIANT_LIGHT_GROUP_SYNC=y', 'CONFIG_RADIANT_MAX_CHANNELS=4')
$lightNoSyncAsserts = @('# CONFIG_RADIANT_LIGHT_GROUP_SYNC is not set', 'CONFIG_RADIANT_MAX_CHANNELS=2')

# ---- The bare-metal ports ----------------------------------------------------
#
# radiant/port/ch572 and radiant/port/phy62xx: CMake alone, no west and no
# Zephyr. Both need a vendor's SDK, which is never in this repository.
# `pairing`: whether BLE_SECURITY's code must be in the image. `expect_fail`:
# the build must be refused and the log must say this. `sync`: whether the light
# has group sync (LIGHT_GROUP_SYNC), read back from the image's symbols. `off`: $false
# for a CH572 light without a button, which has no off mode.
$bareTargets = @(
    @{ dir='ch572_light';        port='ch572';   app='light';   elf='ch572_light'; sync=$true }
    # As a product: no console, and no way to the loader without a USB host.
    @{ dir='ch572_light_product'; port='ch572';  app='light';   elf='ch572_light'; sync=$true; extra=@('-DLIGHT_DEFINES=LIGHT_CONSOLE=0;CH572_RESCUE_USB_MS=0') }
    @{ dir='ch572_light_nosync'; port='ch572';   app='light';   elf='ch572_light'; sync=$false; extra=@('-DLIGHT_DEFINES=LIGHT_GROUP_SYNC=0') }
    # No button: no off mode, so no code of it lies over .bss.
    @{ dir='ch572_light_nobutton'; port='ch572'; app='light';   elf='ch572_light'; sync=$true; off=$false; extra=@('-DLIGHT_DEFINES=LIGHT_BUTTON_GPIO=-1') }
    @{ dir='ch572_hr';           port='ch572';   app='hr';      elf='ch572_hr' }
    @{ dir='ch572_trainer';      port='ch572';   app='trainer'; elf='ch572_trainer'; extra=@('-DBLE_SECURITY=ON');  pairing=$true }
    @{ dir='ch572_trainer_open'; port='ch572';   app='trainer'; elf='ch572_trainer'; extra=@('-DBLE_SECURITY=OFF'); pairing=$false }
    # As a product: a pairing button and its light, here on PA5 and PA4.
    @{ dir='ch572_trainer_button'; port='ch572'; app='trainer'; elf='ch572_trainer'; extra=@('-DBLE_PAIR_BUTTON=5', '-DBLE_PAIR_LIGHT=4'); pairing=$true; button=$true }
    # Group sync does not fit in the PB-03F beside the console, so it is off there, and
    # asking for it is refused. It is on without the console, or with the ROM's RAM
    # (not proven on a chip yet: radiant/port/phy62xx/README.md, "RAM").
    @{ dir='pb03f_light';        port='phy62xx'; app='light';   elf='radiant_light'; sync=$false }
    @{ dir='pb03f_light_sync_fail'; port='phy62xx'; app='light'; elf='radiant_light'; extra=@('-DLIGHT_DEFINES=LIGHT_GROUP_SYNC=1'); expect_fail='LIGHT_GROUP_SYNC does not fit beside the console' }
    # A bigger console buffer leaves less than 2 KB of stack: phy62xx.ld refuses it.
    @{ dir='pb03f_light_stack_fail'; port='phy62xx'; app='light'; elf='radiant_light'; extra=@('-DLIGHT_DEFINES=PHY62XX_UART_TX_RING=4096'); expect_fail='less than PHY62XX_STACK_MIN of SRAM is left for the stack' }
    @{ dir='pb03f_light_nocon';  port='phy62xx'; app='light';   elf='radiant_light'; sync=$true; extra=@('-DLIGHT_DEFINES=LIGHT_CONSOLE=0;LIGHT_DEVICE_NUMBER=23199') }
    @{ dir='pb03f_light_nocon_nosync'; port='phy62xx'; app='light'; elf='radiant_light'; sync=$false; extra=@('-DLIGHT_DEFINES=LIGHT_CONSOLE=0;LIGHT_DEVICE_NUMBER=23199;LIGHT_GROUP_SYNC=0') }
    @{ dir='pb03f_light_rom_ram'; port='phy62xx'; app='light';  elf='radiant_light'; sync=$true; extra=@('-DPHY62XX_ROM_RAM=ON') }
    # As a product with it: 5 KB of stack. Not the default, see README.md, "RAM".
    @{ dir='pb03f_light_nocon_rom_ram'; port='phy62xx'; app='light'; elf='radiant_light'; sync=$true; extra=@('-DPHY62XX_ROM_RAM=ON', '-DLIGHT_DEFINES=LIGHT_CONSOLE=0;LIGHT_DEVICE_NUMBER=23199') }
    # ANT+ only. The link refuses less than 2 KB of stack.
    @{ dir='pb03f_trainer';      port='phy62xx'; app='trainer'; elf='phy62xx_trainer'; radio='ant' }
    # Bluetooth only, and the bench image that times its answers.
    @{ dir='pb03f_trainer_ble';  port='phy62xx'; app='trainer_ble'; elf='phy62xx_trainer_ble'; pairing=$false; radio='ble' }
    @{ dir='pb03f_ble_bench';    port='phy62xx'; app='ble_bench'; elf='ble_bench' }
    # LIGHT_CERTIFIED_MODULE (port/light/light_config.h): what builds and what is refused.
    @{ dir='ch572_light_cert';   port='ch572';   app='light';   elf='ch572_light'; sync=$true; extra=@('-DLIGHT_DEFINES=LIGHT_CERTIFIED_MODULE=1', '-DCH572_MOD_INDEX=0') }
    @{ dir='ch572_light_cert_mod_fail'; port='ch572'; app='light'; elf='ch572_light'; extra=@('-DLIGHT_DEFINES=LIGHT_CERTIFIED_MODULE=1'); expect_fail='needs modulation index 0.5' }
    @{ dir='ch572_light_cert_power_fail'; port='ch572'; app='light'; elf='ch572_light'; extra=@('-DLIGHT_DEFINES=LIGHT_CERTIFIED_MODULE=1;LIGHT_TX_POWER_LEVEL=5', '-DCH572_MOD_INDEX=0'); expect_fail='LIGHT_TX_POWER_LEVEL is above +4 dBm' }
    @{ dir='pb03f_light_cert';   port='phy62xx'; app='light';   elf='radiant_light'; sync=$false; extra=@('-DLIGHT_DEFINES=LIGHT_CERTIFIED_MODULE=1') }
    @{ dir='pb03f_light_cert_power_fail'; port='phy62xx'; app='light'; elf='radiant_light'; extra=@('-DLIGHT_DEFINES=LIGHT_CERTIFIED_MODULE=1;LIGHT_TX_POWER_LEVEL=4'); expect_fail='LIGHT_TX_POWER_LEVEL is above +4 dBm' }
    # LIGHT_STEADY_ONLY: a button list with a flash mode is refused. Group sync stays:
    # as a main light it carries the group's clock to secondaries that flash.
    @{ dir='ch572_light_steady';  port='ch572';   app='light';   elf='ch572_light'; sync=$true; extra=@('-DLIGHT_DEFINES=LIGHT_STEADY_ONLY=1') }
    @{ dir='ch572_light_steady_button_fail'; port='ch572'; app='light'; elf='ch572_light'; extra=@('-DLIGHT_DEFINES=LIGHT_STEADY_ONLY=1;LIGHT_BUTTON_MODES=1,3,6'); expect_fail='LIGHT_BUTTON_MODES: a mode the light does not advertise' }
    @{ dir='pb03f_light_steady';  port='phy62xx'; app='light';   elf='radiant_light'; sync=$false; extra=@('-DLIGHT_DEFINES=LIGHT_STEADY_ONLY=1') }
    @{ dir='pb03f_light_steady_button_fail'; port='phy62xx'; app='light'; elf='radiant_light'; extra=@('-DLIGHT_DEFINES=LIGHT_STEADY_ONLY=1;LIGHT_BUTTON_MODES=7'); expect_fail='LIGHT_BUTTON_MODES: a mode the light does not advertise' }
)

# ---- The Matter release images ---------------------------------------------
#
# apps/dongle_thread as a signed Matter bridge: sysbuild with MCUboot, Matter
# OTA and generated factory data (test DAC, accepted for the hobby release:
# docs/decisions.md#adr-0027). Each row ships two files: the merged hex for a
# first flash and the .ota for updates.
#
# THE SIGNING KEY. MCUboot checks the image against the key compiled into it,
# so the key decides which updates a board will take. The release uses
# MCUboot's default ed25519 key on purpose (a hobby example has no
# manufacturer key; docs/decisions.md#adr-0027), and so does this row unless
# -MatterKey <pem> or $env:RADIANT_MCUBOOT_KEY names another one.
#
# The row, with the .config lines asserted, is release\shipping.toml's. Checked
# here besides: release.yml's release list, what the linker kept, and the key
# that sysbuild actually used. -Only "matter_*".

# release.yml's RELEASE LIST (.github/actions/assert-kconfig) with the test
# credentials accepted. Keep in step with it.
$matterReleaseRefuse = @(
    'CONFIG_ANT_DONGLE_BENCH_THREAD_CREDENTIALS=y', 'CONFIG_OPENTHREAD_MANUAL_START!=y',
    'CONFIG_OPENTHREAD_OPERATIONAL_DATASET_AUTO_INIT=y', 'CONFIG_ANT_DONGLE_MATTER_BENCH_EP_HW_POKE!=-1',
    'CONFIG_ANT_DONGLE_MATTER_TEST_FAIL_RESTORE_INDEX!=-1', 'CONFIG_ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT!=0',
    'CONFIG_APP_RESTART_TEST=y')
$matterElfSymbols = @('ant_matter_factory_reset_schedule', 'radiant_radio_init', 'radiant_sched_tick',
    'radiant_matter_row', 'radiant_matter_convert', 'radiant_matter_endpoint_for', 'radiant_matter_sink', 'ant_rgb_led_set_mode')
$matterSinks = @('radiant_liveness_sink', 'radiant_matter_glue_sink', 'radiant_rules_sink', 'radiant_matter_sink')
$matterTargets = @(foreach ($r in $shipRows) {
    if ($r.kind -ne 'matter') { continue }
    @{ dir=$r.dir; app=$r.app; board=$r.board; artifact=$r.artifact; ota=$r.artifact_ota; conf=$r.conf; overlay=$r.overlay
       sysbuild_conf=$r.sysbuild_conf; release=$true; assert_config=$r.assert_config; assert_sysbuild=$r.assert_sysbuild }
})

# ---- The Equipment Component Service (EC plan Phase 6) ------------------------
#
# apps/equipment (every kind on every reference device), apps/remote,
# apps/dongle_thread with the controller (ecomp.conf) on and off, the bike
# light the brake relay drives, the two B0 dongle images, and the bench image
# sets. Every row's directory starts with ec_, so -Only "ec_*" builds exactly
# this section and nothing else (no $targets artifact and no other row's
# directory starts with ec_). -Only "ec_eq_*", "ec_rm_*", "ec_dt_*",
# "ec_bench_*" narrow it.
#
# TWO BENCH IMAGE SETS (docs/evidence/bench/2026-12-19-ecomp-runbook.md).
# Bench block B0 decides which one the rest of the sitting uses:
#   mpsl\    the components on dual.conf (RadiANT + BLE on the MPSL gate,
#            with grant extension; the standby-grid kinds also with the
#            adaptive lead: owner ruling 21), and the controller dongle.
#   direct\  the same component images on ant.conf: RadiANT only, the
#            direct nRF backend, no MPSL gate, so no BLE. The fallback if B0
#            shows MPSL bursts failing. There is no direct dongle_thread
#            controller: Thread needs the MPSL gate. In the fallback the PC
#            (tools/ant_component_control.py on an ANT stick) is the
#            RadiANT controller, and the dongle-only steps are not run.
#   common\  images the choice does not touch: the levers (apps/remote is
#            RadiANT only, or BLE only on the null backend), the bike light,
#            and B0's own A/B pair.
# A row with stage= is copied to build\ecomp_<sha>\<set>\<dir>.<hex|uf2>,
# beside manifest.csv (row, board, overlays, flash and RAM bytes, SHA-256).
# <sha> is HEAD's, with -dirty when the tree has uncommitted changes, so the
# set is reproducible from any commit: check it out and run
#   .\scripts\build_all.ps1 -Only "ec_*"
#
# The levers and every RadiANT row of apps/equipment have the timing offset
# (CONFIG_RADIANT_FAST_SLOT_OFFSET): with it on one side only, a follower loses
# frames.
#
# Asserted on every row: the radio HAL (.config read-back, as everywhere in
# this file), and per radio overlay -
#   dual:   both radios, the MPSL gate, the SDC, grant extension and the two
#           reserves it selects; ADAPTIVE_LEAD, TX_GROW, the 27-byte
#           controller data length and peripheral latency 3 (owner ruling
#           2026-12-20) exactly on the standby-grid kinds
#           (EQUIPMENT_MPSL_FAST_MASTER's implies and defaults fail
#           silently);
#   ant:    RadiANT only, no BT, no MPSL gate and no grant extension;
#   ble:    the null RadiANT backend, the service, no RadiANT channel;
# plus the kind (CONFIG_EQUIPMENT_KIND_<K>) and, with BLE, the GATT kind
# number (a missing <kind>_ble.conf leaves the stub's 240 and builds green).
$ecDevices = @(
    @{ dev='dropper_powered';      k='DROPPER';    ble='dropper_ble.conf';    id=1; fast=$true  }
    @{ dev='dropper_passive';      k='DROPPER';    ble='dropper_ble.conf';    id=1; fast=$true  }
    @{ dev='suspension_fork';      k='SUSPENSION'; ble='suspension_ble.conf'; id=2; fast=$true  }
    @{ dev='suspension_shock';     k='SUSPENSION'; ble='suspension_ble.conf'; id=2; fast=$true  }
    @{ dev='brake_lever';          k='BRAKE';      ble='brake_ble.conf';      id=3; fast=$false }
    @{ dev='brake_abs';            k='BRAKE';      ble='brake_ble.conf';      id=3; fast=$false }
    @{ dev='aero_helmet_vent';     k='AERO';       ble='aero_ble.conf';       id=4; fast=$false }
    @{ dev='aero_panel';           k='AERO';       ble='aero_ble.conf';       id=4; fast=$false }
    @{ dev='tire_reservoir';       k='TIRE';       ble='tire_ble.conf';       id=5; fast=$false }
    @{ dev='tire_wheel_pump';      k='TIRE';       ble='tire_ble.conf';       id=5; fast=$false }
    @{ dev='tire_deflate_vent';    k='TIRE';       ble='tire_ble.conf';       id=5; fast=$false }
    @{ dev='strength_rep_counter'; k='STRENGTH';   ble='strength_ble.conf';   id=6; fast=$false }
    @{ dev='strength_bar_imu';     k='STRENGTH';   ble='strength_ble.conf';   id=6; fast=$false }
    @{ dev='strength_lpt';         k='STRENGTH';   ble='strength_ble.conf';   id=6; fast=$false }
    @{ dev='strength_flywheel';    k='STRENGTH';   ble='strength_ble.conf';   id=6; fast=$false }
    @{ dev='strength_machine';     k='STRENGTH';   ble='strength_ble.conf';   id=6; fast=$false }
    @{ dev='strength_pneumatic';   k='STRENGTH';   ble='strength_ble.conf';   id=6; fast=$false }
    @{ dev='strength_force_gauge'; k='STRENGTH';   ble='strength_ble.conf';   id=6; fast=$false }
    @{ dev='shifting_rear';        k='SHIFTING';   ble='shifting_ble.conf';   id=7; fast=$true  }
    @{ dev='shifting_front';       k='SHIFTING';   ble='shifting_ble.conf';   id=7; fast=$true  }
    @{ dev='shifting_hub';         k='SHIFTING';   ble='shifting_ble.conf';   id=7; fast=$true  }
    @{ dev='fan_three_speed';      k='FAN';        ble='fan_ble.conf';        id=8; fast=$false }
    @{ dev='fan_continuous';       k='FAN';        ble='fan_ble.conf';        id=8; fast=$false }
)
$ecDualAsserts = @('CONFIG_EQUIPMENT_ANT=y', 'CONFIG_EQUIPMENT_BLE=y', 'CONFIG_RADIANT_BACKEND_NRF=y',
    'CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y', 'CONFIG_BT_LL_SOFTDEVICE=y', 'CONFIG_RADIANT_BLE_ECOMP=y',
    'CONFIG_RADIANT_GATE_MPSL_EXTEND=y', 'CONFIG_RADIANT_SCHED_HELD_RESERVE=y',
    'CONFIG_RADIANT_TRANSFER_BURST_ACK_RESERVE=y', 'CONFIG_RADIANT_MASTER_STANDBY=y', 'CONFIG_RADIANT_FAST_SLOT_OFFSET=y',
    'CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT=y', 'CONFIG_APP_RESTART_WATCHDOG=y', 'CONFIG_HW_STACK_PROTECTION=y')
$ecAntAsserts = @('CONFIG_EQUIPMENT_ANT=y', 'CONFIG_RADIANT_BACKEND_NRF=y', '# CONFIG_BT is not set',
    'CONFIG_RADIANT_MASTER_STANDBY=y', 'CONFIG_RADIANT_FAST_SLOT_OFFSET=y', 'CONFIG_RADIANT_MASTER_BROADCAST_REPLACES_REPEAT=y',
    'CONFIG_APP_RESTART_WATCHDOG=y', 'CONFIG_HW_STACK_PROTECTION=y')
$ecAntRefuse = @('CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y', 'CONFIG_RADIANT_GATE_MPSL_EXTEND=y',
    'CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD=y')
$ecBleAsserts = @('CONFIG_EQUIPMENT_BLE=y', 'CONFIG_RADIANT_BLE_ECOMP=y', 'CONFIG_RADIANT_BACKEND_NULL=y',
    'CONFIG_APP_RESTART_WATCHDOG=y', 'CONFIG_HW_STACK_PROTECTION=y')
$ecBoards = @(
    @{ tag='l15';   board='nrf54l15dk/nrf54l15/cpuapp' }
    @{ tag='52840'; board='nrf52840dk/nrf52840' }
)
$feather  = 'adafruit_feather_nrf52840/nrf52840/uf2'
$promicro = 'promicro_nrf52840/nrf52840/uf2'

function New-EcEquipmentRow([hashtable]$d, [string]$radio, [string]$dir, [string]$board,
                            [string]$addConf = '', [string[]]$extra = @(), [string]$stage = $null) {
    $kindLines = @("CONFIG_EQUIPMENT_KIND_$($d.k)=y")
    switch ($radio) {
        'dual' {
            $conf = "dual.conf;$($d.dev).conf;$($d.ble)"
            $lead = @('CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD=y', 'CONFIG_RADIANT_GATE_MPSL_TX_GROW=y',
                      'CONFIG_BT_CTLR_DATA_LENGTH_MAX=27', 'CONFIG_BT_PERIPHERAL_PREF_LATENCY=3')
            $asserts = $ecDualAsserts + $kindLines + @("CONFIG_RADIANT_BLE_ECOMP_KIND=$($d.id)")
            $refuse = @()
            if ($d.fast) { $asserts += $lead } else { $refuse += $lead }
            # the short receive lead is a gear changer's only (owner ruling 101)
            $rxLead = 'CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD_RX=y'
            if ($d.k -eq 'SHIFTING') { $asserts += $rxLead } else { $refuse += $rxLead }
            # Nordic's 768 bytes overflowed in a trial (apps/equipment/Kconfig)
            if ($d.k -eq 'SHIFTING') { $asserts += 'CONFIG_BT_TX_PROCESSOR_STACK_SIZE=1024' }
            # 16 refused slots before the short lead goes: front and rear only (owner ruling 113)
            $run = 'CONFIG_RADIANT_GATE_MPSL_SHORT_LEAD_RUN='
            if ($d.dev -in 'shifting_rear', 'shifting_front') { $asserts += "${run}16" }
            elseif ($d.fast) { $asserts += "${run}4" }
            $rb = 'nrf'
        }
        'ant' {
            $conf = "ant.conf;$($d.dev).conf"
            $asserts = $ecAntAsserts + $kindLines
            $refuse = $ecAntRefuse
            $rb = 'nrf'
        }
        'ble' {
            $conf = "ble.conf;$($d.dev).conf;$($d.ble)"
            $asserts = $ecBleAsserts + $kindLines + @("CONFIG_RADIANT_BLE_ECOMP_KIND=$($d.id)")
            $refuse = @('CONFIG_EQUIPMENT_ANT=y')
            $rb = 'null'
        }
    }
    # No strength device declares live samples: no Strength Live Data.
    if ($d.id -eq 6 -and $radio -ne 'ant') { $asserts += 'CONFIG_RADIANT_BLE_ECOMP_EXTRA_DATA=2' }
    if ($addConf) { $conf += ";$addConf" }
    return @{ dir=$dir; app='apps\equipment'; image='equipment'; sysbuild=$true; board=$board;
              conf=$conf; radiant=$rb; extra=$extra; assert_config=$asserts; refuse=$refuse; stage=$stage }
}

$ecTargets = @()
# 1. Every kind on every reference device, dual, on both DKs.
foreach ($d in $ecDevices) {
    foreach ($b in $ecBoards) {
        $ecTargets += New-EcEquipmentRow $d 'dual' "ec_eq_$($d.dev)_$($b.tag)" $b.board
    }
}
# 2. One kind on each single radio (the fan: the three-speed fan on RadiANT,
# the continuous fan on BLE), on both DKs.
$ecFan3 = $ecDevices | Where-Object { $_.dev -eq 'fan_three_speed' }
$ecFanC = $ecDevices | Where-Object { $_.dev -eq 'fan_continuous' }
foreach ($b in $ecBoards) {
    $ecTargets += New-EcEquipmentRow $ecFan3 'ant' "ec_eq_ant_fan_three_speed_$($b.tag)" $b.board
    $ecTargets += New-EcEquipmentRow $ecFanC 'ble' "ec_eq_ble_fan_continuous_$($b.tag)" $b.board
}
# 3. The remote: the default lever, the four-button gear lever, and the BLE
# lever (null RadiANT backend), on both DKs. RadiANT-only rows have no MPSL
# gate on either set, so they are the same image for both.
$rmAnt = @('CONFIG_RADIANT_BACKEND_NRF=y', 'CONFIG_RADIANT_ACT_CONTROLLER=y', 'CONFIG_RADIANT_FAST_SLOT_OFFSET=y', '# CONFIG_BT is not set', 'CONFIG_APP_RESTART_WATCHDOG=y')
$rmBle = @('CONFIG_REMOTE_BLE=y', 'CONFIG_RADIANT_BACKEND_NULL=y', 'CONFIG_BT=y', 'CONFIG_APP_RESTART_WATCHDOG=y')
foreach ($b in $ecBoards) {
    $ecTargets += @{ dir="ec_rm_default_$($b.tag)";    app='apps\remote'; image='remote'; sysbuild=$true; board=$b.board; conf=$null;                            radiant='nrf';  assert_config=$rmAnt }
    $ecTargets += @{ dir="ec_rm_shift_lever_$($b.tag)"; app='apps\remote'; image='remote'; sysbuild=$true; board=$b.board; conf='shift_lever_four_button.conf';   radiant='nrf';  assert_config=$rmAnt + @('CONFIG_REMOTE_DEVICE_TYPE=0x67') }
    $ecTargets += @{ dir="ec_rm_lever_ble_$($b.tag)";   app='apps\remote'; image='remote'; sysbuild=$true; board=$b.board; conf='shift_lever_ble.conf';           radiant='null'; assert_config=$rmBle }
}
# The levers' battery preset (docs/battery-builds.md), with the four buttons in their
# ports' sense masks. The bench row has the log and the `rm` shell back.
$rmLpAnt = $rmAnt + @('CONFIG_REMOTE_BATTERY=y', 'CONFIG_RADIANT_NRF_LOW_POWER=y', 'CONFIG_REMOTE_BUTTON_PAIR=y')
$rmLpBle = $rmBle + @('CONFIG_REMOTE_BATTERY=y', 'CONFIG_REMOTE_BUTTON_PAIR=y')
$rmQuiet = @('# CONFIG_SERIAL is not set', '# CONFIG_LOG is not set', '# CONFIG_SHELL is not set')
$rmLpDts = @{
    'nrf54l15dk/nrf54l15/cpuapp' = @($dcdcL15Dts, 'gpio1: gpio@d8200 \{[^}]*sense-edge-mask = < 0x2300 >;', 'gpio0: gpio@10a000 \{[^}]*sense-edge-mask = < 0x10 >;')
    'nrf52840dk/nrf52840'        = @($dcdc52840Dts, 'gpio0: gpio@50000000 \{[^}]*sense-edge-mask = < 0x3001800 >;')
}
foreach ($b in $ecBoards) {
    $rmLp = @{ app='apps\remote'; image='remote'; sysbuild=$true; board=$b.board; dts=$rmLpDts[$b.board]
               extra=@("-Dremote_EXTRA_DTC_OVERLAY_FILE=$(if ($b.tag -eq 'l15') { $senseL15 } else { $sense52840 })") }
    $ecTargets += $rmLp + @{ dir="ec_rm_shift_lever_lp_$($b.tag)"; conf='shift_lever_four_button.conf;lowpower.conf'; radiant='nrf';  assert_config=$rmLpAnt + $rmQuiet }
    $ecTargets += $rmLp + @{ dir="ec_rm_lever_ble_lp_$($b.tag)";   conf='shift_lever_ble.conf;lowpower.conf';         radiant='null'; assert_config=$rmLpBle + $rmQuiet; refuse=@('CONFIG_RADIANT_NRF_LOW_POWER=y') }
    $ecTargets += $rmLp + @{ dir="ec_rm_shift_lever_lp_bench_$($b.tag)"; conf='shift_lever_four_button.conf;lowpower.conf;power_diag_quiet.conf;console_on.conf'; radiant='nrf'; assert_config=$rmLpAnt + @('CONFIG_REMOTE_SHELL=y', 'CONFIG_RADIANT_POWER_DIAG=y') }
}
# 4. apps/dongle_thread: the MQTT bridge with the controller off and on, on
# the nRF54L15 DK (the bench's dongle) and the nRF52840 DK. bench_thread.conf
# puts the image on the bench Thread network (see its header: bench only).
# The ecomp rows also show ruling 21's grant extension landed. Both rows carry
# bridge.conf's four self channels (owner ruling 60); the bench row below
# raises them to five.
$dtBridge = 'thread.conf;bridge.conf;bench_thread.conf'
$dtBase = @('CONFIG_RADIANT_BACKEND_NRF=y', 'CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y', 'CONFIG_RADIANT_BRIDGE=y',
    'CONFIG_ANT_DONGLE_MQTT_SINK=y', 'CONFIG_ANT_DONGLE_RADIO_CORE=y', 'CONFIG_APP_RESTART=y')
$dtEcomp = @('CONFIG_ANT_DONGLE_ECOMP_CONTROL=y', 'CONFIG_RADIANT_ACT_CONTROLLER=y', 'CONFIG_RADIANT_ACT_PAIRING=y',
    'CONFIG_RADIANT_GATE_MPSL_EXTEND=y', 'CONFIG_RADIANT_SCHED_HELD_RESERVE=y', 'CONFIG_RADIANT_TRANSFER_BURST_ACK_RESERVE=y')
foreach ($b in $ecBoards) {
    $ecTargets += @{ dir="ec_dt_bridge_$($b.tag)"; app='apps\dongle_thread'; image='dongle_thread'; sysbuild=$false; dongle=$true; board=$b.board; conf=$dtBridge;               radiant='nrf'; assert_config=$dtBase + @('# CONFIG_ANT_DONGLE_ECOMP_CONTROL is not set', 'CONFIG_ANT_DONGLE_SELF_CHANNELS=4'); refuse=@('CONFIG_RADIANT_GATE_MPSL_EXTEND=y', 'CONFIG_RADIANT_ACT=y') }
    $ecTargets += @{ dir="ec_dt_ecomp_$($b.tag)";  app='apps\dongle_thread'; image='dongle_thread'; sysbuild=$false; dongle=$true; board=$b.board; conf="$dtBridge;ecomp.conf"; radiant='nrf'; assert_config=$dtBase + $dtEcomp + @('CONFIG_ANT_DONGLE_SELF_CHANNELS=4') }
}

# ecomp.conf's opt-in for host security: both use one AES key schedule, so the lock must be in.
$ecTargets += @{ dir='ec_dt_ecomp_sec_l15'; app='apps\dongle_thread'; image='dongle_thread'; sysbuild=$false; dongle=$true; board='nrf54l15dk/nrf54l15/cpuapp'; conf="$dtBridge;ecomp.conf;../dongle/security.conf"; radiant='nrf'
    assert_config=$dtBase + $dtEcomp + @('CONFIG_RADIANT_SEC=y', 'CONFIG_RADIANT_ACT_SEC_LOCK=y') }

# The bench's controller dongle: the ecomp image plus bench_ecomp.conf (the
# pairing window at boot, five self channels and four slots, the bike-light
# control the brake relay needs, and the fan sink with its rule outputs).
$ecTargets += @{ dir='ec_bench_mpsl_l15_dongle'; app='apps\dongle_thread'; image='dongle_thread'; sysbuild=$false; dongle=$true; board='nrf54l15dk/nrf54l15/cpuapp'; conf="$dtBridge;ecomp.conf;bench_ecomp.conf"; radiant='nrf'; stage='mpsl'
    assert_config=$dtBase + $dtEcomp + @('CONFIG_ANT_DONGLE_PAIRING_WINDOW_AT_BOOT=y', 'CONFIG_ANT_DONGLE_ECOMP_SLOTS=4', 'CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL=y', 'CONFIG_ANT_DONGLE_BIKE_SPEED=y', 'CONFIG_RADIANT_BRIDGE_FAN_SINK=y') }

# 5. The bench sets. Which device runs on which board is the runbook's board
# allocation: the Feather and the Pro Micro carry the components (UF2, the
# `eq uf2` reboot, so only the first flash needs a RESET double-tap; the Pro
# Micro takes USB-reboot images only, which apps/equipment's board .conf
# gives it); the nRF54L15 DK is the controller dongle, and in B0, B7 and B8
# carries the other images below.
$ecBench = @(
    @{ name='feather_fan_three_speed';   board=$feather;  dev='fan_three_speed' }
    # B2 drives the lever by hand (`eq brake lever on|off`): the reference
    # script brake_lever.conf turns on would toggle it every 2 s as well
    # (bench B2 b2_s1a, 2026-12-21: 65 changes for 40 commands).
    @{ name='feather_brake_lever';       board=$feather;  dev='brake_lever'; extra=@('-Dequipment_CONFIG_EQUIPMENT_BRAKE_SIM=n'); assert=@('# CONFIG_EQUIPMENT_BRAKE_SIM is not set') }
    @{ name='feather_aero_panel';        board=$feather;  dev='aero_panel' }
    # B3's second arm: the same panel hearing one speed sensor directly.
    @{ name='feather_aero_panel_speed';  board=$feather;  dev='aero_panel'; extra=@('-Dequipment_CONFIG_EQUIPMENT_AERO_SPEED_SENSOR=y'); assert=@('CONFIG_EQUIPMENT_AERO_SPEED_SENSOR=y') }
    # B4: inflate-only front (device 6, the wheel-driven pump) and
    # deflate-only rear (device 7, the vent).
    @{ name='feather_tire_wheel_pump';   board=$feather;  dev='tire_wheel_pump' }
    @{ name='promicro_tire_deflate_vent'; board=$promicro; dev='tire_deflate_vent' }
    # B6: with the sustained acceptance run (`eq strength accept`).
    @{ name='feather_strength_lpt';      board=$feather;  dev='strength_lpt'; extra=@('-Dequipment_CONFIG_EQUIPMENT_STRENGTH_ACCEPT=y'); assert=@('CONFIG_EQUIPMENT_STRENGTH_ACCEPT=y', 'CONFIG_RADIANT_ANT_TX_SENT_HOOK=y') }
    @{ name='feather_dropper_powered';   board=$feather;  dev='dropper_powered' }
    @{ name='promicro_suspension_fork';  board=$promicro; dev='suspension_fork' }
    @{ name='l15_suspension_shock';      board='nrf54l15dk/nrf54l15/cpuapp'; dev='suspension_shock' }
    # B8: the rear primary forwarding to its front member over RadiANT, with
    # the stock 0x22 leader beside it; on the MPSL set also the central of
    # BLE levers (ble_remote.conf needs BT, so the direct set goes without).
    @{ name='feather_shifting_rear_link'; board=$feather;  dev='shifting_rear';  addconf='shifting_rear_link.conf;shifting_button_pair.conf;shifting_leader.conf'; addmpsl='ble_remote.conf'; assert=@('CONFIG_EQUIPMENT_SHIFTING_LINK=y', 'CONFIG_EQUIPMENT_SHIFTING_RELAY=y', 'CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR=y', 'CONFIG_EQUIPMENT_SHIFTING_LEADER=y') }
    @{ name='promicro_shifting_front_link'; board=$promicro; dev='shifting_front'; addconf='shifting_front_link.conf;shifting_button_pair.conf'; assert=@('CONFIG_EQUIPMENT_SHIFTING_LINK=y', 'CONFIG_EQUIPMENT_SHIFTING_RELAY=y', 'CONFIG_EQUIPMENT_SHIFTING_ANSWER_OWN=y', 'CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR=y') }
    # B0's 120 Hz MPSL master (a standby-grid kind: the adaptive lead) and
    # its direct control.
    @{ name='l15_shifting_rear';         board='nrf54l15dk/nrf54l15/cpuapp'; dev='shifting_rear' }
)
foreach ($e in $ecBench) {
    $d = $ecDevices | Where-Object { $_.dev -eq $e.dev }
    $extra = @($e.extra | Where-Object { $_ })
    $addM = (@($e.addconf, $e.addmpsl) | Where-Object { $_ }) -join ';'
    $rowM = New-EcEquipmentRow $d 'dual' "ec_bench_mpsl_$($e.name)" $e.board $addM $extra 'mpsl'
    $rowD = New-EcEquipmentRow $d 'ant'  "ec_bench_direct_$($e.name)" $e.board $e.addconf $extra 'direct'
    foreach ($r in @($rowM, $rowD)) { $r.assert_config += @($e.assert | Where-Object { $_ }) }
    if ($e.addmpsl) { $rowM.assert_config += 'CONFIG_EQUIPMENT_BLE_REMOTE=y' }
    $ecTargets += $rowM
    $ecTargets += $rowD
}
# The images both sets share: the levers on the nRF54L15 DK (B8: the `ri`
# lever, then the BLE lever) and the Pro Micro, the bike light on the nRF52
# DK (B2; the light of the 2026-12-18 mixed network), and B0's A/B pair on
# the nRF54L15 DK: apps/dongle_thread as a plain UART ANT dongle on the
# direct backend, and the same on the MPSL gate (gate.conf) with grant
# extension, nothing else changed between them.
$ecTargets += @{ dir='ec_bench_common_l15_shift_lever';      app='apps\remote'; image='remote'; sysbuild=$true; board='nrf54l15dk/nrf54l15/cpuapp'; conf='shift_lever_four_button.conf'; radiant='nrf';  assert_config=$rmAnt; stage='common' }
$ecTargets += @{ dir='ec_bench_common_l15_lever_ble';        app='apps\remote'; image='remote'; sysbuild=$true; board='nrf54l15dk/nrf54l15/cpuapp'; conf='shift_lever_ble.conf';         radiant='null'; assert_config=$rmBle; stage='common' }
$ecTargets += @{ dir='ec_bench_common_promicro_shift_lever'; app='apps\remote'; image='remote'; sysbuild=$true; board=$promicro;                     conf='shift_lever_four_button.conf'; radiant='nrf';  assert_config=$rmAnt; stage='common' }
$ecTargets += @{ dir='ec_bench_common_nrf52dk_bike_light';   app='apps\bike_light'; image='bike_light'; sysbuild=$true; board='nrf52dk/nrf52832'; conf=$null; radiant='nrf'; assert_config=@('CONFIG_RADIANT_BACKEND_NRF=y'); stage='common' }
$ecTargets += @{ dir='ec_bench_common_b0_direct_l15'; app='apps\dongle_thread'; image='dongle_thread'; sysbuild=$false; dongle=$true; board='nrf54l15dk/nrf54l15/cpuapp'; conf=$null;       radiant='nrf'; assert_config=@('CONFIG_RADIANT_BACKEND_NRF=y', 'CONFIG_ANT_DONGLE_TRANSPORT_UART=y'); refuse=@('CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y', 'CONFIG_RADIANT_GATE_MPSL_EXTEND=y'); stage='common' }
$ecTargets += @{ dir='ec_bench_common_b0_mpsl_l15';   app='apps\dongle_thread'; image='dongle_thread'; sysbuild=$false; dongle=$true; board='nrf54l15dk/nrf54l15/cpuapp'; conf='gate.conf'; radiant='nrf'; extra=@('-DCONFIG_RADIANT_GATE_MPSL_EXTEND=y'); assert_config=@('CONFIG_RADIANT_BACKEND_NRF=y', 'CONFIG_ANT_DONGLE_TRANSPORT_UART=y', 'CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y', 'CONFIG_RADIANT_GATE_MPSL_EXTEND=y', 'CONFIG_RADIANT_SCHED_HELD_RESERVE=y', 'CONFIG_RADIANT_TRANSFER_BURST_ACK_RESERVE=y'); stage='common' }

# Resolve sdk-ant here rather than letting CMake do it silently. Only the
# sdk_ant backend needs it; core and stub never look at it - the independence
# build below proves that rather than asserting it.
$antModuleDir = $null
if ($Backend -eq 'sdk_ant') {
    if ($SdkAntDir) {
        $antModuleDir = $SdkAntDir
    } elseif ($env:SDK_ANT_DIR) {
        $antModuleDir = $env:SDK_ANT_DIR
    } else {
        $antModuleDir = Join-Path (Split-Path $repo -Parent) 'sdk-ant'
    }
    $antModuleDir = $antModuleDir -replace '\\', '/'
    if (-not (Test-Path (Join-Path $antModuleDir 'zephyr/module.yml'))) {
        throw "no sdk-ant module at '$antModuleDir' (no zephyr/module.yml there).`n" +
              "Set `$env:SDK_ANT_DIR, pass -SdkAntDir <path>, or build a backend`n" +
              "that does not need it: -Backend core, -Backend stub."
    }
    Write-Host "sdk-ant: $antModuleDir" -ForegroundColor DarkGray
}

New-Item -ItemType Directory -Force -Path $dist | Out-Null

# `west build` is discovered through the workspace manifest, so west must run
# with cwd inside the workspace even though -s/-d/-z point elsewhere.
#
# Every row builds from apps/dongle except cc26x2r1_launchxl, which names its
# own $t.app (apps/dongle_ti). The sysbuild image folder under each row's -d
# is therefore the app directory's basename ('dongle' or 'dongle_ti') -
# sysbuild takes the image name from APP_DIR's basename, not from project().
# A relative path is from where the caller stands, not from the NCS folder.
$here = $ExecutionContext.SessionState.Path
if ($Ch572SdkDir) { $Ch572SdkDir = $here.GetUnresolvedProviderPathFromPSPath($Ch572SdkDir) }
if ($Phy62xxSdkDir) { $Phy62xxSdkDir = $here.GetUnresolvedProviderPathFromPSPath($Phy62xxSdkDir) }
if ($RiscvGccPrefix -match '[\\/]') { $RiscvGccPrefix = $here.GetUnresolvedProviderPathFromPSPath($RiscvGccPrefix) }

Push-Location "C:\ncs\$NcsVersion"
try {
    $built = @()
    $dongleApp = Join-Path $repo 'apps\dongle'

    foreach ($t in $targets) {
        if ($t.artifact -notlike $Only) { continue }

        $out = Join-Path $repo "build\$($t.dir)"
        $rowApp = if ($t.app) { $t.app } else { $dongleApp }
        $imageName = Split-Path $rowApp -Leaf
        Write-Host "`n=== $($t.artifact)  [$($t.board)]  [$Backend]" -ForegroundColor Cyan

        # A row may pin its own HAL backend (only TI does - see its row note,
        # -RadiantBackend's default names a peripheral that part lacks).
        $rowRadiant = if ($t.radiant) { $t.radiant } else { $RadiantBackend }

        $extra = @('--', "-DANT_RADIO=$Backend")
        if ($Backend -eq 'core') { $extra += "-DRADIANT_BACKEND=$rowRadiant" }
        if ($antModuleDir) { $extra += "-DANT_MODULE_DIR=$antModuleDir" }
        if ($t.modules) { $extra += "-DEXTRA_ZEPHYR_MODULES=$($t.modules)" }
        if ($t.conf) { $extra += "-DEXTRA_CONF_FILE=$($t.conf)" }
        # Only ti_launchxl_coex sets this. Not folded into `conf`: a fragment
        # and an overlay are read by different tools/stages, and a row that
        # silently dropped its overlay would still build - the wrong image.
        if ($t.overlay) { $extra += "-DEXTRA_DTC_OVERLAY_FILE=$($t.overlay)" }
        # Boards defined in this repository (boards/<vendor>/<board>).
        if ($t.board_root) { $extra += "-DBOARD_ROOT=$($repo -replace '\\', '/')" }

        # Do not redirect stderr: PowerShell 5.1 wraps a native command's
        # stderr in ErrorRecords and reports failure even on exit code 0.
        $log = Join-Path $env:TEMP "build_$($t.dir).log"
        $rc = Invoke-West @('-z', $zephyr, 'build', '-s', $rowApp, '-d', $out,
                            '-b', $t.board, '-p', 'always') $extra $log
        if ($rc -ne 0) {
            Get-Content $log -Tail 30
            throw "build failed for $($t.artifact); full log at $log"
        }

        $cfgPath = Join-Path $out "$imageName\zephyr\.config"
        $cfg = Get-Content $cfgPath

        # 1. Link address. PM's `app` and the load offset must agree.
        $offLine = ($cfg | Where-Object { $_ -match '^CONFIG_FLASH_LOAD_OFFSET=' }) -replace '.*=', ''
        $offset = [Convert]::ToInt64($offLine, ($(if ($offLine -match '^0x') { 16 } else { 10 })))
        if ($offset -ne $t.offset) {
            throw ("$($t.artifact): links at 0x{0:x} but 0x{1:x} was expected" -f $offset, $t.offset)
        }

        $pm = Join-Path $out 'partitions.yml'
        if (Test-Path $pm) {
            $inApp = $false
            foreach ($line in Get-Content $pm) {
                if ($line -match '^app:') { $inApp = $true; continue }
                if ($inApp -and $line -match '^\s+address:\s*(0x[0-9a-fA-F]+|\d+)') {
                    $pmAddr = [Convert]::ToInt64($Matches[1], ($(if ($Matches[1] -match '^0x') { 16 } else { 10 })))
                    if ($pmAddr -ne $t.offset) {
                        throw ("$($t.artifact): Partition Manager put app at 0x{0:x}, load offset is 0x{1:x}" -f $pmAddr, $t.offset)
                    }
                    break
                }
                if ($inApp -and $line -notmatch '^\s') { break }
            }
        }

        # 2. Transport. Defaulted from devicetree, so assert what got compiled.
        $got = ($cfg | Where-Object { $_ -match '^CONFIG_ANT_DONGLE_TRANSPORT_\w+=y' }) -replace 'CONFIG_ANT_DONGLE_TRANSPORT_', '' -replace '=y', ''
        if ($got -ne $t.transport) {
            throw "$($t.artifact): compiled the $got transport, expected $($t.transport)"
        }

        # 3. Radio backend. ANT_RADIO is a CMake cache variable chosen before
        # Kconfig runs, so nothing in .config records it unless CMake writes
        # the symbol on purpose. Without this check a -DANT_RADIO typo falls
        # back to a default and ships the wrong backend green.
        if (-not ($cfg | Where-Object { $_ -eq $backendSymbol })) {
            $gotRadio = ($cfg | Where-Object { $_ -match '^CONFIG_ANT_DONGLE_RADIO_\w+=y' })
            throw "$($t.artifact): expected $backendSymbol in .config, found '$gotRadio'"
        }

        # 4. radiant's radio HAL. RADIANT_BACKEND can be passed explicitly and
        # Kconfig can decline to honour it when a `depends on` is unmet; the
        # result is an image that transmits and receives nothing while checks
        # 1-3 all still pass. Such an image enumerates and answers OK to every
        # host command, and reads as a dead antenna, not a build defect.
        if ($Backend -eq 'core') {
            $rowRadiantSymbol = "CONFIG_RADIANT_BACKEND_$($rowRadiant.ToUpper())=y"
            if (-not ($cfg | Where-Object { $_ -eq $rowRadiantSymbol })) {
                $gotHal = ($cfg | Where-Object { $_ -match '^CONFIG_RADIANT_BACKEND_\w+=y' })
                throw "$($t.artifact): expected $rowRadiantSymbol in .config, found '$gotHal'"
            }
        }

        # 5. The ANT UART's baud, asserted for the rows not at 115200 (TI and
        # the XIAO nRF54LM20A). CONFIG_ANT_DONGLE_UART_BAUD's 57600 comes from a `default
        # ... if SOC_SERIES_CC13X2_CC26X2` - exactly the kind of symbol this
        # project has had renamed out from under it before. If it is renamed,
        # the default silently reverts to 115200 and only this check notices.
        if ($t.baud) {
            $gotBaud = ($cfg | Where-Object { $_ -match '^CONFIG_ANT_DONGLE_UART_BAUD=' }) -replace '.*=', ''
            if ([int]$gotBaud -ne [int]$t.baud) {
                throw "$($t.artifact): ANT UART baud is $gotBaud, expected $($t.baud)"
            }
        }

        # 6. Symbols a row must have, the counterpart of release.yml's
        # assert_config. A whole-line compare against the generated .config,
        # because a symbol whose `depends on` stops being met is dropped by
        # Kconfig with no error and the image still builds. foreach over an
        # absent field runs zero times, which is right for the other rows.
        foreach ($sym in $t.assert_config) {
            if (-not ($cfg | Where-Object { $_ -ceq $sym })) {
                throw "$($t.artifact): expected $sym in .config"
            }
        }

        # 7. Device provenance is never in a dongle (release.yml's "Provenance
        # is not compiled in"): absent on a plain build, `# ... is not set` on
        # a security build, never =y.
        if ($cfg | Where-Object { $_ -match '^CONFIG_RADIANT_SEC_PROVENANCE=' }) {
            throw "$($t.artifact): CONFIG_RADIANT_SEC_PROVENANCE is set in a dongle build"
        }
        # And in the ELF: no defined symbol naming provenance; no psa_ or
        # ocrypto symbol except on nRF54L, which links PSA by default. No debug
        # lock; the release rows read back '# CONFIG_NRF_APPROTECT_LOCK is not
        # set'. The same checks as release.yml's build-core step.
        if (-not $script:nmTool) {
            $found = Get-Command 'arm-zephyr-eabi-nm.exe' -ErrorAction SilentlyContinue
            $script:nmTool = if ($found) { $found.Source } else {
                @(Get-ChildItem 'C:\ncs\toolchains' -Recurse -Filter 'arm-zephyr-eabi-nm.exe' -ErrorAction SilentlyContinue | Select-Object -First 1)[0].FullName
            }
            if (-not $script:nmTool) { throw "cannot find arm-zephyr-eabi-nm.exe; run from an env.ps1 session" }
        }
        $elfPath = Join-Path $out "$imageName\zephyr\zephyr.elf"
        $syms = @(& $script:nmTool --defined-only $elfPath | ForEach-Object { (-split $_)[-1] })
        if ($syms.Count -eq 0) { throw "$($t.artifact): no symbols read from $elfPath" }
        $bad = @($syms | Where-Object { $_ -match '(?i)provenance' })
        if (-not ($cfg | Where-Object { $_ -ceq 'CONFIG_SOC_SERIES_NRF54L=y' })) {
            $bad += @($syms | Where-Object { $_ -cmatch '^psa_|ocrypto' })
        }
        if ($bad) { throw "$($t.artifact): forbidden symbol(s) in a dongle image: $($bad -join ', ')" }
        if ($cfg | Where-Object { $_ -match '^CONFIG_NRF_(SECURE_)?APPROTECT_LOCK=y' }) {
            throw "$($t.artifact): a debug lock is enabled"
        }
        if ($t.release -and -not ($cfg | Where-Object { $_ -ceq '# CONFIG_NRF_APPROTECT_LOCK is not set' })) {
            throw "$($t.artifact): expected '# CONFIG_NRF_APPROTECT_LOCK is not set' in .config"
        }

        $halNote = if ($Backend -eq 'core') { ", $rowRadiant HAL" } else { '' }
        Write-Host ("  ok: links at 0x{0:x}, {1} transport, {2} radio{3}" -f $offset, $got, $Backend, $halNote)

        # Only the core backend produces artifacts anyone is handed (see
        # docs/decisions.md#adr-0001). An sdk_ant run is a comparison build and
        # deliberately leaves dist\ alone, so a bench A/B cannot overwrite
        # images about to ship.
        if ($Backend -ne 'core') {
            $built += $t
            continue
        }

        $zdir = Join-Path $out "$imageName\zephyr"
        switch ($t.pkg) {
            'uf2' { Copy-Item (Join-Path $zdir 'zephyr.uf2') (Join-Path $dist $t.artifact) -Force }
            'hex' { Copy-Item (Join-Path $zdir 'zephyr.hex') (Join-Path $dist $t.artifact) -Force }
            'dfu' {
                if ($SkipDfu) {
                    Write-Host "  (skipping DFU packaging)"
                } else {
                    & (Join-Path $PSScriptRoot 'package_dfu.ps1') `
                        -HexPath (Join-Path $zdir 'zephyr.hex') `
                        -OutPath (Join-Path $dist $t.artifact) | Out-Null
                }
            }
        }

        $built += $t
    }

    # Build independence, for backends that claim it. ANT_MODULE_DIR points at
    # a directory that cannot exist, so any surviving sdk-ant reference
    # resolves through it and the build stops - success *proves* core/stub are
    # free of sdk-ant rather than asserting it in a comment that decays.
    #
    # Only means anything if the override reaches the image: under sysbuild,
    # -DANT_MODULE_DIR lands in the sysbuild cache and CMakeLists.txt reads it
    # back explicitly. Without that it silently resolves $env:SDK_ANT_DIR and
    # proves nothing. Debugging: build\independence\dongle\CMakeCache.txt must
    # record ANT_MODULE_DIR as the nonexistent path.
    if ($Backend -ne 'sdk_ant' -and $Only -eq '*') {
        $board = 'adafruit_feather_nrf52840/nrf52840/uf2'
        $out = Join-Path $repo 'build\independence'
        $ghost = 'C:/nonexistent-sdk-ant'
        Write-Host "`n=== build independence  [$board]  [$Backend, ANT_MODULE_DIR=$ghost]" -ForegroundColor Cyan

        $log = Join-Path $env:TEMP 'build_independence.log'
        $indep = @("-DANT_RADIO=$Backend", "-DANT_MODULE_DIR=$ghost")
        if ($Backend -eq 'core') { $indep += "-DRADIANT_BACKEND=$RadiantBackend" }
        $rc = Invoke-West @('-z', $zephyr, 'build', '-s', $dongleApp, '-d', $out,
                            '-b', $board, '-p', 'always', '--') $indep $log
        if ($rc -ne 0) {
            Get-Content $log -Tail 30
            throw "the $Backend backend does not build without sdk-ant present; full log at $log"
        }

        $cache = Get-Content (Join-Path $out 'dongle\CMakeCache.txt')
        if (-not ($cache | Where-Object { $_ -match "^ANT_MODULE_DIR:[^=]*=$([regex]::Escape($ghost))$" })) {
            throw "the independence build did not receive ANT_MODULE_DIR=$ghost; it proved nothing"
        }

        $cfg = Get-Content (Join-Path $out 'dongle\zephyr\.config')
        if (-not ($cfg | Where-Object { $_ -eq $backendSymbol })) {
            throw "the independence build did not select $Backend"
        }

        Write-Host "  ok: $Backend builds with no sdk-ant reachable"
    }

    # ---- The node ------------------------------------------------------------
    #
    # NO -DANT_RADIO HERE: apps/hrm_ble has no ANT_RADIO axis. The flag would
    # be accepted and silently unused, which is the wrong habit for a script
    # whose job is asserting that flags took effect.
    if ($Backend -eq 'core') {
        $nodeApp = Join-Path $repo 'apps\hrm_ble'

        foreach ($t in $nodeTargets) {
            if ($t.dir -notlike $Only) { continue }

            $out = Join-Path $repo "build\$($t.dir)"
            Write-Host "`n=== hrm_ble $($t.dir)  [$($t.board)]" -ForegroundColor Cyan

            $extra = @('--', "-DRADIANT_BACKEND=$RadiantBackend")
            # IMAGE-SCOPED: the prefix is the app directory's basename, which
            # is how sysbuild names an image. A wrong prefix names an image
            # that doesn't exist and is accepted in silence - CMake's only
            # complaint is an end-of-run "manually-specified variables were
            # not used" warning, and the image builds green with no BLE in it.
            # Measured: two builds, with the flag and without, produced
            # byte-identical .config files. A plain -DEXTRA_CONF_FILE= is no
            # better (lands in the sysbuild cache, never reaches the image),
            # nor is a bare -DCONFIG_x - which is why even the sensor choice
            # travels as a fragment.
            if ($t.conf) { $extra += "-Dhrm_ble_EXTRA_CONF_FILE=$($t.conf)" }
            # The same rule for an overlay: under sysbuild only the
            # image-prefixed form reaches the image. Read back from
            # zephyr.dts below (sense=).
            if ($t.overlay) { $extra += "-Dhrm_ble_EXTRA_DTC_OVERLAY_FILE=$($t.overlay)" }

            $log = Join-Path $env:TEMP "build_$($t.dir).log"
            $rc = Invoke-West @('-z', $zephyr, 'build', '-s', $nodeApp,
                                '-d', $out, '-b', $t.board, '-p', 'always') $extra $log `
                              -MergeStderr:([bool]$t.expect_fail)
            # An expected-failure row: the configuration must be REFUSED, and
            # for the stated reason - a failure for any other reason proves
            # nothing about the check the row exists for.
            if ($t.expect_fail) {
                if ($rc -eq 0) {
                    throw "hrm_ble $($t.dir): configured and built, but must be refused ('$($t.expect_fail)')"
                }
                if (-not (Select-String -Path $log -SimpleMatch $t.expect_fail -Quiet)) {
                    Get-Content $log -Tail 30
                    throw "hrm_ble $($t.dir): failed, but not with '$($t.expect_fail)'; full log at $log"
                }
                Write-Host "  ok: refused as expected ('$($t.expect_fail)')"
                continue
            }
            if ($rc -ne 0) {
                Get-Content $log -Tail 30
                throw "build failed for hrm_ble $($t.dir); full log at $log"
            }

            # 'hrm_ble', the basename of the application directory - the same
            # rule that decides the -D prefix above.
            $cfg = Get-Content (Join-Path $out 'hrm_ble\zephyr\.config')

            # 1. radiant's radio HAL: a null-radio node boots, logs
            # "transmitting" and puts nothing on the air, while every other
            # check still passes.
            $want = "CONFIG_RADIANT_BACKEND_$($RadiantBackend.ToUpper())=y"
            if (-not ($cfg | Where-Object { $_ -eq $want })) {
                $got = ($cfg | Where-Object { $_ -match '^CONFIG_RADIANT_BACKEND_\w+=y' })
                throw "hrm_ble $($t.dir): expected $want in .config, found '$got'"
            }

            # 2. The heart-rate source, so a simulator left wired in fails the
            # build instead of shipping.
            $wantSensor = "CONFIG_HRM_SENSOR_$($t.sensor)=y"
            if (-not ($cfg | Where-Object { $_ -eq $wantSensor })) {
                $got = ($cfg | Where-Object { $_ -match '^CONFIG_HRM_SENSOR_(SIMULATED|EXAMPLE|CUSTOM)=y' })
                throw "hrm_ble $($t.dir): expected $wantSensor in .config, found '$got'"
            }

            # 3. The BLE interlock. HRM_BLE_HRS is set by the fragment; the
            # other two come from a `select`/`default` on it in
            # apps/hrm_ble/Kconfig - a `default` parsed after the symbol's own
            # definition is silently dead. Without the gate, radiant/Kconfig's
            # `depends on !BT || ..._GATE_MPSL` drops the nrf backend to null;
            # with the gate but session count 0, every timeslot session_open()
            # fails while the image still runs.
            if ($t.ble) {
                # Plus the service: radiant_ble_hrs selected in place of
                # Zephyr's BT_HRS, and the appearance (good practice; HRP does not require it).
                foreach ($sym in @('CONFIG_HRM_BLE_HRS=y',
                                   'CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y',
                                   'CONFIG_MPSL_TIMESLOT_SESSION_COUNT=2',
                                   'CONFIG_RADIANT_BLE=y',
                                   'CONFIG_BT_DIS=y',
                                   'CONFIG_RADIANT_BLE_HRS=y',
                                   '# CONFIG_BT_HRS is not set',
                                   'CONFIG_BT_DEVICE_APPEARANCE=833')) {
                    if (-not ($cfg | Where-Object { $_ -eq $sym })) {
                        throw "hrm_ble $($t.dir): expected $sym in .config"
                    }
                }
            }

            # 4. The row's own exact .config lines (as the sample rows'). The
            # BLE rows without the option must not have it: pass B6 lifted
            # its MPSL refusal, so nothing else would notice it creeping in.
            foreach ($line in @($t.assert_config)) {
                if (-not $line) { continue }
                if (-not ($cfg | Where-Object { $_ -eq $line })) {
                    throw "hrm_ble $($t.dir): expected '$line' in .config"
                }
            }
            # 5. Symbols that must not appear at all, set or unset (hidden by
            # a `depends on`): the direct build's two-edge wake knobs on the
            # MPSL low-power row.
            foreach ($sym in @($t.assert_absent)) {
                if (-not $sym) { continue }
                $hit = $cfg | Where-Object { $_ -match "^(# )?$sym[= ]" }
                if ($hit) {
                    throw "hrm_ble $($t.dir): '$sym' must be absent from .config, found '$hit'"
                }
            }
            $hasLp = [bool]($cfg | Where-Object { $_ -ceq 'CONFIG_RADIANT_NRF_LOW_POWER=y' })
            if ($t.ble -and -not $t.lp -and $hasLp) {
                throw "hrm_ble $($t.dir): CONFIG_RADIANT_NRF_LOW_POWER is on without lowpower.conf"
            }
            # 6. The battery preset (docs/battery-builds.md). The HFXO release
            # in both directions on every row that names lp - HRM_BATTERY
            # reaches it through an imply, which fails silently - and on the
            # lowpower rows no UART driver and no log, the sw0 sense mask in
            # the generated devicetree, and the board's DC/DC main stage.
            if ($t.ContainsKey('lp') -and $hasLp -ne [bool]$t.lp) {
                throw "hrm_ble $($t.dir): CONFIG_RADIANT_NRF_LOW_POWER is $hasLp, expected $([bool]$t.lp)"
            }
            if ($t.lowpower) {
                foreach ($sym in @('# CONFIG_SERIAL is not set', '# CONFIG_LOG is not set')) {
                    if (-not ($cfg | Where-Object { $_ -ceq $sym })) {
                        throw "hrm_ble $($t.dir): expected '$sym' in .config"
                    }
                }
            }
            if ($t.sense -or $t.lowpower) {
                $dts = Get-Content -Raw (Join-Path $out 'hrm_ble\zephyr\zephyr.dts')
                if ($t.sense -and $dts -notmatch $t.sense) {
                    throw "hrm_ble $($t.dir): '$($t.sense)' not in zephyr.dts - the sense overlay did not reach the image"
                }
                if ($t.lowpower -and $dcdcDts[$t.board] -and $dts -notmatch $dcdcDts[$t.board]) {
                    throw "hrm_ble $($t.dir): the main regulator is not on DC/DC in zephyr.dts"
                }
            }

            $bleNote = if ($t.ble) { ', BLE HRS + MPSL gate' } else { '' }
            Write-Host ("  ok: {0} HAL, {1} sensor{2}" -f $RadiantBackend, $t.sensor, $bleNote)
        }
    }

    # ---- The treadmill --------------------------------------------------------
    #
    # NO -DANT_RADIO HERE either: apps/treadmill has no ANT_RADIO axis.
    if ($Backend -eq 'core') {
        $treadmillApp = Join-Path $repo 'apps\treadmill'

        foreach ($t in $treadmillTargets) {
            if ($t.dir -notlike $Only) { continue }

            $out = Join-Path $repo "build\$($t.dir)"
            Write-Host "`n=== treadmill $($t.dir)  [$($t.board)]" -ForegroundColor Cyan

            $extra = @('--', "-DRADIANT_BACKEND=$RadiantBackend")
            # IMAGE-SCOPED, same rule as apps/hrm_ble above: a wrong prefix
            # names an image that doesn't exist and is accepted in silence.
            if ($t.conf) { $extra += "-Dtreadmill_EXTRA_CONF_FILE=$($t.conf)" }

            $log = Join-Path $env:TEMP "build_$($t.dir).log"
            $rc = Invoke-West @('-z', $zephyr, 'build', '-s', $treadmillApp,
                                '-d', $out, '-b', $t.board, '-p', 'always') $extra $log `
                              -MergeStderr:([bool]$t.expect_fail)
            # An expected-failure row, as in the node loop above.
            if ($t.expect_fail) {
                if ($rc -eq 0) {
                    throw "treadmill $($t.dir): configured and built, but must be refused ('$($t.expect_fail)')"
                }
                if (-not (Select-String -Path $log -SimpleMatch $t.expect_fail -Quiet)) {
                    Get-Content $log -Tail 30
                    throw "treadmill $($t.dir): failed, but not with '$($t.expect_fail)'; full log at $log"
                }
                Write-Host "  ok: refused as expected ('$($t.expect_fail)')"
                continue
            }
            if ($rc -ne 0) {
                Get-Content $log -Tail 30
                throw "build failed for treadmill $($t.dir); full log at $log"
            }

            # 'treadmill', the basename of the application directory - the
            # same rule that decides the -D prefix above.
            $cfg = Get-Content (Join-Path $out 'treadmill\zephyr\.config')

            # 1. radiant's radio HAL, same failure mode as the node loop above.
            $want = "CONFIG_RADIANT_BACKEND_$($RadiantBackend.ToUpper())=y"
            if (-not ($cfg | Where-Object { $_ -eq $want })) {
                $got = ($cfg | Where-Object { $_ -match '^CONFIG_RADIANT_BACKEND_\w+=y' })
                throw "treadmill $($t.dir): expected $want in .config, found '$got'"
            }

            # 2. The treadmill source, so a simulator left wired in fails the
            # build instead of shipping.
            $wantSource = "CONFIG_TREADMILL_SOURCE_$($t.source)=y"
            if (-not ($cfg | Where-Object { $_ -eq $wantSource })) {
                $got = ($cfg | Where-Object { $_ -match '^CONFIG_TREADMILL_SOURCE_(SIMULATED|CUSTOM)=y' })
                throw "treadmill $($t.dir): expected $wantSource in .config, found '$got'"
            }

            # 3. The second ANT+ master, asserted in BOTH directions: a `y`
            # row proves the SDM channel compiles, fec_only proves the
            # fallback still configures. Kconfig writes an absent bool as
            # `# CONFIG_X is not set`, so the negative case matches that exact
            # line rather than the absence of `=y`.
            if ($t.sdm) {
                if (-not ($cfg | Where-Object { $_ -eq 'CONFIG_TREADMILL_ANT_SDM=y' })) {
                    throw "treadmill $($t.dir): expected CONFIG_TREADMILL_ANT_SDM=y in .config"
                }
            } else {
                if (-not ($cfg | Where-Object { $_ -eq '# CONFIG_TREADMILL_ANT_SDM is not set' })) {
                    throw "treadmill $($t.dir): expected '# CONFIG_TREADMILL_ANT_SDM is not set' in .config - " +
                          "the coexistence fallback must actually turn the second master off"
                }
            }

            # 4. The BLE interlock. TREADMILL_BLE is set by the fragment; the
            # other four are not, and that is the point of asserting them.
            # Without the MPSL gate, radiant/Kconfig's `depends on !BT ||
            # ..._GATE_MPSL` drops the nrf backend to null; with the gate but
            # session count 0, every timeslot session_open() fails while the
            # image still runs.
            #
            # BT_SMP: FTMS Table 4.1 gives the control point security
            # permission "Encryption", so a build without SMP would advertise
            # a control point no client can ever write.
            #
            # BT_LL_SOFTDEVICE: TREADMILL_BLE does not `select` it, so this
            # application relies on the SDC being the default link layer for
            # CONFIG_BT=y on nRF54L15 (verified true from .config, but latent).
            # The MPSL gate this application arbitrates through assumes the
            # SDC; a board or Kconfig change that moved to the open-source LL
            # would break arbitration with a perfectly green build.
            if ($t.ble) {
                foreach ($sym in @('CONFIG_TREADMILL_BLE=y',
                                   'CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y',
                                   'CONFIG_MPSL_TIMESLOT_SESSION_COUNT=2',
                                   'CONFIG_RADIANT_BLE_RSCS=y',
                                   # TREADMILL_BLE reaches RADIANT_BLE_RSCS by
                                   # `select`, which ignores its `depends on
                                   # !BT_RSCS`: only this line catches both.
                                   '# CONFIG_BT_RSCS is not set',
                                   'CONFIG_BT_SMP=y',
                                   'CONFIG_BT_LL_SOFTDEVICE=y')) {
                    if (-not ($cfg | Where-Object { $_ -eq $sym })) {
                        throw "treadmill $($t.dir): expected $sym in .config"
                    }
                }

                # 4b. The arbitration policy is a `choice`, so it has an arm
                # set whether or not anyone meant to. EXCLUSIVE is the default
                # every bench/CI result is taken against; NONE restores
                # last-writer-wins, a legitimate integrator choice but not one
                # to ship by accident.
                if (-not ($cfg | Where-Object { $_ -eq 'CONFIG_TREADMILL_CTRL_POLICY_EXCLUSIVE=y' })) {
                    throw "treadmill $($t.dir): expected " +
                          "CONFIG_TREADMILL_CTRL_POLICY_EXCLUSIVE=y in .config - " +
                          "without it two controllers write the same setpoint " +
                          "with no signal to either"
                }
            }

            # 5. The heart-rate slave, on the row that asks for it.
            if ($t.hr) {
                if (-not ($cfg | Where-Object { $_ -eq 'CONFIG_TREADMILL_HR_RX=y' })) {
                    throw "treadmill $($t.dir): expected CONFIG_TREADMILL_HR_RX=y in .config"
                }
            }

            # 6. The row's own exact .config lines (as the node rows').
            foreach ($line in @($t.assert_config)) {
                if (-not $line) { continue }
                if (-not ($cfg | Where-Object { $_ -eq $line })) {
                    throw "treadmill $($t.dir): expected '$line' in .config"
                }
            }

            $notes = @()
            if ($t.sdm) { $notes += 'FE-C + SDM' } else { $notes += 'FE-C only' }
            if ($t.ble) { $notes += 'FTMS + RSC + SMP + MPSL gate' }
            if ($t.hr)  { $notes += 'ANT+ HR slave' }
            Write-Host ("  ok: {0} HAL, {1} source, {2}" -f $RadiantBackend, $t.source, ($notes -join ', '))
        }
    }

    # ---- The smart trainer -----------------------------------------------------
    if ($Backend -eq 'core') {
        $smartTrainerApp = Join-Path $repo 'apps\smart_trainer'
        foreach ($t in $trainerTargets) {
            if ($t.dir -notlike $Only) { continue }

            $out = Join-Path $repo "build\$($t.dir)"
            Write-Host "`n=== smart_trainer $($t.dir)  [$($t.board)]" -ForegroundColor Cyan

            $extra = @('--', "-DRADIANT_BACKEND=$RadiantBackend")
            # IMAGE-SCOPED: the prefix is the application directory's basename.
            if ($t.conf) { $extra += "-Dsmart_trainer_EXTRA_CONF_FILE=$($t.conf)" }

            $log = Join-Path $env:TEMP "build_$($t.dir).log"
            $rc = Invoke-West @('-z', $zephyr, 'build', '-s', $smartTrainerApp,
                                '-d', $out, '-b', $t.board, '-p', 'always') $extra $log `
                              -MergeStderr:([bool]$t.expect_fail)
            if ($t.expect_fail) {
                if ($rc -eq 0) {
                    throw "smart_trainer $($t.dir): configured and built, but must be refused ('$($t.expect_fail)')"
                }
                if (-not (Select-String -Path $log -SimpleMatch $t.expect_fail -Quiet)) {
                    Get-Content $log -Tail 30
                    throw "smart_trainer $($t.dir): failed, but not with '$($t.expect_fail)'; full log at $log"
                }
                Write-Host "  ok: refused as expected ('$($t.expect_fail)')"
                continue
            }
            if ($rc -ne 0) {
                Get-Content $log -Tail 30
                throw "build failed for smart_trainer $($t.dir); full log at $log"
            }

            $cfg = Get-Content (Join-Path $out 'smart_trainer\zephyr\.config')
            if ($t.source -eq 'SIMULATED') {
                $slots = if ($t.ble) { 20 } else { 4 }
                foreach ($line in @('CONFIG_RADIANT_SEC_PROVENANCE=y',
                    "CONFIG_MBEDTLS_PSA_KEY_SLOT_COUNT=$slots", '# CONFIG_DEVMEM_SHELL is not set')) {
                    if ($cfg -cnotcontains $line) {
                        throw "smart_trainer $($t.dir): expected '$line' in .config"
                    }
                }
            } elseif ($cfg -ccontains 'CONFIG_RADIANT_SEC_PROVENANCE=y') {
                throw "smart_trainer $($t.dir): custom source must define its measurement policy before serving provenance"
            }

            $want = "CONFIG_RADIANT_BACKEND_$($RadiantBackend.ToUpper())=y"
            if (-not ($cfg | Where-Object { $_ -eq $want })) {
                $got = ($cfg | Where-Object { $_ -match '^CONFIG_RADIANT_BACKEND_\w+=y' })
                throw "smart_trainer $($t.dir): expected $want in .config, found '$got'"
            }
            $wantSource = "CONFIG_SMART_TRAINER_SOURCE_$($t.source)=y"
            if (-not ($cfg | Where-Object { $_ -eq $wantSource })) {
                throw "smart_trainer $($t.dir): expected $wantSource in .config"
            }
            # The BLE interlock: the gate, its session, SMP and the SDC come from
            # `select`/`default` on SMART_TRAINER_BLE, not from the fragment.
            if ($t.ble) {
                foreach ($sym in @('CONFIG_SMART_TRAINER_BLE=y',
                                   'CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y',
                                   'CONFIG_MPSL_TIMESLOT_SESSION_COUNT=2',
                                   'CONFIG_BT_SMP=y',
                                   'CONFIG_BT_LL_SOFTDEVICE=y',
                                   'CONFIG_RADIANT_BLE_FTMS_INDOOR_BIKE=y',
                                   'CONFIG_RADIANT_CTRL_ARBITER=y')) {
                    if (-not ($cfg | Where-Object { $_ -eq $sym })) {
                        throw "smart_trainer $($t.dir): expected $sym in .config"
                    }
                }
            } elseif (-not ($cfg | Where-Object { $_ -eq '# CONFIG_BT is not set' })) {
                throw "smart_trainer $($t.dir): expected '# CONFIG_BT is not set' in .config"
            }
            foreach ($line in @($t.assert_config)) {
                if (-not $line) { continue }
                if (-not ($cfg | Where-Object { $_ -eq $line })) {
                    throw "smart_trainer $($t.dir): expected '$line' in .config"
                }
            }
            $note = if ($t.ble) { 'FE-C + FTMS Indoor Bike + MPSL gate' } else { 'FE-C only' }
            Write-Host ("  ok: {0} HAL, {1} source, {2}" -f $RadiantBackend, $t.source, $note)
        }
    }

    # ---- The power meter --------------------------------------------------------
    if ($Backend -eq 'core') {
        $powerMeterApp = Join-Path $repo 'apps\power_meter'
        foreach ($t in $powerMeterTargets) {
            if ($t.dir -notlike $Only) { continue }

            $out = Join-Path $repo "build\$($t.dir)"
            Write-Host "`n=== power_meter $($t.dir)  [$($t.board)]" -ForegroundColor Cyan

            # IMAGE-SCOPED, conf and overlay alike: the prefix is the
            # application directory's basename.
            $extra = @('--', "-DRADIANT_BACKEND=$RadiantBackend")
            if ($t.conf) { $extra += "-Dpower_meter_EXTRA_CONF_FILE=$($t.conf)" }
            if ($t.overlay) { $extra += "-Dpower_meter_EXTRA_DTC_OVERLAY_FILE=$($t.overlay)" }

            $log = Join-Path $env:TEMP "build_$($t.dir).log"
            $rc = Invoke-West @('-z', $zephyr, 'build', '-s', $powerMeterApp,
                                '-d', $out, '-b', $t.board, '-p', 'always') $extra $log `
                              -MergeStderr:([bool]$t.expect_fail)
            if ($t.expect_fail) {
                if ($rc -eq 0) {
                    throw "power_meter $($t.dir): configured and built, but must be refused ('$($t.expect_fail)')"
                }
                if (-not (Select-String -Path $log -SimpleMatch $t.expect_fail -Quiet)) {
                    Get-Content $log -Tail 30
                    throw "power_meter $($t.dir): failed, but not with '$($t.expect_fail)'; full log at $log"
                }
                Write-Host "  ok: refused as expected ('$($t.expect_fail)')"
                continue
            }
            if ($rc -ne 0) {
                Get-Content $log -Tail 30
                throw "build failed for power_meter $($t.dir); full log at $log"
            }

            $zdir = Join-Path $out 'power_meter\zephyr'
            $cfg = Get-Content (Join-Path $zdir '.config')
            $want = "CONFIG_RADIANT_BACKEND_$($RadiantBackend.ToUpper())=y"
            # The BLE interlock: the gate, its sessions and the SDC come from
            # `select`/`default` on POWER_METER_BLE, not from the fragment.
            $bleLines = if ($t.ble) {
                @('CONFIG_POWER_METER_BLE=y', 'CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y',
                  'CONFIG_MPSL_TIMESLOT_SESSION_COUNT=2', 'CONFIG_BT_LL_SOFTDEVICE=y')
            } else { @('# CONFIG_BT is not set') }
            foreach ($line in @($want, 'CONFIG_POWER_METER=y', 'CONFIG_POWER_METER_BOOT_TIME=y',
                                'CONFIG_RADIANT_SEC_PROVENANCE=y') + $bleLines + @($t.assert_config)) {
                if (-not $line) { continue }
                if ($cfg -cnotcontains $line) {
                    throw "power_meter $($t.dir): expected '$line' in .config"
                }
            }
            # The HFXO release in both directions: POWER_METER_BATTERY reaches
            # it through an imply, which fails silently.
            $hasLp = $cfg -ccontains 'CONFIG_RADIANT_NRF_LOW_POWER=y'
            if ($hasLp -ne [bool]$t.lp) {
                throw "power_meter $($t.dir): CONFIG_RADIANT_NRF_LOW_POWER is $hasLp, expected $([bool]$t.lp)"
            }
            if ($t.lowpower) {
                foreach ($line in @('# CONFIG_SERIAL is not set', '# CONFIG_LOG is not set', '# CONFIG_SHELL is not set')) {
                    if ($cfg -cnotcontains $line) {
                        throw "power_meter $($t.dir): expected '$line' in .config"
                    }
                }
            }
            if ($t.sense -or $t.lowpower) {
                $dts = Get-Content -Raw (Join-Path $zdir 'zephyr.dts')
                if ($t.sense -and $dts -notmatch $t.sense) {
                    throw "power_meter $($t.dir): '$($t.sense)' not in zephyr.dts - the sense overlay did not reach the image"
                }
                if ($t.lowpower -and $dcdcDts[$t.board] -and $dts -notmatch $dcdcDts[$t.board]) {
                    throw "power_meter $($t.dir): the main regulator is not on DC/DC in zephyr.dts"
                }
            }
            $note = if ($t.ble) { 'ANT+ 0x0B + BLE CPS + MPSL gate' } elseif ($t.lowpower) { 'battery preset' } elseif ($t.lp) { 'battery preset, bench console' } else { 'shell build' }
            Write-Host ("  ok: {0} HAL, provenance on, {1}" -f $RadiantBackend, $note)
        }
    }

    # ---- The heart-rate transmitter sample ------------------------------------
    #
    # NO -DANT_RADIO OR -DRADIANT_BACKEND HERE: the sample has neither axis (see
    # $sampleTargets). A plain -DEXTRA_CONF_FILE, because that is what the
    # sample's README tells a user to type; the .config read-back below is what
    # proves it reached the image.
    if ($Backend -eq 'core') {
        $sampleApp = Join-Path $repo 'radiant\samples\hr_transmitter'

        foreach ($t in $sampleTargets) {
            if ($t.dir -notlike $Only) { continue }

            $out = Join-Path $repo "build\$($t.dir)"
            Write-Host "`n=== hr_transmitter $($t.dir)  [$($t.board)]" -ForegroundColor Cyan

            $extra = @('--')
            if ($t.modules) { $extra += "-DEXTRA_ZEPHYR_MODULES=$($t.modules)" }
            if ($t.conf) { $extra += "-DEXTRA_CONF_FILE=$($t.conf)" }
            if ($t.overlay) { $extra += "-DEXTRA_DTC_OVERLAY_FILE=$($t.overlay)" }

            $log = Join-Path $env:TEMP "build_$($t.dir).log"
            $rc = Invoke-West @('-z', $zephyr, 'build', '-s', $sampleApp,
                                '-d', $out, '-b', $t.board, '-p', 'always') $extra $log
            if ($rc -ne 0) {
                Get-Content $log -Tail 30
                throw "build failed for hr_transmitter $($t.dir); full log at $log"
            }

            # 'hr_transmitter', the basename of the application directory.
            $zdir = Join-Path $out 'hr_transmitter\zephyr'
            $cfg = Get-Content (Join-Path $zdir '.config')

            # 1. radiant's radio HAL: a null-radio transmitter boots, prints
            # "Transmitting" and puts nothing on the air.
            $want = "CONFIG_RADIANT_BACKEND_$($t.radiant.ToUpper())=y"
            if (-not ($cfg | Where-Object { $_ -eq $want })) {
                $got = ($cfg | Where-Object { $_ -match '^CONFIG_RADIANT_BACKEND_\w+=y' })
                throw "hr_transmitter $($t.dir): expected $want in .config, found '$got'"
            }

            # 2. lowpower.conf took effect. Kconfig writes an absent bool as
            # `# CONFIG_X is not set`, so match that exact line.
            if ($t.lowpower) {
                foreach ($sym in @('# CONFIG_SERIAL is not set', '# CONFIG_LOG is not set')) {
                    if (-not ($cfg | Where-Object { $_ -ceq $sym })) {
                        throw "hr_transmitter $($t.dir): expected '$sym' in .config"
                    }
                }
            }

            # 2b. The row's own exact lines.
            foreach ($line in @($t.assert_config)) {
                if (-not $line) { continue }
                if (-not ($cfg | Where-Object { $_ -ceq $line })) {
                    throw "hr_transmitter $($t.dir): expected '$line' in .config"
                }
            }

            # 2c. The HFXO release (power plan Track B), in both directions:
            # lowpower.conf reaches it through an imply, which fails silently.
            $hasLp = [bool]($cfg | Where-Object { $_ -ceq 'CONFIG_RADIANT_NRF_LOW_POWER=y' })
            if ($hasLp -ne [bool]$t.lp) {
                throw "hr_transmitter $($t.dir): CONFIG_RADIANT_NRF_LOW_POWER is $hasLp, expected $([bool]$t.lp)"
            }

            # 3. The channel type, in both directions.
            $wantType = if ($t.one_way) { 'CONFIG_HR_TX_ONE_WAY=y' } else { '# CONFIG_HR_TX_ONE_WAY is not set' }
            if (-not ($cfg | Where-Object { $_ -ceq $wantType })) {
                throw "hr_transmitter $($t.dir): expected '$wantType' in .config"
            }

            # 4. The regulator, read from the generated devicetree: REG1 on
            # DC/DC (mode 1) where the row asks for it, and REG0 still
            # disabled - its DC/DC is the one the clone's inductor cannot take.
            # A dropped overlay builds green on LDO, so only this notices.
            if ($t.dcdc) {
                $dts = Get-Content -Raw (Join-Path $zdir 'zephyr.dts')
                if ($dts -notmatch 'reg1: regulator@40000578 \{[^}]*regulator-initial-mode = < 0x1 >;') {
                    throw "hr_transmitter $($t.dir): reg1 is not on DC/DC in zephyr.dts"
                }
                if ($dts -notmatch 'reg0: regulator@40000580 \{[^}]*status = "disabled";') {
                    throw "hr_transmitter $($t.dir): reg0 is no longer disabled in zephyr.dts"
                }
            }

            switch ($t.pkg) {
                'uf2' { Copy-Item (Join-Path $zdir 'zephyr.uf2') (Join-Path $dist $t.artifact) -Force }
                'hex' { Copy-Item (Join-Path $zdir 'zephyr.hex') (Join-Path $dist $t.artifact) -Force }
            }

            $notes = @()
            if ($t.lowpower) { $notes += 'lowpower' }
            if ($t.dcdc) { $notes += 'REG1 DC/DC' }
            if ($t.one_way) { $notes += 'MASTER_TX_ONLY' } else { $notes += 'bidirectional MASTER' }
            Write-Host ("  ok: {0} HAL, {1}" -f $t.radiant, ($notes -join ', '))
        }
    }

    # ---- The speed/cadence sensor sample --------------------------------------
    #
    # Sysbuild, so the conf is IMAGE-SCOPED: the prefix is the sample
    # directory's basename, and a wrong prefix is silently ignored - which is
    # what the .config read-back below is for.
    if ($Backend -eq 'core') {
        $cscApp = Join-Path $repo 'radiant\samples\csc_sensor'
        foreach ($t in $cscTargets) {
            if ($t.dir -notlike $Only) { continue }

            $out = Join-Path $repo "build\$($t.dir)"
            Write-Host "`n=== csc_sensor $($t.dir)  [$($t.board)]" -ForegroundColor Cyan
            $extra = @('--', "-Dcsc_sensor_EXTRA_CONF_FILE=$($t.conf)")
            $log = Join-Path $env:TEMP "build_$($t.dir).log"
            $rc = Invoke-West @('-z', $zephyr, 'build', '-s', $cscApp, '--sysbuild',
                                '-d', $out, '-b', $t.board, '-p', 'always') $extra $log `
                              -MergeStderr:([bool]$t.expect_fail)
            if ($t.expect_fail) {
                if ($rc -eq 0) {
                    throw "csc_sensor $($t.dir): configured and built, but must be refused ('$($t.expect_fail)')"
                }
                if (-not (Select-String -Path $log -SimpleMatch $t.expect_fail -Quiet)) {
                    Get-Content $log -Tail 30
                    throw "csc_sensor $($t.dir): failed, but not with '$($t.expect_fail)'; full log at $log"
                }
                Write-Host "  ok: refused as expected ('$($t.expect_fail)')"
                continue
            }
            if ($rc -ne 0) {
                Get-Content $log -Tail 30
                throw "build failed for csc_sensor $($t.dir); full log at $log"
            }
            $cfg = Get-Content (Join-Path $out 'csc_sensor\zephyr\.config')
            foreach ($line in @($t.assert_config)) {
                if (-not $line) { continue }
                if ($cfg -cnotcontains $line) {
                    throw "csc_sensor $($t.dir): expected '$line' in .config"
                }
            }
            Write-Host "  ok: $($t.conf)"
        }
    }

    # ---- The weight scale simulator --------------------------------------------
    if ($Backend -eq 'core') {
        foreach ($t in $scaleTargets) {
            if ($t.dir -notlike $Only) { continue }

            $out = Join-Path $repo "build\$($t.dir)"
            Write-Host "`n=== scale $($t.dir)  [$($t.board)]" -ForegroundColor Cyan
            $extra = @('--', '-DRADIANT_BACKEND=nrf') + $t.extra
            $log = Join-Path $env:TEMP "build_$($t.dir).log"
            $rc = Invoke-West @('-z', $zephyr, 'build', '-s', (Join-Path $repo 'apps\scale'), '--no-sysbuild',
                                '-d', $out, '-b', $t.board, '-p', 'always') $extra $log
            if ($rc -ne 0) {
                Get-Content $log -Tail 30
                throw "build failed for scale $($t.dir); full log at $log"
            }
            $cfg = Get-Content (Join-Path $out 'zephyr\.config')
            foreach ($line in @('CONFIG_RADIANT_BACKEND_NRF=y', 'CONFIG_SCALE=y', $t.want)) {
                if ($cfg -cnotcontains $line) { throw "scale $($t.dir): expected '$line' in .config" }
            }
            # No generic memory shell in a provenance image (ruling R152).
            if ($cfg -ccontains 'CONFIG_RADIANT_SEC_PROVENANCE=y' -and $cfg -ccontains 'CONFIG_DEVMEM_SHELL=y') {
                throw "scale $($t.dir): CONFIG_DEVMEM_SHELL is on"
            }
            Write-Host "  ok: $($t.want)"
        }
    }

    # ---- The starter bike light ------------------------------------------------
    if ($Backend -eq 'core') {
        foreach ($t in $lightTargets) {
            if ($t.dir -notlike $Only) { continue }

            $out = Join-Path $repo "build\$($t.dir)"
            Write-Host "`n=== bike_light $($t.dir)  [$($t.board)]" -ForegroundColor Cyan
            $extra = @('--', '-DRADIANT_BACKEND=nrf', '-Dbike_light_EXTRA_CONF_FILE=light.conf;module.conf')
            if ($t.nosync) { $extra += '-DCONFIG_RADIANT_LIGHT_GROUP_SYNC=n' }
            $log = Join-Path $env:TEMP "build_$($t.dir).log"
            $rc = Invoke-West @('-z', $zephyr, 'build', '-s', (Join-Path $repo 'apps\bike_light'), '--sysbuild',
                                '-d', $out, '-b', $t.board, '-p', 'always') $extra $log
            if ($rc -ne 0) {
                Get-Content $log -Tail 30
                throw "build failed for bike_light $($t.dir); full log at $log"
            }
            $cfg = Get-Content (Join-Path $out 'bike_light\zephyr\.config')
            foreach ($line in $lightAsserts + $(if ($t.nosync) { $lightNoSyncAsserts } else { $lightSyncAsserts })) {
                if ($cfg -cnotcontains $line) {
                    throw "bike_light $($t.dir): expected '$line' in .config"
                }
            }
            Write-Host "  ok: light.conf;module.conf$(if ($t.nosync) { ', no group sync' })"
        }
    }

    # ---- The bare-metal ports --------------------------------------------------
    if ($Backend -eq 'core') {
        foreach ($t in $bareTargets) {
            if ($t.dir -notlike $Only) { continue }

            Write-Host "`n=== $($t.dir)  [$($t.port), bare metal]" -ForegroundColor Cyan
            if ($t.port -eq 'ch572') {
                $sdk = $Ch572SdkDir; $sdkVar = 'CH572_SDK_DIR'; $sdkParam = '-Ch572SdkDir'
                $probe = 'EXAM\SRC\StdPeriphDriver\inc\CH572SFR.h'
                $prefixVar = 'RISCV_GCC_PREFIX'; $toolchain = 'riscv-gcc.cmake'
            } else {
                $sdk = $Phy62xxSdkDir; $sdkVar = 'PHY62XX_SDK_DIR'; $sdkParam = '-Phy62xxSdkDir'
                $probe = 'misc\bb_rom_sym_m0.gcc'
                $prefixVar = 'ARM_GCC_PREFIX'; $toolchain = 'arm-gcc.cmake'
            }
            if (-not $sdk) {
                Write-Host "  SKIPPED: no SDK. Set `$env:$sdkVar or pass $sdkParam (radiant\port\$($t.port)\README.md)." -ForegroundColor DarkYellow
                continue
            }
            if (-not (Test-Path (Join-Path $sdk $probe))) {
                throw "$($t.dir): no $probe in $sdkVar '$sdk'"
            }

            if ($t.port -eq 'ch572') {
                $prefix = $RiscvGccPrefix
                if (-not $prefix) {
                    # Bundles with a pre-1.0 Zephyr SDK, GCC 12.2: no gnu\ in the path.
                    $gcc = Get-Item 'C:\ncs\toolchains\*\opt\zephyr-sdk\riscv64-zephyr-elf\bin\riscv64-zephyr-elf-gcc.exe' |
                        Select-Object -First 1
                    if (-not $gcc) {
                        Write-Host "  SKIPPED: no RISC-V GCC 12.2 under C:\ncs\toolchains. Pass -RiscvGccPrefix." -ForegroundColor DarkYellow
                        continue
                    }
                    $prefix = $gcc.FullName -replace 'gcc\.exe$', ''
                }
            } else {
                $gcc = Get-Item "C:\ncs\toolchains\*\opt\zephyr-sdk\gnu\arm-zephyr-eabi\bin\arm-zephyr-eabi-gcc.exe" |
                    Select-Object -First 1
                if (-not $gcc) { throw "$($t.dir): no arm-zephyr-eabi-gcc under C:\ncs\toolchains" }
                $prefix = $gcc.FullName -replace 'gcc\.exe$', ''
            }
            $prefix = $prefix -replace '\\', '/'

            # From nothing each time, as west's -p always.
            $out = Join-Path $repo "build\$($t.dir)"
            if (Test-Path $out) { Remove-Item -Recurse -Force $out }
            $portDir = (Join-Path $repo "radiant\port\$($t.port)") -replace '\\', '/'
            $log = Join-Path $env:TEMP "build_$($t.dir).log"
            $configure = @('-G', 'Ninja', '-S', "$portDir/$($t.app)", '-B', $out,
                           "-DCMAKE_TOOLCHAIN_FILE=$portDir/$toolchain", "-D$prefixVar=$prefix",
                           "-D$sdkVar=$($sdk -replace '\\', '/')") + @($t.extra | Where-Object { $_ })
            # 'Continue' for the reason above Invoke-West.
            $prev = $ErrorActionPreference
            $ErrorActionPreference = 'Continue'
            & cmake @configure 2>&1 | ForEach-Object { "$_" } | Out-File -Encoding utf8 $log
            $rc = $LASTEXITCODE
            if ($rc -eq 0) {
                & cmake --build $out 2>&1 | ForEach-Object { "$_" } | Out-File -Encoding utf8 -Append $log
                $rc = $LASTEXITCODE
            }
            $ErrorActionPreference = $prev
            if ($t.expect_fail) {
                if ($rc -eq 0) { throw "$($t.dir): built, but must be refused ('$($t.expect_fail)')" }
                if (-not (Select-String -Path $log -SimpleMatch $t.expect_fail -Quiet)) {
                    Get-Content $log -Tail 30
                    throw "$($t.dir): failed, but not with '$($t.expect_fail)'; full log at $log"
                }
                Write-Host "  ok: refused as expected ('$($t.expect_fail)')"
                # Or the refused build's exit code becomes the script's.
                $global:LASTEXITCODE = 0
                continue
            }
            if ($rc -ne 0) {
                Get-Content $log -Tail 30
                throw "build failed for $($t.dir); full log at $log"
            }
            $elf = Join-Path $out "$($t.elf).elf"
            if (-not (Test-Path $elf)) { throw "$($t.dir): no $($t.elf).elf" }
            if ($t.ContainsKey('pairing')) {
                $has = [bool](& "${prefix}nm.exe" $elf | Where-Object { $_ -cmatch ' ble_smp_rx$' })
                if ($has -ne $t.pairing) { throw "$($t.dir): pairing code in the image is $has, expected $($t.pairing)" }
            }
            if ($t.ContainsKey('sync')) {
                # Its state, in light_main.c. On the CH572 off mode's code must
                # agree: it lies over .bss only with group sync, if there is an off mode.
                $syms = & "${prefix}nm.exe" $elf
                $has = [bool]($syms | Where-Object { $_ -cmatch ' gsync$' })
                if ($has -ne $t.sync) { throw "$($t.dir): group sync in the image is $has, expected $($t.sync)" }
                if ($t.port -eq 'ch572') {
                    $at = foreach ($s in '_bss_start', '_offcode_end') {
                        "$($syms | Where-Object { $_ -cmatch " $s`$" })".Split(' ')[0]
                    }
                    if (-not $at[0] -or -not $at[1]) { throw "$($t.dir): no _bss_start or _offcode_end" }
                    $want = $t.sync -and $t.off -ne $false
                    if (($at[0] -ne $at[1]) -ne $want) { throw "$($t.dir): off mode's code over .bss is $($at[0] -ne $at[1]), expected $want" }
                }
            }
            if ($t.app -eq 'trainer') {
                $has = [bool](& "${prefix}nm.exe" $elf | Where-Object { $_ -cmatch ' ble_pair_button$' })
                if ($has -ne [bool]$t.button) { throw "$($t.dir): the pairing button in the image is $has, expected $([bool]$t.button)" }
            }
            if ($t.ContainsKey('radio')) {
                # One radio an image. The link optimiser inlines the start
                # functions, but leaves a symbol for each source file it took.
                $syms = & "${prefix}nm.exe" $elf
                $ant = [bool]($syms | Where-Object { $_ -cmatch ' (radiant_radio_phy62xx\.c\.|radiant_radio_init$|radiant_ant_init$)' })
                $ble = [bool]($syms | Where-Object { $_ -cmatch ' (ble_radio\.c\.|ble_radio_start$|ble_link_init$)' })
                if ($ant -ne ($t.radio -eq 'ant') -or $ble -ne ($t.radio -eq 'ble')) {
                    throw "$($t.dir): in the image, ANT radio $ant and Bluetooth radio $ble; wanted $($t.radio) only"
                }
            }
            Select-String -Path $log -Pattern '^\s*(FLASH|RAM|ram):' | ForEach-Object { Write-Host "  $($_.Line.Trim())" }
            Write-Host "  ok: $($t.elf).elf"
        }
    }

    # ---- The Matter release images --------------------------------------------
    if ($Backend -eq 'core' -and @($matterTargets | Where-Object { $_.dir -like $Only }).Count -gt 0) {
        $keyFile = if ($MatterKey) { $MatterKey } elseif ($env:RADIANT_MCUBOOT_KEY) { $env:RADIANT_MCUBOOT_KEY } else { $null }
        if ($keyFile) {
            if (-not (Test-Path $keyFile)) { throw "MCUboot signing key not found: $keyFile" }
            $keyFile = (Resolve-Path $keyFile).Path -replace '\\', '/'
        }
        foreach ($t in $matterTargets) {
            if ($t.dir -notlike $Only) { continue }
            $threadApp = Join-Path $repo $t.app
            $out = Join-Path $repo "build\$($t.dir)"
            Write-Host "`n=== $($t.artifact)  [$($t.board)]  Matter" -ForegroundColor Cyan
            # A fragment, not -DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE: a quoted
            # Kconfig string does not survive the trip through west and
            # PowerShell. Outside $out because -p always empties it.
            $sbConf = $t.sysbuild_conf
            if ($keyFile) {
                $keyConf = Join-Path $repo "build\$($t.dir)_signing_key.conf"
                [IO.File]::WriteAllText($keyConf, "SB_CONFIG_BOOT_SIGNATURE_KEY_FILE=`"$keyFile`"`n")
                $sbConf += ";$($keyConf -replace '\\', '/')"
            }
            $extra = @('--', "-DANT_RADIO=core", "-DRADIANT_BACKEND=nrf",
                       "-DEXTRA_CONF_FILE=$($t.conf)", "-DEXTRA_DTC_OVERLAY_FILE=$($t.overlay)",
                       "-DSB_EXTRA_CONF_FILE=$sbConf", "-DBOARD_ROOT=$($repo -replace '\\', '/')")
            $log = Join-Path $env:TEMP "build_$($t.dir).log"
            $rc = Invoke-West @('-z', $zephyr, 'build', '-s', $threadApp, '--sysbuild',
                                '-d', $out, '-b', $t.board, '-p', 'always') $extra $log
            if ($rc -ne 0) {
                Get-Content $log -Tail 30
                throw "build failed for $($t.dir); full log at $log"
            }
            $cfg = Get-Content (Join-Path $out 'dongle_thread\zephyr\.config')
            foreach ($line in @($t.assert_config)) {
                if ($cfg -cnotcontains $line) { throw "$($t.dir): expected '$line' in .config" }
            }
            foreach ($rule in $matterReleaseRefuse) {
                $neg = $rule -match '!='
                $sym, $val = $rule -split '!?=', 2
                $got = $null
                foreach ($l in $cfg) {
                    if ($l -ceq "# $sym is not set") { $got = 'n'; break }
                    if ($l.StartsWith("$sym=")) { $got = $l.Substring($sym.Length + 1); break }
                }
                if ($null -eq $got) { continue }
                if (($neg -and $got -ne $val) -or (-not $neg -and $got -eq $val)) {
                    throw "$($t.dir): release check refuses $sym=$got"
                }
            }
            $sb = Get-Content (Join-Path $out 'zephyr\.config')
            foreach ($line in @($t.assert_sysbuild)) {
                if ($sb -cnotcontains $line) { throw "$($t.dir): expected '$line' in sysbuild .config" }
            }
            $keyLine = @($sb | Where-Object { $_ -clike 'SB_CONFIG_BOOT_SIGNATURE_KEY_FILE=*' })[0]
            $keyWant = if ($keyFile) { "SB_CONFIG_BOOT_SIGNATURE_KEY_FILE=`"$keyFile`"" } else { 'SB_CONFIG_BOOT_SIGNATURE_KEY_FILE="*/bootloader/mcuboot/root-ed25519.pem"' }
            if ($keyLine -cnotlike $keyWant) { throw "$($t.dir): sysbuild signed with $keyLine, expected $keyWant" }
            $keyUsed = ($keyLine -split '=', 2)[1].Trim('"')
            # What the linker kept (release.yml's assert-symbols steps):
            # the ANT radio, the Matter plane and the four sinks, exactly.
            if (-not $script:nmTool) {
                $found = Get-Command 'arm-zephyr-eabi-nm.exe' -ErrorAction SilentlyContinue
                $script:nmTool = if ($found) { $found.Source } else {
                    @(Get-ChildItem 'C:\ncs\toolchains' -Recurse -Filter 'arm-zephyr-eabi-nm.exe' -ErrorAction SilentlyContinue | Select-Object -First 1)[0].FullName
                }
            }
            $elfPath = Join-Path $out 'dongle_thread\zephyr\zephyr.elf'
            $syms = @(& $script:nmTool --defined-only $elfPath | ForEach-Object { (-split $_)[-1] })
            foreach ($sym in $matterElfSymbols) {
                if ($syms -cnotcontains $sym) { throw "$($t.dir): $sym is not defined in the ELF" }
            }
            if (-not ($syms | Where-Object { $_ -clike '_ZN4chip*' })) { throw "$($t.dir): no chip:: symbols in the ELF" }
            $sinks = @($syms | Where-Object { $_ -cmatch '^radiant_\w+_sink$' } | Sort-Object -Unique)
            if (($sinks -join ',') -cne (($matterSinks | Sort-Object) -join ',')) {
                throw "$($t.dir): sinks are '$($sinks -join ', ')', expected '$($matterSinks -join ', ')'"
            }
            if ($syms | Where-Object { $_ -match '(?i)provenance' }) { throw "$($t.dir): provenance symbol in the image" }
            $hex = Join-Path $out ("merged_{0}.hex" -f ($t.board -replace '/', '_'))
            $ota = Join-Path $out 'matter.ota'
            foreach ($f in @($hex, $ota)) { if (-not (Test-Path $f)) { throw "$($t.dir): no $f" } }
            Copy-Item $hex (Join-Path $dist $t.artifact) -Force
            Copy-Item $ota (Join-Path $dist $t.ota) -Force
            Write-Host "  ok: MCUboot + OTA + factory data, signed with $keyUsed"
            if ($t.release -and $keyFile) {
                Write-Host "  NOTE: signed with $keyFile, not the release's default key: a board flashed with this image takes OTA only from that key." -ForegroundColor Yellow
            }
            $built += $t
        }
    }

    # ---- The Equipment Component Service ---------------------------------------
    #
    # Unlike the sections above, a failed row does not stop the run: this
    # section is about 120 builds, the bench needs to know every row's
    # verdict at once, and a failure is still fatal - it throws after the
    # last row, naming every failed row. Each row's image goes in its set's
    # folder only when the row passed (a stale image never stands in).
    $ecRows = @($ecTargets | Where-Object { $_.dir -like $Only })
    if ($Backend -eq 'core' -and $ecRows.Count -gt 0) {
        $ecSha = (& git -C $repo rev-parse --short=8 HEAD).Trim()
        if (& git -C $repo status --porcelain --untracked-files=normal) { $ecSha += '-dirty' }
        $ecStage = Join-Path $repo "build\ecomp_$ecSha"
        $ecFailed = @()
        $ecManifest = @()
        if (-not $script:sizeTool) {
            $found = Get-Command 'arm-zephyr-eabi-size.exe' -ErrorAction SilentlyContinue
            $script:sizeTool = if ($found) { $found.Source } else {
                @(Get-ChildItem 'C:\ncs\toolchains' -Recurse -Filter 'arm-zephyr-eabi-size.exe' -ErrorAction SilentlyContinue | Select-Object -First 1)[0].FullName
            }
        }
        if (-not $script:sizeTool) { throw "arm-zephyr-eabi-size.exe not found (dot-source scripts\env.ps1)" }
        foreach ($t in $ecRows) {
            # A row's old staged image goes first, so a failed row leaves
            # nothing behind to be flashed by mistake.
            if ($t.stage) { Remove-Item (Join-Path $ecStage "$($t.stage)\$($t.dir).*") -ErrorAction SilentlyContinue }
            $out = Join-Path $repo "build\$($t.dir)"
            $rowApp = Join-Path $repo $t.app
            Write-Host "`n=== $($t.dir)  [$($t.board)]  $($t.conf)" -ForegroundColor Cyan
            # Image-scoped overlays under sysbuild (equipment_, remote_,
            # bike_light_EXTRA_CONF_FILE); apps/dongle_thread's plain
            # EXTRA_CONF_FILE as scripts\build_p4.ps1 passes it.
            $extra = @('--', "-DRADIANT_BACKEND=$($t.radiant)")
            if ($t.dongle) { $extra += '-DANT_RADIO=core' }
            if ($t.conf) {
                $extra += $(if ($t.sysbuild) { "-D$($t.image)_EXTRA_CONF_FILE=$($t.conf)" } else { "-DEXTRA_CONF_FILE=$($t.conf)" })
            }
            $extra += @($t.extra | Where-Object { $_ })
            $westArgs = @('-z', $zephyr, 'build', '-s', $rowApp)
            if ($t.sysbuild) { $westArgs += '--sysbuild' }
            $westArgs += @('-d', $out, '-b', $t.board, '-p', 'always')
            $log = Join-Path $env:TEMP "build_$($t.dir).log"
            $rc = Invoke-West $westArgs $extra $log -MergeStderr
            $why = $null
            $zdir = $null
            if ($rc -ne 0) {
                $why = "build failed; log at $log"
                Get-Content $log -Tail 20
            } else {
                foreach ($cand in @((Join-Path $out "$($t.image)\zephyr"), (Join-Path $out 'zephyr'))) {
                    if (Test-Path (Join-Path $cand 'zephyr.elf')) { $zdir = $cand; break }
                }
                if (-not $zdir) { $why = 'no zephyr.elf' }
                elseif (-not ((Test-Path (Join-Path $zdir 'zephyr.uf2')) -or (Test-Path (Join-Path $zdir 'zephyr.hex')))) { $why = 'no zephyr.uf2 or zephyr.hex' }
            }
            if (-not $why) {
                $cfg = Get-Content (Join-Path $zdir '.config')
                $want = "CONFIG_RADIANT_BACKEND_$($t.radiant.ToUpper())=y"
                foreach ($line in @($want) + @($t.assert_config)) {
                    if ($line -and $cfg -cnotcontains $line) { $why = "expected '$line' in .config"; break }
                }
                if (-not $why) {
                    foreach ($line in @($t.refuse)) {
                        if ($line -and $cfg -ccontains $line) { $why = "'$line' must not be in .config"; break }
                    }
                }
                if (-not $why -and $t.dts) {
                    $dts = Get-Content -Raw (Join-Path $zdir 'zephyr.dts')
                    foreach ($re in @($t.dts)) {
                        if ($dts -notmatch $re) { $why = "'$re' not in zephyr.dts"; break }
                    }
                }
            }
            if ($why) {
                Write-Host "  FAIL: $why" -ForegroundColor Red
                $ecFailed += "$($t.dir): $why"
                continue
            }
            # Berkeley size: flash = text + data, RAM = data + bss.
            $sz = (& $script:sizeTool (Join-Path $zdir 'zephyr.elf') | Select-Object -Last 1).Trim() -split '\s+'
            $flash = [int]$sz[0] + [int]$sz[1]
            $ram = [int]$sz[1] + [int]$sz[2]
            $img = @('zephyr.uf2', 'zephyr.hex') | ForEach-Object { Join-Path $zdir $_ } | Where-Object { Test-Path $_ } | Select-Object -First 1
            $hash = ''
            if ($t.stage) {
                $setDir = Join-Path $ecStage $t.stage
                New-Item -ItemType Directory -Force -Path $setDir | Out-Null
                $dest = Join-Path $setDir ("{0}{1}" -f $t.dir, [IO.Path]::GetExtension($img))
                Copy-Item $img $dest -Force
                $hash = (Get-FileHash $dest -Algorithm SHA256).Hash.ToLower()
            }
            $ecManifest += [pscustomobject]@{ row=$t.dir; set=$(if ($t.stage) { $t.stage } else { '' }); board=$t.board;
                                               overlays=$t.conf; extra=(@($t.extra) -join ' '); flash=$flash; ram=$ram; sha256=$hash }
            Write-Host ("  ok: {0} HAL, flash {1} B, RAM {2} B" -f $t.radiant, $flash, $ram)
        }
        New-Item -ItemType Directory -Force -Path $ecStage | Out-Null
        $csv = Join-Path $ecStage 'manifest.csv'
        # Merge with a manifest from an earlier -Only run on the same sha.
        if (Test-Path $csv) {
            $keep = @(Import-Csv $csv | Where-Object { @($ecRows | ForEach-Object { $_.dir }) -notcontains $_.row })
            $ecManifest = $keep + $ecManifest
        }
        $ecManifest | Sort-Object row | Export-Csv -NoTypeInformation -Encoding UTF8 $csv
        Write-Host "`n=== Equipment Component rows: $($ecRows.Count - $ecFailed.Count) of $($ecRows.Count) passed; images and manifest in $ecStage" -ForegroundColor Cyan
        if ($ecFailed) {
            $ecFailed | ForEach-Object { Write-Host "  FAILED $_" -ForegroundColor Red }
            throw "$($ecFailed.Count) Equipment Component row(s) failed"
        }
    }
} finally {
    Pop-Location
}

if ($Backend -ne 'core') {
    Write-Host "`n=== $Backend backend built; no artifacts collected ===" -ForegroundColor Cyan
    Write-Host "Only -Backend core writes dist\. sdk_ant is the A/B comparison"
    Write-Host "reference, so a bench run of it cannot overwrite a release image."
    return
}

Write-Host "`n=== dist\ ===" -ForegroundColor Cyan
Get-ChildItem $dist | Sort-Object Name |
    Select-Object Name, Length, LastWriteTime | Format-Table -AutoSize

$ship = $built | Where-Object { $_.release } | ForEach-Object { $_.artifact }
if ($ship) {
    Write-Host "Release artifacts: $($ship -join ', ')"
    Write-Host "The rest are test/dev images and are not attached to releases."
}
