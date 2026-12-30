# RadiANT on the CH572

WCH's CH572 is a small RISC-V chip (RV32IMBC, 100 MHz, 240 KB flash, 12 KB SRAM)
with a 2.4 GHz radio and USB. The board used here is the CH572D-EVT-R0, whose
only connection to the PC is its USB-C socket.

**Status:** light preview, trainer demo ([what is ready](../../../docs/status.md)).

**State, 2026-12-25: RadiANT runs on it.** A heart-rate sensor and a bike light
work with a Garmin Edge 1040 and with a RadiANT dongle on an nRF5340. The light
runs a light network or joins one, also with the Zephyr light
([bench record](../../../docs/evidence/bench/2026-12-25-ch572.md)). On
2026-12-30 the light's off mode and wake and the trainer's pairing button worked
on one board, with a wire to ground as the button
([record](../../../docs/evidence/bench/2026-12-30-hands-on.md)). Not yet
tried: a Garmin stick or watch, range, a real push button, the current in off
mode, and running from anything but USB power. A smart trainer runs over ANT+ and Bluetooth
at once, on the [same radio](#bluetooth-beside-radiant).

| File | What it is |
|---|---|
| `ch572.cmake`, `ch572.ld`, `ch572_start.S`, `riscv-gcc.cmake` | Build, link and start-up: `ch572_image(<target>)` |
| `ch572_board.{h,c}` | 100 MHz clock, 64-bit cycle count, watchdog, resets, fault record, stack gauge, GPIO, console, rescue rules |
| `ch572_usb.{h,c}` | The USB serial port |
| `ch572_flash.{h,c}` | Erase and write the code flash from a running program |
| `ch572_id.c` | The chip's unique ID, for the light's device number |
| `ch572_store.{h,c}` | One byte that outlives a reset, in the last flash sector |
| `radiant_radio_ch572.c`, `radiant_radio_simple_chip.h` | The radio backend: the chip's side of the [shared engine](../baremetal/include/radiant/radiant_radio_simple.h) |
| `ch572_port.c`, `ch572_mem.c` | RadiANT's port hooks; `memcpy` and `memset` in SRAM |
| [`hr/`](hr/) | A heart-rate sensor ([`port/hr`](../hr/)) with simulated beats |
| [`trainer/`](trainer/) | A smart trainer, ANT+ FE-C and Bluetooth FTMS ([`port/trainer`](../trainer/)), with a simulated brake and rider |
| `ch572_app_board.c` | The board of `hr/` and `trainer/` ([`port/app`](../app/app_board.h)) |
| [`light/`](light/) | The bike light ([`port/light`](../light/)) |
| [`rf_bench/`](rf_bench/) | ANT frames in and out, one console command each |
| `ble_link.c`, `ble_chip.h` | The radio's side of [`port/ble`](../ble/), a small BLE peripheral |
| `ch572_bond.{h,c}` | The keys of up to 8 paired clients, in two flash sectors of their own |
| `ch572_noise.c` | Random numbers' raw material: the slow oscillator's jitter |
| [`enc_bench/`](enc_bench/) | What the cryptography costs, and raw samples of that jitter |
| `ch572_profile.c`, `profile.py` | Where the time goes between a request and its answer (`CH572_PROFILE`) |
| [`loader/`](loader/) | The resident loader: the first 8 KB of flash |
| [`loader_update/`](loader_update/) | An app that replaces that loader |
| [`bringup/`](bringup/) | The bring-up image, and `recovery.py`, the recovery test |
| `flash.py` | Flashes an app, or installs the loader |
| [`tools/no_ch375.c`](tools/no_ch375.c) | Lets `wchisp` run on Windows without WCH's driver |

## Build

WCH's SDK is not in this repository. The build reads its register headers and,
for an image with a radio (`ch572_radio()`), links its radio library
`libCH57xRF.a`, a closed binary for WCH's chips. Get <https://github.com/openwch/ch570> and point at its `EVT`
folder. No WCH compiler is needed: this was built with the GCC 12.2 of the Zephyr
SDK 0.17.0. With 14.3 (SDK 1.0.1) the light and the sensor build, but the trainer
does not link with encryption on: `CH572_FLASH_ROOM`, 450 bytes of code for 400 of
SRAM. `scripts/build_all.ps1 -Only "ch572_*"` and the `ch572` job in CI build all
three with 12.2.

```
cmake -G Ninja -S radiant/port/ch572/bringup -B build/bringup
      -DCMAKE_TOOLCHAIN_FILE=<repo>/radiant/port/ch572/riscv-gcc.cmake
      -DRISCV_GCC_PREFIX=<...>/riscv64-zephyr-elf-
      -DCH572_SDK_DIR=<...>/ch570/EVT
cmake --build build/bringup
```

`loader/`, `hr/`, `trainer/`, `light/` and `rf_bench/` build the same way. A light's or a
sensor's settings go in `-DLIGHT_DEFINES="LIGHT_DEVICE_NUMBER=23199"` or
`-DHR_DEFINES=...`. Give every sensor its own device number. A light makes its own from
the chip's unique ID ([how](../../../apps/bike_light/README.md#the-device-number)) unless
one is set there. That has run on one CH572 board (2026-12-29: #27782 on its
console). Before, every light was #23171, so one that is updated has to be paired again. `loader_update/` also needs
`-DCH572_LOADER_BIN=<...>/ch572_loader.bin`.

## Set-up, once for each board

This is the only step that needs the DOWNLOAD button.

1. Get [`wchisp`](https://github.com/ch32-rs/wchisp), newer than 0.3.0: the CH572
   was added in November 2025.
2. On Windows only, once for each PC: with [Zadig](https://zadig.akeo.ie/), give
   USB ID `1A86:55E0` the WinUSB driver (*Device > Create New Device*). Then build
   `tools/no_ch375.c` as its first lines say, and put the result next to
   `wchisp.exe`. Without it `wchisp` stops at a missing `CH375DLL64.dll`, even
   with the right driver.
3. Start this, then hold DOWNLOAD while plugging the board in:

   ```
   python flash.py --install build/loader/ch572_loader.hex --wchisp <wchisp>
   ```

**Never use `wchisp config`.** One of those bits turns the chip's ROM bootloader
off, for good.

## No button

```
python flash.py build/bringup/ch572_bringup.bin
```

takes about 2 s (229 KB takes 5.5 s) and needs only Python with `pyserial`. The
script opens the port at 1200 baud and drops DTR, the app resets into the loader,
and the loader takes the new app over the same port, checks every page, and
starts it. For an app without a console, add `--no-console`: the script then
watches the new app for up to 19 s. It exits 0 once the app has stayed on USB for
7 s, 1 if the loader came back, and 3 if it could not tell (the image is written,
but may not be running).

The loader runs first after every reset. It starts the app, or stays when:

| Reason (`why` in its answer to `s`) | When |
|---|---|
| 1 | the app was asked to make way, by the 1200 baud touch, or a light started with its button held |
| 2 | the app ran 20 s and no USB host had set it up |
| 3 | three starts in a row did not last 5 s: faults or hangs |
| 4 | there is no app, or a transfer stopped half way |

With an app to go to and no command for 30 s it starts the app again, except
after reason 3 while a PC is connected. The watchdog (0.33 s) is running before
the app's first instruction, so an app that hangs at once comes back too.

**A stack used to its end is a fault too.** Every pass through `ch572_board_poll()`
looks at the lowest 64 B of the stack, which the start code painted. If anything was
written there, variables may be overwritten, and the chip resets as after a fault:
`last fault: cause 0x100`. If it happens in the first 5 s of every start, the third such
start in a row ends in the loader, reason 3. A light comes back in its stored mode. It can miss a function that leaves 64 B or more of its
frame unwritten just there. This check has not run on a board yet.

Reason 2 is for the bench. A product, which runs without USB, sets
`CH572_RESCUE_USB_MS` to 0.

What still needs the button: an app that feeds the watchdog and keeps USB up but
never calls `ch572_board_poll()`'s checks, one that erases the loader, or a power
cut in the tenth of a second in which `loader_update` replaces it. For the
first, three presses of RST less than 5 s apart should do instead, by design; that
has not been tried.

`bringup/recovery.py` flashes images that fault, hang and lose USB on purpose, and
cuts transfers short. All 8 cases passed on 2026-12-25.

## The radio

WCH's library has a "2.4G" mode: one preamble byte, an address of 3 to 5 bytes, a
fixed number of data bytes, no whitening, 1 Mbit/s. That is ANT's frame. The
CRC is ours, in software.

- **Frequency** is given in kHz: `2457000` is 2457 MHz. A bare channel number is
  not.
- **Transmit modulation index:** 0.3125 unless a build says otherwise.
  `-DCH572_MOD_INDEX=0` sends 0.5, BLE's (1 is 0.375, 3 is 0.25), in every image
  of the port. On the bench, `h 0` (0.5) and `h 2` (0.3125) on the light's
  console and `k 0 0` and `k 0 2` on `rf_bench`'s change it while running. One
  short test showed no difference in reception between them, at a range that
  would not show one
  ([record](../../../docs/evidence/bench/2026-12-25-ch572.md)).
- **Receiving works with ANT's own modulation**, with the library's defaults and
  the synchronisation delay WCH gives for its register `PKT_DET_CFG3`.
  `PKT_DET_CFG4 = 0x3F`, which most of WCH's examples write, heard nothing.
- **A 3-byte address hears nothing.** ANT's search has one, so the preamble's
  byte goes in front of it as a fourth.
- **There is no timestamp.** A frame's time is that of the interrupt at its end,
  less its length. Replies land within 5 us of each other.
- **The two latencies** in `radiant_radio_simple_chip.h` were set so that a
  slave's request, which comes 2190 us after our frame, lands in the middle of
  the window for it. Only their sum can be seen that way.
- **Memory.** 1.6 KB of the library's 3.1 KB of SRAM code (`rf_ip.o`) runs from
  flash instead. That adds a constant 18 us to a start. The code that starts the
  100 MHz clock must run from SRAM once; it is copied to the stack for that.
- **Speed.** Handling a request takes about 0.9 ms, from flash. With the C
  library's `memcpy` and `memset` in flash too it took 0.25 ms longer. About 0.4 ms
  is left before the answer in the light, 0.5 ms in the sensor.
- **Stop the radio when an operation is over** (`RFRole_Stop()`). It goes on
  receiving otherwise, and about once a second reports noise as a frame.
- **New work is planned 800 us ahead.** With 400 a light could not search:
  every receive was refused as too late.

## The trainer

`trainer/` is `apps/smart_trainer` without its operating system: resistance, target
power and simulated road, over ANT+ FE-C and over Bluetooth FTMS at the same time.
Both show one state, and `radiant_ctrl_arbiter.h` decides whose commands count: a
Bluetooth client that asked for control has it until it lets go or leaves, and
FE-C commands are then answered "rejected". `-DTRAINER_BLE=OFF` leaves Bluetooth
out.

The console sets the rider: `w <watts>`, `c <cadence>`, and `x` and `r` for the
trainer's own stop and reset buttons. The rider's effort and cadence vary a
little; `v 0` makes them steady, and `v <seed>` starts another variation. With a
target power the rider pushes against a simulated brake, so the power comes near
the target and is not equal to it
([how](../../../docs/smart-trainer-reference-design.md#2a-holding-a-target-power)).

**The physics model runs in integers here** (`TRAINER_MODEL_INTEGER`), because the
chip computes floating point in software. A tick takes 0.3 ms; the Nordic build's
solver takes 30 ms on it. Its speed is within 1 mm/s of the other's.

## Bluetooth beside RadiANT

[`port/ble/`](../ble/) is a small BLE peripheral of our own, written from the Bluetooth
specification: one connection, an attribute server, and the Fitness Machine
Service. `ble_link.c` runs it over WCH's radio library, in the gaps between
RadiANT's slots, and gives way to them
([results](../../../docs/evidence/bench/2026-12-25-ch572.md#ble)).

**It is for demonstration, not for a product.** It is not a qualified Bluetooth stack, and
anyone near can take control. An app may pair, which encrypts its link, but it does not
have to, though FTMS requires it for the Control Point
([how, and what it does not protect](../../../docs/ch572-ble-encryption.md)).
`-DBLE_SECURITY=OFF` leaves encryption out.

**A new app may pair at any time. That is for the development kit only**, which has no
button to use. A product is expected to have a pairing button; build it with the pins of the
button and its light:

```
-DBLE_PAIR_BUTTON=5              # PA5, a button to ground; the chip's own pull-up is used
-DBLE_PAIR_LIGHT=4               # PA4, a light that is on when the pin is low
-DBLE_PAIR_LIGHT_ACTIVE_LOW=OFF  # only for a light that is on when the pin is high
```

| Held for | What happens | Light |
|---|---|---|
| 3 s | One new app can start to pair in the next 60 s | Double blink, once a second, until that app has paired or the time is over |
| 7 s | The window that this hold opened closes. Letting go from here on erases nothing | On, with a short gap twice a second |
| 15 s | **Every paired app is erased**, and pairing is closed | Two long flashes once it is done. A fast blink for 3 s if it failed: restart the trainer and hold again |

The times, their order and the light are those of
[every RadiANT component](../../../docs/radiant-dual-radio.md#55-pairing-a-controller-with-a-component).

- **A pairing begun in the 60 s may finish after them**, and after the 7 s too. Otherwise a request
  to pair is refused, and the link goes on without encryption.
- **An app that has paired reconnects at any time.** If it lost its key it needs the
  button again.
- **The erase ends the link of an app that is connected and encrypted, or is pairing**, without a
  goodbye: the app notices when its time-out is over. Until it forgets the trainer and pairs again it has no
  encryption; [some then do not connect](../../../docs/ch572-ble-encryption.md#who-is-known-the-bonds).
  An app connected without encryption stays connected.
- **It does not keep strangers out.** An app that never pairs still connects and controls
  the trainer, because encryption stays optional.
- **The button needs the light, and the build stops without one.** Nothing else would warn before the
  15 s, or show that the erase worked. The trainer has no other light.
- **Pins:** PA2 to PA6 and PA9 to PA11, for both. The build refuses PA1, which WCH's ROM bootloader
  reads at power-up, PA7 and PA8, either of which can be the reset input, and PA0, which is
  USB's.
- **The build stops** if the options are set without Bluetooth or without encryption: no app can
  pair then, so there is nothing for a button to allow.
- The console prints `pairing open`, `pairing closed` and `every pairing erased`. In this build `K 0` does
  what the 15 s do.
- It costs 2.1 KB of flash and no more static SRAM than the build without. The logic is tested on the PC.
  Tried on one board (2026-12-30): a wire to ground for the button, an LED on PA4, a Windows PC
  as the app ([record](../../../docs/evidence/bench/2026-12-30-hands-on.md#h4-the-trainers-pairing-button)). No real button has been tried.

What sharing the radio takes:

- Set `0x4000C154` back to `0x00010000` before a BLE frame that follows a 2.4G one.
  The library does not, and BLE is then deaf and mute. The register is not
  documented; the value was read from our own chip.
- Give a BLE receive 264 bytes of buffer, whatever `rxMaxLen` says.
- Keep all of the library's fast code in SRAM (`CH572_RF_IN_SRAM`): an answer is
  due 150 us after a packet.
- Watch the stack: it is what SRAM is left, 1.6 KB. The deepest case is a radio
  interrupt while the main loop plans a message. With both radios commanded at
  once 444 to 492 bytes were never used
  ([measured](../../../docs/ch572-ble-encryption.md#what-it-costs)), so the
  [check](#no-button) of the lowest 64 would have had 380 to spare. `C` on the console
  prints the figure.
- Stop the radio at the end of an event, and accept a packet only near its
  planned time. Noise can arrive as a packet, and the schedule would follow it.

Console: `B` status of the link, `Z` its counters to zero, `A <0|1>` advertise, and
`K` encryption and bonds, `K 0` forget all bonds, and with `-DBLE_TRACE=ON`, `T` the
last radio events. While a client pairs, about 5 s, the console prints nothing.

## The light

It is `port/light/`, as on the PB-03F, with these differences:

- The LED is on PA4, on the chip's hardware PWM, and lit when low. On WCH's board
  that takes a jumper from the `LED0` header pin to `PA4`. PA2 and PA3 work too;
  PA7 and PA8 can be the reset input and are refused.
- **The button is from PA5 to ground**, with the chip's pull-up
  (`LIGHT_BUTTON_GPIO`, -1 for none). The console's `p` also counts as a press,
  and `p 2100` as a hold. [Off and wake](#off-and-wake) below. A pin that is
  low since the start does nothing until it was released; `s` then shows
  `button 1 (held: ignored until released)`.
- **A main light can stay unheard.** While it searches, the light is deaf for about
  4 ms of every 125, around its own frame. A main light at the same period that
  comes back inside those 4 ms stays there.
- **A bench image runs only while a PC is connected.** [A product](#a-product)
  turns that off.
- **Group sync across riders is on by default**: the light flashes in step with
  other riders' RadiANT lights
  ([device-profiles.md 3.21](../../../docs/device-profiles.md)). It costs two more
  radio channels, one for a beacon about every 0.6 s and one for a receiver that is
  on 1.1 s in every 20 s (in every 5 s for the first minute), 6.2 KB of flash, and
  592 B of SRAM: 2,176 B are left for the stack, 2,768 B without it (GCC 12.2,
  2026-12-29). What it takes from a battery has not been measured. **To turn it
  off:** `-DLIGHT_DEFINES=LIGHT_GROUP_SYNC=0`. A main light without it keeps its whole
  network out of step with other riders. So a steady-only light has it too, though
  nothing shows on it; for one that is always used alone, turn it off. On the
  bench one CH572, a PB-03F and an nRF52 DK flashed [within 7.3 ms](../../../docs/evidence/bench/2026-12-29-rider-sync.md)
  of each other. Known limit: with sync the timer interrupt is late more often, and a frame that would go out late is not
  sent: 25 of about 64,300 (0.04 %) there. The lights stayed in step.
- **The stack with group sync:** 1,572 B of the 2,176 B were used on the bench, 604 B never. The compiler's figures come to
  2,912 B, and they leave out the vendor's radio library. But
  that is a sum of the deepest call and the deepest interrupts, which rarely or never happen
  together, and it may join calls that never follow each other. The same sum was 2,848 B for a light without group
  sync that used about 1.4 KB on the bench. If the stack is ever used up, the
  [check](#no-button) resets the light, and it comes back in its stored mode. If that
  happened soon after every start, you would see three short runs, then a dark light: the chip waits in
  its loader. Without USB it starts the light again after 30 s.
- The last mode is kept in flash. The CPU stops while the flash is written, so
  that waits for a gap between two radio slots.
- The battery level is reported as unknown: there is no sense circuit
  ([how to add one](../README.md#a-lights-battery-level)).
- For a market that forbids a flashing bicycle light, build with
  `-DLIGHT_DEFINES="LIGHT_STEADY_ONLY=1"`
  ([maker guide](../../../docs/radiant-light-maker-guide.md#europe)).
- **For a certified module:** `-DLIGHT_DEFINES=LIGHT_CERTIFIED_MODULE=1
  -DCH572_MOD_INDEX=0`. The build stops if the modulation index is not 0.5 or
  `LIGHT_TX_POWER_LEVEL` is above 4 (+4 dBm). The console's `h` is left out. No
  CH572 module's grant has been checked, so this does not say that any grant
  covers the light.

### Off and wake

**Worked on one board** (2026-12-30, a wire from PA5 to ground as the button:
[record](../../../docs/evidence/bench/2026-12-30-hands-on.md)). Off is the chip's Shutdown mode, entered by
WCH's `LowPower_Shutdown()`, and the button wakes it through the GPIO wake of
the datasheet ("Low-power modes": about 0.3 uA for the chip, not measured here).
Hold the button 2 s, or send `O 1` on the console; the next press of the button
starts the light again.

- **The code for it comes late.** With group sync there is no SRAM to keep the code
  that puts the chip to sleep, because it has to run from SRAM. The light copies it
  there just before it sleeps, with interrupts off and the radio and USB stopped, over
  variables that are no longer used. After the copy it only sets up the wake and calls
  `LowPower_Shutdown()`. So nothing returns from there: if the chip
  does not sleep, it resets. With `LIGHT_GROUP_SYNC=0` that code is in SRAM from the
  start. Try off and wake on a board with the image you ship.
- **Wake setting 1, the default, worked**, six times of six with the console
  image and once on a charger with the product build. Settings 2 and 3 have not
  been tried. The datasheet offers any edge, rising edge or level, and gives no
  polarity for level. `O <n>` picks one for that run; a held button and a build
  without a console use 1.

  | `O <n>` | Wake on | Why it is there |
  |---|---|---|
  | 1 | any edge (the default) | No polarity to get wrong |
  | 2 | level, the pin's interrupt set to the falling edge | What WCH's sleep example does, on PA5. The header hints that the level is "high": then the light comes straight back on |
  | 3 | rising edge: the button's release | If any edge does not work |

- A wake is a reset. The console's `s` shows why the chip started: `start 5`
  after a wake from off, `start 1` after power-on, `start 0` after a software
  reset.
- A press while the light is going to sleep starts it again (`start 0`): the
  last code before the sleep looks at the pin's interrupt flag and level. A press
  in the few microseconds after that look is left to the chip, and has not been
  measured.
  A tap that is over within about 20 ms of the button coming up is lost.
- While off there is no USB, so `flash.py` cannot reach the board. Press the
  button, or unplug it and plug it in.
- A wrong wake setting leaves the light dark until the power is cycled. The
  power-on start is the same as ever, so it does not lock the board. The last
  resort is still DOWNLOAD and `wchisp`.

### A product

A bench image goes to the loader after 20 s without a USB host, so that one
that cannot be reached needs no button. A product has no host:

```
-DLIGHT_DEFINES="CH572_RESCUE_USB_MS=0"
```

`flash.py` still updates it over USB: the 1200 baud touch does not depend on
that timer.

**Warning: the timer is then no longer a way back from an image that keeps running
but whose USB never comes up.** `flash.py` cannot reach such an image. A light
with a button has one more way: hold the button while plugging in the power, and
the resident loader stays (run `flash.py` then). It starts the app again after
30 s with no input; a program that keeps sending lines to the port holds it there.
The loader was reached this way once, on one board
([record](../../../docs/evidence/bench/2026-12-30-hands-on.md#h2-ch572-light-the-product-build-on-a-usb-charger)). It needs
the image to get as far as setting up the button. Without
that, only DOWNLOAD and `wchisp` are left, so turn the timer off only in an image
that was tried. With `LIGHT_CONSOLE=0` as well, add `--no-console` to
`flash.py`. Wake from off by your
button has to work on your board before this is shipped.

## What we learned about the chip

- **Code in flash is slow, and the instruction cache is off by default.** 1000
  turns of a four-instruction loop, in CPU cycles:

  | Where | Cycles |
  |---|---|
  | SRAM | 5,001 |
  | Flash, start-up as WCH writes it | 140,985 |
  | Flash, with the cache on (`ROM_CACHE_EN`, what `ch572_start.S` sets) | 6,122 |

  The cache holds 128 bytes. Code that is new to it still costs about 16 cycles for
  each 2-byte instruction, so code with a deadline belongs in SRAM (`.highcode`).
- **The flash is scrambled**, a word at a time. Write it through the 32-bit data
  register; bytes sent through the 8-bit one read back changed. Erased flash
  reads as `0xF3F9BDA9`.
- **The ROM bootloader cannot be entered from software, as far as we found.** The
  datasheet describes a reset that does it (`RB_SOFTWARE_RESET` in
  `R8_RST_WDOG_CTRL`). Seven combinations of its values all led back to the app.
  The bring-up image's `B <romcfg> <count> <wdog>` tries others.
- `R8_GLOB_RESET_KEEP` and SRAM both keep their contents over a software and a
  watchdog reset. The loader and the fault record rely on that.
- CSR `0x800` is an interrupt switch only once `IE_REMAP_EN` is set in `0xBC0`.
  The SDK's safe-access macros use it, so they cannot run before that.
- This board's configuration makes PA8 the reset input (`CFG_RESET_EN` is 1). The
  RST button can therefore not serve as an ordinary button without changing the
  configuration bits.
- With a hyphen in a USB serial number, `pyserial` on Windows reports none.

The USB identity `1209:0001` is pid.codes' test ID: for a bench, not a product.

## Provenance

The datasheet V1.1, the register names in WCH's `CH572SFR.h`, WCH's published
C sources for the clock settings and the use of the flash port, and measurements
on our own board. The radio library is used through its header, WCH's examples and
2.4G guide; its symbol and section names were listed to place it in memory.
The two registers under "BLE" were found by reading the radio block of a running
chip before and after a frame. No closed library or ROM was disassembled (ADR 0002).
