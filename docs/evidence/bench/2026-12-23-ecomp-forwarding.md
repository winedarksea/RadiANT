# Forwarded front shifts beside Bluetooth, 2026-12-23

Block B8 of the [Equipment Component runbook](2026-12-19-ecomp-runbook.md), the
part where a rear gear changer passes a lever's press to the front one
(docs/radiant-shifting.md, sections 3.6 and 5.1.1). Nothing re-runs the on-air
part. `equipment.fwd`, `equipment.glue` and `equipment.pair_eq` in twister cover
the logic. The raw files are still on the bench PC and go to
`archive/benchmarks/` with the rest of the sitting.

## Setup

- Rear: Feather nRF52840. Front: nRF54L15 DK. A few metres or less apart, in a
  room with other 2.4 GHz traffic.
- Lever: the PC over Bluetooth, connected to the rear (interval 15 ms,
  latency 3). It is not a real lever.
- A hit is a new shift in the front's own shift counter, read about every 35 ms
  over its console. The times therefore include the Bluetooth write (about
  0.1 s) and the reading.
- *Standby*: the rear stays awake for 3 s instead of 30 min, and each press
  waits until it is back at one slot in 30 (4 Hz). *Awake*: a press about every
  0.9 s.
- Code: `f0cb6e31`. Its front image is byte for byte that of `22ba786a`; only
  the rear differs between the two.

The limit for awake presses, set before the round of `8b887c9f`, was 39 of 40.
There was no limit set for standby.

## Results

Presses, both gear changers on Bluetooth and RadiANT (MPSL):

| Front / rear | Standby | Awake |
|---|---|---|
| `8b887c9f` / `8b887c9f` | 31 of 40 | 34 of 40, six misses in a row: not merged |
| `22ba786a` / `8bc24c13` and tests | 80 of 80, median 516 and 509 ms, slowest 995 ms | 600 of 600, median 218 and 213 ms, slowest 768 ms |
| `f0cb6e31` / `f0cb6e31` | 77 of 80, median 519 ms, slowest 1011 ms | 300 of 300, median 216 ms, slowest 438 ms |

The three misses of `f0cb6e31`: two commands reached the front and were refused
as too old, and once the front heard nothing for about 2 s. `f0cb6e31` refuses a
press from about 840 ms instead of 960 ms, because the radio can hold a loaded
burst. That may have cost the two; one run cannot show it.

Groupings, each followed by 14 s in which the link must become ready:

| Front | Radio | Grouped |
|---|---|---|
| `8b887c9f` | MPSL | 25 of 25, and 25 of 25 with the `f0cb6e31` rear (one of them ready only after 4 s more) |
| `22ba786a` = `f0cb6e31` | MPSL | 23 of 25, 15 of 15, 25 of 25 |
| `f0cb6e31` | RadiANT only | 15 of 15 |

Two failures in 65 against none in 50 does not show a difference between the
fronts.

Warm restart of a grouped front (the same image flashed again, RAM kept), then
five presses: the old front refused every press until the rear restarted
(0 of 40, twice). The new front lost none (5 of 5, twice). The old front
with the new rear lost only the first (4 of 5).

The `0x22` beacon for stock displays, heard by an ANT USB-m stick at 4 Hz with
the Bluetooth connection up: 93 % of the messages during standby presses and
87 % during awake presses.

## Mistakes in the measurement

- Runs before 03:27 on 2026-12-23 reused press ids or shifted past the last
  gear. Their press counts are not used here.
- Until 04:15 the script read a shift counter that was cut off in the middle
  ("10" as "1"). That gave false hits, among them two shifts that seemed to run
  1.6 and 2.8 s after the press. The full console log shows neither ran. The
  counts above are from the corrected script.

## Not shown

- A real lever and the Pro Micro front on this code (later that day:
  [second part](2026-12-23-ecomp-regroup.md)). With RadiANT only, an
  earlier build gave 60 of 60 forwarded presses with both, median 132 ms.
- That a shift can never run after 1000 ms. None was seen, and the simulation's
  slowest was 761 ms from standby, but the radio stack sets no limit on how long
  it holds a burst.
- Why about one grouping in 30 fails beside Bluetooth.
- Current draw.
