# RAM loader for PHY62xx images

The two [trainers](../README.md#the-trainers) have this loader too: read "trainer"
for "light" below. Loading from a trainer has not been tried yet.

The light in flash can load another image into RAM and run it, from its
serial console and without a button. The loader writes nothing to flash, so a
reset brings back the light. (A light it loads still stores its last mode,
[in its own sector](../README.md#the-flash-the-light-writes).) This is how later images reach a PB-03F that is
already on the bench: spectrum_tx for the analyser, a light under test, or a
new light before it is worth a flash.

The protocol is the owner's 2026-12-17 bench loader
(`archive/benchmarks/2026-12-17-phy62xx-light/scripts/stage2.c` and
`s2load.py`), moved into the light's own console.

## How it works

1. `q` on the light's console makes the light **quiet**. It closes its
   channels and stops its light work, and answers
   `quiet, channels closed` once nothing is on the air. Only a reset (`R`)
   brings the light back.
2. `L <len> <sum>` (hex) takes the **stage 2** (`phy62xx_stage2.bin`, at most
   512 bytes) into the loader window. The light answers `ready`, reads the
   bytes and checks their byte sum: `ok 0`, or `bad <n>`.
3. `J` turns the radio off, checks the stage 2 again, turns interrupts off
   and starts it. It answers `s2 ready`.
4. The stage 2 takes the new image's segments: `S` addr len bytes sum
   (little-endian), answering `ok`, `bad` or `timeout` for each. It refuses
   any segment that would reach itself. `G` starts the image at 0x1fff1838,
   as the boot ROM would.

[`ramload.py`](ramload.py) does all of it:

```sh
python radiant/port/phy62xx/loader/ramload.py COM18 build/pb_spec/spectrum_tx.elf \
    --stage2 build/pb_ldr/phy62xx_stage2.bin --watch 10 --cmd "T 57 3 0"
python radiant/port/phy62xx/loader/ramload.py --dry <image.elf> --stage2 <bin>
```

`--dry` prints the `L` line and every segment without touching a port.

## Where the stage 2 runs

[`phy62xx_loader.ld`](phy62xx_loader.ld) places it at 0x1ffffa00-0x1ffffc00.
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

The stage 2 runs in place with its stack at the top of SRAM, above the window.
A loaded image's code and data must end below the window, as any image's
must by the same 2 KB floor.

## Sizes (2026-12-18, and 2026-12-24 where it says so)

| Image | SRAM used | Stack |
|---|---|---|
| Light before the loader | 56596 B | 2740 B |
| Light with `q`/`L`/`J` (UART output buffer cut from 1024 to 512 B) | 56868 B | 2468 B (the bench used 1664) |
| Light with the button, off, last mode and watchdog (2026-12-24) | 57176 B | 2160 B |
| The same without the console, so without the loader (2026-12-24) | 54520 B | 4816 B |
| Stage 2 | 472 of 512 B | top of SRAM |
| spectrum_tx (`../spectrum_tx`), with the BLE reference frame (2026-12-24) | 10260 B | 48 KB |

A `T` test-transmit command in the light itself would have cost about 900 B
more and broken the 2 KB stack floor. So spectrum_tx is a separate image,
loaded with this loader.

## On the bench (2026-12-18)

The light with the loader (47d6456d) was written to the PB-03F's flash through
the boot ROM (one reset press, `flash.py` from the 12-17 bench scripts), and
every word read back. It boots as light #23199.

Then, with no press, `ramload.py` loaded spectrum_tx into RAM: `q`, `L`, `J`
and both segments were taken in 1.8 s. `T 57 3 0` sent 1306 frames a second
on RF 57 for 7.8 s with none failed or refused, `H` stopped it, and `R` reset
the module back into the light in flash.
