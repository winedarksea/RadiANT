# RadiANT on the PHY62xx

**Status:** light preview; two trainers, a demo: they ran on one bench, from RAM ([what is ready](../../../docs/status.md)).

RadiANT runs on Phyplus's PHY6222 and PHY6252 BLE chips, with no operating
system and without the vendor's BLE stack. The radio sends and receives ANT
frames directly. This folder holds:

- a radio backend for those chips (`radiant_radio_phy62xx.c`);
- the board code an image needs (`phy62xx_board.c`: start-up, clock, watchdog, UART console, a GPIO,
  a button, off mode);
- one byte kept in flash (`phy62xx_store.c`), which only the light is built with;
- **a complete bike light**, which a maker can build for their own module by
  changing a few settings. `light/` is this chip's side of it; the light itself is
  shared with other chips ([`port/light`](../light/));
- **two trainers**, one over ANT+ and one over Bluetooth, [each run for an hour on the bench](#the-trainers);
- a **RAM loader** (`loader/`): from the light's or a trainer's console, another image is loaded
  into RAM and run, with no button and nothing written to flash;
- **spectrum_tx** (`spectrum_tx/`): back-to-back ANT frames for a spectrum
  analyser, or a BLE reference frame, at 0 or +5 dBm, loaded into RAM through
  that loader;
- **rx_bench** (`rx_bench/`): a bench image that logs every receive window and
  sends numbered frames, loaded the same way;
- **ble_bench** ([`ble_bench/`](ble_bench/)): a bench image that shows when the chip
  answers a Bluetooth packet.

It was built and tested on the **Ai-Thinker PB-03F** module (QFN32 package; the
chip reports itself as a PHY6222). That module has a US grant,
[FCC ID 2ATPO-PB03](https://fccid.io/2ATPO-PB03), for 2402-2480 MHz. Whether
ANT frames sent through it stay inside that grant is argued in
[docs/radiant-link-review.md](../../../docs/radiant-link-review.md#use-the-module-inside-what-was-tested),
and is measured only in part
([record](../../../docs/evidence/bench/2026-12-25-spectrum.md)).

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

On Windows, `scripts/build_all.ps1 -Only "pb03f_*" -Phy62xxSdkDir <SDK>` does the
same. CI does not build it: the SDK's licence forbids copying it.

The build produces `radiant_light.elf` and `radiant_light.hex`, and prints how
much of the RAM they use.

**The whole image runs from RAM.** The boot ROM copies it from flash at reset.
That keeps the flash cache out of the radio's timing, but the RAM is only about
58 KB. With link-time optimisation, which the build turns on, the light uses
the RAM below, of 59,336 B (GCC 14.3, 2026-12-30). The link refuses less than 2 KB of stack.

| Build | [Group sync](#group-sync-across-riders) | RAM used | Left for the stack |
|---|---|---|---|
| The default, with the console | off: no room | 54,016 B | 5,320 B |
| Without the console (`LIGHT_CONSOLE=0`) | on | 56,964 B | 2,372 B |
| The same with `LIGHT_GROUP_SYNC=0` | off | 51,328 B | 8,008 B |
| With the console and `PHY62XX_ROM_RAM=ON` ([below](#ram)) | on | 57,152 B | 2,184 B |
| Without the console and `PHY62XX_ROM_RAM=ON` | on | 54,124 B | 5,212 B |

**What the stack of a light with group sync needs:**

| | Before 2026-12-30's change | Now |
|---|---|---|
| Used on the bench, with the console and `PHY62XX_ROM_RAM=ON` | 2,008 B of 2,088 B | 1,396 B of 3,408 B |
| Counted from the image, without the console | 2,772 B | 2,068 B of 2,372 B |

- **Measured now:** one PB-03F, as main and as secondary, about 1 h in networks and 1 h alone
  ([record](../../../docs/evidence/bench/2026-12-29-rider-sync.md)).
- **Measured before the change:** one PB-03F with `PHY62XX_ROM_RAM=ON`, on the bench on 2026-12-30, beside two other lights
  and in no network. Of its 2,088 B, 408 B had never been used after 47 s, 156 B after 2 min, and
  80 B from 13 min to 35 min. That was too close to the end.
- **Why it grew:** interrupts use the same stack as the main loop. The most is used when the
  radio's interrupt comes at the deepest moment of the main loop, which takes a while to happen.
  The two radio interrupts have one priority, so there is never more than one on top.
- **What changed:** the compiler had merged the start-up, the group sync's arrays and
  the message buffers into the main loop, where they took stack all the time. They are functions of
  their own now (`RADIANT_OWN_FRAME`), as are four in the radio's path.
- **Counted** means: the deepest call of the main loop that an interrupt can come on top of, plus the deepest
  interrupt, from the image's own code. What the ROM's functions use on top is not known, and not in it. The old image used
  less on the bench than its count.
- An older light without group sync left 1,076 B never used in a network for 45 minutes
  ([logs of 2026-12-18](../../../archive/benchmarks/2026-12-18-mixed-light/con_a1.txt), `con_a1.txt` to
  `con_a4.txt`).

The light also looks at its stack:

- **A stack used to its end resets the light.** Each time round the main loop it checks the
  stack's lowest 64 B. If anything was written there, variables may be overwritten, and
  it resets as after a hang: it comes back in its stored mode. The console's `s` then shows
  `start 12`. The trainers do the same. It can miss a function that leaves 64 B or more
  of its frame unwritten just there. No chip has run it yet.
- **Not in the first 4 to 8.5 s or so after a start**, so that a light which fails at every start still
  answers [`ramload.py`](loader/README.md) in between. Without the console, a light that
  keeps failing can only be replaced with RST and the ROM's flash programmer, like any other.

To fit, the light has two
channels (four with group sync), a 16-entry event queue, one search filter and no noise log
(`../light/light_radiant_config.h`, `light/CMakeLists.txt`). A bigger product would need
code in flash run in place (XIP), as the vendor's own images do. That is not
done yet.

### RAM

The chip's boot ROM keeps variables of its own in the 6 KB below the image, at
0x1fff0800-0x1fff1838. Most of them belong to the ROM's Bluetooth link layer,
which no image here runs. A build with `-DPHY62XX_ROM_RAM=ON` puts 3,108 B of its
zeroed data there, in two parts. They hold variables the ROM names; the light
never calls the functions that are known to use them:

| Range | The ROM's use (the SDK's symbol list) | Here |
|---|---|---|
| 0x1fff0800-0x1fff0b88 | clocks, timers, flash and radio set-up; from 0x1fff0b84 the first 4 bytes of `syncInfo` | left alone |
| 0x1fff0b88-0x1fff0ffc | link layer: the rest of `syncInfo`, then `scanSyncInfo` to `g_llResolvinglist` | the image's data |
| 0x1fff0ffc-0x1fff1084 | `g_pmCounters`, which `ll_hw_rst_rfifo()` and others count in | left alone |
| 0x1fff1088-0x1fff1838 | link layer: `rfCounters` (0x1fff10e0), `ext_adv_hdr`, `dataPkt` (0x1fff1118), `cachedTRNGdata`, `whiten_seed` (0x1fff1144), then packet buffers from `g_tx_adv_buf` (0x1fff116c) to `g_rx_adv_buf` (0x1fff1490). After those nothing is named; the SDK runs the ROM's download mode with its stack there | the image's data |

What this rests on: the symbol list, and the SDK's source of the `ll_hw_*`
functions, which use no other variable there. The list gives addresses, not
sizes, and it need not be complete. Seven of the ROM functions the light
calls have no source in the SDK (`clk_init`, `spif_config` and others), so for them it is
an inference until the check below has run on a chip. Such an image can
only call the ROM functions listed in `phy62xx.cmake`; any other fails the link.

**The check.** `PHY62XX_ROM_RAM` is off by default because the check below is not
complete. Two builds together say whether it can be used:

1. `-DPHY62XX_ROM_RAM=CHECK`: the light keeps out of that RAM and writes nothing
   to it. It notes a sum of each 64-byte block at the start, and `c` prints how
   many blocks have changed since. A change means that the ROM still writes
   there, and the RAM cannot be used. It must stay 0 after presses, mode
   changes, a stored mode, off and on, and a time in a network.
2. `-DPHY62XX_ROM_RAM=ON`: the light's own data are there. It must then do all of
   the same. This is what shows that the ROM does not need the values it had
   there.

**So far** (bench, 2026-12-29 and 30, one PB-03F): the check build showed 0 changed
blocks after 22 min, part of them in a network. An `ON` image with group sync ran in networks, as main light and as secondary, with presses, for about 1 h,
with no reset seen. **Still to do** with `ON`: a stored mode, off and on, a start from flash
after the supply was off, a day of running, and a second module.

A 0 in the first does not show that the ROM never *reads* that RAM, that it did
not write back a value that was there already, or that a path the test did not
take leaves it alone.

The RAM loader takes either image: its 640-byte window lies inside the 2 KB of
stack that the link keeps free, above everything an image holds, and it writes nothing
to the ROM's part of the RAM.

With `PHY62XX_ROM_RAM=ON`, an image that is too big can stop the linker with
"ld returned 5 exit status" and nothing else.

## Make it your light

Change [`port/light/light_config.h`](../light/light_config.h) and, for the pins,
[`light/light_chip_config.h`](light/light_chip_config.h), or pass the same names
with `-DLIGHT_DEFINES="LIGHT_DEVICE_NUMBER=1234;LIGHT_TYPE=0"` at configure time:

| Setting | Default | What it is |
|---|---|---|
| `LIGHT_DEVICE_NUMBER` | 23171 | The light's ANT device number. Without the console (`LIGHT_CONSOLE=0`, a product's build) the build stops unless you give another. Give each light its own: it cannot come from the chip, as on other boards, because the places the SDK names for a chip ID and MAC address (flash 0x800 and 0x900) were blank on the module we read |
| `LIGHT_TRANS_TYPE` | 5 | Transmission type |
| `LIGHT_TYPE` | 2 (taillight) | ANT+ light type: 0 headlight, 2 taillight, and so on |
| `LIGHT_MANUFACTURER_ID` | 255 | Your ANT+ manufacturer ID, if you have one |
| `LIGHT_INITIAL_MODE` | 0 (off) with the console, 1 without | The mode at power-on while none is stored |
| `LIGHT_LAST_MODE` | 1 | Start in the last lit mode, kept in flash |
| `LIGHT_BUTTON_GPIO` | 9 (pin P15) | The button, in the SDK's numbering; -1 for none |
| `LIGHT_BUTTON_ACTIVE_LOW` | 0 | 1 for a button to ground (the pull follows it) |
| `LIGHT_BUTTON_MODES` | `1, 3, 5, 62, 63, 7` (`1, 3, 5` steady only) | The modes a press steps through |
| `LIGHT_STEADY_ONLY` | 0 | 1: no flash or Beacon mode, for a market that forbids a flashing bicycle light ([maker guide](../../../docs/radiant-light-maker-guide.md#europe)) |
| `LIGHT_BRAKE_TIMEOUT_MS` | 5000 | How long a brake signal holds |
| `LIGHT_LED_GPIO` | 4 | The LED's GPIO number, in the SDK's numbering (on the PB-03F kit, 4 is the red LED on pin P7) |
| `LIGHT_TX_POWER_LEVEL` | 3 (0 dBm) | ANT power level 0-4: -20, -12, -4, 0, +4 dBm (+5 on this chip). Stay at or below what the module was tested at |
| `LIGHT_GROUP_SYNC` | 1 without the console or with `PHY62XX_ROM_RAM=ON`, else 0 | 1: in step with other riders' RadiANT lights, 0: not ([what it costs](#group-sync-across-riders)) |
| `LIGHT_CONSOLE` | 1 | A serial console on UART0 (pins P9 TX, P10 RX at 115200) |
| `LIGHT_CERTIFIED_MODULE` | 0 | 1 stops the build unless the light stays at 2457 MHz and at most +4 dBm: `LIGHT_TX_POWER_LEVEL` 3 or less here (4 on a TSOP16 part). The chip always sends BLE's modulation. It checks the image's settings; whether the module's grant covers these frames is not established |

The pins for the UART are in [`phy62xx_board.h`](phy62xx_board.h).

## What the light does

The same as `apps/bike_light`, from the same profile code: the light's own 0x23
channel, and the shared 0x24 channel when a head unit puts it into a network of
lights, as the main light or as a secondary. The LED follows the light's mode,
dimmed by software PWM at 500 Hz, and steps in time with the network's pattern
clock.

The rest is `apps/bike_light`'s starter light, from the same headers:

- **Button.** A press is the next mode, on this light only, and holds until a
  controller asks for something else.
- **Off.** Holding it 2 s: dark at once, a main light disconnects its
  secondaries, the radio closes, the mode is stored, and once the button is up
  the chip goes into its off mode. The next press wakes it, and one made while
  it is still closing restarts it. Mode 0 from a controller is not this: the
  radio stays on.
- **Last mode.** The light starts in the last mode it was lit in, written 5 s
  after a change and at off.
- **Dimming.** The steady modes 2-5 run at 80, 60, 40 and 20 %, and the glow
  between the flashes of mode 62 at 15 %.
- **Watchdog.** The chip resets about 2 s after the main loop stops, or after
  the radio has reported nothing for 20 s.

On the PB-03F kit, P15 is the button that the
[kit's specification](https://datasheet.lcsc.com/datasheet/pdf/383baf733e5b7cf7272c2f37cbbc0245.pdf?productCode=C2976335)
calls KEY2 "Restore": it connects the pin to 3.3 V, with no resistor to ground,
so the chip's pull-down is on. The other button cuts the module's supply. Every
pin can wake the chip
([PHY6202 specification](https://cdn.hackaday.io/files/1674877165763808/PHY6202_BLE_SOC_Datasheet0809.pdf), 3.10).
Off loses the RAM: a light that was loaded into RAM wakes as the image in flash.
On one kit (2026-12-30) KEY2 stepped the modes, held it turned the light off, and a
press woke it ([record](../../../docs/evidence/bench/2026-12-30-hands-on.md#h3-pb-03f-light)).

### Group sync across riders

The light flashes in step with the RadiANT lights of other riders, as
`apps/bike_light` does ([device-profiles.md 3.21](../../../docs/device-profiles.md)).
On the bench one with the console and `PHY62XX_ROM_RAM=ON` flashed
[within 7.3 ms](../../../docs/evidence/bench/2026-12-29-rider-sync.md) of a CH572's and an nRF52 DK's light. A product image, without
the console, was only [seen by eye](../../../docs/evidence/bench/2026-12-30-hands-on.md#h3-pb-03f-light) in step. See also the [stack](#build). The default depends on the build:

| Build | Group sync |
|---|---|
| With the console (the default build) | off, and cannot be turned on: no room |
| Without the console (`LIGHT_CONSOLE=0`), a product | on |
| With the console and `PHY62XX_ROM_RAM=ON` ([above](#ram)) | on; `s` also prints the sync state |

- **What it costs:** two more radio channels, one for a beacon about every 0.6 s
  and one for a receiver that is on 1.1 s in every 20 s (in every 5 s for the first
  minute), and about 5.6 KB of RAM. What that takes from a battery has not been
  measured.
- **To turn it off:** `LIGHT_GROUP_SYNC=0` in `LIGHT_DEFINES`. The light then keeps in
  step with the lights of its own network only. If it is the main light, its
  whole network then stays out of step with other riders.
- **Where it does not fit**, `LIGHT_GROUP_SYNC=1` stops the build with
  "LIGHT_GROUP_SYNC does not fit beside the console".
- **A steady-only light follows the same table.** Nothing shows on such a light, but
  as a main light with group sync it passes the group's timing to the lights of its network
  that do flash. For a steady light that is always used alone, turn it off.

The console takes one command per line:

| Command | Does |
|---|---|
| `s` | Status: role, index, mode, secondaries, shared channel; the LED's duty since the last `s` (past 36 minutes without one, older time counts less), the stored mode, the button (1 down) and why the chip started ([`start`](#why-the-chip-started)) |
| `c` | Counts: frames sent and heard per channel, the radio's own counters, the longest pass of the stack, unused stack |
| `k` | The scheduler's counters and both channels' status |
| `m <mode>` | Set a mode, as a controller's Settings for every light would |
| `b 1` / `b 0` | Brake light on / off |
| `p [ms]` | Press the button for that long (200). `p 2100` goes through all of off (dark, radio closed, mode stored) but ends in `q`'s quiet, with the chip and the console on; `R` brings the light back |
| `O 1` | The same hold with the real end: the chip goes off, and only the button or the reset button starts it again. Not on an unattended board, and not there without a button (`LIGHT_BUTTON_GPIO` -1) |
| `X` | Hang, for the watchdog to end |
| `R` | Reset |
| `q` | Quiet: close the light's channels and stop, for the loader (only `R` brings the light back) |
| `L <len> <sum>`, `J` | Take a stage 2 into the loader window, start it (quiet only; [loader/README.md](loader/README.md)) |

### Why the chip started

`start` in `s` is what the software noted before the chip started: 2 before off,
4 before its own reset, and 12 after a [stack](#build) reset. **None of these has
been seen on the chip: it read `1` both after a wake from off and after the reset button**
([record](../../../docs/evidence/bench/2026-12-30-hands-on.md#h3-pb-03f-light)), so it does not tell those two
apart. Nothing in this repository writes 1; presumably the boot ROM does. What
it reads after power-up or after the software's own resets has not been checked.

## The flash the light writes

`phy62xx_store.c` writes one 4 KB sector, 0x3F000-0x3FFFF, and nothing else. No
call takes an address, and a chip whose JEDEC ID says it is too small for the
sector is not written. The sector is clear of everything known to be in the
flash:

- it is the last one of a 256 KB part, the size the kit's specification gives,
  and exists on larger ones;
- the image has its header at 0x2000 and starts at 0x5000. It cannot be
  larger than the RAM, so it ends below 0x14000;
- the chip's own data lies lower. By the SDK's headers: chip ID 0x800, MAC
  address 0x900 (`flash.h`), a retention flag 0x181C (`pwrmgr.h`), crystal
  calibration 0x1E08 and 0x1E0C, on older parts 0x4008 and 0x400C (`clock.h`);
- the SDK's own settings store, which this image does not have, is at
  0x3C000-0x3FFFF (`osal_snv.c`). A light that replaces vendor firmware may
  find its records there: they read as "no mode stored", and the first write
  erases them. Keep a copy of the flash if you want to go back.

Each write is a new 4-byte record, read back afterwards. The sector is erased
once in 1024 writes, beside the running radio. The stored mode survives writing a
new image, since THB2's script erases only the sectors it writes.

A reset by the software (`R`, a restart, a fault) first waits for a write under
way, a few seconds at most, because a flash that is still erasing may not
answer the boot ROM, which could then stay in its programming mode. The watchdog
and the reset button do not wait. An erase is 0.4 s at most, once in 1024 writes
(and on the first write to a sector with foreign data), so for them the risk is
small but there; a second reset should then start the light. The [RAM loader's
stage 2](loader/README.md#getting-in-again) does not wait either, but it resets
1.5 s or more after it started, when an erase begun before it is over. None of
this has been seen or tried on hardware.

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

## The trainers

**Both ran on one bench, loaded into RAM, for an hour each**
([record](../../../docs/evidence/bench/2026-12-30-pb03f-trainers.md)). They are the simulated smart trainer
of [`port/trainer`](../trainer/), the same one the CH572 runs, with its physics in
integers because this chip has no FPU. An image has one radio protocol, never
both:

| | `trainer/` | `trainer_ble/` |
|---|---|---|
| Radio | ANT+ FE-C, through RadiANT | Bluetooth FTMS, with this repository's small link layer ([`port/ble`](../ble/)) and no RadiANT |
| Who may control it | As on ANT+: anyone near | Any app that connects. **There is no pairing and no encryption** |
| RAM used, of 59,336 B | 50,124 B | 26,068 B |
| Left for the stack (the link refuses less than 2,048 B) | 9,212 B | 33,268 B |

Sizes are from GCC 14.3, 2026-12-30. The images that ran on the bench were a little
different: they left 9,980 B (FE-C) and 33,460 B (Bluetooth), and at least 8,500 B and
32,812 B of that were never used. The images as they are now ran for
about 11 minutes each, with the bench's device number, which leaves 9,260 B and 33,324 B: at least 7,852 B and 32,684 B
of that were never used. The console's `C` shows it. Build them as the light, with the folder
`trainer` or `trainer_ble`, or with `scripts/build_all.ps1 -Only "pb03f_trainer*"`.
Settings go in `-DTRAINER_DEFINES="TRAINER_DEVICE_NUMBER=1234"`
([`trainer_main.c`](../trainer/trainer_main.c) lists them). **Give each unit its
own number:** without one every unit is #40278, and `s` says so.

**Getting back to the loader.** For 1.5 s after every start these images read the
console before they start the radio, and `q` in that time stops them there with
the loader ready. So a radio start that hangs, which the watchdog answers with a
reset, or one that is refused, does not lock you out: `ramload.py` asks again
until it is heard. That also holds for an image it loaded into RAM
([every state, and the two that need a hand](loader/README.md#getting-in-again)). An image so broken that even this fails is replaced through
the chip's boot ROM, with one press of RST while the flasher waits.

**What the Bluetooth image waits for.** A Bluetooth answer must start 150 µs
after a packet ends, give or take 2 µs. Here the radio's interrupt makes the
answer and starts the radio at a set time. Nothing in that path runs from flash.
The SDK's own sources give the times, and the tests check our sums with them,
but only a second radio can show that the answer really starts then.
[`ble_bench/`](ble_bench/) measures it: 150.2 to 151.1 µs for the bench image, after
5 µs were corrected. For the trainer image it was 150.7 to 151.6 µs, which that timer
cannot decide ([record](../../../docs/evidence/bench/2026-12-30-pb03f-trainers.md)). No phone was tried.

**Why it does not pair.** Memory is not the reason: the three pairing files
compile to 6.5 KB for this chip. But pairing keys
need random numbers, and no noise source on this chip has been measured. The
keys would also need their own place in flash. Neither is built.

Both images have the RAM loader, so with either in flash every later image loads
from the console. Beside `R`, `q`, `L` and `J`, which work as on the light, the
consoles take:

| Command | Does |
|---|---|
| `s` | The trainer's status |
| `C` | Why the chip started, the longest pass of the main loop, unused stack |
| `B` | Bluetooth image: the link's counters. `late` counts answers not ready in time; `think` is the longest time one took to make, in quarter µs; `handler` is [how late its interrupt runs](ble_bench/README.md#pass) |
| `Z` | Bluetooth image: clear those counters |
| `A 0` / `A 1` | Bluetooth image: stop or start advertising |
| `I <n>` | Bluetooth image: move every answer by n quarter µs (160 either way at most), for the bench |

## Tested

This is the light's record. The trainers have [their own](../../../docs/evidence/bench/2026-12-30-pb03f-trainers.md).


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
| Secondary's slot move (forced crossing) | Under a main one count fast, 15 min: 8 moves, each landing half a period from the shared slot (the rule until 2026-12-29; now each light index has its own place, not measured yet); the main never lost |

Records: [docs/evidence/bench/2026-12-17-phy62xx-light.md](../../../docs/evidence/bench/2026-12-17-phy62xx-light.md),
and with a Zephyr light in the same network,
[docs/evidence/bench/2026-12-18-mixed-light-network.md](../../../docs/evidence/bench/2026-12-18-mixed-light-network.md).

On 2026-12-24 and 25 the light ran from RAM: dimmed modes, last mode, the
watchdog's restart, and 45 minutes as secondary to an nRF52 light passed. So did
going off, up to the last step: the console command used (`p 2100`) stops before
the chip's own off mode. The watchdog was then set to about 8 s, not the 2 s it
is now, and the new time has not been run on the chip. An Edge
in Auto noticed a press made on the console.
[Reception and light](../../../docs/evidence/bench/2026-12-25-phy62xx-bench.md),
[presses](../../../docs/evidence/bench/2026-12-25-light-press.md).

**It receives less well than a Garmin stick:** 93 % of a steady sender's messages against
99 %, and about 84 % against 89 % from a strap being worn, both without CRC repair,
which this light does not have. No receiver setting we tried improved it.

On 2026-12-30 the chip's off mode and the wake by KEY2 worked on one kit, and the
light stayed dark for a minute
([record](../../../docs/evidence/bench/2026-12-30-hands-on.md#h3-pb-03f-light)).

Not yet tested:

- the current in off mode;
- flash timing against the network clock;
- the 6 dB bandwidth, and the restricted bands' absolute limits. Band edges,
  harmonic and power density against BLE's are
  [measured](../../../docs/evidence/bench/2026-12-25-spectrum.md).

## Notes for the next port

- A secondary's own 0x23 slot runs on its clock and the main's shared slot on
  the main's, at one period, so they slide through each other. Met, both lose
  frames and the secondary loses its main (bench, under a Varia). The light
  reopens its 0x23 channel elsewhere when they come within a sixth of a
  period, or when it comes near the main's own 0x23 slot (`phase_check()` in `port/light/light_main.c`, the
  arithmetic in `apps/bike_light/src/light_slot.h`, which the Zephyr light
  shares). A light that joins with the two slots already on each other hears
  nothing to measure: after 1.5 s without a shared frame it moves as well.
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
