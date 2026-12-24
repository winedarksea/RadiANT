# A real lever, forwarding by page 62 and grouping again, 2026-12-23

Block B8 of the [Equipment Component runbook](2026-12-19-ecomp-runbook.md),
second part, after the [first part](2026-12-23-ecomp-forwarding.md) with a PC as
the lever (docs/radiant-shifting.md, sections 3.6 to 3.6.2). Nothing re-runs the
on-air part. `equipment.fwd`, `equipment.glue`, `equipment.restart` and
`equipment.pair_eq` in twister cover the logic. The raw files are still on the
bench PC and go to `archive/benchmarks/` with the rest of the sitting.

## Setup

- Rear: Feather nRF52840. Front: Pro Micro nRF52840. Lever: nRF54L15 DK, a real
  RadiANT lever (`apps/remote`), its presses given over its console.
- MPSL (RadiANT beside Bluetooth) on both gear changers, if not said otherwise.
  Both awake, if not said otherwise.
- A hit is a new shift in the front's own shift counter, read over its console.
  The times run from the console command at the lever and include the reading.
- Two presses in a row always go to different gears. The first press after a
  start is not counted when it only finds which control shifts which way.

## Forwarded front shifts

| Rear and front | Presses that shifted | Median | Slowest |
|---|---|---|---|
| Acknowledged bursts (`f0cb6e31`) | 0 of 30 | | |
| Page 62, four parts (first trial) | 26 of 30, 23 of 30 | 304 and 306 ms | 955 ms |
| Page 62, five parts, short notice withdrawn after 4 refused slots | 22 of 25 | 314 ms | 919 ms |
| The same after 16 refused slots | 100 of 100 | 144 ms | 244 ms |
| The same, an ANT USB-m stick following the rear two-way | 100 of 100 | 147 ms | 448 ms |
| The same, RadiANT only | 25 of 25 | 137 ms | 160 ms |
| `d2ae89c4` | 50 of 50 and 20 of 20 | 145 and 149 ms | 246 ms |
| `c42a032f` | 20 of 20 | 147 ms | 181 ms |

The three misses in the third row are the first presses of that run, before the
script knew the front's gears; the front received all 25.

- **From standby** (`c42a032f`, a rear that stays awake for 3 s instead of
  30 min, each press at a random moment of its standby): 69 of 70, median about
  520 ms, slowest 953 ms.
- **Bursts.** The lever stays on the rear's channel after a press and
  acknowledges the rear's bursts to the front at the same moment as the front.
  With a lever that left them alone 51 of 60 arrived, with the normal one 2 of 60.
- **The refused slots.** The radio gate gave up its short notice for 2 s after 4
  refusals in a row. The rear then sent about 50 slots a second of 120. In the
  25 presses it did so 14 times. With 16 it sent about 105.
- **Two quick presses**, 150, 250 and 400 ms apart: both ran, 45 of 45
  (`d2ae89c4`).

## A front that leaves the answers to the lever alone

Not adopted that day, because this count shows no gain. A finer one the next day did,
and it was adopted then: [2026-12-24](2026-12-24-ecomp-buttons.md). At the reduced slot rate the lever got no
answer to 7 of 20 presses with the front on and 1 of 20 with it off. At the full
slot rate the difference is gone:

| | Normal front | Front with the filter | No front |
|---|---|---|---|
| Presses without an answer | 3 of 60 | 1 of 60 | 1 of 40 |
| New lever paired and joined within 12 s | 12 of 12 | 12 of 12 | |

## Grouping the same two again

| | Before (`0668097`) | `59552ea3` | `c42a032f` |
|---|---|---|---|
| Grouped, then a front shift | 8 of 9 grouped, link not always ready | 15 of 15 | 6 of 6 |
| From *grouped* to a ready link | 5 to 34 s, twice not in 45 s | median 2.6 s, slowest 12.7 s | 1.5 to 3.7 s |
| *Table full* | 3 times | 0 | 0 |
| Rear stopped 1 to 4 s in: the old group shifts | | 6 of 6 | 4 of 4 |
| Rear or front cut off 6 to 11 s in: the old group shifts | | 4 of 4 | 2 of 2 |

The column *before* used the nRF54L15 DK as the front, the others the Pro Micro.

- **Two fronts beside each other** (`59552ea3`, Pro Micro and nRF54L15 DK): the
  group moved to the other one 3 times and was renewed 3 times. The rear named
  only the new front as its member. The old front still shows *joined* on its own
  console, as nobody tells it, but gets no commands.
- **A front updated from the old firmware** with four slots of the same rear took
  the right one without a new grouping (6 of 6 shifts). The old firmware took
  the lowest one after a restart and refused every press.
- **Front shifts pressed while a grouping runs** (`c42a032f`, 3 presses each time):
  10 of 10 grouped, and the first press after it shifted.

## Restart after a crash

`f335e8f5`, on the Feather and the nRF54L15 DK. A stack overflow, a fault and a
panic: back in 0.3 to 2 s. A hang of the work queue, the main thread or an
interrupt: 18 to 25 s. A hang of the radio thread: 39 to 41 s. Both boards then
ran 40 min idle without a false restart. After a cold restart of the rear the
lever lost its first press and shifted with the second, 4 of 4.

## Mistakes in the measurement

- A first comparison of bursts and page 62 is not used: the rear had a new
  session that the lever's firmware of that time could not learn.
- One run with 16 refused slots is not used: after the flash the front followed an
  old slot (the fault above).
- A first count of joining levers is not used: each pairing took a slot in the
  rear, and its table was full after five.

## Not shown

- The loss from standby that the simulation gives (8 to 10 %) when a 500 ms
  Bluetooth scan keeps step with the rear's kept slot. The bench did not control
  that phase.
- A full table at the front.
- Other distances and positions of the three boards. The result for the filter may
  depend on them.
- Current draw.
