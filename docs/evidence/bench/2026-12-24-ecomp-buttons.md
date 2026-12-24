# Buttons, replaced pairings and pairing time, 2026-12-24

Block B8 of the [Equipment Component runbook](2026-12-19-ecomp-runbook.md),
fourth part, after [removing pairings](2026-12-23-ecomp-reset.md). It covers pairing,
grouping and forgetting by the buttons, a new pairing that replaces the old one, the
time a lever needs to pair, and a front gear changer that acknowledges only what is
for it. Nothing re-runs the on-air part. `remote.btn`, `remote.replace`,
`equipment.fwd` and `equipment.lossy` in twister cover the logic. The raw files are
still on the bench PC and go to `archive/benchmarks/` with the rest of the sitting.

## Setup

- Rear: Feather nRF52840. Front: Pro Micro nRF52840, no button. Lever: nRF54L15 DK
  with four buttons. MPSL on both gear changers, both awake, grouped.
- The boards lay about where they lay the days before, in a room with other 2.4 GHz
  traffic.
- Unless a row says "by hand", the presses and pairings came from the console.

## The buttons, by hand

| Action | Seen |
|---|---|
| Rear, held 3 s | Its window for a lever opens |
| Rear, short press then | The window changes to grouping, and the two gear changers group |
| Lever, two buttons held 3 s | It pairs, also over a pairing it has; the old slot is freed |
| Lever, two buttons held on to 20 s | The warning from about 12 s, then its pairing is gone and the slot is free |
| Lever, let go at 16.4 s | Nothing is forgotten |

The reset of a component moved from 10 s to 15 s the same day (owner ruling 129,
`410d6580`), by hand on the rear:

| Hold | Seen |
|---|---|
| Let go at 10.4 s | The warning ends, nothing is removed |
| Slipped off at 14.2 s | Nothing is removed |
| Held on | Two long flashes at 15 s, all three pairings gone. Grouped again in 11 s, lever paired, 10 of 10 front shifts |

One hold of 4 s on the rear, right after a grouping, did nothing. It may have been a
bad press. It was not repeated.

## The same from the console

- A new pairing over the old one: 12 of 12 and 8 of 8. An attempt that fails leaves
  the old pairing working.
- Shifts after it: 25 of 25 and 20 of 20, median about 143 ms.
- A rear and a front button pressed together: each gear changer shifts once, 30 of 30.
- 40 minutes of random presses (`36323792`): 318 of 319 right. Once the rear shifted twice on a
  short press, because its *released* came late. The rule for holds allows that one step
  ([radiant-shifting.md](../../radiant-shifting.md) section 3.5).
- The same with the front below (`1e54392c`): 364 of 364 right.

## How long pairing a lever takes

From the pairing action to *ready*. The first two rows were measured alternately, and
so were the last two, on the same boards. The first two were read once a second, the
last two more often, so compare within a pair.

| | Pairings | Median | Slowest |
|---|---|---|---|
| Before (`36323792`) | 12 | 13.6 s | 25.7 s |
| A join step with no answer repeated after 0.4 s (`352faadb`) | 12 | 10.0 s | 12.6 s |
| The same | 80 | 10.1 and 10.8 s | 16.3 s |
| The same, with the front below (`1e54392c`) | 80 | 7.4 s | 9.7 s |

## A front that acknowledges only what is for it

The front follows the rear's channel, and used to acknowledge the rear's answers to
the lever at the same instant as the lever. The count of the day before (presses with
no answer at all) showed no gain. Counting every answer does:

| | Normal front | Front with the filter |
|---|---|---|
| Answers the lever heard, 24 presses | 36, 34, 38 | 69, 65, 70 |
| Forwarded front shifts | 88 of 90 | 89 of 90 |
| Their median | 144 ms | 143 ms |
| The same with the rear in standby | 69 of 70 (the day before) | 85 of 85 |
| Their median | about 520 ms | about 450 ms |
| Lever paired | 76 of 80 | 79 of 80 |
| Failed tries of its key frames in those 80 | 73 | 42 |
| The two gear changers grouped | | 6 of 6 |

With the front switched off, the lever hears 67. The three forwarded shifts awake that
are missing are each the first press of a run, which finds the gear.

## Four tries of a key frame

In the 160 pairings above, 5 failed, each with 4 failed tries of the lever's key
frames. In an earlier failure that was logged in full, the lever sent one frame 4
times within about 60 ms, got no acknowledgement and gave up, as actuator section
28.1.5 said then. A single try fails about 5 to 15 % of the time, so 4 in a row are a short
silence, not chance. Pairing again worked each time.

| Tries of one frame | Paired |
|---|---|
| 4, as the specification said | 44 of 45 |
| 8, trial build | 45 of 45; two of them had 4 and 6 failed tries |

The number is 8 since `07bdbd69` (owner ruling 126, the same day).

## Not shown

- The buttons of a lever on Bluetooth, and of a pod with several components.
- A lever with one button.
- Any of this at a distance, or on a bicycle.
