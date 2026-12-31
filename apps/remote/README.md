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
  answered the remote is ready. A step that was delivered and not answered in
  400 ms (or two messages) goes again as the same command, which the component
  answers and does not run again; after 2.5 s it goes as a new one. In simulation
  a lever with two buttons joins in 0.25 s in a quiet room, and in 4 s (median) when
  30 % of all frames are lost. A new session of the component starts the join again.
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
- **Two levers at once**: both may answer the same beacon, and then the
  component hears neither, or only the stronger one. So an input that was not
  acknowledged goes again after a number of beacons that depends on the lever's
  slot: at once in slot 0, one beacon later in slot 1. In standby (4 beacons a
  second) a table gives the waits, so that every two levers of equal signal
  strength get a beacon to themselves inside the second. The front gear changer
  can still take it: until it is acknowledged, it repeats its answer to the first
  lever's press on every second beacon, as the lever in slot 1 does its press. In a
  simulation whose harness is not in this repository, with all three equally
  strong, 139 of 400 presses of slot 1 were lost, and 17 of 400 of slot 0, all
  shown. When the component hears one lever
  much better than the other, the weaker one's press can still be lost: in
  simulation 21 % of the presses made together awake and 43-52 % in standby, and
  the lever shows them. The first try never waits. A frame that the radio gives
  back without having sent it, which in standby it does 70 ms after every beacon, is no
  try and goes again at once. The whole rule is in `src/rm_link.c`,
  above `retry_slow[]`.
- **Two levers and the component's answers**: a lever acknowledges every answer it
  hears, also one for another lever. When both do and their signals are about
  equally strong, the component hears neither and gives the answer up. The
  presses still run, but in simulation most of them are then shown as failed
  (100 % with no frame lost, about 70 % with 10 % lost), also when the second lever
  presses a second after the first, and after a restart of the component both
  levers can fail to get their control session back. With one
  signal clearly stronger none of this happens. Each lever asks for 10 s at most, and
  again at its next press. `CONFIG_REMOTE_QUIET_LEVER` ends
  it (none shown awake, at most 1.1 % out of standby at 10 % loss, and back in the
  session in at most 3.2 s, out of standby with a second press), on every lever of the component. It is **off, and only for the
  bench**: owner ruling 111 allows such a filter for front gear changers only.
  None of this has been measured on boards.
- **Every press to its end**: an acknowledgement does not say which lever it is
  for, so only the component's answer to a press, or to its *released*, confirms it.
  `rm status` counts the presses *confirmed*, *unconfirmed* (sent, and no
  answer that must be its own), *given up* (not sent within a second, or the link to the component was
  not up) and *refused* (the component answered that it does not run it, for
  example while its motor is busy). After one of the last three the light blinks
  fast. The press is not sent again: look at the gear, and press again if it did
  not change. An unconfirmed press may have run. A press with no gear left that
  way counts as confirmed, without a light.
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
  next press goes through. It asks for 10 s (`RM_REJOIN_MS`), the description
  included. A component that has gone by then keeps the pairing, the radio goes off,
  and the next press asks again. The press made while it had no session is
  refused (`-EAGAIN`). A restart it did not hear of shows as an input the
  radio delivered and nobody answered: after 400 ms (or two messages) the
  remote asks for page 48 (page 70, at most 3 times, 1 s apart) and keeps
  the channel open meanwhile. That press is lost, never sent again; the next
  one runs. `rm status` counts these as `unanswered`.

`src/rm_link.c` holds all of this for one pairing, and `src/rm_multi.c` several of
them and how one replaces another; both are kernel-free. `src/main.c` is the
radio and settings, `src/rm_buttons.c` the buttons and the light. `tests/link` runs `rm_link` against
`apps/equipment`'s glue and stub kind over a simulated channel on
native_sim. `tests/radio` runs `src/main.c` and `src/main_multi.c`
themselves on a simulated radio, with two gear changers on the air, and the buttons
on an emulated GPIO. `tests/replace` cuts the power at every write of a new pairing,
and `tests/btn` has the edges of every hold. `tests/ble_thread` runs `src/main_ble.c`, the
Bluetooth lever's thread and its sleep, on a stand-in for the Bluetooth host.

`rm status` shows the link, with the period the channel listens at (273
counts on a standby-grid kind) and the message period beside it, and how the newest
pairing attempt went.

## The buttons and the light

`REMOTE_BUTTON_PAIR` (`src/rm_btn.c`, `src/rm_buttons.c`, `apps/common/eq_hold.c`; on
in the `.conf` of the Feather and of the nRF52840 and nRF54L15 DKs; owner rulings 119,
123 and 124 of 2026-12-23,
`docs/radiant-dual-radio.md` 5.5). `REMOTE_BUTTONS` says how many buttons the lever has.

| Held for | Two buttons together, of two to four | One button (`shift_lever_left.conf`, `shift_lever_right.conf`, the Feather) |
| --- | --- | --- |
| 3 s | `rm pair` | `rm pair` when it has no pairing; otherwise *released* and nothing else |
| 12 s | A pairing under way ends, and the light warns. Letting go forgets nothing | |
| 15 s | | `rm pair` when it has a pairing |
| 20 s | `rm forget`, all of a pod's pairings | |

It pairs with the build's component type (`REMOTE_DEVICE_TYPE`), or with that of the
newest pairing when the build names none. Open the component's window first: a
component that is near and has no window is not asked a second time in one attempt.

What is an input (`src/rm_btn.h` has the rules):

- Every press goes at once, also one that overlaps another (ruling 123). A chord of any
  two buttons therefore works, and pairing with *harder* and *easier*
  (`shift_lever_two_button.conf`) toggles the front first, or shifts once each way.
- Of two buttons that went down less than 1 s apart and are both held on, each is
  *released* 0.4 s after its press (`RM_BTN_CUT_MS`), before the gear changer's 0.5 s hold
  delay. A first one that was past that goes with the second. No further press goes
  while both are held, nor after the 3 s until every button is up.
- A button that has been down for 1 s or longer goes on when another is pressed.
- One button sends *released* just before 3 s.
- A button held for 60 s (`CONFIG_REMOTE_HOLD_MAX_S`) counts as stuck, by a strap in a bag for
  example. Nothing more is sent for it until it has been let go, and the lever sleeps.
- A button that is down at power-on does nothing until it has been let go.
- A *released* that finds the queue to the radio's thread full goes a little later.

The log has a line for each button going down and up, with the time it was held, and one
when nobody looked at the buttons for more than 0.5 s: the hold then counts again.

The light is `led0`: a slow blink while ready to pair, on for 10 s when joined, a fast
blink for 3 s when a pairing failed or a press was not confirmed, on with short gaps for the warning, two long flashes when
forgotten.

## A new pairing over an old one

`rm pair` and the buttons (owner rulings 119 and 120; `src/rm_multi.h`):

1. The new component is paired and joined on a channel of its own. The old pairing goes on.
2. The new pairing's record is stored. This one write is the change.
3. The old record is blanked and its component asked to free the slot, as below.

When nobody answers in 30 s, the component is full, or the record cannot be stored, the
pairing has failed and the old one stays; so does an empty place. An old record that cannot
be blanked is tried again, 10 times, a second apart. After a power loss the lever has the old pairing or the new one,
whole. What such a loss can leave is a slot in use at a component: the new one's before
step 2, the old one's in step 3. The same component again takes a new slot, and its old one
goes after that; a table with no free slot refuses.


When one line of the log about a pairing that has gone appears late, look at its own time:
while another program types commands, the shell keeps a second waiting line until the next
one comes. The radio is off by then (`tests/radio`).

`rm forget` forgets the pairing at once, also in settings, and then asks the
component to free the slot (Request Control, then Remove Controller of its own
slot; owner ruling 114), for at most 3 s. It says which of the two happened: *the
component freed its slot*, or *forgotten here* when it was refused or no answer came.
Without an answer the slot can be free or not: the removal may have run and its answer
been lost, though the lever asks again under the same counter. A slot that did stay is
the component's until its button is held for 15 s, or an app removes it. A pod with
several pairings leaves the one named, or all; the others go on, and `rm pair` waits
until nothing leaves any more.

## A pod with several pairings (`CONFIG_REMOTE_MULTI`)

`shift_pod_multi.conf`: one pod drives several components (`CONFIG_REMOTE_LINKS`
places, 2–4), each with an `rm_link` and an ANT channel of its own, and one more of both
for a new pairing. A new pairing takes the place of the same component, else an empty
one, else that of the pairing **made longest ago** (owner ruling 120, 2026-12-23). The
records count the pairings, so that is known after a restart. They are stored as
`rm/pair` and `rm/pair<i>` with their place in them, the routes as `rm/route`
(`src/main_multi.c`). A lever with one place works the same way, with two records.

Every control has **one** route, never two (docs/radiant-shifting.md
3.6): by default `rm_route_rule()` (`src/rm_multi.c`) by its function and
what each pairing is: the front functions (`0x12`–`0x14`) to the gear
changer whose declaration 16 says *front* (else the first gear changer),
*harder*, *easier* and *adjust* to the first one that is not a front,
the generic functions (`0x09`–`0x0C`) to the first pairing that is not a
gear changer, anything else to the first pairing.
The lever takes that type once for each pairing, because the declaration has no
tag and anyone could send another. To correct a wrong one, pair again.
`rm route <control> <pairing|auto|none>` sets one by hand (stored). It names the
place, so when the pairing there is replaced the control goes to the new one. A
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
remote window, connects and bonds. The buttons and the light are as above. A
press blinks as failed when it was refused, got no answer or was never sent.
The lever subscribes to the component's Status for the reason of a refusal: a press
with no gear left gives no light. Nor does one that was taken and whose movement ends
*blocked* or *failed* later: as on RadiANT, the first answer to a press stands
(docs/radiant-actuator.md 14.4.1). Before that subscription, right after a
reconnection, a refusal gives none either. Over an
old pairing (owner ruling 119): the old bond and record stay until the new
component has answered Request Control, and then the new record is stored and the old
bond removed. When the record cannot be stored the pairing has failed and the new bond
goes instead. No shift goes during the call, since a lever has one link. A call nobody
answers leaves the old pairing. The old component is not told; it keeps its slot for this
lever's address, and gives it back at a new pairing. A lever that calls the
component it is already paired with is paired anew, in the slot it had: the component drops
its old bond when the lever has ended the link made with it.
`rm forget` drops the bond here only: the
component knows the lever by its address and gives it the same slot at the next
pairing, so no slot is lost. It finds then that the lever has no key, drops its own bond
and pairs anew, in its open window only. The join is the RadiANT one (the
description, then Request Control). A press is an INPUT (`0x08`) write
with a new request sequence. The link stays up across presses and ends
after `CONFIG_REMOTE_BLE_IDLE_S` (20 minutes) without an input; the next
press advertises (without the call) and the component reconnects to its
bond. For the first 1.28 s that is directed advertising at high duty, which names the
component and is heard in its short scan windows; then undirected, up to 10 s in all. Nobody else can hold that one link: outside the call the lever accepts
connections from its component's address only, and ends a link that is not encrypted
and subscribed within 3 s, or not joined within 10 s. A write with no Control Point response in `RM_RETRY_MS` (300 ms) is
a miss (owner ruling 28): an INPUT missed is dropped and never written
again (ruling 23, the rider taps again), and the next input goes at once;
a join record or Request Control missed goes again unchanged. Two misses
in a row reset the link; any response clears the count, and so does a new
link (docs/radiant-shifting.md 3.4 rule 7). The lever sleeps through up to 30
connection events, and listens at every one while an answer is awaited
(`listen_apply()`; with a controller other than Nordic's the latency is 5 instead). `rm status` prints the misses
(`missed`), the INPUTs dropped that way or with a link (`unknown`) and the
resets. `src/rm_ble.c` is kernel-free (`tests/ble` runs it against the
component's core and the service's BLE binding); `src/main_ble.c` is the
Bluetooth host glue.

## Between presses, and on a battery

With no channel or link open and nothing that has a time, the lever's own thread
sleeps: every build does this. A button, the radio, the Bluetooth host and the shell
wake it at once (`src/rm_wait.h` lists them all). In the simulated radio's test a press
opens the channel as fast after a long sleep as before, and the button's 15 ms debounce
is the rest. While a channel or a link is open the thread looks every 20 ms, as before.
A Bluetooth lever keeps its link for 20 minutes after a press, so it sleeps like this only
after that.

`lowpower.conf` is the battery build. It has no log, no console and no shell, and the
RadiANT lever releases its crystal between presses. **Build it with the board's sense
overlay**, or each button keeps a 16 MHz clock running:

```powershell
# the RadiANT lever, nRF54L15 DK
west build -b nrf54l15dk/nrf54l15/cpuapp apps/remote -- -DRADIANT_BACKEND=nrf `
    -Dremote_EXTRA_CONF_FILE="shift_lever_four_button.conf;lowpower.conf" `
    -Dremote_EXTRA_DTC_OVERLAY_FILE=boards/sense_wake_nrf54l15dk_nrf54l15_cpuapp.overlay

# the Bluetooth lever, nRF52840 DK
west build -b nrf52840dk/nrf52840 apps/remote -- -DRADIANT_BACKEND=null `
    -Dremote_EXTRA_CONF_FILE="shift_lever_ble.conf;lowpower.conf" `
    -Dremote_EXTRA_DTC_OVERLAY_FILE=boards/sense_wake_nrf52840dk_nrf52840.overlay
```

**Never on the Pro Micro**: a battery image has no USB, so the next image would need the
RST double-tap. CMake refuses it, because `rm uf2` needs the shell.

What goes with the shell:

- `rm pair 73` for a dropper, or any other type: the type has to be in the build
  (`CONFIG_REMOTE_DEVICE_TYPE=0x73`), and CMake refuses a RadiANT lever without one.
- `rm route`: every control keeps the route it has, the default one unless an earlier image
  with the shell stored another.
- `rm forget <pairing>`: the buttons of a pod forget all its pairings, never one.
- `rm forget` on a lever with one button: that lever cannot forget, only replace its pairing
  (hold for 15 s).

What still wakes a lever that nobody touches: its own thread every 5 s, to feed the
watchdog, with one item on the system work queue; and, on the RadiANT lever, the radio
library every 60 s. **Estimate, not measured:** about 3 µA for either lever between
presses, on both DKs' chips. `docs/battery-builds.md` section 11 says how that number is
made, what it leaves out, and how to measure it.

## Restart after a crash or a hang

As `apps/equipment` (its README; `CONFIG_APP_RESTART`), without the check on
the radio: a lever has no channel open between presses. `rm status` shows what
happened. The procedure counters and the pairing are in settings, as after a
battery swap, and a button held during the restart sends no press.

Every bool symbol of the app defaults to n; `prj.conf` turns on what a
build needs.
