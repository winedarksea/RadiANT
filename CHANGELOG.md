# Changelog

Notable changes only, newest first. Format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/); versions follow
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).

**This file has a length budget, like `README.md` does.** Keep it near 300
lines: shorten the oldest entries rather than letting it become a second copy
of `git log`.

## [Unreleased]

## [1.4.0]

The first release with a Matter bridge image (XIAO nRF54LM20A, `.hex` and
`.ota`) and a software bill of materials, beside the six dongle images. New as
source: bike lights with light networks, the Equipment Component Service,
ports to two small chips (CH572 and PB-03F) and more ANT+ profiles. How ready
each part is: [status table](docs/status.md).

### Upgrading: what changes under you

- **nRF sends 1 Mbit/s ANT frames with BLE's modulation**
  (`CONFIG_RADIANT_NRF_TX_BLE_1MBIT`, default y,
  [ADR 0032](docs/decisions.md#adr-0032); `=n` gives the old mode). Receiving is
  unchanged. In one room a Garmin stick needed 2.1-3.5 dB less power for the
  same loss (four runs) and an ANT USB Stick 2 3.0-3.5 dB less (three; a fourth
  was unclear) ([record](docs/evidence/bench/2026-12-24-ble-default.md)).
  Acknowledged data, bursts and arrival time stayed within limits in the
  [first comparison](docs/evidence/bench/2026-12-16-ble-modulation.md).
  Bandwidth is not measured; the nRF5340 had only a quick check, the small nRF52
  parts none.
- Built against nRF Connect SDK v3.4.3 (Zephyr 4.4.2), up from v3.4.0. v3.4 is
  the last NCS line with nRF52 support.
- Bridge factory reset: hold `sw0` for 20 s (was 30 s).
- `CONFIG_ANT_DONGLE_SELF_CHANNELS` allows 0-6 (was 0-8, but more than 3 never
  built). The MQTT bridge searches with four self channels instead of two
  (channels 7 to 4; the host keeps 0-3). The Matter image keeps two. Above 3
  the sample ring (`CONFIG_RADIANT_BRIDGE_RING_CAP`) grows to fit.
- **Device type `0x62` is now the Equipment Component fan.** The old `0x62`
  Smart Fan, which was never implemented, is withdrawn.
- `CONFIG_RADIANT_SEC` is split: `CONFIG_RADIANT_SEC_CRYPTO` and
  `CONFIG_RADIANT_SEC_X25519` build without per-channel link security. Images
  with `CONFIG_RADIANT_SEC` are unchanged.
- The heart-rate strap preset (`apps/hrm_ble/dual.conf`) sends no serial number
  over ANT+ or Bluetooth; `CONFIG_RADIANT_PRODUCT_PRIVACY=n` shows it.
- nRF52 builds with Nordic's NFC tag library stop with an error when RadiANT
  would use TIMER4; the message gives the overlay that moves it to TIMER3.
- Shared channels (types `0x20`/`0x30`) act as Rev 5.1 says instead of running
  as plain channels: a slave is given only frames addressed to it or to 0, and
  cannot start a burst.
- The treadmill calorie estimate replaces ACSM (LCDA, Height-Weight-Speed, RE3
  and a Mifflin-St Jeor resting rate; [README](apps/treadmill/README.md)).
  Gross by default, `CONFIG_TREADMILL_ENERGY_NET` for net.
- The trainer simulators report a simulated rider's power, not the target, with
  small variation in effort and cadence (`rider vary=0`, console `v 0`, is
  steady). A driver reports measured power, never the target.
- MQTT: running-dynamics cadence now has the unit `1/min`.
- A Compat Tier I/II attestation failure counts as a forgery only once the
  sender has claimed compat on that channel (a Garmin HRM-Pro sends pages
  `0x71`/`0x72` of its own).
- **Sensor and trainer apps use 1 to 2 KB more RAM**: Zephyr's system work queue
  has 3 KB of stack in `hrm_ble`, `power_meter`, `scale`, `trainer`,
  `smart_trainer` and `treadmill`. They had 1 KB, or 2 KB with Bluetooth, and by
  our estimate need up to 2.5 KB, so the stack could overflow. Every app but the
  simulator `apps/sim` now stops its Arm build if this stack looks too small. That
  is an estimate too: it does not read closed library code and allows 1 KB for
  each call into it. OpenThread's own queue is not judged. Of the apps new in this
  release, the Bluetooth lever and the Bluetooth-only component also have 3 KB,
  and the nRF bike light 2 KB (40 B of 1 KB were left on an nRF52 DK).
- **MPSL's work queue stack is Nordic's 1 KB** in every Bluetooth and RadiANT
  image that states no other size. With RadiANT as a west project it was 2 KB,
  which the images on our bench never had. The system work queue's default still
  depends on that, so an app with Bluetooth or OpenThread should state
  `CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE`. `radiant/samples/dual_receiver` now does
  (3 KB): it had 2 KB in a plain NCS tree and needs up to 2.5 KB.
- Built from `master` since 1.3.0, not from a release? Update all your bike
  lights together. Older ones flash at half the rate in mode 6, do not sync with
  other riders' new lights, and have network faults that are fixed here: a main
  light could send its clock one message old, so the others held a flash for
  125 ms; a light's pattern could jump by up to 125 ms when its network ended; and
  a light could miss a mode change or join late. A light without a configured
  device number gets a new one: pair it again.

### Security

- **The Matter image is signed with MCUboot's public default key and uses the
  test DAC and default passcode** ([ADR 0027](docs/decisions.md#adr-0027)).
  Anyone can sign an update for it. A product must use its own key
  ([SECURITY.md](SECURITY.md)).
- A burst sent while its channel searches, whose second block came late, could
  stop reception on every channel until a restart. A forged acknowledgement
  could cause it.
- Compat Tier I: a locked receiver takes a new epoch and key only once the
  page's tag matches. A forged page could move the epoch by one.
- One-bit CRC repair could hand the host wrong data (three wrong bits look like
  one 1 time in 138, not 1 in 341 as documented). A repaired frame must now
  agree with the sensor's clean frames; new sensors, rare pages and encrypted
  payloads mostly get no repair. Refusals: `0xF7` page 13.
- The CH572 and PB-03F trainers accept Bluetooth control from unpaired devices, so
  anyone near can take control. The PB-03F one has no pairing at all.

### Added

- Releases carry `radiant_sbom.spdx.json` (SPDX 2.3), starting with this one.
  It lists sources, not what one image links ([note](docs/eu/sbom.md)).
- [`docs/eu/`](docs/eu/README.md): fill-in documents for a manufacturer selling
  a RadiANT product in the EU under the Cyber Resilience Act.
- [`docs/status.md`](docs/status.md): which parts are ready, preview, demo or
  not ready.
- **Bike lights (ANT+ `0x23`/`0x24`)** ([which mode when](docs/device-profiles.md#321-bike-lights-device-types-0x23-and-0x24)):
  - `apps/bike_light` builds a starter light (`light.conf`): button, System OFF,
    last mode kept, watchdog, battery level, device number from the chip's ID.
  - Light networks as the Edge forms them, and a network clock (page `0xF8`) so
    RadiANT lights in one network share their flash phase.
  - A controller (`radiant_light_controller`), MQTT control
    (`CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL`), `tools/ant_light_control.py`,
    decoding (`CONFIG_ANT_DONGLE_BIKE_LIGHTS`) and, experimentally, a Matter
    On/Off Light (`CONFIG_RADIANT_MATTER_BIKE_LIGHT`). All default n.
  - Brake-only mode 61 (`CONFIG_BIKE_LIGHT_BRAKE_ONLY_MODE`, default n).
  - A steady-only build for markets that forbid a flashing bicycle light
    (`CONFIG_BIKE_LIGHT_STEADY_ONLY`, `LIGHT_STEADY_ONLY`, default off): no
    flash or Beacon modes; a brake still shows, steady.
  - `module.conf` and `LIGHT_CERTIFIED_MODULE` stop a build outside a module's
    transmit settings (2457 MHz, at most +4 dBm after rounding, on the CH572
    modulation index 0.5). This does not show that any module grant covers it.
  - **Lights of different riders flash together**, by a shared beacon (device type
    `0x68`). On by default on nRF, the CH572 and the PB-03F, except in the PB-03F's
    console image, where it does not fit. It costs two radio channels and a
    receiver that is on 1.1 s in every 20 s. To leave it out:
    `CONFIG_RADIANT_LIGHT_GROUP_SYNC=n`, or `LIGHT_GROUP_SYNC=0` on the small chips.
    On one desk an nRF52 DK, a CH572 and a PB-03F flashed within 3.9 ms of each
    other as separate riders, and within 7.3 ms in one network
    ([record](docs/evidence/bench/2026-12-29-rider-sync.md)). It missed two limits,
    late or skipped slots and a steady flash at connecting (Known issues), and some
    checks were not repeated on the final code. The PB-03F image without a console was only seen in step by eye. Not
    tested: range, a head unit, two nRF lights, the nRF54, battery cost, and more
    than three riders (simulation only).
- **RadiANT on WCH's CH572** (12 KB SRAM): a heart-rate sensor, a bike light
  and a simulated smart trainer that ANT+ FE-C and Bluetooth FTMS control at
  once, with a USB console and loader that need no button
  ([README](radiant/port/ch572/README.md)). Optional BLE encryption
  ([docs](docs/ch572-ble-encryption.md)); a pairing button
  (`-DBLE_PAIR_BUTTON`, `-DBLE_PAIR_LIGHT`) worked on one board with a Windows PC.
  - The light has a button (PA5 to ground) and an off mode the button wakes
    ([worked on one board](docs/evidence/bench/2026-12-30-hands-on.md), with a wire
    as the button; the current is not measured). Its LED is on PA2-PA4.
  - For a product, `CH572_RESCUE_USB_MS=0` turns off the USB rescue timer. Hold
    the button at power-on for the loader. `flash.py --no-console` suits an app
    without a console.
  - The transmit modulation index is a build setting (`CH572_MOD_INDEX`, default
    0.3125).
- **PB-03F (PHY6222)**: a bike light, a RAM loader, and two simulated trainers,
  one ANT+ (FE-C) and one Bluetooth (FTMS, no pairing), never both in one image
  ([README](radiant/port/phy62xx/README.md)). The light's button,
  off mode and wake [worked on one kit](docs/evidence/bench/2026-12-30-hands-on.md);
  the current is not measured. A light built without a console needs its own
  `LIGHT_DEVICE_NUMBER`.
  Each trainer [ran for an hour on one bench](docs/evidence/bench/2026-12-30-pb03f-trainers.md),
  loaded into RAM: the ANT+ one with a Garmin stick, the Bluetooth one with a
  Windows PC. Not tried: an Edge, a phone, Zwift, or a start from flash. The
  Bluetooth trainer's own answer time was not shown to be within 2 µs of 150.
  Those images were built before the last merge. The merged ones ran for about 11
  minutes each on the same bench, from RAM, and passed.
- The CH572 apps, and the PB-03F's light and trainers, reset if their stack is used
  up, instead of running on with damaged data (tested on the PC; no board has
  needed it yet).
- The bare-metal ports share one light application (`radiant/port/light`) and a
  radio engine for simple chips. Each board supplies the battery level; without
  a sense circuit page 1 says unknown (how-to for ADC and I2C gauges).
- **Equipment Component Service** ([design](docs/radiant-actuator.md),
  provisional device types `0x62`-`0x67`, `0x73`, `0x74`): one control model
  on RadiANT and BLE for a dropper, suspension, brake (reporting only), aero
  element, tire pressure, strength machine, gear changer and fan. Off by
  default. `apps/equipment` builds simulated reference devices, `apps/remote`
  levers and remotes, `apps/dongle_thread/ecomp.conf` an MQTT controller, and
  `tools/` host tools. BLE needs LE Secure Connections. Both apps restart after
  a crash or hang (`CONFIG_APP_RESTART`), and nothing moves by itself
  afterwards. A strength acceptance run (`tools/ant_strength_accept.py`,
  `CONFIG_RADIANT_ANT_TX_SENT_HOOK`) checks what was actually transmitted.
- Levers have a battery build (`apps/remote/lowpower.conf`). The RadiANT one
  shifted on the bench as the plain build does, with none of 240 presses lost
  ([record](docs/evidence/bench/2026-12-27-side-work.md)); its current is an
  estimate ([docs](docs/battery-builds.md)).
- Heart-rate sensors answer a display's page requests and send pages 6, 7 and
  9, so a Garmin Edge shows manufacturer, serial and versions.
- ANT+ Running Dynamics (`0x1E`), send and receive: an HR-RD strap
  (`apps/hrm_ble/rd.conf`), Matter bridge decoding and `tools/rd_display.py`.
- ANT+ Shifting (`0x22`) page codecs, a leader and a simulator.
- `radiant/samples/csc_sensor` (ANT+, BLE or both). `CONFIG_RADIANT_MAX_CHANNELS`
  sizes the per-channel arrays; `CONFIG_RADIANT_BACKEND_REQUIRE_LIVE` makes the
  null backend a build error.
- nRF52832 (checked on air), and nRF52810/nRF52805 (checked only in emulation
  on an nRF52832). Transmit power stops at +4 dBm on them.
- Seeed XIAO nRF54LM20A: board support and a UART dongle image (not released).
- MQTT bridge: `open <profile>` for a pairing window on one profile
  (`CONFIG_ANT_DONGLE_MQTT_PAIRING`, default n), crank cadence, and bike speed
  sensors (`CONFIG_ANT_DONGLE_BIKE_SPEED`, default n).
- Matter and MQTT bridges log after a crash what it was; Matter also raises
  *SoftwareFault*, and *BootReason* no longer always says "power on" (the crash
  record is not yet tried on a board).
- Library only, not tried on air: BLE FTMS records for cross trainers, climbers
  and rowers. Also an integer trainer model and a power-holding brake
  controller (simulation only).
- Treadmill: FTMS Expended Energy, on the same switch as FE-C page 18
  (`CONFIG_TREADMILL_FEC_METABOLIC`, default off). At the default MTU the
  Treadmill Data record is split into two notifications.
- Off by default: multi-packet bursts on MPSL builds
  (`CONFIG_RADIANT_GATE_MPSL_EXTEND`, with `_ADAPTIVE_LEAD` and `_TX_GROW`; on in
  some Equipment Component builds, not yet passed on the bench);
  `CONFIG_RADIANT_SCHED_HELD_RETRY_ALWAYS` and
  `CONFIG_RADIANT_SEARCH_PAST_UNANSWERED` (simulated only).

### Changed

- Bike lights: slow flash (mode 6) runs at 60 a minute instead of 30, the low
  level is 15 % of full instead of a third, both Beacon modes are on the button
  by default, and a dimmable light's steady modes are no longer dimmed twice.
- A bike light command queued before its index was rebound to another device is
  answered `no_light`.
- The MQTT pairing window searches sensor profiles before Equipment Components,
  and one reopened within 60 s carries on where the last stopped.

### Fixed

- Dongle: Zwift on Android works again. Android's ANT service sends proximity search
  (`0x71`) with a five-byte body while it sets up a search, and 1.3.0 refused that.
- **MPSL builds (Bluetooth, Thread or Matter beside ANT) of 1.3.0 could lose one
  of their two radio timeslot sessions until reset**, so searches for new or
  lost sensors were refused.
- MPSL builds could leave sensors unheard: one of three or more tracked, one of
  three within 24 ms or of two 1.9-2.0 ms apart. The search could be starved,
  and a fast sensor beside a slower one lose every other message.
- A second master channel no longer starves the first (0 of 200 requests
  answered on the bench, 180 of 200 fixed). An offset you give is kept.
- A master on nRF no longer runs slightly fast (up to 240 ppm at 120 Hz, under
  10 ppm at 4 Hz).
- A slave with a burst queued no longer loses both transfers when its master
  opens an exchange in the same slot (also in 1.3.0).
- A channel with a long period keeps its master through lost messages (the
  window grows with drift; by calculation, not measured on air).
- Receivers that can match only one device number at a time (long-match builds,
  CH572, PB-03F) search only for the devices you named, when every search names
  one. A CH572 light whose main light had been quiet for 16-20 s was back in step
  in 0.2-3.0 s instead of 8-53 s; other receivers are not measured.
- A search revisit dropped because the steer queue was full no longer doubles
  that channel's revisit gap. An idle weight scale stops advertising over
  Bluetooth.
- Heart rate: common and compat pages are no longer read as 0 bpm (MQTT bridge,
  dual receiver sample); a half-rate receiver now hears background pages (one
  every 65, was 64); a strap answering page requests no longer drops out for
  seconds (simulated only).
- nRF52840/52833 reported RSSI 1-2 dB too low above 11 degC, and every nRF
  logged the die temperature ten times too small. Proximity search now accepts
  sensors that were that far below its threshold.
- nRF52840 long-range mode has Nordic's erratum 191 workaround (not on air yet).
  Nordic's NFC tag library keeps answering phones after RadiANT starts.
- MQTT: the pairing window reaches the whole profile table, and `bridge.conf`
  enables `CONFIG_OPENTHREAD_SLAAC`, so a broker off the Thread mesh is reached.

- Smart trainer, FE-C page 25: for a moment after a command the power shown was not
  yet in the accumulated power. Both now agree.
- A search that times out during a transfer now reports `EVENT_TRANSFER_TX_FAILED`
  before the channel closes; the dongle could lose a burst buffer.
- `apps/coex154` links again with `rx_ant.conf`.

### Known issues

- What is untested: [status table](docs/status.md) and [TODO](TODO.md).
- MPSL builds run no multi-packet bursts unless built as above.
- As in 1.3.0: a channel that finds its sensor while another searches can lose the
  next frame (about 2 % of the time); an MPSL scan beside several tracked channels
  can be slow; no dongle image has a watchdog.
- Bluetooth lever: a pause of 20 minutes ends its link. On the bench, with the link
  ended after 6 s to save time, none of 200 first presses was lost (16 of 80 before
  the change); after the real 20 minutes, none of 3. Not tested with a second lever
  or a phone connected. Update the lever and the gear changer together: an older
  lever lost most first presses with a new gear changer in an uncounted trial.
- With rider sync on, the CH572 light sometimes handles a radio slot late and does
  not send that frame: 25 of about 64,300 (0.04 %) on the bench. The PB-03F skipped
  2 to 4 slots in a run as the main light. The lights stayed in step.
- Bike lights show one steady flash of up to 1.3 s when a head unit connects them.
  This was seen with our own controller, which asks for steady first.
- Simulated trainers: a change from resistance to target power can stop the
  simulated rider for a moment and then overshoot the target. This is from a model
  on the PC; the change waits for a later release.
- Of the Equipment Component bench blocks B1-B7, only tire pressure met its
  limits ([record](docs/evidence/bench/2026-12-20-ecomp.md)).
- A RadiANT heart-rate strap has no Private mode: it broadcasts openly.
- The dongle uses Garmin's USB IDs (`0FCF:1009`), an open risk
  ([ADR 0003](docs/decisions.md#adr-0003)).
- An unpaired BLE central can end a provenance session; verified-power scoring
  values are provisional. Battery builds are unchecked on an nRF52840.

## [1.3.0] - 2026-12-10

Six dongle images, the only binaries in the release: Feather nRF52840 with and
without LED activity, Nordic nRF52840 Dongle, and Pro Micro nRF52840 with a
crystal, the same with payload security, and without a crystal. Everything else
is source. Two changes break existing setups: integrators move to the
`radiant_*` names, and nodes generate their own device numbers, so receivers
re-pair once.

### Added

- Release images `radiant_dongle_feather_quiet.uf2` and
  `radiant_dongle_promicro_security.uf2` (`X_AUTH`/`X_CONF` channels; no X25519
  pairing or compat attestation). Pro Micro images reboot into their UF2
  bootloader over USB (`tools/ant_probe.py --reboot-to-bootloader`).
- The dongle reports a serial number (`0x61`, `0xC6`): Zwift's reset-to-first-key
  time drops from 42-94 s to 11-15 s. Inbound multi-packet bursts complete (not
  on MPSL builds). Proximity search (`0x71`), bins 1-10.
- The repository root is a Zephyr module with the `radiant_ant_*` API on stock
  Zephyr ([radiant/README.md](radiant/README.md)). **Renamed since v1.2.0:**
  `antr_` is `radiant_ant_`, `ANTW_` is `RADIANT_WIRE_`, `profile_`/`node_` are
  `radiant_profile_`/`radiant_node_`, `MATTER_*` is `RADIANT_MATTER_*`, headers
  are `<radiant/...>`, and the battery page's `battery_id` is now
  `battery_count`/`battery_index`.
- Eight networks, and any network key (ADR 0029). A key other than ANT+, public
  or ANT-FS gets a RadiANT-native address, which Garmin never hears. Channel
  status shows networks 4-7 as 0-3. `CONFIG_RADIANT_SEARCH_MULTI_ADDR` (default
  n) makes the search take turns between addresses.
- BLE fitness profiles (power, speed/cadence, running, weight, FTMS, battery),
  each with an ANT+ publisher, decoders and `radiant_ble_central`.
- ANT+ bike speed/cadence (`0x79`-`0x7B`) and Bike Radar (`0x28`; telemetry
  only, not a certified radar display).
- Low power: `CONFIG_RADIANT_NRF_LOW_POWER`,
  `CONFIG_RADIANT_CC26XX_XOSC_HF_RELEASE` and `lowpower.conf` for the power
  meter and heart-rate node ([docs](docs/battery-builds.md)).
- Device provenance (verified race power), development grade, on by default in
  the trainer and power meter apps; an unprovisioned unit behaves as if off. The
  demo root's key is public, so it proves nothing; dongle images keep provenance
  off ([spec](docs/radiant-provenance-spec.md)).
- Matter bridge: an "ANT+ Discovery" switch, rules outputs that can be compiled
  out, and `CONFIG_ANT_DONGLE_MATTER_HR_PASSENGER` (default n; a mislabelled
  Flow sensor, bpm shows as m³/h).
- Factory reset on the MQTT and Matter bridges: holding `sw0` 30 s erases the
  whole settings partition.

### Changed

- Wildcard search is on by default on nRF and TI (discovery 0.5-1 to 4-12
  sightings/s); `long_match.conf` / `ti_long_match.conf` build the old match.
- MPSL builds book tracked slots a period ahead; a contended slot raises
  `EVENT_CHANNEL_COLLISION` (0x09), not `RX_FAIL`.
- CRC repair is on in the dongles (`crc_repair_off.conf`). Host frames with LEN
  39-255 are dropped and counted; `0xF6` is 36 bytes. A held acknowledged
  command fails right after `RX_FAIL_GO_TO_SEARCH`.
- Capabilities claim less (search sharing, selective data update, encrypted
  channel, advanced-burst hopping); the commands still work.
- Level 3 is a true 0 dBm; UART builds send STARTUP with the reset cause.
- Nodes generate their identity key on first boot (was 4242/4243).
- The heart-rate node sends ANT+ and BLE together by default
  (`ble_suppress.conf`, which replaces `ble_nosuppress.conf`, opts in to
  suppression).
- Treadmill range options drop `_BLE`: `CONFIG_TREADMILL_MAX_SPEED_CENTI_KPH`,
  `CONFIG_TREADMILL_MIN_INCLINE_DECI`, `CONFIG_TREADMILL_MAX_INCLINE_DECI`.
- The nRF backend needs no board overlay (it takes a free TIMER or stops the
  build).
- A sleeping sensor stays `Reachable` on the Matter bridge. Bridge storage older
  than version 2 is no longer converted: it is refused and left untouched, and
  bridged endpoints stay off until a factory reset.
- The nRF5340 app-core companion moved to `apps/dongle/nrf5340_appcore`. Docs
  reorganised: `docs/architecture.md`, `docs/decisions.md`, `docs/evidence/`.

### Fixed

- A host tool that dies mid-frame no longer swallows the next command
  (`CONFIG_ANT_DONGLE_HOST_FRAME_GAP_MS`, 20 ms; keep split frames closer).
- Legacy heart-rate straps and Garmin radars are heard. Acknowledged data and
  bursts arrive and complete as such, both directions; a burst's late completion
  no longer corrupts the next burst's payload.
- A lost sensor no longer stays tracked; MPSL builds no longer assert `69:108`.
  `SYSTEM_RESET` is answered in 2.6-5.4 ms, not ~52 ms.
- TI: the dongle answers under load; carrier-offset loss is gone; slave
  acknowledged data works.
- BLE heart-rate and treadmill builds keep their settings. Host commands `0x6E`,
  `0x79`, `0x5B`, receive-only slaves and extended data follow Rev 5.1;
  advanced-burst capabilities report 8-byte packets.
- FE-C page scheduling, FTMS Stop/Reset and incline/speed range on the treadmill
  and trainers. Two transmitted pages: common battery page 82 and the
  treadmill's SDM cadence.
- Matter bridge: endpoint ids are not reused, failed restores and removals are
  retried, the store is cleared after the last fabric is removed.
- MQTT retries with backoff; Linux udev rule `host/linux/70-radiant-ant.rules`
  (remove any `99-ant-usb.rules`). Weight-scale trust is judged at the weigh-in;
  race receipts stay final.

### Security

The first four apply only to `security.conf` builds
(`radiant_dongle_promicro_security.uf2` among the images).

- A secured channel keeps verifying beside other traffic. No plaintext or
  unjudged leaks on acquiring, scan or acknowledged frames.
- Replay: signed epoch anchor, replay floors, no compat rekey rollback. Pairing:
  nonces committed first, constant-time X25519, `0xF3` write-only.
- Matter: one stray or spoofed page-84 frame no longer creates endpoints.
- Host tools and the Zwift shim redact key bytes by default. Windows flashers:
  paths and serials with shell metacharacters can no longer run commands.
- Releases carry checksums and a GitHub build-provenance attestation
  ([SECURITY.md](SECURITY.md)).

### Known issues

- MPSL builds cannot run multi-packet bursts or burst retries, and a scan beside
  several tracked channels can be slow (observed once).
- About 2 % of acquisitions lose the next frame while another channel searches.
- Battery builds are only partly bench-tested, none on an nRF52840.
  Verified-power scoring values are provisional.
- The MQTT sink has never run against a real broker. No image has a watchdog.
- An unpaired BLE central can end a provenance session; the experimental
  smart-trainer service accepts unauthenticated writes.

## [1.2.0] - 2026-11-06

Bridge product (`apps/dongle_thread`, MQTT and Matter sinks), the treadmill,
BLE heart-rate and trainer reference designs, the nRF5340 network core and the
TI CC2652P dongle, acknowledged data on MPSL builds, `0xF6` health counters and
opt-in RadiANT security; release images cut from the clean-room backend. Full
entry: [`CHANGELOG.md` at v1.2.0](https://github.com/winedarksea/RadiANT/blob/v1.2.0/CHANGELOG.md).
