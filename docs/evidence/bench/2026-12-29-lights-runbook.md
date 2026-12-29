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
spec. It is **not** another maker's product, and the record says so.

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

One signal into all three inputs must read about zero offset.

1. No rewiring (the inputs watch D5 inside the chip): for `t` then `p`

       python tools/flash_timing.py capture --port COMx --mode t --seconds 30 --out build/st_t.log
       python tools/flash_timing.py analyse build/st_t.log

2. The wires and inputs: unplug everything, **remove all three light wires from
   D2-D4** (D5 would drive against them), wire D5 to D2, D3 and D4, plug in the
   DK, and run the same with `T` and `P`. Then restore the three wires.

Pass: `RESULT: PASS` for all four, which means every offset within 2 µs, and in
`t` and `T` every flash 250 000 ± 2 µs after the one before.

## Limits (fixed before the run)

Over **all** edges (both of each flash) after first lock, per pair:

| Figure | Limit |
|---|---|
| Flashes without a partner, glitches (lit under 5 ms) | none |
| P99 of \|offset\| | 10 ms |
| Maximum \|offset\| | 20 ms |
| Relock after a mode change, a 20 s gap in the main, or a light's reconnection | 5 s |
| Board: dropped records, missed edges, line-number gaps | none |

- **Lock** is the first 8 flashes in a row with both edges within 20 ms.
- **20 ms maximum:** about the smallest gap at which people start to tell
  which of two flashes came first. One flash further off is one a rider may see.
- **5 s relock:** the main sends the network clock about once a second (every
  8th shared message), and one heard clock corrects a light. At 30 % loss the
  chance of losing five in a row is 0.24 %.
- The **fixed offset** (median of second minus first) is reported per pair. It
  is not subtracted: the limits apply to the raw offsets.

## Run A: the three lights as secondaries of the host main

Start the capture, then the main, in two shells; stop the capture after the
main ends.

    python tools/flash_timing.py capture --port COMx --out build/a.log
    python tools/flash_timing_light.py run --lights N52,CH572,PB03F \
        --schedule 6:600,7:600,63:600,silence:20,63:300 --log build/a.jsonl
    python tools/flash_timing.py analyse build/a.log --events build/a.jsonl

The main tells the lights to leave any old network and connects them. The
analyser leaves the time from 2 s before each mode change or silence until 5 s
after it out of the offset figures, prints what was in them, and fails if a pair is not locked
again by then.

**Drift (45 min):** the same with `--schedule 63:2700`, a new log. The report
gives the fixed offset per minute and its slope.

**Reset:** `--schedule 63:240`; after a minute press reset on one light, and a
minute later on another (ask before each press). Each reconnects on its own;
the analyser uses the main's `left` and `connected` lines.

## Run B: each light as the main

For each of the three lights as main (first in `--device`), modes 6, 7 and 63,
one capture per mode:

    python tools/ant_light_control.py --device MAIN,SEC1,SEC2 \
        --do connect,mode:6,wait:420,disconnect

Start the capture after `mode:6` reports `ok`, run it for 360 s, and analyse it
without `--events`. No mode change falls inside a capture.

## CH572 modulation A/B

The CH572 is the light, the Garmin stick the receiver. Set up a weak signal
(distance or shielding) so that a 1 minute pilot loses 10-30 %.

    python tools/flash_timing_light.py loss --device CH572 --blocks 16 --block 60 \
        --switch "<console command for 0.3125>" --switch "<command for 0.5>" \
        --switch-port COMy --log build/mod.jsonl

The order is shuffled in pairs (8 blocks each). The two console commands are
the CH572 build's modulation switch; write them in the record.

**Margin, set now:** 0.5 passes if the one-sided 95 % upper bound of (loss at
0.5 minus loss at 0.3125), paired by block pair, is **at most 3 points**. The
tool prints it. The run does not count if either arm's loss is outside
10-30 %. If it does not pass or does not count, the default stays 0.3125.

## Not established by this sitting

The capture board's crystal is the time base (drift is relative between lights,
not against a standard). The stick's own timing is not measured. The lights and
the main are at one desk.
