# Speed/cadence sensor (ANT+, BLE or both)

A bike speed and cadence sensor built from the RadiANT module alone. One
snapshot (`radiant_sensor_csc`) feeds the ANT+ Bike Speed and Cadence master
(`radiant_profile_bsc_tx`, device type 0x79) and the Bluetooth Cycling Speed
and Cadence Service (`radiant_ble_cscs`). It is the module's dual-radio
example: copy it, swap the input for your sensor, and size it with the table
below.

This is a demonstration, not a certified product. The manufacturer id (255)
and the BLE name are development placeholders.

## Wiring

The wheel input is any GPIO with a pull-up that a reed switch pulls to ground:
the `sw0` devicetree alias. The crank input (0x79 and 0x7A) is `sw1`. On the
nRF52840 DK and the nRF54L15 DK those are the first two buttons, so pressing them
stands in for the magnets. On your board, point the aliases at your pins in an
overlay, as `boards/` shows. The sample ignores edges closer than 20 ms, which
rejects reed bounce and no real revolution.

No magnet handy: `-DCONFIG_CSC_SENSOR_SIM_KMH=25` generates wheel revolutions at
25 km/h (on a 2096 mm wheel, `CONFIG_CSC_SENSOR_WHEEL_MM`) and crank revolutions
at 90 rpm (`CONFIG_CSC_SENSOR_SIM_RPM`).

## Build

Three presets. The Nordic Connect SDK builds with sysbuild, so the fragment is
**image-scoped**: the prefix is this directory's name, `csc_sensor_`. A wrong
prefix (or a plain `EXTRA_CONF_FILE`) is ignored without a warning and you get
the default build, so check `.config` afterwards.

```sh
# ANT+ only
west build -b nrf54l15dk/nrf54l15/cpuapp path/to/radiant/samples/csc_sensor -- \
    -Dcsc_sensor_EXTRA_CONF_FILE=ant.conf
# BLE only
west build -b nrf54l15dk/nrf54l15/cpuapp path/to/radiant/samples/csc_sensor -- \
    -Dcsc_sensor_EXTRA_CONF_FILE=ble.conf
# Both radios
west build -b nrf54l15dk/nrf54l15/cpuapp path/to/radiant/samples/csc_sensor -- \
    -Dcsc_sensor_EXTRA_CONF_FILE=dual.conf
```

For the nRF52840 DK, use `-b nrf52840dk/nrf52840`. Then check:

```sh
grep -E "CONFIG_RADIANT_BACKEND_|CONFIG_CSC_SENSOR_|CONFIG_RADIANT_MAX_CHANNELS" \
    build/csc_sensor/zephyr/.config
```

**The dual build needs the Nordic Connect SDK (v3.4.0 is what this is tested
on).** Both radios share one RADIO peripheral through Nordic's MPSL, which
stock Zephyr does not have. `dual.conf` turns on `CONFIG_CSC_SENSOR_BLE` beside
`CONFIG_CSC_SENSOR_ANT`, and that pair selects the MPSL gate
(`CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL`) and the SoftDevice Controller. Turning
on `CONFIG_BT` any other way leaves the gate off, the nRF radio unselectable and
the null radio in its place. `ant.conf` and `dual.conf` set
`CONFIG_RADIANT_BACKEND_REQUIRE_LIVE`, so such a build fails at configure time
instead of producing a sensor that never transmits.

## Sizing

`CONFIG_CSC_SENSOR_ANT` sets `CONFIG_RADIANT_MAX_CHANNELS` to 1, because this
sensor opens one channel. Every per-channel array in the stack shrinks with it,
and at 16 channels or fewer the event queue drops from 64 to 32 slots. The
default of 32 is for a dongle, whose host expects a stick's channel count.

Measured on `nrf54l15dk/nrf54l15/cpuapp` with NCS v3.4.0 (2026-12-12). Flash
is text + data and RAM is data + bss, as `arm-zephyr-eabi-size` reports them for
the application image (`build/csc_sensor/zephyr/zephyr.elf`). RAM includes every
thread stack, the BLE host's buffers and the controller's memory pool.

| Preset | Flash (B) | RAM (B) |
|---|---:|---:|
| `ble.conf`, BLE only | 146 964 | 30 660 |
| `ant.conf`, ANT+ only | 85 472 | 16 460 |
| `dual.conf`, ANT+ and BLE | 204 756 | 47 064 |
| Cost of adding ANT+ to a BLE sensor (dual minus BLE only) | +57 792 | +16 404 |
| `ant.conf` at `CONFIG_RADIANT_MAX_CHANNELS=32` | 88 372 | 35 604 |

The cost of adding ANT+ covers the ANT+ stack, the nRF radio backend and the
MPSL timeslot gate that lets ANT+ share the radio with the SoftDevice
Controller. At one channel
the ANT+ only image needs 19 144 B less RAM than at 32.

On `nrf52840dk/nrf52840` the same presets measure 77 372 / 16 839 (ANT+ only),
139 780 / 26 445 (BLE only) and 195 196 / 42 810 (dual).

`size_budget.toml` holds these L15 numbers plus about 3 %. The release workflow
builds the three presets and fails if one grows past its budget. A size change
should either shrink back or raise the budget on purpose.

## Current (estimates, not measurements)

There is no current meter on this bench. With
`../hr_transmitter/power_diag_quiet.conf` added, `scripts/jlink_peek.ps1` reads
the stack's on-time counters over SWD, and `tools/ant_power_est.py` multiplies
them by the datasheet currents. On the nRF54L15 DK at 25 km/h (2026-12-12):

| Preset | Estimate | Of which radio | What dominates |
|---|---:|---:|---|
| `ant.conf` | ~800 µA | ~12 µA | HFXO held (~240 µA) and constant-latency mode held (~550 µA) |
| `dual.conf` | ~260 µA + BLE | ~11 µA | HFXO held (~240 µA); MPSL leaves constant latency off |

The dual figure leaves out the SoftDevice Controller's BLE advertising and
connection events, which the counters do not see. The sample keeps the HFXO
running between transmits, so neither number is what a battery sensor should
draw. `radiant/samples/hr_transmitter`'s `lowpower.conf` shows how to release
the HFXO between transmits; this sample has no such option yet.

## What you still have to do

The sample shows the firmware side. Certification, qualification, regulatory
testing and your own identity values are yours: see
[section 7 of the compatibility matrix](../../../docs/compatibility-matrix.md#7-what-remains-the-manufacturers-job).
The rows a speed/cadence product runs are in its
[section 4.4](../../../docs/compatibility-matrix.md#44-speedcadence-radiantsamplescsc_sensor-dual-preset).

Set Cumulative Value (BLE) changes the BLE lifetime wheel count only. The ANT+
revolution count keeps counting from where it was, so an ANT+ receiver never
sees a jump. This sample does not persist the lifetime count across a reset;
`CONFIG_RADIANT_SENSOR_SETTINGS` does (see `radiant_ble_cscs.h`).
