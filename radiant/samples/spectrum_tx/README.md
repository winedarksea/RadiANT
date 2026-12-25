# spectrum_tx: ANT frames back to back, for a spectrum analyser

A test image, not a product. It sends ordinary ANT broadcasts one after
another so that a low-cost analyser can see the spectrum of RadiANT's frames.
It is the source for the measurement in
[docs/radiant-link-review.md](../../../docs/radiant-link-review.md), "Measure it
with a low-cost analyser": does a RadiANT frame sent in BLE's modulation
(`CONFIG_RADIANT_NRF_TX_BLE_1MBIT=y`, the default) occupy the same spectrum as
BLE, and how does the nRF RADIO's own `Nrf_1Mbit` mode (`=n`) differ?

Each frame is a broadcast from device number 0x5EC7, type 0x60, transmission
type 5, control 0x0A, on the ANT+ network address. Any ANT stick can open a
slave on exactly this source, so the mode under measurement can be checked to
still be ANT.

## Build

Two rows a board, one for each modulation (`sample.yaml`). Say which one
every time: a build without the option sends in BLE's modulation
([ADR 0032](../../../docs/decisions.md#adr-0032)), not in the narrow one.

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
| `stats [reset]` | Modulation the image was built for, settings, frames sent, failed and refused, frames a second, and the RADIO's MODE register read after the last transmit (`-1 none` before the first since `start`). `tools/tinysa_compare.py` stops if the register is not the mode asked for |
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
4 or 5 dB stronger at the same place. The tool stops above -10 dBm.

**A burst can be missed, and then a strong source reads weak.** The tinySA takes
one short sample per point. With `ultra on`, its spur removal reads every point
twice and keeps the lower value. A PB-03F sends 144 µs in every 766 µs, so the two
readings are almost never both in a frame: at any distance it would read as
nothing. So:

- the tool sends `spur off`, and proves it from the time a sweep takes before it
  switches the source on. If the time does not fall below 75 % (about half is
  expected), it stops;
- `place` counts how many readings saw the source. It says "move it closer" only
  if that fits how often the source sends. Otherwise it says `CANNOT TELL`: then
  do **not** move closer.

The analyser is left as it was found: 0-5.5 GHz, automatic RBW and spur removal,
running, attenuation automatic or 0. The console does not tell whether 0 dB is
automatic; the tool finds out by asking for automatic, which starts at 30 dB only
if it was manual.

```sh
T="python tools/tinysa_compare.py"
O="--sa COM19 --out build/tsa"
RT="--source radio_test:COM5"
$T place   --sa COM19 $RT --dbm -20
$T place   --sa COM19 $RT --dbm 0
$T trust   $O $RT --image build/rt_52/radio_test/zephyr/zephyr.hex
F="--source nrf-ble:COM8 --name feather --image build/st_fb/spectrum_tx/zephyr/zephyr.uf2"
$T place   --sa COM19 --source nrf-ble:COM8 --dbm -20
$T place   --sa COM19 --source nrf-ble:COM8 --dbm 0
$T measure $O $F --dbm 0
$T measure $O $F --dbm 4
$T measure $O --source nrf-narrow:COM8 --name feather_narrow --ref feather_0dBm \
    --image build/st_fn/spectrum_tx/zephyr/zephyr.uf2
P="--source pb03f:COM18 --name pb03f --image build/pb_spec/spectrum_tx.elf"
$T place   --sa COM19 --source pb03f:COM18 --dbm 0
$T measure $O $P --dbm 0
$T measure $O $P --dbm 5
$T report  --out build/tsa --expect feather_0dBm,feather_4dBm,pb03f_0dBm,pb03f_5dBm
```

About how long, at the sweep times expected without spur removal: `place` 16
seconds, `trust` 6 minutes, `measure` 19 minutes for an nRF52, 26 for the PB-03F
and 15 for the narrow build.
Each command prints its own estimate.

Each trace is saved as a CSV when it finishes, so the same command carries on
after a stop. It measures again everything that a missing trace is compared with,
so that no comparison spans two sessions, between which something may have moved.
Asking for another `--sweeps` measures again too. `--image` is the file that was
put on the board. Its hash is kept, and another image needs another `--name`; the
tool cannot check what the board really runs. The background, with the
transmitter off, is swept beside every group.

`report` judges the files, and writes `summary.csv` and the plots. It exits with
0 if all passed, 1 if something failed, is missing or cannot be told, and 2 if
only the owner's rows are left. It needs matplotlib, which the NCS Python lacks,
and fails without it. `--simulate` runs any of this with no hardware.

| Step | What | Pass |
|---|---|---|
| trust | `radio_test` in BLE and nRF 1 Mbit/s, three times each, 160 sweeps | Repeats within 5 %; within 25 % of 670 and 470 kHz; nRF below 550 kHz; BLE at least 1.25 times as wide; centre within 100 kHz. If not, no bandwidth figure is used |
| conv | The sweeps used against twice as many, once per run | Within 0.5 dB and 5 % of width. If not, no bandwidth figure of the run is used |
| bw | -6 dB width, 100 kHz filter, 60 sweeps (PB-03F: 100), on RF 2, 57 and 80 | `prbs` and `hr`: at least 550 kHz and within 15 % of `ble`. The others are reported; below 500 kHz goes to the owner |
| psd | Peak in a 3 kHz filter, 5 sweeps (PB-03F: 10) | Reported against `ble`; more than 3 dB higher goes to the owner |
| edge | 2310-2400 MHz on RF 2, 2483.5-2500 MHz on RF 80, 40 sweeps | At least 20 dB below the in-band peak, and no more than 2 dB worse than `ble` |
| harm | 4909-4919 MHz on RF 57, without and with 10 dB attenuation | No more than 2 dB worse than `ble`, or not detected, or made in the analyser |

- Less than 10 dB above the background is "not detected". A width needs 20 dB.
- The harmonic: the tinySA adds its attenuation back to what it reports. With 10
  dB more, a real harmonic reads the same, one made in its own mixer reads 10 dB
  less, **and its noise reads 10 dB more**. From the two readings the tool works out
  how much can be real, allowing 1 dB on each. Only if the most that can be real is
  within the limit does it pass. If the noise hides the answer the verdict is
  `INVALID`: move the source away, or lower its power, and repeat.

**How the width is made.** A max hold of single samples is ragged, and its
outermost point 6 dB down jumps by tens of kHz from run to run. So the power is
first averaged over 100 kHz (11 points), and the outermost points 6 dB below the
peak of that are used. The average widens the lobe. A model of the bursts and the
analyser ([tools/tinysa_width_sim.py](../../../tools/tinysa_width_sim.py)) puts that
at 14 to 58 kHz where the figure is used, so a smoothed width stands for a raw one
**10 to 60 kHz narrower**, and the limits are held against the stricter end:

- 550 kHz, 1.25 times, and "no more than 15 % narrower than `ble`" use the
  smoothed width less 60 kHz (and the reference less 10);
- nRF mode "below 550 kHz" uses the smoothed width less 10 kHz.

The exception is "no more than 15 % wider than `ble`": it takes both traces to be
widened alike, so a raw ratio of up to about 1.2 can pass.

The limits themselves are unchanged. The report shows both ends, the smoothed
width, the raw outermost width and the raw width out to the first dip. `zero`,
`ones` and `alt` are a few lines that the average distorts, so their 500 kHz is held
against the raw outermost width.

What that model expects (`python tools/tinysa_width_sim.py verdicts --trials 100`),
for a Gaussian and for a steep 100 kHz filter, since the real shape is not known:

| | Gaussian | Steep |
|---|---:|---:|
| A good analyser passes `trust` | 99 % | 87 % |
| `conv` passes, nRF52 / PB-03F | 99 / 98 % | 96 / 100 % |
| BLE modulation passes `bw`, one trace, the worse payload | 99 % | 95 % |
| A raw width of 460-535 kHz passes `bw` | 0 % | 0 % |
| A raw width of 535-560 kHz passes `bw` | 0-1 % | 0 % |

So a real width just above 550 kHz is refused as well. A single failure of `trust`,
`conv` or "within 15 %" can be chance: repeat it once with `--redo`, and with twice the
`--sweeps` if it stays close. A repeat replaces the traces, so copy `--out` first
to keep the failing plots. In the model all six widths of one nRF52 run pass in
75-92 % of cases at the default sweeps and in 97-100 % with `--sweeps 120`
(27 minutes).

**First run, 2026-12-25** ([record](../../../docs/evidence/bench/2026-12-25-spectrum.md)): `trust` failed
twice on repeatability, so this analyser gave no bandwidth, and twice the sweeps did not
help. Band edges repeat only to about 4 dB, so a miss of the 2 dB limit needs a second look.
Fix the antenna: a few cm change the level by 25 dB. Without spur removal the analyser's own spurs and
images show. Those that do not depend on the source are in the background. An
image of the source itself is not, and 10 dB of attenuation does not tell it from a
real signal; the BLE reference has the same one. The background also catches
short Wi-Fi frames that spur removal used to hide, so it can be stronger than on
2026-12-24.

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

An nRF52 needs 160 µs more ahead of each frame than the nRF54L15
(`ARM_LEAD_US`), so about 2000 frames a second and 29 % are expected of it. That
comes from the code and has not been measured. The tool takes the duty cycle
from the rate that the image reports.

The PHY62xx spectrum_tx sent 1306 frames a second on RF 57, loaded into RAM
through the light in flash (2026-12-18, port/phy62xx/loader/README.md). RF 2 and
80 on that module, and `pay ble` on either, have not been checked on air yet.
