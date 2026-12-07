# 2026-12-06-marketing: receivers vs Garmin

Generated 2026-12-07T16:26:59.887820+00:00. Reference: **Garmin** (usb:006).

**Verdict tally:** Better 9, Equal 8, Inconclusive 4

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
notes = "Triangle: nRF52840 Dongle at the apex, 54L15 DK and 5340 DK 30 cm from it on either side and 50 cm from each other. Garmin USB-m in the adjacent USB port to the Dongle (side by side). Pro Micro 15 cm from the Dongle, roughly centred on the line between the two DKs."
photo = ""

[placement.positions]
Garmin = "adjacent USB port to the Dongle (apex of the triangle)"
ProMicro = "on the 54L15-5340 line, about mid-way, 15 cm from the Dongle"
Dongle = "apex of the triangle"
5340 = "triangle corner, 30 cm from the Dongle, 50 cm from the 54L15"
54L15 = "triangle corner, 30 cm from the Dongle, 50 cm from the 5340"

[placement.distances_cm]
5340-Garmin = 30
5340-ProMicro = 25
5340-Dongle = 30
54L15-Garmin = 30
54L15-ProMicro = 25
54L15-Dongle = 30
5340-54L15 = 50
ProMicro-Dongle = 15

[placement.room]
notes = "Wahoo Kickr offline (owner, at the sitting). Foreign masters: see the scan window's non-sim devices."
```

## Verdicts

| round | metric | receiver | verdict | detail |
|---|---|---|---|---|
| A | loss | ProMicro | **Equal** | 0.17 % [0.05, 0.60] vs reference 0.25 % [0.08, 0.73] |
| A | loss | Dongle | **Equal** | 0.00 % [0.00, 0.32] vs reference 0.25 % [0.08, 0.73] |
| A | loss | 54L15 | **Inconclusive** | 0.83 % [0.45, 1.53] vs reference 0.25 % [0.08, 0.73]; the interval straddles the 0.5 pp margin |
| A | ladder | ProMicro | **Inconclusive** | the reference's ladder is not monotone: -20 dBm loses 1.25 %, at or under the 5 % target, below the -16 dBm rung that crossed it (5.81 %) |
| A | ladder | Dongle | **Inconclusive** | the reference's ladder is not monotone: -20 dBm loses 1.25 %, at or under the 5 % target, below the -16 dBm rung that crossed it (5.81 %) |
| A | ladder | 54L15 | **Inconclusive** | the receiver's ladder is not monotone: -20 dBm loses 2.92 %, at or under the 5 % target, below the -16 dBm rung that crossed it (9.17 %) |
| B | loss | ProMicro | **Equal** | 0.08 % [0.01, 0.47] vs reference 0.08 % [0.01, 0.47] |
| B | loss | Dongle | **Equal** | 0.08 % [0.01, 0.47] vs reference 0.08 % [0.01, 0.47] |
| B | loss | 5340 | **Equal** | 0.08 % [0.01, 0.47] vs reference 0.08 % [0.01, 0.47] |
| B | acked | ProMicro | **Better** | 0.12 % [0.02, 0.67] vs reference 2.98 % [2.01, 4.40] |
| B | acked | Dongle | **Equal** | 1.19 % [0.65, 2.18] vs reference 2.98 % [2.01, 4.40] |
| C | acquire | ProMicro | **Equal** | median 0.18 s (IQR 0.07-0.22, 0 miss) vs reference 0.09 s (IQR 0.03-0.20, 0 miss) |
| C | acquire | Dongle | **Equal** | median 0.16 s (IQR 0.05-0.22, 0 miss) vs reference 0.09 s (IQR 0.03-0.20, 0 miss) |
| C | loss (ramp 4) | ProMicro | **Better** | 0.74 % [0.54, 1.03] vs reference 3.41 % [2.94, 3.96] |
| C | loss (ramp 4) | Dongle | **Better** | 0.74 % [0.54, 1.03] vs reference 3.41 % [2.94, 3.96] |
| C | loss (ramp 8) | ProMicro | **Better** | 4.16 % [3.80, 4.55] vs reference 10.65 % [10.08, 11.25] (window warnings present - see below) |
| C | loss (ramp 8) | Dongle | **Better** | 4.00 % [3.65, 4.38] vs reference 10.65 % [10.08, 11.25] (window warnings present - see below) |
| C | scan | ProMicro | **Better** | 31.65/s, 8/8 heard on every open vs reference 23.44/s, 2/8 |
| C | scan | Dongle | **Better** | 31.64/s, 8/8 heard on every open vs reference 23.44/s, 2/8 |
| - | usb | ProMicro | **Better** | p50 0.351 ms / p99 0.612 ms vs reference p50 0.618 / p99 0.823 |
| - | usb | Dongle | **Better** | p50 0.354 ms / p99 0.509 ms vs reference p50 0.618 / p99 0.823 |

## Round A - transmitter(s): 5340

### loss, % per window

| receiver | W1 |
|---|---|
| Garmin | 0.25 |
| ProMicro | 0.17 |
| Dongle | 0.00 |
| 54L15 | 0.83 |

**Ladder precheck** (-20 and -40 dBm): full ladder run - at -40 dBm: Garmin 54.36 %, ProMicro 100.00 %, Dongle 15.00 %, 54L15 91.36 % (threshold 5.0 %)

### sensitivity knee (5 % loss)

| receiver | knee TX dBm | knee at RX dBm | dial | note |
|---|---|---|---|---|
| Garmin | -15.35 | - | ok | interpolated between the two rungs that bracket it |
| ProMicro | -20.34 | -71.8 | ok | interpolated between the two rungs that bracket it; the bracket is 20 dB wide, which is most of what this number is made of - use --rungs fine for a tighter one |
| Dongle | -28.89 | -62.4 | ok | interpolated between the two rungs that bracket it; the bracket is 20 dB wide, which is most of what this number is made of - use --rungs fine for a tighter one |
| 54L15 | -12.36 | -64.4 | ok | interpolated between the two rungs that bracket it |

## Round B - transmitter(s): 54L15

### loss, % per window

| receiver | W1 |
|---|---|
| Garmin | 0.08 |
| ProMicro | 0.08 |
| Dongle | 0.08 |
| 5340 | 0.08 |

### acknowledged transfers (receiver as originator)

| receiver | sent | completed | failed | peer received | blocks | errors |
|---|---|---|---|---|---|---|
| Garmin | 805 | 781 | 24 | 802 | 3 | 0 |
| ProMicro | 840 | 839 | 1 | 839 | 3 | 0 |
| Dongle | 839 | 829 | 10 | 830 | 3 | 0 |

## Round C - transmitter(s): 5340, 54L15

### acquisition, time to first packet (s)

| receiver | median | Q1 | Q3 | acquired | misses |
|---|---|---|---|---|---|
| Garmin | 0.09 | 0.03 | 0.20 | 20/20 | 0 |
| ProMicro | 0.18 | 0.07 | 0.22 | 20/20 | 0 |
| Dongle | 0.16 | 0.05 | 0.22 | 20/20 | 0 |

### loss vs sensor count, % (one window each)

| receiver | 4 sensors | 8 sensors | 16 sensors |
|---|---|---|---|
| Garmin | 3.41 | 10.65 | not supported (8-channel limit) |
| ProMicro | 0.74 | 4.16 | 2.61 |
| Dongle | 0.74 | 4.00 | 2.55 |

### 4 sensors: receiver loss % beside transmitter sent % (information only)

Sent % is the transmitter's EVENT_TX count over its expected slots: a slot it skipped is lost on every receiver.

| sensor | profile | transmitter sent % | Garmin loss % | ProMicro loss % | Dongle loss % |
|---|---|---|---|---|---|
| #53250 | power | 99.92 | 2.83 | 0.33 | 0.25 |
| #54250 | csc | 98.88 | 4.04 | 1.15 | 1.23 |
| #53251 | heart-rate | 98.81 | 4.02 | 1.39 | 1.15 |
| #54251 | fec-treadmill | 100.00 | 2.75 | 0.08 | 0.33 |

### 8 sensors: receiver loss % beside transmitter sent % (information only)

Sent % is the transmitter's EVENT_TX count over its expected slots: a slot it skipped is lost on every receiver.

| sensor | profile | transmitter sent % | Garmin loss % | ProMicro loss % | Dongle loss % |
|---|---|---|---|---|---|
| #53250 | power | 99.32 | 5.41 | 1.33 | 0.83 |
| #54250 | csc | 99.55 | 8.33 | 0.82 | 1.15 |
| #53251 | heart-rate | 99.33 | 7.96 | 0.99 | 0.57 |
| #54251 | fec-treadmill | 99.32 | 7.92 | 1.42 | 1.75 |
| #53252 | power-torque | 99.47 | 7.60 | 1.17 | 0.67 |
| #54252 | power-torque-freq | 99.55 | 5.58 | 0.75 | 0.58 |
| #53253 | sdm | 99.40 | 9.73 | 1.82 | 0.75 |
| #54253 | radar | 86.63 | 21.67 | 14.58 | 14.88 |

### 16 sensors: receiver loss % beside transmitter sent % (information only)

Sent % is the transmitter's EVENT_TX count over its expected slots: a slot it skipped is lost on every receiver.

| sensor | profile | transmitter sent % | ProMicro loss % | Dongle loss % |
|---|---|---|---|---|
| #53250 | power | 98.64 | 2.17 | 1.58 |
| #54250 | csc | 98.80 | 1.89 | 2.56 |
| #53251 | heart-rate | 98.21 | 2.63 | 1.97 |
| #54251 | fec-treadmill | 98.86 | 1.33 | 2.08 |
| #53252 | power-torque | 98.64 | 2.00 | 1.58 |
| #54252 | power-torque-freq | 99.17 | 1.25 | 1.50 |
| #53253 | sdm | 98.34 | 3.15 | 2.07 |
| #54253 | radar | 96.60 | 4.24 | 5.03 |
| #53254 | csc | 98.28 | 2.96 | 2.22 |
| #54254 | power | 99.02 | 1.33 | 1.67 |
| #53255 | fec-treadmill | 98.11 | 3.25 | 2.50 |
| #54255 | heart-rate | 98.73 | 2.05 | 2.55 |
| #53256 | power-torque-freq | 98.49 | 2.58 | 1.83 |
| #54256 | power-torque | 99.17 | 1.16 | 2.00 |
| #53257 | radar | 96.22 | 4.69 | 3.91 |
| #54257 | sdm | 98.80 | 1.41 | 1.99 |

### background scan (ant_scan_rate)

| receiver | sightings/s (all) | sightings/s (round's sims) | sims heard | heard on every open | opens |
|---|---|---|---|---|---|
| Garmin | 23.44 | 23.44 | 8/8 | 2 | 67 |
| ProMicro | 31.65 | 31.65 | 8/8 | 8 | 67 |
| Dongle | 31.64 | 31.64 | 8/8 | 8 | 67 |

### window warnings

- ramp 8: 5340: ant_sim rc 1
- ramp 8: 5340: 15 messages on the wall-clock fallback (pacing guessed)
- ramp 8: 54L15: ant_sim rc 1
- ramp 8: 54L15: 78 messages on the wall-clock fallback (pacing guessed)
- ramp 16: 5340: ant_sim rc 1
- ramp 16: 5340: 121 messages on the wall-clock fallback (pacing guessed)
- ramp 16: 54L15: ant_sim rc 1
- ramp 16: 54L15: 74 messages on the wall-clock fallback (pacing guessed)
- scan 1: 5340: ant_sim rc 1
- scan 1: 5340: 13 messages on the wall-clock fallback (pacing guessed)
- scan 1: 54L15: ant_sim rc 1
- scan 1: 54L15: 9 messages on the wall-clock fallback (pacing guessed)

## USB round trip

| receiver | p50 ms | p90 ms | p99 ms | max ms | timeouts | msg/s |
|---|---|---|---|---|---|---|
| Garmin | 0.618 | 0.664 | 0.823 | 1.272 | 0 | 2012 |
| ProMicro | 0.351 | 0.410 | 0.612 | 1.759 | 0 | 2870 |
| Dongle | 0.354 | 0.406 | 0.509 | 0.705 | 0 | 2914 |

## Regression vs 2026-11-14-rerun

Baseline: `archive\benchmarks\2026-11-14-garmin-compare\summary.json`. Each figure is the receiver's gap to the reference measured in the same window, now against then; absolute figures are never compared across sittings. A flag is not a verdict: re-run that window once and check it against a second receiver in the same window before calling it firmware.

**Flags: 1**

| round | metric | receiver | gap now | gap then | change | flag | note |
|---|---|---|---|---|---|---|---|
| A | loss | 54L15 | +0.58 pp [-0.03, +1.30] (0.83 vs 0.25 %) | -0.71 pp [-1.16, -0.33] (0.12 vs 0.83 %) | +1.29 pp | **FLAG** |  |
| A | loss | Dongle | -0.25 pp [-0.73, +0.11] (0.00 vs 0.25 %) | +2.49 pp [+1.71, +3.34] (3.33 vs 0.83 %) | -2.74 pp | - |  |
| A | loss | ProMicro | -0.08 pp [-0.58, +0.38] (0.17 vs 0.25 %) | -0.79 pp [-1.24, -0.44] (0.04 vs 0.83 %) | +0.71 pp | - |  |
| B | loss | 5340 | +0.00 pp [-0.39, +0.39] (0.08 vs 0.08 %) | -0.17 pp [-0.50, +0.14] (0.17 vs 0.33 %) | +0.17 pp | - |  |
| B | loss | Dongle | +0.00 pp [-0.39, +0.39] (0.08 vs 0.08 %) | -0.04 pp [-0.40, +0.31] (0.29 vs 0.33 %) | +0.04 pp | - |  |
| B | loss | ProMicro | +0.00 pp [-0.39, +0.39] (0.08 vs 0.08 %) | -0.12 pp [-0.47, +0.20] (0.21 vs 0.33 %) | +0.12 pp | - |  |
| B | acked | ProMicro | -2.86 pp [-4.28, -1.75] (0.12 vs 2.98 %) | -4.17 pp [-10.93, +2.26] (4.17 vs 8.33 %) | +1.30 pp (intervals overlap) | - |  |
| B | acked | Dongle | -1.79 pp [-3.31, -0.40] (1.19 vs 2.98 %) | -6.67 pp [-13.11, -1.04] (1.67 vs 8.33 %) | +4.88 pp (intervals overlap) | - |  |
| C | loss (ramp 4) | Dongle | -2.67 pp [-3.26, -2.11] (0.74 vs 3.41 %) | -1.36 pp [-1.86, -0.86] (2.56 vs 3.92 %) | -1.31 pp | - | compared with loss (multi, pooled) (same sensors, same split) |
| C | loss (ramp 4) | ProMicro | -2.67 pp [-3.26, -2.12] (0.74 vs 3.41 %) | -3.12 pp [-3.56, -2.71] (0.80 vs 3.92 %) | +0.45 pp | - | compared with loss (multi, pooled) (same sensors, same split) |
| C | acquire | ProMicro | +0.09 s (0.18 vs 0.09 s) | -0.01 s (0.09 vs 0.10 s) | +0.10 s | - |  |
| C | acquire | Dongle | +0.08 s (0.16 vs 0.09 s) | +0.06 s (0.16 vs 0.10 s) | +0.02 s | - |  |
| C | scan | ProMicro | x1.35 (31.7 vs 23.4/s) | x1.09 (31.8 vs 29.2/s) | x1.24 relative | - |  |
| C | scan | Dongle | x1.35 (31.6 vs 23.4/s) | x1.06 (31.0 vs 29.2/s) | x1.27 relative | - |  |
| - | usb | ProMicro | x0.57 (0.351 vs 0.618 ms) | x0.58 (0.340 vs 0.587 ms) | x0.98 relative | - |  |
| - | usb | Dongle | x0.57 (0.354 vs 0.618 ms) | x0.63 (0.370 vs 0.587 ms) | x0.91 relative | - |  |

- rate: loss / acked failure: the gap to the reference grew by more than 1 pp AND the two gaps' 95 % intervals (Newcombe, from Wilson) do not overlap
- acquire: acquisition median gap to the reference grew by > 0.25 s
- usb: USB p50 relative to the reference grew by > 10 %
- scan: scan sightings/s relative to the reference fell by > 15 %

Not compared (no baseline figure): C loss (ramp 8) Dongle: no baseline figure; C loss (ramp 8) ProMicro: no baseline figure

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
- Third run after 2026-11-07 and 2026-11-14; ~780 commits since 699e884. The Pro Micro and both DKs run b7462e72; the nRF52840 Dongle runs f7ad680f, whose firmware source differs from b7462e72 only in comments and doc paths.
- The 16-sensor ramp window has no Garmin figure by design: the Garmin USB-m has 8 channels.
- The nRF5340 network core transmits at 0 dBm at most (no positive TXPOWER setting in silicon), up to 8 dB below the other parts - its rounds sit lower on the link budget.
- 5340, 54L15 attach over UART, not USB: excluded from the usb phase, and their receive path includes a UART rather than the USB stack a real dongle has.
- RSSI is not comparable across chip families (each reports on its own calibration); it is shown, never judged.
- Some loss figures are wall-clock (received radio messages against the window's slot count), not the transmitter's event counter: ant_verify withholds 'loss (exact)' once the counter stands still even once, and the DK master occasionally re-sends its previous buffer when a host refill misses a slot. That repeat lands on every receiver in the window alike, so the receiver-minus-reference gap is unaffected; the absolute figures assume the transmitter's crystal is exact.

## Commands

Every child command is in `summary.json` under `records[].commands`; to repeat the whole run:

```
python tools/ant_compare.py --rig tools\compare_rigs\2026-12-06-marketing.toml
```
