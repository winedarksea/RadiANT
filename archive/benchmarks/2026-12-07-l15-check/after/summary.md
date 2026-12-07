# 2026-12-07-l15-check: receivers vs Garmin

Generated 2026-12-07T16:50:55.575753+00:00. Reference: **Garmin** (usb:006).

**Verdict tally:** Better 2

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
| C | loss (ramp 8) | ProMicro | **Better** | 0.88 % [0.64, 1.20] vs reference 7.41 % [6.67, 8.23] |
| C | loss (ramp 8) | Dongle | **Better** | 1.11 % [0.84, 1.46] vs reference 7.41 % [6.67, 8.23] |

## Round C - transmitter(s): 5340, 54L15

### loss vs sensor count, % (one window each)

| receiver | 8 sensors |
|---|---|
| Garmin | 7.41 |
| ProMicro | 0.88 |
| Dongle | 1.11 |

### 8 sensors: receiver loss % beside transmitter sent % (information only)

Sent % is the transmitter's EVENT_TX count over its expected slots: a slot it skipped is lost on every receiver.

| sensor | profile | transmitter sent % | Garmin loss % | ProMicro loss % | Dongle loss % |
|---|---|---|---|---|---|
| #53250 | power | 99.17 | 4.37 | 1.04 | 1.04 |
| #54250 | csc | 99.34 | 6.60 | 0.82 | 1.44 |
| #53251 | heart-rate | 99.34 | 7.60 | 1.23 | 1.23 |
| #54251 | fec-treadmill | 99.67 | 6.88 | 0.62 | 0.83 |
| #53252 | power-torque | 99.33 | 8.73 | 0.62 | 0.62 |
| #54252 | power-torque-freq | 99.17 | 5.00 | 0.83 | 1.04 |
| #53253 | sdm | 99.17 | 8.61 | 1.24 | 1.04 |
| #54253 | radar | 99.34 | 9.45 | 0.73 | 1.35 |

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

## Commands

Every child command is in `summary.json` under `records[].commands`; to repeat the whole run:

```
python tools/ant_compare.py --rig tools\compare_rigs\2026-12-07-l15-check.toml
```
