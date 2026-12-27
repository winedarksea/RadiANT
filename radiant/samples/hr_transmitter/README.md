# Heart-rate transmitter

Broadcasts a simulated 120 bpm heart rate as device 12345. Any ANT+ compatible
receiver will see it as a heart-rate strap, including a second board running
[`hr_receiver`](../hr_receiver/).

This is a demonstration: the heart rate is made up. It is not a certified ANT+
product.

## Build and flash

From your west workspace:

```sh
west build -b nrf52840dk/nrf52840 path/to/radiant/samples/hr_transmitter
west flash
```

For the nRF54L15 DK, use `-b nrf54l15dk/nrf54l15/cpuapp`.

For a Pro Micro nRF52840, use `-b promicro_nrf52840/nrf52840/uf2`, then double-tap
reset and copy `zephyr.uf2` from the build directory onto the drive that appears.
That board has no console in this sample.

See the [receiver's README](../hr_receiver/README.md) for other boards and for
checking the build picked a real radio.

For the TI LAUNCHXL-CC26X2R1, add the hal_ti module, which the Nordic Connect
SDK's manifest leaves out (this repository's `scripts/fetch_hal_ti.ps1` fetches
it):

```sh
west build -b cc26x2r1_launchxl path/to/radiant/samples/hr_transmitter -- \
    -DEXTRA_ZEPHYR_MODULES=/path/to/modules/hal/ti
```

## Low power

The default build keeps the board's console and log on, which is right for a
first run and wrong for a battery. `lowpower.conf` turns off the log, the
console and the UART driver:

```sh
west build -b nrf54l15dk/nrf54l15/cpuapp path/to/radiant/samples/hr_transmitter \
    -- -DEXTRA_CONF_FILE=lowpower.conf
```

With no UART driver linked, no UART is ever switched on, so no board overlay is
needed. An enabled UART can keep the fast clock running, which can cost
more than the radio itself at 4 messages a second. `printk()` still compiles and
goes nowhere.

`lowpower.conf` also releases the HFXO between transmits where the board can
(`CONFIG_RADIANT_NRF_LOW_POWER`, through an `imply`). The application-level
battery presets, for `apps/power_meter` and `apps/hrm_ble`, add idle sleep and
off-body standby on top of this. They are described, with the measurement
recipe and the bench gates, in
[`docs/battery-builds.md`](../../../docs/battery-builds.md).

**One way or both ways.** By default the sample is a bidirectional master: after
every message it listens briefly in case the receiver answers. `one_way.conf`
makes it transmit only (`CONFIG_HR_TX_ONE_WAY`), which drops that listen:

```sh
west build ... -- -DEXTRA_CONF_FILE="lowpower.conf;one_way.conf"
```

Receivers decode it the same way, but nothing they send can arrive: no page
requests, no acknowledged messages. The ANT+ heart-rate profile asks a strap to
be a bidirectional master, so the default stays that way.

**Regulator.** Whether the chip runs its DC/DC converter or its LDO is set in
devicetree, and DC/DC needs an inductor on the board. The nRF52840 DK and the
nRF54L15 DK already turn it on. The Pro Micro board leaves the nRF52840 on LDO;
`dcdc_promicro.overlay` here switches the main stage (REG1) to DC/DC:

```sh
west build -b promicro_nrf52840/nrf52840/uf2 path/to/radiant/samples/hr_transmitter \
    -- -DEXTRA_CONF_FILE=lowpower.conf -DEXTRA_DTC_OVERLAY_FILE=dcdc_promicro.overlay
```

Use it only on a board you know has the 10 µH + 15 nH inductors on DCC/DEC4;
without them the chip does not run (double-tap reset still reaches the UF2
bootloader). It leaves the high-voltage stage (REG0) alone on purpose: some
clones fit an undersized inductor there, and its DC/DC drew more, not less.

**Receivers.** A battery receiver should not search forever.
[`hr_receiver`](../hr_receiver/) searches without a limit
(`radiant_ant_channel_search_timeout_set(ch, 0xFF)`), which keeps the radio listening
until a sensor appears. Set a finite timeout instead, in 2.5 s steps, and open
the channel again later if nothing was found.

A receiver also need not hear every message. The heart-rate profile lets it open
its channel at a half or a quarter of the strap's rate
(`RADIANT_PROFILE_HR_PERIOD_HALF`, `RADIANT_PROFILE_HR_PERIOD_QUARTER`), so it
listens to every 2nd or 4th message while the strap changes nothing. Use it when
one value every half second or second is enough. The price:

- New values, page requests and anything the receiver sends wait longer.
- A strap that leaves is noticed later. RadiANT searches again after 8 missed
  messages of the receiver's own rate: about 2 s at full rate, 4 s at a half and
  8 s at a quarter. A strap that comes back can go unheard for that long.
- Finding the strap in the first place takes the same time, because RadiANT's
  search does not use the channel's period. Other receivers may take longer.

Beat counts and beat times still come out right, because each message carries
running totals. This is tested on the host, with both clocks at their limit and
with runs of lost messages, but not yet on the air, and the current saved has not
been measured.

## Estimating power without a meter

Two fragments turn on RadiANT's software power proxy (`CONFIG_RADIANT_POWER_DIAG`):
how long the HFXO request was held, radio transmit and receive on-time, CPU
load and idle entries.

```sh
# A "power dt_ms=... hfxo_pm=... tx_us=..." log line every 10 s:
west build -b nrf54l15dk/nrf54l15/cpuapp path/to/radiant/samples/hr_transmitter -- -DEXTRA_CONF_FILE=power_diag.conf
# No console at all; read the radiant_power_diag struct over SWD instead:
west build -b nrf54l15dk/nrf54l15/cpuapp path/to/radiant/samples/hr_transmitter -- -DEXTRA_CONF_FILE=power_diag_quiet.conf
```

To combine one with another fragment, separate them with a semicolon:
`-DEXTRA_CONF_FILE="other.conf;power_diag_quiet.conf"`. The struct layout
and how to read it without a torn read are in
`radiant/include/radiant/radiant_power_diag.h`. These numbers are proxies.
Multiply them by datasheet currents to get an estimate, not a measurement.
