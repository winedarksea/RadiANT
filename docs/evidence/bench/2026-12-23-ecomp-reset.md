# Removing pairings at the component, 2026-12-23

Block B8 of the [Equipment Component runbook](2026-12-19-ecomp-runbook.md),
third part, after [forwarding and grouping again](2026-12-23-ecomp-regroup.md).
It covers the 10 s hold that removes every pairing
([radiant-dual-radio.md](../../radiant-dual-radio.md) section 5.5) and a lever that
frees its slot when it is told to forget. Nothing re-runs the on-air part.
`equipment.reset`, `equipment.fwd` and `remote.link` in twister cover the logic. The
raw files are still on the bench PC and go to `archive/benchmarks/` with the rest of
the sitting.

## Setup

- Rear: Feather nRF52840. Front: Pro Micro nRF52840. Lever: nRF54L15 DK, a real
  RadiANT lever. MPSL on both gear changers, both awake.
- The console command `eq forget` does what the hold does. The Pro Micro has no
  button. The hold itself was done once by hand, on the Feather.
- The rear is *away* while it runs its bootloader.

## Results

| | `9f4f97ac` | `d66dc57a` | `f7f860f2` |
|---|---|---|---|
| Front reset, grouped again, link ready | 0 of 4 | 4 of 4 | 3 of 3 |
| Rear reset, grouped again, link ready | 1 of 1 | 1 of 1 | 1 of 1 |
| Lever forgets: its slot at the rear is free | 8 of 8 | 10 of 10 | 4 of 4 |
| The lever says so | 5 of 8 | 10 of 10 | 4 of 4 |
| Front shifts afterwards | | 15 of 15 | 15 of 15 |

- **The fault in the first column.** The front's reset kept its work queue busy.
  Pages filled the queue of the listening channel, the event *channel closed* was
  dropped, and the channel never opened again. Such events now have a place of
  their own.
- **The hold by hand** (`d66dc57a`): the light blinked, warned at 7 s and gave two long
  flashes at 10 s (15 s since the [next day](2026-12-24-ecomp-buttons.md)). No slot and no group were left. Grouped again in 12 s, lever
  paired, 15 of 15 front shifts.
- **A full table** (`d66dc57a`): with 7 slots used the rear refused the lever twice, each
  time within 1 s. After a reset the group was back in 11 s and the lever in 7 s.
- **The lever forgets with the rear away**: it gives up after 3.0 s and is unpaired. The
  rear keeps the slot.
- **Forwarding with the final code** (`f7f860f2`): 25 of 25, median 142 ms, slowest
  183 ms. Two presses 150 ms apart: both ran, 10 of 10. After the rear had been away,
  17 of 18; the miss is the first press of a run, which finds the gear.

## A dropper and a shock with no controller

`913d8647`, 2026-12-24. The nRF54L15 DK was the component, on both radios, with a
simulated post and shock; the Pro Micro was the remote. T is 30 s. The post was put at
0 % (down) and the shock at setting 2 (firm), and watched for 34 s or more.

| | Powered post | Shock |
|---|---|---|
| Never paired | stays | stays |
| Never paired, after a restart | stays | |
| Last controller removed over the air | stays | stays |
| Every pairing removed (`eq forget`) | stays | stays |
| Paired and heard, then silent | up at 30 s | open at 30 s |
| The same, restarted while the remote is silent | up at 30 s | |

Each case ran once. The restarts were by the debugger, not a power cut.

## Open

- **Pairing a lever failed 2 times in about 78.** The next try worked both times. The
  cause is probably [four tries of a key frame](2026-12-24-ecomp-buttons.md). The last 45 in a row all worked, median about 9 s, slowest 16.5 s.
- The lever's DK restarted once by its watchdog when it was first flashed that day, and
  not on two later flashes. The cause is not known.
- Each reset of the rear leaves one dead slot in the front's table, until the front is
  reset or an app removes it.

## Not shown

- The hold on any component but a gear changer, and letting go during the warning.
- A power cut during a reset. Twister cuts it at every write.
- The front reset with the nRF54L15 DK as the front.
