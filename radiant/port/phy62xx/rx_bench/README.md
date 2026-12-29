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
cmake -G Ninja -B build/pb03f_rx_bench -DPHY62XX_SDK_DIR=<SDK> \
      -DCMAKE_TOOLCHAIN_FILE=radiant/port/phy62xx/arm-gcc.cmake \
      radiant/port/phy62xx/rx_bench
cmake --build build/pb03f_rx_bench
python radiant/port/phy62xx/loader/ramload.py COM18 build/pb03f_rx_bench/rx_bench.elf \
      --stage2 build/pb03f_rx_bench/phy62xx_stage2.bin --watch 3 --cmd regs
```

It prints `rx_bench on PHY62xx: init 0x00`, then the registers. It stays in
RAM when the port closes.

## Console

115200 baud, one command a line. Numbers are decimal or `0x` hex.

| Command | What it does |
|---|---|
| `rx <dev> <type> <tt> <period> <numbered 0\|1>` | Listen. `tt` 0 is any. `numbered` adds the sequence number and condition to each line |
| `rx stop`, `rx stat` | Stop; the counters by setting |
| `set <n> <addr> <mask> <value>` | Setting `n` (1-10) changes these bits. Only the receive bits listed in `rxb_core.h` are taken, and no supply bits. The value is written once and read back: a mismatch is refused |
| `block <n> <n> ...` | The settings dealt in each shuffled block, up to 32. 0 is the default registers |
| `seed <n>`, `clear`, `regs` | The shuffle's seed (the same seed deals the same order again); forget the settings; print the registers |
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
| `T`, `P` | repaired, then refused by the control byte or type, or by the payload checks (since 2026-12-25 also: it does not agree with the clean frames before it) |
| `A`, `W` | a frame with another type byte, or outside the window |
| `U`, `N` | unheard; the window was cut short |

A search always runs on the default registers, so a setting that hears nothing
does not cost the others their channel. `LOST <n>` marks a dropped channel; the
line of the window that lost it follows.

A slot with no window has no line. `RXSTATUS` counts what took them:
`collisions` (never opened or cut short), `arm_late` and `arm_busy` (refused by
the radio), and `search_ms` (time without a lock). `differs` counts clean
frames whose delivered payload is not the one received: such a run is suspect.

## The script

`strap_ab.py` records the PB-03F and a Garmin stick on the same strap, and
analyses one or more recordings:

```sh
python strap_ab.py record run1.json --pb COM18 --stick 006 --dev 8265 --planned 2 --seed 1
python strap_ab.py record run2.json --pb COM18 --stick 006 --dev 8265 --planned 2 --seed 2
python strap_ab.py analyse run1.json run2.json
```

`--planned` is how many recordings the comparison is to have. It is kept in the
file, and the analysis says so when there are more: adding recordings until
something passes would make the test worthless. The same recording given twice
is refused.

**Settings.** One recording holds the baseline, CRC repair and the settings
A/B, dealt window by window, so they share the lock and the room. A setting's
gain is the mean of its differences from the default within each block. It
counts as better when dealing only its own and the default's windows again
within each block does as well in at most 5 % of cases, shared between the
settings tested. It is kept when all planned recordings are given, at least two
have it, and all of those agree.

Ten minutes of a strap is about 2440 windows: with all ten settings, about 185
each. From 3000 simulated runs each, with the limit at 0.5 %:

| The default, and eight other settings | Called better with no difference | A real gain seen |
|---|---|---|
| 85 %, all equal | 0.5 % | +8 points 64 %, +10 points 91 % |
| 85 %, four of them dead | - | +10 points 91 % |
| 50 %, the others at 98 % | 0.3 % | +10 points 38 %, +15 points 83 % |
| 30 %, the others dead | 0.2 % | +15 points 85 % |

So screen the settings first on a board that can run for hours, then try the
best few on the strap with `--settings`.

**The goal.** The share of usable frames is printed twice: while locked, and of
all slots from `rx` to its stop. The 95 % goal is for the second.

**Wrong values.** The stick hears the strap before the PB-03F starts, and stops
after it. Every accepted frame between the stick's first and last is checked
against the stick's frame of the same moment; the rest are counted apart. Where
the stick missed the slot, the heart rate must lie between the stick's values on
either side. A wrong payload with the right heart rate is a printed count. The
exit code is 0 only when no wrong heart rate was accepted, none was left
unchecked, at most 3 frames a recording fell outside the stick's (the PASS line
counts them), and no recording is suspect.

**Suspect recordings.** A line that is missing may have held a wrong heart rate,
so each of these gives exit code 2:

- `lost_lines` above 0, a cut line, or a window number without a line. The image
  numbers its windows from 0. Characters its UART had no room for are counted
  nowhere else.
- `delivered` is not the `C` and `R` lines plus one frame for each lock (the
  frame that ends a search has no window).
- `differs` above 0, or missing or cut final counters.
- `regs_changed` above 0: a register under test moved by itself, so the windows
  did not run under their settings, and no setting is kept.

`engine_lost` is only a note. Such a receive ends as `N`: it accepted nothing
and is in no setting's share.

`b1m.py`'s PB-03F receiver and transmitter are on the bench branch
`wip/mod-1b-pb`, with `ble1m_tx`.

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

That was before repaired frames had to agree with the clean ones before them
(`radiant_crc_repair_agrees()`), so read it as the repair without that check.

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

The same 20 million with that check (2026-12-25):

| Corruption | Repaired | Wrong payload accepted | Wrong heart rate accepted |
|---|---|---|---|
| Independent bit errors | 2,470,856 | 2 | 0 |
| Errors in runs of ones | 2,340,999 | 1 | 1 |
| Clumps | 1,097,128 | 32 | 7 |
| Noise after a right type byte | - | 0 | 0 |
| Exactly 3 wrong bits | - | 12,256 | 3,316 |
| Exactly 4 wrong bits (the CRC itself passes them) | - | 797 | 241 |
