# TODO

Open work only. Finished items are removed once they land; what changed is in
[CHANGELOG.md](CHANGELOG.md), and how is in git history and the evidence
READMEs under `archive/`. Each item says where it came from, so the original
finding can be found with `git log -S` on an older TODO.md.

Bench rules: one agent on the bench at a time; Python is
`C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe`; run
`. .\scripts\env.ps1 -NcsVersion v3.4.3` before git or west; flash DKs only
with `scripts/flash_sim_jlink.ps1` (never a hand-written J-Link
CommanderScript); never kill ant_sim; Feather flashes are rationed, reflash the
nRF52840 Dongle over DFU.

# Owner steps

Checks and decisions left over from work that has otherwise landed.

- [ ] **Matter in Apple Home and Home Assistant** (2026-12-02). Multi-admin
  the bridge into both: open a commissioning window from the Bluefin
  controller. Confirm that a sleeping sensor shows idle, not "No Response",
  and that "ANT+ Discovery" appears as a switch or outlet and pairs a sensor.

- [ ] **First CI run of the XIAO Matter job** (2026-12-12; amended
  2026-12-13). No secret is needed now: the image is signed with MCUboot's
  default ed25519 key ([ADR 0027](docs/decisions.md#adr-0027)). Before the
  next tag, run one `workflow_dispatch` of `release.yml` and check that
  `ship-xiao-matter` passes. It is the first Linux run of the factory-data and
  signing tools, and their lock (`.github/matter-release-requirements.txt`) is
  untested on a runner.

- [ ] **XIAO: a Matter image with no log backend does not come up**
  (2026-12-12; [record](archive/benchmarks/2026-12-12-xiao-matter/README.md#6-coexistence-coex)).
  `bench_xiao_wire.conf` on the Matter release row (UART console off, no log
  backend left) gave an image that answered neither the wire nor CASE. PC
  samples showed early boot code and MCUboot, which looks like a reboot loop.
  Adding an RTT backend made it boot normally. Bench-only today, because
  release images keep the console, but unexplained. Capture the fault, for
  example with `CONFIG_RESET_ON_FATAL_ERROR=n` and a halt, or by reading the
  retained fault over pyOCD. The `.config` files of the two images
  (`build/cx_matter_xiao` and `build/cx_matter_xiao_rtt`) differ only in the RTT
  log backend and the SEGGER RTT symbols, including RTT's own RAM section
  `.rtt_buff_data`. So the cause is either `CONFIG_LOG=y` with no backend
  (deferred mode) or the RAM layout shifting by that section. A
  `CONFIG_LOG=n` build of the same row tells the two apart. It needs the board.

- [ ] **XIAO plan phase 2b: up to 6 self channels build; not on air yet**
  (2026-12-12, owner: defaults stay at 3 or below, allow at least 6).
  `CONFIG_ANT_DONGLE_SELF_CHANNELS` now allows 0–6 (6 + the RD link leaves the
  host channel 0 only; 8 would need `ANT_BRIDGE_SELF_CHANNEL_TOP` moved onto
  radiant's 32 channels, which changes every bridge's CAPABILITIES reply, not
  taken). The sample bus ring is `CONFIG_RADIANT_BRIDGE_RING_CAP` (default 32),
  and the app Kconfig raises it 8 per channel above 3, so the shipped images
  pay nothing. The Matter bridge's reserved-index mask was 32 bits
  (`bridge_manager.h`, a third limit, hit at 48 devices); now 64.
  `apps/dongle_thread/matter_lm20.conf` (6 channels, 48 endpoints) builds:
  RAM 270 164 B / 511 KB (51.63 %), +13 136 B over the release row; FLASH
  910 832 B (46.72 %). Still in no row. Open: a bench sitting with more than
  3 self channels (STALE burst, no ring drops) before any row ships it.

- [ ] **Release workflow.** One `workflow_dispatch` run of `release.yml` before
  the next tag. It is the first real Linux run of the pinned nrfutil bootstrap,
  of the hash-locked Matter gate install (sec review 2026-11-20 item 8,
  2026-11-21), of the shipping manifest (`release/shipping.toml`) and of the
  security size report. Only a tag exercises the `publish` job and
  `scripts/check_release_artifacts.py`. Known residual: a compromised build row
  can still upload an image with a matching sum.
- [ ] **Release settings in the GitHub UI** (2026-11-24). `publish` runs in a
  `release` environment, which the first tag run creates *unprotected*. Confirm
  that it has a required reviewer and a `v*`-tags-only deployment rule, that
  immutable releases are on, and that a tag ruleset for `v*` restricts creation,
  updates and deletion. The in-workflow checks (`verify-tag`, the tag re-check
  in `publish`) run from the tagged commit, so the ruleset and the reviewer are
  the real control. Then download one published image and run
  `gh attestation verify <image> -R winedarksea/RadiANT --signer-workflow winedarksea/RadiANT/.github/workflows/release.yml --source-ref refs/tags/<its tag>`:
  it must pass. **Negative check:** the same command on the same image with an
  older tag in `--source-ref` must reject it. If it passes, `--source-ref` is
  not enforced or wants another ref form (the gh manual gives none), and
  `SECURITY.md`'s documented check must be fixed.
- [ ] **Release notes.** `publish` takes the release body from the tagged
  version's section of `CHANGELOG.md`, cut by `scripts/changelog_section.py`.
  Before the next tag, read the dispatch run's `release-notes` step summary, and
  put the release date on that heading in the tagging commit.
- [ ] **Matter onboarding: what is left.** The
  [nRF54L15 DK run](docs/evidence/matter/hardware-bringup.md#nrf54l15-dk-first-time-matter-onboarding)
  passed commissioning, CASE after a reset and recommissioning; the factory
  reset passed there on 2026-12-05 (`archive/benchmarks/2026-12-05-matter-ep-freeze/`),
  and the XIAO passed a button reset and unplug/replug persistence
  ([record](archive/benchmarks/2026-12-12-xiao-matter/README.md)). Open:
  1. Read a live sensor endpoint: wear the strap, press `sw0`, and read
     `Reachable` and occupancy over CASE.
  2. Repeat the L15 reattach check with a real power removal, not a reset.
  3. Optional, for a macOS commissioner: install Apple's "Bluetooth Central
     Matter Client Developer Mode" profile. macOS rejects `FFF6` writes
     without it, which caused the Mac failures.
- [ ] **Matter/ANT+ coexistence with an attached Thread peer.** Repeat a
  same-rig ANT-only / Matter / ANT-only comparison with a fixed transmitter
  and RF setup. In the Matter leg measure idle Thread, commissioning and
  steady subscriptions. Compare ANT+ loss, jitter and MPSL gate counters.
  The [live-strap runs](docs/evidence/matter/hardware-bringup.md#ant-reception) motivate the
  test and leave the cause open.
  *2026-12-05, short A/B/A on the L15 (2 x 150 s per leg):* attached-idle Matter
  is the same as ANT-only (0 scheduler denials); a live subscription costs about
  +0.45 pp loss through about 20 denied slots per leg; jitter unchanged
  (`archive/benchmarks/2026-12-05-matter-coex/`; summarised in
  `docs/radiant-bridge.md` §7.4). Still open: commissioning, and a
  subscription carrying changing measurements.
- [ ] **Re-take the Thread coexistence gate arms on current images** (bench).
  The `docs/radiant-bridge.md` §7.4 MED/SED pass predates the pinned self
  channels and the present `bridge.conf`, and used `ant_sim.py` driving a
  dongle, which `baseline.schema.json` refuses. Re-take MED, SED and the
  control with `apps/sim` firmware as master once the A-leg repeat spread is
  inside `repeat_a_max_delta_pp` (0.35 pp); add an MQTT-bridge-image arm
  (`bridge.conf`, TCP). Record: `docs/evidence/bridge/coexistence.md` §7.4.3.
- [ ] **Feather Matter firmware budget.** If UF2 Feather support is intended,
  add a board build with a recovery path and usable startup diagnostics.
  Measure stack and heap peaks during cold commissioning and sustained
  subscriptions before setting flash and RAM budgets. The working
  [bench image](docs/evidence/matter/hardware-bringup.md#bench-image-and-diagnostic-sequence)
  used reduced logging and profile coverage to fit.
- [ ] **Matter endpoint ids, on an L15 Matter image** (sec reviews 2026-11-20,
  2026-11-21):
  1. Bind 3 sensors, unbind the newest, reboot, bind one: it must get a new id.
     Also one upgrade boot from a store without `br/brd_ep_hw`.
     *2026-12-05: core property PASS with 2 bindings* (EP 5-7 evicted,
     reboot, next bind got 8-10;
     `archive/benchmarks/2026-12-05-matter-ep-freeze/`). Still open: 3
     bindings (needs 3 self channels or no ambient trainer) and the upgrade
     boot without the key.
  2. Provider slots: on a debug image whose `StoreEndpointHighWater()` fails for
     the first ~30 s, leave one sensor pending through more than
     `CONFIG_BRIDGE_MAX_BRIDGED_DEVICES_NUMBER` failed retries, then let writes
     succeed. That sensor binds, and as many more as the quota allows.
  3. Storage-fault boot: write a 1-byte value to `br/brd_ep_hw`, reboot. Expect
     "Endpoint high-water mark unreadable", stored endpoints restored, and no
     endpoint for a new sensor. Restore a valid 2-byte value: the next bind
     retry (within 1 s) gets an id at or above it. *2026-12-04:*
     `bench_ep_hw.conf` (`CONFIG_ANT_DONGLE_MATTER_BENCH_EP_HW_POKE`) does the
     writes at boot: 0 writes the 1-byte value, N writes N as a valid mark.
     The valid-value half is therefore a reflash and reboot, not a live
     restore within 1 s. *2026-12-05: PASS* (same archive): unreadable mark
     restored EP 3, 4, 8-10 and deferred new HR #8265; mark 40 put it on EP
     40-44. Follow-up nit: deferral logs `AddBridgedDevices failed` at ERR
     once a second per field.
  4. FE-C label persistence (merge 3d10312): the `ant_bridge.cpp` wiring
     (creation/adoption seeding, flush decision) is untestable on native_sim.
  5. Endpoints keyed by field type (wip/s24-matter-ident): a bound
     environment sensor gets one temperature endpoint and no WORN.
- [ ] **Matter store check on the L15** (2026-12-06; the boot no longer
  converts a store, it restores version 2, initialises an empty `br/` and
  refuses anything else). Flash a v1.3 Matter image over the existing bridge
  store: the log shows a restore, with no "store left untouched" error and no
  initialisation. Then boot a `bench_ep_hw.conf` image on an empty store: a
  "BENCH: br/brd_ep_hw overwritten" line and no refusal.
- [ ] **Zwift shim key redaction end to end.** Run `ant_zwift_visible.py --dll`
  on the bench against the redacting shim (sec review 2026-11-20). The
  2026-11-24 Zwift rides do not cover it: their log ran at level 1, which
  logs message ids only (none of the 33 MB holds key bytes). The masking
  is level 2.
- [ ] **Treadmill machine range on a real deck** (sec review 2026-11-22,
  merge 88507c6). FE-C page 51 grade clamps to `TREADMILL_MIN/MAX_INCLINE_DECI`
  and page 71 answers PASS; an out-of-range FTMS set incline/speed is refused.
- [ ] **Bridge long press: what has not run** (2026-11-24). Eviction and walking
  back passed on the L15 (`archive/benchmarks/2026-12-05-matter-ep-freeze/`).
  Still unrun: a fifth press in one window being refused, and proximity search
  failing closed with no RSSI (the TI always reports it).
- [ ] **FTMS records on air.** The cross trainer, climber and rower records are
  library code covered by host tests only; no app sends them, and no phone or
  head unit has read them.
- [ ] **OpenOCD path of `scripts/flash_ti.ps1` on a board.** It has only run
  against stubs (`tools/test_flash_windows.py`): OpenOCD cannot scan the
  LaunchXL's chain.
- [ ] **XIAO Matter update: power cut, and the 20 s hold.** Skipped by owner
  decision ([record](archive/benchmarks/2026-12-12-xiao-matter/README.md#5-ota-130--131-pass-interrupted-ota-skipped-owner-12-13)):
  a power cut during the download and during the swap, and the 20 s
  factory-reset hold on the board itself.
- [ ] **udev rule on a device.** `host/linux/70-radiant-ant.rules` (67b9569d)
  passes `udevadm verify` but was never tried with a dongle plugged in.
- [ ] **Nordic report on MPSL assert 69:108.** A draft is in
  `archive/benchmarks/2026-11-15-assert-69108/nordic-report-draft.md`; posting
  it is your call. DevZone thread 128550 reports the same `69, 108` from
  Nordic's ESB timeslot code.
- [ ] **Hardware test round on a Mac.** Most host testing runs on Windows here
  and Linux (Bluefin); repeat the device tests from macOS.

**Bench checks left from 2026-12-26:**

- [ ] The bike light's device number made from the chip's ID has not run on a
  chip (`apps/bike_light` and the CH572 light).
- [ ] The host tools now leave out SET_CONFIGURATION when the configuration is
  already active; tested with fakes only. Check on Linux with a USB_NEXT dongle
  that the first request is answered.

# Matter bridge

- [ ] **Bench checks for the reachability change and the Discovery switch**
  (2026-12-02). The switch is verified on the nRF54L15 DK from the Bluefin
  controller (`l15_commission.py switch-test`): On opens the 60 s window, the
  switch reports false at expiry, and Off closes the window early. Still to
  run by hand: a `sw0` press reports OnOff true, then false; pair the HR strap
  through the switch (Worn appears, Reachable true, Occupancy 1); take it off
  (Reachable stays true, Occupancy 0 about 2 s after STALE); reboot with it off
  (restored endpoints Reachable true, Occupancy 0, measured values null); a
  long-press unbind removes the endpoints. `l15_commission.py subscribe`
  covers all of these attributes.
- [ ] **Kept-record corner cases after a failed Matter list write** (review
  2026-12-09, after 5e72f664). Both need the list write to keep failing for
  the rest of the boot. (1) A new device that reuses the slot restores at the
  old record's list position, so `PickOldest` may collect it first. (2) A
  purge retirement then a same-boot rebind lists two records with one
  UniqueID; `RetireDuplicates` keeps the older, so the controller's endpoint
  id changes at the next boot. Also: a kept record that a later write unlists
  stays in flash until its slot is reused. Not seen on hardware.

# Equipment Component Service

The EC plan's open items after Phase 6 (2026-12-19). The bench steps are in
[the runbook](docs/evidence/bench/2026-12-19-ecomp-runbook.md).

- [ ] **Two levers pressed together, on the bench.** The retry of actuator 14.4.1 stays
  proposed until `tools/two_lever_bench.py` has run: 12 blocks, about an hour. The **old**
  levers are built from `a2a42991`, the new ones and the gear changer from the branch under
  test, all with `shift_lever_four_button.conf`. A second run with
  `CONFIG_REMOTE_QUIET_LEVER=y` shows whether levers should ignore answers to other levers.
- [ ] **Finish the bench sitting, blocks B0-B9.** The service has run on air since
  2026-12-20, but only B0 and B8 have records, and neither block is complete:
  - **B0, partly:** the idle 120 Hz MPSL master passed its 90 % limit (93.9 % of
    direct, [record](docs/evidence/bench/2026-12-20-mpsl-120hz-master.md)). Open: the
    burst arms, and the master with a Bluetooth link up. That one missed the limit with
    a PC at latency 0 (80.3 %, [record](docs/evidence/bench/2026-12-20-mpsl-120hz-connected.md));
    latency 3, ruled since, is to be confirmed on air with a PC and a phone
    (*Multi-packet bursts on MPSL builds*, below).
  - **B8, steps 1-3 done** on RadiANT beside Bluetooth: grouping, a real lever with
    forwarded front shifts, and presses from standby
    ([12-23](docs/evidence/bench/2026-12-23-ecomp-forwarding.md),
    [second part](docs/evidence/bench/2026-12-23-ecomp-regroup.md),
    [third](docs/evidence/bench/2026-12-23-ecomp-reset.md),
    [12-24](docs/evidence/bench/2026-12-24-ecomp-buttons.md)). Open: step 2's time from
    press to acknowledgement at the rear, step 4's 200 presses with the Bluetooth lever
    (it pairs and shifts, 10 of 10), and step 5, two bikes with the timing offset
    (decided 2026-12-25 to adopt; since 2026-12-26 `apps/equipment` and
    `apps/remote` turn it on for the standby grid, bench pending).
  - **A press out of standby was lost behind the rear's own Shifting beacon: changed
    2026-12-26, bench open.** The rear now wakes with the command in its first slot, and
    keeps the same slots in every standby
    ([shifting 5.1.1](docs/radiant-shifting.md#511-a-member-that-beacons-and-follows-its-own-slots)).
    Lost presses in simulation, without frame loss: 89 to 0 of 11394 beside Bluetooth,
    31 to 0 without it, with and without the timing offset. Two things not examined: a
    front without Bluetooth listened 0.5 s longer in all as it first joined, and the
    `0x22` beacon now moves once at the start of a run in which nothing sleeps.
    Beside Bluetooth the kept slot could be refused for over 30 s; it now moves after
    five refusals in a row. Open: connection intervals of 12.5 ms and less.
    Seen in simulation only, before and after. On the bench: 200 presses from standby
    with and without `shifting_leader.conf`, and a display on each `0x22` beacon.
  - **B1-B7, no record.** Session notes say that B2-B7 ran and B1 in part, on
    2026-12-20 to 12-22. The raw files are untracked, in
    `C:\wt_ecimg\archive\benchmarks\2026-12-20-ecomp\`: **do not delete that worktree.**
    Next: write the record from them, then run what it does not show. The third
    12-23 record has one part of the kinds' behaviour: a dropper and a shock whose
    controller falls silent or is removed.
  - **B9, open.** Only a 60 s baseline with one component was taken, also without a record.

  For what must run again, build the images with `.\scripts\build_all.ps1 -Only "ec_*"`
  on the final master (they land in `build\ecomp_<sha>\`) and follow the runbook.
  Results go to `docs/evidence/bench/<sitting date>-ecomp.md`, raw data to
  `archive/benchmarks/<sitting date>-ecomp/`.
- [ ] **Bench prerequisites the runbook could not settle.** B9 asks for all eight
  kinds on air at once, but the bench has three component boards (the Feather, the
  Pro Micro, the nRF54L15 DK when it is not the dongle); the runbook runs B9 with
  three kinds and the simulator. The MQTT broker is settled (runbook section 0), but
  only on the network that Bluefin is on.
- [ ] **Scenario traces through the C core on both radios** (EC plan Phase
  6). The traces in `tests/vectors/ecomp/traces/` run on both bindings in the
  Python model (`tools/ec_trace_runner.py`). Some C suites replay their kind's
  traces, written out by hand (aero, brake, dropper, fan, gear changer, suspension,
  tire).
  Missing: (1) a recorder in `ec_trace_runner.Runner` that writes each trace's
  inputs and expectations as a transcript header (as `tools/ec_core_parity.py`
  does for its corpora), (2) a C replayer per suite that drives
  `radiant_act_core` through the page path and `radiant_ble_ecomp_core` through
  the GATT path and compares outcomes and bytes, with the kind plants of
  `tools/ec_reference.py` as transcript ops (`ec_kind_parity`'s OP_KIND_*
  style), (3) a wider cross-check than the runner's outcomes plus page 1 (heard
  pages, Data and notify values, group outcomes), (4) a BLE corpus for the brake,
  and (5) a CI `--check` step.

# MPSL

- [ ] **A second master starved the first one's back channel: fixed, and passed on
  air on 2026-12-26; what is left.** On the nRF54L15 DK with Bluetooth the `apps/hrm_ble` strap
  answered 0 of 200 requests on heart rate with running dynamics open a few
  milliseconds behind, 396 of 400 with it closed
  (`docs/evidence/bench/2026-12-26-two-masters-ble.md`). A master now opens in the
  middle of the gap our other masters leave (ADR 0024 decision 6).
  With it: 180 of 200 as shipped, 364 of 400 with running dynamics closed.
  - Open: running dynamics lose 1.2 points more with Bluetooth than without before
    the fix, and 1.4 to 1.5 with it, over the limit. It is about what Bluetooth
    advertising takes. Accept it, or advertise less often.
  - Not on air: ADR 0021 decision 19 (a second master 26.6 to 27.05 ms behind).
    Only an offset given by the application gets there with equal periods.

- [ ] **Multi-packet bursts on MPSL builds.** IMPLEMENTED on master (EC plan
  3a), PENDING BENCH B0; leave open until B0 passes, then remove this item
  and record the result in the CHANGELOG. `apps/equipment/dual.conf` and
  `apps/dongle_thread/ecomp.conf` turn EXTEND (and, for the standby-grid
  kinds, ADAPTIVE_LEAD) on until then (owner ruling 21); if B0 fails, take
  them back out of both overlays and run the sitting on the direct set
  (`docs/evidence/bench/2026-12-19-ecomp-runbook.md`). Behind three default-n
  options: `CONFIG_RADIANT_GATE_MPSL_EXTEND` (an in-grant arm whose follow-on runs
  past a fixed grant asks MPSL to extend the grant at once; a refusal leaves the
  grant as it was, and the follow-on is MISSED), the scheduler capability
  `caps.follow_on_held_only` (`CONFIG_RADIANT_SCHED_HELD_RESERVE`, settles the
  attribution below; cc26xx untouched), and the inbound-burst ACK reserve
  (`CONFIG_RADIANT_TRANSFER_BURST_ACK_RESERVE`). The same branch carries the
  adaptive transmit lead for a 120 Hz master (`CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD`).
  B0 (2026-12-20) found the 120 Hz master's loss to be MPSL refusing its 6 ms
  requests against the BLE advertiser; `CONFIG_RADIANT_GATE_MPSL_TX_GROW` (implied
  on the standby-grid kinds) took it from 89.8 % to 93.9 % of the direct control
  (`docs/evidence/bench/2026-12-20-mpsl-120hz-master.md`). The connected arm,
  run with a PC central (`docs/evidence/bench/2026-12-20-mpsl-120hz-connected.md`):
  each connection event refuses every transmit request that meets its
  reservation, so a 15 ms link, latency 0, leaves about 91 slots a second; the
  27-byte controller data length (implied on those builds) brings it to about
  97. Owner ruling 2026-12-20: those builds ask for peripheral latency 3 at
  15 ms (`CONFIG_BT_PERIPHERAL_PREF_LATENCY`, about 114 a second in the
  record's `eq link` arm); to confirm on air with the shipped image (PPCP and
  the host's 5 s update, PC central and a phone). Still
  to run: the inbound burst arm in a quieter room (no MPSL-specific loss found;
  the direct control itself scored 74-96).
  B0 must measure bursts both ways on MPSL (`ant_ack_pair.py` against the Garmin
  master and the stick, 100 each, against a direct control) and a 120 Hz MPSL
  master's slot rate with the adaptive lead. Original entry: not built, a scope
  gap rather than a regression: Zwift uses acknowledged messages. This covers retries too. A
  retry at +3110 us falls outside the data packet's grant, so on MPSL the
  transfer fails with NO_ACK. Inbound fails the same way: Garmin -> L15
  `gate.conf`, 100/100 bursts failed with only packet 0 delivered
  (`archive/benchmarks/2026-11-13-inbound-burst-gaps/` section 1).
  - Giving each ACK its own reserve does not help. The gate serves an in-grant
    arm only if that arm's reserve ends inside the current grant, and
    fixed-class grants never grow. So the whole chain must nest inside the first
    grant (tracked window + 4150 us).
  - The fix, for both directions: on-demand extension of fixed-class grants in
    `radiant_radio_nrf_gate_mpsl.c`, ending the burst when an extension is
    refused.
  - The same work should settle attribution (owner, 2026-11-14). After an
    in-grant ACK window, `in_reserve()` (radiant_sched.c) sets `reserve_end`
    whether or not the gate could hold it. A retry or next packet is then armed
    at the in-grant lead, and the gate refuses it EDENIED (`arm_denied`,
    `refused_too_near`) where the scheduler should report MISSED. The fix needs
    a capability saying follow-ons do not chain (cc26xx extends its endTime, so
    clipping in the scheduler would be wrong there). Since e66ae02, only
    multi-packet bursts reach this path.
- [ ] **Scan airtime under tracking, and the MPSL Dongle's FE-C collapse.** One
  bench session covers both (Zwift captures 2026-11-15, item 4; ADR 0022 follow-up).
  - With 3 pinned channels tracked, the MPSL gate's scan heard 3 frames in
    3.66 s, then every sensor within 1 s once Zwift closed the pinned channels
    (`zwift-20261115-214722` at 271.8 s). The likely cause is the ADR 0018/0021
    arm lead, not the short match.
  - On that ride the nRF52840 Dongle completed 20 of 222 FE-C commands; the Pro
    Micro completed 181/213 and 174/200. The Dongle heard the Kicker about 8 dB
    weaker (-75 against -67 dBm). When the master frame was heard, 57 % of
    commands got no ACK (11-13 % on the Pro Micro). At equal RSSI power lost 17 %
    against 9 %, and the scan ran at 57 % of the Pro Micro's rate. Board and
    placement are confounded.
  - Method: put the PCA10059 on the Pro Micro's port, in the same position and
    orientation, and gate on Kicker RSSI near -67 dBm. Then A/B the direct image
    against `gate.conf` there: `ant_scan_rate.py --track`, power loss, FE-C
    reacquire time, "heard, no ACK" rate.
- [ ] **Leftovers from the 69:108 acceptance (2026-11-14/20).**
  - Master-originated acked data on the gate image: 58/60 twice, against 60/60
    on 2026-11-14. Not attributed: there was no same-sitting run of the earlier
    image.
  - 2 h Thread leg: DUT ch0 loss 1.87 % against the Garmin's 1.43 % (the DUT was
    lower than the Garmin in the other three legs). The child's age read 210 s
    of a 240 s timeout at the end.
- [ ] **Gate hazards found by review, not observed.**
  - In-grant `gate_acquire()` returns GATE_GRANTED unmasked, and the caller then
    programs the radio from SWI or a thread. A TIMER0 backstop END between the
    two leaves `program_ed()` enabling RXREADY (only with
    `CONFIG_RADIANT_ED_SCAN`), or `program_rx()` writing SHORTS/connections on a
    radio that is no longer ours. Improbable (end margin).
  - A TIMER0 COMPARE0 that fires while a RADIO signal returns END can leave
    TIMER10 pending after END. Not cleared on purpose, since MPSL uses other CCs
    on that timer. No TIMER-context assert has been seen.
  - Latched RADIO EVENTS_* (END, ADDRESS, READY) are left set at hand-back.
    Harmless beside the 802.15.4 driver, which resets the radio. Unknown beside
    the SoftDevice Controller.
- [ ] **No retained record of an MPSL assert across the reboot.** The
  reset-cause line reads `0x00000002` after both a flash and an assert reboot.
  `apps/common/diag_flash_log.c` is not built into `apps/dongle_thread`, and
  flash writes from the assert context are unsafe under MPSL. Proposed: a
  `__noinit` RAM record read at the next boot. The shipping images reboot on a
  fatal error: `bridge.conf` and `matter.conf` both set
  `CONFIG_RESET_ON_FATAL_ERROR=y`. Only the bench gate arms (`thread.conf`,
  `thread_sed.conf`) set it to n and halt, on purpose, so the fault dump stays
  on the console.

# Bursts and acknowledged transfers

Multi-packet bursts are a lower-priority feature. Handling them must not
noticeably degrade primary functionality, such as receiving a heart rate strap.

- [ ] **An 0x8A from a Garmin master sometimes gets no answer** (on air,
  2026-11-13). Seen 1/20 at normal power, and three in a row in the lossy leg,
  while the sniffer heard it clearly. Also, a Garmin master does not retry a
  slot-opening 0x8A when its ACK is lost, so our ACK repeats after a lost
  opener ACK are always wasted (5 x 3.1 ms).
- [ ] **0xAA from a master.** No non-RadiANT slave's 0xAA reply offset has been
  recorded. In the fixed leg (442d4f7) our slave also counted rx_fail 8 and one
  go_to_search on broadcasts (control: 2 and 0). Not investigated.
- [ ] **Advanced burst: 16/24-byte packets are not on air.** The advertising
  half is fixed on local master 509809a9 (2026-12-08): the capabilities form
  of 0x78 reports `ADV_BURST_MODES_SIZE_8_BYTES`, matching the 8-byte packets
  radiant sends (core and stub backends), and 16/24-byte host blocks are still
  accepted and fragmented. Rev 5.1 sec 9.5.2.27 / 9.5.7.7 allow reporting the
  smaller maximum. Remaining: true 16/24-byte packets on air. Not
  established: whether a real advanced-burst peer would
  send 16/24-byte packets we cannot receive. Also remaining: the retry-extension
  byte (`api_adv_burst[10]`, stored and never read), and the stall count and
  retry defaults (sdk-ant reads back stall 3210).
- [ ] **A burst on an open slave channel is untested.**
- [ ] **Slave burst opener uses the nominal period** (low priority, not
  planned). The START goes at last t_sync + nominal period + 2190 us
  (`radiant_channel.c`). The opener is therefore shifted by the master's clock
  error: +7.6 us against the L15 with `RADIANT_NRF_LOW_POWER`, well inside the
  window, and every burst completed. Fix if it ever matters: predict with the
  drift-tracked period.

# Scheduler and core timing

- [ ] **TI: `pass()` length at 9 tracked channels** (radiant_sched.c). The
  worst case is 492 us, with 19-26 us of arm slack and about 0.3 % late opens.
  The interrupt masking itself is not the problem:
  `archive/benchmarks/2026-11-16-ti-cmd-stall/isr_blocker/README.md` found it
  delays no radio work on TI (the RF interrupts sit at the pass's own priority),
  and the UART FIFO covers the masked time with about 8x margin.
  - Rejected: taking `RF_scheduleCmd` out of the lock. The cc26xx arm path
    relies on the lock to stop the RF SWI taking an operation's terminal while a
    thread-context arm is still inside `post_op()` (`radiant_radio_cc26xx.c`,
    the comment above the handle store after `post_op()`).
  - Not taken: running done callbacks after the unlock. They post the next
    request, which the same pass then arms; deferring them changes that order on
    every backend, and no test models masking (`radiant_event_crit_enter` is a
    no-op on native_sim).
  - The README's "85 us flat arm call" and "143 us callbacks" cannot be
    re-derived from `raw/summary.json`: `summarise.py` differences the four
    page-9 maxima instead of keeping them.
- [ ] **A carrier that acquires while other channels search loses frame 1** (low;
  sec review 2026-11-14 item 6). The sweep chunk is cut at acquisition only when
  no other channel is searching. Otherwise the carrier keeps its slot until the
  chunk ends (about one period + 10 ms), so frame 1 can drop, and that window is
  UNVERIFIED under X_AUTH. Exposure: one frame, self-healing, on about 2 % of
  acquisitions on air for this geometry (the comment on
  `api_search_cut_locked()`). Candidate fix: hand the sweep to another searching
  channel's slot without a gap; it changes carrier lifecycle next to the
  held-command release and deferred-key paths, and neither ztest suite
  reproduces sweep contention, so it needs the scan and sweep bench checks.
  Background-scan rigs (the Zwift model) never hit this.
- [ ] **A foreign slave's request rounds may deafen a pinned slave for 8 slots**
  (low; mechanism unknown). Seen on HR #11625 in
  `captures/zwift-20261125-212555.pcap` (Pro Micro, 65261e6).
  - ch3 went to search 12 times in about 250 s. Each time it missed exactly 8
    slots at a steady -52..-60 dBm, then recovered on the first slot after the
    GTS. The gaps between drop-outs are multiples of about 10.86 s. Loss
    outside these runs is about 4.7 %.
  - Suspected trigger: a slave, presumably the Garmin watch paired to the
    strap, sends a request (B3=0xA2, page 0x46 asking for page 0x73). It goes
    2.25 ms after the strap's frame, in rounds of 4 retries every 10.8-11.1 s.
    The strap keeps transmitting through every round
    (`archive/captures/radio/2026-11-25-legacy-hrm-sniff.log`). In the pcap the
    first drop-out started on the slot right after one round the scan heard
    (38.2 s).
  - Ruled out: re-anchoring on a non-opener, ACKing or delivering the 0xA2,
    slot crossings, and pending FE-C acks.
  - Leads from a code read (2026-12-04):
    - "No ACKNOWLEDGED_DATA reached the host on ch3" does not show the 0xA2
      never reached ch3. `radiant_transfer_on_data()` returns at the
      no-broadcast-buffer check before `rx_data`, so nothing is posted either
      way. `api_stats.rx_on_data` and the transfer's `no_broadcast` counter
      would tell.
    - Exactly 8 misses, then recovery on the first slot, reads more like state
      that go-to-search resets (anchor, guard, counts) than like RF loss.
  - Next: a ride with the watch's HR sensor off as a control. Then a bench
    repro: a pinned RadiANT slave, with a second slave (the Garmin stick)
    sending acknowledged data to the same master every 10 s.
    Optional desk step: an `api` ztest with a pinned slave merged into a scan
    chunk, fed an opener plus a 0xA2 at +2250 us for four periods, asserting no
    misses in the next eight slots.

- [ ] **Does the merge reach remove the ~2 s dropouts?** (ADR 0016) Not yet
  discriminated on air.
- [ ] **Should `SLIP_GUARD_RUN` be 8?** (ADR 0019) Needs a controlled-level
  run.

# TI (CC26xx)

- [ ] **Possible: the first Zwift probe of the XDS110 auxiliary port stalls
  the LaunchXL** (low; a hypothesis from two failed rides, 2026-11-23 and
  2026-11-24 16:38). Both failed rides ran on a heavily loaded host, so this
  is unconfirmed. The clean ride after a restart (16:49) passed.
  - Zwift probes every COM port: it opens the XDS110 Auxiliary Data Port
    (COM10), sets 115200 and writes `8a9a0800 "RideOn" 0204`, every 1.5-2 s,
    starting at the same moment as the HR/power ASSIGN burst on COM11.
  - In both failures COM10 first read 115190 baud, and that first
    SET_LINE_CODING completed about 100 ms late in USBPcap, while the ANT
    port's traffic stalled and the ch1 responses were lost. In both passes it
    already read 115200. Host load can skew USBPcap timestamps and starve IN
    URBs, so the two causes are not separated.
  - Cheap test if it recurs: reset the XDS110, then ride on an idle host.
    Workaround: open COM10 once at 115200 before Zwift, or disable COM10.
- [ ] **The Pro Micro -> TI link loses 8-13 %; other links lose 0.25-4 %.**
  Unexplained. It is not RX buffering and not the masked pass
  (`archive/benchmarks/2026-11-16-b4-pair/gate_extra/`).
- [ ] **`FS_SETTLE_US` (250) is unmeasured** (`radiant_radio_cc26xx.c`).
- [ ] **A frame in flight when `0xF1` lands** (low; sec review 2026-11-17 item 2).
  Sniff whether it completes on the CC2652 (L15 promiscuous rig).
- [ ] **DENIED vs ABORTED is judged at callback time, not abort time.** A known
  limit of backend drift item 4.

- [ ] **CC26xx coexistence arm 4 against a live 802.15.4 peer** (ADR 0015).
  Arms 2 and 3 ran on hardware; arm 4 has never run with a real peer on air.

# Receiver sensitivity against the Garmin

- [ ] **Does a RadiANT receiver need more signal than the Garmin?** Compare the
  two with `tools/ant_sens.py` at equal input (opened 2026-11-12). The goal is
  as sensitive or better, not an exact match. Related: the weak-signal residual
  after SLIP_GUARD (ADR 0019). The Garmin's `0x60` level 4 is its weakest
  level, not +4 dBm; use level 3 for 0 dBm.

# FE-C coverage

- [ ] **Never run on air with `apps/trainer`.** 0x30, 0x31, 0x32 and page 70/71
  have run against `port/trainer`
  ([record](docs/evidence/bench/2026-12-25-ch572.md)). Still not: `apps/trainer`
  itself, acked replies from the master, Zwift against the sim over ANT+, and a
  commercial trainer's page 71.

# Security

## Review of 0e6f0021 on 2026-12-07

Static review with GPT-6 Luna across firmware, bridge, host tools, verifier,
and release workflows.

- [ ] **Medium — An unpaired BLE central can end an active provenance
  session.** The experimental smart-trainer service admits writes from
  the selected connection without authenticating the peer. Invalid session
  controls that reach verification count against the active session's
  failure budget and can terminate it. Bind BLE control requests to an
  authorized peer, and keep the session's failure budget isolated from
  unauthorized connects and reconnects. Check that authorized controls
  still complete and rejected peers leave the session and its budget intact.
  [GATT request](apps/smart_trainer/src/trainer_prov_ble.c),
  [BLE request dispatch](radiant/src/radiant_sec_provenance.c),
  [Session failure accounting](radiant/src/radiant_sec_prov_session.c).
- [ ] **Low — Refused bridge store: fixed, not built or run for Matter.**
  50c7e50b lets the server start go on while the store is refused. Build
  `matter_xiao` and repeat fault mode 2 on air
  ([bench record](archive/benchmarks/2026-12-09-matter-br-clear/README.md)).

## Earlier open items

- [ ] **Two live channels under one root and one device number** (v2, protocol
  change; sec review 2026-11-14 item 5). Refused today. Allowing it needs the
  device type in the key derivation or the nonce. Related, and judged safe: a
  spread-MAC channel and a compat channel under the same root and number are
  not checked against each other (different MAC domains, and compat has no
  `K_enc`). Re-check if either MAC input format changes.
- [ ] **Align clear runs to MAC windows** (design, deferred 2026-11-07). Every
  window that holds a clear slot (descriptor, page 80/81) is unverified, and so
  is the window before it (cost: `docs/radiant-security.md` 3.2). The fix would
  have radiant_profile_sched place each cycle's clear run on whole windows. Costs:
  - it breaks the certified 121-message cadence (it would need a multiple of W,
    such as 120);
  - it spends up to W-1 padding slots per cycle (~6 % at W=8);
  - it couples radiant_profile_sched to radiant_sec;
  - MPSL-denied slots break the alignment;
  - it cannot be enforced on host-driven masters.

  Today's behaviour fails safe: nothing is ever wrongly VERIFIED.
- [ ] **Compat `set_key` releases the context when a re-import fails after the
  old root is destroyed** (sec review 2026-11-14 item 7b). Fail-closed by
  reading. Test it when an opaque (PSA) backend lands; the portable backend
  cannot reach the branch.
- [ ] **Escape binding labels in MQTT discovery JSON before any path sets one**
  (deferred 2026-11-20: not reachable today, since the only production bind
  passes a NULL label). Whoever adds editable labels must first add a bounded
  JSON string encoder in `compose_discovery()` (`mqtt_sink.c`) and a round-trip
  test through a JSON parser.

## Device provenance follow-ups

Carried from provenance Milestone 1 phase A (merged to local master 2bae612c,
2026-11-30) and not taken by pass 2 (`prov-m1-pass2.md`, outside the repo).
Rulings R1-R179 are written into §12 (phase D errata, 2026-12-01); the
plan's rulings files stay as the history.
Remove an item when it lands or when a later pass takes it.

### Owner notes

- [ ] **Default-on is provisional.** Device provenance defaults on in the
  separate trainer simulator (apps/trainer) and the power meter, with hardware
  timing and the raised flash budgets still provisional (pass 2 added
  apps/smart_trainer, all presets, both SoCs). [Provenance decision](docs/decisions.md#adr-0026)
  · [Flash budgets](.github/workflows/release.yml)
- [ ] **Does provenance cut the power data rate too low?** (owner concern.)
  With no verifier it sends nothing: the build-level zero-cost check
  (2026-11-30) and byte-identity tests show a device with provenance compiled
  in and no verifier transmits exactly as one without. With a verifier, by
  `docs/radiant-provenance-spec.md` 12.3.14 (computed, not measured): one session at
  T = 16 s takes 1.6 % of airtime; a statement, close or certificate transfer
  takes up to 24 % on Bicycle Power (C1, C2; worst gap between power pages
  0.749 s) and up to 18.5 % of FE-C's slot 3 only; pass 2's line
  densification (R161) takes about 7.2 % for 40 s around the gun and the
  finish. [Bench 4c](docs/evidence/provenance-bench-results-20261201.md)
  found no measurable difference between provenance on but idle and off.
  Left: the power page rate, loss and latency at a separate receiver in a
  session and during a transfer. If the rate is too low for a
  platform, the levers are the transfer share (C1, C2), T, and the
  densification span.

### Phase B residue still open after the audit (pass 2 workstream 3)

- [ ] **A power-cycle in about the last minute before the gun, or during
  the race, can still cost eligibility** (honest cost; residual of R185).
  R185 ends the old boot at the new boot's tick zero, but a power-cycle sends
  no terminal notice, so the server reopens only at the old session's idle
  end, up to about 315 s after the reboot, and coverage resumes at the new
  session's first verified point some 35 s later. In the simulator a reboot
  just after an echo is eligible 55 s before the gun and not 52 s before:
  the race time uncovered then passes the 300 s R154 budget. Closing it needs an
  earlier reopen trigger (for example, open a second session when the old
  one misses an echo).
- [ ] **The relay can postpone finality through the uncapped round-trip term
  `rt_us`** (LOW). Probes p88, p88b.
- [ ] **A replayed genuine close of another session ends a pending fetch**
  (LOW, denial).
- [ ] **A no-gun ride skips R154 coverage** (LOW; inconsistent with R121).
- [ ] **May a late reboot proof amend a final receipt?** (owner question;
  R155/R185 against R157). Current behaviour: no, per the spec ("a final
  receipt never changes"): once a receipt has been served final, a later
  boot's opening that verifies afterwards is logged ("reboot cap not
  applied") and moves no bound. The R185 cap still shortens latched bounds
  before that, because the old session normally latches at its idle end
  before the later opening verifies. Open: whether such a late proof should
  instead issue an amended receipt.

- [ ] **An up-link stall starting exactly at the finish window's start loses
  the stalled checkpoints** (F5 residue; honest cost, stays eligible with a
  52 s straddle).
- [ ] **A short burst inflated in the last 4 s interval before the finish
  keeps SPV with +0.4 to +0.9 kJ over master** (LOW, once per ride; the
  densified intervals see the burst's full power where a 16 s interval
  averaged it). 20 s sprints through the line gain nothing.

### Phase B audit LOWs (R175-R179; the fix package took the rest)

Details and reproducers are in the phase B audit report (outside the repo).

- [ ] R88, verifier side.
- [ ] `revoked` in the receipt is keyed by key fingerprint.
- [ ] The hold charge (R164, R170) and its offset.
- [ ] The scored feed's accumulated horizon (R160) is not checked: document
  it.
- [ ] Device: PSA key re-import after a wipe on NOT_SUPPORTED.
- [ ] A no-gun ride also skips R166's interval and straddle bounds (as it
  skips R154 coverage, R121).
- [ ] R181 residual (was R177's): a genuine certificate refused for any
  reason (for example another device's revoked certificate, recorded off the
  air) injected while the pen fetch runs is no longer final, but it delays
  the entrant by the R98 re-probe (60 s) each time; repeated, it can hold the
  entrant out of a session. A certificate flood is bounded at 8 chain checks
  per fetch window (R182).
- [ ] R183 accepted residual: `cert_checks_per_fetch` resets with each
  forged opening statement that starts a refetch (own relay only; the
  transport rate limit is the real bound).
- [ ] R183 accepted residual: a holder of a revoked device's private key can
  sign an opening statement and so make a sticky (proven, R181) refusal on a
  victim's first open.
- [ ] OPEN (round 3): a 900 W sprint from the gun on a 4-6 s up-link delay
  is a start straddle mismatch, not eligible. Every placement is about 4.8 s
  wide, so R101 puts the largest race-side excess at every offset; at the
  late offsets the whole interval maps into the sprint. Pre-existing for a
  certainly-before near point at 4 s (3f801886); R180 extends it to the
  ambiguous 6 s case. Pinned as an expectedFailure in
  tools/test_ant_race_audit.py (R183HonestLateJoiner).
- [ ] R179 residual at the gun after the ceiling: up to +18.7 kJ imported
  into a 32 s straddle with a 7.8 s race side (p03, 900 W in the pen), inside
  R140's bound; the 3.8 s race side case dropped from +23.9 kJ to +9.7 kJ.
  With relay delay (R182 F4, docs): +19.3 kJ with SPV kept at 2.2 s up-link
  delay; eligible-only with 6 s delay +20.9 kJ.

### Pass 2 SPV rules (1b, R158-R173)

- [ ] Race-server test fixture: tampers should be accumulated-aware, so
  attacks are tested under each class's own scoring method (R171 makes
  tampered class-1 fixtures fail SPV on the method alone).
- [ ] Reference scorer: a live command-line feed has no input for the finish
  time (`--finish-ms` covers recorded rides only); without
  `Scorer.finish_line()` the 20 s accumulated horizon spans the finish (R167d,
  R173c).
- [ ] R161 needs the platform to give the scheduled gun and an expected
  finish (`RaceConfig.scheduled_gun_us`, `expected_finish_us`); only the
  simulator sets them today. Without them no densification happens and the
  finish bound falls back to the race T (R173a).

### Race server and tools (4c-server, 4c-cases)

- [ ] Localhost/loopback NIT in the race server.
- [ ] R138 segments shorter than 2T.
- [ ] Policy note on the absolute coverage threshold.
- [ ] Test gaps: X4 (refetch pacing), X7 (certain-side placement).
- [ ] The cM14 equivalence depends on `CLOSE_HOLD_US == IDLE_S`; assert it or
  stop relying on it.
- [ ] Case 2 (spec): P_event from overlapping 0 W intervals gives about 0 J
  allowance after a power drop at T = 8 / T = 2, an honest mismatch (SPV
  only); at u = 4 s R92 gives mismatch rather than "resolution not met".
- [ ] Case 8 (spec): on 0x0B the reference scorer holds about 25 % of samples,
  so inflation reads "held-value over-credit" rather than "mismatch" (same
  consequence). Say so in the spec.
- [ ] Cases 4 and 27: the receipt has no per-epoch transition list; an epoch
  change into a clean reported epoch (an auto-zero step) leaves no trace
  without a close.
- [ ] Case 21: the server reports 5 s/15 s ranges at T = 16 (matches the
  design reading; document it). Case 25: no "effort not verified" row for a
  start effort in not-covered time. Case 6: only the wider-limit ride shows
  the dev_norm field. Case 26: a sub-tick excursion is visible only in the
  close.
- [ ] Scorer: accumulated mode asserts on a page after `finish()`. The
  simulator gives one channel per rider (case 16 sibling channels not
  modelled).

### Device session layer (7a)

- [ ] Stale "keepalive" wording in comments and Kconfig help.
- [ ] Port contract docs in `radiant_sec_provenance.h`.
- [ ] The start notice can be lost before a close (R132, pre-existing).
- [ ] The verifier must order T-change notices by counter.

### Measurement glue (6b)

- [ ] Prefetch lock on idle.
- [ ] Vouch floor: refuse bit 2.
- [ ] Claimed-this-step flag.
- [ ] No test pins the apps' provenance config.

### Device statements and vectors (5c)

- [ ] The Python model's `_counter_for_signature` loops on any number of
  failures, against R83; the generator should reject fails > 1.
- [ ] Test the EINVAL → MALFORMED open branch.
- [ ] `prov_selftest` is not built in CI.
- [ ] Frozen-vs-frozen failure strings.

### Treadmill and images (9)

- [ ] release.yml: an allow-list of the linked `shell_cmd_*` symbols for each
  provenance image.
- [ ] Treadmill Kconfig: conditional shell defaults, as the trainer and power
  meter have.
- [ ] SDM sibling channel for the treadmill (milestone 2; R149).
- [ ] **FTMS Reset follow-ups** (2026-12-09, after a2221b90). Owner question:
  should a self-paced belt with neither set_speed nor a stop hook answer Reset
  0x04 instead of success (25372b8e keeps success)? Also open: the stop hook
  is tried only when set_speed returns -ENOTSUP, not on other refusals (e.g.
  a minimum speed); and Reset decides whether to level from the target, so a
  deck raised at the console is not levelled.

### Weight scale, milestone 2 (apps/scale, class 4)

Bench 2026-12-01 on the L15 DK (results: docs/evidence/scale-bench-results-20261201.md):
certificate and nonce-bound statement fetched over the air through the
Garmin USB-m relay; strict freshness, held reading after step-off, a
20-frame statement in 10.0 s. Open:

- [ ] Stock head-unit check (phase 11): untestable here. The Edge 1040,
  Forerunner 965 and Garmin Connect offer no ANT+ weight scale search any
  more (the profile is deprecated); the only stock evidence is the Garmin
  USB-m stack hearing the broadcasts and acknowledging page 58. Retry if an
  older scale-capable head unit turns up.
- [ ] Bench at a second loss level: the four runs here needed 1 to 4
  RESENDs and never ran past the 30 s wake hold.

# Backends: shared HAL contract layer

From the 2026-11-18 TI vs nRF drift audit (item 6, refactor, ~200-300 lines).
Small pure helpers that both backends call; register access stays in the
backends.

- [ ] Request validation with one set of error codes
  (`radiant_hal_validate_rx/tx()`), and `op_id_next()`. nRF `rx_arm` skips the
  `radiant_rx_filters_separable()` check that TI makes. That is dead code on nRF
  today (`min_filter_hamming_bits` is 0). Owner call: if wanted, add a HAL
  error-table row (ENOTSUP), then the nRF call, ahead of `gate_acquire()`.
- [ ] Terminal and RX event fill: the window gate on `t_sync`, the `wild_value`
  policy, CRC-fail gating, and the terminal `t_sync`/`exact`/noise. TI
  `rx_drain_entries` vs the nRF `radio_isr` END branch. `wild_value` differs:
  TI sets it only under `CONFIG_RADIANT_SEARCH_SHORT_MATCH`, nRF whenever
  `filter.wild_last` is set.
- [ ] Window priority rule `(t_close - t_open) >= 10000 ? NORMAL : HIGH`, which
  is written three times (nRF `rx_gate_prio`, inline in nRF `rx_arm`, TI).
- [ ] TX start formula with a named calibration term. The calibration sign is
  opposite: nRF subtracts `T_SYNC_CAL_TX_US`, TI adds
  `CONFIG_RADIANT_CC26XX_TX_TIME_CAL_US`.
- [ ] Early-arm diagnostic (`nrf_diag_early` / `cc_diag_early`) and
  `term_ok`/`term_empty`/`term_error`, which are near copies. Move them to
  `radiant_diag.c`.
- [ ] Smaller: TI's CRC16 could use `radiant_crc16` for the CCITT case, and the
  two backends could share one nearest-entry TX power helper (they already use
  the same rule).

Leave apart: TI arbitration vs the MPSL gate, `radiant_rx_torn`, power and idle
code, RSSI conversion, filter and address hardware programming.

- [ ] **nRF errata 191 in `format_write()`** (ADR 0007). The coded-PHY
  workaround is absent from `radiant/src/radiant_radio_nrf.c`; apply it or
  record why not. Latent while `CONFIG_RADIANT_PHY_LR_CODED` is default n, but
  any S=8 bench result is a lower bound until then.

# Low power for battery-powered nodes

Use opt-in battery modes where saving power changes acquisition latency or
availability. Current figures from the power-diag proxy are estimates
([ADR 0025](docs/decisions.md#adr-0025)). TI
standby (`CONFIG_PM`) is deferred (owner, 2026-11-19).

- [ ] **XIAO nRF54LM20A bridge: cut idle receive time** (battery review,
  2026-12-05). If the bridge will run unplugged, test a sleepy Thread profile
  with a poll interval chosen for controller responsiveness. Matter and MQTT
  currently inherit RX-on-idle MED from `thread.conf`. The 100 ms poll in
  `thread_sed.conf` is for the coexistence bench. A missing paired ANT sensor
  also keeps the shared sweep running. Use the paired sensors' search sets
  outside discovery and schedule radio-off gaps between attempts. Preserve
  bindings and endpoints, and check baseline versus battery-mode current with
  all sensors absent and with a mix of missing and tracked sensors. Check
  ANT reacquisition time, tracked packet loss, Matter commissioning,
  subscriptions and Discovery switch latency, and MQTT reconnect and publish
  behavior.
  [ANT search follow-up](docs/radiant-bridge.md#72-the-insight-that-makes-single-chip-survivable)
- [ ] **Scale: limit fast BLE advertising to weigh-ins** (battery review,
  2026-12-05). `apps/scale/src/main.c` closes ANT after the inactivity hold.
  In the optional BLE build, `scale_ble.c` starts fast advertising at boot and
  restarts it after disconnect. Use the existing wake window for fast
  advertising, then stop or fall back to slow advertising if idle discovery is
  needed. Measure between-use current with the scale disconnected and with a
  collector that stays connected. Verify that a bonded collector connecting
  after a reading stabilizes still receives it within the reading's expiry.
- [ ] **nRF: finish the HFXO/timer release.** `RADIANT_NRF_LOW_POWER` covers
  nRF54L15 (GRTC), nRF52840 (RTC1) and MPSL. Left:
  - the nRF5340 net core builds but is unmeasured;
  - register retention across HFXO-off is unverified on nRF54L and the 5340 net
    core (`radiant_radio_nrf.c`), so the register shadow stays nRF52-only.
  - qualify an nRF battery build preset that enables clock release and drops
    the UART console and serial backend (battery review, 2026-12-05).
    `apps/hrm_ble/lowpower.conf` keeps the console for bench diagnostics. The
    direct nRF54L15 HR sample's estimate dropped from about 811 µA to 36–41 µA
    with clock release. Qualify the preset on each target with current and
    same-power on-air A/B checks. Include a TI receiver because ADR 0025's
    direct-radio trial found a small increase in loss there.
- [ ] **CC26xx: let the RF core power down between distant slots.**
  `radiant_radio_cc26xx.c` still sets `nInactivityTimeout = UINT32_MAX`.
  `RADIANT_CC26XX_XOSC_HF_RELEASE` only releases the 48 MHz crystal while the
  core is off.
  - Budget RF startup in the scheduler, and let the driver power down across
    long gaps while keeping the core for closely spaced operations.
  - Check the startup cost against the 250 us in-grant arm budget, and how far
    ahead commands are posted.
  - Standalone TI image only: on coex154 builds, 802.15.4 shares the core.
  - Verify the first TX and tracked RX after wake, and acknowledged transfers.
- [ ] **Measure and tighten the RX window per tracked message.** The power-diag
  struct has only totals (`radio_rx_us`, `radio_rx_ops`). Expose window length
  per tracked message. Check the lead, and the widening after missed messages,
  for anything wider than timing accuracy needs. Re-run tracked loss when
  changing either.
- [ ] **Receivers tracking at a fraction of the master's rate.** The HRM profile
  allows 16140 or 32280 against an 8070 master. Add a test that RadiANT tracks
  reliably at 2x and 4x the period, since window drift grows with the gap. Then
  document it alongside bounded search, with the acquisition-latency tradeoff,
  which `radiant/samples/hr_transmitter/README.md` gives one sentence today.
- [ ] **Run the battery-preset bench gates P1-P4.** The presets for
  `apps/power_meter` and `apps/hrm_ble` (`lowpower.conf`, sense overlays,
  build rows) are build-verified only. Recipes and pass criteria are in
  `docs/battery-builds.md` section 8: preset power, on-air loss against the
  accepted TI residual, power meter idle sleep, HR off-body standby. DKs only;
  never a battery image on the Pro Micro. The HR gate simulates contact loss
  with a button; the standby current, and false wakes with a real contact
  detector, are not measured.
- [ ] **Decide slow BLE advertising for the battery HR node.** Unconnected,
  `hrm_ble` advertises at 1 s (`CONFIG_HRM_BLE_ADV_INTERVAL_MS`) until standby.
  P1 measures what that adds to the ANT+-only node. If it is a large share,
  add a fallback to a slow interval after N s unconnected
  (`HRM_BLE_ADV_SLOW_*`). If not, keep 1 s
  and record the number in `docs/battery-builds.md`.
- [ ] **Owner call: should the battery power meter boot stopped?** It boots
  pedalling at 200 W; in the battery build sw0 stops it and it sleeps 120 s
  later.

# Repository, packaging and docs

- [ ] **Move nRF52/53 to USB_NEXT** (firmware, bench, deferred). Nordic USBD
  parts default to `ANT_DONGLE_TRANSPORT_USB_LEGACY`; USB_NEXT is opt-in
  (`apps/dongle/next.conf`).
- [ ] **A USB Zwift stick on the nRF54LM20** (2026-12-12, XIAO plan phase 4
  stopped at gate A). The Seeed XIAO nRF54LM20A's USB-C goes to a SAMD11
  debugger, and its firmware cannot be replaced over USB alone (needs an SWD
  probe on the back pads; see [gotchas](docs/gotchas.md#xiao-nrf54lm20a)). The
  `xiao` build_all row stays a non-release UART image for tool users. The
  candidate board is Nordic's nRF54LM20 Dongle (native USB, in NCS v3.4.0):
  buy one and add a USB row.
- [ ] **List RadiANT in Zephyr's External Modules docs. Deferred until the
  project matures** (owner 2026-11-22); still the eventual aim, and nothing
  blocks it now that the root `zephyr/module.yml` exists. Open a "New External
  Source Code" issue for TSC approval, then a PR adding
  `doc/develop/manifest/external/radiant.rst` from `external.rst.tmpl`.
  Apache-2.0 skips the licence review. Use the "compatible, not certified"
  wording from ADR 0003. The default manifest is not the target.

- [ ] **`Provenance:` lines in `radiant/src`** (ADR 0002). 89 of the 150
  `radiant/src/**/*.c` files have no `Provenance:` line in their first 40
  lines; add one to each.

# Reviews to run

- [ ] Firmware size: smaller code without loss of functionality.
- [ ] Performance: minimal packet loss, lowest latency.
- [ ] Security, with a broad remit: look for fundamental changes in code shape
  or policy.

# Security review 2026-11-22

Findings from a review by reading at `8b7e0c3`: eight reviewers, one per area,
each main claim then re-read in the source. Nothing was built, run or tested on
hardware. No memory-safety bug was found in any area. "Library" means no
shipped app calls the code yet. Items are ordered by severity within each
group.

## Medium

- [ ] **Release: the non-shipping jobs still restore caches and use unpinned
  inputs** (low; leftover of the cache and pin fixes merged in f45a4eb).
  `build-core` is cache-free and hash-locked; the other release jobs still use
  `action-zephyr-setup` and its caches. actionlint also flagged SC2206 in
  `release.yml` on 2026-11-23.
- [ ] **USB_NEXT: a repeat SET_CONFIGURATION loses the next request** (found
  2026-11-23). USBD ignores the repeat (`usbd_ch9.c`), so the device keeps its
  data toggles, while Linux turns libusb `set_configuration()` into
  `usb_reset_configuration()` and resets the host's: 9 of 10 one-request opens
  lost the request on the Feather, 0 of 10 without it. The repo's tools no
  longer send it when the configuration is active (d37cb8a9); other host
  software may. Legacy stack unaffected; Windows untested. Fix: a USBD patch
  (reset toggles / re-run the configuration). Fix before the USB_NEXT move.
- [ ] **USB_NEXT: `arm_rx()` check-then-set race** (reviewer 2026-11-23,
  older than the suspend leak fix). RESUME's `arm_rx()` (system workqueue) and
  `usb_ant_resume_rx()` (bridge thread) both test then set `rx_armed`;
  `usbd_ep_enqueue` can yield between, leaving one extra buffer that defeats
  NAK back-pressure. A plain CAS with rollback can leave OUT unarmed for good
  (claim held, ring-space check fails, the bridge's call already returned).
  Fix: move all arming onto the USBD thread (class `.resumed` callback, same
  thread as `ant_request`), or CAS plus a retry after rollback.
- [ ] **USB_NEXT: a deferred RESET handled after `.enable` leaves the device
  deaf** (reviewer 2026-11-23, older). With `USBD_MSG_DEFERRED_MODE` the
  message callback runs on the system workqueue; if it is stalled for a whole
  re-enumeration (~50 ms, e.g. a flash erase on that queue), a late RESET or
  SUSPEND clears `configured` after the USBD thread already ran `.enable`,
  until the next SET_CONFIGURATION.

## Low

- [ ] **Private-mode receiver accepts a replayed SWITCH/RETURN announcement for
  the rest of the Tier I interval** (library). `rx_take()`
  (`radiant_profile_private.c` ~:768) has no floor on the last verified announcement,
  and `radiant_sec_compat_announce_verify()` checks only the interval index.
  With a long interval (up to 3600 s) a recorded pair sends every keyed
  receiver to the empty locator again; at any interval a late replay moves
  `act_at` later. An injected frame A between a genuine A and B also discards
  the genuine pair. On the node, a verified but refused command (-EBUSY,
  -EAGAIN) is not recorded in the replay floor (~:505). Fix: refuse a repeated
  frame A within an interval, let `act_at` only decrease once armed, hold two
  candidate frame A's, and record refused-but-verified command tags.
- [ ] **Reliable-command backoff lets a peer without the key lock out the
  owner** (library). `radiant_profile_command.c` (~:366) drops every command
  unverified while `now < blocked_until`, genuine ones included, and only an
  accepted fresh command clears the ladder. One forged frame after each expiry
  keeps the node deaf, at up to 819 s per frame. Fix: cap the ladder near 1 s
  when the tag is 64-bit (the backoff buys nothing there), and document the
  trade for 16-bit tags.
- [ ] **A replayed command keeps the response windows and acks running**
  (library). A duplicate (~:406) and a 0x02 answer (~:422) each top
  `expect_left` back up and send a tagged ack, so one replay per window keeps a
  coin-cell receiver armed indefinitely. The 2026-11-20 fix bounded banking,
  not this. Fix: top up on a fresh accept and on the first one or two
  duplicates of a sequence only.
- [ ] **Compat Tier I, locked receiver: an unauthenticated page moves `wraps`,
  the epoch and `K_auth` before its MAC is checked** (library).
  `rx_tier1()` (`radiant_sec_compat.c` ~:1053) calls `apply_wraps()` on the
  counter from the page's own bytes when `rx_t1_any` is set; the comment below
  it (~:1078) is true on first contact only. A forged page in the upper half
  of an epoch shifts wraps by one until the next call that re-applies them from
  time, which can be a whole interval on a Tier I-only receiver. No forgery
  follows. Fix: use the trial-key path for the locked branch too, and commit
  wraps only on a matching tag. Extend
  `test_a_forged_first_page_fails_once_and_moves_nothing` to a locked receiver.
- [ ] **`radiant_node_ident_wipe()` deletes K_dev but does not erase it**
  (review 2026-11-24; owner call). On NVS a delete appends a deletion entry,
  so the old key stays in flash until garbage collection erases its sector,
  and a flash dump after a Tier 1 "I am selling this" reset recovers it.
  Overwriting with zeros first does not help: NVS is append-only. The fix is
  to erase the storage partition, which also drops Bluetooth bonds and
  Matter fabrics. Nothing calls the wipe yet, so nothing is exposed today.
  The header, ADR 0020 and radiant-security.md Tier 1 say "deleted, not
  erased".
  *Decided for the bridge 2026-12-04 (wip/prerel-b):* the `apps/dongle_thread`
  factory reset (hold `sw0` 30 s, `src/factory_reset.h`) clears the settings
  store and then erases the whole partition. `zms_clear()` alone is not
  enough on nRF54L: the RRAM driver has no explicit erase, so ZMS skips the
  sector erase and only writes new sector headers. The old records stay
  readable. The bridge does not compile `radiant_node_ident` today, but the
  erase would cover it. Still open: the same trigger for the other hostless
  nodes that enable node identity (sensor images), which have no reset path.
- [ ] **Matter: one spoofed common page creates persistent endpoints, and
  restored endpoints that are never claimed are never removed.**
  `endpoint_get_or_add()` (`radiant_matter.c`) instantiates on first
  sight, and page 84 is decoded on every bound channel, so one frame on a
  heart-rate strap's ID adds Temp/Humidity/Pressure endpoints with stored
  records. Removal exists only for rows of a source at unbind
  (`ant_bridge.cpp`). Without an attacker, replacing a sensor after a
  power cycle orphans its endpoints, and 16 fill the table. Fix: require a
  field to be seen several times before creating an endpoint, and collect
  unclaimed restored endpoints (oldest first when the table is full).
  *Orphan half done 2026-11-24 (wip/s24-matter-ident):* `CreateEndpointForRow()`
  calls `CollectOrphanIfFull()` before it creates: only when BridgeManager has
  no free device slot, it removes the oldest unclaimed restored endpoint
  (`RemoveBridgedDevice` → storage record → `PersistIndexes()`) and creates in
  the freed slot. A row that failed to create keeps `needCreate`, so
  `AnythingDirty()` arms the 1 Hz flush and the collector runs every second
  while a row waits. The device-type-mismatch adoption path now removes the
  stale record at once instead of creating a second endpoint with the same
  UniqueID. Review follow-up: the collector skips an entry whose UniqueID a
  current row would adopt (`RowWouldAdopt()`; none left means nothing is
  collected and the create retries), and adopting an entry, or creating after
  the mismatched ones are retired, retires every other unclaimed record with
  the same UniqueID (`Orphans::NextDuplicate`), which older builds stored on
  the mismatch path. Policy (`Orphans::Needed`/`PickOldest`/`NextDuplicate`)
  is in `bridge_storage_codec.h`, tested in `dongle_thread.matter_storage`.
  *Debounce half done 2026-12-03 (wip/matter-create-debounce):*
  `endpoint_get_or_add()` creates a measured endpoint only on its second
  sighting within 600 s (`create_confirmed()`, 8-slot candidate table, only
  expired candidates evicted); derived outputs exempt; the stale path only looks up;
  `radiant_matter_set_create_after(1)` is the old behaviour. Stops a one-off
  frame, not a persistent transmitter. Not covered: a derived announce caused
  by a stray frame on a bound source (rules-engine input filtering, not this
  table). On-air PASS 2026-12-03 evening, after 44244664 fixed the empty
  bridge (Descriptor list size vs the regenerated `ATTRIBUTE_LARGEST`):
  `archive/benchmarks/2026-12-03-matter-create-debounce/`. **Still open:** the CHIP-side
  wiring in `ant_bridge.cpp` (`RetireRestored()`, the collector and the
  duplicate retirement against BridgeManager) has no native_sim test
  (compile-checked only); an on-air Matter check (fill 16, replace a sensor,
  see the oldest orphan go) is an owner step. A sensor that is merely slow to
  come back after a reboot can lose its endpoint to a new row once the bridge
  is full. An upgrade re-identifies every measured endpoint (env temperature
  and page-84 temperature/humidity/pressure): their old records stay as
  unreachable orphans until the bridge fills. *2026-12-04, closed:* no
  legacy-ID migration. No published image predates the current scheme, so
  only bench boards hold older ids. The scheme is now frozen
  ([ADR 0028](docs/decisions.md#adr-0028)), and
  golden vectors in `tests/matter_storage` fail on any change to it.
- [ ] **Release: a published release can be replaced, and nothing ties a tag to
  master.** The workflow half is done (`overwrite_files: false`,
  `environment: release`, a "Tagged commit is on master" step) and has not been
  confirmed on a tag run. The settings half is *Release settings in the GitHub
  UI* under Owner steps.

## Hardening

- [ ] **Run the native_sim suite under ASan/UBSan, and sweep the ANT page
  decoders with random bytes** (2026-12-13, prompted by WOOT '23 "ESPwn32",
  which injects arbitrary ANT+ frames from a $5 ESP32). Nothing in the repo
  enables `CONFIG_ASAN` or `CONFIG_UBSAN`, so an out-of-bounds read or write
  that doesn't crash passes every test. Only the BLE decoders have a
  random-input sweep (`tests/ble_decode/src/test_decode_robust.c`), and the
  ANT profile decoders, bridge adapters and `radiant_sec*` receive paths have
  none. Spot checks found them bounds-checked (enrol index, compat/sec hold
  windows, lobj segments). The risk is code execution on a USB-attached
  dongle, which could re-enumerate as a keyboard. Step 1: one Cassandra
  twister run with `-x=CONFIG_ASAN=y -x=CONFIG_UBSAN=y`; fix or triage what
  it reports. Step 2: the same LCG sweep pattern over every profile's RX
  decode entry point (all page numbers, random bytes 1-7). Not worth it:
  libFuzzer or OSS-Fuzz infrastructure.

- [ ] **A foreign frame inside one of our transfers skips the transmission-type
  check** (residual of the 2026-11-24 ttype fix). The burst window between
  packets (WAIT_NEXT) now drops another transmission type (b618d20a). A frame
  reaching a transfer in any other non-idle state (`api_sched_rx()`) is still
  unchecked. Known, not worse than before: two channels
  on one dongle tracking sensors that differ only in transmission type share
  RX filters, so the merged window's leader drops the other's frames.
- [ ] **A master's packet-0 retry still passes the opener gate** (rare;
  residual of the 2026-11-24 opener gate). A repeated 0x8A/0xAA (+3.7 ms)
  carries the opener bit and cannot be told apart from the frame alone.
- [ ] **Lock assertions miss most users of the shared AES schedule.**
  `RADIANT_SEC_ASSERT_LOCKED` is absent from `radiant_sec_compat.c` and from
  the primitives that `radiant_profile_command.c`, `radiant_profile_telemetry.c`,
  `radiant_profile_enrol.c` and `radiant_node_ident.c` call, some of which key the schedule
  with the public all-zero key. Fix: assert in `select_key()`
  (`radiant_sec_aes.c`).
- [ ] **`epoch_search()` has no rate limit** (library). One forged beacon or
  Tier I page can cost 65,537 CMACs or KDF+CMACs synchronously
  (`radiant_sec_compat.c`). The first caller must rate-limit it or tie
  it to a user action; say so in 11.3. Likewise cap refused small-order peer
  keys per enrolment window (`radiant_sec_pair.c`; each costs an X25519
  under the port lock), and throttle failures in
  `radiant_profile_private_on_command()` as `radiant_profile_command` does.


## General Items
- Frequency hopping needs more implementation but is currently not done because the need for it isn't clear
- Large object transport also needs more implementation work, but also is holding on clearer use cases
- Update all versions (CI, etc) to latest versions (the Nordic SDK is at v3.4.3), although probably not USB_NEXT yet
- Racquet profile (reuse old device type number) in both RadiANT and BLE
- tire pressure telemetry: ANT+ Tire Pressure `0x30` and the SIG TPMS Service ([future components 5.13](docs/radiant-future-components.md#513-tire-pressure-telemetry-for-existing-head-units))
- some sort of IMU/classifier sensor (ie cornering stats, braking, etc)
- foot pressure and saddle pressure map data
- heating or cooling vests

## Shifting link options to revisit later (owner, 2026-12-15)

The lever link is receiver-initiated (`ri`, docs/radiant-shifting.md section 8): the lever
is closed between presses, hears its gear changer's beacon once per press and answers in
that beacon's reply slot. Some faster or cheaper options were left out on purpose. Revisit
them on these dates; the reasons are not recorded here.

The default link for two parts that both have both radios is BLE (owner, 2026-12-15;
docs/radiant-dual-radio.md section 5.5, [bench record](docs/evidence/bench/2026-12-15-act-link.md)).

The same holds between two gear changers (owner, 2026-12-16;
[bench record](docs/evidence/bench/2026-12-16-act-forward.md)). Expect many parts with RadiANT only,
so the RadiANT command link matters as much.

- [ ] **Before the Phase 1 byte freeze: keep two bikes' RadiANT levers apart.** Two awake 120 Hz gear
  changers on one RF channel collide for tens of seconds and lost 1 % of presses
  ([record](docs/evidence/bench/2026-12-16-two-pairs.md)). More RadiANT-only levers make this more
  common. The [timing offset](docs/radiant-link-review.md#fast-beacons-that-do-not-collide-for-long)
  ended it on the test rig: 0 of 1529 presses lost against 26 of 1530
  ([record](docs/evidence/bench/2026-12-18-fast-beacon-offset.md)). Decided 2026-12-25 to
  adopt; `apps/equipment` and `apps/remote` turn it on since 2026-12-26. The bench with the real gear
  changers and lever is pending: limits and steps in the
  [runbook](docs/evidence/bench/2026-12-26-timing-offset-runbook.md), tool `tools/offset_bench.py`.
- [ ] **A master without the timing offset runs its grid 251 ppm short** at 273 counts, about 2 us a
  slot, on a stick's receive clock
  ([record](docs/evidence/bench/2026-12-18-fast-beacon-offset.md)). 36 ppm of that is arithmetic: the
  period is rounded to 8331 us, with the offset too. The rest seems to come from setting the next slot
  from the last transmit's own time. A channel with the offset does not do that (-11 ppm in the same
  run), so the awake gear changer avoids it. A slave tracks either. At slower rates the same 2 us would be a
  smaller share: under 10 ppm at 4 Hz. Open: find the 2 us for a plain master at 120 Hz.
  On the nRF5340's network core on 2026-12-26 the two rates were 120.0 ppm apart, not 240
  ([runbook, section 8](docs/evidence/bench/2026-12-26-timing-offset-runbook.md)): one whole
  microsecond a slot, against two on the nRF54L15. So look at the whole microseconds between the time a
  transmit asks for and the one it reports (`T_SYNC_CAL_TX_US`). An nRF52840 loses one too, measured the same day.
- [ ] **Still to measure: a RadiANT-only lever with a BLE link between the gear changers.** The rear
  one then runs its 120 Hz beacon beside the BLE link.
- [ ] **Still to measure for the BLE link**: two pairs side by side, charge with a current meter,
  and the time and success of a pairing (once it is built).
- [ ] **A lever can take a gear changer's tag packet for page 48** (simulation, 2026-12-26): it overhears the
  front's answer to the rear, and a tag that begins with `0x30` (1 in 256) reads as a session page. Seen in 1 of 122
  logs; the lever recovered in 0.13 s and the press ran. Find where the lever could tell them apart
  (`rm_link_hear()` in `apps/remote/src/rm_link.c`, not traced yet).
- [ ] **A Bluetooth lever's join has no end of its own** (review of 2026-12-26, read only): a component it is
  bonded with that refuses a join write every time gets it again each tick, as long as the link lasts, and
  the lever listens at every connection event meanwhile. Give the join a limit, as other waits have.
- [ ] **Long presses, small gaps** (review of 2026-12-26): over Bluetooth a press that is taken and is
  *blocked* or *failed* later shows no light, and one answered after its 1 s age shows the failure light
  though it may have run. A lever with `REMOTE_KEEPALIVE_MS` above 150 does not get the rule for holds
  out of standby (actuator section 16.2).
- [ ] **From 2028-11: keep the lever synced after a press.** Track the gear changer's beacon
  at a low rate for a short while after a shift, so the next shift in a burst skips the
  search (about half a beacon period less per press) and the lever can send on any change
  in a beacon-timed slot, then sleep after the acknowledgement.
- [ ] **From 2033-11: a lever-initiated link.** The lever sends at once on a press and repeats
  for a little longer than the gear changer's listen cycle; the gear changer listens in short
  windows instead of beaconing at 120 Hz. Much less gear changer power and air time while
  awake, which also eases a crowded start line. Listening for a clear channel before such a
  repeat train belongs to the same date. Check again before building it: one later item in
  this area may run to about 2035.
- [ ] **From 2033-01: a vibration or motion wake sensor on the gear changer, with sleep after a
  timeout**, if the design chosen before then avoids it.
