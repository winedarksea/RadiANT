# RadiANT remote

A lever or button pod: the RadiANT controller of one Equipment Component
(`docs/radiant-actuator.md`), built on `radiant_act_controller.h`. It pairs
with a component, joins it, and sends each press as a one-frame `ri` input.

```
west build -b promicro_nrf52840/nrf52840/uf2 apps/remote -- -DRADIANT_BACKEND=nrf
west build -b nrf54l15dk/nrf54l15/cpuapp apps/remote -- -DRADIANT_BACKEND=nrf
```

The Pro Micro and Feather board `.conf` files add UF2 output and `rm uf2`
(a reboot to the bootloader over USB); a Pro Micro build without
`CONFIG_REMOTE_UF2_REBOOT` fails at CMake, so no image needs the RST
double-tap.

## What it does

- **Pairing** (`rm pair [<device type hex>] [app]`): with the component's
  window open (`eq pair remote` on `apps/equipment`), the remote searches
  for a master of that device type on transmission type `0x05`, runs the
  X25519 pairer against the first candidate (page 61, section 28.1) and
  excludes a master that refuses it. The pairing (slot, device number,
  key, counter block, broadcast key) is stored in settings (`rm/pair`)
  before the counter block is used.
- **The join**: Request Control; on *not configured* it sends the control
  description (records 0, 1..n, 7) and Request Control again. Once
  answered the remote is ready.
- **Gear levers**: `shift_lever_two_button.conf` and
  `shift_lever_four_button.conf` pair with a gear changer (`0x67`) and
  give the buttons the gear functions (`0x10`-`0x13`);
  `shift_lever_left.conf` and `shift_lever_right.conf` are one-button pods
  that state their side (`CONFIG_REMOTE_SIDE`, record 0 byte 3) with the
  control unassigned, which the gear changer maps to *easier* or *harder*.
- **Inputs**: controls 0–3 are the board's `sw0`–`sw3` (those it has),
  with the functions `CONFIG_REMOTE_FN_SW0..3` (Increase, Decrease,
  Primary, Mode by default). A press is an `ri` frame (pressed), *held*
  every `CONFIG_REMOTE_KEEPALIVE_MS` while down, and *released*. A lost
  acknowledgement sends the same frame again, which the component
  answers without running it twice. `rm press <control> [ms]` drives them
  from the shell.
- **The channel**: a slave on the component's channel, open only while
  something is queued and `CONFIG_REMOTE_LINGER_MS` after, so a press
  opens it and goes in the reply slot of the first beacon heard (the
  Phase 0B spike remote's link, without its bench instrumentation).
- **A new session** at the component (it lost power): the remote learns
  the session from page 48, joins again with Request Control, and the
  next press goes through. The press made while it had no session is
  refused (`-EAGAIN`).

`src/rm_link.c` holds all of this and is kernel-free; `src/main.c` is the
radio, buttons and settings. `tests/link` runs `rm_link` against
`apps/equipment`'s glue and stub kind over a simulated channel on
native_sim.

`rm status` shows the link; `rm forget` drops the pairing.

Every bool symbol of the app defaults to n; `prj.conf` turns on what a
build needs.
