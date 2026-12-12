# 2026-12-12-xiao-coex: receivers vs Garmin

Generated 2026-12-12T18:37:11.466107+00:00. Reference: **Garmin** (usb:006).

**Verdict tally:** Inconclusive 1

## Devices

| device | address | stack | part | version | channels/networks |
|---|---|---|---|---|---|
| Garmin | `usb:006` | reference | - | - | -/- |
| XIAO | `port:COM13` | radiant | nrf54lm20a | - | -/- |
| Feather | `usb:755972D7183A6183` | radiant | nrf52840 | - | -/- |

## Placement

```toml

[placement]
notes = "Desk bench, nothing moved between legs. Feather, Garmin and the XIAO on PC USB. Distances not measured; the 0 values below are placeholders, not measurements."

[placement.positions]
Feather = "PC USB, fixed for all legs (transmitter)"
Garmin = "PC USB (reference)"
XIAO = "PC USB through its SAMD11 (DUT)"

[placement.distances_cm]
Feather-Garmin = 0
Feather-XIAO = 0
```

## Verdicts

| round | metric | receiver | verdict | detail |
|---|---|---|---|---|
| T | loss | XIAO | **Inconclusive** | a figure is missing |

## Round T - transmitter(s): Feather

### loss, % per window

| receiver | W1 | W2 |
|---|---|---|
| Garmin | 0.33 | 0.33 |
| XIAO | - | - |

### window warnings

- loss 1: XIAO: no json written - see log
- loss 1: XIAO: no JSON written
- loss 2: XIAO: no json written - see log
- loss 2: XIAO: no JSON written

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
- The transmitter is ant_sim.py on the Feather (EVENT_TX-paced host master), not a sensor's own firmware.
- No room is quiet here (bench-gates-at-current-room): only the DUT-minus-reference gap in one window carries weight.
- No second radiant receiver: the Pro Micro was not on the bench on 2026-12-12, so the Garmin is the only control.
- Nothing is bound on the XIAO in any leg and Discovery is off (see the leg README).
- XIAO attach over UART, not USB: excluded from the usb phase, and their receive path includes a UART rather than the USB stack a real dongle has.
- RSSI is not comparable across chip families (each reports on its own calibration); it is shown, never judged.
- Some loss figures are wall-clock (received radio messages against the window's slot count), not the transmitter's event counter: ant_verify withholds 'loss (exact)' once the counter stands still even once, and the DK master occasionally re-sends its previous buffer when a host refill misses a slot. That repeat lands on every receiver in the window alike, so the receiver-minus-reference gap is unaffected; the absolute figures assume the transmitter's crystal is exact.

## Commands

Every child command is in `summary.json` under `records[].commands`; to repeat the whole run:

```
python tools/ant_compare.py --rig tools\compare_rigs\2026-12-12-xiao-coex.toml
```
