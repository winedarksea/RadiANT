# RadiANT Equipment Component

One app for every Equipment Component kind (`docs/radiant-actuator.md`): a
seat post, a fan, a light, a shifter, a strength machine. The protocol is
`radiant_act_core` (`radiant/include/radiant/radiant_act_core.h`); this app
is the board around it: the component's own RadiANT master channel, the
retained session block, the settings records, a shell, and the kind's
hardware. Which kind it is comes from Kconfig; which radios from an overlay.

```
west build -b nrf54l15dk/nrf54l15/cpuapp apps/equipment -- \
    -DRADIANT_BACKEND=nrf -Dequipment_EXTRA_CONF_FILE=ant.conf
```

Under sysbuild the overlays go in as `equipment_EXTRA_CONF_FILE` (a plain
`-DEXTRA_CONF_FILE` is not passed to the app's image). Built for
`nrf52840dk/nrf52840`, `nrf54l15dk/nrf54l15/cpuapp` and the Adafruit
Feather nRF52840 (`adafruit_feather_nrf52840/nrf52840/uf2`, whose board
`.conf` adds UF2 output and `eq uf2`, a reboot to the bootloader over USB).
The Pro Micro has the same board files: only images that reboot over USB.

## Overlays

| file | what it adds |
| --- | --- |
| `ant.conf` | RadiANT only: the master channel, the standby grid in the radio (`CONFIG_RADIANT_MASTER_STANDBY`) |
| `ble.conf` | BLE only: the Equipment Component GATT service (`radiant/src/ble/radiant_ble_ecomp*`, section 23) served by `src/eq_ble.c` |
| `dual.conf` | both, through the MPSL gate (two timeslot sessions); grant extension for bursts (`CONFIG_RADIANT_GATE_MPSL_EXTEND`) and, for the standby-grid kinds, the adaptive transmit lead (`CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD`, implied by `EQUIPMENT_MPSL_FAST_MASTER`): on pending bench B0 (owner ruling 21), off again if B0 finds issues; the same kinds get the grown transmit (`CONFIG_RADIANT_GATE_MPSL_TX_GROW`) and a 27-byte controller data length (`CONFIG_BT_CTLR_DATA_LENGTH_MAX`), which keep BLE advertising and connection events from refusing as many slots, and they ask a central for peripheral latency 3 at their 15 ms interval (`CONFIG_BT_PERIPHERAL_PREF_LATENCY`, owner ruling 2026-12-20: a central's write can wait up to 60 ms) |
| `ble_remote.conf` | after `ble.conf` or `dual.conf`: the central of BLE remotes (`src/eq_ble_remote.c`, dual-radio 5.4/5.5): answers one pairing call in a remote window, reconnects its bonded remotes; the lever is `apps/remote` `shift_lever_ble.conf` |
| `<kind>_<device>.conf` | a kind on a device: `CONFIG_EQUIPMENT_KIND_<X>=y` and its options, e.g. `stub_devkit.conf` |
| `brake_lever.conf`, `brake_abs.conf` | the brake, reference devices 1 and 2 (future-components section 6); `eq brake` drives the sensors. On BLE add `brake_ble.conf` after the radio overlay (the service's kind 3) |

A build takes one radio overlay and at most one kind overlay:
`-Dequipment_EXTRA_CONF_FILE="ant.conf;stub_devkit.conf"`. With no kind
overlay the stub kind is built.

`CONFIG_RADIANT_BLE_ECOMP_L4_ALL=y` (level 4 for every BLE operation,
section 10.2) also makes the component declare level 4 (`ble_level4`,
`eq_glue_config`). If the BLE service fails to start, the core stops
declaring BLE and the log says so.

## The channel

The component is the master, on its own device number
(`CONFIG_EQUIPMENT_DEVICE_NUMBER`, 0 = folded from the chip's id), its
device type, transmission type `0x05`, RF 57, the ANT+ network key. The
period is the kind's observer period (`struct radiant_act_config`):

| kind's period | channel period | messages |
| --- | --- | --- |
| 8190 (standby grid: seat post, shifter) | 273 | every slot awake; one slot in 30 in standby |
| 4096 (8 Hz) | 4096 | every period |
| 8192 (fan, the default) | 8192 | every period |

`src/eq_glue.c` maps one to the other (`eq_glue_period`) and turns the
core's slots into a broadcast or a two-packet tagged burst; it is
kernel-free and tested on native_sim (`tests/glue`).

On the standby grid every one-frame page is repeated over 30 slots, so a
listener at 8190 counts meets it in whichever slot it hears
(`docs/radiant-actuator.md` 13.3). `tests/grid` runs a lever's pairing, join
and presses, and a rear's grouping with a front, for a listener in each of
the 30 slots. The pairings run once more with page 60 and page 48 messages
lost for longer than the usual gaps.

With `ble_remote.conf` the component scans for a BLE lever's call only in a
remote pairing window: 30 ms every 300 ms until it hears one, then 30 ms
every 60 ms while it collects calls and connects (`src/eq_ble_call.h`).

## Adding a kind

A kind is three files in this app, plus its protocol half under
`radiant/src/profiles/` (Phase 4):

1. **`src/Kconfig.kind_<x>`** extends the kind choice (the app's Kconfig
   picks these up with `orsource "src/Kconfig.kind_*"`):

   ```
   choice EQUIPMENT_KIND
   config EQUIPMENT_KIND_<X>
   	bool "<x>"
   endchoice
   ```

   Options of the kind go below it, `depends on EQUIPMENT_KIND_<X>`, each
   default n (or a number).

2. **`src/kind_<x>.c`** (CMake globs `src/kind_*.c`) is wrapped in
   `#if defined(CONFIG_EQUIPMENT_KIND_<X>)` and defines the one
   `const struct eq_kind eq_kind` (`src/eq_kind.h`): its name, component
   kind, device type, the `radiant_act_kind_ops`, a `configure` hook that
   fills the kind's part of `struct radiant_act_config` (observer period,
   motion ops, lock, ...), an `init` hook for the hardware and, on BLE, `ble`:
   the kind's Data characteristic (`struct radiant_ble_ecomp_kind`). Two kinds in
   one build fail at the link (two `eq_kind`).
   A kind with its own GATT Data characteristic also sets `.ble` to its
   `struct radiant_ble_ecomp_kind` (NULL: the binding's default).

3. **`<x>_<device>.conf`** at the app root selects it on a device.

`src/kind_stub.c` is the worked example: a manufacturer kind that moves a
number 0–100 (`eq stub` in the shell) and answers every class the core
leaves to the kind. A kind's own ztests belong beside its ops in
`radiant/tests/`; add a case to `tests/glue` only for what the app adds.

`src/kind_fan.c` is the fan (kind 8, `0x62`; ops in
`radiant/src/profiles/radiant_act_fan.c`). `fan_three_speed.conf` is the
three-speed open-loop fan that stops after T; `fan_continuous.conf` the
continuous fan with a tachometer and oscillation. Add `fan_ble.conf` after
`ble.conf` or `dual.conf` for the BLE kind number. Shell: `eq fan`,
`eq fan speed <0-100>` (the fan's own buttons), `eq fan auto <0-100>
[reason]` (an automatic change) and `eq fan tacho <ok|fail>`.

`src/kind_aero.c` is the active aero element (kind 4, `0x64`; ops in
`radiant/src/profiles/radiant_act_aero.c`). `aero_helmet_vent.conf` is the
two-position open-loop helmet vent (future-components section 6 device 3);
`aero_panel.conf` the measured panel with input records and the sample
speed automation (device 4). `CONFIG_EQUIPMENT_AERO_SPEED_SENSOR=y` (with
`ant.conf` or `dual.conf`) opens a second channel that hears one ANT+ speed
sensor directly. Add `aero_ble.conf` after `ble.conf` or `dual.conf` for the
BLE kind number. Shell: `eq aero`, `eq aero move <0-100>`, `eq aero lock`,
`eq aero mode <manual|auto>`, `eq aero speed <0.01 m/s>`, `eq aero auto
<0-100> [reason]` and `eq aero jam`.
`src/kind_tire.c` is the tire (kind 5, `0x65`; ops in
`radiant/src/profiles/radiant_act_tire.c`), one of the reference devices of
future-components section 6: `tire_reservoir.conf` (device 5, both
directions, the reservoir page, a static-only reading),
`tire_wheel_pump.conf` (device 6, inflate only, waits for wheel speed) and
`tire_deflate_vent.conf` (device 7, deflate only). The installation limits
1500-6000 hPa are written at first start (`EQUIPMENT_TIRE_LIMITS`, set by
those overlays; off by default, 5.4). Add
`tire_ble.conf` after `ble.conf` or `dual.conf` for the BLE kind number;
Tire Data (21 bytes) is read only while the service's value size is 20.
Shell: `eq tire`, `eq tire read <hPa>|invalid|ok`, `eq tire wheel <0.1
m/s>`, `eq tire hot <on|off>`, `eq tire empty <on|off>`, `eq tire leak
<0.1 hPa/s>` and `eq tire reservoir <level> <10 hPa>`.

`src/kind_strength.c` is strength (kind 6, `0x66`; ops in
`radiant/src/profiles/radiant_act_strength.c`). One overlay per reference
device of `docs/radiant-strength.md` 1.2: `strength_rep_counter.conf`,
`strength_bar_imu.conf`, `strength_lpt.conf`, `strength_flywheel.conf`,
`strength_machine.conf`, `strength_pneumatic.conf` and
`strength_force_gauge.conf` (`CONFIG_EQUIPMENT_STRENGTH_CLASS` 1-7), each
with the simulated rep or hold pattern on. Add `strength_ble.conf` after
`ble.conf` or `dual.conf` for the BLE kind number. Shell: `eq strength`,
`eq strength rep [mcv]`, `eq strength hold [10ms] [peak N]`,
`eq strength start [target]`, `eq strength end`, `eq strength phase <0-6>`
and `eq strength sim <on|off>`. History is RAM only (lost at a power loss).
`CONFIG_EQUIPMENT_STRENGTH_ACCEPT=y` adds `eq strength accept [stop]`: 600
attempts at 120 a minute in sets of 10, with every transmitted attempt head
logged; `tools/ant_strength_accept.py` runs and judges it (bench block B6).

`src/kind_dropper.c` is the dropper seatpost (kind 1, `0x73`; ops in
`radiant/src/profiles/radiant_act_dropper.c`). `dropper_powered.conf` is the
powered post that extends after T; `dropper_passive.conf` the hydraulic
post with an electric valve (release only). Add `dropper_ble.conf` after
`ble.conf` or `dual.conf` for the BLE kind number. Shell: `eq dropper`,
`eq dropper force <down|up|none>` (what moves a released passive post) and
`eq dropper at <0-100>` (the rider puts the simulated post there).

`src/kind_suspension.c` is the suspension element (kind 2, `0x74`; ops in
`radiant/src/profiles/radiant_act_suspension.c`). `suspension_fork.conf` is
the reference fork (open, support, firm, lock); `suspension_shock.conf` the
reference rear shock (open, support, firm) with a travel sensor and the
fallback setting after 30 s of communication loss. Both run the scripted
automatic mode (`EQUIPMENT_SUSPENSION_SIM`: every 5 s the next setting, in
mode automatic). Add `suspension_ble.conf` after `ble.conf` or `dual.conf`
for the BLE kind number. Shell: `eq susp`, `eq susp auto <id> [reason]`,
`eq susp at <id>` (the simulated element is at that setting now) and
`eq susp travel <0.1 mm|none>`.

`src/kind_shifting.c` is the gear changer (kind 7, `0x67`; ops in
`radiant/src/profiles/radiant_act_shifting.c`, `docs/radiant-shifting.md`).
`shifting_rear.conf` is device 3, the 12-speed primary rear, with an
in-process front member (`EQUIPMENT_SHIFTING_SIM_FRONT`) so a forwarded
front press runs on one board; `shifting_front.conf` device 4, a two-gear
front with trim that trims by the heard rear gear; `shifting_hub.conf`
device 5, an 8-speed hub with a ratio table. Add `shifting_ble.conf` after
`ble.conf` or `dual.conf` for the BLE kind number. Shell: `eq gear`,
`eq gear impact`, `eq gear auto <gear> [reason]`, `eq gear protect <mask>`,
`eq gear hear <gear> [age ms]`, `eq gear wake`, `eq gear time` (when the
last step of one gear began, by this board's clock, and what it shows now) and
`eq gear link on|off`.
Levers: `apps/remote` with `shift_lever_two_button.conf`,
`shift_lever_four_button.conf`, `shift_lever_left.conf` or
`shift_lever_right.conf`.

The member on another board (`EQUIPMENT_SHIFTING_LINK`, `src/eq_fwd.c`):
`shifting_front_link.conf` after `shifting_front.conf`, where
`eq gear coordinator` gives the primary a coordinator slot and prints the
line to run on the rear, and `shifting_rear_link.conf` after
`shifting_rear.conf`, where `eq gear member <devnum> <slot> <key>` stores
it. The rear sends a forwarded command as broadcasts of page 62 on its own
channel until the front has answered (`EQUIPMENT_SHIFTING_RELAY`, on in both
link overlays; without it, as a 3-packet page 32 burst). The front, following
that channel, answers in the reply slot (page 48, the tagged page 33, its page
1 and 2). Its radio acknowledges only what is for it there, so that a lever on
the same channel gets its answers (`EQUIPMENT_SHIFTING_ANSWER_OWN`, on in
`shifting_front_link.conf`). The rear's own Request Control and Set Role go in at most 60 slots
a try, with a growing wait while the front does not answer (`EQ_FWD_OWN_SLOTS`
and the times after it in `src/eq_fwd.h`). While the rear has a slot on it,
the front sends its own beacon in one slot of 30, awake too: two 120 Hz grids
on one radio get in each other's way at about half of the offsets
(`docs/radiant-shifting.md` 5.1.1, `eq_glue_every()`). `shifting_leader.conf` (`EQUIPMENT_SHIFTING_LEADER`) adds the
stock ANT+ Shifting leader on channel 2 (device type `0x22`, section 9):
its gears from the gear changer and the member, page 2 from the auxiliary
inputs.

Grouping by buttons (`EQUIPMENT_SHIFTING_BUTTON_PAIR`, `src/eq_gpair.c`,
`docs/radiant-shifting.md` 3.6.1): `shifting_button_pair.conf` after either
link overlay. The rear is the pairer, as a controller is (actuator 28.1):

| Button | Shell | Front (device 4) | Rear (device 3) |
| --- | --- | --- | --- |
| hold 3 s, then a short press | `eq gear pair` | opens its configuration (app) window for 60 s | confirms stationary, then looks for a gear changer's app window for 30 s on channel 1 (proximity bin `EQUIPMENT_SHIFTING_PAIR_PROX_BIN`, power `EQUIPMENT_SHIFTING_PAIR_TX_LEVEL`), pairs, sends Request Control, and makes its slot the coordinator slot with Set Controller Role; stores it as `eq gear member` would, and only then removes its old slot |

`eq gear pair` closes a window that is open at the same gear changer, as the short press
does: with one for a remote open, 2 of 3 groupings failed on the bench (2026-12-23).
Front first, then the rear; `eq gear pair stop` on the rear ends a grouping
under way (its old grouping goes on, and the attempt's slot is removed); it
does nothing to one just made. `eq gear member` is refused until a grouping
and its clean-up are over. On a board with a button the hold is real
(`EQUIPMENT_BUTTON`, below); the shell does the same. `eq gear` shows how it goes on both, and the log says
each change: on the rear *looking for the front's window*, *exchanging
keys*, *joining*, *grouped* (member, slot), *failed*, *failed: no window
found*, *table full* or *refused: not stationary*; on the front *joined,
the primary's slot is N* or *the window ended, no primary joined*. The front ends its
window itself 10 s after a key exchange that went silent (owner ruling 112); to try
again, do both buttons again.

The new grouping is confirmed first, and the old one removed only after it
(owner ruling 105). A grouping that fails leaves the old one working: both
sides add *old group kept*. The front follows one coordinator slot, the newest,
and refuses the commands of any other; the slot is stored as settings `eq/gfol`,
with the one before it, which is only followed again when the new slot is
removed before its rear was ever heard. A rear whose front was grouped with
another rear is refused, stops, and `eq gear` says *the front follows another
rear: group again*; one that hears nothing says for how long. The old slot goes
right after the grouping is made, on the front's own channel. When the front's
table has no other room for Set Role, the old slot has a configuration app's role
until the new grouping is made (its place counts as the app's), and gets its own back
over the link when that fails, also after a restart (`eq/gver`; a new slot still at
the front is removed over the link first): `eq gear` says *not
grouped until the front answers*, or *NOT grouped any more: group again* when the front
refuses both slots. Slots left by earlier groupings go before the keys when the front
has no room.

A regrouping with the same front whose Set Role answer was lost ends *grouped,
not confirmed*. The rear keeps the new record (settings `eq/gver` marks it, and
names the old slot), confirms the slot with the front on the link before it
forwards anything, and logs *confirmed*, or goes back to the old slot and logs
*failed ... old group kept*. A front out of range says nothing, so the rear also
gives up after 60 s of its running time without work from the front (a
*busy* answer, a page 1 moving or with a request, a page 2 trim change),
or after 5 minutes in all (owner ruling 41; `EQ_FWD_VERIFY_QUIET_MS`,
`EQ_FWD_VERIFY_CAP_MS` in `src/eq_fwd.h`). It counts from the unconfirmed
result, or from boot when `eq/gver` is restored. With no old slot to go back to
it logs *the pairing must be repeated (record cleared)* and deletes `eq/gfwd`
and `eq/gver`: the rear is ungrouped and the next `eq gear pair` is a first
grouping.

A failed grouping removes its slot from the front again (owner ruling 100).
The failure is shown first; the clean-up takes at most 5 s more, or 2 s after
the front was last heard (`EQ_GPAIR_CLEAN_MS`, `EQ_GPAIR_CLEAN_SILENT_MS` in
`src/eq_gpair.h`), and logs *cleaned up, N slots removed, M kept for the next
grouping*. The slot is stored as settings `eq/gleft` before the front can
confirm it (3 records at most, the oldest dropped), so one that could not be
removed, or a power loss, is made good by the next grouping with that front.
A grouping given up as above becomes such a record too, and so does the old
slot of every regrouping (owner ruling 102). Once the link to the front is ready,
and while not being ridden, the rear removes it: at its own front over that link,
at another one on the search channel when it is found within 6 s
(`EQ_GPAIR_OTHER_MS`). Else it goes when the rear hears that front again, or at the
next grouping with it. After *table full*
the rear removes the leftovers it holds there, so group once more. `eq gear`
lists them. For the bench only, `EQUIPMENT_SHIFTING_PAIR_TEST` (default n)
adds `eq gear pair fail [role] [silent] [old]` on the rear: a grouping that fails
once the front has confirmed the slot; `role`: that hears no answer to Set
Controller Role; `silent`: and sends no clean-up, so the slot is left;
`old`: a grouping that succeeds and removes no slot after it, so the old one is
left.

The search channel's exclusion list takes the 4 most recent gear changers
left out, and the pairer refuses the older ones itself. While it groups the
rear beacons at the standby rate (`radiant_act_set_quiet`, 4 Hz), because
its own slots at 120 Hz take the air of its search. A command or a shift
gets the fast rate, and the normal rate is back when the action ends. A
board with one light shows them with the patterns of
`docs/radiant-dual-radio.md` 5.5. `eq gear coordinator` and `eq gear
member` stay for factory pairing.

Once grouped, the front listens to its own rear only. The first page 32
burst that its coordinator slot's key verifies locks the listening channel
to that rear's device number. The lock is stored as settings `eq/glst`,
and a regrouping, an ungrouping or `eq gear coordinator` lets it go. If
the front is grouped but still not locked 10 s after its channel opened,
found or lost a rear, or after the grouping (`EQ_FWD_SKIP_MS`), it is
following another bike's rear. It then reopens the channel with that rear
on the exclusion list (up to 4, in RAM only, emptied by the lock, a
regrouping or a reboot). A fifth rear, or 10 s of search that finds
nothing, starts the set again, so the front's own rear is never locked
out (owner ruling 31, `struct eq_fwd_skip` in `src/eq_fwd.c`). `eq gear`
shows the rear listened to, the lock and the rears skipped.

## The button, the light and a reset of the pairings

`EQUIPMENT_BUTTON` (`src/eq_button.c`, `apps/common/eq_hold.c`; on in the `.conf` of the
Feather and of the nRF52840 and nRF54L15 DKs) uses the board's first button (alias
`sw0`) and, if there is one, its first light (`led0`), for every kind
(`docs/radiant-dual-radio.md` 5.5, owner rulings 114, 118 and 129):

| Held for | What happens | Light |
| --- | --- | --- |
| 3 s | The window for a remote (`eq pair remote`), in every kind | slow blink |
| a short press while that window is open | The window for an app (`eq pair app`), or `eq gear pair` in a gear changer built with `EQUIPMENT_SHIFTING_BUTTON_PAIR` | double blink once a second |
| another short press | Closes it, or stops the grouping | off |
| 7 s | What the hold itself began ends again. Letting go from here on changes nothing | on, with a short gap twice a second |
| 15 s | Every pairing is removed | two long flashes; a fast blink for 3 s when it was refused or could not be stored |

The button wins: at 3 s its window replaces an app's window, or a grouping under way,
and at 7 s it closes. A window for a remote that was open before the hold goes on.

A short press is one of 40 ms to 1 s; with nothing open it does nothing. A button that
is down at power-on does nothing until it has been let go. The other short press of
5.5, *undo* while *joined* shows, is not built, and neither is the *joined* light. The
Pro Micro has no button.

The log says when the button went down, how long it was held, and when nobody looked at
it for more than 0.5 s: the hold then counts again from there.

`eq forget` does what the 15 s do, on every board. Both are refused while a source
says that the bike is ridden, or while the component moves (*stationary*, the rule
of the pairing window).

What goes (`src/eq_reset.c`): every RadiANT and BLE slot, every bond, an open window or
a grouping under way, the input map, and a gear changer's group (`eq/gfwd`,
`eq/gver`, `eq/gleft`, `eq/gfol`, `eq/glst`). What stays: the device number, the
parameters, the gear and the trim, the lock, the generation G of the broadcast root
(one more than before) and the pairing counter `eq/pairctr`. The mark `eq/reset` is
stored first and deleted last. A start that finds it does the rest before a
channel opens, so a power loss leaves all of it or none. When the new root
cannot be stored, every slot stays. When a later write fails, the pairings are gone
from RAM, the light shows *failed*, and no pairing window opens or grouping starts
until it is finished: by another reset, or by the next start.

A start tries four times, 250 ms apart. When the store still refuses, the component
starts all the same, without its controllers: every slot is empty in RAM, no window
opens, and its own controls work. When the new root is what could not be written,
`X_AUTH` stays closed (`docs/radiant-actuator.md` 28.2.4). The mark stays, so the slots
still stored come back at no later start.

With no controller to lose, nothing moves for communication loss (owner rulings 115 and
121, 2026-12-23). A powered post or a shock built to go to its safe position after 30 s
stays as it is until a remote, a coordinator or a head unit is paired and heard. This
is so when the component is new, after a reset, and after the last of them is removed.
Each slot's record says whether it was heard, so it also holds over a power cycle. A
remote that was heard and is silent still counts: the post extends and the shock opens
30 s later, also after a power cycle. A fan still stops after its last remote is
removed.

After a reset of the rear or of the front, group the two again (on each: hold for 3 s,
then a short press; the front first). The rear's old slot stays in the front's table until the front is reset too.

## Work items and their stack

A kind's work items run on the system work queue, and a call that opens,
closes or sends on a channel runs a whole scheduler pass there. The queue has
4096 bytes with the radio. Every build of this app and of `apps/remote` runs
`scripts/check_workq_stack.py` on the linked image and fails when the deepest
work item does not fit. It does not read the code of Nordic's closed libraries: a
call into one counts as 1024 bytes. A work item whose handler is not a constant is
counted as "not found" and not judged, so keep the radio out of those.

## Restart after a crash or a hang

`CONFIG_APP_RESTART` (on in `prj.conf`, also in `apps/remote`; code in
`apps/common/app_restart.*`):

- **A fatal error** (a fault, a stack overflow, `k_oops`, `k_panic`) resets
  the board. The nRF52840 images turn on the MPU stack guard for this: without
  it a stack overflow is not noticed. An assert of MPSL or the SoftDevice
  Controller does the same, and its file and line are kept.
- **A hang** ends in a watchdog reset after 20 s. The `eq` thread feeds the
  watchdog every 2 s, on a wakeup it has anyway, and only when the system work
  queue, MPSL's work queue and the Bluetooth receive queue have each run an
  item and the radio has reported something in the last 20 s. A silent radio
  therefore takes up to 40 s. A debugger that halts the CPU halts the watchdog.
- **The start after it is a cold one.** The retained session is not used: the
  last command may have run without its counter being stored, and would run
  again. The component draws a new session id (event 15, cause *fault reset*,
  actuator section 6), its controllers send Request Control again, and pairings
  and groups stay. Nothing moves by itself: each kind starts as after a power
  cut. A reset for another reason still resumes the session.
- **`eq status`** begins with the crashes and hangs since power-up, the last
  one (its reason, thread and address, or who did not answer) and the reset
  cause.
- **A board that keeps crashing** within a minute of its start restarts twice
  at once, then waits 5, 10, 20, 40 and from then on 60 s. While it waits it is
  off the air and moves nothing. The console works: `eq status` says how long.
- **Bench**: `CONFIG_APP_RESTART_TEST=y` adds `eq crash <how>`.

The watchdog of the nRF52 cannot be stopped and runs on through a software
reset. The Adafruit bootloader feeds it (since 0.2.0). An image without a
watchdog loaded with `eq uf2` is reset once, after at most 20 s.

## What the app keeps

- **Retained RAM** (`CONFIG_EQUIPMENT_RETAINED_RAM`): the core's session
  block (`radiant_act_retain`), sealed, rewritten after each message that
  ran, so a reset without a power loss, a crash or a hang keeps the session and
  its counters.
  That is each RadiANT message, also a forwarded command that a front gear
  changer hears on the rear's channel. *Session active* is in the block.
- **Settings** (`CONFIG_EQUIPMENT_SETTINGS`, subtree `eq/`): the core's NVM
  records (each slot, parameters, input map, lock, X_AUTH), written from a
  work item after the core asks. A failed X_AUTH write tells the core the
  flash is not OK. A board flashed as another kind keeps its paired
  controllers and keys, and starts with the new kind's own parameters, input
  map and lock state (`src/eq_glue.h`). Parameters and input maps stored by
  firmware from before 2026-12-21, which did not record the kind, are not
  restored; a lock is.
  A gear changer's trim (parameter 18) is stored 5 s after the last `TRIM`, in
  one write with the other parameters. On the nRF52840 a store sometimes has to
  erase a flash sector first (about once in 18 trims). That can stop the CPU, and
  with it the beacon, for about 85 ms.
- **Shell** (`CONFIG_EQUIPMENT_SHELL`): `eq status`, `eq pair [remote|app]`
  (opens the pairing window, as the component's own button would),
  `eq sessions` (the slots, which of them can be lost, and T), `eq faults [clear|raise <s> <p> <f>]`, `eq uf2`.

Every bool symbol of the app defaults to n; `prj.conf` turns on what a build
needs.
