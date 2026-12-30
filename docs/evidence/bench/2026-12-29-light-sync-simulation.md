# Flash sync between riders, in simulation, 2026-12-29

Checked by: `bike_light.clock` in twister (`apps/bike_light/tests/clock`), which
runs a tenth of the seeds below on every build (seeds 0-19 of the chain's 200, so not
the two late ones below). **This is a model. No beacon has
been sent on the air.** What it runs is the light's own code: the beacon's timing
(`apps/bike_light/src/light_beacon.h`), the sync state machine and the light
master. What it models is the radio.

## The model

Each light has its own crystal (at most 50 ppm off), and its events come 0-400 µs late.
A scanning light in range hears a beacon unless it is lost at random (30 % here),
another light's frame overlaps it, the listener's own frames cover it, or the listener
heard another beacon less than 0.5 ms before. What is heard reaches the light's
code 160-400 µs after it was on the air, with the right receive time. One beacon in
20 is refused its slot. In the crowds, every rider also sends 28 other
frames a second.

## Commands

```
west twister -T apps/bike_light/tests/clock -p native_sim --inline-logs -v -x=LIGHT_SYNC_MANY=10
python tools/light_sync_sim.py --first 1 --seeds 300
```

The first prints the tables below: the lines `many:` and `riders:` of
`handler.log`. Seeds are fixed in `group.c`: `0x10001 + 7919 s` for the chain,
`0x20001 + 7919 s` for switching on, `0x30001 + 7919 s` (plus 1 for the hour) for
groups that part, and `s` counts from 0. Without `LIGHT_SYNC_MANY` it runs the first
tenth of them. The second command runs seeds 1 to 300 (1 is what `--first` is without the option).

**What the test accepts.** No seed may be late in the last three rows of the next table. Of the
chains 2 % may be: none of a default run's 20, up to 4 of 200 with `LIGHT_SYNC_MANY=10`. So a
default run passing says nothing about the late seeds 147 and 175.

## The time limits

"Before" is the design until 2026-12-28 (page `0xF9` in the light's own channel,
at commit 6d47de52), with the same seeds, limits and losses. Its model left out the overlaps, the
listener's own frames, the 0.5 ms after a beacon and the refused slots, so it had the easier air. **These
columns cannot be repeated from a commit:** the many-seeds test was added to that commit's
`group.c` by hand, and was not kept.

| Scenario | Limit | Late, before | Late, now | Mean, before | Mean, now | Slowest that met it, now |
|---|---|---|---|---|---|---|
| Four in a chain, each in range of the next only: all within 4 ms | 240 s | 11 of 200 | 2 of 200 | 88 s | 48 s | 239 s |
| Switched on beside two others: joined | 15 s | 33 of 400 | 0 of 400 | 6.6 s | 4.7 s | 12.5 s |
| Two that were 3 min apart: within 4 ms again | 90 s | 0 of 200 | 0 of 200 | 7.3 s | 9.3 s | 46 s |
| Two that were 60 min apart: within 4 ms again | 90 s | 18 of 50 | 0 of 50 | 60 s | 38 s | 77 s |

The means leave out the late ones. The two late chains (seeds 147 and 175) had not
failed to join: all four lights were in one domain, and the ends
of the chain were 4.7 and 4.2 ms apart at 240 s. The 4 ms is a limit of the test, for lights that
hear each other. In a chain the small errors of each link add up.

What made the difference: a second scan 3 s after the one that first hears a domain
to join, instead of 5 or 20 s. Without it, the new beacon alone gave 2 of 200, 13 of 400,
0 of 200 and 4 of 50. No commit has that build either, but one edit makes it: in
`radiant_light_sync_step()` (`radiant/src/profiles/radiant_light_sync.c`) put `false && ` before
`!had && s->n_cand > 0u`, then run the first command. The test then fails, as it should.

## Crowds

Five runs each, all in range of each other, 30 % loss:

| Riders | Mean until all are in step | Slowest of five |
|---|---|---|
| 2 | 17 s | 23 s |
| 5 | 22 s | 44 s |
| 10 | 32 s | 46 s |
| 20 | 33 s | 42 s |

A first version of the beacon had a fixed period of 1 s. Two of its lights whose
beacons met stayed deaf to each other for minutes: 20 riders took 80 s on average
and 227 s at worst. That is why each beacon now has a random place.

## Riders who come and go

`tools/light_sync_sim.py` runs the Python copy of the state machine: 3 to 7 riders,
moving in and out of range, half the seeds with
a sender of false beacons or a light that reports random positions. In 300 seeds:

- 293 pairs of lights could be judged at the end; the median error was 0.27 ms or less.
- No light turned its sync off in a seed without a bad sender.
- **In 5 seeds (35, 54, 66, 69, 158), all with a bad sender, some lights were not in
  step at the end.** The design before had 6 such seeds of 300, one of them without a
  bad sender. A bad sender can keep a group out of step
  ([what a stranger can do](../../device-profiles.md#321-bike-lights-device-types-0x23-and-0x24)).

These are with the slow flash of 1 s (mode 6: half a second dark, half a second lit). With the
shorter one it had until 2026-12-29, the failing seeds were 66, 69, 81, 158 and 217. The tables above
came out the same with either.

A longer run, seeds 1 to 2600, has rarer failures too: 37 seeds failed, 33 with the old slow flash.
Five of the 37 had no bad sender (five of the 33 too). In four of these, 331, 754, 1690 and 2332, a light turned its own sync off for
30 minutes, after two large corrections or two returns to a group it had left within 10 minutes; it goes on
blinking its own pattern. In 2410 the two ends of a chain of five were 5.07 ms apart; the limit is 4.
The checks of how long a light is lit and dark failed in no seed.

## Not covered

- The radio itself: ranges, a beacon that wins over a weaker one, how a phone or a
  head unit takes the extra frames.
- More than 20 riders.
- **A flash cut short at very heavy loss inside one network.** A secondary that hears almost
  nothing of its main for 8 s or more, while the main moves to another group's phase, takes the main's phase with a jump when
  it hears it again. In 300 s of two lights in a network and two other riders this
  happened in 0 of 100 runs at 30 % and 60 % loss, 6 at 80 % and 5 at 90 %. The
  design before did the same (0, 2, 4 and 7). The test for these runs was not kept, so
  no commit repeats them.
