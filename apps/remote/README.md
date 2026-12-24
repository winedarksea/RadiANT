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
  leaves a master that has no window or not the one wanted: it closes the
  channel and searches again with that device number on the radio's
  exclusion list (`excluded` in `rm status`, the 4 most recent). If the
  candidate fades, the search is for its number only. The pairing (slot, device number,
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
  Phase 0B spike remote's link, without its bench instrumentation). For a
  standby-grid kind (seat post, suspension, gear changer) it opens at 273
  counts, for a pairing, a join and a press alike, and stays there until it
  closes (`rm_channel_period`, docs/radiant-actuator.md 13.1). The stored
  period stays 8190, the message period that the waits are counted in.
- **A new session** at the component (it lost power): the remote learns
  the session from page 48, joins again with Request Control, and the
  next press goes through. The press made while it had no session is
  refused (`-EAGAIN`). A restart it did not hear of shows as an input the
  radio delivered and nobody answered: after 400 ms (or two messages) the
  remote asks for page 48 (page 70, at most 3 times, 1 s apart) and keeps
  the channel open meanwhile. That press is lost, never sent again; the next
  one runs. `rm status` counts these as `unanswered`.

`src/rm_link.c` holds all of this and is kernel-free; `src/main.c` is the
radio, buttons and settings. `tests/link` runs `rm_link` against
`apps/equipment`'s glue and stub kind over a simulated channel on
native_sim. `tests/radio` runs `src/main.c` and `src/main_multi.c`
themselves on a simulated radio, with two gear changers on the air.

`rm status` shows the link, with the period the channel listens at (273
counts on a standby-grid kind) and the message period beside it.

`rm forget` forgets the pairing at once, also in settings, and then asks the
component to free the slot (Request Control, then Remove Controller of its own
slot; owner ruling 114), for at most 3 s. It says which of the two happened: *the
component freed its slot*, or *forgotten here* when it was refused or no answer came.
Without an answer the slot can be free or not: the removal may have run and its answer
been lost, though the lever asks again under the same counter. A slot that did stay is
the component's until its button is held for 10 s, or an app removes it. `rm pair` over
a pairing does the same first, so a lever that pairs again and again does not fill the
component's table. A pod with several pairings leaves the one named, or all; the others
go on, and `rm pair` waits for a place that is being left. The levers have no button
for it.

## A pod with several pairings (`CONFIG_REMOTE_MULTI`)

`shift_pod_multi.conf`: one pod drives several components, pairing *i* an
`rm_link` of its own on ANT channel *i* (`CONFIG_REMOTE_LINKS`, 2–4;
`src/main_multi.c` is built instead of `src/main.c`). `rm pair <type>`
takes the next free pairing; a full pod refuses and never drops one.
Pairing 0 is stored as `rm/pair` (a single pod built again keeps its
pairing), pairing *i* as `rm/pair<i>`, the routes as `rm/route`.

Every control has **one** route, never two (docs/radiant-shifting.md
3.6): by default `rm_route_rule()` (`src/rm_multi.c`) by its function and
what each pairing is: the front functions (`0x12`–`0x14`) to the gear
changer whose declaration 16 says *front* (else the first gear changer),
*harder*, *easier* and *adjust* to the first one that is not a front,
the generic functions (`0x09`–`0x0C`) to the first pairing that is not a
gear changer, anything else to the first pairing.
`rm route <control> <pairing|auto|none>` sets one by hand (stored). A
release and its keep-alives follow their press. `tests/multi` checks the
rule against `tools/ec_reference.py` `lever_route()`'s vectors
(`tools/gen_lever_route_vectors.py`, `tools/test_lever_route.py`).

## The lever on BLE (`CONFIG_REMOTE_BLE`)

`shift_lever_ble.conf`, built with `-DRADIANT_BACKEND=null`
(docs/radiant-dual-radio.md 5.4, 5.5): the lever is a BLE peripheral and a
GATT client of the component's Control Point; the component
(`apps/equipment` with `ble_remote.conf`) is the central. `rm pair`
advertises the pairing call (LE Limited Discoverable, service data under
alias `0x0007`, one byte: the rider role) for 30 s; the component, in its
remote window, connects and bonds. `rm forget` drops the bond here only: the
component knows the lever by its address and gives it the same slot at the next
pairing, so no slot is lost. The join is the RadiANT one (the
description, then Request Control). A press is an INPUT (`0x08`) write
with a new request sequence. The link stays up across presses and ends
after `CONFIG_REMOTE_BLE_IDLE_S` (20 minutes) without an input; the next
press advertises (without the call) and the component reconnects to its
bond. A write with no Control Point response in `RM_RETRY_MS` (300 ms) is
a miss (owner ruling 28): an INPUT missed is dropped and never written
again (ruling 23, the rider taps again), and the next input goes at once;
a join record or Request Control missed goes again unchanged. Two misses
in a row reset the link; any response clears the count, and so does a new
link (docs/radiant-shifting.md 3.4 rule 7). `rm status` prints the misses
(`missed`), the INPUTs dropped that way or with a link (`unknown`) and the
resets. `src/rm_ble.c` is kernel-free (`tests/ble` runs it against the
component's core and the service's BLE binding); `src/main_ble.c` is the
Bluetooth host glue.

## Restart after a crash or a hang

As `apps/equipment` (its README; `CONFIG_APP_RESTART`), without the check on
the radio: a lever has no channel open between presses. `rm status` shows what
happened. The procedure counters and the pairing are in settings, as after a
battery swap, and a button held during the restart sends no press.

Every bool symbol of the app defaults to n; `prj.conf` turns on what a
build needs.
