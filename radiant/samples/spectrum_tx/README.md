# spectrum_tx: ANT frames back to back, for a spectrum analyser

A test image, not a product. It sends ordinary ANT broadcasts one after
another so that a low-cost analyser can see the spectrum of RadiANT's frames.
It is the source for the measurement in
[docs/radiant-link-review.md](../../../docs/radiant-link-review.md), "Measure it
with a low-cost analyser": does a RadiANT frame sent in BLE's modulation
(`CONFIG_RADIANT_NRF_TX_BLE_1MBIT`) occupy the same spectrum as BLE, and how
does the nRF RADIO's own `Nrf_1Mbit` mode differ?

Each frame is a broadcast from device number 0x5EC7, type 0x60, transmission
type 5, control 0x0A, on the ANT+ network address. Any ANT stick can open a
slave on exactly this source, so the mode under measurement can be checked to
still be ANT.

## Build

Two rows a board, one for each modulation (`sample.yaml`). Say which one
every time, so a changed default cannot measure one and call it the other:

```sh
west build -b nrf52dk/nrf52832 radiant/samples/spectrum_tx -d build/st52 \
    -- -DCONFIG_RADIANT_NRF_TX_BLE_1MBIT=n
west build -b nrf52dk/nrf52832 radiant/samples/spectrum_tx -d build/st52b \
    -- -DCONFIG_RADIANT_NRF_TX_BLE_1MBIT=y
```

The same for `nrf54l15dk/nrf54l15/cpuapp` and
`adafruit_feather_nrf52840/nrf52840/uf2`. Bluetooth is off: the nRF backend
owns the RADIO.

On the PB-03F (PHY62xx), the same frames come from
[radiant/port/phy62xx/spectrum_tx](../../port/phy62xx/spectrum_tx), loaded
into RAM through the light's console loader. It has a smaller console
(`T <rf> <pattern> <count>`, `P <0|5>` for the power in dBm, `H`, `S`).

## Commands

| Command | Does |
|---|---|
| `rf <2..80>` | RF channel, 2400 + N MHz (default 57) |
| `pwr <dBm>` | Transmit power, clamped to the backend's range |
| `pay zero\|ones\|alt\|prbs\|hr` | The eight payload bytes: all 0x00, all 0xFF, 0x55, a PRBS9 stream, or a heart-rate page 4 |
| `pay ble` | The BLE reference frame, below. Only in the `Ble_1Mbit` build |
| `start` / `stop` | Transmit back to back / stop |
| `stats [reset]` | Modulation, settings, frames sent, failed and refused, and frames a second |
| `uf2` | On the Feather: reboot into the UF2 bootloader, for the next image |

ANT does not whiten its data, so the spectrum can depend on the bits. That
is why the payload is a setting. The address, the header and the CRC are the
rest of each frame whatever the payload.

## The BLE reference frame: `pay ble`

A second packet format, sent by the same radio at the same place, for the
comparison ([src/ble_ref.h](src/ble_ref.h), also in the PB-03F image). It has
BLE's advertising access address and 11 whitened bytes, a header and nine
pseudo-random bytes. It is as long as an ANT frame, 144 µs. **Its CRC is
RadiANT's 16-bit one, where BLE has 24 bits**, so it is not a valid BLE packet
and every BLE receiver drops it. An ANT stick does not hear it either.

## The trust check: NCS radio_test

Whether the analyser can be believed is checked with Nordic's own `radio_test`
sample, in BLE and in nRF 1 Mbit/s mode, sending a modulated carrier with random
data:

```sh
cd C:\ncs\v3.4.3
west build -b nrf52dk/nrf52832 nrf/samples/peripheral/radio_test -d <dir>/rt_52
west build -b nrf54l15dk/nrf54l15/cpuapp nrf/samples/peripheral/radio_test -d <dir>/rt_l15
```

Both built on NCS v3.4.3 (2026-12-18). The image is
`<dir>/rt_l15/radio_test/zephyr/zephyr.hex`. The tool sends
these on its shell, with `nrf_1Mbit` for the other mode:

```
data_rate ble_1Mbit
transmit_pattern pattern_random
start_channel 57
output_power pos0dBm
start_tx_modulated_carrier
```

`start_channel` is in MHz above 2400, as `rf` is here. `cancel` stops it.

## Method

The analyser is a tinySA Ultra, driven over USB by
[tools/tinysa_compare.py](../../../tools/tinysa_compare.py), which also drives
the source over its console. A run is one image at one power, so changing the
image is a separate step between runs, and nothing waits for a key.

**Keep the input safe.** The tinySA's absolute maximum is +6 dBm and it
compresses near -1 dBm. Make first contact at -20 dBm and a metre (the PB-03F: 0
dBm and a metre). Then, at 0 dBm, move closer until `place` says good: a peak of
-35 to -20 dBm in a 100 kHz filter. Aim for -25 or less, since the later runs are
4 or 5 dB stronger at the same place. The tool stops above -10 dBm. It sends the analyser only the
few commands it needs, always with `ultra on` (2.4 GHz needs Ultra mode), and
leaves it as it was found: 0-5.5 GHz, automatic RBW, no attenuation, running.

```sh
T="python tools/tinysa_compare.py"
O="--sa COM19 --out build/tsa"
$T place   --sa COM19 --source radio_test:COM5 --dbm -20
$T place   --sa COM19 --source radio_test:COM5 --dbm 0
$T trust   $O --source radio_test:COM5
$T measure $O --source nrf-ble:COM8 --name feather --dbm 0
$T measure $O --source nrf-ble:COM8 --name feather --dbm 4
$T measure $O --source nrf-narrow:COM8 --name feather_narrow --ref feather_0dBm
$T measure $O --source pb03f:COM18 --name pb03f --dbm 0
$T measure $O --source pb03f:COM18 --name pb03f --dbm 5
$T report  --out build/tsa --expect feather_0dBm,feather_4dBm,pb03f_0dBm,pb03f_5dBm
```

Each trace is saved as a CSV when it finishes, so the same command carries on
after a stop. The background, with the transmitter off, is swept beside every
group. `report` judges the files, and writes `summary.csv` and the plots. It
needs matplotlib, which the NCS Python lacks, and fails without it.
`--simulate` runs any of this with no hardware.

| Step | What | Pass |
|---|---|---|
| trust | `radio_test` in BLE and nRF 1 Mbit/s, three times each | Repeats within 5 %; within 25 % of 670 and 470 kHz; nRF below 550 kHz; BLE at least 1.25 times as wide; centre within 100 kHz. If not, no bandwidth figure is used |
| conv | 20 sweeps against 40, once per run | Within 0.5 dB and 5 % of width |
| bw | -6 dB width, 100 kHz filter, 20 sweeps, on RF 2, 57 and 80 | `prbs` and `hr`: at least 550 kHz and within 15 % of `ble`. The others are reported; below 500 kHz goes to the owner |
| psd | Peak in a 3 kHz filter, 3 to 5 sweeps | Reported against `ble`; more than 3 dB higher goes to the owner |
| edge | 2310-2400 MHz on RF 2, 2483.5-2500 MHz on RF 80 | At least 20 dB below the in-band peak, and no more than 2 dB worse than `ble` |
| harm | 4909-4919 MHz on RF 57, without and with 10 dB attenuation | No more than 2 dB worse than `ble`, or not detected, or made in the analyser |

- The width is between the outermost points 6 dB down. The width out to the
  first dip is kept beside it.
- Less than 10 dB above the background is "not detected". A width needs 20 dB.
- The tinySA adds its attenuation back to what it reports. With 10 dB more, a
  real harmonic therefore reads the same, and one made in its own mixer reads
  about 10 dB less. The tool calls it the analyser's own from 5 dB less.

**What this can and cannot show.** It compares ANT frames with a BLE frame from
the same radio, at the same place and power. It is not a conformance test.
Packet format, whitening and timing still differ from BLE's, and radiated levels
near restricted bands are not judged against absolute limits. A module certified
for BLE that sends RadiANT's frames in `Ble_1Mbit` mode still needs a test house
to say it meets the rules.

## Checked on air

The frames must still be ANT in every mode. On 2026-12-18 the nRF54L15 DK ran
each build, and a Garmin USB-m stick opened a 16 Hz slave on #0x5EC7 type
0x60 for 4 s per setting. The script is
`archive/benchmarks/2026-12-18-spectrum-tx/scripts/decode_check.py`, and the
logs are beside it.

| Build | RF | Payloads | Decoded per 64 slots | Payload mismatches | Frames a second |
|---|---|---|---|---|---|
| `Nrf_1Mbit` | 2, 57, 80 | zero, ones, alt, prbs, hr | 61-65 | 0 | 2993 (prbs 2949) |
| `Ble_1Mbit` | 2, 57, 80 | zero, ones, alt, prbs, hr | 60-66 | 0 | 2985 (prbs 2940) |

Every setting decoded, with the payload the board was sending. The few
missed slots (rx_fail 0-5 in 64) are this room's loss floor. At about 2990
frames a second, the transmitter is on for about 45 % of the time (a
150 µs frame every 334 µs).

The PHY62xx spectrum_tx sent 1306 frames a second on RF 57, loaded into RAM
through the light in flash (2026-12-18, port/phy62xx/loader/README.md). RF 2 and
80 on that module, and `pay ble` on either, have not been checked on air yet.
