# radiant

A clean-room, ANT+-compatible link layer for Zephyr, as a self-contained Zephyr
module. It decides what goes on the air and when; a radio backend decides how. No
Nordic sdk-ant and no proprietary radio stack. RadiANT is an independent
implementation: it is not certified by, licensed by or affiliated with Garmin or
Dynastream.

## Use RadiANT in your firmware

Receive your first packet in three steps.

**1. Add the module to your project.** With west, add this to your manifest and
run `west update`:

```yaml
manifest:
  projects:
    - name: radiant
      url: https://github.com/winedarksea/RadiANT
      revision: master  # pin a tag or commit once you depend on it
      path: modules/lib/radiant
```

The API shown below requires RadiANT v1.3.0 or later.

That entry is all west needs: the repository root carries a `zephyr/module.yml`
that points at the module. Add only this project, and do not `import:` this
repository's own `west.yml`, which pulls in all of sdk-nrf v3.4.3.

Without west, copy `radiant/` anywhere and add it before `find_package(Zephyr)`
in your `CMakeLists.txt`:

```cmake
list(APPEND ZEPHYR_EXTRA_MODULES path/to/radiant)
```

In `prj.conf`:

```
CONFIG_RADIANT=y
CONFIG_RADIANT_ANT_API=y
```

No devicetree overlay is needed. On nRF the radio owns one hardware timer, and
when your board names none RadiANT takes a default: TIMER4 on nRF52 (TIMER3 or
TIMER2 on parts without it), TIMER20 on nRF54L, TIMER2 on the nRF5340 network
core. If your board already enables that
timer for something else, the build stops and asks you to name another. To name
one, add an overlay like this, with any TIMER that has five or more compare
channels, or four on nRF52 (TIMER3 here is an nRF52 example; on nRF54L, TIMER21 would do):

```dts
/ { chosen { radiant,radio-timer = &timer3; }; };
&timer3 { status = "okay"; };
```

**2. Try a sample.** You need a [supported board](#supported-hardware) and a
heart-rate strap, or a second board to act as one. From the top folder of your
west workspace:

```sh
west build -b nrf52840dk/nrf52840 modules/lib/radiant/radiant/samples/hr_receiver
west flash
```

[`samples/hr_receiver`](samples/hr_receiver/) prints each sensor it hears.
[`samples/hr_transmitter`](samples/hr_transmitter/) pretends to be a strap.
[`samples/csc_sensor`](samples/csc_sensor/) is the dual-radio example: a speed and
cadence sensor on ANT+, BLE or both from one snapshot, with its flash and RAM cost
in each form.

**3. Write your application.** Call `radiant_ant_init()`, configure a channel, and
implement `radiant_ant_on_message()`. The [integration guide](docs/integration.md) walks
through it, and the receiver sample is under 100 lines including comments.

**Size it.** `CONFIG_RADIANT_MAX_CHANNELS` (default 32) sets how many channels the
stack holds. A sensor that opens one channel sets it to 1, and RadiANT's
per-channel RAM drops from about 20 KB to a few hundred bytes. Keep 32 in a dongle
or anything else that answers a host's capabilities request.

**Make sure you got a real radio:** set `CONFIG_RADIANT_BACKEND_REQUIRE_LIVE=y`.
The backend is chosen from your SoC, and a configuration that cannot use it falls
back to the null backend, which boots and never transmits or receives. Without the
option the build only warns; with it, the build fails. The usual cause is
`CONFIG_BT=y` without `CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y`, which needs the
Nordic Connect SDK. To see which backend you got, read
`CONFIG_RADIANT_BACKEND_` in `build/zephyr/.config` (with sysbuild,
`build/<your app>/zephyr/.config`).

## Supported hardware

| Hardware | Backend | Status |
|---|---|---|
| nRF52840 | `nrf` | Used on air by the RadiANT dongle on three boards. Samples build for the nRF52840 DK; the transmitter also for the Pro Micro |
| nRF52832 | `nrf` | On-air verified on the nRF52 DK: dongle over UART and the samples. +4 dBm at most |
| nRF52810, nRF52805 | `nrf` | Checked on the nRF52 DK in emulation: an nRF52832 running the smaller part's build. Not run on either chip. One-channel sensors, without the low-power option |
| nRF54L15, nRF54LM20 | `nrf` | nRF54L15 on-air verified, including both samples on the nRF54L15 DK |
| nRF5340 network core | `nrf` | On-air verified, with TIMER1 named by an overlay; the TIMER2 default is build-checked only |
| TI CC13x2 / CC26x2 | `cc26xx` | On-air verified on the CC2652P. Needs the `hal_ti` module. No sample overlay |

For a new design, prefer the nRF54L series. The small nRF52 parts are listed for
boards that already have one.

Builds are verified on Nordic Connect SDK v3.4.3 and on stock Zephyr v4.4.2, where
CI compiles both samples and the speed/cadence sensor. On-air testing has been on the Nordic Connect SDK.

Sharing the radio with Bluetooth or 802.15.4 on nRF needs Nordic's MPSL
(`CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL`), so it is only available on that SDK (for now).

The nRF backend's ramp-up figures come from the datasheet and its timing
calibration is seeded from Zephyr's per-SoC BLE chain delays, not measured with
the wired two-board trigger the HAL contract asks for. Expect timing to be
approximately calibrated rather than exact. The header of
[`src/radiant_radio_nrf.c`](src/radiant_radio_nrf.c) says what is measured and
what is not.

Other boards are likely possible to configure, fairly easily in the case of other nordic or TI boards, harder in the case of other manufacturers.

## What's in the module

| Part | Enable with | Include |
|---|---|---|
| Link layer and radio backend | `CONFIG_RADIANT` | `<radiant/radiant_channel.h>` and others |
| `radiant_ant_*` channel API and runtime | `CONFIG_RADIANT_ANT_API` | `<radiant/radiant_ant.h>` |
| ANT+ device profile pages | `CONFIG_RADIANT_PROFILES` | `<radiant/radiant_profile_hr.h>` and others |
| Sample bus, sinks, profile adapters | `CONFIG_RADIANT_BRIDGE` | `<radiant/radiant_bridge.h>` and others |
| Rule, liveness and Matter-map sinks on the bus | `CONFIG_RADIANT_BRIDGE_RULES`, `_LIVENESS`, `_MATTER_MAP` | `<radiant/radiant_rules.h>`, `<radiant/radiant_liveness.h>`, `<radiant/radiant_matter.h>` |
| Payload authentication and encryption | `CONFIG_RADIANT_SEC` | `<radiant/radiant_sec.h>` |
| BLE advertising, pairing window, HRS/FTMS encoders, SC Control Point core | `CONFIG_RADIANT_BLE` (and `_HRS`, `_FTMS`, `_SC`, `_PAIRING_KEY`) | `<radiant/radiant_ble_adv.h>`, `<radiant/radiant_ble_adv_payload.h>`, `<radiant/radiant_ble_sc.h>` and others |
| Sensor plumbing: HR publisher, battery state, persisted settings | `CONFIG_RADIANT_SENSOR_HR`, `CONFIG_RADIANT_BATTERY`, `CONFIG_RADIANT_SENSOR_SETTINGS` | `<radiant/radiant_sensor_hr.h>`, `<radiant/radiant_battery.h>`, `<radiant/radiant_sensor_settings.h>` |

Code you do not call is dropped at link time, so the profile and bridge switches
cost nothing until you use them. A sink is the exception: the linker keeps it
whether or not you call into its file, so each of the three has its own switch.

- Up to 32 channels, with background scan mode.
- A vendor-neutral radio HAL
  ([`include/radiant/radiant_radio_hal.h`](include/radiant/radiant_radio_hal.h)),
  with a capability query so core policy never tests for a backend by name.
- Optional security: secured channels do **not** interoperate with standard ANT+
  profiles. See [`../docs/radiant-security.md`](../docs/radiant-security.md).

`CONFIG_RADIANT_ANT_API` is the usual choice. Without it you write the runtime
yourself against the low-level API, which the end of the
[integration guide](docs/integration.md) describes.

## Further reading

- [`../docs/backends.md`](../docs/backends.md): the backend and HAL contract
- [`../docs/ant-radio-link.md`](../docs/ant-radio-link.md): the on-air reference
  this module was built against
- [`../docs/device-profiles.md`](../docs/device-profiles.md): every profile's pages
- [`../docs/decisions.md`](../docs/decisions.md): design decisions, including naming,
  the clean-room policy and the security scope
