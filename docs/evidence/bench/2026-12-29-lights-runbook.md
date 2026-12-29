# Lights sitting 1: runbook

Written before the sitting, so the limits below are fixed. Results go in a
dated record next to this file, failures included.

## What is measured

Flash edges of three lights (nRF52 DK, CH572, PB-03F), as secondaries and each
as the main light; mode changes; a gap in the main; a light reset; 45 minutes
of drift; and the CH572 modulation A/B. Not covered here: steady-only, rider
sync.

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

    python tools/flash_timing.py capture --port COMx --mode t --seconds 30 --out build/st_t.log
    python tools/flash_timing.py analyse build/st_t.log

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
| First lock | 5 s after the main's first mode command |
| Flashes without a partner, glitches (lit under 5 ms) | none |
| A light's time without a flash | at most 3 s |
| P99 of \|offset\| | 10 ms |
| Maximum \|offset\| | 20 ms |
| Relock after a mode change, a 20 s gap in the main, or a light's reconnection | 5 s |
| A light leaving the network | only the resets asked for (`--resets`), at any point of the run, and it is connected again at most 20 s after its last answer |
| A step's mode | every light shows it by the step's end |
| The run | the main reaches its end, and the capture covers it |
| Board: dropped records, missed edges, line-number gaps | none |

- **Lock** is 8 flashes in a row with both edges within 20 ms.
- **20 ms maximum:** about the smallest gap at which people start to tell
  which of two flashes came first. One flash further off is one a rider may see.
- **5 s relock and first lock:** the main sends the network clock about once a
  second (every 8th shared message), and one heard clock corrects a light. At
  30 % loss the chance of losing five in a row is 0.24 %.
- **3 s without a flash:** every mode tested flashes at least once in 2 s. Do
  not put a steady mode in a schedule.
- **What is left out:** from 2 s before a disturbance until the pair has locked
  again (5 s at most). The report gives the seconds, the flashes, the bad ones
  and the worst. Everything else is judged.
- **A light that left** (a reset) is left out from 2 s before its last answer,
  but never more than 20 s before it is connected again. The report prints how
  long each was silent, away and left out.
- A lock needs 8 flashes, about 8 s in mode 63: the last step of a schedule must
  be at least 15 s longer than the relock limit.
- The **fixed offset** (median of second minus first) is reported per pair. It
  is not subtracted: the limits apply to the raw offsets.
- **Drift** is reported only (the fixed offset per minute, and its slope). It
  has no limit of its own: P99 and the maximum already bound where it can go.

**What the edges cannot show:** two lights shifted by exactly one period of the
pattern give the same edges as two lights in step, so this passes. It is not
visible to the eye either. The network count adds nothing to a result here: the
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
Analyse with `--resets 2`.

## Run B: each light as the main

For each of the three lights as main (first in `--device`), modes 6, 7 and 63,
one capture per mode:

    python tools/flash_timing_light.py reset --serial 006
    python tools/ant_light_control.py --serial 006 --device MAIN,SEC1,SEC2 \
        --do connect,mode:6,wait:420,disconnect

Start the capture after `mode:6` reports `ok`, so the lights already flash, run
it with `--seconds 360`, and analyse it without `--events` but with
`--seconds 360`, so that a capture cut short fails. The first lock must then
come within 5 s of the capture's start. No mode change falls inside a capture.

The `reset` is needed: a tool that exits with channels open leaves this Garmin
stick full of events, and it takes no write until they are read.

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

## Not established by this sitting

The capture board's crystal is the time base (drift is relative between lights,
not against a standard). The stick's own timing is not measured. The lights and
the main are at one desk.
