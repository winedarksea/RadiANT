# RadiANT bike light

An ANT+ bike light on a board: `radiant_light_master` on the light's `0x23`
channel, the `0x24` shared channel once a controller puts it in a network,
and the board's LEDs driven by the pattern clock. With `light.conf` it is a
starter light for a bike: a button, a real off, no console ([below](#the-starter-light)).
**To make and sell a light with it, start with the [maker guide](../../docs/radiant-light-maker-guide.md).**
The default build is the fixture for the Bike Lights bench gates in `docs/device-profiles.md` §3.21: a controller (a
Garmin Edge, the dongle with `CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL`, or
`tools/ant_light_control.py`) connects it, forms a network with it and
changes its mode, and several of these flash in step.

```
west build -b nrf54l15dk/nrf54l15/cpuapp apps/bike_light -- \
    -DRADIANT_BACKEND=nrf
```

Builds for `nrf54l15dk/nrf54l15/cpuapp`, `nrf52840dk/nrf52840` (also
dimmable, `_pwm`), `nrf52dk/nrf52832`, the Adafruit Feather nRF52840
(`adafruit_feather_nrf52840/nrf52840/uf2`) and the Seeed XIAO nRF54LM20A
(`xiao_nrf54lm20a/nrf54lm20a/cpuapp`, with `-DBOARD_ROOT=<repo>`; its console
is the SAMD11's serial port at 115200) (`sample.yaml`). The Pro Micro is not
a target: it has no LED in its board file and takes only images that can
reboot to its bootloader over USB.

**Settings** (`Kconfig`): [device number](#the-device-number), transmission type
(`0x05`; the shared channel uses its upper nibble with `6`), light type
(taillight), manufacturer ID (255; give the boards of the blink gate
different ones), and the mode at power-up: one the light advertises (0
off, 1, 6, 7, 62 or 63, 2–5 when it dims, and 61 when it is offered,
`src/light_glue.h`); any other fails the build.

## The device number

A bike computer knows a light by its 16-bit ANT+ device number. The light makes
it from the chip's own ID (`src/light_devnum.h`), so one build serves every
light, and a light keeps its number through updates, resets and a full erase.
The fixture's console prints it at start and in `light status`.

- **Two lights can get the same number.** There are 55,442 to go round: numbers
  that nRF receivers lose frames of are left out. The chance is 1 in 49,000 for
  two lights, 2.5 % that some two of 50 share one, 10 % of 100 and half of about
  260. It matters only when both are in range: a bike computer takes them for
  one light.
- **To choose it yourself**, set `CONFIG_BIKE_LIGHT_DEVICE_NUMBER` (1 to 65535).
  Then each light needs its own build.
- **A light built before 2026-12-26 without that setting was #23001.** With a
  newer build it has another number and must be paired again, or set 23001. One
  built with the setting keeps its number as long as you keep setting it.
- Nothing is stored. The number is not the random one, drawn at the first start,
  that [the registry's rule](../../docs/profile-registry.md#device-numbers-the-provisioning-rule)
  asks for, but lights are its exception: a new owner cannot get another one.

**RAM.** `CONFIG_RADIANT_MAX_CHANNELS` is 4 here: the light's own channel, the
shared one, the group sync beacon and its scan. The stack's default of 32 is for a dongle and
takes about 16 KB more RAM (added up from the stack's object files, not measured on
an image). At 16 channels or fewer the event queue also drops from 64 to 32 slots.

## The starter light

```
west build -b nrf52dk/nrf52832 apps/bike_light -- -DRADIANT_BACKEND=nrf \
    "-Dbike_light_EXTRA_CONF_FILE=light.conf;module.conf"
```

`light.conf` turns on `CONFIG_BIKE_LIGHT_PRODUCT` and takes out the shell,
console and logs. Built for the Feather, the nRF52 DK and the nRF54L15 DK
(`bike_light.light`).

- **Button** (`sw0`, `src/light_button.h`). A press is the next mode:
  `CONFIG_BIKE_LIGHT_BUTTON_MODES`, by default steady 100, 60 and 20 %, Beacon +
  steady, Beacon, fast flash (`1,3,5,62,63,7`), without dimming steady, slow
  flash, Beacon, fast flash (`1,6,63,7`). It changes only the
  light it is on and holds until a controller asks for something else; the rule
  and its one limit are in `docs/device-profiles.md` §3.21. On a light a
  controller switched off, a press brings back the last lit mode.
- **Off.** Holding it 2 s: dark at once, a main light disconnects its
  secondaries, the radio closes, and once the button is up the chip goes into
  System OFF. The next press wakes it, also one made while it is still
  closing. Plugging in USB wakes the nRF52840 too; if that alone started it,
  the light goes off again before the LED or the radio starts
  (`src/light_wake.h`), and the battery charges on. Mode 0 from a controller is
  not this: the radio stays on.
- **Last mode** (`src/light_last.h`). The light starts in the last mode it was
  lit in, written to flash 5 s after a change and at off. On the nRF52 a flash
  erase, once in some hundred writes, may stop the radio for about 85 ms.
- **Watchdog** (`CONFIG_APP_RESTART`). A crash or a hang of the LED thread, the
  button thread, the work queue or the radio restarts the light, a hang after
  about 20 to 40 s. After three crashes in a row it waits 1 s before each start
  (`CONFIG_APP_RESTART_WAIT_MAX_S`), not up to 60 s as the other apps.
- **Battery.** Page 1's level from the board's `/vbatt` divider: the Feather
  only. Without one the level is unknown. The voltage steps are an estimate
  (`src/light_batt.h`).
- **Low power** (`CONFIG_RADIANT_NRF_LOW_POWER`) where the board has the 32 kHz
  crystal; not on the nRF52832, whose RTC counter is too short for it.

`module.conf` is for a certified BLE module: BLE's modulation, no coded PHY,
2457 MHz, power level 3 (0 dBm) unless `CONFIG_BIKE_LIGHT_TX_POWER_LEVEL` says
otherwise, 4 (+4 dBm) at most. The build fails if a setting breaks this.

`light_bench.conf`, added last, puts the console back for the bench:
`light press [ms]` is the button (2100 or more: off), `light crash <how>`
crashes or hangs the light (`led`, `main`, `workq`, `radio`, `irq`, `panic`,
...), and `light status` shows the reset cause, the duty and the mode it wakes
up in.

**The Feather** has no debugger. `light.conf` has no `light uf2`, so go back
with a double tap on RESET; with the light off it takes three taps, because
the first one only wakes it. The bootloader reads the same button (P1.02) as
"stay in the bootloader", so the light tells it to skip that once before it
goes off (`light_off()` in `src/main.c`). Holding the button through a tap on
RESET still enters the bootloader.

## The fixture

**LEDs.** In the default build, `led0` is lit at any level but off. `led1`,
if the board has one, is lit at HIGH only, so Beacon + steady (mode 62)
shows its base on `led0` and its 100 ms pulse on `led1`. Put the logic
analyser on these pins.

With `CONFIG_BIKE_LIGHT_PWM` the light dims: the board's `pwm-led0` alone
shows it, at a 1 kHz duty cycle set by `src/light_duty.h`. Off is dark. A
brake (page 34's or `light brake on`) is full bright whatever the intensity.
In the steady modes 1–5 the duty is 255 × intensity %. Anything else is
255 × intensity % × the level's weight (LOW 15 %, MED ⅔, HIGH 1). Both are
linear and never round a lit level to dark. Intensity is the
mode's (steady 80/60/40/20 % for modes 2–5, which the light then
advertises) or a controller's Light Settings adjustment; the auto and
invalid sentinels count as 100 %. Page 2 reports the light intensity
capable. `led0` and `led1` are left alone, since `pwm-led0` is one of their
pins on the nRF52840 DK, the nRF54L15 DK and the XIAO. The XIAO turns this
on in its board `.conf` (its red LED); on the DKs it is off by default
because the blink-sync gates time the GPIO edges, and under PWM a LOW or
MED segment is a chop, not one edge. `light_duty.h` needs only radiant's
headers, so a light on another part reuses the rule and writes its own PWM
(never with interrupts masked).

**Shell** (the console VCOM): `light status` prints the role, index, mode,
secondaries and network count; `light mode <0-63>` sets the mode as a Light
Settings for every light would, to check the LED without a controller (it
counts as a controller message). `light sync` prints the group sync role, domain
and age, the cycle position, whether the scan is open, and any hold under
way; `light sync off|on` acts as a controller's page `0xFA` would. `light brake on|off`
drives the light's own brake source, as an IMU would (`light brake` alone
shows the page 34 and local brake state).

**Steady only.** `CONFIG_BIKE_LIGHT_STEADY_ONLY` (default off) is for a market
that forbids a flashing bicycle light (the [maker guide](../../docs/radiant-light-maker-guide.md#europe)).
The light does not advertise modes 6, 7, 62 or 63. A command for one is not
obeyed, a mode kept in flash is not restored, the button's default list is
`1,3,5` (`1` without dimming), and a connect that asks for flashing keeps the
current mode. A main light still passes commands on to its secondaries.

**Brake and auto intensity.** `CONFIG_BIKE_LIGHT_SYNC_BRAKE` (default on for
a taillight) advertises Synchronous Brake Light and takes page 34's Brake
Override: full level until a cancel or `CONFIG_BIKE_LIGHT_BRAKE_TIMEOUT_MS`
(5 s) after the last force. In mode 0 the light is truly off and no brake
lights it. `CONFIG_BIKE_LIGHT_BRAKE_ONLY_MODE` (default off) adds mode 61,
dark except when braking; `light mode 61` picks it, as a controller would.
`CONFIG_BIKE_LIGHT_AUTO_INTENSITY` (default off)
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

**A secondary's own slot.** A secondary keeps sending on its `0x23`
channel, on its own crystal, while its main's shared slot runs on the
main's, at the same period, so the two slots slide through each other.
Met, the radio serves one of them: both lose frames for minutes and the
secondary can lose its main (a PB-03F under a Varia, 2026-12-17). Once a
second, on a `0x23` transmission, the light measures the gap between its
last `0x23` frame and the last shared frame it heard; within a sixth of a
period (about 21 ms) a work item closes the `0x23` channel and reopens it
elsewhere, with an open offset, and loads a page for its first frame. `light
counts` shows the moves.

It keeps about 10 ms clear of the main's own `0x23` slot as well. A controller hears
both lights with one radio, and with the two slots on each other it could lose the
main, which then ends the network two minutes later. That is
likely, not shown: no failed bench run has been traced to it. The secondary cannot hear that
slot. It takes it to be half a period from the shared one, where a RadiANT
main puts it. Under another maker's main that may be wrong: the light then
avoids a place for nothing, and can still land on the main's real slot.

Each light index from 2 to 9 has its own place between the main's two slots, about
5 ms from the next, so lights that move at the same time do not land on each
other. That is more than the 3 ms or so within which
a searching Garmin stick was disturbed on the bench (an estimate, 2026-12-29);
wider would put the last lights on the guards, where drift moves them all the time. A
move costs one silent period. At 40 ppm it comes at most about every 6.5
minutes for lights 2 and 3, 4.3 minutes for 4 to 7, and 2.2 minutes for 8 and 9. The
places are distinct for indices 2 to 9 only: another maker's main may give out higher
ones, and index 10 then shares index 2's place. Two
secondaries can still drift through each other, or one can move onto another that
stayed, which neither can tell: a
controller then hears those two lights' own channels badly for a while, and the
network goes on. `src/light_slot.h` holds the rule; `tests/clock` covers it from
every starting phase and over two hours of drift.

A light can join with its `0x23` slot already on the main's shared slot. It then does
not hear the main at all, because its radio sends and listens for a reply at that
moment, so it cannot measure the gap either. In a simulation that is so for 3.5 % of
the phases with a CH572's radio timing; on the bench a CH572 light once took 18 s to
get in step (2026-12-29). A light that hears no shared frame for 1.5 s after joining
therefore moves its slot as if the shared slot were on it. If it still hears nothing it
moves again every 8 s: four moves at most before its 30 s search ends.
A controller that follows the light's own channel has to find it again after each.
`tests/join` runs the ports' whole light, without and with group sync, against a main at every
phase, on a simulated radio. [On the bench](../../docs/evidence/bench/2026-12-29-lights.md#joining) (three lights), without the
fix 2 of 50 network starts formed no network in 90 s and 1 of 144 joins was 8 s or more late;
with it, 0 of 180 joins in 60 starts. That is too few to show a difference: the evidence for the
fix is the simulation.

Lights that are not connected yet keep whatever phase they were switched on with, as
all ANT masters do, so now and then two overlap and a controller takes 15-30 s
to find one of them.

**Commands for every light.** A main light sends them on twice, unacknowledged
(the profile's 5.4). A secondary whose page 1 then still shows a sequence number
from before the command gets it again, up to four times ([device-profiles.md](../../docs/device-profiles.md)
section 3.21).

**Group sync across riders** (`docs/device-profiles.md` §3.21) is on by default, on
every board (`CONFIG_RADIANT_LIGHT_GROUP_SYNC=y` in `prj.conf`), and on the CH572 and
PB-03F lights where it fits. On the bench three lights on one desk
[flashed within 7.3 ms](../../docs/evidence/bench/2026-12-29-rider-sync.md) of each other; range and more than three
riders are not tested. It costs two more radio channels, one for a beacon about every
0.6 s and one for a receiver that is on 1.1 s in every 20 s; what that takes from a
battery has not been measured. **To turn it off**, build with
`-DCONFIG_RADIANT_LIGHT_GROUP_SYNC=n`: two channels, no beacon and no scan. A main
light without it keeps its whole network out of step with other riders. So a
steady-only light has it too, though nothing shows on it: as a main light it passes
the group's timing on. For one that is always used alone, turn it off. Channel `BEACON_CH`
sends the sync beacon on a channel ID that every light shares (device type
`0x68`), 0.4-0.7 s after the last one and at a random place clear of the light's
own slots. `src/light_beacon.h` decides when, and what the page says. The channel
is opened for each beacon and closed after it: radiant books a master's first
frame as the channel opens, with the page written last, so
`src/light_beacon_radio.h` opens it once to write the page and once more to send
it. Channel `SCAN_CH` is a receive-only background scan for the same ID with RX
timestamps, opened for 1.1 s every 20 s (every 5 s in the
first minute) at the lowest search priority. `light_group_step()` runs every
100 ms: it opens and closes the scan, and passes the sync module's
corrections to the light master, which applies them at the next tick. The
app reads every time from `radiant_radio_now()`, so an RX timestamp and a
tick share one clock. `tests/clock/src/group.c` runs whole riders in model
time (own crystals, own clocks, event jitter, loss) through this same glue.
It checks that the lights come into step and that no light's flash or dark
run ever breaks its mode's.
