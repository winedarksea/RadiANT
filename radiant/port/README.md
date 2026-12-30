# RadiANT without an operating system

RadiANT is a Zephyr module, but its core does not need Zephyr. The scheduler,
channels, frames, bursts, acknowledgements, search and profiles use only
`CONFIG_` values and a handful of kernel calls in one file. This folder builds
that core in a plain main loop, for chips whose vendor offers no Zephyr port.

| Folder | What it is |
|---|---|
| [`baremetal/`](baremetal/) | What any bare-metal build needs: header shims for the few Zephyr calls the core makes, the configuration defaults Kconfig would give, the port hooks, and a CMake file that adds the core and the chosen profiles to an image |
| [`phy62xx/`](phy62xx/) | The first port: the PHY6222/PHY6252 BLE chip (Ai-Thinker PB-03F module), with a complete bike light image, and two trainer images that have run on one bench. [Its README](phy62xx/README.md) covers building, loading and what was tested |
| [`ch572/`](ch572/) | WCH's CH572, a RISC-V chip with 12 KB of SRAM: a heart-rate sensor, a smart trainer and a bike light, a USB console, and flashing with no button. [Its README](ch572/README.md) |
| [`light/`](light/) | The bike light itself, for every chip here. A chip's own `light/` folder supplies the board (`light_board.h`) |
| [`hr/`](hr/) | A heart-rate sensor with simulated beats, the same way |
| [`trainer/`](trainer/) | A smart trainer (FE-C) with a simulated brake and rider, from [`apps/smart_trainer`](../../apps/smart_trainer/)'s own files |
| [`ble/`](ble/) | A small BLE peripheral for a chip whose radio RadiANT also uses: one connection, an attribute server, the Fitness Machine Service. Pairing and encryption for clients that want them (`BLE_SECURITY`); not a qualified stack. A chip supplies `ble_link.h` and `ble_chip.h` |
| [`app/`](app/) | What the sensor and the trainer need of a board (`app_board.h`), and their console |

## How the core runs

There is one context besides interrupts: the main loop. Each time round it calls
`radiant_ant_poll()`, which does what the Zephyr build's event thread does: it
delivers the radio's events, calls `radiant_ant_on_message()` for every message,
and plans the next radio operations. The radio backend's interrupts ring a
doorbell (a `k_sem` in the shim). `radiant_ant_poll()` returns the time of the
next pass it needs, or 0 when the doorbell rang during the pass.

```c
int main(void)
{
	board_init();               /* clocks, timer, UART: the port's own */
	radiant_ant_init();
	/* ... assign, set and open channels with the radiant_ant_* calls ... */
	for (;;) {
		watchdog_feed();
		(void)radiant_ant_poll();
		/* the product's own work: LEDs, buttons, console */
	}
}
```

A loop that sleeps can sleep until the returned time or the next interrupt.
The PHY62xx light does not sleep yet.

Because `radiant_ant_on_message()` runs inside `radiant_ant_poll()`, your code
never runs in the radio's interrupt, and needs no locks around the callback. The
stack's radio handling can interrupt your code at any point. Calling `radiant_ant_*` functions from inside `radiant_ant_on_message()`
is allowed, as in the Zephyr build.

**Speed matters.** An acknowledged message must be answered 1.56 ms after it
arrives. The stack handles the frame and programs the answer inside the radio's
interrupt, as on Zephyr, and must be done well inside that time.
On the PHY6222's Cortex-M0 this takes about 1.2 ms at 16 MHz, which failed
every acknowledgement, and about 0.6 ms at 48 MHz, which passed. The CH572 has
100 MHz but runs from slow flash, and takes about 0.9 ms. Never keep interrupts off
for long. Messages and time-outs wait for the main loop, so keep the application's
own work in it short too, and print through a buffer.

## What a port supplies

1. **A radio backend**: the functions in
   [`radiant_radio_hal.h`](../include/radiant/radiant_radio_hal.h). Read that
   header's contract. Each operation ends with exactly one terminal event;
   `radiant_radio_abort()` delivers ABORTED before it returns; callbacks run in
   interrupt context; `radiant_radio_now()` is a 64-bit microsecond clock that
   never goes backwards. Two lessons from the PHY62xx:
   - advertise a worst-case `min_arm_lead_us` for planning, but refuse an arm
     (ETIME) only when its trigger can no longer be met. The core plans from a
     `now` read earlier in its pass, so checking the advertised figure refuses
     every arm placed at the earliest instant;
   - a backend with one hardware address filter and no wildcard (`max_filters
     = 1`, `filter_wildcard_dev = false`) still runs every channel type. Only a
     search for any device number is lost.
2. **The port hooks** in
   [`baremetal/include/radiant/radiant_port.h`](baremetal/include/radiant/radiant_port.h):
   `radiant_port_uptime_ms()` is required. A Cortex-M part defines
   `RADIANT_PORT_CORTEX_M` and gets the interrupt lock inline (PRIMASK); any
   other CPU supplies `radiant_port_irq_lock()`, `radiant_port_irq_unlock()` and
   `radiant_port_in_isr()`. Logging, the device ID, a busy wait and the fatal
   handler have weak defaults to override.
3. **A configuration header**, forced into every file with `-include`. It sets
   what the product changes and then includes
   [`radiant_baremetal_config.h`](baremetal/include/radiant/radiant_baremetal_config.h)
   for the rest. Set `CONFIG_RADIANT_MAX_CHANNELS` to what the product opens: the
   default, 32, is a dongle's. The core's counters are off here; an image that
   prints them sets `RADIANT_COUNTERS` to 1. An example:
   [`light/light_radiant_config.h`](light/light_radiant_config.h).
4. **Start-up, clocks and a link** for the chip, as for any bare-metal image.

## Building

[`baremetal/radiant_baremetal.cmake`](baremetal/radiant_baremetal.cmake) adds
the core, the API layer and the chosen profiles to a CMake target:

```cmake
include(<radiant>/port/baremetal/radiant_baremetal.cmake)
add_executable(my_image main.c my_radio_backend.c my_board.c)
radiant_baremetal_add(my_image PROFILES light
	CONFIG_HEADER ${CMAKE_CURRENT_LIST_DIR}/radiant_config.h)
```

Profiles so far: `light`, `hr` and `fec`. Others follow the same pattern: list the profile's
`src/profiles/` files in the CMake file.

## Size

The PHY62xx light, with two channels, the light profile, a console and the
backend, takes 54,016 B, code and data together, with link-time optimisation
(`-Os -flto`). Without the console it has room for group sync across riders: four
channels and 56,964 B, or 51,328 B with that turned off
([GCC 14.3, 2026-12-30](phy62xx/README.md)).

## A light's battery level

The light reports a level on page 1 (1 new to 5 critical, 6 charging), or 7,
unknown. It asks its board, `lb_battery()` in the chip's `light/light_chip.c`,
at start and then every minute. The development boards have no sense circuit, so
both return unknown. To add one, replace that function. It runs in the main loop,
so it must not wait: start a conversion on one call and read it on the next if it
takes long.

- **A voltage divider and an ADC.** Read the cell's voltage in mV, undo the
  divider, and let [`light_batt.h`](../../apps/bike_light/src/light_batt.h) pick
  the level. Its steps are an estimate for one 3.7 V lithium cell:

  ```c
  #include "light_batt.h"

  uint8_t lb_battery(void)
  {
          static uint8_t shown; /* 0: none yet */

          shown = light_batt_level(board_cell_mv(), shown); /* your ADC */
          return shown;
  }
  ```

  A divider draws current all the time, also in off mode. Switch it, or size it
  for that.

- **A fuel gauge on I2C.** Read its state of charge and map the percentage to a
  level with your own steps, for example 80 and up new, 60 good, 40 OK, 20 low,
  below that critical. A gauge that knows the charger can report 6. When the read
  fails, return `RADIANT_PROFILE_LIGHT_BATTERY_INVALID`.

`apps/bike_light` on Zephyr reads its board's `/vbatt` divider
(`CONFIG_BIKE_LIGHT_BATTERY`) and reports unknown without one.

## What the shims cover, and what they do not

`baremetal/include/zephyr/` holds the Zephyr headers the core includes,
reduced to what it uses. `k_mutex` and `k_sem` only count, because nothing
ever waits: the main loop is the only thread. `k_sem_take()` with a timeout
other than `K_NO_WAIT` returns at once. The settings a USB host writes and reads
back (advanced burst, selective data update masks, encryption info) are not in a
bare-metal build, so a burst block is always 8 bytes. The Zephyr-only features
stay off in a bare-metal build: the security layer, the Bluetooth bridge, Matter,
and the event thread itself.
