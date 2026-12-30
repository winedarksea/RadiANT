# Lights sitting 1: runbook

Written before the sitting, so the limits below are fixed. Results go in a
dated record next to this file, failures included:
[2026-12-29-lights.md](2026-12-29-lights.md).

## What is measured

Flash edges of three lights (nRF52 DK, CH572, PB-03F), as secondaries and each
as the main light; mode changes; a gap in the main; a light reset; 45 minutes
of drift; the CH572 modulation A/B; and the steady-only images. Not covered here:
rider sync. A step for it is added if that image is built.

The host main light (`tools/flash_timing_light.py`) is a second implementation,
written from [device-profiles.md](../../device-profiles.md) §3.21 and the light
spec. It is **not** another maker's product, and the record says so. It is by the
same project, with the C sources at hand, and the byte positions of page `0xF8`
were added to §3.21 from the C codec before it was written from them.

## Wiring

| Wire | From | To the nRF5340 DK | In series | Lit is |
|---|---|---|---|---|
| 1 | nRF52 DK D6 / P0.17 (LED1) | D2 / P1.04 | nothing | low |
| 2 | CH572 PA4 | D3 / P1.05 | 1-10 kΩ | low |
| 3 | PB-03F P7 (red LED) | D4 / P1.06 | 1-10 kΩ | high |

Wire with all boards unplugged, then plug them into one PC or hub (common
ground). Add a ground wire only if edges are noisy. D5 / P1.07 is the
self-test output: leave it free.

## Firmware

Capture board (application core only; the network core is not touched):

    west build --no-sysbuild -b nrf5340dk/nrf5340/cpuapp \
        -d <tree>/build/ft -s <tree>/tools/flash_timing_fw
    west flash -d <tree>/build/ft --dev-id 1050006310

**Never add `--recover` or connect a J-Link to the network core:** either can
erase it. If the flash asks for a recover, stop.

Lights: full intensity, group of three. The nRF52 DK runs `apps/bike_light`'s
default (GPIO) build, so LED1 is a plain pin. The CH572 and PB-03F run their
`port` light builds; their modes 6, 7 and 63 are full brightness, so their
pins do not chop. Note each light's device number.

The capture board's console is its J-Link VCOM. Find the port by the probe's
serial number, not by a remembered COM number. `capture` asserts DTR.

## Self-test (before anything else)

One signal into all three inputs must read about zero offset. For `t` then `p`,
with no rewiring (the inputs watch D5 inside the chip):

    python tools/flash_timing.py capture --port COMx --mode t --seconds 40 --out build/st_t.log
    python tools/flash_timing.py analyse build/st_t.log --seconds 30

Pass: `RESULT: PASS` for both, which means every offset within 2 µs, and in `t`
every flash 250 000 ± 2 µs after the one before.

The `T` and `P` self-tests (D5 wired to the inputs) need the wires moved and are
**not run**. In their place: `t` and `p`, and the wiring check of 2026-12-29,
where each light moved only its own input under both pulls, with 2.2 kΩ in the
CH572 and PB-03F wires. That check shows the wiring, not the timing of the
input pins.

## Limits (fixed before the run)

Over **all** edges (both of each flash) from the first lock to the main's end,
per pair:

| Figure | Limit |
|---|---|
| Every light in `--inputs` (default all three) | flashes, and every pair locks |
| Each light's pattern | the mode asked for: see below |
| First lock | 5 s after the main's first mode command |
| Flashes without a partner, glitches (lit under 5 ms) | none |
| A light's time without a flash | at most 3 s, also in a gap of the main, at a mode change and at a reconnection. Only a light being reset is excepted: see below |
| P99 of \|offset\| | 10 ms |
| Maximum \|offset\| | 20 ms |
| Relock after a mode change, a 20 s gap in the main, or a light's reconnection | 5 s |
| A light leaving the network | only the resets asked for (`--resets`), at any point of the run, and it is connected again before the end. Changed 2026-12-29, see "A light that left" |
| A step's mode | every light shows it by the step's end |
| The run | the main reaches its end with every light connected, and the capture covers it: a heartbeat of the capture board at or after the judged time's end |
| Board: dropped records, missed edges, line-number gaps | none |

- **Lock** is 8 flashes in a row with both edges within 20 ms.
- **20 ms maximum:** about the smallest gap at which people start to tell
  which of two flashes came first. One flash further off is one a rider may see.
- **5 s relock and first lock:** the main sends the network clock about once a
  second (every 8th shared message), and one heard clock corrects a light. At
  30 % loss the chance of losing five in a row is 0.24 %.
- **3 s without a flash:** every mode tested flashes at least once a second. Do
  not put a steady mode in a schedule. It is counted over every flash from the
  first lock to the end, left out or not. A secondary does not go dark when the
  main is silent: it runs its pattern on its own timer and gives the main up
  only after 30 s of search (`SHARED_SEARCH_TIMEOUT`, `apps/bike_light/src/main.c`
  and `radiant/port/light/light_main.c`; read from the code, and the pilots
  showed at most 2.25 s without a flash, except one run with a real fault). So
  keep a gap in the main under 30 s.
- **A light being reset** may be dark while it boots: from the start of its
  excuse (below) to its reconnection; after that the 3 s count
  starts again. The report prints the longest time without a flash around each
  reset.
- **Pattern:** the mode is the events' mode for each step, or `--mode` for a run
  without events. Lit time and start-to-start time are those of the mode:

  | Mode | Lit | Start to start |
  |---|---|---|
  | 6 slow flash | 500 ms | 1000 ms |
  | 7 fast flash | 250 ms | 500 ms |
  | 63 Beacon | 100 ms | 1000 ms |

  Mode 6 was changed on 2026-12-29, before the next counted run: it was 1000 ms
  lit and 2000 ms start to start, 30 flashes a minute, and the UK asks for 60 to
  240. Results of mode 6 from before stay on record; they are of the old timing,
  and `flash_timing.py` now fails such a capture on its pattern. No limit changed.

  For each light, the medians of both over each window of about 20 s must be
  within 20 % of these. This check does not judge single
  flashes: a light that corrects its phase shortens or holds one (the pilots
  showed such flashes, up to 0.4 s off). The offset limits do: outside the times
  left out below, one flash more than 20 ms off fails the run.
  So a wrong pattern shown for under half a window, by all three lights at once,
  is not caught. The 20 % and the window were chosen before the counted runs.
  Every mode asked for must be measured on every light.
- **What is left out of the offsets:** from 2 s before a mode change, the end of
  a gap in the main, or a light's reconnection, until the pair has locked again
  (5 s at most). The gap itself is judged: the lights run on alone in it. The
  report gives the seconds, the flashes, the bad ones and the worst. Everything
  else is judged.
- **A light that left** (a reset) excuses only the two pairs that contain it
  (`--light` says which input it is on; without it nothing is excused and the
  run fails). The excuse starts 2 s before its last answer
  and ends when the pair has locked again, at
  most 5 s after the reconnection. The report prints how long each was silent,
  away and left out.

  **Limit dropped after a FAIL (owner, 2026-12-29).** Until then a light had to be
  connected again within 20 s, a figure chosen before any reset was timed. The
  counted run `reset2` failed it: the CH572 was away 20.2 s. In 24 more resets
  (uncounted) the lights restarted, and the CH572, asked while it was away, sent
  every message. 16 were back in 4-10 s, but the stick took 14 and 28 s for two,
  and 98-192 s for three in a row (three more have no time of their own). It is
  main light and controller in one radio, and in the long cases its own channels
  collided and it lost the other lights too. So this time says how the stick
  searches, not how the light restarts. It is printed, and the FAIL stands in the
  record. The nRF52 DK's image is set to start switched off, so it is dark until
  it is connected again; the other two start in their last mode.
- A lock needs 8 flashes, about 8 s in mode 63: the last step of a schedule must
  be at least 15 s longer than the relock limit.
- The **fixed offset** (median of second minus first) is reported per pair. It
  is not subtracted: the limits apply to the raw offsets.
- **Drift** is reported only (the fixed offset per minute, and its slope). It
  has no limit of its own: P99 and the maximum already bound where it can go.

**What the edges cannot show:** two lights shifted by exactly one period of the
pattern give the same edges as two lights in step, so this passes. It is not
visible to the eye either. Since the change of mode 6 this includes a shift of
1 s in that mode, which its old 2 s period would have shown. The network count adds nothing to a result here: the
consoles that print it (CH572, nRF52 DK) are not read at one instant, the
PB-03F has none, and no limit uses it.

## Run A: the three lights as secondaries of the host main

Start the capture, then the main, in two shells; stop the capture after the
main ends.

    python tools/flash_timing.py capture --port COMx --out build/a.log
    python tools/flash_timing_light.py run --serial 006 --lights 65409,27782,23199 \
        --schedule 6:600,7:600,63:600,silence:20,63:300 --log build/a.jsonl
    python tools/flash_timing.py analyse build/a.log --events build/a.jsonl

The numbers are the lights of this bench, nRF52 DK, CH572, PB-03F. The main
tells them to leave any old network and connects them one at a time.

The mode after the silence is the mode before it, so the step measures the gap
and not a mode change on top of it. Run A was changed to this because of the
pilot: pilot 3 (uncounted, 2026-12-29, `6:15,silence:20,63:15`) changed the
mode straight after the 20 s gap and failed there. The PB-03F pairs took 4.35 s
and the CH572 did not follow within 10 s. That case is not dropped: it is A2.

**A2, a mode change straight after a gap (counted):** the same commands as run
A, new logs, with
`--schedule 6:60,silence:20,63:60,silence:20,6:60,silence:20,63:60`. The same
limits, the 5 s relock included.

**Drift (45 min):** the same with `--schedule 63:2700`, a new log.

**Reset:** `--schedule 63:240`; after a minute press reset on one light, and a
minute later on another (ask before each press). Each reconnects on its own.
Changed 2026-12-29, before the run: no hand is needed. The nRF52 DK is reset through
its debugger (`nrfutil device reset`) after 60 s, the CH572 by its console's `R`
after 120 s. Both restart the whole chip, as the button does. The PB-03F is left
alone: its image runs from RAM and a reset would bring back an older one. The
limits were unchanged then; one was dropped later, see "A light that left".
Analyse with:

    python tools/flash_timing.py analyse build/reset.log --events build/reset.jsonl \
        --resets 2 --light d2=65409 --light d3=27782 --light d4=23199

## Run B: each light as the main

For each of the three lights as main (first in `--device`), modes 6, 7 and 63,
one capture per mode:

    python tools/flash_timing_light.py reset --serial 006
    python tools/ant_light_control.py --serial 006 --device MAIN,SEC1,SEC2 \
        --do connect,mode:6,wait:420,disconnect

For modes 7 and 63 put that number after `mode:`. Start the capture after
`mode:N` reports `ok`, so the lights already flash, and analyse it without
`--events`, with the mode and the length, so that a wrong pattern or a capture
cut short fails:

    python tools/flash_timing.py capture --port COMx --seconds 370 --out build/b_MAIN_N.log
    python tools/flash_timing.py analyse build/b_MAIN_N.log --mode N --seconds 360

The first lock must come within 5 s of the capture's start. No mode change falls
inside a capture.

The `reset` is needed: a tool that exits with channels open leaves this Garmin
stick full of events, and it takes no write until they are read.

## Steady-only images

A steady-only light next to a flashing main: it must show no flash, and its own
steady modes must work. The images are the build rows `ch572_light_steady` and
`pb03f_light_steady` (`scripts/build_all.ps1 -Only`, with `-Ch572SdkDir` or
`-Phy62xxSdkDir`). Flash one as its port's README says, and note its device
number: `FOLLOWER` below. The main is the nRF52 DK (65409, D2) with its default
image. `INPUT` is `d3` for the CH572 and `d4` for the PB-03F.

Three runs for each of the two, `STEADY` and `FLASH` being 1 and 6, then 3 and
7, then 5 and 63:

    python tools/flash_timing_light.py reset --serial 006
    python tools/ant_light_control.py --serial 006 --device 65409,FOLLOWER \
        --do connect,mode:STEADY@2,mode:FLASH,wait:150,disconnect

`mode:FLASH` goes to every light: the main takes it, and the follower refuses
it. After it reports `ok`, in a second shell:

    python tools/flash_timing.py capture --port COMx --seconds 110 --out build/s_FOLLOWER_FLASH.log
    python tools/flash_timing.py analyse build/s_FOLLOWER_FLASH.log --inputs d2 \
        --steady INPUT --mode FLASH --seconds 100

| Figure | Limit |
|---|---|
| The follower's input | lit from the capture's start to its end, never dark for 5 ms or more (`--steady`) |
| The main | flashes the mode's pattern, never 3 s without a flash |
| The tool's lines for the `disconnect` step | channel 1 (the follower) shows mode `STEADY`, channel 0 mode `FLASH` |

Not measured: the dimming level (the capture reads a dimmed light as lit) and the
brake. Afterwards flash the default image back.

## CH572 modulation A/B

The CH572 is the light, the Garmin stick the receiver. Set up a weak signal
(distance or shielding) so that a 1 minute pilot (no `--switch`) loses 10-30 %.

    python tools/flash_timing_light.py loss --serial 006 --device 27782 \
        --blocks 16 --block 60 \
        --switch "h 2" --switch "h 0" --switch-port COMy --log build/mod.jsonl

The order is shuffled in pairs (8 blocks each). `h 2` is 0.3125 and `h 0` is
0.5, on the CH572 light's console (a default build; `h` shows the setting). The
light answers each command with the same line, and is asked again with `h` at
the end of the block. A block where either answer is missing or differs makes
the run not count. A light that resets goes back to 0.3125.

Loss is the frames not received of those sent (one per 4084/32768 s), not the
stick's `RX_FAIL` events: after it drops to search the stick reports none.

**Margin, set now:** 0.5 passes if the one-sided 95 % upper bound of (loss at
0.5 minus loss at 0.3125), paired by block pair, is **at most 3 points**. The
run does not count if either arm's loss is outside 10-30 % or a switch is not
confirmed. The exit status is 0 pass, 1 fail, 2 does not count, and 3 for a run
with one arm (a pilot: no verdict). If it is not 0, the default stays 0.3125.

## Rider sync

Written on 2026-12-29 before its counted runs; the results go in
[2026-12-29-rider-sync.md](2026-12-29-rider-sync.md), failures included. One uncounted look came first: the
nRF52 DK and the CH572 as two riders were in step within 0.6 ms for 97 s, and the PB-03F's check
image had shown 0 changed blocks after 14 s.

**What is tested.** Images of `wip/rr-l4` at 81fd7c20 with group sync: the nRF52 DK (#65409, D2), the
CH572 (#27782, D3) and the PB-03F (#23199, D4, `PHY62XX_ROM_RAM=ON`). A **rider** is a light that is in no
network, so each light alone is one. The boards lie on one desk: no range, no crowd.

**In step** means within 4 ms ([device-profiles.md](../../device-profiles.md) §3.21). It is judged on the wires,
from the end of each flash: modes 6, 7 and 63 all end a flash on the same edge of the 2 s cycle, so this
works between modes too. A light is in step from the first flash after its last one over 4 ms. Two lights
shifted by a whole period of the pattern look alike, as above; the starts use mode 63 (1 s).

The limits come from the simulation (`apps/bike_light/tests/clock/src/group.c`), the documents and
the limits above. Where none exists, the row says "chosen here".

| # | Test | Limit | From |
|---|---|---|---|
| 1 | PB-03F check image (`PHY62XX_ROM_RAM=CHECK`): 15 min or more in a network, as secondary and as main; alone; presses, mode changes, a stored mode, off | `ROM RAM changed in 0 blocks` at every reading | PB-03F README |
| 2a | One light switched on beside two that have been in step for over a minute. 24 starts, 8 of each light, at random phases | in step 30 s after its first flash, every time, and the two others do not move to it (no `switches`, no `trips`) | `test_rider_joins_and_leaves` |
| 2b | All three switched on within a few seconds, 5 times | all in step 60 s after the last one's first flash | `test_two_networks_and_two_solos` |
| 2c | Holding: 10 min or more in each of modes 6, 7 and 63 | P99 of the offset 4 ms, maximum 20 ms; every flash over 4 ms is reported. No `switches`, `large` or `trips` | §3.21; the maximum above |
| 2d | One light in another mode than the other two, 5 min, each light once | as 2c | §3.21 |
| 2e | Every flash of 2a-2d, from a light's first one | dark at most 5 ms over its mode's, lit at most 255 ms over and at most 25 ms under. A light's last flash before a reset or a mode change is left out, and its first after one | the simulation's 2, 252 and 22 ms, and 3 ms for the LED's 0.5 ms steps and the event before it |
| 3 | Unused stack after a network and after time alone | PB-03F and CH572: 256 B; nRF: 128 B in each thread | chosen here: the documents ask only that 2 KB is there |
| 4a | Each light as main of the other two (run B), modes 6, 7, 63 | the limits of run B above | above |
| 4b | The main's counters over each of those runs | CH572 and PB-03F: `failed`, `late` and `missed` do not grow. 0x24 `tx` + `failed` = elapsed time / 124.634 ms, within 2 | the 0x24 slot must not lose to the beacon |
| 4c | The main's 0x24 slot after its own 0x23 slot, in a network formed while beacons go out: 5 times for the nRF52 DK, 2 for each of the others. Measured with the stick's receive timestamps | 62.3 ms +-2 | half a period, `light_slot.h` |
| 5a | A2 and Reset (above) with sync on | their limits | above |
| 5b | The main is lost for good (reset), once per light | both secondaries go on flashing (never 3 s without), are `unconnected` 35 s later, and all three are in step 60 s after that | 30 s search and 5 s to notice; 2b |
| 5c | Two lights as a network, the third alone, 5 min in mode 63, each light once as the lone one | in step 60 s after the network has formed, then as 2c | `test_two_networks_and_two_solos` |
| 6 | 40 joins of three lights to the host main (`joins.py`) | none late by 2 s or more | the same count without sync was the join fix's proof |
| 7 | Sync off (`light sync off`; page `0xFA` for the ports), then the two others restart at a new phase, 3 min; each light once | the light with sync off keeps its pattern and its phase: under 6 ms of change a minute (100 ppm, two crystals), and sends no beacon. The two others are in step with each other. On again: all in step 30 s later | §3.21; 2a |
| 8 | 0x23 and 0x24 frames sent and heard for the time, three lights in a network, each light once as main, 4 min; against the images without sync | sent: at most 0.2 points fewer than without. Heard by a secondary: at most 3 points fewer | chosen here; 3 points is the loss margin above |

`failed`, `late` and `missed` are from the ports' `c` and `k`; on the nRF52 DK `light counts` has `failed` only.

**Changed on 2026-12-30, before the parts it concerns.** Tests 2a to 2d ran on the images named above. They showed that
the PB-03F then used 2,008 B of its 2,088 B of stack; the owner had meanwhile decided that rider sync is on by default
wherever it fits. So tests 3 to 8 run on the code meant to ship, f7c3ec04 (`wip/rr-l4-def`): the CH572's default image
and a PB-03F image with the console, `PHY62XX_ROM_RAM=ON` and 3,400 B of stack, loaded into RAM. The nRF52 DK
keeps its image: its code did not change. First, three minutes unconnected: all in step, as before, or the sitting stops.
More for test 3:

- **PB-03F stack peak** = 3,400 B less the console's "stack never used", over at least 1 h alone as a rider and at least
  1 h in networks, as main and as secondary, with mode changes, brakes and presses. It is read before every reset; the
  times add up over resets. **At most 1,870 B keeps sync on by default on the PB-03F; above that it goes off.** The peak of the
  CH572 (2,176 B less its "never used") is reported.
- **No false resets:** the PB-03F's `s` never shows `start 12`, the CH572 never `last fault: cause 0x100`.

**Added on 2026-12-30, after a fault in test 4a and before its runs: the clock markers of a CH572 main.** With the CH572 as main,
modes 7 and 63 failed 4a: once in each run both secondaries showed one flash 124 ms late, one message, while the main
flashed evenly. Both FAILs stand. These two runs are to find the cause.

- **9a** CH572 as main, both others as secondaries, mode 7, 30 min or more, rider sync on. The edges are captured. The ANT
  stick listens on the shared 0x24 channel receive only, and keeps every frame with its receive time; it also sends the
  keep-alive (page 18) on the main's own 0x23 channel every 30 s, without which the main ends the network. The main's console is read before
  and after, not in between.
- **9b** the same with rider sync off on all three lights.

| Figure | Limit |
|---|---|
| The network count in each `0xF8` page, less the number of messages since the first one by receive time | the same for every page: no marker one message old, sent twice or late |
| Edges | as in 4a |

A fault in 9a and none in 9b points to rider sync, but at about one fault in 6 minutes only if 9a has several.

What is judged, set before both runs. The cause suspected from the code: the CH572's main loop takes the radio's "sent" event
more than 2.44 ms late, so the old page goes out again and the new one a slot late.

- Every frame of the main on 0x24 is logged, not only `0xF8`. Its slot number is its receive time on a 124.634 ms grid.
- **The fault** is an `0xF8` whose count less its slot number is 1 lower than its neighbours': the same page twice in a row, or
  one slot after its due one. It is counted per hour, as are pages of any kind sent twice in a row, and each is matched to a
  124 ms step of both secondaries.
- About one in 10 min is expected with sync on. **A 124 ms step without such a marker refutes the suspected cause.**
- Once there is an image with a fix, the same log is taken again with it.

**Added after test 6 missed its limit** (6 of 111 lights needed the mode sent again after 2 s, and 3 of 40 starts formed no network):
**6b**, the same joins in blocks of 8, rider sync on, off, off, on, on, off on all lights, their phases left alone. It has no pass
limit. It is to say whether sync is the cause: late lights, starts without a network and the time to connect, on against off.

**The fix for the late marker** is 1404daea (`wip/rr-marker`), one commit on f7c3ec04. It changes the CH572's and the Zephyr light, not
the PB-03F's. Set before any run with it:

- **9a** may stop early, once two old markers are matched to steps of both secondaries.
- **9c** the log of 9a with the CH572's image of 1404daea, sync on, 60 min. Limit: no marker that is one message old, no page in two
  slots running unless the light built it twice, no 124 ms step. At the 6.5 faults an hour estimated before, 60 min without
  one would be luck in about 0.2 % of cases.
- **10** With that CH572 image: 4a and 4b with the CH572 as main, modes 6, 7 and 63, and its stack peak, limits as before. With the nRF52 DK's image of
  1404daea: one run of 4a with 4b as main, mode 7.

**Changed again after 5b.** With the CH572 lost as main, 5b failed: a light that leaves a network changes from the main's message
grid to its own, and its flashes step by up to 50 ms. Rider sync takes a step over 20 ms inside a group for a fault, and two
in 10 min turn it off in that light for 30 min. So on the images of f7c3ec04 only 9a and test 7 still run, each from
freshly started lights, with sync seen active in every light before and after; then 9c. 9b, 6b, 5b for the PB-03F, 5c and 8 wait for an image
with a fix, where these run, with the limits above unless given here:

| # | On the images with the step fixed | Limit |
|---|---|---|
| 11 | A ride-like sequence: a network formed and ended 4 times in 10 min, edges captured all the time | no `large`, no trip of the breaker in any light, no step over 20 ms between two flashes of one light against another |
| 5b, 5c | each light once | as above |
| 4a, 4b | each light as main, modes 6, 7, 63 | as above |
| 6b | joins with sync on and off in turn | none: a comparison |
| 8 | frames, with and without sync | as above |
| 2a-2d again, shortened | 8 starts, 2 starts of all three, 10 min of mode 7, one run with mixed modes | as above |
| 3 | PB-03F: 1 h alone, 1 h in networks; CH572 | as above |

**9c, made stricter on 2026-12-30 before it started.** Not only markers: every page the CH572 sends in more slots than the light built it for
counts, and the limit is 0 in 60 min. The light builds each request page (`0x46`) twice, for its two secondaries in turn, and a marker
every 8th message. So the order of pages between two markers repeats every four markers, and any repeated page breaks it. A stretch with
a slot the stick did not hear is left out, and their number is given. 9a had 6 repeats in 5 min with the old image, about 70 an hour.

**Not covered:** two nRF lights, the PB-03F image without a console, a head unit, distance, more than
three riders, wake from off with a sync image.

## Not established by this sitting

The capture board's crystal is the time base (drift is relative between lights,
not against a standard). The stick's own timing is not measured. The lights and
the main are at one desk.
