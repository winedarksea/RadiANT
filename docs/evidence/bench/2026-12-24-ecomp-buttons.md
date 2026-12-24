# Buttons, replaced pairings and pairing time, 2026-12-24

Block B8 of the [Equipment Component runbook](2026-12-19-ecomp-runbook.md),
fourth part, after [removing pairings](2026-12-23-ecomp-reset.md). It covers pairing,
grouping and forgetting by the buttons, a new pairing that replaces the old one, the
time a lever needs to pair, and a front gear changer that acknowledges only what is
for it. `remote.btn`, `remote.replace`, `equipment.fwd` and `equipment.lossy` in twister
cover the logic. Three short runs were read from the console and are in no raw file:
the 11 s and 10 of 10 after the reset at 15 s, the first 5 presses from standby, and the
presses with the front switched off.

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
| A join step with no answer repeated after 0.4 s (`352faadb`) | 12 | 10.1 s | 12.6 s |
| The same | 80 | 10.1 and 10.8 s | 16.3 s |
| The same, with the front below (`1e54392c`) | 80 | 7.4 s | 9.7 s |

## A front that acknowledges only what is for it

The front follows the rear's channel, and used to acknowledge the rear's answers to
the lever at the same instant as the lever. With the filter:

| | Normal front | Front with the filter |
|---|---|---|
| Answers the lever heard, 24 presses | 36, 34, 38 | 69, 65, 70 |
| Forwarded front shifts | 88 of 90 | 89 of 90 |
| Their median | 144 ms | 143 ms |
| The same with the rear in standby | 69 of 70 (the day before) | 85 of 85 |
| Their median | about 520 ms | about 450 ms |
| Lever paired | 76 of 80 | 79 of 80 |
| Failed tries of its key frames in those 80 | 73 | 42 |
| Failed tries in the join after them | 21 | 57 |
| The two gear changers grouped | | 6 of 6 |

With the front switched off, the lever heard 67, twice. The three forwarded shifts awake
that are missing are each the first press of a run, which finds the gear.

- **What it shows:** more answers heard, and pairings about 3 s faster, in both pairs of
  runs.
- **What it does not:** 79 against 76 of 80 paired is within chance, and so is the
  standby row, from two days and two builds. The join had more failed tries with the
  filter, not fewer, and was still faster; why is not known.
- **The day before** the same count was equal for both fronts, 53 to 58 answers to 20
  presses, with older builds ([2026-12-23](2026-12-23-ecomp-regroup.md)). Why the normal
  front did worse on this day is not known.

## Four tries of a key frame

In the 160 pairings above 5 failed. Six had 4 or more failed tries of a key frame, and
the counts are per pairing, not per frame. One failure was logged in full: the
lever sent one frame 4 times within about 60 ms, got no acknowledgement and gave up,
as actuator section 28.1.5 said then. Pairing again worked each time.

| Tries of one frame | Paired |
|---|---|
| 4, as the specification said | 44 of 45 |
| 8, trial build | 45 of 45 |

One failure in 45 is too few to show a difference. The reason for 8 is the logged failure:
more tries outlast a short silence and cost nothing otherwise. The number is 8 since `07bdbd69` (owner ruling 126, the same day).

## The lever on Bluetooth

Its first time on hardware, on the nRF54L15 DK, from the console. "Before" is
`1d5a21c0`, "after" `dc09d0e6`.

| | Before | After |
|---|---|---|
| First pairing, then 10 shifts | 3.9 s, 10 of 10 | |
| Forgotten at the lever, paired again, 2 shifts | 0 of 1: *connected* until the call ended | 5 of 5, in the same slot |
| Paired with another component: writes answered after it | 0, three times | 8 of 8, six times |
| The component restarted 0.45 to 0.85 s after the link of a first pairing | | 5 of 5 joined by themselves when it was back |
| A call to the component it has | | *Failed*, the old pairing works |

- **Replacing.** The lever's host kept the subscription of the old component, and
  removing that bond ended the new one.
- **Forgetting.** The component went on with a key the lever no longer had, and nobody
  ended the link. It now drops its bond when that lever calls in its open window.
- **Still open.** A component the lever has forgotten connects whenever the lever
  advertises, and is turned away each time. Pairing worked beside it, 5 of 5 in 2.4 to
  5.0 s. What it costs a lever that wakes was not measured.

On the same images: 6 of 6 groupings, the RadiANT lever paired 5 of 5, 20 of 20
forwarded shifts, 10 of 10 double presses. The grouping that did not find the front
while the rear looked for an old one was seen in simulation only (4 of 6 failed before
`530023b3`, 0 of 6 after).

## Not shown

- The buttons of a lever on Bluetooth, and of a pod with several components.
- A lever with one button.
- Any of this at a distance, or on a bicycle.
