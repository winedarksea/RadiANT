# Changelog

Notable changes only, newest first. Format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/); versions follow
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).

**This file has a length budget, like `README.md` does.** If it grows past
roughly 300 lines, drop the oldest entries rather than letting it become a
second copy of `git log` — a changelog nobody finishes reading is one nobody
reads.

## [Unreleased]

### Added

- The Matter and MQTT bridges (`apps/dongle_thread`) say after a crash what it
  was, in the log of the next start. A Matter controller can read it too, as the
  *SoftwareFault* event. *BootReason* no longer says "power on" after every start.
  The gear changer, lever and bike light apps now also restart at once after an
  assert of Nordic's radio library, instead of waiting for the watchdog.
- RadiANT on WCH's CH572 (`radiant/port/ch572`), a RISC-V chip with 12 KB of
  SRAM: a heart-rate sensor and a bike light that joins a light network, a USB
  console, and a resident loader, so the board is flashed and recovered with no
  button. Tested with a Garmin Edge 1040 and an nRF5340.
- The same chip runs a smart trainer (`radiant/port/trainer`) that ANT+ FE-C and
  Bluetooth FTMS control at once, on one radio, from `apps/smart_trainer`'s own
  files, with a simulated brake and rider. Its small BLE peripheral
  (`radiant/port/ble`) is a demonstrator, not a product. An app may pair with it for
  an encrypted link and does not have to, so a stranger can still take control
  ([docs](docs/ch572-ble-encryption.md)). A product names a pairing button and its light with
  `-DBLE_PAIR_BUTTON=<pin> -DBLE_PAIR_LIGHT=<pin>`: a new app can then start to pair only for 60 s after a
  3 s hold, and a 15 s hold erases every paired app. Not tried on a board.
- `ble_central.ps1 -Mode ftms-conformance -NoEncryption` tests a device that is not paired.
- A battery build of the levers (`apps/remote/lowpower.conf`), and in every build their
  thread sleeps between presses. The current is an estimate ([docs](docs/battery-builds.md),
  section 11), and nothing of it has run on a board. A button held for 60 s counts as stuck,
  and the lever sleeps until it is let go.
- A small controller that holds a target power with a brake
  (`apps/trainer/src/trainer_erg.h`), for real smart-trainer drivers too. It eases
  off when the rider slows instead of stalling them. Tried in simulation only.
- `apps/trainer`'s model can solve in integers (`TRAINER_MODEL_INTEGER`), for a chip
  without floating point.
- Heart-rate sensors answer a display's request for each page they send, so a
  Garmin Edge shows the sensor's manufacturer, serial number and versions. New
  heart-rate pages: capabilities (6), battery (7, once the node knows it) and
  device information (9).
- A radio engine for simple chips, shared (`radiant_radio_simple.h`), and the
  bike light as one source for every bare-metal chip (`radiant/port/light`).
- `apps/bike_light` builds as a starter light (`light.conf`): a button for the
  modes and for off (System OFF), the last lit mode kept in flash, a watchdog
  and the battery level. `module.conf` checks a certified module's transmit
  settings at build time. `radiant_light_master_set_local_mode()` holds a mode
  picked on the light until a controller asks for something else;
  `radiant_light_master_leave()` ends its network before it switches off. A
  press puts a number of the light's own on page 1, as Garmin's lights do, so
  an Edge in Auto notices it and goes to Individual.

- The PB-03F light (`radiant/port/phy62xx/light`) has the same button, off, last
  mode and watchdog. Its button was tested only from the console.

- Bluetooth FTMS data records for cross trainers, step climbers, stair climbers
  and rowers: encoder, splitting and decoder (`radiant_ble_ftms_data.h`,
  `radiant_ble_decode.h`). Library only, not tried on air: no app sends them.

- Two radio core options for MPSL builds, off by default and simulated only:
  `CONFIG_RADIANT_SCHED_HELD_RETRY_ALWAYS` (a refused slot is tried again
  every 1 ms with a second channel too) and
  `CONFIG_RADIANT_SEARCH_PAST_UNANSWERED` (a search does not end on a burst
  it cannot acknowledge). ADR 0021 decisions 17 and 18.

- The MQTT bridge can open its pairing window for one profile:
  `open <profile>` on `radiant/<bridge>/pairing/set` (also `open` and
  `close`), answered on `pairing/result`. Every self channel then searches
  only that profile for the whole window. `CONFIG_ANT_DONGLE_MQTT_PAIRING`,
  default n.

- The ANT+ bike light can offer mode 61, dark except when braking
  (`brake_only_mode`, `CONFIG_BIKE_LIGHT_BRAKE_ONLY_MODE`, default n). Mode 0
  stays truly off: no brake lights it.

- The MQTT bridge publishes crank cadence from a power meter or a smart trainer.
  Cadence from a running-dynamics sensor now has its unit too, `1/min`; Home
  Assistant may say once that the unit has changed.

- The MQTT bridge can pair an ANT+ bike speed sensor (`0x7B`):
  `CONFIG_ANT_DONGLE_BIKE_SPEED`, default n.

- The Equipment Component Service (`docs/radiant-actuator.md`, provisional
  device types `0x62`-`0x67`, `0x73`, `0x74`): one control model for eight
  kinds of component, on RadiANT and on BLE. `CONFIG_RADIANT_ACT` is the
  kernel-free component core (procedures, authority and roles, the
  controller table, events, parameters, faults, inputs), its keys and tags
  (`radiant_act_auth`, section 28 pairing with X25519 inside a button
  window) and the controller side (`CONFIG_RADIANT_ACT_CONTROLLER`).
  Commands travel as a 2-3 packet RadiANT burst, or a one-frame `ri` input
  from a lever. `CONFIG_RADIANT_BLE_ECOMP` is the GATT service: Feature,
  the kind's Data, Control Point, Status, Event and RACP, LE Secure
  Connections only, one bond per controller slot. Everything is off by
  default; default images are unchanged.

- `apps/equipment` builds any kind on any reference device
  (`<kind>_<device>.conf`) with RadiANT (`ant.conf`), BLE (`ble.conf`) or
  both (`dual.conf`), for the nRF54L15 DK, the nRF52840 DK, the Feather and
  the Pro Micro. `apps/remote` builds levers and remotes: the gear levers,
  a pod with several pairings (`CONFIG_REMOTE_MULTI`) and a BLE lever
  (`shift_lever_ble.conf`, with `ble_remote.conf` on the component).

- `apps/equipment` and `apps/remote` restart after a crash (a fault, a stack
  overflow) and, by the watchdog, after a hang (`CONFIG_APP_RESTART`, on in
  both). A component then starts a new session, so that no command runs twice,
  and moves nothing by itself. `eq status` and `rm status` show the cause and
  the count.

- Gear changers group: a rear primary forwards the front functions to its
  front member over RadiANT (`CONFIG_EQUIPMENT_SHIFTING_LINK`), keeps a
  stock `0x22` leader beside it (`CONFIG_EQUIPMENT_SHIFTING_LEADER`), and
  the two are grouped by their buttons
  (`CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR`). A grouping that fails removes
  its slot from the front again, and one that replaces another removes the
  old slot, at the next grouping when the front did not answer. A grouped
  front beacons at the standby rate while it is awake too, so that it hears
  the rear and answers it wherever its own slots lie.

- The MQTT bridge as an Equipment Component controller
  (`apps/dongle_thread/ecomp.conf`, `CONFIG_ANT_DONGLE_ECOMP_CONTROL`): a
  slot per bound component, its state and command results on MQTT,
  groups and presets across kinds with an outcome per member, a bound
  brake relayed to the bike lights, and bridge adapters per kind. The
  bridge's rules drive a paired fan (`CONFIG_RADIANT_BRIDGE_FAN_SINK`),
  in place of the old page `0x10` path that was never built.

- Multi-packet bursts on MPSL builds: `CONFIG_RADIANT_GATE_MPSL_EXTEND`
  grows a grant on demand for a burst's next packet, in both directions,
  and `CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD` lets a 120 Hz master place
  its slots with short notice. `CONFIG_RADIANT_GATE_MPSL_TX_GROW` asks
  MPSL for a master's frame alone and grows into its reply window when
  the grant starts, so a BLE advertiser refuses fewer slots (B0: about
  one in nine refused before, one in sixteen after). All three are off by
  default. `apps/equipment/dual.conf` and `apps/dongle_thread/ecomp.conf`
  turn on grant extension, and the dropper, suspension and gear changer
  builds of `dual.conf` get the adaptive lead and the grown transmit,
  until bench block B0 has measured them on air. Those builds also cap the
  BLE controller at 27-byte PDUs (`CONFIG_BT_CTLR_DATA_LENGTH_MAX`): a
  connection event's reservation then refuses fewer 120 Hz slots (at a
  15 ms interval, about 97 of 120 sent a second instead of 91), and ask
  for peripheral latency 3 at that interval
  (`CONFIG_BT_PERIPHERAL_PREF_LATENCY`, owner ruling 2026-12-20): about 114
  a second, as good as an idle link, for a central's write waiting up to
  60 ms.

- Equipment Component host tools: `tools/ant_component_control.py`
  (pairing, every command, history, presets and groups over RadiANT
  through an ANT stick), `tools/ble_component.py` (a BLE conformance run,
  by address only) and `tools/example_aero_automation.py` (an MQTT
  automation that stows an aero panel by speed). Each runs without
  hardware (`--dry-run` / `--self-test`).

- The dropper seatpost (Equipment Component kind 1, device type `0x73`,
  provisional): `CONFIG_RADIANT_ACT_DROPPER` and `apps/equipment`
  `EQUIPMENT_KIND_DROPPER`, on RadiANT and BLE, with a powered and a
  passive reference post and every release kind.

- The fan (Equipment Component kind 8, device type `0x62`, provisional):
  `CONFIG_RADIANT_ACT_FAN` and `apps/equipment` `EQUIPMENT_KIND_FAN`, on
  RadiANT and BLE, with a three-speed and a continuous reference fan.

- The tire pressure actuator (Equipment Component kind 5, device type
  `0x65`, provisional): `CONFIG_RADIANT_ACT_TIRE` and `apps/equipment`
  `EQUIPMENT_KIND_TIRE`, on RadiANT and BLE, with reference devices 5-7
  (reservoir, wheel-driven pump, vent).

- Strength (Equipment Component kind 6, device type `0x66`, provisional):
  `CONFIG_RADIANT_ACT_STRENGTH` and `apps/equipment`
  `EQUIPMENT_KIND_STRENGTH`, on RadiANT and BLE (Strength, Attempt, Set and
  Live Data, RACP), with the seven reference devices of
  `docs/radiant-strength.md` 1.2. History is kept in RAM only.

- Each release carries a software bill of materials, `radiant_sbom.spdx.json`
  (SPDX 2.3): this repository, every project of the commit-pinned west
  workspace, the toolchain and the vendored third-party code. It lists
  sources, not what one image links ([note](docs/eu/sbom.md)).

- [`docs/eu/`](docs/eu/README.md): fill-in documents for a manufacturer
  selling a RadiANT product in the EU under the Cyber Resilience Act. Risk
  assessments for a bike light, a speed or cadence sensor and a heart-rate
  strap, user information, vulnerability handling, a test record, the
  declaration of conformity and a technical file index.

- nRF52832 support: the dongle over UART and the module's samples, checked on air
  on the nRF52 DK. nRF52810 and nRF52805 build too, checked on the same DK in
  emulation, not on their own chips. The nRF backend now works on a TIMER with
  four compare channels on nRF52 and applies the nRF52832's receive errata.
  Transmit power stops at +4 dBm on these parts, and the low-power option is not
  offered on the nRF52810 and nRF52805.

- Equipment Component brake (kind 3, device type `0x63`, provisional):
  `CONFIG_RADIANT_ACT_BRAKE` reports a brake's demand, engagement and effort,
  its application count and the age of the last change, ABS episodes, and a
  summary of each application, on RadiANT and as BLE Brake Data. It never
  applies or releases a brake. Reporting is best effort, with no latency
  target. `apps/equipment` builds the two reference devices: a lever switch
  (`brake_lever.conf`) and a hydraulic brake with ABS (`brake_abs.conf`).

- Equipment Component active aero element (kind 4, device type `0x64`,
  provisional): `CONFIG_RADIANT_ACT_AERO` moves a vent, panel or spoiler to a
  position or a listed position, locks it (and locks it again after a restart),
  and runs a maker's automation on input records behind four guards: stale
  inputs fall back, the rider overrides, a minimum dwell and a moves-per-minute
  limit. On RadiANT and as BLE Aero Element Data. `apps/equipment` builds the
  two reference devices: a two-position helmet vent (`aero_helmet_vent.conf`)
  and a measured panel with a sample speed automation (`aero_panel.conf`),
  which can listen to one ANT+ speed sensor directly.
- Equipment Component suspension (kind 2, device type `0x74`, provisional):
  `CONFIG_RADIANT_ACT_SUSPENSION` runs a fork or a rear shock with discrete
  settings: SET_POSITION, STEP by firmness rank (blocked at the limit),
  TOGGLE, the lock, automatic mode, a fallback setting on communication
  loss and an optional travel page, on RadiANT and as BLE Suspension Data.
  `apps/equipment` builds the reference fork (`suspension_fork.conf`) and
  shock (`suspension_shock.conf`), each with a scripted automatic mode.

- Equipment Component gear changer (kind 7, device type `0x67`,
  provisional): `CONFIG_RADIANT_ACT_SHIFTING` runs a rear or front
  derailleur or a hub gear: SHIFT, SET_GEAR, TOGGLE, RECOVER and TRIM,
  quick taps that add to the target with a bounded wait, the default input
  map (a one-button lever's side), a primary that forwards the front
  functions to its group, front trim from the heard rear gear, automatic
  mode and an impact release, on RadiANT (the 273/8190 standby grid) and
  as BLE Gear Changer Data. `apps/equipment` builds devices 3-5
  (`shifting_rear.conf`, `shifting_front.conf`, `shifting_hub.conf`);
  `apps/remote` builds gear levers (`shift_lever_*.conf`, with
  `CONFIG_REMOTE_SIDE` for a one-button pod).

### Changed

- `CONFIG_RADIANT_NRF_TX_BLE_1MBIT`, default y: nRF transmits 1 Mbit/s ANT frames
  with BLE's modulation ([ADR 0032](docs/decisions.md#adr-0032)). Receiving is
  unchanged. Say `=n` for the narrower mode of earlier releases, also in any
  measurement of it. On the bench, in one room, a Garmin stick needed 2.1 to 3.7 dB
  less power for the same loss (six runs) and an ANT USB Stick 2 3.0 to 3.5 dB less
  (three runs), sent by an nRF52840, an nRF54L15 or an nRF52832, and by the nRF52840
  also beside a Bluetooth connection
  ([record](docs/evidence/bench/2026-12-24-ble-default.md)). Acknowledged data, bursts
  and arrival time did not change in the
  [first comparison](docs/evidence/bench/2026-12-16-ble-modulation.md). The bandwidth
  is not measured. The nRF5340 had only a quick check, and the smaller nRF52 parts
  are untested in this mode.
- The trainer simulators (`apps/trainer`, `apps/smart_trainer`, the CH572 trainer)
  no longer report the target as the rider's power. A simulated rider pushes
  against a simulated brake: the power reaches a new target in a few seconds and
  moves around it. Effort and cadence also vary a little in the other modes;
  `rider vary=0` (console `v 0`) makes them steady. `trainer_source.h` now says
  that a driver reports measured power, never the target.
- Bike lights: slow flash (mode 6) flashes 60 times a minute instead of 30, dark for
  half a second instead of a whole one, as the UK asks for 60 to 240. **A light on
  older firmware flashes at half the rate beside a new one in this mode.** The low
  level is 15 % of full instead of a third, so mode 62's flash stands out more from
  its glow; a maker's own mode that uses the low level gets dimmer too. Both Beacon
  modes are on the button by default (`1,3,5,62,63,7`, without dimming `1,6,63,7`).
  Steady-only lights and the brake are unchanged. [Which mode when](docs/device-profiles.md#321-bike-lights-device-types-0x23-and-0x24).
- The dimmable bike light no longer dims its steady modes twice: 100, 80, 60,
  40 and 20 % are now those duties. `apps/bike_light` on the Feather and the
  Pro Micro has `light uf2` only with the shell.
- **`apps/bike_light` and the CH572 light make their device number from the chip's
  ID**, so a batch needs one build. A light built without a number of its own (it
  was #23001, or #23171 on the CH572) gets another one and must be paired again;
  `CONFIG_BIKE_LIGHT_DEVICE_NUMBER` or `LIGHT_DEVICE_NUMBER` still sets it.
  The PB-03F light has no chip ID to use and keeps its setting.

- The MQTT bridge's pairing window searches in the order of the bridge's
  role, a sensor hub: the sensor rows first, then (on the controller dongle)
  the Equipment Component rows (owner rulings 2026-12-21). A window starts
  at the first row, but one opened within 60 s of the last one closing
  carries on from the row where that one stopped. The window is still 60 s.

- The MQTT bridge searches with four self channels instead of two
  (channels 7 to 4; the host keeps 0-3, which Zwift uses). The Matter
  image keeps two.

- Device type `0x62` is now the Equipment Component fan (kind 8). The old
  `0x62` registry row and its device-profiles section are replaced.

- `CONFIG_RADIANT_SEC` is split. The crypto primitives
  (`CONFIG_RADIANT_SEC_CRYPTO`) and X25519 (`CONFIG_RADIANT_SEC_X25519`)
  build without the per-channel link security, and the Equipment
  Component Service selects only those. Images with `CONFIG_RADIANT_SEC`
  are unchanged.

- The heart-rate strap preset (`apps/hrm_ble/dual.conf`) no longer sends a
  serial number: ANT+ page 81 and HR page 2 carry "not supplied" and Bluetooth
  Device Information has no Serial Number. Pairing is unchanged. Set
  `CONFIG_RADIANT_PRODUCT_PRIVACY=n` in `product.conf` to show it.

- nRF52 builds that turn on Nordic's NFC tag library stop with an error when
  RadiANT would use TIMER4, which that library claims outside devicetree. The
  message gives the overlay that moves RadiANT to TIMER3.

### Fixed

- Equipment Components obey `STOP` and `CANCEL` from every paired controller that may
  command motion, also while riding and in any mode. A phone app that began to fill a
  tire could not stop it after 60 s. A tire's `HOLD` is obeyed the same way.
- A `CANCEL` no longer keeps a fan running that is on its way to a stop.
- Compat Tier I: a locked receiver takes a new epoch and key from a page only once the
  page's tag matches. A forged page could move the epoch by one.
- A suspension or dropper whose fallback after a lost link is stopped part way no
  longer reports that it is at its fallback. That holds for an app's `HOLD` or move
  and for a `LOCK` too, not only for `STOP`.
- Under a critical battery a suspension or a powered dropper finishes its move to the
  safe position also after a `LOCK` or a dropper's `HOLD`, as it does after a `STOP`. It
  stopped part way and still reported that it was at its fallback. After a `LOCK` it ends
  locked there. A `RELEASE` of a powered dropper is refused during that move.
- While teach is open, no component starts to move by itself: a fallback after a lost
  link or for a low battery waits until teach ends, and so do automatic changes. A
  controller's `LOCK` that would move an aero element is refused.
- An aero element stopped while teach is open rests where it is. It went back to where
  the move began, and nothing may start to move in teach.
- After a rider's `STOP` the automation no longer starts the same motion again: a `STOP`
  that ended something now overrides the automation, as every other command of the rider
  does. A fan in automatic mode ran up again at once. A rider's `CANCEL` that ended
  nothing no longer ends automatic mode.
- A tire's Maintain mode stays on when the rider sets a new pressure, steps, applies a
  preset, or stops a top-up with `HOLD`, `CANCEL` or `STOP`. It keeps the new pressure,
  or the one reached. Each of these ended Maintain, and the tire was no longer topped up.
- A `STOP` or `CANCEL` from a head unit or an app that ended nothing no longer makes the
  rider's next command start an override.
- A heart-rate strap that shifts its beacons when a watch asks it for a page no
  longer drops out for seconds: after two missed messages in a row the receiver
  listens 0.4 ms longer on each side once. Simulated from a recording, not yet on air.
- nRF52840: Nordic's workaround for lost packets on the long-range radio mode
  (erratum 191). Not yet on air.
- **The heart-rate adapter skips pages without a heart rate.** The common pages
  and RadiANT's own compat pages have other data where the rate is. The Matter
  bridge filtered them. The MQTT bridge, the dual receiver sample and the example
  in the integration guide did not, and read 0 bpm and a jump in the beat count
  from a strap's common pages, about every 30 s.
- **A heart-rate receiver at half the rate hears the strap's background pages.**
  Our strap sent one every 64 data pages, so such a receiver heard all of them or
  none (maker, model, battery). It is every 65 now, as in our other profiles.
- **A channel with a long period keeps its master through lost messages.** The
  receive window now grows with the drift of a period over 1/4 s. Before, a
  heart-rate receiver at a quarter of the rate could lose a strap after four lost
  messages in a row, when both clocks are at the limit of their tolerance (by
  calculation; not measured on air).
- **An idle weight scale stops advertising over Bluetooth.** It advertises while
  it is awake, while a pairing window is open, and until the last reading expires.
- **A second master channel no longer starves the first.** Two masters of one
  period keep the phase they open with. Opened a few milliseconds behind heart
  rate, running dynamics made a strap with Bluetooth deaf: 0 of 200 requests
  answered on the bench. A master opened with no start offset now takes the
  middle of the gap between our other masters' slots, up to one period later. An
  offset you give is kept. On the bench with the fix: 180 of 200, as many as with one
  channel (ADR 0024 decision 6, ADR 0021 decision 19; the latter only simulated).
- **A master on an nRF chip no longer runs slightly fast.** Each slot was set from
  the time the last transmit reported, 1 or 2 µs early: up to 240 millionths at
  120 Hz, under 10 at 4 Hz. Two masters of one period also slipped against each other when
  one was refused a slot. A master now keeps the grid it opened with.
- **One-bit CRC repair no longer trusts a frame it cannot compare.** Three
  wrong bits look like one 1 time in 138 (not 1 in 341, as the docs said), and
  the repair then handed the host wrong data. A repaired frame must now agree
  with the bytes that stood still in the sensor's clean frames. New sensors,
  pages heard rarely and encrypted payloads get no repair, unless the payload
  repeats the page's last clean one exactly. Refusals are counted in `0xF7` page 13 (`xfer_crc_repair_unproven`).
- A gear changer whose gear count was set below its current gear can be shifted
  back into the range. A step that ended still above the count was refused, and with a count
  of 2 a toggle from gear 2 or higher never stopped shifting.
- An Equipment Component keeps a RadiANT controller paired in a window across a
  reboot. It stored the slot as not yet confirmed, and without the controller's
  description, so after a reboot it refused every press. A slot stored that way
  by earlier firmware is freed at boot, and its controller pairs again. A remote
  sends its description again when the component has lost it.

- A burst sent while its channel searches can no longer stop reception on every
  channel until a restart. It happened when the second block followed late, and a
  forged acknowledgement could cause it. A search that times out during a transfer
  now reports `EVENT_TRANSFER_TX_FAILED` before the channel closes; the dongle
  could lose a burst buffer.
- A slave with a burst queued acknowledges an exchange its master opens in the
  same slot, and sends its own packet 0 in a later one. It sent packet 0 where
  the acknowledgement was due, and both transfers were lost: 83 of 180 answers
  on a 120 Hz link (also in 1.3.0). ADR 0021 decision 14.

- On MPSL builds with three or more tracked sensors, one of them could go
  unheard for many slots in a row, and be searched for again, while it was
  transmitting. Our own booked slots refused its window (ADR 0024).

- On MPSL builds more commands to an Equipment Component get through when another
  sensor transmits near it: the burst's air is given up only for a real overlap.
  On the bench 91 % of commands were answered, up from 60 %, together with the
  fix above.

- On MPSL builds a sensor whose slot is over before a command is sent no longer
  keeps back the air the command's later packets need, so more commands get
  through at the first attempt (ADR 0021).

- On MPSL builds a command to a component gets through when another sensor's slot
  lies within about 2.5 ms of the component's. Its later packets had no air, on
  every slot the two share (ADR 0021).

- On MPSL builds a command gets its air whatever other sensors transmit just
  before or after it, and no longer costs the one before it a slot (ADR 0021).

- On MPSL builds, commands sent together to two components whose slots lie a few
  milliseconds apart no longer cancel each other out at every attempt: the second
  goes out one period later (ADR 0021).

- On MPSL builds a 120 Hz component no longer falls silent for about 33 ms after
  every burst it receives, nor for about 25 ms before each answer it sends
  (ADR 0021).

- On MPSL builds the search is no longer starved by booked slots, and a fast
  sensor just beside a slower one no longer loses every other message. Slots are
  booked later, but still with full notice (ADR 0021).

- On MPSL builds three sensors that transmit within about 24 ms of each other
  are all heard. The last had no timeslot session left and was lost until their
  timing drifted apart, 8 to 20 seconds at a time (ADR 0021).

- Two sensors that transmit 1.9 to 2.0 ms apart are both heard on MPSL builds.
  One receive window was opened for both and closed before the second message
  (ADR 0016).

- On MPSL builds (Bluetooth, Thread or Matter beside ANT) the radio gate could
  lose one of its two timeslot sessions until reset. **1.3.0, the first release
  with two sessions, has this bug.** It happens when MPSL refuses a booking that
  also asks for scan time after its slot, and answers before the request call
  has finished. Sensors already tracked mostly carry on, but the search for
  new or lost sensors is refused whenever the other session is in use. A reset
  clears it.

- The equipment and remote shells no longer print while holding the
  component's lock. `eq gear` (and `rm status` on a remote) printed under
  the lock that the radio's thread takes every slot; a USB console that
  stopped reading blocked the print and froze the component. They now copy
  what they show and print after unlocking, as `eq status` already did, and
  `tools/test_shell_unlocked.py` checks the sources for a print under the
  lock.

- The controller dongle could publish a component's `act/state` after its
  terminal `act/result` with the page 1 from before it: "move_to 0
  completed", then a document still saying `"changing":1`. After a terminal
  result the next state document now waits for a page 1 heard after it, for
  at most 2 s.

- The MQTT bridge's pairing window now searches the whole profile table.
  Each self channel stepped its own search profile by one, so the free
  channels searched neighbouring rows and moved together one row per search
  timeout: a 60 s window never reached the rows near the end of the table,
  such as the Equipment Components. The channels now take rows in turn.

- The MQTT bridge no longer logs "every self channel is tracking a paired
  sensor" when a pairing window opens at boot, before any channel is
  assigned, or when the host holds a self channel.

- The controller dongle's pairing with an Equipment Component
  (`pair head_unit|coordinator` on MQTT) could fail with the component's
  window open. Any page 60 frame named the component as the candidate, and
  one lost frame 0 then excluded it for the rest of the attempt. The window's
  own frame 0 names it now, and a window of the wrong kind or role is
  ignored rather than excluding the component.

- The Thread controller dongle's commands to an Equipment Component, its
  RadiANT pairing with one, and the component's tagged answers failed once
  the bridge's pairing window had closed. Beside Thread the MPSL gate is
  refused every grant extension, so a burst lost the air after its first
  packet; it got through only inside a scan's tail. The scheduler now books
  the air a burst needs past a tracked window
  (`struct radiant_sched_rx::burst_tail_us`, set per channel with the new
  `radiant_ant_channel_burst_air_set()`), when no neighbouring operation
  needs it, and the dongle asks for 3 packets on each component channel.
  On the bench 8 and 9 of 12 commands completed in two runs with the
  window closed (the misses are not yet explained).

- The MQTT bridge (`bridge.conf`) now enables `CONFIG_OPENTHREAD_SLAAC`. A
  broker off the Thread mesh, such as one on the border router's host, is
  reachable only from an address on the border router's off-mesh prefix.

- `tools/ble_component.py` failed its bonding check on a Bleak backend whose
  `pair()` returns `None` on success. Only an explicit `False` fails it now.

- Nordic's NFC tag library stopped answering phones once RadiANT started, because
  RadiANT took the crystal oscillator in a way that locked the library out.

- nRF52840 and nRF52833 reported signal strength 1 dB too low with the chip
  between 11 and 30 degC, and 2 dB too low from 31 to 50 degC. The die
  temperature was read ten times too small, so the chip's RSSI temperature
  correction always used its cold setting. Proximity search compares the same
  value, so it now accepts sensors that were 1 to 2 dB below its threshold. The
  logged die temperature is right on every nRF part.

## [1.3.1] - 2026-12-13

### Changed

- Built against nRF Connect SDK v3.4.3 (Zephyr 4.4.2), up from v3.4.0. v3.4
  is the last NCS line with nRF52 support. Release-lane Python locks
  refreshed (cryptography 51.0.1, semver 3.2.1) and the CI actions moved to
  their current majors (Node 24).

- Bridge factory reset: hold `sw0` for 20 s, not 30 s. The 3 s evict and
  the pairing press are unchanged.

- Bridge self channels: `CONFIG_ANT_DONGLE_SELF_CHANNELS` allows up to 6
  (was 0–8, but more than 3 never built). Above 3 the sample bus ring
  (`CONFIG_RADIANT_BRIDGE_RING_CAP`, new, default 32) grows to fit; the
  shipped images keep 2.

- Bike light commands (MQTT `light/set`) carry the binding's uuid: one
  queued before the index is rebound to another device is answered
  `no_light` instead of reaching the new device.

- Compat: a failed Tier I/II attestation page counts as a forgery only once
  the sender has claimed compat on that channel (a matching beacon, or a
  verified page). Before that it is counted as foreign. A Garmin HRM-Pro
  sends heart-rate pages `0x71`/`0x72` of its own.

- Treadmill calorie estimate: ACSM replaced with LCDA graded walking, the
  Height-Weight-Speed model when the user's height is known, RE3 graded
  running and a Mifflin-St Jeor resting rate (see `apps/treadmill/README.md`). Gross by default,
  `CONFIG_TREADMILL_ENERGY_NET` for net. The source can report a user
  profile, the gait, or its own rate. The ANT+ wire is unchanged.

### Added

- Seeed XIAO nRF54LM20A: the board, backported from upstream Zephyr
  (`boards/seeed/xiao_nrf54lm20a/`), a UART dongle image at 57600 through the
  board's debugger port (`radiant_dongle_xiao_nrf54lm20a.hex`, not a release
  artifact), `scripts/flash_xiao.ps1`, and `run_ztest_hw.ps1 -Board` support.
  The RGB activity LED gains a PWM backend for boards whose LED is three PWM
  channels rather than a strip.

- Matter, experimental and off by default: a bound ANT+ bike light as an
  On/Off Light endpoint (`CONFIG_RADIANT_MATTER_BIKE_LIGHT`,
  `apps/dongle_thread/matter_bike_light.conf`). OnOff follows the light's
  own state; On/Off/Toggle go to the light through the light controller.
  Without the option a light's binding is refused by the Matter plane.

- `radiant/samples/csc_sensor`: a speed and cadence sensor on ANT+ (0x79),
  BLE CSCS or both, built from the module alone, with its flash and RAM in
  each form. `CONFIG_RADIANT_MAX_CHANNELS` (default 32) sizes every
  per-channel array and the event queue; a one-channel sensor saves about
  20 KB of RAM. `CONFIG_RADIANT_BACKEND_REQUIRE_LIVE` turns the null-backend
  warning into a build error.

- Bike Lights, the controller side: `radiant_light_controller` (and its
  Python mirror `ant_pages.LightController`) commands one light with Connect,
  Light Settings and Disconnect. Each is confirmed by the light's page 1, and
  retried as spec section 5.4.1 says. While connected, it sends the page 18
  keep-alive. `CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL` (default n) lets the
  dongle take these commands over MQTT (`radiant/<bridge>/<uuid>/light/set`)
  and report each result. `tools/ant_light_control.py` drives a light from a
  host through any ANT stick. Networks (L3), formed as the Edge forms them:
  the main light connected with its secondary count, each secondary on its
  own channel with its index and the main light's channel ID, and settings
  for one light sent through the main light and confirmed by the page 1 it
  relays. `radiant_light_net_plan()` (and `ant_pages.lgt_net_plan`) decides
  between forming, joining and waiting (spec 5.2.2). Over MQTT: `join
  <main uuid>`, `mode N all`, `off all`; on the host: `--device a,b` and
  `mode:N@I`.

- Bike Lights, the light side: `radiant_light_master` (and its Python
  mirror `ant_pages.LightMaster`, `ant_sim.py --profile bike-light`) runs a
  bike light's broadcast channel. It handles Connect, Light Settings,
  Disconnect and page 70, the main and secondary roles on the `0x24` shared
  channel, and the controller timeout. RadiANT conventions: two Beacon modes
  (63, 62: a 100 ms pulse each second), nominal flash timings, and a network
  clock page `0xF8`: every RadiANT light in a network takes its phase from
  the main's message count, so lights in one mode flash together and lights
  in different modes flash on shared edges, from different makers too.

- Shared channels (channel types `0x20`/`0x30`, MP Rev 5.1 sec 5.6) now act
  as the spec says instead of running as plain channels. A shared slave
  releases a master frame only when its address (byte 0, or bytes 0-1, by
  transmission type) is its own or 0, and answers only its own. It takes its
  address from the host's writes. It refuses to originate a burst.

- ANT+ Bike Lights (device types `0x23`/`0x24`, Rev 2.0): page codecs for
  pages 1-6, 16-19 and the commands 32-35, the shared-channel layout, the
  Python mirror, and a bridge adapter publishing on/off, mode, intensity,
  type, battery and connection. The dongle row is behind
  `CONFIG_ANT_DONGLE_BIKE_LIGHTS` (default n); decode only
  (`docs/device-profiles.md` 3.21).
- ANT+ Shifting (device type `0x22`, Rev 2, API level 1): page codecs for
  pages 1-5 and common pages 78/79, a leader on `radiant_profile_sched`, the
  Python mirror and a simulator profile (`--profile shifting`). No bridge
  (`docs/device-profiles.md` 3.20).
- ANT+ Running Dynamics (`0x1E`), send and receive. `apps/hrm_ble` with
  `rd.conf` is an HR-RD strap. Its second channel opens when a display asks
  for it with page `0x4A`, and closes on the profile's 30 s / 10 s ping
  timers. The figures come from a pull seam, with a simulator. The Matter
  bridge (`apps/dongle_thread`) decodes standalone pods. It follows a paired
  heart-rate strap to its RD channel on one reserved channel, receive only by
  default (`CONFIG_ANT_DONGLE_RD_LINK`; `CONFIG_ANT_DONGLE_RD_REQUEST` makes
  it ask). All eight metrics are published, with cadence on new vocabulary
  type `0x29` and ground contact time on `0x27`. `tools/rd_display.py` is a
  host-side display. The profile's page 70, page 88, page `0x4B` and the
  session-leader timers are in `radiant/`.
- Treadmill BLE: FTMS Expended Energy, behind the same switch as FE-C page 18.
  At the default MTU the Treadmill Data record is split into two
  notifications (FTMS §4.19).

## [1.3.0] - 2026-12-10

RadiANT 1.3.0 ships six release images, one per board variant: the Feather
nRF52840 with or without LED activity, the Nordic nRF52840 Dongle, the Pro
Micro nRF52840 with a crystal, a variant of that image with payload security,
and the Pro Micro without a crystal. Those six dongle images are the only
binaries in the release. Everything else in these notes is source you build
yourself: the node and reference apps, the bridge with its Matter and MQTT
sinks, the battery builds, provenance, the BLE profiles and the TI dongle.
Wildcard search is on by default, which raises discovery from about 0.5-1 to
4-12 sightings/s, and the dongle now reports a serial number, so Zwift
reconnects faster: its reset-to-first-key time drops from 42-94 s to 11-15 s.
Hosts get eight networks, and the dongle accepts any network key. Proximity
search (`0x71`) accepts bins 1-10, and a host tool that dies mid-frame no
longer swallows the next tool's first command. Two changes break existing
setups: firmware integrators must move to the `radiant_*` / `RADIANT_*` names
and `<radiant/...>` headers, and nodes generate their own device numbers
instead of 4242/4243, so receivers re-pair once. "Known issues", at the end
of these notes, lists what does not work yet and what has not been verified.

### Added

- **Two more release images, six in all:** `radiant_dongle_feather_quiet.uf2`
  (the Feather with no LED activity) and `radiant_dongle_promicro_security.uf2`
  (the crystal Pro Micro with `security.conf`, so a host can configure
  RadiANT's `X_AUTH`/`X_CONF` channels over `0xF1`-`0xF4`; no X25519 pairing
  or compat attestation).
- **Pro Micro images reboot into their UF2 bootloader over USB**
  (`tools/ant_probe.py --reboot-to-bootloader`); any host software can ask.
- **The dongle reports a serial number:** `0x61` and `0xC6` are answered as a
  Garmin stick answers them (nRF: the USB serial; TI: the factory MAC). Zwift
  asks for both, and its reset-to-first-key time drops from 42-94 s to 11-15 s.
- **Inbound multi-packet bursts complete** (Garmin to RadiANT: 96-98 of 100
  bursts of 8). Not on MPSL builds.
- **Proximity search (`0x71`)** accepts bins 1-10 and enforces them at
  acquisition, as the ANT documents give them. On the bridge, every pairing
  window opens with proximity search, and holding `sw0` for 3 s evicts the
  newest pairing.
- **RadiANT is usable from other firmware:** the repository root is a Zephyr
  module with the `radiant_ant_*` API (`<radiant/radiant_ant.h>`), on stock
  Zephyr ([radiant/README.md](radiant/README.md)). **Renamed since v1.2.0:**
  `antr_` is `radiant_ant_`, `ANTW_` is `RADIANT_WIRE_`, `profile_`/`node_`
  are `radiant_profile_`/`radiant_node_`, `MATTER_*` is `RADIANT_MATTER_*`,
  and every header is `<radiant/...>`. The common battery page's
  `battery_id` is now `battery_count`/`battery_index`.
- **Eight networks, and any network key** (ADR 0029). The dongle reports and
  accepts eight networks (it was three). The ANT+, public and ANT-FS keys map
  to the addresses Garmin hardware uses. A network with no key, or with the
  all-zero key, is the public network. Any other key is now accepted (it was
  refused with `INVALID_PARAMETER_PROVIDED`) and gets a RadiANT-native
  address, so only RadiANT devices hear that network, never Garmin ones. The
  channel status byte reports networks 4-7 as 0-3, because its network field
  is two bits wide. Zwift's startup keys are accepted and no longer restart
  the ANT+ search. Off by default, `CONFIG_RADIANT_SEARCH_MULTI_ADDR` lets the
  search take turns between addresses.
- **BLE fitness profiles in the module** (source only): Cycling Power (with
  offset compensation), Cycling Speed and Cadence, Running Speed and Cadence,
  Weight Scale and Body Composition, FTMS data encoders and Battery Service.
  Each has an ANT+ publisher that feeds both radios from one reading
  (`radiant_sensor_*`). The receive side has bounds-checked decoders and
  `radiant_ble_central`, which scans only in the pairing window and
  reconnects to bonded sensors on its own. BLE records reach the bridge
  through the ANT+ adapters (`radiant/samples/dual_receiver`).
  `apps/power_meter` and `apps/treadmill` build BLE-only (`ble.conf`) or dual
  (`dual.conf`), and `apps/scale` builds `ble.conf`. On air, CPS, RSCS, FTMS
  and WSS match the ANT+ pages sent beside them.
- **ANT+ bike speed and cadence** (`0x79`/`0x7A`/`0x7B`): a decoder, a
  speed/cadence calculator and a bridge adapter, checked on air against a
  simulator, plus a master for all three types.
- **Low power for battery nodes:** `CONFIG_RADIANT_NRF_LOW_POWER` releases the
  HFXO and radio timer between slots (needs an LF crystal; no longer
  experimental, still default n); `CONFIG_RADIANT_CC26XX_XOSC_HF_RELEASE` is
  the TI equivalent. Estimated nRF54L15 idle: ~811 to ~36-41 µA (not metered).
- **Battery builds for the power meter and the heart-rate node**
  (`lowpower.conf` with `apps/<app>/boards/sense_wake_<board>.overlay`): no
  log, console or UART; the meter closes its channel after 120 s without
  motion and wakes on `sw0`; the HR node stands by 15 s after skin contact is
  lost. Add `console_on.conf` to get the log back
  ([docs/battery-builds.md](docs/battery-builds.md)).
- **Device provenance (verified race power), development grade.** A device
  with a manufacturer-certified P-256 key signs what it measured, and a race
  server verifies it through the rider's untrusted relay. On by default in
  `apps/trainer`, `apps/power_meter` and `apps/smart_trainer`; opt-in on
  `apps/treadmill` (FE-C only); experimental on a weight scale and over BLE.
  An unprovisioned unit transmits as if it were off; the demo root's key is
  public; dongle images keep it off. See
  [docs/radiant-provenance-spec.md](docs/radiant-provenance-spec.md)
  (section 12) and the
  [manufacturer guide](docs/provenance-manufacturer-guide.md).
- **ANT+ Bike Radar (0x28):** a radar master and a bridge adapter
  (`CONFIG_ANT_DONGLE_RADAR`), checked against Varia RTL510, RTL515 and RearVue
  820 radars and a Garmin Edge. Telemetry only, not a certified radar display.
- **Matter bridge:** an "ANT+ Discovery" switch on endpoint 2 opens the 60 s
  pairing window from Apple Home or Home Assistant
  (`CONFIG_ANT_DONGLE_MATTER_DISCOVERY_SWITCH`, default y); each rules output
  can be compiled out (`CONFIG_RADIANT_BRIDGE_RULES_OUT_*`); raw heart rate
  can be published as a Flow sensor, mislabelled by construction (bpm shown
  as m³/h), behind `CONFIG_ANT_DONGLE_MATTER_HR_PASSENGER` (default n).
- **Factory reset on the MQTT and Matter bridges:** hold `sw0` for 30 s. The
  whole settings partition is erased, and a bridge with a lost endpoint
  record recovers on the next boot.

### Changed

- **Wildcard search is on by default on nRF and TI** (ADR 0022): discovery
  goes from about 0.5-1 to 4-12 sightings/s (Garmin parity). `long_match.conf`
  / `ti_long_match.conf` build the old 24-bit match.
- **MPSL builds book tracked slots a period ahead** (ADR 0021): two tracked
  sensors 5 ms apart lose 0.7 % / 4.0 % of slots instead of 36 % / 68 %, and
  a search no longer starves a tracked channel.
- **A contended tracked slot alternates and raises `EVENT_CHANNEL_COLLISION`
  (0x09), not `RX_FAIL`** (ADR 0024), so self-collision cannot send a channel
  to search; a slot lent to BLE or Thread raises 0x09 too.
- **CRC repair is on in the shipping dongles** (`crc_repair_off.conf` turns it
  off), and the radio hot path is compiled at -O2.
- **Damaged host frames:** LEN 39-255 is dropped and counted in `0xF6`
  `host_desync`, and a failed checksum byte of `0xA4` starts the next frame.
- **`0xF6` is 36 bytes** (adds `uart_rx_overruns` and `native_keys`); an
  unmeasurable field reads `0xFFFF`, and `key_rejects` counts only malformed
  key requests.
- **A held acknowledged command fails right after `RX_FAIL_GO_TO_SEARCH`,** as
  on a Garmin; one sent while searching goes out on the reacquiring frame.
- **Capabilities claim less** (search sharing, selective data update,
  encrypted channel, advanced-burst hopping); the commands still work.
- **Transmit power:** level 3 is a true 0 dBm; the boost is +8 dBm on nRF54L15
  and +5 on CC26xx. UART builds send STARTUP with the reset cause at boot.
- **Nodes generate their identity key on first boot** (ADR 0020): each unit
  gets its own device number instead of 4242/4243; receivers re-pair once.
- **The heart-rate node transmits ANT+ and BLE together by default;**
  suppression is opt-in with `ble_suppress.conf` (was `ble_nosuppress.conf`).
- **Treadmill range options drop `_BLE`:**
  `CONFIG_TREADMILL_MAX_SPEED_CENTI_KPH`, `CONFIG_TREADMILL_MIN_INCLINE_DECI`
  and `CONFIG_TREADMILL_MAX_INCLINE_DECI`.
- **The nRF backend needs no board overlay:** without a `radiant,radio-timer`
  chosen node it takes TIMER4 (nRF52), TIMER20 (nRF54L) or TIMER2 (nRF5340
  network core) and stops the build if the board already uses it.
- **A sleeping sensor stays reachable on the Matter bridge:** `Reachable`
  changes only on bind and unbind, so a strap on the hook shows idle, not "No
  Response"; at the stale edge occupancy clears and measured values go null.
- **Matter bridge storage:** the pre-2.7.0 and version-1 storage converters
  are gone (no release ever wrote those layouts). A store that is not a
  readable version 2 is refused and left untouched instead of overwritten:
  bridged endpoints stay off until a Matter factory reset or the `sw0`
  long-hold wipe clears it.
- **nRF5340 DK:** the app-core companion that the network-core endpoint needs
  now lives at `apps/dongle/nrf5340_appcore`.
- **Docs:** one architecture guide (`docs/architecture.md`), one decisions
  document (`docs/decisions.md`) in place of the ADR folder, and measurements
  under `docs/evidence/`. The security specification is three files with
  shared section numbers: `radiant-security.md` (sections 1 to 10),
  `radiant-security-compat.md` (11) and `radiant-provenance-spec.md` (12).

### Fixed

- **A host tool that dies mid-frame no longer swallows the next tool's first
  command:** a stale partial frame, whether or not it reached its checksum
  byte, is dropped when a SYNC follows an idle gap of
  `CONFIG_ANT_DONGLE_HOST_FRAME_GAP_MS` (default 20 ms), on every transport.
  A host that splits one frame across writes must keep the pieces closer.
- **Sensors the decoder refused are heard:** a legacy heart-rate strap
  (control byte `0x08`) shows up, and acknowledged messages to Garmin radars
  (acked with `0xF3`) complete. What RadiANT transmits is unchanged.
- **Acknowledged data and bursts arrive as such:** a slave that acquires on a
  master's `0xAA`/`0x8A` opener delivers it as `ACKNOWLEDGED_DATA` or
  `BURST_DATA` and ACKs it, and a background scan reports both kinds.
- **A RadiANT master's bursts and acknowledged messages complete on air,** and
  as a slave RadiANT answers at +2190 µs (at +1560 a Garmin master saw every
  message fail).
- **A tracked frame that does not decode is a miss,** so a lost sensor no
  longer stays tracked, and when no other channel is searching the frame
  after acquisition is no longer lost. MPSL builds no longer assert `69:108`.
- **`SYSTEM_RESET` is answered in 2.6-5.4 ms,** not ~52 ms; no STARTUP is lost.
- **TI:** the dongle keeps answering host commands under load; channels retune
  away from 2457 MHz; carrier-offset loss (up to 87 %) is gone; slave
  acknowledged data works; transmit power rounds to the nearest entry.
- **BLE HR and treadmill builds keep their settings** (they fell back to 4242).
- **Host commands follow Rev 5.1:** `0x6E` replaces, `0x79` takes the filler
  byte, `0x5B` keeps channel 0's setup, a receive-only slave never transmits,
  only a burst's first packet carries extended data.
- **FE-C trainers and the treadmill:** a requested page and a command status
  no longer starve each other in slot 3.
- **Treadmill:** every command path, FE-C page 51 included, is held to the
  machine's range; FTMS Stop and Reset report a deck that refused.
- **Matter bridge:** an endpoint id is never reused for a different sensor; a
  sensor whose id is taken is retried, not dropped; a failed endpoint restore
  is retried at the next boot instead of being overwritten; label changes
  survive a flush; reachability no longer flips at random.
- **MQTT:** a broker that accepts and then drops the bridge is retried with
  backoff, not every 5 s; owed offlines survive an outage.
- **Linux:** `host/linux/70-radiant-ant.rules` grants access (remove any
  `99-ant-usb.rules`), unbinds `usb_serial_simple` and keeps ModemManager off.
- **Matter bridge after the last fabric is removed:** the bridge store is
  cleared before endpoints are restored, so a new commissioner does not see
  the old ones. A failed clear is retried at every boot, and no bridged
  endpoint is restored until it succeeds. ANT+ pairings are kept.
- **Weight scale and verified W/kg:** scale trust is rechecked at adjudication,
  at the time of the weigh-in. A revocation in effect by then blocks verified
  W/kg; a later one keeps the reading.
- **Race receipts stay final:** the first final receipt is served unchanged
  for any later read. A receipt is final only after the scored feed is closed,
  and feed records that arrive after the close are dropped and counted.
- **Advanced-burst capabilities report 8-byte packets,** the size the dongle
  sends on air, instead of 24. Host blocks of 16 and 24 bytes are still
  accepted and fragmented.
- **Treadmill FTMS Reset stops the belt:** on a machine without speed control
  it now uses the source's stop hook, instead of answering success while the
  belt runs. A self-paced belt with neither still Resets. A refused incline or
  speed command no longer changes the stored target, so a later Reset still
  levels the deck.
- **Two transmitted pages were wrong:** the common battery page (82) sent
  battery identifier `0x00` for a single battery, which reads as zero
  batteries; it now sends `0xFF`, as the ANT+ table gives it. The treadmill's
  SDM cadence rounded its whole part, so 85.5 strides/min read as 86.5.
- **USB burst buffers:** a burst's late completion no longer frees the buffer
  a following burst is sending from, which could corrupt that burst's payload.
- **Matter endpoint removal:** if writing the endpoint list fails, the stored
  record is kept, so the next boot no longer reserves a dead slot for good.
  The record may come back as an unreachable endpoint until the bridge
  collects it.

### Security

The first four bullets apply only to builds with the opt-in `security.conf`;
of the six images, only `radiant_dongle_promicro_security.uf2` has it.

- **A secured channel keeps verifying when it carries other traffic;** the
  sender's counter is its slot index.
- **No plaintext or unjudged leaks:** acquiring and scan frames pass the
  receive hook; a secured master never acknowledges in plaintext; `X_CONF`
  alone encrypts byte [7]; a failed key derivation stops `X_AUTH` transmits.
- **Replay:** a signed epoch anchor; replay floors survive retries and cover
  Tier II; compat rekeys cannot roll back; command tags bind a sequence.
- **Pairing:** nonces are committed before the fingerprint; X25519 is constant
  time; provisioning is safe to retry. `0xF8` (opt-in) reports window
  verdicts; `0xF3` is write-only.
- **Every Matter build:** one stray or spoofed page-84 frame no longer creates
  endpoints; a measured field needs a second sighting within 600 s.
- **Host tools:** the capture decoder redacts key bytes by default (`--raw`
  is the explicit exception), and so do diagnostic traces and the Zwift
  shim's log; the verification tool binds a wildcard channel to its sender
  and needs fresh attestation evidence before it passes a run.
- **Windows flashers:** an image path, `.ccxml` path or probe serial holding
  shell metacharacters (`&`, `%VAR%`, braces) can no longer run commands.
  `flash_uf2.ps1` passes the paths to `cmd` only through environment
  variables. `flash_ti.ps1` calls `DSLite.exe` directly instead of
  `dslite.bat`, gives OpenOCD a fixed file name, and refuses a serial that is
  not alphanumeric.
- **Releases (CI):** every image and `.sha256` sidecar is checked against the
  matrix, and the release job requests a GitHub build-provenance attestation
  for each one; verify as [SECURITY.md](SECURITY.md) says.

### Known issues

- MPSL builds cannot run multi-packet bursts or burst retries.
- On MPSL a scan beside several tracked channels can be slow (one Zwift
  observation, not measured: 3 frames in 3.66 s with three pinned channels).
- A channel that acquires while another channel is searching can still lose
  the frame after acquisition (about 2 % of acquisitions).
- Battery builds: the power meter's sleep and wake passed on the nRF54L15 DK.
  The heart-rate node's standby passed only in part: re-wear, the
  `ble_suppress.conf` repeat and the under-15 s control have not been run. No
  battery build has been checked on an nRF52840.
- Verified-power scoring values are provisional: the race server's reference
  policy (`m1-provisional`) was set before the bench and may change.
- The MQTT sink has never run against a real broker.
- No image has a watchdog.
- An unpaired BLE central can end a provenance session. The experimental
  smart-trainer service accepts writes from the selected connection without
  authenticating the peer, and invalid controls count against the session's
  failure budget.

## [1.2.0] - 2026-11-06

Bridge product (`apps/dongle_thread`, MQTT and Matter sinks), the treadmill,
BLE heart-rate and trainer reference designs, the nRF5340 network core and the
TI CC2652P dongle, acknowledged data on MPSL builds, `0xF6` health counters and
opt-in RadiANT security; release images cut from the clean-room backend. Full
entry: [`CHANGELOG.md` at v1.2.0](https://github.com/winedarksea/RadiANT/blob/v1.2.0/CHANGELOG.md).
