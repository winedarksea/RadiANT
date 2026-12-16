# Forwarding a front shift: BLE against RadiANT, 2026-12-16

Checked by: nothing re-runs this record. It compares the two links that a rear
and a front gear changer with both radios could use between them, when the
lever is already on BLE
([section 3.6](../../radiant-shifting.md#36-the-primary-one-lever-two-gear-changers) of the
shifting guide). It also measures slower scanning for a lever whose link is
closed. It follows the [lever link record](2026-12-15-act-link.md).

The spike is `archive/spikes/act_latency/` (not product code). The summaries are
in `archive/benchmarks/2026-12-16-act-forward/`.

## In short

| | RadiANT forward | BLE forward |
|---|---|---|
| Nothing else on the air: P50 / P95 | 22.6 / 38.0 ms | **19.2 / 30.4 ms** |
| Beside a 7.5 ms phone link: P50 / P95 | **24.3 / 42.5 ms** | 34.6 / 50.4 ms |
| Beside a 15 ms phone link: P50 / P95 | 26.5 / 48.9 ms | 28.7 / 47.5 ms |
| First shift from standby: P50 / P95 | 579 / 778 ms | 485 / 856 ms |
| Rear gear changer radio, awake, no presses | 5.9 % | **1.6 %** |
| The same beside a 7.5 ms / 15 ms phone link, with presses | 7.2 / 6.6 % | **4.6 / 3.5 %** |
| Lost | 0 | 0 |

Both phone rows, and the first BLE figure, are with short connection events
([below](#connection-event-length)). The other rows are with the controller's default.

- **Speed is a tie.** The time is from the press edge to the front gear
  changer's answer. Over BLE that answer arrives about 7 ms after the shift
  was acted on, over RadiANT about 2 ms, so BLE is some 5 ms better than
  the table shows.
- **BLE costs the rear gear changer about a quarter of the radio time**,
  because it no longer beacons at 120 Hz. The front one needs about 1.3 %
  (the cost of the same role on the Feather, not measured here) against 2.7 %
  for following the primary.
- **A second BLE link does not slow the lever**: 6.4 / 9.8 ms with the front gear
  changer's link held, against 6.3 / 9.8 ms without it.
- **Set a short connection event length.** It matters more than the choice of link.

## Rig

- Rear gear changer (primary): Feather nRF52840. Lever: Pro Micro nRF52840. Front
  gear changer (member): nRF54L15 DK. NCS v3.4.3, the gear changers' and lever's
  radios behind MPSL, placement lead 3000 us.
- **The lever is on BLE in every arm**: bonded, 7.5 ms, peripheral latency 499.
- **RadiANT forward**: the primary beacons at 120 Hz and sends the shift as
  acknowledged data on its own channel, which the member follows.
- **BLE forward**: the primary is to its member what a lever is to a gear changer:
  Bluetooth peripheral and GATT client, 7.5 ms, latency 499, and it writes the
  Control Point with a response. Both beacon RadiANT at 4 Hz.
- The phone is a PC: latency 0 and a write with response every 20 ms.
- Three warm-up presses come before each forwarding arm.

## Connection event length

Nordic's controller reserves **7.5 ms for every connection event by default**,
which is the whole interval of these links. Links to different devices run on
different clocks, so their events drift into each other for minutes at a time: in
one run the median moved between 29 and 58 ms. The same runs with 2.5 ms, set on
the rear gear changer only:

| Beside a phone link | Event length | Presses | Lost | P50 | P95 | P99 | Max ms |
|---|---|---|---|---|---|---|---|
| RadiANT forward, 7.5 ms | 7.5 ms | 400 | **2** | 25.2 | 85.8 | 248.8 | 449.9 |
| RadiANT forward, 7.5 ms | 2.5 ms | 900 | 0 | 24.3 | 42.5 | 57.3 | 68.7 |
| RadiANT forward, 15 ms | 7.5 ms | 400 | 0 | 26.4 | 50.0 | 388.9 | 958.0 |
| RadiANT forward, 15 ms | 2.5 ms | 900 | 0 | 26.5 | 48.9 | 56.6 | 145.2 |
| BLE forward, 7.5 ms | 7.5 ms | 900 | 0 | 35.4 | 63.4 | 83.1 | 133.2 |
| BLE forward, 7.5 ms | 2.5 ms | 900 | 0 | 34.6 | 50.4 | 56.2 | 72.2 |
| BLE forward, 15 ms | 7.5 ms | 400 | 0 | 47.1 | 67.6 | 84.4 | 98.4 |
| BLE forward, 15 ms | 2.5 ms | 900 | 0 | 28.7 | 47.5 | 58.9 | 90.8 |

Each row is one run, and the drift means a run can be lucky. The tail improved in
all four pairs. Event extension stayed on, so a link may still use more time
when nothing else wants it.

**A correction to the lever link record.** It gives 8.3 / 16.4 ms for a BLE lever
beside a phone link. That was one alignment of the two links. Here the lever's
answers beside a phone took P50 16-24 ms and P95 31-32 ms, against 14 and 17-19 ms
without one. The press itself is therefore acted on at about 9-16 ms P50 and 24 ms
P95 beside a phone. This is estimated from the 7.4 ms between the act and the answer.

## Without a phone, and from standby

Default event length.

| Arm | Presses | Lost | P50 | P95 | P99 | Max ms |
|---|---|---|---|---|---|---|
| RadiANT forward, awake | 400 | 0 | 22.6 | 38.0 | 47.6 | 437.2 |
| BLE forward, awake | 900 | 0 | 20.2 | 31.2 | 36.1 | 43.5 |
| BLE forward, awake, 2.5 ms events | 400 | 0 | 19.2 | 30.4 | 35.6 | 43.5 |
| Lever alone, front link held | 400 | 0 | 6.4 | 9.8 | 13.9 | 23.5 |
| RadiANT forward, from standby | 60 | 0 | 579 | 778 | 883 | 883 |
| BLE forward, from standby | 60 | 0 | 485 | 856 | 954 | 954 |

In standby both BLE links are at 250 ms, and the RadiANT beacon at 4 Hz. The shift
waits twice either way.

## Scanning more slowly for a closed link

The lever has disconnected. The rear gear changer opens its receiver for
7.5 ms at each scan, and the lever sends directed advertising after a press.

| Scan every | Presses | Lost | P50 | P95 | Max ms | Gear changer radio, waiting | Lever, each press |
|---|---|---|---|---|---|---|---|
| 0.5 s | 100 | 0 | 319 | 521 | 564 | 1.7 % | 0.15 s |
| 1 s | 100 | 0 | 531 | 1010 | 1052 | 1.0 % | 0.27 s |
| 2 s | 100 | 0 | 1450 | 2000 | 2067 | 0.67 % | 0.65 s |

- The radio share includes the 4 Hz RadiANT beacon, which is 0.33 % by itself. At
  2 s the scan costs about as much as that beacon.
- **The first press waits for at most about one scan interval**, so the interval
  is the maker's choice between battery and that one press.
- Directed advertising stops after 1.28 s, and the spike starts it again.

## Not run

- The member as Bluetooth peripheral and the primary as central to both.
- The member also listening to the primary's 4 Hz beacon for trim in the BLE arms
  (0.11 % of receive time, from the earlier record).
- The member's radio time: the meter is for the nRF52840.
- A current meter, a real phone, and two drivetrains side by side.
