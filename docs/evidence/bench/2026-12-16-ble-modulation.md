# ANT frames with BLE's modulation, 2026-12-16

Checked by: nothing re-runs this record. The option has unit tests
(`radiant.backend`, and `radiant.backend.nrf_1mbit` with it off); the on-air comparison needs the bench and the
bench-only code on branch `wip/ble1m-tx`. Raw logs:
[`archive/benchmarks/2026-12-16-ble-modulation/`](../../../archive/benchmarks/2026-12-16-ble-modulation/).

The question: do stock ANT+ receivers decode an ANT frame sent with the nRF
radio in `Ble_1Mbit` (±250 kHz deviation) as well as today's `Nrf_1Mbit`
(±160–170 kHz)? And can a PB-03F (PHY6222) send one that they decode?

## In short

- **`Ble_1Mbit` is not worse. It is better, by about 3 dB, on every receiver
  tried.** The Garmin USB-m stick needed 3.35 dB less power for the same loss
  with the Feather sending, and 3.65 dB less with the nRF54L15 DK sending.
  Our own receivers needed 2.5 to 2.9 dB less.
- **The gain is in the demodulator, not in power.** Received signal strength
  was the same in both modes to within 0.6 dB.
- **Nothing else changed:** strong-signal loss, acknowledged data both ways,
  bursts, and arrival time all stayed within the limits set before the run.
  A heart-rate display stayed steady near and far.
- **A PB-03F sends ANT frames that a Garmin stick and an nRF board both
  track.** Over 10 minutes the stick heard 2432 of 2436 messages and the nRF52
  DK all 2437, every value right. No BLE header, no whitening and no hardware
  CRC were needed.
- The option `CONFIG_RADIANT_NRF_TX_BLE_1MBIT` went to master default off.
  [ADR 0032](../../decisions.md#adr-0032) made it the default on 2026-12-24, after
  [more runs](2026-12-24-ble-default.md).

## Pass limits, set before the run

| Measure | Limit | Result |
|---|---|---|
| Garmin power for 5 % loss above the floor | `Ble_1Mbit` no more than 1 dB worse (upper end of the interval) | **3.35 dB better** [2.80, 3.96]; 3.65 dB better [1.91, 5.37] with the L15 sending |
| Strong-signal loss | within 0.5 points | 1.85 points lower [-3.73, +0.37]; 1.30 lower [-2.50, +0.01] |
| Acknowledged data failures | within 5 points | -0.1 [-2.6, +2.3] forward; -2.7 [-4.9, -0.5] back |
| Arrival time | shift no more than 5 µs | -0.12 ± 0.36 µs and +0.05 ± 0.36 µs |
| Display | steady | steady near and far |

## Method

**Frame-by-frame A/B.** A heart-rate master shuffles 12 conditions, both
modes at +4, 0, -8, -12, -16 and -20 dBm, in a seeded order the analysis
script repeats. Each frame carries its own condition, and the backend reads
it from the frame as it sends, so the label cannot disagree with what was
sent. Both modes share one receiver, one lock and one minute of room noise.

**Analysis.** One logistic loss curve per receiver, with a shared floor and
slope and a shift in dB between the modes. Intervals come from resampling
whole 30-second blocks. Runs of 12 or more misses are a lost lock and are
left out (none in the main runs, 47 frames in step 3).

**Control.** A 12-minute run that sent both halves in `Nrf_1Mbit` reported
+0.08 dB [-0.86, +0.94] on the Garmin, +0.34 [-3.58, +3.50] on the L15 and
+1.68 [-0.31, +3.43] on the nRF52 DK. The method does not invent a shift.

**Placement.** The Garmin's 5 % point had to fall between 0 and -16 dBm. A
3-minute check put it at -4.0 dBm (Feather sending) and -2.2 dBm (L15
sending).

## Results

### Broadcast, Feather sending, 40 min (813 frames a condition)

| Receiver | `Nrf_1Mbit` 5 % point | `Ble_1Mbit` needs | Strong-signal loss, Ble − Nrf |
|---|---:|---:|---:|
| Garmin USB-m | -4.2 dBm | **-3.35 dB** [-3.96, -2.80] | -1.85 points [-3.73, +0.37] |
| nRF54L15 DK | -18.4 dBm | -2.86 dB [-5.23, -1.21] | 0.00 |
| nRF52 DK | -17.0 dBm | -2.93 dB [-4.80, -1.63] | -0.06 [-0.19, 0.00] |

Loss by power on the Garmin, in percent:

| dBm | +4 | 0 | -8 | -12 | -16 | -20 |
|---|---:|---:|---:|---:|---:|---:|
| `Nrf_1Mbit` | 6.9 | 8.9 | 17.5 | 28.6 | 49.0 | 69.8 |
| `Ble_1Mbit` | 4.3 | 7.8 | 11.8 | 16.0 | 32.1 | 53.8 |

Mean RSSI at the nRF54L15 DK, same power, differed by 0.1 to 0.3 dB between
modes; at the nRF52 DK by 0.1 to 0.6 dB.

### Broadcast, nRF54L15 DK sending, 40 min (809 frames a condition)

| Receiver | `Nrf_1Mbit` 5 % point | `Ble_1Mbit` needs | Strong-signal loss, Ble − Nrf |
|---|---:|---:|---:|
| Garmin USB-m | +1.3 dBm | **-3.65 dB** [-5.37, -1.91] | -1.30 points [-2.50, +0.01] |
| nRF52 DK | -19.9 dBm | -2.48 dB [-4.24, -1.18] | -0.12 [-0.31, 0.00] |

### Acknowledged data with the Garmin, +4 and 0 dBm, 12.5 min each

| Direction | `Nrf_1Mbit` failed | `Ble_1Mbit` failed | Difference |
|---|---:|---:|---:|
| Feather to Garmin | 209 of 1527 (13.7 %) | 207 of 1527 (13.6 %) | -0.1 points [-2.6, +2.3] |
| Garmin to Feather | 45 of 727 (6.2 %) | 25 of 719 (3.5 %) | -2.7 points [-4.9, -0.5] |

Each exchange in the second direction takes two slots, so it has about 720
attempts a mode, not 1500. No acknowledgement was attributed to the wrong
slot.

### Bursts, nRF54L15 DK master, Garmin slave, 100 bursts of 8

| Leg | Image | Failed | Whole at the slave |
|---|---|---:|---:|
| A1 | option off | 2 | 98 |
| B | option on | 1 | 99 |
| A2 | option off | 3 | 98 |

No broken bursts or sequence gaps.

### Display

The nRF54L15 DK ran `hr_transmitter` with the option on. The owner paired an
Edge or watch to it: steady at 120 bpm near the board and at a distance close
to dropping out.

## PB-03F

Test firmware written for this bench and built against the pvvx/THB2 SDK
outside the repository (vendor code stays out). Image SHA-256
`f9004751…91da724`. Flash backed up twice first, both reads
`e6047ee7…3abad86ca`. The chip reports `6222M005`; the link review called it a
PHY6252.

**Frame layout.** The packet engine's fixed-length mode with no header and
CRC off, sync word `A6 C5 34 12`, body and a software CRC. A raw sniffer on
the nRF54L15 DK (`archive/spikes/raw_sniff` on the branch) matched both bit
orders and both byte orders at once, 40 frames each:

| Bits reversed | Sync packed low byte first | Seen as |
|---|---|---|
| yes | yes | `78 01 0A 00 01 02 03 04 05 06 07 1B 12`: **the frame, CRC right** |
| yes | no | the frame, only under the byte-swapped sync |
| no | either | bit-reversed bytes |

- **Whitening** is off when the seed register is 0.
- **Preamble:** one byte, the same as a normal ANT frame.
- **After the CRC** the chip sends about two more bytes (`FF FC`), about
  16 µs. Receivers stop at the CRC; the cause was not looked into.

**Tracking, 10 min.** The PB-03F sent heart-rate pages as device 21183
(checked with `tools/ant_identity.py check`) every 8070/32768 s. Its timer
runs off the 16 MHz crystal. An nRF54L15 DK with the option on sent device
12345 in the same window. Their slots stayed 54–81 ms apart.

| Receiver | PB-03F | nRF54L15 DK, `Ble_1Mbit` |
|---|---:|---:|
| Garmin USB-m | 2432 of 2436 (0.16 %) | 2268 of 2435 (6.86 %) |
| nRF52 DK | 2437 of 2437 | 2437 of 2437 |

Heart rate, beat count, beat times and background pages 2 and 3 were right
in every message on both receivers. The PB-03F timed every transmit within
4 µs of its schedule (none late).

**An earlier 10-minute run is not counted.** Its second channel was opened
for the Feather, which was not transmitting (below). The stick lost 40 % of
the PB-03F in a fixed pattern of two misses at a time, consistent with the
stick's search on the empty channel taking radio time. The nRF52 DK lost 1
frame in the same run.

## Run order

All on 2026-12-16, one placement, boards not touched between runs:
placement (3 min), control (12 min), Feather broadcast (40 min), L15
placement (3 min), L15 broadcast (40 min), acknowledged data both ways,
bursts off/on/off, PB-03F frame layouts, PB-03F tracking (10 min, twice),
display check.

## Revisions

- Option: `a4150d63` on master (from `b2946c87`). Unit tests pass, twister
  30,589 cases in 70 scenarios. With the option off, `hr_transmitter`
  builds byte-identical to master `701a3096` on the Feather, nRF54L15 DK and
  nRF52 DK.
- Bench only, never merged, on `wip/ble1m-tx`: `393db0cb` (frame-by-frame
  hook and `archive/spikes/ble1m_tx`), `75d59f7b` and `8c68606f` (raw sniffer).

## Not checked

- **Bandwidth on an analyser.** The 500 kHz question for 15.247 is still
  simulation only.
- **Receiving in `Ble_1Mbit`.** Receive is unchanged by the option.
- **Other stock receivers.** One Garmin stick, one Edge or watch, in one room.
- **Weak-signal behaviour of the PB-03F**, or its power settings. It ran at
  one power, near the receivers.
- **PB-03F receive and the 2190 µs reply.**
- **The Feather and `hr_transmitter`.** The Feather sent nothing with
  `hr_transmitter`, with the option on or off, so the PB-03F was compared
  with the nRF54L15 DK instead. The option is not the cause; the cause is
  unknown.
