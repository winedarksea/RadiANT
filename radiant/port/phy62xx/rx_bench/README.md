# rx_bench: how well a PB-03F receives and sends

A bench image for a PHY62xx module, loaded into RAM through the light's
console ([loader](../loader/README.md)). A reset brings the light back. It is
not a product image.

- **Receive**: RadiANT's own receive-only slave channel, with CRC repair and the
  payload check on. Each tracked window prints one line: clean, repaired,
  refused or unheard, with the bytes as they came. The receive registers can
  change from window to window.
- **Transmit**: numbered heart-rate pages with a power chosen frame by frame,
  on the schedule of `archive/spikes/ble1m_tx`.

CRC repair is in this image only. The light does not have it.

## Build and load

```sh
cmake -G Ninja -B build/pb_rx_bench -DPHY62XX_SDK_DIR=<SDK> \
      -DCMAKE_TOOLCHAIN_FILE=radiant/port/phy62xx/arm-gcc.cmake \
      radiant/port/phy62xx/rx_bench
cmake --build build/pb_rx_bench
python radiant/port/phy62xx/loader/ramload.py COM18 build/pb_rx_bench/rx_bench.elf \
      --stage2 <phy62xx_stage2.bin of the light in flash> --watch 3 --cmd regs
```

It prints `rx_bench on PHY62xx: init 0x00`, then the registers. It stays in
RAM when the port closes.

## Console

115200 baud, one command a line. Numbers are decimal or `0x` hex.

| Command | What it does |
|---|---|
| `rx <dev> <type> <tt> <period> <numbered 0\|1>` | Listen. `tt` 0 is any. `numbered` adds the sequence number and condition to each line |
| `rx stop`, `rx stat` | Stop; the counters by setting |
| `set <n> <addr> <mask> <value>` | Setting `n` (1-10) changes these bits. Only the receive bits listed in `rxb_core.h` are taken |
| `block <n> <n> ...` | The settings dealt in each shuffled block, up to 32. 0 is the default registers |
| `seed <n>`, `clear`, `regs` | The shuffle's seed; forget the settings; print the registers |
| `act run <dev> <seed> <mask> <flags>` | Transmit. Mask bit n is power n of +5, 0, -5, -10, -15, -20 dBm. Flag 1 is a null run |
| `act stop`, `act status` | As ble1m_tx's |
| `R` | Reset, back to the light |

A window's line:

```
W <n> <setting> <outcome> <t us, hex> <13 bytes or -> <rssi> <kHz off> <carrier> <repaired payload or -> [<seq> <cond>]
```

| Outcome | Meaning |
|---|---|
| `C` | clean |
| `R` | one bit repaired, and accepted |
| `X` | CRC failed, and not by one bit |
| `T`, `P` | repaired, then refused by the control byte or type, or by the payload check |
| `A`, `W` | a frame with another type byte, or outside the window |
| `U`, `N` | unheard; the window was cut short |

A search always runs on the default registers, so a setting that hears nothing
does not cost the others their channel. `LOST <n>` marks a dropped channel.

## The scripts

`strap_ab.py` records the PB-03F and a Garmin stick on the same strap, and
analyses one or more recordings:

```sh
python strap_ab.py record run1.json --pb COM18 --stick 006 --dev 8265 --seconds 600
python strap_ab.py analyse run1.json run2.json
```

One recording holds the baseline, CRC repair and the settings A/B. They are
dealt window by window, so they share the lock and the room. A setting counts
as better when dealing the same outcomes again at random, within each block,
does as well in at most 5 % of cases, shared between the settings tested. It is
kept when at least two recordings agree.

Every accepted frame is checked against the stick's frame of the same moment.
Where the stick missed the slot, the heart rate must lie between the stick's
values on either side. The exit code is 0 only when no wrong value was accepted
and none was left unchecked.

Ten minutes of a strap is about 2440 windows: with all ten settings, about 185
each, where a gain has to be about 8 points to show. So screen the settings
first on a board that can run for hours, then try the best few on the strap
with `--settings`.

`archive/spikes/ble1m_tx/b1m_pb03f.py` makes this image a receiver and a
transmitter for `b1m.py`.

## The settings to try

At most these ten ([`rx_settings.py`](rx_settings.py) has each one's source).
The published default comes from the vendor's sources; `regs` shows the chip's.

| n | Name | Register bits | Default | Try | Public source |
|---|---|---|---|---|---|
| 1 | demod-60 | 0x40030004 [14:8] | not published | 60 | PB-03 SDK, nRF24 mode, "diff demod" |
| 2 | gain-max | 0x40030050 [4:0] | 0 | 0x10 | THB2 `rf_phy_driver.c`, receive test |
| 3 | agc-coded | 0x40030050 | 0x22086680 | 0x22085580 | THB2, the other PHYs' word |
| 4 | agc-2m | 0x40030050 | 0x22086680 | 0x22084580 | THB2, BLE 2M's word |
| 5 | sync-34 | 0x40030000 [31:24] | 0x3d | 0x34 | THB2, sync threshold; the value is ours |
| 6 | offset+20k | 0x400300b4 [23:16] | 0 | 5 | THB2 `rf_phy_driver.h`, 4 kHz a step |
| 7 | offset+40k | the same | 0 | 10 | the same |
| 8 | offset+60k | the same | 0 | 15 | the same |
| 9 | pga-narrow | 0x400300e0 [8:7] | 2 | 1 | THB2, "small bw" |
| 10 | filter-2m | 0x40030078 [31:22] | 0x34d | 0x2ca | THB2 `rf_rxDcoc_cfg()` |

THB2 is [pvvx/THB2](https://github.com/pvvx/THB2), folder
`bthome_phy6222/SDK`. The PB-03 SDK is
[AiThinker-Open-BlueTooth-PB-03](https://github.com/Ai-Thinker-AIoT/AiThinker-Open-BlueTooth-PB-03),
`phy_plus_phy.c`.

## Wrong values, offline

`radiant/tests/phy62xx_rx_bench` puts corrupted heart-rate frames through the
repair and the payload check. CI runs 400,000 frames per row. This is 20
million per row (2026-12-24, `RXB_MODEL_FRAMES=20000000`):

| Corruption | Repaired | Wrong payload accepted | Wrong heart rate accepted |
|---|---|---|---|
| Independent bit errors, 85 % of frames clean | 2,554,622 | 43 | 10 |
| Errors in runs of ones | 2,418,444 | 103 | 12 |
| 15 % of frames hit by a clump, 4 bits on average | 1,134,399 | 273 | 107 |
| Noise after a right type byte | - | 11 | 11 |
| Exactly 3 wrong bits | - | 81,462 | 25,164 |
| Exactly 4 wrong bits (the CRC itself passes them) | - | 797 | 241 |

One wrong bit is always repaired right, and two are always refused. The rate
of wrong heart rates is small but **not zero**: about 1 in 2 million frames
with independent errors, 1 in 190,000 with clumps. That is 0.001 and 0.013
expected in ten minutes. Most are more than 10 bpm off.
