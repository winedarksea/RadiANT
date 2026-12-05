# 2026-12-05-coex: receivers vs Garmin

Generated 2026-12-05T19:55:24.191390+00:00. Reference: **Garmin** (usb:006).

**Verdict tally:** Equal 1, Inconclusive 1

## Devices

| device | address | stack | part | version | channels/networks |
|---|---|---|---|---|---|
| Garmin | `usb:006` | reference | - | - | -/- |
| ProMicro | `usb:EE6986854FD72803` | radiant | nrf52840 | - | -/- |
| L15 | `port:COM10` | radiant | nrf54l15 | - | -/- |
| Feather | `usb:755972D7183A6183` | radiant | nrf52840 | - | -/- |

## Placement

```toml

[placement]
notes = "Desk bench as on 2026-12-05 morning; nothing moved between legs. Feather, Pro Micro and Garmin on PC USB; L15 DK on PC USB (J-Link OB)."

[placement.positions]
Feather = "PC USB, fixed for all legs (transmitter)"
Garmin = "PC USB (reference)"
ProMicro = "PC USB (second radiant receiver, control)"
L15 = "DK on the desk, PC USB (DUT)"

[placement.distances_cm]
Feather-Garmin = 0
Feather-ProMicro = 0
Feather-L15 = 0
```

## Verdicts

| round | metric | receiver | verdict | detail |
|---|---|---|---|---|
| T | loss | ProMicro | **Equal** | 0.08 % [0.01, 0.47] vs reference 0.42 % [0.18, 0.97] |
| T | loss | L15 | **Inconclusive** | 0.67 % [0.34, 1.31] vs reference 0.42 % [0.18, 0.97]; the interval straddles the 0.5 pp margin |

## Round T - transmitter(s): Feather

### loss, % per window

| receiver | W1 | W2 |
|---|---|---|
| Garmin | 0.50 | 0.33 |
| ProMicro | 0.00 | 0.17 |
| L15 | 1.00 | 0.33 |

## Decision rules (pre-registered)

- **loss**: Wilson 95 % CI on exact loss. Equal: RadiANT upper CI <= reference point + 0.5 pp. Better: RadiANT upper CI < reference lower CI. Worse: RadiANT lower CI > reference point + 0.5 pp.
- **acquire**: Median time to first packet over the cycles. Equal: <= reference median + 0.25 s. Better: lower median AND RadiANT Q3 < reference Q1. Worse: > reference median + 0.25 s.
- **ladder**: 5 %-loss TX power. Equal: within 1 dB (the ab_gates repeatability limit). Better: more than 1 dB lower. Worse: more than 1 dB higher. Inconclusive if either dial check failed or either ladder never reached its knee.
- **acked**: Wilson 95 % CI on the acknowledged-transfer failure rate (sent - completed), the loss rule applied unchanged.
- **usb**: ant_bench round-trip latency. Equal: median <= reference median x 1.1. Better: lower median AND lower p99. Worse: median > reference median x 1.1.

## Caveats

- Every figure is for this fixed placement: antenna and position are part of each result until a swap round separates them.
- The transmitter is ant_sim.py on the Feather (EVENT_TX-paced host master), not a sensor's own firmware.
- No room is quiet here (bench-gates-at-current-room): only the DUT-minus-reference gap in one window carries weight.
- Ambient trainer #52233 and HR #8265: same state in every leg (see the leg README); nothing is bound on the L15 in any leg.
- The 'sub' leg's subscription carries only endpoint 2 OnOff and keep-alive reports (max interval 10 s): light Thread traffic.
- L15 attach over UART, not USB: excluded from the usb phase, and their receive path includes a UART rather than the USB stack a real dongle has.
- RSSI is not comparable across chip families (each reports on its own calibration); it is shown, never judged.
- Some loss figures are wall-clock (received radio messages against the window's slot count), not the transmitter's event counter: ant_verify withholds 'loss (exact)' once the counter stands still even once, and the DK master occasionally re-sends its previous buffer when a host refill misses a slot. That repeat lands on every receiver in the window alike, so the receiver-minus-reference gap is unaffected; the absolute figures assume the transmitter's crystal is exact.

## Commands

Every child command is in `summary.json` under `records[].commands`; to repeat the whole run:

```
python tools/ant_compare.py --rig tools\compare_rigs\2026-12-05-coex.toml
```
