# `archive/firmware/` — flash readbacks

Checked by: nothing — treat as narrative. The block counts and address ranges
quoted below are reproducible with the command in each section, but no test
runs them.

One `.uf2` file, moved here from the old top-level `backup/`. It is not a
release image and should not be flashed casually — see *What this is not* at
the end. It is kept because it is evidence for a claim the project makes
elsewhere, and re-obtaining it needs the board, a human to double-tap RESET,
and knowledge of what state the board was in at the time.

## Where it came from

The Adafruit nRF52840 bootloader mounts a mass-storage volume (`FTHR840BOOT`)
after a double-tap of RESET. Dragging a `.uf2` onto that volume programs the
board; *reading* `CURRENT.UF2` back off it dumps flash as UF2 blocks. The file
here is that readback.

This is not a curiosity — it is the only way to get data off this board. The
Feather has no debugger, so `CONFIG_USE_SEGGER_RTT` compiles and nothing can
read it. `diag.conf` instead commits the log to a reserved flash region, and
[`scripts/read_flash_log.ps1`](../../scripts/read_flash_log.ps1) recovers it
from exactly this readback. That script takes `-Uf2Path`, which is how a saved
readback is analysed offline:

```powershell
.\scripts\read_flash_log.ps1 -Uf2Path .\archive\firmware\CURRENT-readback.uf2
```

## Removed 2026-12-14: `CURRENT-after-0.8.0.uf2`

A second file, `CURRENT-after-0.8.0.uf2` (1,908,736 B, 3,728 blocks, SHA-256
`f01094c7142c43b3c297e96b800b8b89afd4c4de48405962f79f5053e8db2d0e`), was a
whole-flash readback of a Feather running the sdk-ant dongle build. Its
application linked `libant.a`, so it carried Nordic/Garmin proprietary object
code that this project has no right to redistribute. It was deleted, and
removed from the repository's history, on 2026-12-14. Do not re-add it or any
other sdk-ant-linked image.

The one fact it documented is kept here as a recorded measurement: **bootloader
0.8.0 dumps `0x1000`–`0xEA000`**, which stops short of the `0xEC000` end of the
code partition. The readback reported both log slots (`0xE6000`, `0x40000`) as
present-but-unwritten. That is the window the flash-log offsets in `README.md`
are chosen against. To re-check it after changing
`CONFIG_ANT_DONGLE_FLASH_LOG_OFFSET` or `_ALT`, take a fresh whole-flash
readback of a board running a `radiant` or `stub` build (no `libant.a`) under
bootloader 0.8.0 and run the command above on it. If that readback is worth
keeping, commit it here in place of the removed file.

## `CURRENT-readback.uf2` — 46,592 B, 91 blocks, `0x26000`–`0x2BB00`

SHA-256 `b0253014d9523fd6031d21ad493c1ab6ccbffcc5610ba7d24cfb055b21ca5d46`

An early readback, from a bootloader that exposed only as far as the last page
it considered programmed. It covers 23,296 bytes of application starting at
the Feather's `0x26000` link address and nothing else — both log slots are
reported as *outside the readback range*, which is the failure mode the second
log copy at `0x40000` exists to work around.

The image is a minimal bring-up build, not a dongle: its devicetree strings
name `clock@40000000`, `gpio@50000000`, `gpio@50000300` and `uart@40002000`,
and there is no USB device node among them. Built with NCS v3.2.4 / Zephyr
4.2.99. It does not link sdk-ant.

**What it is for.** It is the worked example of the truncated-readback problem.
`read_flash_log.ps1` prints `slot 0xE6000 : outside the readback range` against
it, which is the message a reader will otherwise meet for the first time on a
board they are already confused about. Point the script at this file to see
what that looks like when it is expected, before deciding whether a live board
is showing the same thing for the same reason.

## What this is not

It is **not** a flashable release image and not a rollback path. Do not drag it
onto `FTHR840BOOT`: it is a partial dump of a bring-up build with no USB in it,
and flashing it produces a board that enumerates as nothing.

To install firmware, take `ant_dongle.uf2` from a release or build it — see
`README.md`. To capture a fresh readback, double-tap RESET and copy
`CURRENT.UF2` off the mounted volume.
