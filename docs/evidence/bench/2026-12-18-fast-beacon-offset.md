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

(Filled in after the run.)
