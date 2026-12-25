# BLE's modulation as the nRF default, 2026-12-24

Checked by: nothing re-runs this record. The option has unit tests
(`radiant.backend`, and `radiant.backend.nrf_1mbit` with it off); the on-air runs need
the bench and the bench-only code on branch `wip/mod-1b`. Raw logs:
[`archive/benchmarks/2026-12-24-ble-default/`](../../../archive/benchmarks/2026-12-24-ble-default/).

The question: may nRF transmit ANT frames in `Ble_1Mbit` by default
([ADR 0032](../../decisions.md#adr-0032))? The
[first comparison](2026-12-16-ble-modulation.md) had one stock stick and no Bluetooth
connection.

## In short

- **Every limit passed on both stock sticks** with a Feather nRF52840, with the same
  Feather holding a Bluetooth connection, and with an nRF52 DK (nRF52832).
  `Ble_1Mbit` needed 2.1 to 3.5 dB less power for the same loss.
- **One limit took a second run.** ANT Stick 2 received too well in R2 for its power
  to be judged. It passed in the repeat, R2b.
- An Edge and a watch held a steady heart rate, by the owner's eye.
- This is two sticks, two transmitter chips and one room.

## Limits, set before the runs, for each stock stick

- **Power:** `Ble_1Mbit` needs no more than 1 dB extra for 5 % loss, at the upper end
  of the 95 % interval. It is judged only if the stick's `Nrf_1Mbit` 5 % point is
  between 0 and -16 dBm.
- **Strong-signal loss** (+4 and 0 dBm): the estimate is no more than 2 points worse.
  The interval is reported, not judged.
- **Late and denied transmits:** no more frequent than for `Nrf_1Mbit` frames in the
  same run.

## Method

The method is the [first comparison's](2026-12-16-ble-modulation.md#method): a
heart-rate master shuffles both modes at six powers, +4 to -20 dBm, frame by frame, and
one loss curve per receiver gives the shift between the modes. Intervals come from
resampling 30-second blocks. Each run lasted 12 minutes, about 244 frames a condition.
The RADIO's MODE register was read as each frame was armed and matched the schedule in
every run.

**Setup.** One ordinary room. A Garmin ANT USB-m and an ANT USB Stick 2 listened at
once. The Feather was about 1 m from them, the nRF52 DK about 0.75-0.8 m. An nRF54L15 DK
(R1) or the nRF52 DK (R2, R2b) listened too; R3 had no nRF listener. The Bluetooth
connection was to a PC, at a 40 ms interval with steady notifications, on MPSL.

**Do not compare one run's 5 % points with another's.** The sticks lay differently in
R1 and R2 than in R2b and R3.

## Results

Negative is better for `Ble_1Mbit`. Brackets are 95 % intervals.

### R1: Feather, no Bluetooth

| Stick | `Nrf_1Mbit` 5 % point | Extra power `Ble_1Mbit` needs | Strong-signal loss, Ble − Nrf |
|---|---:|---:|---:|
| Garmin USB-m | -14.4 dBm | **-2.12 dB** [-3.45, -1.15], pass | -0.41 points [-1.27, +0.40], pass |
| ANT Stick 2 | -9.0 dBm | **-2.99 dB** [-4.77, -1.34], pass | +0.21 points [-0.41, +1.00], pass |

Late and denied: 0 of 1463 in each mode, pass.

### R2: Feather with a Bluetooth connection

| Stick | `Nrf_1Mbit` 5 % point | Extra power `Ble_1Mbit` needs | Strong-signal loss, Ble − Nrf |
|---|---:|---:|---:|
| Garmin USB-m | -9.2 dBm | **-2.58 dB** [-3.56, -1.57], pass | +0.00 points [-1.00, +1.03], pass |
| ANT Stick 2 | -22.9 dBm, out of range | -2.82 dB [-14.62, +3.70], **unclear** | -0.21 points [-0.86, +0.42], pass |

Late and denied: 0 of 1464 `Nrf_1Mbit` and 0 of 1463 `Ble_1Mbit`, pass. The link was
up for 100 % of the run.

### R2b: R2 repeated, to decide Stick 2

| Stick | `Nrf_1Mbit` 5 % point | Extra power `Ble_1Mbit` needs | Strong-signal loss, Ble − Nrf |
|---|---:|---:|---:|
| ANT Stick 2 | -7.6 dBm | **-3.37 dB** [-4.05, -2.62], pass | -2.67 points [-4.47, -1.00], pass |
| Garmin USB-m, already decided | -5.0 dBm | -3.50 dB [-4.17, -2.87], pass | -3.29 points [-5.20, -1.48], pass |

Late and denied: 0 of 1463 `Nrf_1Mbit` and 0 of 1462 `Ble_1Mbit`, pass. The link was
up for 100 % of the run.

### R3: nRF52 DK, no Bluetooth

| Stick | `Nrf_1Mbit` 5 % point | Extra power `Ble_1Mbit` needs | Strong-signal loss, Ble − Nrf |
|---|---:|---:|---:|
| Garmin USB-m | -3.6 dBm | **-3.23 dB** [-3.99, -2.51], pass | -1.84 points [-4.09, +0.20], pass |
| ANT Stick 2 | -5.6 dBm | **-3.52 dB** [-4.10, -2.96], pass | -1.43 points [-3.27, +0.44], pass |

Late and denied: 0 of 1464 `Nrf_1Mbit` and 0 of 1463 `Ble_1Mbit`, pass.

### nRF receivers, not judged

The nRF54L15 DK in R1 gave -2.27 dB [-6.95, +1.41] and the nRF52 DK in R2 -1.86 dB
[-4.69, +0.57]: the same direction, but neither interval excludes zero. In R2b the
nRF52 DK heard too well to say.

### Edge and watch

At about 23:10 the owner paired an Edge and then a watch with
`radiant/samples/hr_transmitter`, default build, on the nRF52 DK (device 12345, 120 bpm).
Both read steady nearby and in the next room. This is what the owner saw; dropouts were
not counted, and `Nrf_1Mbit` was not tried beside it.

## Runs repeated, stopped or moved

- **R2 was run although Stick 2 had failed the placement check** (-23.4 dBm, against
  -9.1 dBm before R1), so its power limit could not be expected to resolve. Why it heard
  the Feather so much better was not established; boards, and a metal sheet, had been
  moved in between.
- **A first start of R2** was stopped after about 2 minutes to check R3's placement. It
  was not analysed, and no recording of it is kept.
- **R2b was fixed before it ran to decide Stick 2 only.** The Garmin had passed R2, and
  was too weak in R2b's placement check (+1.7 dBm). In the run itself it was in range.
- **R2b lasted 12 minutes, not the 40 that the plan set for a repeat.** Its interval is
  well clear of the limit.
- **R3 took six placements.** Four were too strong for at least one stick. The
  fifth met the placement rule, but its fitted loss floor was 13 % and 18 %, so the
  board was moved closer. Boards were moved on the placement figures; the placement
  logs print the shift between the modes too.
- Most placement checks lasted 1 minute, not the planned 3.

## Not tested

- **Bandwidth on an analyser.** The 500 kHz question is still simulation only.
- **Other stock receivers, and other rooms.**
- **Acknowledged data and bursts.** These runs were broadcast only; the
  [first comparison](2026-12-16-ble-modulation.md) covers both without Bluetooth.
- **The nRF52832 beside a Bluetooth connection.**
- **On air in this mode at all:** the nRF5340 network core; the nRF52810, nRF52805,
  nRF52811 and nRF52820; an nRF54L under MPSL; `CONFIG_RADIANT_NRF_LOW_POWER`.
