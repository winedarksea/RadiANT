# Package G: Matter hardware bring-up

Checked by: nothing — treat as narrative.

This is `docs/g-hardware-bringup.md` as of commit a6f18c68, moved here
unchanged except for this paragraph and two relative links repointed to
resolve from this directory; the `Checked by:` line above is the original's. The section headings, and so their
anchors, are unchanged. The current state of the Matter arm, including what
these sittings verified and what is still open, is in
[the Matter bring-up reference](../../matter-bringup.md#11-what-has-run-on-hardware).

Items 1–6 record the original nRF54L15 DK session. The
[Feather commissioning run](#feather-matter-over-thread-commissioning) below
used an external controller and a live ANT+ strap.

nRF54L15 DK, NCS v3.4.0, Matter arm (`thread.conf;matter.conf`,
`-DANT_RADIO=core -DRADIANT_BACKEND=nrf -DSB_EXTRA_CONF_FILE=matter_sysbuild.conf`).
The coexistence fixes in `docs/evidence/p4-coexistence-bugs.md` are what made these
captures possible - before them the Matter arm could not stay up long enough to
run a 200+ second bench script.

**Scope.** Item 1 is "the server starts and creates endpoints, observed over the
log console" - **there is no Matter controller on this bench** (no Home
Assistant, no Apple Home, no `chip-tool`), so nothing here is verified
commissioning. Item 7 (nRF5340) and Package F are out of scope.

## Summary

| Item | What | Verdict |
|---|---|---|
| 1 | CHIP server + onboarding + dynamic endpoints | **PASS** (not commissioning - no controller exists) |
| 2 | MPSL sitting with `CONFIG_BT=y` | **PASS**, after fixing a real defect that was hiding the evidence |
| 3 | Occupancy end-to-end (HR) | **PARTIAL** - WORN and AT_REST proven; ZONE2+ not directly triggered |
| 4 | Trainer / `0x30` energy, coast dwell | **PARTIAL / NOT VERIFIABLE** - a real ambient device won every acquisition race |
| 5 | Common pages from a non-environmental channel | **PASS** |
| 6 | Coexistence gate, MED and SED | **PASS** (gate/frame health; not a formal `ant_ab.py` loss-percentage gate) |

## The room condition that shaped items 3, 4 and 6

**A real ANT+ trainer (device #52233) is on the air continuously**, broadcasting
as a bicycle-power meter (devtype `0x0B`) and fitness equipment (devtype `0x11`)
- `ab_gates.toml`'s own header already names this exact device number. It is not
something this bench controls or can turn off, and **it wins every acquisition
race against a simulated master on the same device type**. That is why items 3
and 4 are PARTIAL. On heart rate (`0x78`) it is not present and acquisition
worked, just slower than the ANT default 25 s search window under the added
self-channel contention: 130-210 s across three independent captures.

## Bench-only overrides used

All of these are `-D` flags on the `west build` command line for one-off
verification images. **None of them are in `matter.conf` or any other
committed `.conf` file** - a normal build of this arm carries none of them,
exactly the same posture `CONFIG_RADIANT_SWEEP_DEBUG` already has in
`build_p4.ps1` ("a property of THIS sitting, not of the images").

| Symbol | Why | Confirmed off by default |
|---|---|---|
| `CONFIG_ANT_DONGLE_PAIRING_WINDOW_AT_BOOT=y` | Binding an ANT+ sensor requires a physical press of `sw0` (`self_channels.c`'s opt-in rule, section 10.1 rule 1) and this session has no hands on the bench. This symbol is the project's own documented bench instrument for exactly this gap - see its Kconfig help ("A bench instrument, not a feature... off by default, selected by no shipping image, and it logs a warning naming this symbol"). | Confirmed: no `default y` in `apps/dongle_thread/Kconfig`, absent from `m_g_med`/`m_g_sed`'s `.config`, and every capture that has it on prints `BENCH BUILD: opening the pairing window at boot without a button press` in `LOG_WRN`, so a capture can never be mistaken for a normal build. |
| `CONFIG_ANT_DONGLE_PAIRING_WINDOW_S=600` | The 60 s default window is shorter than the acquisition delays this bench's ambient interference produced. 600 s is the Kconfig's own stated ceiling (`range 5 600`). | Same file, same posture - a value, not a new capability. |
| `CONFIG_ANT_DONGLE_SELF_CHANNELS=4` (one build only, `m_g_med_pair4`) | With the shipped value of 2, both self-channels got captured by the same real ambient device and no channel was left free to search heart rate at all for the rest of that boot. 4 channels leaves at least one dedicated to any one profile family even after the ambient device claims two of its own device types. | Not touched in `m_g_med`/`m_g_sed`/`m_g_med_loginf`, which kept the shipped value of 2 (confirmed in their `.config`). |
| `CONFIG_RADIANT_LOG_LEVEL_INF=y` | Fixes item 2's blocker - see below. Raises radiant's own log verbosity; it does not change behaviour. | Confirmed absent from `m_g_med`/`m_g_sed` (which read back `CONFIG_RADIANT_LOG_LEVEL=1`, i.e. errors only). |

One line is kept in the tree from this sitting:
`apps/dongle_thread/src/matter/ant/ant_bridge.cpp`'s `FlushHandler()` logs each
dirty CHIP attribute write immediately before `NotifyUpdateState()`, because
nothing on the path from a decoded ANT+ sample to a CHIP attribute write
printed anything at all before it. It fires only on a dirty attribute at the
1 Hz flush pace, on the order of one line every few seconds, not per message.

## Item 1 - CHIP server, onboarding, dynamic endpoints

**PASS**, read off the log console with zero external Matter tooling: the
server starts (`[SVR]Server Listening...`, `matter: ANT bridge ready (16
endpoints max, aggregator on endpoint 1)`); the onboarding payload
(`SetupQRCode`, manual pairing code) is logged unprompted on every boot by
`PrintOnboardingCodes()`, called unconditionally from
`Nrf::Matter::StartServer()` - nothing here has to call it and nothing here
could accidentally suppress it; and dynamic endpoints were observed in both
forms, restored from persistent storage under the same stable identity
(`ant_bridge.cpp`'s `StableKey()` hash of devnum/devtype/trans) and freshly
created when a new bound source posts its first sample. No controller ever
scanned that QR code or read that endpoint - server-side behaviour only.

## Item 2 - the MPSL sitting with `CONFIG_BT=y`

`.config` confirms `CONFIG_BT=y` on every Matter-arm build, read from the
generated file, never the log.

**A real defect blocked the measurement.** `.config` reads
`CONFIG_RADIANT_LOG_LEVEL=1` (errors only) on the Matter arm while
`CONFIG_CHIP_APP_LOG_LEVEL=4` (debug) is set at the same time. The source is
connectedhomeip's own Kconfig, not this repository's -
`modules/lib/matter/config/nrfconnect/chip-module/Kconfig.defaults` sets
`CHIP_APP_LOG_LEVEL default 4` and `LOG_DEFAULT_LEVEL default 1`. Every module
in `radiant/` registers at `CONFIG_RADIANT_LOG_LEVEL`, which defaults to
"follow the global default", so all of them go silent on this arm - not just
`LOG_INF` but `LOG_WRN` too (level 2, also below the level-1 threshold).
`CONFIG_RADIANT_SWEEP_DEBUG=y` faithfully compiles the gate dump in and
schedules it every second, forever, and CHIP's Kconfig silently pulls the rug
out from under its log LEVEL with no warning anywhere. **This has been true of
every Matter-arm capture in this project to date.**

Fixed for this sitting with `-DCONFIG_RADIANT_LOG_LEVEL_INF=y` on the build
command line; `-DCONFIG_RADIANT_LOG_LEVEL=3` fails the Kconfig configure step
outright, because `RADIANT_LOG_LEVEL` is choice-derived and not directly
assignable (the same pattern `radiant/tests/gate/prj.conf` uses as
`CONFIG_RADIANT_LOG_LEVEL_WRN=y`). Not applied to `matter.conf`, since whether
a shipping image carries radiant's diagnostics at WRN or INF is a product
trade-off; the minimum follow-up is `CONFIG_RADIANT_LOG_LEVEL_WRN=y` there so
radiant's warnings are never silently dropped.

**The measurement, once visible** (79 s, self-channels open and searching, no
sensor bound, CHIP/BLE/OpenThread all up): 80 `gate: acq=` lines, strictly
1 Hz, no gap > 2 s anywhere, ending at

```
gate: acq=1201 in_grant=345/345 placed=1202 granted=1201 blocked=0 cancel=0 eagain=344 near=0 long=0
      | den pend=0 anch=0 dist=0 degen=0 nosess=0 owed=0
      | sent grant=2 dead=0 blk=0 supp=1198 | end=1201 (norm=1056 rel=142 idle=0 late=0)
      | bad over=0 inval=0 unk=0 inl=0 | req=4888/+124849 lead=124166/24014 len=4888/4888
```

**Verdict: PASS.** `blocked=0`, `bad` all zero and the `den` block all zero
throughout - the fault-free shape `docs/evidence/p4-coexistence-bugs.md` records.
`CONFIG_BT=y` has not reopened the arbitration problem.

## Item 3 - occupancy end-to-end (heart rate)

No real HR strap: `tools/ant_sim.py`'s heart-rate profile via the ANT USB-m
stick, bound through the bench-only pairing window. The RF link was verified
before blaming acquisition - a PINNED (non-wildcard) receive channel via
`tools/ant_verify.py --port COM8` against the same simulated strap measured
**0.02% loss at -34 dBm over 30 s**, so whatever slows `self_channels`'
wildcard acquisition is not signal strength.

**WORN and AT_REST: PASS.** Device #501 bound as source 1 after ~130 s (three
of `m_g_med_pair4`'s four channels ended up tracking the real trainer's two
device types; the fourth rotated to heart rate). Both booleans reached
dedicated Matter endpoints (`devtype 0x0107 cluster 0x0406`) and their CHIP
attributes toggled in near-lockstep for the rest of the capture, driven by
#501's real accumulator data (constant 70 bpm, below the 82 bpm rest threshold,
so WORN and AT_REST correlate as expected). The toggling period of 2-15 s is
consistent with real intermittent reception on this contended bench:
`ACTIVITY_CLEAR_US` is 20 s, so every observed gap is inside the latch budget.

**ZONE2+: not directly triggered.** A 215 s script (170 s @ 70 bpm, 30 s @ 150
bpm, 15 s @ 70 bpm) bound at ~200-210 s in, leaving too little 150 bpm data
post-binding for `ZONE_DWELL_US` (3 s) to close. `eval_zone()`
(`radiant_rules.c`) is the SAME function that produced the AT_REST result -
ZONE2+ differs only in the threshold against the identical `z->hr_bpm`
(`>= 134` instead of `< 82`), with the identical 3 s dwell - so it is
code-path-identical to what was proven, but was not observed firing.
**PARTIAL** for a bench-timing reason, not a code reason.

## Item 4 - trainer / `0x30` energy, coast dwell

No real trainer: `tools/ant_sim.py`'s power profile. Two attempts (80 s, then
396 s with a long lead and repeated coast cycles) both failed to bind. Across
~400 s the self-channel log shows **six separate `bound device 52233` events**
on devtype `0x0B` or `0x11` (channels 4, 6 and 7 independently acquired the
real trainer as they rotated) and **zero** `bound device 502` events, despite
the simulator confirming 0 fallback and all 1598 messages paced by `EVENT_TX`.

**Verified by code inspection, not measurement:** `radiant_rules.c`'s
`eval_activity()` for the ACTIVE slot keys on `RADIANT_POWER_FIELD_ENERGY` (the
0x30 integral, `inst_w x dt`, `radiant_power_adapter.c`) advancing, not on
instantaneous power; `ACTIVITY_ASSERT_US` (2 s) and `ACTIVITY_CLEAR_US` (20 s)
are the same dwell constants and the same code path item 3 exercised. **Not
verified:** whether a real coast under 20 s leaves "bike in use" asserted and a
coast over 20 s clears it. The ambient trainer's own energy field did reach
Matter attributes repeatedly, so the pipeline demonstrably carries real
energy-derived booleans to CHIP - but with no ground truth for when that
trainer was being pedalled, that is not the controlled 20 s-boundary test.

**PARTIAL / NOT VERIFIABLE ON THIS BENCH:** an environmental limitation, not a
firmware defect, and not one a longer test would fix - the race was lost six to
zero, not narrowly. Do not read item 3's PASS as implying item 4 would pass
given more time; slow-but-possible and never-once are different problems.

## Item 5 - common pages from a non-environmental channel

Page 84 was injected into a heart-rate (`0x78`) master's transmit rotation by a
scratch script built on `tools/ant_sim.py`'s own exported machinery, following
`decode_common_84`'s wire layout from `tools/ant_pages.py`
(`[0] 0x54  [1] 0xFF  [2] subpage1  [3] subpage2  [4:6] field1 LE u16
[6:8] field2 LE u16`). Heart rate rather than the plan's bicycle-power example
because the real ambient trainer occupies `0x0B` and wins every race there; the
devtype is not load-bearing to the claim, since common pages 0x40-0x5D decode
regardless of devtype per Table 4-1.

**PASS.** Device #779 bound in 15 s (no ambient competition on `0x78`). Both
subfields decoded and reached dedicated Matter endpoints - field 33 ->
devtype `0x0302` cluster `0x0402` (Temperature), field 35 -> devtype `0x0307`
cluster `0x0405` (Humidity) - with live attribute writes tracking the injected
values (Temperature MeasuredValue 2170 -> 2235 -> 2290 -> 2350 in 0.01 degC;
Humidity 4280 -> 4400 -> 4540 -> 4680 -> 4840 -> 4960 -> 5080 in 0.01 %). The
injector steps its raw wire value by a small fixed amount every ~4 s and the
writes jump by roughly 3x that, which is what the deadbands (0.5 degC, 1 %RH -
`radiant_matter.c`'s own table) should do: suppress the small steps, publish
once the accumulated change crosses the threshold.

## Item 6 - coexistence gate, MED and SED

**Not a formal `tools/ant_ab.py` JSON-schema gate run.** `ab_gates.toml`'s own
header is explicit that no A/B/A sitting on this bench today is valid (the
room's repeat spread, 3+ pp, is roughly nine times the 0.35 pp gate the tool
enforces). This is a gate/frame health capture instead, on the Matter-arm build
(`CONFIG_BT=y`, `CONFIG_CHIP=y`), using the `power` profile per section 7.4.1's
own recipe note (not heart rate, whose event counter does not step per
message). **No live OpenThread peer** - every run is against the DUT's own
detached MED/SED role, the condition the placement-lead work calls the worst
case.

Loaded runs, `power` profile, device #601, ~220 s each, two flashes per role:

| | MED run 1 | MED run 2 | SED run 1 | SED run 2 |
|---|---|---|---|---|
| boots | 1 | 1 | 1 | 1 |
| fault indicators (ASSERT/FATAL/HARD FAULT/reset 0x100) | 0 | 0 | 0 | 0 |
| `blocked` (final) | 7 | 7 | 5 | 4 |
| `bad over/inval/unk` (final) | 0/0/0 | 0/0/0 | 0/0/0 | 0/0/0 |
| `sw: rx=` (frames in tracked windows) | 1045 | 1106 | 1126 | 1254 |
| `sw: n=` (tracked windows opened) | 1384 | 1418 | 1375 | 1434 |

Idle baselines: MED 79 s `blocked=0`, SED 90 s `blocked=6`, `bad` zero and 0
faults in both. `blocked` reached its value early and never grew again for the
rest of either 220 s MED run (checked mid-run) - a small, bounded,
non-pathological count, not the runaway-refusal shape of bugs 25 and 26.

**Verdict: PASS** on gate and frame health for both MED and SED. No loss
percentage is quoted, deliberately. The `blocked` counts across the four loaded
runs (7, 7, 5, 4) and the two idle runs (0, 6) are the closest thing to a
same-image-repeat variance figure this bench can honestly offer - small,
single-digit, and not trending with load or with MED-vs-SED.

## Feather Matter-over-Thread commissioning

**2026-11-30, RadiANT `3d9617ec`, NCS v3.4.0 (`99553055`).** An Adafruit Feather
nRF52840 Express ran `apps/dongle_thread` and received a live ANT+ heart-rate
strap (`0x78`, device #8265). Bluefin ran OpenThread Border Router (OTBR) with
an nRF5340 DK radio coprocessor over J-Link RTT. The test Thread network was
`RadiANT-Test` on channel 25. A macOS Python CHIP controller
(`home-assistant-chip-core` 2025.7.0) commissioned the Feather from the LAN.

### Results

| Check | Observed |
|---|---|
| Router discovery and SRP proxy | The Mac discovered Bluefin via `_meshcop._udp` and resolved a temporary service registered with the SRP server. The test service was removed afterward. |
| Thread attachment and routing | Bluefin listed the Feather as a child. With OpenThread SLAAC enabled, the child acquired an off-mesh-routable address. The Mac received 4/4 IPv6 echo replies from that address (28.5–57.3 ms). |
| Matter commissioning | The Mac discovered the commissionable service and completed on-network commissioning as node 42. Bluefin's SRP server registered the node's operational `_matter._tcp` service, which the Mac resolved over mDNS. |
| Live heart rate | Endpoint 3 (`Heart Rate 8265`) reported `Reachable=true`. Its initial `FlowMeasurement.MeasuredValue` was 750, which the opt-in raw-HR mapping encodes as 75 bpm. |
| Live derived state | `Worn` and `Active` each read as asserted. A fresh controller process established a CASE session and subscribed for 48 s. Endpoint 3 reported 81, 78, 75, 79, 83 and 86 bpm. The `At Rest` occupancy endpoint reported `0 → 1 → 0`. |

The passing path used a preloaded Thread dataset and on-network Matter
commissioning. BLE dataset delivery, post-commissioning reboot persistence,
and fabric removal remain open. The Zone 2 and Zone 3 endpoints were present,
with both reading `0` during the initial read.

### Bench image and diagnostic sequence

The scratch build targeted `adafruit_feather_nrf52840/nrf52840/uf2`. It reused
the Feather USB/UF2 board files from `apps/dongle`, with the `core` ANT radio,
the `nrf` backend, `thread.conf;matter.conf`, and `matter_sysbuild.conf`. A
build with the full profile set and logging plus the raw-HR option exceeded
the linker's Feather partition by 51,180 B of flash and 1,880 B of RAM. The
passing image disabled logging and extra ANT+ profile decoding. It linked at
766,368 B of flash and 257,240 B of RAM, leaving 4,904 B of linker RAM headroom.
It enabled `CONFIG_ANT_DONGLE_MATTER_HR_PASSENGER` and the 180 s bench ANT+
pairing window at boot.

1. A scratch image that switched to the test dataset after starting Matter
   repeatedly reset before Bluefin saw a child. The passing image selected
   `CONFIG_OPENTHREAD_MANUAL_START=y` and disabled
   `CONFIG_OPENTHREAD_OPERATIONAL_DATASET_AUTO_INIT`. It installed the active
   dataset after OpenThread initialization and before starting Matter, then
   enabled Thread. The scratch Matter application thread stack grew from 2 KiB
   to 4 KiB. The run did not isolate the cause of the earlier resets.
2. The Feather first joined with only a mesh-local address.
   `CONFIG_OPENTHREAD_SLAAC=y` let it acquire an off-mesh-routable address
   from Bluefin's advertised prefix. The Mac then sent a PASE request and
   received a standalone acknowledgment. The commissioner timed out waiting
   for the pairing response.
3. The image had `CONFIG_CHIP_ENABLE_PAIRING_AUTOSTART` disabled. Enabling it
   opened the uncommissioned node's Matter window at boot. The next attempt
   discovered the node and completed PASE, attestation, fabric setup and CASE.
   The Matter window is separate from the ANT+ sensor pairing window.

### ANT+ reception

`tools/ant_verify.py` received the live strap in both the prior ANT-only image
and the lean Matter image, before the successful Thread attachment. The 1.5%
loss limit failed in all four runs.

| Image | Capture | Received / expected | Loss |
|---|---:|---:|---:|
| ANT-only | 45.1 s | 181 / 184 | 1.63% |
| ANT-only | 75.1 s | 299 / 306 | 2.28% |
| Lean Matter | 44.6 s | 155 / 182 | 14.83% |
| Lean Matter | 59.6 s | 215 / 243 | 11.52% |

The lean Matter runs also missed the jitter limit. Sensor position and RF
conditions were uncontrolled, and the application changed its self-channel
behavior as well as adding the second stack. Isolating the cause and measuring
loss while attached and serving Matter require a controlled comparison. See the
[open Matter bench work](../../../TODO.md#owner-steps).

**Controlled comparison, 2026-12-05 (nRF54L15 DK, short run).** The same rig and
fixed transmitter (a Feather power master) ran ANT-only, Matter attached with a
subscription, Matter attached and idle, then ANT-only again: two 150 s windows
per leg, Garmin USB-m reference.

| Leg | L15 missed / sent | L15 - Garmin | Scheduler denials |
|---|---:|---:|---:|
| ANT-only (gate1) | 8 / 1198 | +0.25 pp | 2 |
| Matter, subscription | 14 / 1198 | +0.84 pp | 20 |
| Matter, idle | 7 / 1197 | +0.50 pp | 0 |
| ANT-only (gate2) | 9 / 1200 | +0.58 pp | 1 |

Attached and idle, Matter cost nothing measurable. A live subscription cost
about 0.45 pp through denied radio slots. Jitter and RSSI did not change. The
second stack alone does not reproduce the 11-15 % of the Feather strap runs
above, though those ran on another board with RF uncontrolled. Details: `archive/benchmarks/2026-12-05-matter-coex/README.md`.

## nRF54L15 DK first-time Matter onboarding

The November 30 and December 1, 2026 bench runs used RadiANT `3d9617ec` plus
the Matter configuration changes, NCS v3.4.0 at
`99553055607b2e9885fbc80ccd11fa9da81c2df0`, and CHIP at
`1206d45da3271670e676f2371670a30154d4429e`. The nRF54L15 DK Matter image
linked with 848,872 B of flash and 260,052 B of RAM. The generated Matter
configuration passed the CI assertions. A Thread-only configure retained
automatic startup and dataset initialization.
[Bench record](../../../archive/benchmarks/2026-11-30-l15-matter-onboarding/README.md)

| Acceptance step | Result |
|---|---|
| Clean boot and ANT transport | Fresh settings after J-Link erase and flash. The ANT VCOM answered reset, capabilities, version, and serial commands before any Thread attachment. |
| BLE discovery | The DK opened its commissioning window and the Mac saw the Matter service UUID `FFF6`. After the failed commissioning attempt, a reset without an erase reopened the window with the same setup payload. |
| BLE setup | **macOS:** The Mac Python CHIP controller did not complete PASE. A direct CoreBluetooth probe discovered the service and characteristics, then received `CBErrorDomain 8` on the Matter characteristic write. On the second flash, Apple's native Matter framework connected over BLE and timed out before PASE completed; the DK logged GAP reason `0x13` (remote user terminated) about 0.8 s after connecting. The Mac had no "Bluetooth Central Matter Client Developer Mode" profile installed, which macOS requires for writes to `FFF6`. **Linux, December 1, PASS:** Bluefin's Python CHIP controller (`home-assistant-chip-core` 2025.7.0, BlueZ) used an nRF52840 Dongle running NCS v3.4.0 Zephyr `hci_usb` as its adapter. After a reset without an erase, it established PASE over BLE in 7.8 s, with BTP version 4 and 244-byte fragments. Over that session it read VID `0xFFF1`, PID `0x8000` and NetworkCommissioning FeatureMap `2` (Thread). The first two BlueZ connection attempts ended with `le-connection-abort-by-local`, and the third connected. The probe armed no fail-safe and the DK stayed uncommissioned. |
| Thread dataset delivery and routing | **PASS (Linux).** The nRF5340 RCP's network core no longer held its `ipc_radio` image, so it was reprogrammed (code flash only; UICR APPROTECT read `0x50FA50FA` before and after) and the OTBR was started. The controller then commissioned the DK over BLE in 12–15 s: PASE, attestation against the test PAA, NOC, the Thread dataset, `ThreadNetworkEnable`, operational discovery over SRP, and `CommissioningComplete` with no errors. The DK went from DETACHED to CHILD 1.7 s after the dataset arrived and registered its off-mesh-routable address with the SRP server. The controller read the root node and the aggregator (endpoint 1) over CASE. The Mac received 4/4 IPv6 echo replies from the DK's routable address (24–35 ms) through Bluefin's advertised route. |
| Reset on an existing fabric | **PASS.** The DK was reset without an erase, which is not a power removal. It was a Thread CHILD again 0.3 s after start, did not advertise over BLE, and served a CASE read about 25 s after the reset. |
| Live sensor endpoint read | Pending. It needs an ANT+ strap and a `sw0` press at the bench. Both runs ended with the aggregator's parts list empty. |
| Last fabric removal and recommissioning | **PASS.** `RemoveFabric` on the current fabric returned `kOk`. The DK deleted the fabric, rebooted, logged `Matter bridge settings cleared by factory reset`, left Thread and reopened BLE commissioning with the same setup payload. It used a new BLE address. A fresh controller store commissioned it again in 12.3 s, and it joined with a new Thread extended address. |

The Matter HEX from the bench build has SHA-256
`eeac0db35f4feefa4749167a31c6ae674c0aa719161046ef4856d6f088a4f10d`.
The log excerpts are in the bench record linked above.
