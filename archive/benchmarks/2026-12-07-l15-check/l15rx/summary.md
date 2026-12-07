# 2026-12-07-l15-check: receivers vs Garmin

Generated 2026-12-07T17:04:13.828357+00:00. Reference: **Garmin** (usb:006).

**Verdict tally:** Better 1, Equal 4, Worse 1

## Devices

| device | address | stack | part | version | channels/networks |
|---|---|---|---|---|---|
| Garmin | `usb:006` | reference | - | AJK2.05RAF | 8/8 |
| ProMicro | `usb:EE6986854FD72803` | radiant | nrf52840 | RADIANT0.01B00 | 32/3 |
| Dongle | `usb:3D55F77818BE772A` | radiant | nrf52840 | RADIANT0.01B00 | 32/3 |
| 5340 | `port:COM5` | radiant | nrf5340net | RADIANT0.01B00 | 32/3 |
| 54L15 | `port:COM10` | radiant | nrf54l15 | RADIANT0.01B00 | 32/3 |

## Placement

```toml

[placement]
notes = "Circle-ish: Garmin, Dongle, Pro Micro, 54L15 DK and 5340 DK all about 10 cm from each other (owner's description)."
photo = ""

[placement.distances_cm]
all_pairs_approx = 10

[placement.room]
notes = "Same room as 12-06."
```

## Verdicts

| round | metric | receiver | verdict | detail |
|---|---|---|---|---|
| A | loss | ProMicro | **Equal** | 0.08 % [0.01, 0.47] vs reference 0.17 % [0.05, 0.60] |
| A | loss | Dongle | **Equal** | 0.00 % [0.00, 0.32] vs reference 0.17 % [0.05, 0.60] |
| A | loss | 54L15 | **Equal** | 0.00 % [0.00, 0.32] vs reference 0.17 % [0.05, 0.60] |
| A | ladder | ProMicro | **Worse** | -27.74 dBm vs reference -28.89 dBm (+1.15 dB) |
| A | ladder | Dongle | **Better** | -33.33 dBm vs reference -28.89 dBm (-4.44 dB) |
| A | ladder | 54L15 | **Equal** | -28.57 dBm vs reference -28.89 dBm (+0.32 dB) |

## Round A - transmitter(s): 5340

### loss, % per window

| receiver | W1 |
|---|---|
| Garmin | 0.17 |
| ProMicro | 0.08 |
| Dongle | 0.00 |
| 54L15 | 0.00 |

**Ladder precheck** (-20 and -40 dBm): full ladder run - at -40 dBm: Garmin 8.33 %, ProMicro 10.42 %, Dongle 5.83 %, 54L15 10.42 % (threshold 5.0 %)

### sensitivity knee (5 % loss)

| receiver | knee TX dBm | knee at RX dBm | dial | note |
|---|---|---|---|---|
| Garmin | -28.89 | - | ok | interpolated between the two rungs that bracket it; the bracket is 20 dB wide, which is most of what this number is made of - use --rungs fine for a tighter one |
| ProMicro | -27.74 | -59.7 | ok | interpolated between the two rungs that bracket it; the bracket is 20 dB wide, which is most of what this number is made of - use --rungs fine for a tighter one |
| Dongle | -33.33 | -53.3 | ok | interpolated between the two rungs that bracket it; the bracket is 20 dB wide, which is most of what this number is made of - use --rungs fine for a tighter one |
| 54L15 | -28.57 | -54.6 | ok | interpolated between the two rungs that bracket it; the bracket is 20 dB wide, which is most of what this number is made of - use --rungs fine for a tighter one |

## Decision rules (pre-registered)

- **loss**: Wilson 95 % CI on exact loss. Equal: RadiANT upper CI <= reference point + 0.5 pp. Better: RadiANT upper CI < reference lower CI. Worse: RadiANT lower CI > reference point + 0.5 pp.
- **acquire**: Median time to first packet over the cycles. Equal: <= reference median + 0.25 s. Better: lower median AND RadiANT Q3 < reference Q1. Worse: > reference median + 0.25 s.
- **ladder**: 5 %-loss TX power. Equal: within 1 dB (the ab_gates repeatability limit). Better: more than 1 dB lower. Worse: more than 1 dB higher. Inconclusive if either dial check failed or either ladder never reached its knee.
- **acked**: Wilson 95 % CI on the acknowledged-transfer failure rate (sent - completed), the loss rule applied unchanged.
- **usb**: ant_bench round-trip latency. Equal: median <= reference median x 1.1. Better: lower median AND lower p99. Worse: median > reference median x 1.1.
- **ramp**: Loss with N sensors tracked at once, the loss rule applied per N. Where N exceeds the reference's channel count there is no reference figure: the receiver's own loss is shown and no verdict is given.
- **scan**: ant_scan_rate background scan, same window. Better: sightings/s of the round's own transmitters > reference x 1.1 AND at least as many of them heard on every open. Worse: sightings/s < reference / 1.1 OR fewer heard on every open. Equal otherwise. Devices that are not the round's transmitters are shown, never judged.

## Caveats

- Every figure is for this fixed placement: antenna and position are part of each result until a swap round separates them.
- The DKs transmit from ant_sim.py (EVENT_TX-paced host masters), not from a sensor's own firmware.
- Check run, not a full comparison: one window per step.
- All boards sit ~10 cm from each other, much closer than 12-06 (25-50 cm), so absolute loss is not comparable with 12-06.
- The nRF5340 network core transmits at 0 dBm at most (no positive TXPOWER setting in silicon), up to 8 dB below the other parts - its rounds sit lower on the link budget.
- 5340, 54L15 attach over UART, not USB: excluded from the usb phase, and their receive path includes a UART rather than the USB stack a real dongle has.
- RSSI is not comparable across chip families (each reports on its own calibration); it is shown, never judged.
- Some loss figures are wall-clock (received radio messages against the window's slot count), not the transmitter's event counter: ant_verify withholds 'loss (exact)' once the counter stands still even once, and the DK master occasionally re-sends its previous buffer when a host refill misses a slot. That repeat lands on every receiver in the window alike, so the receiver-minus-reference gap is unaffected; the absolute figures assume the transmitter's crystal is exact.

## Commands

Every child command is in `summary.json` under `records[].commands`; to repeat the whole run:

```
python tools/ant_compare.py --rig tools\compare_rigs\2026-12-07-l15-check.toml
```
