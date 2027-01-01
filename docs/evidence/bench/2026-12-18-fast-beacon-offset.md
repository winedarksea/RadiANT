# Fast-beacon timing offset on air, 2026-12-18

Checked by: `radiant.api.fast_offset` in twister (the vectors, the grid, the
tracking slave); nothing re-runs the on-air part. Runner and raw files:
[`archive/spikes/act_latency/tools/act_offset.py`](../../../archive/spikes/act_latency/tools/act_offset.py),
[`archive/benchmarks/2026-12-18-fast-offset/`](../../../archive/benchmarks/2026-12-18-fast-offset/).

The question: two gear changers beaconing at 120 Hz on the same RF channel
keep whatever phase they start with, so a pair that starts aligned collides
on every slot for as long as both run (docs/radiant-link-review.md, "Fast
beacons that do not collide for long"). `CONFIG_RADIANT_FAST_SLOT_OFFSET`
moves each fast slot by 0-1000 µs, from a hash of the device number, the
transmission type and the slot's place in the 30-slot cycle. Slot 0 (the one
standby keeps, the one a 4 Hz display hears) is never moved. Does that end
the long collisions without costing a lever's press, its latency, or a
display's frames?

## Pass limits (written before the run)

These were committed before the first segment ran. Arm order is randomised
each round, and the segment (40 presses after B restarts at a random phase)
is the sample.

Arms, 36 rounds, 40 presses a segment, gaps 150-450 ms, period 273 (120 Hz)
on both gear changers:

1. same RF 57, offset off on both (the rig's baseline);
2. same RF 57, offset on both;
3. same RF 57, offset on B only (a neighbour on old firmware);
4. B on RF 66, offset on both (the cost of the offset with no collision);
5. B silent, offset off;
6. B silent, offset on.

**Adopt the offset if all of these hold:**

- arm 2 loses at most 1 press in 1440;
- arm 2's P99 press-to-acknowledgement is under 50 ms;
- arm 2's segments with a press over 50 ms are at most a third of arm 1's;
- arm 6's P50 and P95 are within 1 ms of arm 5's;
- the 4 Hz observers lose no more in arms 2 and 6 than in arms 1 and 5
  (missed frames within 0.5 points, and no more losses of track).

A lost press is a lever press that the component did not execute (lever
presses minus component executions, per segment).
[`act_offset_report.py`](../../../archive/spikes/act_latency/tools/act_offset_report.py)
applies the limits as written here.

**Then a short MPSL leg:** component A on the MPSL build (`ble.conf`,
placement lead 3000 µs, minimum 2250 µs), with BLE advertising running
(`act phone`); arms 1, 2 and 6, 12 rounds. Count scheduler denials and late
arms from the gate's log. The stick's RX timestamps must show component A's
offset pattern, as `tools/gen_fast_offset_vectors.py` computes it
([`fo_stamps.py`](../../../archive/spikes/act_latency/tools/fo_stamps.py)).

## Rig

| Role | Board | Image |
|---|---|---|
| Gear changer A | nRF54L15 DK | act_latency component, direct gate, `component.conf;offset.conf` (`build/fo_cmp_l15`). MPSL leg: `+ble.conf`, lead 3000/2250, gate stats log (`build/fo_cmp_l15m`) |
| Lever A | nRF52 DK | act_latency remote, `remote.conf;offset.conf`, `act auto 150 450`, link `ri` (`build/fo_rem_52`) |
| Gear changer B | nRF5340 DK network core | act_latency component, `component.conf;offset.conf` (`build/fo_cmp_53n`); the app core keeps its image |
| Observers | Garmin USB-m stick | ch0 and ch1: 4 Hz slaves (period 8190) on A (#30001) and B (#30003) |

All three DKs build from `wip/fast-offset`. The 64 KB-RAM boards keep 1000
latency samples and two channels (`ACT_MAX_SAMPLES`, board confs).

## What the rig cannot show

- Pair B has no lever: B is a beacon source only, so its own commands are not
  measured.
- Two pairs only. A group ride puts more beacons on the channel.
- One room, one distance; this room's ANT loss floor is 5-8 %.

## Results

**Verdict by the limits as written: DO NOT ADOPT, on one observer event.**
Four of the five limits pass by a wide margin. The fifth fails because the
4 Hz observer on B lost track once in arm 2 (round 13) and never in arm 1.
In that segment it still heard 52 frames against about 50 expected, so it
was back at once. Observer A lost track 7 times in arm 1 and never in arm 2,
and missed 5.81 % of frames in arm 1 against 0.72 % in arm 2. The limit was
written as "no more losses of track", and one is more than none. Whether
that is reason enough to hold the option back is the owner's call. The
option is merged default n either way.

### Direct gate, 36 rounds (01:38-03:03)

216 segments, 9138 presses.
[`report_direct.txt`](../../../archive/benchmarks/2026-12-18-fast-offset/report_direct.txt):

| Arm | Segments | Presses | Lost | P50 ms | P95 ms | P99 ms | Max ms | Slow segs | Obs A missed | Obs B missed | Obs losses A/B |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 36 | 1530 | 26 | 9.1 | 12.8 | 180.2 | 985.4 | 12 | 5.81% | 1.08% | 7/0 |
| 2 | 36 | 1529 | 0 | 9.3 | 15.3 | 22.4 | 36.9 | 0 | 0.72% | 0.00% | 0/1 |
| 3 | 36 | 1515 | 0 | 9.2 | 15.3 | 24.2 | 48.8 | 0 | 5.32% | 0.66% | 15/0 |
| 4 | 36 | 1534 | 0 | 8.7 | 12.7 | 16.6 | 25.8 | 0 | 1.05% | 0.00% | 0/0 |
| 5 | 36 | 1535 | 0 | 8.8 | 12.7 | 17.9 | 25.8 | 0 | 33.80% | 100.00% | 1/0 |
| 6 | 36 | 1525 | 0 | 8.9 | 12.7 | 17.3 | 33.6 | 0 | 30.09% | 100.00% | 0/0 |

- PASS: arm 2 loses at most 1 press in 1440: 0 of 1529.
- PASS: arm 2 P99 under 50 ms: 22.4 ms.
- PASS: arm 2 slow segments at most a third of arm 1's: 0 against 12.
- PASS: arm 6 P50 and P95 within 1 ms of arm 5's: 0.12 ms and 0.00 ms apart.
- FAIL: 4 Hz observers: see the verdict above.

**The collisions the offset is for are there in arm 1, and only there.**
Nine of the 36 arm 1 segments each lost 2 or 3 presses (26 in all). B's
phase was not logged, so that these are the segments where it restarted
close to A's is an inference from the 12-16 two-pair runs. 24 presses took over
50 ms, across 12 segments, and the worst took 985 ms. No other arm lost a
press or had one over 50 ms.

**The offset on one side is enough.** Arm 3, with the offset on B only (A
like a neighbour on old firmware), lost none, with P99 24.2 ms. Two devices
with different patterns, or one with a pattern and one without, drift apart
within a few slots either way.

*Correction, 2026-12-26.* The arms also differed in how fast the two grids slide
past each other, because the offset ends the side finding below. By the rates on
the stick's clock (B's measured on 2026-12-26) that was about 103 µs a second in
arm 1, 17 in arm 2 and 224 in arm 3. The rate changes how long a collision lasts
(2.8, 17 and 1.3 s), not its share of the time, 3.5 %.

- *Arm 3 stands.* The rate alone would have left about 14 of its 36 segments with a
  collision, 11 or 12 of them of a second or more, and a press begun in one takes over 50 ms. None did.
- *Arm 2 is weaker than it looks.* At 17 µs a second only about 2 of 36 segments
  would have met at all, and none by chance about once in ten. That it helps rests
  on arm 3 and on the pattern seen on the air.

**What it costs.** With B silent the offset changes nothing measurable: P50
8.8 against 8.9 ms, P95 12.7 ms in both. With B on RF 66 (arm 4), P99 is
16.6 ms against arm 5's 17.9. Arm 2's P95 (15.3 ms) is 2.6 ms above the
silent arms': the two masters still share the channel, and some presses wait
a slot.

**The observers in the silent arms.** With B off, observer A missed 30-34 %
of its frames in arms 5 and 6, against 1-6 % with B on. The stick's ch1 kept
searching for the silent B and took receive time from ch0. That is the
stick, not the offset: arms 5 and 6 are alike (33.8 % and 30.1 %), and the
limit compares like with like.

### MPSL build with BLE advertising, 12 rounds

Component A on `fo_cmp_l15m` (placement lead 3000, minimum 2250, `act
phone` advertising throughout), arms 1, 2 and 6, 36 segments.
Raw segments:
`mpsl/segments.jsonl` of
[`archive/benchmarks/2026-12-18-fast-offset/`](../../../archive/benchmarks/2026-12-18-fast-offset/README.md)
(moved to a release asset on 2026-12-31, not uploaded yet).

| Arm | Presses | Lost | P50 ms | P95 ms | P99 ms | Max ms | Slots placed | Blocked | Denied | Missed | Late |
|---|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 511 | 7 | 9.6 | 24.8 | 118.9 | 862.2 | 39619 | 10.6 % | 0 | 0 | 0 |
| 2 | 509 | 0 | 9.3 | 20.8 | 29.3 | 63.9 | 40810 | 10.6 % | 0 | 0 | 0 |
| 6 | 513 | 0 | 9.2 | 18.5 | 25.1 | 29.5 | 41413 | 10.6 % | 0 | 0 | 0 |

**The MPSL gate places the uneven slots as it places even ones.** No
denials, no missed or late slots in any arm. The 10.6 % blocked is the BLE
advertiser, the same in all three arms. Slot start error stayed within -18
to +26 µs over the leg. The same story as the direct gate: arm 1 lost 7
presses, arm 2 none. One arm 2 press took 63.9 ms.

### The pattern on air

[`fo_stamps.py`](../../../archive/spikes/act_latency/tools/fo_stamps.py)
put the stick in continuous scan with receive timestamps on component A
(#30001, RF 57, B off), 30 s each way:

| A's offset | Frames | Fit to the vectors | Next-best rotation | No offset |
|---|---|---|---|---|
| On | 3092 | **rms 19.3 µs** (rotation 2) | 362.3 µs | 296.9 µs |
| Off | 3077 | no match | | 17.0 µs, with the period fitted |

The on-air delays are the ones `gen_fast_offset_vectors.py` computes.

**A side finding: the plain master's grid runs 251 ppm short.** With the
offset off, A's frames came every 272.931 ticks of the stick's clock, not
273 (-251 ppm, about 2 µs early each slot). With the offset on they came
every 272.997 (-11 ppm, the two crystals). The offset path never re-anchors
a master on its own transmit instant. The old path does, and that seems to
lose a little each slot. A slave tracks either. 251 ppm is still well beyond
a crystal's error, so it is open: [radiant-link-review.md](../../radiant-link-review.md#fast-beacons-that-do-not-collide-for-long).

### Two rig faults found on the way

- **The lever went silent at its first random gap** on the nRF52 DK.
  `auto_fn` drew the gap with `sys_rand32_get()` in the timer's ISR. On the
  nRF52832 that is the RNG driver's thread API, which waits on a semaphore.
  It showed with or without the offset (0 of 4 runs alive at 150-450 ms),
  and not at a fixed gap, which never draws. Fixed in 13ba857b (a xorshift,
  seeded in thread context).
- **`fo_stamps.py` read the timestamp one byte early.** The Garmin USB-m's
  RSSI field is 4 bytes (type 0x10), not AN16's 3. Fixed in 28db3102 by
  taking the body's last two bytes.
