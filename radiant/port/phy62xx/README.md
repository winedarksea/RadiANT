# RadiANT on the PHY62xx

RadiANT runs on Phyplus's PHY6222 and PHY6252 BLE chips, with no operating
system and without the vendor's BLE stack. The radio sends and receives ANT
frames directly. This folder holds:

- a radio backend for those chips (`radiant_radio_phy62xx.c`);
- the board code an image needs (`phy62xx_board.c`: start-up, clock, watchdog, UART console, a GPIO);
- **a complete bike light** (`light/`), which a maker can build for their own
  module by changing a few settings;
- a **RAM loader** (`loader/`): from the light's console, another image is loaded
  into RAM and run, with no button and nothing written to flash;
- **spectrum_tx** (`spectrum_tx/`): back-to-back ANT frames for a spectrum
  analyser, or a BLE reference frame, at 0 or +5 dBm, loaded into RAM through
  that loader;
- **rx_bench** (`rx_bench/`): a bench image that logs every receive window and
  sends numbered frames, loaded the same way.

It was built and tested on the **Ai-Thinker PB-03F** module (QFN32 package; the
chip reports itself as a PHY6222). That module has a US grant,
[FCC ID 2ATPO-PB03](https://fccid.io/2ATPO-PB03), for 2402-2480 MHz. Whether
ANT frames sent through it stay inside that grant is argued in
[docs/radiant-link-review.md](../../../docs/radiant-link-review.md#use-the-module-inside-what-was-tested),
and has not been measured yet.

## The vendor's SDK stays outside this repository

The PHY62xx SDK is Phyplus's, under its own licence, and none of it is in this
repository. The build reads a copy you point it at. From that copy it uses:

- headers, for register layouts and the ROM's function declarations;
- `lib/ble_controller/rf_phy_driver.c`, the radio's analogue set-up, compiled from
  your copy;
- `misc/bb_rom_sym_m0.gcc`, the addresses of the functions in the chip's mask ROM,
  which the backend calls (`ll_hw_*`, `clk_init`).

The ROM is called and never read: no closed binary was disassembled
([ADR 0002](../../../docs/decisions.md#adr-0002)). The copy this was built
against is the one in [pvvx/THB2](https://github.com/pvvx/THB2), folder
`bthome_phy6222/SDK`.

## Build

You need CMake 3.20 or later, Ninja, and a GCC for Cortex-M (Arm's
`arm-none-eabi-` toolchain, or the Zephyr SDK's `arm-zephyr-eabi-`).

```sh
cmake -G Ninja -B build/light \
      -DPHY62XX_SDK_DIR=/path/to/THB2/bthome_phy6222/SDK \
      -DCMAKE_TOOLCHAIN_FILE=radiant/port/phy62xx/arm-gcc.cmake \
      -DARM_GCC_PREFIX=arm-none-eabi- \
      radiant/port/phy62xx/light
cmake --build build/light
```

The build produces `radiant_light.elf` and `radiant_light.hex`, and prints how
much of the RAM they use.

**The whole image runs from RAM.** The boot ROM copies it from flash at reset.
That keeps the flash cache out of the radio's timing, but the RAM is only about
58 KB. The light uses about 55.5 KB with link-time optimisation, which the build
turns on, and 2.4 KB is left for the stack (about 1.7 KB used on the bench; the
link refuses less than 2 KB). A bigger product would need code
in flash run in place (XIP), as the vendor's own images do. That is not done yet.

## Make it your light

Change [`light/light_config.h`](light/light_config.h), or pass the same names
with `-DLIGHT_DEFINES="LIGHT_DEVICE_NUMBER=1234;LIGHT_TYPE=0"` at configure time:

| Setting | Default | What it is |
|---|---|---|
| `LIGHT_DEVICE_NUMBER` | 23171 | The light's ANT device number. Give each light its own |
| `LIGHT_TRANS_TYPE` | 5 | Transmission type |
| `LIGHT_TYPE` | 2 (taillight) | ANT+ light type: 0 headlight, 2 taillight, and so on |
| `LIGHT_MANUFACTURER_ID` | 255 | Your ANT+ manufacturer ID, if you have one |
| `LIGHT_INITIAL_MODE` | 0 (off) | The mode at power-on |
| `LIGHT_BRAKE_TIMEOUT_MS` | 5000 | How long a brake signal holds |
| `LIGHT_LED_GPIO` | 4 | The LED's GPIO number, in the SDK's numbering (on the PB-03F kit, 4 is the red LED on pin P7) |
| `LIGHT_TX_POWER_LEVEL` | 3 (0 dBm) | ANT power level 0-4: -20, -12, -4, 0, +4 dBm (+5 on this chip). Stay at or below what the module was tested at |
| `LIGHT_CONSOLE` | 1 | A serial console on UART0 (pins P9 TX, P10 RX at 115200) |

The pins for the UART are in [`phy62xx_board.h`](phy62xx_board.h).

## What the light does

The same as `apps/bike_light`, from the same profile code: the light's own 0x23
channel, and the shared 0x24 channel when a head unit puts it into a network of
lights, as the main light or as a secondary. The LED follows the light's mode,
dimmed by software PWM at 500 Hz, and steps in time with the network's pattern
clock.

Not included: group sync across riders. It needs a search for any light's device
number, and this radio matches only one address at a time.

The console takes one command per line:

| Command | Does |
|---|---|
| `s` | Status: role, index, mode, secondaries, shared channel |
| `c` | Counts: frames sent and heard per channel, the radio's own counters, the longest pass of the stack, unused stack |
| `k` | The scheduler's counters and both channels' status |
| `m <mode>` | Set a mode, as a controller's Settings for every light would |
| `b 1` / `b 0` | Brake light on / off |
| `R` | Reset |
| `q` | Quiet: close the light's channels and stop, for the loader (only `R` brings the light back) |
| `L <len> <sum>`, `J` | Take a stage 2 into the loader window, start it (quiet only; [loader/README.md](loader/README.md)) |

## Load it

Write the `.hex` to flash with THB2's `rdwr_phy62x2.py` through the chip's boot
ROM. The ROM's loader answers just after a reset with the TM pin high. The
script drives reset and TM from the serial port's RTS and DTR lines where a
board wires them. On the PB-03F kit we started the script and pressed the reset
button once:

```sh
python rdwr_phy62x2.py -p COM18 wh build/light/radiant_light.hex
```

The image lands in flash at 0x5000, where the vendor's application would be, with
its header at 0x2000. Do not erase the whole chip (`ea`): that also removes the
chip's MAC address and calibration.

## Tested

On the bench, 2026-12-17, a PB-03F running this light against a Garmin USB-m
stick playing controller and other light (RF 57, period 4084, device number 23199):

| Test | Result |
|---|---|
| Light's own channel | Sends at 8 Hz. A controller reads its pages |
| Acknowledged commands from a controller | Every command the light heard was acknowledged and applied (8 of 8, then 7 of 8 with one never received) |
| Main light | Connect as main with one secondary: shared channel opened, 209 polls, 202 answers heard, the secondary's page relayed on the light's channel, Settings forwarded to it acknowledged, Settings for all, Disconnect back to unconnected. No missed slots |
| Secondary light | Connect as index 2 under another main light: found the main's shared channel, answered 248 polls, took forwarded and broadcast Settings, left on Disconnect |
| Main light silent for 4 s | The secondary searched again and relocked. After 30 s of silence it gives up and returns to unconnected |
| From flash, with a Garmin Edge and a Varia | Paired as a new light; main on its own; with the Varia on, moved into the Varia's network as light 2 and followed the Edge's modes without dropping |
| Secondary's slot move (forced crossing) | Under a main one count fast, 15 min: 8 moves, each landing half a period from the shared slot; the main never lost |

Records: [docs/evidence/bench/2026-12-17-phy62xx-light.md](../../../docs/evidence/bench/2026-12-17-phy62xx-light.md),
and with a Zephyr light in the same network,
[docs/evidence/bench/2026-12-18-mixed-light-network.md](../../../docs/evidence/bench/2026-12-18-mixed-light-network.md).

Not yet tested:

- flash timing against the network clock;
- range;
- the bandwidth measurement (spectrum_tx and the analyser script are ready;
  the light in flash, 47d6456d since 2026-12-18, loads spectrum_tx with no
  press, see [loader/README.md](loader/README.md)).

## Notes for the next port

- A secondary's own 0x23 slot runs on its clock and the main's shared slot on
  the main's, at one period, so they slide through each other. Met, both lose
  frames and the secondary loses its main (bench, under a Varia). The light
  reopens its 0x23 channel half a period from the shared slot when they come
  within a sixth of a period (`phase_check()` in `light/main.c`, the
  arithmetic in `apps/bike_light/src/light_slot.h`, which the Zephyr light
  shares).
- The CPU runs at 48 MHz from the DLL (`PHY62XX_SYS_CLK`). At 16 MHz the stack
  is too slow to acknowledge in ANT's 1.56 ms turnaround.
- Interrupts go through the ROM's jump table at 0x1fff0000 (entry 224 + IRQ
  number). The image carries its own table, empty but for the fault handler,
  and the backend fills its two entries when it starts.
- The radio's anchor counts CPU cycles, so its conversion follows the clock.
- Two masters at the same period keep their phase. The light opens its shared
  master half a period from its own channel. Opened just after a 0x23 frame,
  every shared slot fell inside the arm lead behind the 0x23 channel's work and
  was lost.
- The 3-byte search address is matched with a 4-byte sync word whose first byte
  is the preamble: 0xAA before an address whose first bit is 1, 0x55 otherwise.
