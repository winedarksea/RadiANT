# RadiANT on the CH572

WCH's CH572 is a small RISC-V chip (RV32IMBC, 100 MHz, 240 KB flash, 12 KB SRAM)
with a 2.4 GHz radio and USB. The board used here is the CH572D-EVT-R0, whose
only connection to the PC is its USB-C socket.

**State, 2026-12-25: bring-up only.** The board runs our images, has a serial
console over its own USB, and is flashed, watched and recovered with no button.
The radio has not been used yet.

| File | What it is |
|---|---|
| `ch572.cmake`, `ch572.ld`, `ch572_start.S`, `riscv-gcc.cmake` | Build, link and start-up: `ch572_image(<target>)` |
| `ch572_board.{h,c}` | 100 MHz clock, 64-bit cycle count, watchdog, resets, fault record, stack gauge, GPIO, console, rescue rules |
| `ch572_usb.{h,c}` | The USB serial port |
| `ch572_flash.{h,c}` | Erase and write the code flash from a running program |
| [`loader/`](loader/) | The resident loader: the first 8 KB of flash |
| [`loader_update/`](loader_update/) | An app that replaces that loader |
| [`bringup/`](bringup/) | The bring-up image, and `recovery.py`, the recovery test |
| `flash.py` | Flashes an app, or installs the loader |
| [`tools/no_ch375.c`](tools/no_ch375.c) | Lets `wchisp` run on Windows without WCH's driver |

## Build

WCH's SDK is not in this repository and none of its code is compiled in: only
its register headers are read. Get <https://github.com/openwch/ch570> and point at its `EVT`
folder. Any mainline RISC-V GCC works; this was built with the Zephyr SDK's 12.2.

```
cmake -G Ninja -S radiant/port/ch572/bringup -B build/bringup
      -DCMAKE_TOOLCHAIN_FILE=<repo>/radiant/port/ch572/riscv-gcc.cmake
      -DRISCV_GCC_PREFIX=<...>/riscv64-zephyr-elf-
      -DCH572_SDK_DIR=<...>/ch570/EVT
cmake --build build/bringup
```

`loader/` builds the same way. `loader_update/` also needs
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
starts it.

The loader runs first after every reset. It starts the app, or stays when:

| Reason (`why` in its answer to `s`) | When |
|---|---|
| 1 | the app was asked to make way, by the 1200 baud touch |
| 2 | the app ran 20 s and no USB host had set it up |
| 3 | three starts in a row did not last 5 s: faults or hangs |
| 4 | there is no app, or a transfer stopped half way |

With an app to go to and no command for 30 s it starts the app again, except
after reason 3 while a PC is connected. The watchdog (0.33 s) is running before
the app's first instruction, so an app that hangs at once comes back too.

Reason 2 is for the bench. A product, which runs without USB, sets
`CH572_RESCUE_USB_MS` to 0.

What still needs the button: an app that feeds the watchdog and keeps USB up but
never calls `ch572_board_poll()`'s checks, one that erases the loader, or a power
cut in the tenth of a second in which `loader_update` replaces it. For the
first, three presses of RST less than 5 s apart should do instead, by design; that
has not been tried.

`bringup/recovery.py` flashes images that fault, hang and lose USB on purpose, and
cuts transfers short. All 8 cases passed on 2026-12-25.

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
on our own board. No closed library or ROM was read or disassembled (ADR 0002).
