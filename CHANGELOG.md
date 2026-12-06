# Changelog

Notable changes only, newest first. Format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/); versions follow
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).

**This file has a length budget, like `README.md` does.** If it grows past
roughly 200 lines, drop the oldest entries rather than letting it become a
second copy of `git log` — a changelog nobody finishes reading is one nobody
reads.

## [Unreleased]

### Added

- **Battery builds for the power meter and the heart-rate node.**
  `apps/power_meter/lowpower.conf` (`CONFIG_POWER_METER_BATTERY`) and the
  rewritten `apps/hrm_ble/lowpower.conf` (`CONFIG_HRM_BATTERY`) drop the log,
  console and UART driver (and the meter's shell) and imply
  `CONFIG_RADIANT_NRF_LOW_POWER`. The power meter closes its channel after
  120 s without motion (`CONFIG_POWER_METER_IDLE_SLEEP_S`) and wakes on sw0;
  the HR node enters off-body standby 15 s after skin contact is lost (ANT+
  closed, BLE disconnected, advertising stopped) and runs its node tick at
  500 ms. Build with `boards/sense_wake_<board>.overlay`, which moves sw0 to
  PORT/SENSE detection. Bench fragments `power_diag_quiet.conf` and
  `console_on.conf` for both apps. `build_all.ps1` gains the power meter
  rows and the battery rows with `.config` and `zephyr.dts` read-backs.
  Build-verified; the P1-P4 bench gates are open. See
  `docs/battery-builds.md`.

- **ANT+ Discovery switch on the Matter bridge.** A permanent On/Off switch
  on fixed endpoint 2 (On/Off Plug-in Unit under the Aggregator, named "ANT+
  Discovery") opens the same 60 s pairing window as a short press of `sw0`,
  so a dongle on a wall charger can pair sensors from Apple Home or Home
  Assistant. Turning it off closes the window early, and it turns itself off
  when the window closes. Any fabric may operate it (spec-default Operate
  privilege). It sits outside the 16-endpoint bridged quota, and dynamic
  endpoints still start at 3. Replacing upstream's placeholder clusters on
  endpoint 2 leaves both Matter images smaller: nRF54L15 −672 B flash / −752 B
  RAM, nRF52840 −640 B / −768 B. `CONFIG_ANT_DONGLE_MATTER_DISCOVERY_SWITCH`
  (default y).

- **A Pro Micro security image, `radiant_dongle_promicro_security.uf2`:** the
  crystal Pro Micro image built with `security.conf`, so a host can configure
  RadiANT's `X_AUTH`/`X_CONF` channels over `0xF1`–`0xF4` without building
  firmware. It keeps USB reboot to the bootloader; X25519 pairing and compat
  attestation are not compiled in. A tag now attaches six images.
- **Device provenance (verified race power), Milestone 1.** A device with a
  manufacturer-certified P-256 key signs what it measured, and a race server
  verifies it through the rider's untrusted relay (`docs/radiant-security.md`
  section 12, rulings R1-R179 written in). On by default in `apps/trainer`,
  `apps/power_meter` and `apps/smart_trainer` (every preset, ANT-only and
  dual, nRF54L15 and nRF52840); opt-in on `apps/treadmill` (`provision.conf`,
  FE-C only, BLE allowed). `no_provenance.conf` turns it off. An
  unprovisioned unit transmits exactly as with provenance off; the factory
  step is `provenance pubkey`, then `prov cert <hex>`. smart_trainer costs
  +71 KB flash / +13 KB RAM ANT-only and about +57 KB / +13-14 KB dual
  (ceilings in `release.yml`); BLE builds size the PSA key store at 20 slots
  (Zephyr's generic 16 plus provenance's 4). Every image is development
  grade: the demo root's key is public and the example devices sign
  "simulated source". The dongle builds keep it off. Guides:
  [`provenance-manufacturer-guide.md`](docs/provenance-manufacturer-guide.md),
  [`provenance-platform-note.md`](docs/provenance-platform-note.md).
- **ANT+ Bike Radar (device type 0x28).** Codecs and a radar master
  (`radiant_profile_radar.c`), a bridge adapter publishing nearest-target
  range, closing speed, side, threat, target count and availability with the
  profile's 2 s target timeout (opt-in, `CONFIG_ANT_DONGLE_RADAR`), the Python
  mirror, and `ant_sim.py --profile radar` scenarios. Cross-checked on air
  against a Varia RTL510, RTL515 and RearVue 820; a Garmin Edge paired with the
  simulated radar and showed its vehicles. Telemetry only, not a certified
  radar display.
- **Capture tools.** `tools/ant_record.py` (scan or pinned channels, message
  kind, RSSI, receiver timestamps, scheduled acked sends, walk-test marks),
  `.antcap` v2 (kind and RSSI columns; v1 files still read), `ant_sim.py
  --replay`, and `tools/promisc_log.py` for the promiscuous sniffer, which
  now takes its device numbers from the build line.

### Changed

- **`CONFIG_RADIANT_NRF_LOW_POWER` is no longer marked experimental.** Its
  gates passed under the owner's ruling of 2026-11-19 (ADR 0025), with a
  TI-only receiver loss excess of ~0.3-0.4 points accepted. Still default n.
- **`apps/hrm_ble/lowpower.conf` now turns the console off.** Add
  `console_on.conf` last for a bench image that logs (Gate G4's
  `node_ble_lp_pd` row does).

- **The receive slip guard's alternation count is word-level.**
  `radiant_addr_alt_run()` counts the longest alternating run with 64-bit
  operations for addresses up to 8 bytes, looping once per bit of the run
  instead of 39 times. The guard calls it once per filter on a filter-memo
  miss, inside the masked scheduler pass (about 17 us each on the Pro Micro
  before). Results are bit-identical to the old loop, checked against it as an
  oracle; `radiant_frame.c` stays outside the O2 hot set. Costs 114 B of
  flash on the Pro Micro (the 64-bit path sits beside the kept bit loop).
- **A sleeping sensor stays reachable on the Matter bridge.** `Reachable` now
  means bound: only a bind or an unbind changes it, so a strap on the hook or
  a trainer in standby shows as idle rather than "No Response". At the stale
  edge the occupancy outputs clear and measured values (temperature,
  humidity, pressure, flow) go null until the next fresh sample. Restored
  endpoints read reachable once their sensor's binding is back, and their
  measured values read null until the sensor is heard.
- **Honest rides reach "scored power verified".** The reference scorer's
  method follows the authenticated class (FE-C and the `0x0B` trainer
  accumulated with a 20 s horizon, crank meters instantaneous; FE-C
  accumulated `g_sched` 1.25 s), the server densifies to T = 4 s around the
  gun and finish, windows get an edge allowance, under-scored windows count,
  crank holds are forgiven up to min(1 kJ, 2.5 s x `P_event`) per window and
  2 kJ per race hour, and the finish straddle bound tightens. Eligibility
  gains bounds: a straddle over 64 s is not eligible and long gaps count as
  excluded time. On the 54-ride honest corpus every ride is eligible and at
  least 80 % verify (gated in release; 18 rides in CI). All values
  provisional until the bench settles them (R158, R160-R174).

### Fixed

- **Security: `decode_pcap.py` no longer prints keys.** The default and `-o`
  text exports showed every byte of network keys, encryption keys, the RNG
  seed, NVM crypto keys, RadiANT root keys and the pairing private scalar.
  Key bytes are now `..` in both directions, by the firmware trace's and the
  shim's rule (new `tools/ant_key_msgs.py`, pinned to both C tables by a
  test). Frames recovered at EOF, or found inside a corrupt key frame, show
  only name and length. `--raw` is the explicit unredacted mode: it warns on
  stderr and its output starts with a `# SENSITIVE` line.

- **`ant_verify.py` honours the verification it was asked for.** A
  `--compat-key` run on a wildcard channel (device number 0) used to drop to
  CLEAR. It now binds to the sender's device number from the extended channel
  id (checking the device type), refuses payloads it cannot attribute
  (counted as `unattributed`), and is UNVERIFIED if the sender changes or is
  never resolved. A keyed replay stream recorded as `#0` is a run fault. The
  attestation verdict now needs fresh evidence, as the firmware's
  `radiant_sec_compat_stream_verdict()`: a Tier I page verified within 2 x T
  (new `--attest-interval T`, default 20 s), judged at the end of the listen
  window or capture. With `--attest-window N`, at least one Tier II window
  must also have verified; a Tier II-only sender is judged on a window
  verified within 2 x N periods instead. Before, a run passed on stale or
  Tier I-only evidence. The summary gains `fresh`, `reason` and `sender`.

- **`ant_verify.py`'s Tier II check no longer grows without bound or follows
  a rejected tag.** Without `--attest-window` it keeps no payloads (it kept
  every one a Tier I-only session received); with it, at most N+1, then the
  window counts as LOST, as the firmware's `rx_absorb()`. The full window
  index is now reconstructed from the last VERIFIED window plus elapsed time,
  so a forged or incomplete tag page can no longer make every later genuine
  window fail after the low byte wraps.

- **A host tool that dies mid-frame no longer swallows the next tool's first
  command.** A partial host frame is now dropped when the host has been silent
  for more than 20 ms and then sends a SYNC, on every transport (legacy USB,
  USB_NEXT, UART); the silence is stamped as each chunk is handled, so a busy
  bridge or USB backpressure cannot fake it, and the SYNC condition keeps a
  stalled CPU from cutting a frame. The dropped frame counts once in
  0xF6 `host_desync`. `CONFIG_ANT_DONGLE_HOST_FRAME_GAP_MS` (default 20, 0
  turns it off). A host that splits one frame across writes must keep the
  pieces under 20 ms apart. `tools/bench_midframe_reopen.py` on the Pro Micro,
  frame cut inside the payload: 0/50 answered before at 2-4 bytes, 50/50 after
  at 2-6 bytes.

- **A trainer power-cycled in the last 5 min before the gun no longer costs
  eligibility.** The race server ended the earlier boot's session at the
  later session's creation, which can fall after the gun, so the closeless
  old session covered race time ("calibration unknown: no signed close").
  It now ends it at the later boot's latest possible start, from the signed
  opening tick, the opening's arrival and the drift bound (R185). A
  power-cycle in about the last minute before the gun still costs it.

- **Matter reachability no longer flips at random.** A STALE sample set
  `Reachable` false, and the rules engine's Worn/Active=0 sample at the same
  edge set it straight back to true.
- **Host tests.** The race receipt keys integral window lengths as `"16"`, not
  `"16.0"`, which a race acceptance test expected. `test_ant_verify`'s four
  compat classes skip without pyusb, as the rest of the file does.
- **FE-C provenance fetches no longer cost honest rides eligibility.** The
  race server's early RESEND names only frames already passed, RESENDs are
  paced to the device's drain, and a fetch gets 330 s (provisional): the FE-C
  ride at 1 Hz commands and 7 % loss is eligible again (R159).
- **Race server hardening from the provenance audit.** One malformed page no
  longer stops polling of other entrants (R175); uncovered, settings-excluded
  and long-gap time share one eligibility budget (R176); a certificate that
  fails its chain is fetched again rather than refused for good (R177);
  straddle race-side energy is capped at the 2,500 W boundary ceiling (R179).
  A one-key flag raised by a rider in radio range is accepted denial that the
  platform resolves (R178).

- **Matter factory reset recovers a bridge with a lost endpoint allocation
  record.** The next boot clears the stored endpoints and allocation records
  once CHIP has removed all fabrics.
- **Acknowledged messages to Garmin radars were always reported failed.** The
  radars acknowledge with control byte `0xF3`, and RadiANT's frame decoder
  required bits 2:0 to be `010`. Receiving now ignores bit 0; what RadiANT
  transmits is unchanged. Before: 0 of 24 completed; after: 6 of 6.

### Security

- **Matter: one stray or spoofed page-84 frame no longer creates endpoints.**
  A measured field (temperature, humidity, pressure, the bpm passenger) gets
  its Matter endpoint on its second sighting within 600 s instead of its first,
  so a single common-page-84 frame on a heart-rate strap's ID no longer adds
  persistent weather endpoints. Occupancy outputs still appear at once. A
  transmitter that keeps sending still gets through.

## [1.3.0] - 2026-11-25

### Added

- **Inbound multi-packet bursts.** A burst sent to RadiANT used to stop at
  packet 0. The receiver now listens for each next packet, drops duplicates,
  repeats its ACK into an empty window (`CONFIG_RADIANT_INBOUND_ACK_REPEATS`)
  and raises `EVENT_TRANSFER_RX_FAILED` (0x04); outbound bursts raise
  `EVENT_TRANSFER_TX_START` (0x0A). Garmin to RadiANT: 96-98 of 100 bursts of
  8 complete. Not on MPSL builds.
- **The dongle reports a serial number.** `0x61` and `0xC6` are answered in a
  Garmin stick's shapes (nRF: from the USB iSerial; TI: from the factory IEEE
  MAC) and capabilities advertise it again. Zwift asks for both: its reset to
  first `NETWORK_KEY` went from 42-94 s to 11-15 s.
- **A quiet Feather image, `radiant_dongle_feather_quiet.uf2`,** with no LED
  activity. A tag now attaches five images.
- **Pro Micro images reboot into their UF2 bootloader over USB**
  (`tools/ant_probe.py --reboot-to-bootloader`). Any host software that can
  open the device can now put these boards into a writable bootloader.
- **RadiANT is usable from other firmware:** the `radiant_ant_*` API
  (`<radiant/radiant_ant.h>`, `CONFIG_RADIANT_ANT_API`) lives in the `radiant`
  module with heart-rate samples, and builds on stock Zephyr. Every public name
  is `radiant_*`/`RADIANT_*`, and a west project entry is all a project needs:
  the repository root is a Zephyr module ([radiant/README.md](radiant/README.md)).
  Every header is `<radiant/...>`, profiles and the bridge included.
  **Renamed since v1.2.0** (and since master before 2026-11-22): `antr_` is
  `radiant_ant_`, `ANTW_` is `RADIANT_WIRE_`, exported `profile_`/`node_`
  names are `radiant_profile_`/`radiant_node_`, the bridge's `MATTER_*`
  macros are `RADIANT_MATTER_*`, and `#include "profile_*.h"` or
  `"radiant_bridge.h"` is `#include <radiant/radiant_profile_hr.h>` or
  `<radiant/radiant_bridge.h>`. Run `scripts/migrate_radiant_names.py <your
  dirs>` to rewrite your code.
- **Low-power options for battery nodes, default n**
  ([ADR 0025](docs/decisions/0025-power-diag-struct-and-lp-timebase.md)):
  `CONFIG_RADIANT_NRF_LOW_POWER` releases the HFXO and radio timer between
  slots (needs an LF crystal); `CONFIG_RADIANT_CC26XX_XOSC_HF_RELEASE` is the
  TI equivalent, refused in dongle images. `lowpower.conf` in
  `radiant/samples/hr_transmitter` and `apps/hrm_ble` turns them on. Estimated
  nRF54L15 idle ~811 to ~36-41 µA (software proxy; no meter on the bench).

### Changed

- **Treadmill machine range is transport-neutral.** Removed
  `CONFIG_TREADMILL_BLE_MAX_SPEED_CENTI_KPH`,
  `CONFIG_TREADMILL_BLE_MIN_INCLINE_DECI` and
  `CONFIG_TREADMILL_BLE_MAX_INCLINE_DECI`; set
  `CONFIG_TREADMILL_MAX_SPEED_CENTI_KPH`, `CONFIG_TREADMILL_MIN_INCLINE_DECI`
  and `CONFIG_TREADMILL_MAX_INCLINE_DECI` instead (same defaults, no BLE
  dependency). With BLE on they still feed FTMS's Supported Range values.
- **The nRF backend no longer needs a board overlay.** Without a
  `radiant,radio-timer` chosen node it uses TIMER4 (nRF52), TIMER20 (nRF54L)
  or TIMER2 (nRF5340 network core), and stops the build if the board already
  enables that TIMER. A chosen node still wins; existing images are unchanged.
- **Wildcard search is on by default on nRF and TI**
  ([ADR 0022](docs/decisions/0022-search-matches-a-wildcard-device-number.md)):
  the sweep is one set, and discovery went from about 0.5-1 to 4-12
  sightings/s (Garmin parity). In Zwift every untracked sensor listed in
  0.09-0.54 s with three channels tracked. `long_match.conf` /
  `ti_long_match.conf` build the old 24-bit match.
- **MPSL builds book tracked slots a period ahead in a second timeslot
  session** ([ADR 0021](docs/decisions/0021-tracked-slots-are-booked-a-period-ahead.md),
  resolving ADR 0018). Two tracked sensors 5 ms apart lose 0.7 % / 4.0 % of
  slots on `gate.conf` instead of 36 % / 68 %, and a search no longer starves
  a tracked channel.
- **A contended tracked slot alternates and raises `EVENT_CHANNEL_COLLISION`
  (0x09), not `RX_FAIL`**
  ([ADR 0024](docs/decisions/0024-contended-slots-alternate-and-are-collisions.md)),
  so self-collision cannot send a channel to search. Since 2026-11-21 a slot
  the arbiter lends to another stack (MPSL beside BLE or Thread) raises 0x09
  too instead of passing silently. A denied master transmit stays silent.
- **CRC repair is on in the shipping dongles,** now that it works on cc26xx
  and repaired broadcasts reach the host (until 2026-11-18 they were dropped
  at the last gate). 0 mis-repairs on the bench; `crc_repair_off.conf` builds
  without it. The radio hot path is also compiled at -O2 (+4.9 KB flash).
- **Damaged host frames:** LEN 39-255 is dropped silently and counted in 0xF6
  `host_desync` instead of being answered truncated, and a failed checksum
  byte of `0xA4` starts the next frame
  ([docs/ant-serial-protocol.md](docs/ant-serial-protocol.md)).
- **0xF6 is 34 bytes** (`uart_rx_overruns`); an unmeasurable field reads
  `0xFFFF`. v1.2.0's `ant_health.py` shows that as
  `sets_advanced_uncovered = 65535`, meaning "not measured".
- **A held acknowledged command no longer outlives the channel's search:** it
  fails right after `RX_FAIL_GO_TO_SEARCH`, as on a Garmin, and a command sent
  while searching goes out on the reacquiring frame.
- **The heart-rate node transmits ANT+ and BLE together by default;**
  suppression is opt-in with `ble.conf;ble_suppress.conf` (was
  `ble_nosuppress.conf`). Not yet run on air.
- **Nodes generate their identity key on first boot**
  ([ADR 0020](docs/decisions/0020-k-dev-is-generated-on-first-boot.md)): each
  unit gets its own device number instead of 4242/4243; receivers re-pair once.
- **Transmit power:** an explicit level 3 is a true 0 dBm; the boost goes to
  +8 dBm on nRF54L15 and +5 on CC26xx. UART builds send STARTUP with the reset
  cause at every boot.
- **Capabilities claim less** (search sharing, selective data update,
  encrypted channel, advanced-burst hopping); the commands are still accepted.
  The sweep follows the ANT+ key's network and keyed searchers' RF.

### Fixed

- **A slave that acquires on acknowledged data or a burst delivers it as
  that.** The search posted a master's `0xAA`/`0x8A` opener to the host as
  `BROADCAST_DATA`, unacknowledged. It now goes up as `ACKNOWLEDGED_DATA` or
  `BURST_DATA` sequence 0, and a bidirectional channel ACKs it at +2190 µs;
  when that slot can no longer be reached the message is dropped
  unacknowledged, so the master resends it. A background scan reports
  acknowledged and burst messages as such (Rev 5.1 9.5.4.5) and no longer
  posts ACKs; its burst sequence comes from one bit, so it reads 0,1,2,1,2.
  `0x2A`/`0x4A`/`0x6A` no longer claim or re-anchor a channel.
- **A tracked frame that does not decode is a miss,** not the sensor heard:
  one with a matching address and CRC but an unknown control byte used to
  keep a lost sensor tracked. It now raises `RX_FAIL` and, repeated, sends
  the channel to search.
- **Treadmill: FTMS Stop and Reset report a deck that refused.** Stop answers
  failure and keeps Training Status when the belt refuses speed 0; Reset
  releases control and notifies only when speed and incline both reset.
- **Treadmill: any ANT+ transmitter could command the deck past the
  machine's range.** FE-C page 51 was bounded only by the wire (±100 %) on
  every build, and FE-C-only builds had no range at all. Every command path
  is now held to the machine range: a simulation grade (page 51, the BLE grade
  seam) clamps and answers PASS, and an explicit FTMS incline or speed outside
  the range is refused. The FE-C grade decoder also stops at +200.00 %
  instead of reading out-of-spec raw values as up to +455 %.

- **A Matter sensor is no longer dropped when its endpoint id is taken.**
  The bridge retried with the next id but had already discarded the device,
  so the retry failed. Inherited from NCS's `matter_bridge`.

- **MPSL builds no longer assert `69:108`.** MPSL took a RADIO interrupt left
  pending after our timeslot ended. Beside a Thread leader it had fired within
  1.5-6.3 minutes; a 2 h soak and the Matter, gate and BLE legs had none.
- **A RadiANT master's bursts and acknowledged messages complete on air:** it
  listens for the reply at +2190 µs, keeps its period across a burst, no longer
  skips the slot after an acknowledged message, and retries burst packets up
  to five times. A power change after open applies to transfers too.
- **As a slave, RadiANT answers a master's `0xAA` and `0x8A` at +2190 µs**
  (at +1560 a Garmin master saw every message fail), and a slave's
  `MESG_BROADCAST_DATA` now reaches the master instead of being dropped.
- **`SYSTEM_RESET` is answered in 2.6-5.4 ms, not ~52,** off libusb-win32's
  short-read race (5 of 1000 STARTUPs lost at a 50 ms read; now 0).
- **TI:** the UART FIFO is on, so the dongle no longer stops answering host
  commands under load; every channel listened on 2457 MHz whatever its RF,
  and now retunes; receiver IF 1.0 MHz (loss had depended on the
  transmitter's carrier offset, up to 87 %); transmits start 100 µs later
  (slave acknowledged data failed for whole sessions); merged windows keep
  separable sync words; transmit power rounds to the nearest entry.
- **A slave that acquires its sensor hears the next frame too** (~2 % of
  acquisitions lost frame 1). nRF: a late RADIO interrupt could pair one
  frame's CRC status with the next frame's bytes.
- **BLE heart-rate and treadmill builds lost every settings write** (MPSL
  timeslot pool one short) and fell back to device number 4242.
- **Host commands follow Rev 5.1:** `0x6E` replaces instead of OR-ing; `0x79`
  takes the filler byte and filters; `0x5B` keeps channel 0's setup; a
  receive-only slave never transmits; only a burst's first packet carries
  extended data.
- **Matter: an endpoint id is never reused for a different sensor** (persisted
  high-water mark; a failed reservation returns its provider slot; an
  unreadable mark refuses new endpoints). Stored lengths are bounds-checked.
- **Scheduler, backends, bridges:** a never-terminating operation is
  reclaimed, a late compare is refused rather than hanging, an ETIME retry uses
  fresh time, an MPSL staged operation survives `EXTEND_FAILED`; Matter label
  changes and owed MQTT offlines survive a flush or outage.
- **The Linux udev rule grants access** (`host/linux/70-radiant-ant.rules`;
  remove any `99-ant-usb.rules`), unbinds `usb_serial_simple` from
  `0x1008`/`0x1004` sticks too, and tells ModemManager to leave them alone.
  The bridge and Matter builds link again.
- **`ant_verify.py` fails a replay with no sensor streams** instead of
  passing it.

### Security

Except the last two bullets, these apply only to builds with the opt-in
`security.conf`; none of the five release images has it.

- **A secured channel stopped verifying within minutes when it carried
  anything else;** the sender's counter is now its slot index.
- **No plaintext or unjudged leaks:** acquiring and scan frames pass the
  receive hook; a secured master never acknowledges in plaintext; a `0xF1`
  enabling `X_CONF` withdraws the slot already built; `X_CONF` alone encrypts
  byte [7]; a failed key derivation stops `X_AUTH` transmits; `0x5B` keeps keys.
- **Replay and clock:** a signed epoch anchor; replay floors that survive
  configuration retries and cover Tier II; queued ciphertext dropped on an
  epoch or policy change; compat rekeys cannot roll back; over-air command
  tags bind a 16-bit sequence.
- **Pairing and provisioning:** nonces committed before the fingerprint;
  X25519 fits the 2 KB serial stack, with a constant-time swap; unassign ends an
  exchange; enrolment delivers the group root; provisioning is safe to retry.
- **Protocol:** opt-in `0xF8` window-verdict event; `0xF3` is write-only
  ([docs/radiant-security.md](docs/radiant-security.md)).
- **Key material is redacted from diagnostic traces** in any build with
  tracing on, and from the Zwift shim's level-2 log.
- **Release trust order:** a read-only `verify-tag` job checks that the tagged
  commit is on `master` and is the commit the run built before any repository
  script runs, and `publish` re-checks the tag on GitHub before attesting. A
  tag run uses the tagged commit's own workflow, so the `v*` tag ruleset and
  the `release` environment reviewer are the real control. The documented
  `gh attestation verify` now pins the signer workflow and source ref
  ([SECURITY.md](SECURITY.md)).

### Tooling and CI

- Releases come from one tag-only `publish` job that checks every image name
  and `.sha256` sidecar against the matrix; actions, nrfutil and the Matter
  gate's inputs are pinned by digest. Also: 0xF7 pages 8-13 (ADR 0023),
  `ant_scan_rate.py`, `bench_midframe_reopen.py`, `decode_pcap.py` slot loss, Zwift shim logging and a TI
  backend ztest harness.

### Known issues

- MPSL builds cannot run multi-packet bursts or burst retries.
- On MPSL a scan beside several tracked channels can be slow (one Zwift
  observation: 3 frames in 3.66 s with three pinned channels); not measured.
- The MQTT sink has never run against a real broker.
- No image has a watchdog.
- On Windows, a host tool that dies mid-frame can still have the next tool's
  first command swallowed when the stale frame had not reached its checksum
  byte (0 of 10 answered, as on v1.2.0); a resend, bus reset or replug clears
  it. A frame cut at its checksum byte is fixed (10 of 10, v1.2.0 0 of 10).

## [1.2.0] - 2026-11-06

Bridge product (`apps/dongle_thread`, MQTT and Matter sinks), the treadmill,
BLE heart-rate and trainer reference designs, the nRF5340 network core and the
TI CC2652P dongle, acknowledged data on MPSL builds, `0xF6` health counters and
opt-in RadiANT security; release images cut from the clean-room backend. Full
entry: [`CHANGELOG.md` at v1.2.0](https://github.com/winedarksea/RadiANT/blob/v1.2.0/CHANGELOG.md).
