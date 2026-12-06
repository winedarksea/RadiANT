# Changelog

Notable changes only, newest first. Format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/); versions follow
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).

**This file has a length budget, like `README.md` does.** If it grows past
roughly 200 lines, drop the oldest entries rather than letting it become a
second copy of `git log` — a changelog nobody finishes reading is one nobody
reads.

## [Unreleased]

## [1.3.0]

<!-- LEAD: written separately -->

### Added

- **Two more release images, six in all:** `radiant_dongle_feather_quiet.uf2`
  (the Feather with no LED activity) and `radiant_dongle_promicro_security.uf2`
  (the crystal Pro Micro with `security.conf`, so a host can configure
  RadiANT's `X_AUTH`/`X_CONF` channels over `0xF1`-`0xF4`; no X25519 pairing
  or compat attestation).
- **Pro Micro images reboot into their UF2 bootloader over USB**
  (`tools/ant_probe.py --reboot-to-bootloader`), so later reflashes need no
  shorting. Any host software that can open the device can send the request.
- **The dongle reports a serial number:** `0x61` and `0xC6` are answered as a
  Garmin stick answers them (nRF: the USB serial; TI: the factory MAC). Zwift
  asks for both, and its reset-to-first-key time drops from 42-94 s to 11-15 s.
- **Inbound multi-packet bursts:** a burst sent to RadiANT completes instead of
  stopping at packet 0 (Garmin to RadiANT: 96-98 of 100 bursts of 8). Raises
  `EVENT_TRANSFER_RX_FAILED` and `EVENT_TRANSFER_TX_START`. Not on MPSL builds.
- **Proximity search (`0x71`)** is enforced at acquisition, bins 1-10 as the
  ANT documents give them; it used to be refused. On the bridge, every pairing
  window opens with proximity search, and holding `sw0` for 3 s evicts the
  newest pairing.
- **Diagnostic pages 8-13 on `0xF7`** (timing, pass breakdown, receive
  integrity, scheduler contention, stale events, slave acknowledged data).
- **RadiANT is usable from other firmware:** the repository root is a Zephyr
  module with the `radiant_ant_*` API (`<radiant/radiant_ant.h>`), on stock
  Zephyr ([radiant/README.md](radiant/README.md)). **Renamed since v1.2.0:**
  `antr_` is `radiant_ant_`, `ANTW_` is `RADIANT_WIRE_`, `profile_`/`node_`
  are `radiant_profile_`/`radiant_node_`, `MATTER_*` is `RADIANT_MATTER_*`,
  and every header is `<radiant/...>`.
- **Low power for battery nodes:** `CONFIG_RADIANT_NRF_LOW_POWER` releases the
  HFXO and radio timer between slots (needs an LF crystal; no longer
  experimental, still default n); `CONFIG_RADIANT_CC26XX_XOSC_HF_RELEASE` is
  the TI equivalent, refused in dongle images. Estimated nRF54L15 idle drops
  from ~811 to ~36-41 µA (software estimate, not metered).
- **Battery builds for the power meter and the heart-rate node**
  (`lowpower.conf` with `boards/sense_wake_<board>.overlay`): no log, console
  or UART; the meter closes its channel after 120 s without motion and wakes
  on `sw0`; the HR node stands by 15 s after skin contact is lost. Add
  `console_on.conf` for a bench image that logs
  ([docs/battery-builds.md](docs/battery-builds.md)).
- **Device provenance (verified race power), development grade.** A device
  with a manufacturer-certified P-256 key signs what it measured, and a race
  server verifies it through the rider's untrusted relay. On by default in
  `apps/trainer`, `apps/power_meter` and `apps/smart_trainer`; opt-in on
  `apps/treadmill` (FE-C only); experimental on a weight scale and over BLE.
  An unprovisioned unit transmits as if it were off; the demo root's key is
  public; dongle images keep it off. See
  [docs/radiant-security.md](docs/radiant-security.md) section 12.
- **ANT+ Bike Radar (device type 0x28):** codecs, a radar master and a bridge
  adapter (nearest target's range, closing speed, side, threat, count;
  `CONFIG_ANT_DONGLE_RADAR`). Checked on air against Varia RTL510, RTL515 and
  RearVue 820 radars; a Garmin Edge pairs with the simulated radar. Telemetry
  only, not a certified radar display.
- **Matter bridge:** an "ANT+ Discovery" switch on endpoint 2 opens the 60 s
  pairing window from Apple Home or Home Assistant
  (`CONFIG_ANT_DONGLE_MATTER_DISCOVERY_SWITCH`, default y); each rules output
  can be compiled out (`CONFIG_RADIANT_BRIDGE_RULES_OUT_*`); a raw-bpm Flow
  sensor is available behind `CONFIG_ANT_DONGLE_MATTER_HR_PASSENGER`
  (default n).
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
- **`0xF6` is 34 bytes** (adds `uart_rx_overruns`); an unmeasurable field reads
  `0xFFFF`.
- **A held acknowledged command fails right after `RX_FAIL_GO_TO_SEARCH`,** as
  on a Garmin; one sent while searching goes out on the reacquiring frame.
- **Capabilities claim less** (search sharing, selective data update,
  encrypted channel, advanced-burst hopping); the commands still work.
- **Transmit power:** level 3 is a true 0 dBm; the boost is +8 dBm on nRF54L15
  and +5 on CC26xx. UART builds send STARTUP with the reset cause at boot.
- **Nodes generate their identity key on first boot** (ADR 0020): each unit
  gets its own device number instead of 4242/4243; receivers re-pair once.
- **The heart-rate node transmits ANT+ and BLE together by default;**
  suppression is opt-in with `ble_suppress.conf`.
- **Treadmill range options are transport-neutral:**
  `CONFIG_TREADMILL_BLE_MAX_SPEED_CENTI_KPH` and the two `_BLE_..._INCLINE_DECI`
  options are now `CONFIG_TREADMILL_MAX_SPEED_CENTI_KPH`,
  `CONFIG_TREADMILL_MIN_INCLINE_DECI` and `CONFIG_TREADMILL_MAX_INCLINE_DECI`.
- **The nRF backend needs no board overlay:** without a `radiant,radio-timer`
  chosen node it takes TIMER4 (nRF52), TIMER20 (nRF54L) or TIMER2 (nRF5340
  network core) and stops the build if the board already uses it.
- **A sleeping sensor stays reachable on the Matter bridge:** `Reachable`
  changes only on bind and unbind, so a strap on the hook shows idle, not "No
  Response"; at the stale edge occupancy clears and measured values go null.
- **Matter bridge storage:** the pre-2.7.0 and version-1 storage converters
  are gone (no release ever wrote those layouts); an unreadable or
  unsupported store is refused instead of being overwritten.
- **nRF5340 DK:** the app-core companion that the network-core endpoint needs
  now lives at `apps/dongle/nrf5340_appcore`.
- **Docs:** one architecture guide, one decisions document in place of the
  ADR folder, and measurements under `docs/evidence/`.

### Fixed

- **A host tool that dies mid-frame no longer swallows the next tool's first
  command:** a partial frame is dropped after 20 ms of host silence followed
  by a SYNC, on every transport (`CONFIG_ANT_DONGLE_HOST_FRAME_GAP_MS`). A host
  that splits one frame across writes must keep the pieces under 20 ms apart.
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
  longer stays tracked, and the frame after acquisition is no longer lost
  (~2 %). MPSL builds no longer assert `69:108`.
- **`SYSTEM_RESET` is answered in 2.6-5.4 ms,** not ~52 ms (5 of 1000
  STARTUPs were lost to a 50 ms read; now 0).
- **TI:** the dongle keeps answering host commands under load; channels retune
  away from 2457 MHz; carrier-offset loss (up to 87 %) is gone; slave
  acknowledged data works; transmit power rounds to the nearest entry.
- **BLE heart-rate and treadmill builds keep their settings** (they fell back
  to device number 4242).
- **Host commands follow Rev 5.1:** `0x6E` replaces, `0x79` takes the filler
  byte, `0x5B` keeps channel 0's setup, a receive-only slave never transmits,
  only a burst's first packet carries extended data.
- **FE-C trainers and the treadmill:** a requested page and a command status
  no longer starve each other in slot 3.
- **Treadmill:** every command path is held to the machine's range (FE-C page
  51 used to reach ±100 %); FTMS Stop and Reset report a deck that refused.
- **Matter bridge:** an endpoint id is never reused for a different sensor; a
  sensor whose id is taken is retried, not dropped; a failed endpoint restore
  is retried at the next boot instead of being overwritten; label changes
  survive a flush; reachability no longer flips at random.
- **MQTT:** a broker that accepts and then drops the bridge is retried with
  backoff, not every 5 s; owed offlines survive an outage.
- **Linux:** `host/linux/70-radiant-ant.rules` grants access (remove any
  `99-ant-usb.rules`), unbinds `usb_serial_simple` and keeps ModemManager off.

### Security

The firmware items apply to builds with `security.conf`; of the release
images only `radiant_dongle_promicro_security.uf2` has it.

- **A secured channel keeps verifying when it carries other traffic;** the
  sender's counter is its slot index.
- **No plaintext or unjudged leaks:** acquiring and scan frames pass the
  receive hook; a secured master never acknowledges in plaintext; `X_CONF`
  alone encrypts byte [7]; a failed key derivation stops `X_AUTH` transmits.
- **Replay and clock:** a signed epoch anchor; replay floors survive
  configuration retries and cover Tier II; compat rekeys cannot roll back;
  over-air command tags bind a 16-bit sequence.
- **Pairing and provisioning:** nonces are committed before the fingerprint,
  X25519 runs in constant time on the serial stack, and provisioning is safe
  to retry. `0xF8` (opt-in) reports window verdicts; `0xF3` is write-only.
- **Key material is redacted** from diagnostic traces, the Zwift shim's log
  and the capture decoder's text output (`--raw` is the explicit exception).
  The verification tool binds a wildcard channel to its sender and needs
  fresh attestation evidence before it passes a run.
- **Matter: one stray or spoofed page-84 frame no longer creates endpoints;**
  a measured field gets its endpoint on its second sighting within 600 s.
- **Releases:** every image and `.sha256` sidecar is checked against the
  matrix and carries a GitHub build-provenance attestation; verify it as
  [SECURITY.md](SECURITY.md) says.

### Known issues

- MPSL builds cannot run multi-packet bursts or burst retries.
- On MPSL a scan beside several tracked channels can be slow (one Zwift
  observation: 3 frames in 3.66 s with three pinned channels).
- The battery builds' bench gates are open, and the heart-rate node's
  ANT+ and BLE together has not been run on air.
- The MQTT sink has never run against a real broker.
- No image has a watchdog.

## [1.2.0] - 2026-11-06

Bridge product (`apps/dongle_thread`, MQTT and Matter sinks), the treadmill,
BLE heart-rate and trainer reference designs, the nRF5340 network core and the
TI CC2652P dongle, acknowledged data on MPSL builds, `0xF6` health counters and
opt-in RadiANT security; release images cut from the clean-room backend. Full
entry: [`CHANGELOG.md` at v1.2.0](https://github.com/winedarksea/RadiANT/blob/v1.2.0/CHANGELOG.md).
