# RAM loader for PHY62xx images

The two [trainers](../README.md#the-trainers) have this loader too: read "trainer"
for "light" below. Loading from a trainer has not been tried yet.

The light in flash can load another image into RAM and run it, from its
serial console and without a button. The board can then be loaded again and
again, [whatever became of the last image](#getting-in-again). The loader writes
nothing to flash, so a reset brings back the light. (A light it loads still stores its last mode,
[in its own sector](../README.md#the-flash-the-light-writes).) This is how later images reach a PB-03F that is
already on the bench: spectrum_tx for the analyser, a light under test, or a
new light before it is worth a flash.

It began as the owner's 2026-12-17 bench loader
(`archive/benchmarks/2026-12-17-phy62xx-light/scripts/stage2.c` and
`s2load.py`). Since 2026-12-29 the stage 2 has a protocol with checksums and
leaves by itself. That version [has run on a PB-03F](#on-the-bench-2026-12-29),
but not in every case.

## How it works

1. `q` on the light's console makes the light **quiet**. It closes its
   channels and stops its light work, and answers
   `quiet, channels closed` once nothing is on the air. Only a reset (`R`)
   brings the light back.
2. `L <len> <sum>` (hex) takes the **stage 2** (`phy62xx_stage2.bin`, at most
   640 bytes) into the loader window. The light answers `ready`, reads the
   bytes and checks their byte sum: `ok 0`, or `bad <n>`.
3. `J` turns the radio off, checks the stage 2 again, turns interrupts off
   and starts it. It answers `s2 ready 2` (2 is the protocol).
4. The stage 2 takes the new image in frames of at most 512 bytes, each with a
   CRC-32 ([`stage2_core.h`](stage2_core.h) has the format). It answers `ok`, or
   `bad` once the line has been silent for 0.1 s, and `ramload.py` sends a refused
   frame again. A frame reaches the RAM only when its CRC is right, and only where
   an image may be: not over the ROM's data, nor over the stage 2.
5. The start frame carries the image's length and the CRC-32 of the whole image.
   The stage 2 compares that with what is in RAM, answers `go`, and starts the
   image at 0x1fff1838 as the boot ROM would. So noise, or an image with a piece
   missing, cannot be started.

   It does not check the image's first two words, the stack pointer and the entry
   address, as `J` checks the stage 2's own. There is no room: the smallest form
   of that check tried needs 24 bytes, and 16 are free. A whole image with bad
   words should crash, and end in a reset as any hang does (not tried).

[`ramload.py`](ramload.py) does all of it:

```sh
python radiant/port/phy62xx/loader/ramload.py COM18 build/pb03f_ble_bench/ble_bench.elf \
    --stage2 build/pb03f_ble_bench/phy62xx_stage2.bin --watch 10 --cmd s
python radiant/port/phy62xx/loader/ramload.py --dry <image.elf> --stage2 <bin>
```

Every image's build makes the `phy62xx_stage2.bin`, and they are all the same. One
from before 2026-12-29 is refused: it would wait for ever after a failed load.
`--dry` prints the `L` line and every frame without touching a port.

## Getting in again

`ramload.py` may be stopped and started at any time. It asks `q` once a second,
and every third time `R`, until a console says that it is quiet, for 90 s
(`--patience`). A load that fails half-way starts again by itself.

The table is for a trainer in flash, which reads its console for 1.5 s after
every start, before its radio. A light in flash answers too, once its radio runs.

| The board is | How the next `ramload.py` gets in |
|---|---|
| running an image with this loader: a light with its console, a trainer, `ble_bench` | `q` stops it |
| in the 1.5 s after a start | `q` stops it there |
| running a bench image without the loader: `rx_bench`, `spectrum_tx` | `R` resets it, then as above |
| quiet, or half-way through `L` | `L` gives up after half a second at most without a byte; `q` is answered again |
| in the stage 2, idle or half-way through a frame | It resets the chip 1.5 s after the last good frame, whatever else arrives |
| running an image that hangs or crashes, also before its first line | The watchdog resets it after about 2 s, a hard fault at once |
| running an image that uses up its stack at every start | It resets itself after about 4 to 8.5 s, or the watchdog does. Until then `q` stops it, if its console still works |
| running an image that feeds the watchdog but reads no console: a light built with `LIGHT_CONSOLE=0` | **By hand:** unplug the board, or press RST. Do not load such an image |
| switched off (`O 1` on the light) | **By hand:** its button, or as above |

The watchdog runs in every image that can start a stage 2: `phy62xx_board_init()`
starts it, and nothing in these images stops it. The stage 2 does not rely on it. It counts
its 1.5 s with a timer, and feeds the watchdog only after a good frame, so either
one alone ends it.

One small risk is left: a reset while the flash is being erased may leave the chip
in its boot ROM ([why](../README.md#the-flash-the-light-writes)), and then only RST
helps. Of these images only the light writes to flash.

The stage 2's own reset does not wait for an erase, as `R` does. It does not need
to for an erase begun before it: it resets 1.5 s or more after it started, and an
erase takes 0.4 s at most. It writes nothing to flash itself.

## Where the stage 2 runs

[`phy62xx_loader.ld`](phy62xx_loader.ld) places it at 0x1ffff980-0x1ffffc00.
That is inside the 2 KB of stack that
[`phy62xx.ld`](../phy62xx.ld) guarantees every image, so the light **reserves
nothing** for it. The light's linker script checks two things:

- the image's data ends below the window;
- at least 1 KB of stack lies above it.

The window is free only while the light is quiet. Its live frames are then a
few hundred bytes at the top of the stack. `L` also checks the stack pointer
itself before it writes.

A permanent 1 KB `.noinit` reservation was the first plan. It does not fit:
the light then used 56.6 KB of the 58 KB, and a reservation would have left 1.7 KB
of stack where the bench measured 1.66 KB in use.

The stage 2 runs in place with its stack at the top of SRAM, above the window. The
frame it is receiving, 528 bytes, is on that stack of 1 KB.
A loaded image's code and data must end below the window, as any image's
must by the same 2 KB floor.

## Sizes (2026-12-18, and 2026-12-24 where it says so)

| Image | SRAM used | Stack |
|---|---|---|
| Light before the loader | 56596 B | 2740 B ([that day's bench logs](../../../../archive/benchmarks/2026-12-18-mixed-light/con_a1.txt) show 1076 B never used) |
| Light with `q`/`L`/`J` (UART output buffer cut from 1024 to 512 B) | 56868 B | 2468 B |
| Light with the button, off, last mode and watchdog (2026-12-24) | 57176 B | 2160 B |
| The same without the console, so without the loader (2026-12-24) | 54520 B | 4816 B |
| Stage 2 (2026-12-29) | 624 of 640 B | top of SRAM |
| Light with the button and the console (2026-12-30) | 54016 B | 5320 B |
| The same with `PHY62XX_ROM_RAM=ON`, and so with group sync (2026-12-30) | 57152 B | 2184 B |
| spectrum_tx (`../spectrum_tx`), with the BLE reference frame (2026-12-24) | 10260 B | 48 KB |

A `T` test-transmit command in the light itself would have cost about 900 B
more and broken the 2 KB stack floor. So spectrum_tx is a separate image,
loaded with this loader.

## Tests

[`radiant/tests/phy62xx_loader`](../../../tests/phy62xx_loader/) runs the stage 2's
protocol on a PC: spoiled and cut frames, noise, silence, an image with a piece
missing. [`tools/test_phy62xx_ramload.py`](../../../../tools/test_phy62xx_ramload.py)
runs `ramload.py` against a board played in Python, from each state above that
needs no hand, and stopped at many points of a load. Neither shows that the chip's reset,
timer and watchdog do what the SDK's headers say; the bench below shows part of it.

## On the bench (2026-12-29)

On a PB-03F with light #23199 in flash, all built from commit 8495da54
([record](../../../../docs/evidence/bench/2026-12-29-lights.md#pb-03f-ram-loader)):

- the stage 2 loaded a 55 KB light, and the timing bench
  ([`ble_bench`](../ble_bench/));
- a load cut off after 3 s was followed by a good load, with no press;
- `X` (a deliberate hang) in a light loaded into RAM came back to the light in
  flash after 2.0 s, by the watchdog;
- `R` returned to the light in flash.

The next day it loaded both trainers and `ble_bench` several times, always from the light
in flash ([record](../../../../docs/evidence/bench/2026-12-30-pb03f-trainers.md)).

Not run: a hang with interrupts off, and a reset during a flash erase.

## On the bench (2026-12-18, the first version)

The light with the loader (47d6456d) was written to the PB-03F's flash through
the boot ROM (one reset press, `flash.py` from the 12-17 bench scripts), and
every word read back. It boots as light #23199.

Then, with no press, `ramload.py` loaded spectrum_tx into RAM: `q`, `L`, `J`
and both segments were taken in 1.8 s. `T 57 3 0` sent 1306 frames a second
on RF 57 for 7.8 s with none failed or refused, `H` stopped it, and `R` reset
the module back into the light in flash.
