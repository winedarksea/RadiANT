# RadiANT bike light

An ANT+ bike light on a board: `radiant_light_master` on the light's `0x23`
channel, the `0x24` shared channel once a controller puts it in a network,
and the board's LEDs driven by the pattern clock. It is the fixture for the
Bike Lights bench gates in `docs/device-profiles.md` §3.21: a controller (a
Garmin Edge, the dongle with `CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL`, or
`tools/ant_light_control.py`) connects it, forms a network with it and
changes its mode, and several of these flash in step.

```
west build -b nrf54l15dk/nrf54l15/cpuapp apps/bike_light -- \
    -DRADIANT_BACKEND=nrf -DCONFIG_BIKE_LIGHT_DEVICE_NUMBER=23002 \
    -DCONFIG_BIKE_LIGHT_MANUFACTURER_ID=1
```

Builds for `nrf54l15dk/nrf54l15/cpuapp` and `nrf52840dk/nrf52840`
(`sample.yaml`). The Pro Micro is not a target: it has no LED in its board
file and takes only images that can reboot to its bootloader over USB.

**Settings** (`Kconfig`): device number (one per board), transmission type
(`0x05`; the shared channel uses its upper nibble with `6`), light type
(taillight), manufacturer ID (255; give the boards of the blink gate
different ones), and the mode at power-up: one the light advertises (0
off, 1, 6, 7, 62 or 63, `src/light_glue.h`); any other fails the build.

**LEDs.** `led0` is lit at any level but off. `led1`, if the board has one,
is lit at HIGH only, so Beacon + steady (mode 62) shows its base on `led0`
and its 100 ms pulse on `led1`. Put the logic analyser on these pins.

**Shell** (the console VCOM): `light status` prints the role, index, mode,
secondaries and network count; `light mode <0-63>` sets the mode as a Light
Settings for every light would, to check the LED without a controller (it
counts as a controller message). `light sync` prints the group sync role, domain
and age, the cycle position, whether the scan is open, and any hold under
way; `light sync off|on` acts as a controller's page `0xFA` would. `light brake on|off`
drives the light's own brake source, as an IMU would (`light brake` alone
shows the page 34 and local brake state).

**Brake and auto intensity.** `CONFIG_BIKE_LIGHT_SYNC_BRAKE` (default on for
a taillight) advertises Synchronous Brake Light and takes page 34's Brake
Override: full level until a cancel or `CONFIG_BIKE_LIGHT_BRAKE_TIMEOUT_MS`
(5 s) after the last force. `CONFIG_BIKE_LIGHT_AUTO_INTENSITY` (default off)
advertises Auto Intensity; this board has no sensor, so it only reports
`0xFE`, for a bench check of what a controller sends. The LED thread shows
`radiant_light_master_output()`, the pattern with any override drawn over
it.

**Clock.** A main light ticks its pattern clock on each transmission of the
shared channel (the `0x23` channel while it has none), once per whole
period since the last: an acknowledged message in flight reports no
`EVENT_TX`, and is counted all the same. It ticks before it loads the next
frame, which goes out a period later, so a phase marker carries the count
it goes out at (`src/light_glue.h`, tested in `tests/clock`). A secondary hears
only the shared frames addressed to it or to every light, so it ticks on a
timer at the channel period, re-locked to each frame it hears
(`src/light_clock.h`, tested in `tests/clock`). It counts a frame's message
first (or finds the timer already did), then passes the frame on, so the
network clock in page `0xF8` (the main's count of the message carrying it)
sets its phase, whatever mode it runs: lights in the same mode flash
together, lights in other modes on shared edges. `tests/clock/src/net.c`
checks this in model time: one main and three secondaries of different
makers, +-50 ppm crystals, the timer firing before the frame and after it,
modes set one light at a time, 0-90 % loss, every light within 1 ms of the
main's network position; and a secondary under a RearVue 820 main's measured
timing counting each message exactly once. The LED thread
samples `radiant_light_master_level()` every 500 us, so an edge is late by
up to 0.5 ms plus the event thread's latency.

**Group sync across riders** (`CONFIG_RADIANT_LIGHT_GROUP_SYNC=y` in
`prj.conf`, `docs/device-profiles.md` §3.21). The light sends page `0xF9`
every 8th message of its `0x23` rotation, its position stamped for the
frame's transmission (`light_group_tx_us()`, 150 us after the event). A
second channel, `SCAN_CH`, is a receive-only background scan for device
type `0x23` with RX timestamps, opened for 1.1 s every 20 s (every 5 s in the
first minute) at the lowest search priority. `light_group_step()` runs every
100 ms: it opens and closes the scan, and passes the sync module's
corrections to the light master, which applies them at the next tick. The
app reads every time from `radiant_radio_now()`, so an RX timestamp and a
tick share one clock. `tests/clock/src/group.c` runs whole riders in model
time (own crystals, own clocks, event jitter, loss) through this same glue.
It checks that the lights come into step and that no light's flash or dark
run ever breaks its mode's.
