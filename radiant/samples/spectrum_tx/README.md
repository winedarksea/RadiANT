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

Two rows a board, one for each modulation (`sample.yaml`):

```sh
west build -b nrf52dk/nrf52832 radiant/samples/spectrum_tx -d build/st52
west build -b nrf52dk/nrf52832 radiant/samples/spectrum_tx -d build/st52b \
    -- -DCONFIG_RADIANT_NRF_TX_BLE_1MBIT=y
```

The same for `nrf54l15dk/nrf54l15/cpuapp` and
`adafruit_feather_nrf52840/nrf52840/uf2`. Bluetooth is off: the nRF backend
owns the RADIO.

On the PB-03F (PHY62xx), the same frames come from
[radiant/port/phy62xx/spectrum_tx](../../port/phy62xx/spectrum_tx), loaded
into RAM through the light's console loader. It has a smaller console
(`T <rf> <pattern> <count>`, `H`, `S`).

## Commands

| Command | Does |
|---|---|
| `rf <2..80>` | RF channel, 2400 + N MHz (default 57) |
| `pwr <dBm>` | Transmit power, clamped to the backend's range |
| `pay zero\|ones\|alt\|prbs\|hr` | The eight payload bytes: all 0x00, all 0xFF, 0x55, a PRBS9 stream, or a heart-rate page 4 |
| `start` / `stop` | Transmit back to back / stop |
| `stats [reset]` | Modulation, settings, frames sent, failed and refused, and frames a second |

ANT does not whiten its data, so the spectrum can depend on the bits. That
is why the payload is a setting. The address, the header and the CRC are the
rest of each frame whatever the payload.

## The BLE reference: NCS radio_test

The reference is Nordic's own `radio_test` sample in BLE 1 Mbit/s mode, sending
a modulated carrier with random data (whitening on, as BLE has it):

```sh
cd C:\ncs\v3.4.3
west build -b nrf54l15dk/nrf54l15/cpuapp nrf/samples/peripheral/radio_test -d <dir>/rt_l15
west build -b nrf52dk/nrf52832 nrf/samples/peripheral/radio_test -d <dir>/rt_52
```

Both built on NCS v3.4.3 (2026-12-18). The image is
`<dir>/rt_l15/radio_test/zephyr/zephyr.hex`. Then, on its shell:

```
data_rate ble_1Mbit
transmit_pattern pattern_random
start_channel 57
output_power pos0dBm
start_tx_modulated_carrier
```

`start_channel` is in MHz above 2400, as `rf` is here. `cancel` stops it.

## Method

The analyser is a tinySA Ultra, driven by
[tools/tinysa_compare.py](../../../tools/tinysa_compare.py). The session is
attended: the script stops and asks at each image swap.

**Keep the input safe.** The tinySA's absolute maximum is +6 dBm and it
compresses near -1 dBm. Put the source at 0 dBm through 30 dB of attenuation,
or use the antennas a metre or more apart. Above 800 MHz it needs Ultra mode,
and its sensitivity is about 10 dB worse above 2.5 GHz.

1. **Trust.** Measure the BLE reference (radio_test) and `Nrf_1Mbit`
   spectrum_tx at 100 kHz RBW. They must measure about 670 kHz and 470 kHz
   wide at -6 dB, each within 25 %. If they do not, the analyser, its RBW or
   the set-up is not measuring what we think, and no bandwidth figure below
   is kept.
2. **Bandwidth.** The -6 dB width at 100 kHz RBW, with max hold over 20
   sweeps (done on the host: the tinySA has no max-hold command), for:
   radio_test BLE, spectrum_tx `Nrf_1Mbit`, spectrum_tx `Ble_1Mbit`.
3. **Power density.** The peak at 3 kHz RBW for every payload (`pay zero`,
   `ones`, `alt`, `prbs`, `hr`) in both modulations. ANT's unwhitened payload
   can concentrate power. This shows how far.
4. **Band edges.** The carrier at RF 2 and RF 80. The margin from the lobe's
   -20 dB points to 2400 and 2483.5 MHz.
5. **Second harmonic.** Near 4.9 GHz, Ultra mode on.

```sh
python tools/tinysa_compare.py --port COM20 --out build/tinysa_run
python tools/tinysa_compare.py --simulate --out build/tinysa_sim   # no hardware
```

Each step writes a CSV and a PNG under `--out`, and the run ends with a
summary table.

**What this can and cannot show.** A $100 analyser shows whether the two
modulations occupy the same spectrum, how the payload moves the peak, and
whether the band edges and harmonic are far from the limits. It is not a
conformance test. A module certified for BLE that sends RadiANT's frames in
`Ble_1Mbit` mode still needs a test house to say it meets the rules.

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

The PHY62xx spectrum_tx has not run: it waits for the PB-03F's loader
(port/phy62xx/loader/README.md).
