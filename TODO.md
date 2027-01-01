# TODO

Open work only. Finished items are removed once they land; what changed is in
[CHANGELOG.md](CHANGELOG.md), and how is in git history and the evidence
records. To find where an item came from, use `git log -S` on an older TODO.md.

Bench rules: one agent on the bench at a time; Python is
`C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe`; run
`. .\scripts\env.ps1 -NcsVersion v3.4.3` before git or west; flash DKs only
with `scripts/flash_sim_jlink.ps1` (never a hand-written J-Link
CommanderScript); never kill ant_sim; Feather flashes are rationed, reflash the
nRF52840 Dongle over DFU.

# Owner steps

Checks and decisions left over from work that has otherwise landed.

## Release

- [ ] **Run `release.yml` by `workflow_dispatch` before the next tag.** It is the
  first real Linux run of the pinned nrfutil bootstrap, the hash-locked Matter
  gate install, the shipping manifest (`release/shipping.toml`), the security
  size report and `ship-xiao-matter` (factory-data and signing tools, whose lock
  `.github/matter-release-requirements.txt` is untested on a runner; no secret
  is needed, [ADR 0027](docs/decisions.md#adr-0027)). Only a tag exercises
  `publish` and `scripts/check_release_artifacts.py`. Known residual: a
  compromised build row can still upload an image with a matching sum.
- [ ] **Release settings in the GitHub UI.** The first tag run creates the
  `release` environment *unprotected*. Confirm a required reviewer, a
  `v*`-tags-only deployment rule, immutable releases, and a `v*` tag ruleset
  restricting creation, updates and deletion. The in-workflow checks
  (`verify-tag`, the tag re-check in `publish`, "Tagged commit is on master",
  `overwrite_files: false`) run from the tagged commit and are not yet
  confirmed on a tag run, so the ruleset and reviewer are the real control.
  Then run `gh attestation verify <image> -R winedarksea/RadiANT --signer-workflow winedarksea/RadiANT/.github/workflows/release.yml --source-ref refs/tags/<its tag>`
  on a published image: it must pass. The same with an older tag in
  `--source-ref` must reject it; if not, fix `SECURITY.md`'s documented check.
- [ ] **Release notes.** `publish` takes the body from the version's section of
  `CHANGELOG.md` (`scripts/changelog_section.py`). Read the dispatch run's
  `release-notes` step summary, and date the heading in the tagging commit.
- [ ] **Know what the zero-cost check cannot see.** `treadmill` and `smart_trainer`
  grew by 2 KB of RAM on purpose (work queue stack), and both, the dongle and its
  security build by 148 B of flash (sensor search). The job compares with the
  merge base, so on `master` it compares the image with itself and passes.

## Before v1.4.0 and hand checks

- [ ] **Thread dongle bench test with ADR 0021 decisions 14 and 15** (needs the
  Linux machine's border router). Must pass before v1.4.0 is tagged (owner
  ruling 99). Ready to run: [runbook](docs/evidence/bench/2026-12-31-thread-dongle-runbook.md).
- [ ] **PB-03F trainers** (ANT+ and Bluetooth), not tested
  ([record](docs/evidence/bench/2026-12-30-pb03f-trainers.md)): an hour with the images as
  merged (they ran 11 minutes each); an Edge, a phone and Zwift; each image from flash with a power-on; range; commands while two lights
  send at the same moment (a Garmin stick then held one message and refused the
  rest, not explained); an exact reading of the Bluetooth answer time, which needs a
  radio tester.

## Bike lights and the small chips, after v1.4.0

- [ ] **Rider sync, not tested**
  ([record](docs/evidence/bench/2026-12-29-rider-sync.md)): two nRF lights, an
  nRF54, an Edge with synced lights, range, more than three riders, the battery
  cost, and a capture of the PB-03F image without a console (seen by eye only).
- [ ] **CH572 light: late and missed slots with rider sync** (accepted for v1.4.0,
  0.04 % of frames not sent). The likely cause, not confirmed, is
  `CONFIG_RADIANT_MASTER_LATE_WRITE` booking a slot with interrupts off.
- [ ] **Late joins:** with sync, 3 of 69 lights (the PB-03F each time) joined over 2 s
  late and 1 start of 24 formed no network; without sync 2 of 72 and none. Too few
  to say whether sync is the cause.
- [ ] **PB-03F as a main light:** one skipped slot can still make the others hold a
  flash for 125 ms, because `CONFIG_RADIANT_MASTER_LATE_WRITE` is off there to save
  stack.
- [ ] **Hands-on checks that were cut short**
  ([record](docs/evidence/bench/2026-12-30-hands-on.md)): 5 min dark on a charger
  and repeats of off and wake there, counted presses on the PB-03F, a refused
  pairing after the 60 s time-out, current in off mode, a real button on the
  CH572, a second board of either chip.
- [ ] **CH572 modulation index, 0.3125 against 0.5:** not measured. It needs a link
  that loses 10-30 %, and the desk would not give one
  ([pilots](docs/evidence/bench/2026-12-29-lights.md#ch572-modulation-ab-not-done)).
  The default stays 0.3125.
- [ ] **Simulated trainer: from resistance to target power.** In a Python port of the
  integer model, 30 % resistance and then a 100-300 W target stops the rider, then
  peaks near 1,000 W and settles after 30 to 35 s. Not run in the C tests or on a
  board. The change to the brake model waits until after v1.4.0 (owner).
- [ ] **Work queue check: what it does not judge** (`scripts/check_workq_stack.py`):
  OpenThread's own queue (6 KB), and a work item inside a struct set up with
  `Z_WORK_INITIALIZER`. Its 1 KB for a call into closed code is an assumption.

## Matter and hardware checks

- [ ] **Matter in Apple Home and Home Assistant.** Multi-admin the bridge into
  both (commissioning window from the Bluefin controller). Confirm a sleeping
  sensor shows idle, not "No Response", and that "ANT+ Discovery" appears as a
  switch or outlet and pairs a sensor.
- [ ] **XIAO: a Matter image with no log backend does not come up**
  ([record](archive/benchmarks/2026-12-12-xiao-matter/README.md#6-coexistence-coex)).
  `bench_xiao_wire.conf` on the release row (no console, no log backend) seems
  to reboot-loop; adding RTT boots it. Bench-only, but unexplained. Either
  `CONFIG_LOG=y` with no backend, or the RAM layout shifting by
  `.rtt_buff_data`: a `CONFIG_LOG=n` build tells them apart, or capture the
  fault (`CONFIG_RESET_ON_FATAL_ERROR=n` and a halt, or pyOCD). Needs the board.
- [ ] **XIAO: up to 6 self channels build; not on air** (owner: defaults stay at
  3 or below). `apps/dongle_thread/matter_lm20.conf` (6 channels, 48 endpoints)
  builds (RAM 270,164 B of 511 KB) and is in no build row. A sitting with more
  than 3 self channels (STALE burst, no ring drops) before any row ships it.
  8 channels would change every bridge's CAPABILITIES reply (not taken).
- [ ] **Matter onboarding: what is left**
  ([L15 run](docs/evidence/matter/hardware-bringup.md#nrf54l15-dk-first-time-matter-onboarding),
  [XIAO](archive/benchmarks/2026-12-12-xiao-matter/README.md)):
  1. Wear the strap, press `sw0`, read `Reachable` and occupancy over CASE.
  2. Repeat the L15 reattach check with a real power removal.
  3. Optional, for a macOS commissioner: install Apple's "Bluetooth Central
     Matter Client Developer Mode" profile (macOS rejects `FFF6` writes
     without it).
- [ ] **Matter/ANT+ coexistence with an attached Thread peer.** ANT-only /
  Matter / ANT-only with a fixed transmitter: idle Thread, commissioning,
  subscriptions; loss, jitter, MPSL gate counters. A short A/B/A found attached
  idle Matter equal to ANT-only and a live subscription about +0.45 pp loss
  (`archive/benchmarks/2026-12-05-matter-coex/`, `docs/radiant-bridge.md` §7.4).
  Open: commissioning, and a subscription carrying changing values.
- [ ] **Re-take the Thread coexistence gate arms on current images** (bench).
  The `docs/radiant-bridge.md` §7.4 MED/SED pass predates the pinned self
  channels and today's `bridge.conf`, and used `ant_sim.py` on a dongle, which
  `baseline.schema.json` refuses. Re-take MED, SED and control with `apps/sim`
  as master once the A-leg repeat spread is within `repeat_a_max_delta_pp`
  (0.35 pp); add an MQTT-bridge arm (`bridge.conf`, TCP). Record:
  `docs/evidence/bridge/coexistence.md` §7.4.3.
- [ ] **Feather Matter firmware budget.** If UF2 Feather support is wanted, add
  a board build with a recovery path and startup diagnostics, and measure stack
  and heap peaks during cold commissioning and subscriptions. The
  [bench image](docs/evidence/matter/hardware-bringup.md#bench-image-and-diagnostic-sequence)
  used reduced logging and profiles.
- [ ] **Matter endpoint ids, on an L15 Matter image:**
  1. Bind 3 sensors, unbind the newest, reboot, bind one: new id. The core
     property passed with 2 bindings (`archive/benchmarks/2026-12-05-matter-ep-freeze/`).
     Open: 3 bindings (needs 3 self channels or no ambient trainer), and an
     upgrade boot from a store without `br/brd_ep_hw`.
  2. Provider slots: a debug image whose `StoreEndpointHighWater()` fails for
     the first ~30 s; leave one sensor pending through more than
     `CONFIG_BRIDGE_MAX_BRIDGED_DEVICES_NUMBER` failed retries, then let writes
     succeed: it binds, and as many more as the quota allows.
  3. Storage-fault boot (`bench_ep_hw.conf`): passed 2026-12-05. Nit: deferral
     logs `AddBridgedDevices failed` at ERR once a second per field.
  4. FE-C label persistence: the `ant_bridge.cpp` wiring (seeding, flush
     decision) is untestable on native_sim.
  5. Endpoints keyed by field type: a bound environment sensor gets one
     temperature endpoint and no WORN.
- [ ] **Matter store check on the L15.** Flash a v1.3 Matter image over the
  existing bridge store: a restore is logged, with no "store left untouched"
  error and no initialisation. Then boot `bench_ep_hw.conf` on an empty store:
  "BENCH: br/brd_ep_hw overwritten" and no refusal.
- [ ] **Refused bridge store: fault mode 2 to its end.** The first start with a
  refused store passed on the nRF54L15
  ([record](docs/evidence/bench/2026-12-27-side-work.md)). Commission, reboot and
  flash without the fault needs the Matter bench on the Linux machine
  ([bench record](archive/benchmarks/2026-12-09-matter-br-clear/README.md)).
- [ ] **Zwift shim key redaction end to end.** Run `ant_zwift_visible.py --dll`
  against the redacting shim at log level 2 (masking is level 2; the
  2026-11-24 rides logged level 1 only).
- [ ] **Treadmill machine range on a real deck.** FE-C page 51 grade clamps to
  `TREADMILL_MIN/MAX_INCLINE_DECI` and page 71 answers PASS; an out-of-range
  FTMS incline/speed is refused.
- [ ] **Bridge long press: not yet run.** A fifth press in one window being
  refused, and proximity search failing closed with no RSSI.
- [ ] **FTMS records on air.** Cross trainer, climber and rower records are
  host-tested only; no app sends them and no phone or head unit has read them.
- [ ] **OpenOCD path of `scripts/flash_ti.ps1` on a board** (stubs only so far;
  OpenOCD cannot scan the LaunchXL's chain).
- [ ] **nRF52840 erratum 191 (long-range mode)** has its workaround but has not
  run on air: no USB-reflashable image of ours uses the coded PHY.
- [ ] **XIAO Matter update: power cut** during download and during swap, and the
  **20 s factory-reset hold** on the board
  ([skipped by owner](archive/benchmarks/2026-12-12-xiao-matter/README.md#5-ota-130--131-pass-interrupted-ota-skipped-owner-12-13)).
- [ ] **udev rule with a dongle.** `host/linux/70-radiant-ant.rules` passes
  `udevadm verify`; never tried with a dongle plugged in.
- [ ] **Nordic report on MPSL assert 69:108.** Draft in
  `archive/benchmarks/2026-11-15-assert-69108/nordic-report-draft.md`; posting is
  your call (DevZone thread 128550 reports the same from Nordic's ESB code).
- [ ] **Hardware test round on a Mac.**
- [ ] **The CH572 loader updater** (`radiant/port/ch572/loader_update`), after
  five failed writes, says "do not reset" but resets itself on a 1200 baud touch
  or after 20 s without a USB host, and then needs the DOWNLOAD button. It
  should go on trying (by reading; needs the board).

# Matter bridge

- [ ] **Bench checks for the reachability change and Discovery switch.** The
  switch passed on the nRF54L15 DK (`l15_commission.py switch-test`). By hand:
  a `sw0` press reports OnOff true then false; pair the HR strap through the
  switch; take it off (Reachable true, Occupancy 0 about 2 s after STALE);
  reboot with it off (Reachable true, Occupancy 0, measured values null); a
  long-press unbind removes the endpoints. `l15_commission.py subscribe` covers
  the attributes.
- [ ] **Kept-record corner cases after a failed Matter list write** (needs
  writes to keep failing for the whole boot; not seen on hardware). (1) A new
  device reusing the slot restores at the old list position, so `PickOldest` may
  collect it first. (2) A purge retirement then a same-boot rebind lists two
  records with one UniqueID; `RetireDuplicates` keeps the older, so the endpoint
  id changes at the next boot. A kept record that a later write unlists stays in
  flash until its slot is reused.
- [ ] **Bridge crash record: not on a board.** Provoke each kind with
  `bench_crash.conf`: the next boot logs "restarted after a fault", and on Matter
  chip-tool reads SoftwareFault. `apps/dongle` and `apps/dongle_ti` keep no
  record; the MQTT bridge only logs it.

# Equipment Component Service

Bench steps: [the runbook](docs/evidence/bench/2026-12-19-ecomp-runbook.md).

- [ ] **Strap #11625 with the watch**, the last step of the side work sitting
  ([runbook](docs/evidence/bench/2026-12-27-side-work-runbook.md) section 4): 6
  minutes worn, with a watch or head unit asking it for data. Only #11625 has
  shown the fault.
- [ ] **Rear gear changer beside heavy Bluetooth** (simulation only). Left: an
  unacknowledged answer has one slot in 30 for its second try; a forward burst
  refused at the call leaves `flight` set until the next one (`eq_fwd_primary`);
  with Bluetooth on 3.5 ms of every 23, about 70 % of the rear's own front
  presses had not reached the front after 1 s (old code too). First measure on
  boards how much time a real phone or lever takes.
- [ ] **Bluetooth lever: what its first-press run did not cover**
  ([record](docs/evidence/bench/2026-12-30-first-press.md#6-not-tested)). None of
  200 first presses was lost. Left: a second lever while one is linked, whose link
  events may cut into the 7.5 ms scan window; a phone connected at the same time;
  the first press after a lever's restart (1 of 6 lost, not counted); the current,
  on a meter; and with `CONFIG_BT_PRIVACY` on, why the gear changer did not find
  the lever after pairing until it was restarted.
- [ ] **Small gaps around the fallback and Maintain** (by reading).
  1. *At fallback* stays reported under a critical battery when a passive post
     is stopped part way, when a maker's *keep* stop policy stops the move, and
     when an aero lock takes the element elsewhere.
  2. Suspension: a command repeating the fallback setting is still stopped by a
     degrading fault.
  3. Tire: a `HOLD` after a failed top-up gives Maintain a setpoint, but page 1
     says *target set* 0.
  4. The 2026-12-27 changes to teach, fallback, a rider's `STOP` and Maintain ran
     in host tests only.
  5. A powered dropper with a position sensor that stalls going to its safe
     position under a critical battery stays *executing*: no execution limit, so
     `STOP`, `HOLD`, `LOCK`, `RELEASE` and its fault do not end it (without a
     sensor it completes by dead reckoning). The library has no jam input, so a
     maker's jam detection must cut the motor, unless its
     `radiant_act_motion_policy` says no.
- [ ] **Finish the bench sitting, blocks B0-B9.** B0 to B8 have records; only B4
  met all its limits.
  - **B0, partly:** idle 120 Hz MPSL master passed its 90 % limit (93.9 % of
    direct, [record](docs/evidence/bench/2026-12-20-mpsl-120hz-master.md)). Open:
    burst arms, and the master with a Bluetooth link up (missed with a PC at
    latency 0, 80.3 %,
    [record](docs/evidence/bench/2026-12-20-mpsl-120hz-connected.md)).
  - **B8, steps 1-3 done** ([12-23](docs/evidence/bench/2026-12-23-ecomp-forwarding.md),
    [2](docs/evidence/bench/2026-12-23-ecomp-regroup.md),
    [3](docs/evidence/bench/2026-12-23-ecomp-reset.md),
    [12-24](docs/evidence/bench/2026-12-24-ecomp-buttons.md)). Open: step 2's
    press-to-acknowledgement time at the rear, step 4's 200 presses with the
    Bluetooth lever (it pairs and shifts, 10 of 10), and step 5, two bikes with
    the timing offset
    ([one beside another changer ran](docs/evidence/bench/2026-12-26-timing-offset-runbook.md)).
  - **A press out of standby lost behind the rear's Shifting beacon: changed
    2026-12-26, bench open**
    ([shifting 5.1.1](docs/radiant-shifting.md#511-a-member-that-beacons-and-follows-its-own-slots)).
    Simulation: 89 to 0 of 11394 lost beside Bluetooth, 31 to 0 without. Not
    examined: a front without Bluetooth listened 0.5 s longer as it first
    joined, and the `0x22` beacon now moves once at the start of a run with no
    sleeping. Connection intervals of 12.5 ms and less are open. Bench: 200
    presses from standby with and without `shifting_leader.conf`, and a display
    on each `0x22` beacon.
  - **B1-B7:** [record](docs/evidence/bench/2026-12-20-ecomp.md). The raw files
    are untracked in `C:\wt_ecimg\archive\benchmarks\2026-12-20-ecomp\`: **do not
    delete that worktree**. To run again on one hashed image: B1 steps 2, 3, 4, 6,
    7 (dongle and phone pairing, a repeat answered and not rerun, two radios, a
    removed bond); B2 step 2 (show the light braking); B3 steps 1-3 (automation
    deploy, the 36 and 15 km/h check, `unlock` after power cycle); B5 steps 1-3
    (following heart rate seen in one run of nine, a refusal during override,
    time the 30 s); B6 steps 1 and 3 (missed attempts, the phone); B7 steps 1 and
    3 (shock off with the other two present, latency while a phone writes).
    Check that stored strength history over BLE (RACP) is refused without a bond
    (one log leaves it open). The third 12-23 record has part of the kinds'
    behaviour (dropper and shock with a silent or removed controller).
  - **B9, open.** Only a 60 s baseline with one component, without a record.

  Images: `.\scripts\build_all.ps1 -Only "ec_*"` on the final master (in
  `build\ecomp_<sha>\`). Results: `docs/evidence/bench/<date>-ecomp.md`, raw in
  `archive/benchmarks/<date>-ecomp/`.
- [ ] **Bench prerequisites not settled.** B9 asks for all eight kinds at once
  but there are three component boards; the runbook runs three kinds and the
  simulator. The MQTT broker is only on Bluefin's network.
- [ ] **Scenario traces through the C core on both radios.** The
  `tests/vectors/ecomp/traces/` traces run in the Python model
  (`tools/ec_trace_runner.py`); some C suites replay their kind's by hand.
  Missing: (1) a recorder in `ec_trace_runner.Runner` writing each trace as a
  transcript header, (2) a C replayer per suite driving `radiant_act_core`
  through the page path and `radiant_ble_ecomp_core` through GATT, comparing
  outcomes and bytes, with the `tools/ec_reference.py` plants as transcript ops,
  (3) a wider cross-check than outcomes plus page 1 (heard pages, Data and notify
  values, group outcomes), (4) a BLE corpus for the brake, (5) a CI `--check`.

# MPSL

- [ ] **Second master starving the first's back channel: fixed, passed on air**
  ([record](docs/evidence/bench/2026-12-26-two-masters-ble.md), ADR 0024
  decision 6). Left: running dynamics lose 1.2 points more with Bluetooth before
  the fix and 1.4-1.5 with it, over the limit, about what BLE advertising takes:
  accept, or advertise less often. ADR 0021 decision 19 (a second master
  26.6-27.05 ms behind) is not on air; only an application offset gets there.
- [ ] **Multi-packet bursts on MPSL builds.** Implemented (default n:
  `CONFIG_RADIANT_GATE_MPSL_EXTEND`, `..._ADAPTIVE_LEAD`, `..._TX_GROW`,
  `CONFIG_RADIANT_SCHED_HELD_RESERVE`,
  `CONFIG_RADIANT_TRANSFER_BURST_ACK_RESERVE`), **pending bench B0**; then remove
  this item and record it in the CHANGELOG. `apps/equipment/dual.conf` and
  `apps/dongle_thread/ecomp.conf` turn EXTEND (and for standby-grid kinds
  ADAPTIVE_LEAD) on until then (owner ruling 21); if B0 fails, take them out and
  run the sitting on the direct set (runbook).
  B0 must measure bursts both ways (`ant_ack_pair.py` against the Garmin master
  and the stick, 100 each, against a direct control) and a 120 Hz master's slot
  rate with the adaptive lead; and, with the shipped image, peripheral latency 3
  at 15 ms (owner ruling 2026-12-20,
  `CONFIG_BT_PERIPHERAL_PREF_LATENCY`, about 114 slots/s in the `eq link` arm;
  PPCP and the host's 5 s update, PC central and a phone). Still to run: the
  inbound burst arm in a quieter room (the direct control scored 74-96). Without
  the options, bursts and retries fail with NO_ACK: the follow-on falls outside
  the fixed grant (`archive/benchmarks/2026-11-13-inbound-burst-gaps/`).
- [ ] **Bursts to an MPSL dongle fail while it tracks a sensor.** Found 2026-12-31 on the
  nRF54L15 DK, Thread image with `CONFIG_RADIANT_GATE_MPSL_EXTEND` (`ecomp.conf`), a
  Garmin stick at 4 Hz as the master: with one pinned heart-rate strap (period 8070)
  beside the link 2 of 61 two-packet bursts got through, without it 43 of 45 and 50 of
  51. The first packet is heard, and the log counts the transfer under `radio`. At every
  phase, so it is not the two slots meeting. Before decision 14 (`02123d1a`) the same: 1 of
  66 against 52 of 61. Single messages get through. The dongle's own bursts are refused
  meanwhile. No released image has the option. Start at the grant extension refused or
  cut short by the other channel's booking. Runbook:
  [Thread dongle](docs/evidence/bench/2026-12-31-thread-dongle-runbook.md).
- [ ] **Scan airtime under tracking, and the MPSL Dongle's FE-C collapse** (one
  sitting; ADR 0022 follow-up). With 3 pinned channels the gate's scan heard 3
  frames in 3.66 s (`zwift-20261115-214722`), likely the arm lead. On that ride
  the nRF52840 Dongle completed 20 of 222 FE-C commands against the Pro Micro's
  181/213 and 174/200 (Kicker 8 dB weaker there; board and placement
  confounded). Method: PCA10059 on the Pro Micro's port and position, gate on
  Kicker RSSI near -67 dBm, A/B direct against `gate.conf`:
  `ant_scan_rate.py --track`, power loss, FE-C reacquire time, "heard, no ACK".
- [ ] **Leftovers from the 69:108 acceptance.** Master-originated acked data on
  the gate image 58/60 twice against 60/60 (not attributed). 2 h Thread leg: DUT
  ch0 loss 1.87 % against the Garmin's 1.43 %; child's age read 210 s of 240 s.
- [ ] **Gate hazards found by review, not observed.** In-grant `gate_acquire()`
  returns GATE_GRANTED unmasked, so a TIMER0 backstop END can leave
  `program_ed()` enabling RXREADY (ED scan only) or `program_rx()` writing to a
  radio no longer ours. A TIMER0 COMPARE0 firing while a RADIO signal returns END
  can leave TIMER10 pending (not cleared: MPSL uses it). Latched RADIO `EVENTS_*`
  are left set at hand-back (unknown beside the SoftDevice Controller).
- [ ] **No retained record of an MPSL assert across reboot.** `diag_flash_log.c`
  is not in `apps/dongle_thread`, and flash writes from assert context are
  unsafe under MPSL. Proposed: a `__noinit` RAM record. Shipping images reboot on
  a fatal error; `thread.conf`/`thread_sed.conf` halt.

# Bursts and acknowledged transfers

Multi-packet bursts are lower priority. They must not noticeably degrade primary
work such as receiving a heart rate strap.

- [ ] **An 0x8A from a Garmin master sometimes gets no answer** (1/20 at normal
  power, three in a row in the lossy leg, sniffer heard it). A Garmin master
  does not retry a slot-opening 0x8A, so our ACK repeats after a lost opener ACK
  are wasted (5 x 3.1 ms).
- [ ] **0xAA from a master.** No non-RadiANT slave's 0xAA reply offset is
  recorded. In the fixed leg our slave counted rx_fail 8 and one go_to_search on
  broadcasts (control 2 and 0); not investigated.
- [ ] **Advanced burst: 16/24-byte packets are not on air** (capabilities report
  8; host blocks of 16/24 are fragmented). Unknown whether a real peer sends
  16/24 we cannot receive. Also: `api_adv_burst[10]` (retry extension) is stored
  and never read, and stall count/retry defaults differ (sdk-ant: stall 3210).
- [ ] **A burst on an open slave channel is untested.**
- [ ] **Slave burst opener uses the nominal period** (low, not planned): shifted
  by the master's clock error (+7.6 us against the L15 with low power, inside the
  window). Fix if needed: predict with the drift-tracked period.

# Scheduler and core timing

- [ ] **TI: `pass()` length at 9 tracked channels** (492 us worst, 19-26 us arm
  slack, ~0.3 % late opens). Rejected: `RF_scheduleCmd` outside the lock (the
  cc26xx arm path relies on it). Not taken: done callbacks after the unlock
  (changes order on every backend, no test models masking).
  `archive/benchmarks/2026-11-16-ti-cmd-stall/isr_blocker/README.md`; its "85 us
  arm" and "143 us callbacks" cannot be re-derived from `raw/summary.json`.
- [ ] **A carrier acquiring while other channels search loses frame 1** (low,
  about 2 % of acquisitions, unverified under X_AUTH). Candidate: hand the sweep
  to another searching channel's slot without a gap; needs scan and sweep bench
  checks (no ztest reproduces sweep contention).
- [ ] **A foreign slave's request rounds may deafen a pinned slave for 8 slots**
  (low; mechanism unknown). HR #11625 in `captures/zwift-20261125-212555.pcap`:
  ch3 went to search 12 times in 250 s, exactly 8 misses at -52..-60 dBm, gaps in
  multiples of 10.86 s. Suspect: the watch's 0xA2 rounds 2.25 ms after the
  strap's frame (`archive/captures/radio/2026-11-25-legacy-hrm-sniff.log`).
  Ruled out: re-anchor on a non-opener, ACK/deliver of 0xA2, slot crossings,
  pending FE-C acks. Leads: `radiant_transfer_on_data()` returns before posting
  when there is no broadcast buffer (check `rx_on_data`, `no_broadcast`); 8
  misses then recovery reads like state that go-to-search resets. Next: a ride
  with the watch's HR sensor off; then a bench repro (pinned slave plus a second
  slave sending acked data every 10 s), or an `api` ztest feeding opener + 0xA2
  at +2250 us.
- [ ] **Does the merge reach remove the ~2 s dropouts?** (ADR 0016) Not yet
  discriminated on air.
- [ ] **Should `SLIP_GUARD_RUN` be 8?** (ADR 0019) Needs a controlled-level run.
- [ ] **A light's `flash_timing` steady check** (`check_steady`) lets a "steady"
  input be dark for up to ~1 s at the capture's start.

# TI (CC26xx)

- [ ] **Possible: the first Zwift probe of the XDS110 auxiliary port stalls the
  LaunchXL** (low; two failed rides on a loaded host, unconfirmed; COM10 read
  115190 baud and SET_LINE_CODING completed 100 ms late). If it recurs: reset
  the XDS110 and ride on an idle host; workaround, open COM10 once at 115200
  before Zwift, or disable it.
- [ ] **Pro Micro -> TI link loses 8-13 %** (others 0.25-4 %), unexplained; not
  RX buffering or the masked pass
  (`archive/benchmarks/2026-11-16-b4-pair/gate_extra/`).
- [ ] **`FS_SETTLE_US` (250) is unmeasured.**
- [ ] **A frame in flight when `0xF1` lands:** sniff whether it completes on the
  CC2652 (L15 promiscuous rig).
- [ ] **DENIED vs ABORTED is judged at callback time**, not abort time (known
  limit).
- [ ] **CC26xx coexistence arm 4 against a live 802.15.4 peer** (ADR 0015);
  arms 2 and 3 ran on hardware.

# Receiver sensitivity against the Garmin

- [ ] **Does a RadiANT receiver need more signal than the Garmin?** Compare with
  `tools/ant_sens.py` at equal input; goal: as sensitive or better. Includes the
  weak-signal residual after SLIP_GUARD (ADR 0019). The Garmin's `0x60` level 4
  is its weakest, not +4 dBm; use 3 for 0 dBm.

# FE-C coverage

- [ ] **Never run on air with `apps/trainer`.** 0x30-0x32 and page 70/71 ran
  against `port/trainer` ([record](docs/evidence/bench/2026-12-25-ch572.md)).
  Still not: `apps/trainer` itself, acked replies from the master, Zwift against
  the sim over ANT+, a commercial trainer's page 71.

# Security

- [ ] **Medium: an unpaired BLE central can end a provenance session.** The
  experimental smart-trainer service admits writes from the selected connection
  without authenticating the peer; invalid controls count against the session's
  failure budget. Bind BLE control to an authorized peer, keep the budget
  isolated from unauthorized (re)connects, and check both directions.
  [GATT](apps/smart_trainer/src/trainer_prov_ble.c),
  [dispatch](radiant/src/radiant_sec_provenance.c),
  [accounting](radiant/src/radiant_sec_prov_session.c).

## Earlier open items

- [ ] **Two live channels under one root and device number** (v2 protocol change;
  refused today; needs device type in the key derivation or nonce). A spread-MAC
  and a compat channel under one root and number are judged safe (different MAC
  domains, compat has no `K_enc`); re-check if a MAC input format changes.
- [ ] **Align clear runs to MAC windows** (design, deferred). Every window with
  a clear slot (descriptor, page 80/81) and the one before it are unverified
  (`docs/radiant-security.md` 3.2). The fix breaks the 121-message cadence,
  spends padding (~6 % at W=8), couples profile_sched to sec, is broken by
  MPSL-denied slots and cannot be enforced on host-driven masters. Fails safe.
- [ ] **Compat `set_key` releases the context when a re-import fails after the
  old root is destroyed** (fail-closed by reading). Test when a PSA backend lands.
- [ ] **Escape binding labels in MQTT discovery JSON before any path sets one**
  (not reachable today). Add a bounded JSON string encoder in
  `compose_discovery()` (`mqtt_sink.c`) and a parser round-trip test first.

## Device provenance follow-ups

Rulings R1-R179 are written into `docs/radiant-provenance-spec.md` §12.
Reproducers for the phase B items are in the audit report (outside the repo).

### Owner notes

- [ ] **Default-on is provisional** in `apps/trainer`, `apps/power_meter` and
  `apps/smart_trainer`, with hardware timing and flash budgets provisional
  ([decision](docs/decisions.md#adr-0026)).
- [ ] **Does provenance cut the power data rate too low?** (owner concern.) No
  verifier: it sends nothing. With one, computed (spec 12.3.14): a session at
  T = 16 s takes 1.6 % airtime; a statement, close or certificate transfer up to
  24 % on Bicycle Power (worst power-page gap 0.749 s) and 18.5 % of FE-C slot 3;
  densification about 7.2 % for 40 s around gun and finish. Unmeasured at a
  separate receiver: power page rate, loss and latency in a session and during a
  transfer. Levers: transfer share (C1, C2), T, densification span.

### Residue still open

- [ ] **A power cycle in the last minute before the gun, or in the race, can
  cost eligibility** (R185: no terminal notice, so the server reopens only at the
  old session's idle end, up to ~315 s; eligible 55 s before the gun, not 52 s).
  Closing it needs an earlier reopen trigger.
- [ ] **The relay can postpone finality through the uncapped `rt_us`** (low;
  probes p88, p88b).
- [ ] **A replayed genuine close of another session ends a pending fetch** (low,
  denial).
- [ ] **A no-gun ride skips R154 coverage** (and R166's interval and straddle
  bounds) (low; R121).
- [ ] **An up-link stall starting exactly at the finish window's start loses the
  stalled checkpoints** (honest cost, stays eligible with a 52 s straddle).
- [ ] **A short burst inflated in the last 4 s before the finish keeps SPV with
  +0.4 to +0.9 kJ** (low, once per ride).
- [ ] R88, verifier side.
- [ ] `revoked` in the receipt is keyed by key fingerprint.
- [ ] The hold charge (R164, R170) and its offset.
- [ ] The scored feed's accumulated horizon (R160) is not checked: document it.
- [ ] Device: PSA key re-import after a wipe on NOT_SUPPORTED.
- [ ] R181 residual: a genuine certificate refused for any reason, injected
  while the pen fetch runs, delays the entrant by the 60 s R98 re-probe each time;
  repeated, it can keep the entrant out (floods bounded at 8 chain checks per
  window, R182).
- [ ] R183 residuals: `cert_checks_per_fetch` resets with each forged opening
  statement (own relay only); a holder of a revoked device's private key can make
  a sticky refusal on a victim's first open.
- [ ] OPEN: a 900 W sprint from the gun on a 4-6 s up-link delay is a start
  straddle mismatch, not eligible (expectedFailure in
  `tools/test_ant_race_audit.py`, `R183HonestLateJoiner`).
- [ ] R179 residual at the gun: up to +18.7 kJ imported into a 32 s straddle
  (900 W in the pen), inside R140's bound; with relay delay +19.3 kJ with SPV
  kept at 2.2 s delay, eligible-only +20.9 kJ at 6 s.

### Pass 2 SPV rules (R158-R173)

- [ ] Race-server test fixture: make tampers accumulated-aware, so attacks are
  tested under each class's scoring method.
- [ ] Reference scorer: a live feed has no finish-time input (`--finish-ms`
  covers recorded rides); without `Scorer.finish_line()` the 20 s horizon spans
  the finish.
- [ ] R161 needs the platform's scheduled gun and expected finish
  (`RaceConfig.scheduled_gun_us`, `expected_finish_us`); only the simulator sets
  them, else no densification.

### Race server and tools

- [ ] Localhost/loopback NIT in the race server.
- [ ] R138 segments shorter than 2T.
- [ ] Policy note on the absolute coverage threshold.
- [ ] Test gaps: X4 (refetch pacing), X7 (certain-side placement).
- [ ] The cM14 equivalence depends on `CLOSE_HOLD_US == IDLE_S`; assert it or
  stop relying on it.
- [ ] Case 2 (spec): P_event from overlapping 0 W intervals gives about 0 J
  allowance after a power drop at T = 8 / 2, an honest mismatch (SPV only); at
  u = 4 s R92 gives mismatch rather than "resolution not met".
- [ ] Case 8 (spec): on 0x0B the scorer holds about 25 % of samples, so
  inflation reads "held-value over-credit" rather than "mismatch". Say so in the
  spec.
- [ ] Cases 4 and 27: no per-epoch transition list in the receipt.
- [ ] Case 21: 5 s/15 s ranges at T = 16 (document). Case 25: no "effort not
  verified" row for a not-covered start effort. Case 6: only the wider-limit ride
  shows dev_norm. Case 26: a sub-tick excursion shows only in the close.
- [ ] Scorer: accumulated mode asserts on a page after `finish()`; one channel
  per rider in the simulator.

### Device session layer, measurement glue, statements

- [ ] Stale "keepalive" wording in comments and Kconfig help.
- [ ] Port contract docs in `radiant_sec_provenance.h`.
- [ ] The start notice can be lost before a close (R132).
- [ ] The verifier must order T-change notices by counter.
- [ ] Prefetch lock on idle.
- [ ] Vouch floor: refuse bit 2.
- [ ] Claimed-this-step flag.
- [ ] No test pins the apps' provenance config.
- [ ] The Python model's `_counter_for_signature` loops on any number of
  failures (R83); the generator should reject fails > 1.
- [ ] Test the EINVAL → MALFORMED open branch.
- [ ] `prov_selftest` is not built in CI.
- [ ] Frozen-vs-frozen failure strings.

### Treadmill and images

- [ ] release.yml: an allow-list of linked `shell_cmd_*` symbols per provenance
  image.
- [ ] Treadmill Kconfig: conditional shell defaults, as trainer and power meter.
- [ ] SDM sibling channel for the treadmill (milestone 2; R149).
- [ ] **FTMS Reset follow-ups:** the stop hook is tried only on -ENOTSUP from
  set_speed, not other refusals; Reset levels from the target, so a deck raised
  at the console is not levelled.

### Weight scale, milestone 2 (apps/scale, class 4)

[Bench 2026-12-01](docs/evidence/scale-bench-results-20261201.md) passed the
over-air certificate and statement. Open:

- [ ] Stock head-unit check: untestable (Edge 1040, Forerunner 965 and Garmin
  Connect no longer offer an ANT+ weight scale search). Retry with an older unit.
- [ ] Bench at a second loss level (the runs needed 1-4 RESENDs and never ran
  past the 30 s wake hold).
- [ ] Compare the profile with a real ANT+ scale. A Garmin Index S2 was not
  heard on ANT (docs/evidence/index-s2-scale-20261230.md). Needs an older scale
  that is sold as ANT+.

# Backends: shared HAL contract layer

Refactor (~200-300 lines): small pure helpers both backends call; register access
stays in the backends. Leave apart: TI arbitration vs the MPSL gate,
`radiant_rx_torn`, power and idle code, RSSI conversion, filter and address
programming.

- [ ] Request validation with one set of error codes, and `op_id_next()`. nRF
  `rx_arm` skips TI's `radiant_rx_filters_separable()` check (dead on nRF today).
  Owner call: add a HAL error-table row (ENOTSUP), then the nRF call, ahead of
  `gate_acquire()`.
- [ ] Terminal and RX event fill: window gate on `t_sync`, `wild_value` (TI only
  under `CONFIG_RADIANT_SEARCH_SHORT_MATCH`, nRF whenever `filter.wild_last`),
  CRC-fail gating, terminal `t_sync`/`exact`/noise.
- [ ] Window priority rule `(t_close - t_open) >= 10000 ? NORMAL : HIGH`, written
  three times.
- [ ] TX start formula with a named calibration term (nRF subtracts
  `T_SYNC_CAL_TX_US`, TI adds `CONFIG_RADIANT_CC26XX_TX_TIME_CAL_US`).
- [ ] Early-arm diagnostic and `term_ok`/`term_empty`/`term_error` (near copies)
  into `radiant_diag.c`.
- [ ] TI CRC16 could use `radiant_crc16` for CCITT; share a nearest-entry TX
  power helper.

# Low power for battery-powered nodes

Opt-in battery modes where saving power changes latency or availability. Current
figures are estimates ([ADR 0025](docs/decisions.md#adr-0025)). TI standby
(`CONFIG_PM`) is deferred (owner).

- [ ] **XIAO nRF54LM20A bridge: cut idle receive time.** If it runs unplugged,
  test a sleepy Thread profile (Matter and MQTT inherit RX-on-idle MED from
  `thread.conf`; `thread_sed.conf`'s 100 ms poll is for coexistence bench). A
  missing paired sensor also keeps the sweep running: use paired search sets
  outside discovery, with radio-off gaps. Check current with all sensors absent
  and mixed, reacquisition, loss, commissioning, subscriptions, switch latency
  and MQTT reconnect.
  [Search follow-up](docs/radiant-bridge.md#72-the-insight-that-makes-single-chip-survivable)
- [ ] **Scale: measure the Bluetooth build at rest** (alone and with a phone
  connected; a late-connecting paired phone still gets the reading).
- [ ] **nRF: finish the HFXO/timer release.** Covers nRF54L15, nRF52840, MPSL.
  Left: nRF5340 net core unmeasured; register retention across HFXO-off
  unverified on nRF54L and 5340 net (register shadow nRF52-only); qualify a
  battery preset that drops console and serial backend (`hrm_ble/lowpower.conf`
  keeps the console; the nRF54L15 HR estimate fell from ~811 to 36-41 µA).
  Current and on-air A/B per target, with a TI receiver.
- [ ] **CC26xx: let the RF core power down between distant slots**
  (`nInactivityTimeout = UINT32_MAX`). Budget RF startup, check it against the
  250 us in-grant arm budget, standalone TI only, verify the first TX/RX after
  wake and acked transfers.
- [ ] **Measure and tighten the RX window per tracked message** (power-diag has
  only totals); re-run tracked loss when changing it.
- [ ] **Check tracking at a fraction of the master's rate on air** (16140 and
  32280 against an 8070 strap; 0.5 Hz temperature beside Thread and BLE), and
  measure the current saved.
- [ ] **Shift lever on a battery: gates P5 and P6** (`apps/remote/lowpower.conf`,
  `docs/battery-builds.md` section 8). The side work sitting measured the press
  times and an estimate
  ([record](docs/evidence/bench/2026-12-27-side-work.md)); P5 stays open until a
  meter reads the current. Also: a press after an hour at rest, a real button,
  and the cost of a Bluetooth lever looking every 20 ms for up to 20 minutes on
  a quiet link.
- [ ] **Run battery-preset gates P1-P4** (`power_meter`, `hrm_ble`
  `lowpower.conf` are build-verified only; `docs/battery-builds.md` section 8).
  DKs only, never a battery image on the Pro Micro. HR standby current and false
  wakes with a real contact detector are unmeasured.
- [ ] **Decide slow BLE advertising for the battery HR node.** Unconnected it
  advertises at 1 s (`CONFIG_HRM_BLE_ADV_INTERVAL_MS`). P1 measures the cost; if
  large, add a slow interval after N s (`HRM_BLE_ADV_SLOW_*`), else keep 1 s and
  record it in `docs/battery-builds.md`.
- [ ] **Owner call: should the battery power meter boot stopped?** It boots
  pedalling at 200 W; `sw0` stops it and it sleeps 120 s later.

# Repository, packaging and docs

- [ ] **Move nRF52/53 to USB_NEXT** (bench, deferred; USB_NEXT is opt-in,
  `apps/dongle/next.conf`).
- [ ] **USB_NEXT: the first request after an open is usually lost** if the
  program repeats SET_CONFIGURATION (ours no longer do on Linux). Fixed upstream
  in zephyr PR #121844: take an NCS that has it or carry it, then check Linux and
  Windows. `ant_class_enable` and `ant_transport.h` change with it. Check on
  Linux with a USB_NEXT dongle that the first request is answered.
- [ ] **USB_NEXT: check the receive buffer fixes on a board** (virtual bus only).
  Linux: `ant_probe.py` ten times, `tools/bench_usb_stall.py` also with
  `--suspend-cycles 40`. Windows: `ant_probe.py`, sleep and wake, probe again.
- [ ] **USB_NEXT: two differences from the old driver.** A reply queued before a
  suspend is read first after resume; an unplug does not release a waiting writer
  (it ends after its 1 s limit).
- [ ] **A USB Zwift stick on the nRF54LM20.** The XIAO's USB-C goes to a SAMD11
  ([gotchas](docs/gotchas.md#xiao-nrf54lm20a)); `xiao` stays a non-release UART
  image. Candidate: Nordic's nRF54LM20 Dongle; buy one and add a USB row.
- [ ] **List RadiANT in Zephyr's External Modules docs. Deferred until the
  project matures** (owner). Open a "New External Source Code" issue, then a PR
  adding `doc/develop/manifest/external/radiant.rst`; use ADR 0003's
  "compatible, not certified" wording.
- [ ] **`Provenance:` lines in `radiant/src`** (ADR 0002): 89 of 150 `.c` files
  have none in their first 40 lines.

# Reviews to run

- [ ] Firmware size: smaller code without loss of functionality.
- [ ] Performance: minimal packet loss, lowest latency.
- [ ] Security, broad remit: fundamental changes in code shape or policy.

# Security review 2026-11-22

By reading at `8b7e0c3`; no memory-safety bug found. "Library" means no shipped
app calls the code yet.

## Medium

- [ ] **Release: non-shipping jobs still restore caches and use unpinned
  inputs** (low). `build-core` is cache-free and hash-locked; other release jobs
  use `action-zephyr-setup` and caches. actionlint flagged SC2206 in
  `release.yml`.

## Low

- [ ] **Private-mode replays: what is left** (library,
  `radiant_profile_private.c`).
  1. A frame A injected between a genuine A and B costs the receiver that copy
     (`rx_take()` holds one frame A). Fix: hold two.
  2. A verified command refused `-EBUSY`/`-EAGAIN` is not in the replay floor, so
     a recording can work later in the interval. Accepted (owner, 2026-12-27).
  3. A receiver that missed the first announcement can be moved once by a replay
     in the same interval; it comes back by re-acquisition.
- [ ] **`radiant_node_ident_wipe()` deletes K_dev but does not erase it** (owner
  call). NVS delete is append-only, so a flash dump after a Tier 1 "I am selling
  this" reset recovers it. The fix is erasing the storage partition (also drops
  bonds and Matter fabrics). Nothing calls the wipe yet. Header, ADR 0020 and
  `radiant-security.md` say "deleted, not erased". The bridge's factory reset
  already erases the whole partition; open: the same trigger for other hostless
  nodes with node identity (sensor images), which have no reset path.
- [ ] **Matter endpoint creation: what is left** of "one spoofed common page
  creates persistent endpoints". Debounce (second sighting within 600 s) and
  orphan collection are done. Open: the CHIP-side wiring in `ant_bridge.cpp`
  (`RetireRestored()`, the collector, duplicate retirement) has no native_sim
  test; a persistent transmitter is not stopped, nor a derived announce from a
  stray frame; a sensor slow to return after reboot can lose its endpoint once
  full. Owner step: fill 16, replace a sensor, see the oldest orphan go. The id
  scheme is frozen ([ADR 0028](docs/decisions.md#adr-0028)).

## Hardening

- [ ] **A refused master broadcast leaves the double buffer's toggle turned**
  (`api_post_master_tx()`, by reading): the next replacement writes the body a
  booked slot sends. Unreachable today; turn the toggle only once accepted, with
  a test, before adding a refusal to `radiant_sched_request_tx()`.
- [ ] **A foreign frame inside one of our transfers skips the transmission-type
  check** outside WAIT_NEXT (`api_sched_rx()`). Known, no worse than before: two
  channels tracking sensors differing only in transmission type share filters.
- [ ] **A master's packet-0 retry still passes the opener gate** (rare: a
  repeated 0x8A/0xAA carries the opener bit).
- [ ] **Lock assertions miss most users of the shared AES schedule.**
  `RADIANT_SEC_ASSERT_LOCKED` is absent from `radiant_sec_compat.c` and the
  primitives called by `radiant_profile_command.c`, `..._telemetry.c`,
  `..._enrol.c`, `radiant_node_ident.c`. Fix: assert in `select_key()`.
- [ ] **`epoch_search()` has no rate limit** (library): one forged beacon can
  cost 65,537 CMACs. The first caller must rate-limit it or tie it to a user
  action (say so in 11.3). Also cap refused small-order peer keys per window
  (`radiant_sec_pair.c`) and throttle failures in
  `radiant_profile_private_on_command()`.

# General Items

- Frequency hopping needs more implementation; not done as the need is unclear.
- Large object transport also needs more work, holding on clearer use cases.
- Keep versions (CI etc.) current (NCS is v3.4.3); probably not USB_NEXT yet.
- Racquet profile (reuse old device type number) in RadiANT and BLE.
- Tire pressure telemetry: ANT+ `0x30` and SIG TPMS
  ([future components 5.13](docs/radiant-future-components.md#513-tire-pressure-telemetry-for-existing-head-units)).
- An IMU/classifier sensor (cornering, braking, etc).
- Foot and saddle pressure map data.
- Heating or cooling vests.

## Shifting link options to revisit later (owner, 2026-12-15)

The lever link is receiver-initiated (`ri`, docs/radiant-shifting.md section 8).
Faster or cheaper options were left out on purpose; revisit on these dates. BLE is
the default link for two parts with both radios, between gear changers too
(owner; dual-radio 5.5, [bench](docs/evidence/bench/2026-12-15-act-link.md),
[forwarding](docs/evidence/bench/2026-12-16-act-forward.md)), but expect many
RadiANT-only parts. The timing offset for two bikes' levers is adopted and on by
default; the delay limit failed on the bench and the owner keeps it
([runbook](docs/evidence/bench/2026-12-26-timing-offset-runbook.md), section 9).

- [ ] **A master without the timing offset runs its grid 251 ppm short** at 273
  counts, ~2 us a slot, on a stick's receive clock
  ([record](docs/evidence/bench/2026-12-18-fast-beacon-offset.md); 36 ppm is
  rounding the period to 8331 us). On the nRF5340 net core 120.0 ppm, one
  microsecond a slot, two on the nRF54L15; an nRF52840 one. Look at the whole
  microseconds between a transmit's requested and reported time
  (`T_SYNC_CAL_TX_US`). A slave tracks either.
- [ ] **Still to measure: a RadiANT-only lever with a BLE link between the gear
  changers** (the rear then runs its 120 Hz beacon beside BLE).
- [ ] **Still to measure for the BLE link:** two pairs side by side, charge with
  a current meter, and pairing time and success (once built).
- [ ] **A lever can take a gear changer's tag packet for page 48** (simulation:
  a tag beginning `0x30`, 1 in 256; recovered in 0.13 s and the press ran). Find
  where to tell them apart (`rm_link_hear()`, not traced).
- [ ] **Long presses, small gaps:** over Bluetooth a press later *blocked* or
  *failed* shows no light, and one answered after 1 s shows the failure light
  though it may have run. A lever with `REMOTE_KEEPALIVE_MS` above 150 does not
  get the hold rule out of standby (actuator 16.2).
- [ ] **From 2028-11: keep the lever synced after a press.** Track the beacon at
  a low rate for a while after a shift, so a burst's next shift skips the search.
- [ ] **From 2033-11: a lever-initiated link.** Send on press and repeat past the
  gear changer's listen cycle; the changer listens in short windows instead of a
  120 Hz beacon. Listen-before-talk belongs to the same date. Check again before
  building (one later item may run to about 2035).
- [ ] **From 2033-01: a vibration or motion wake sensor on the gear changer**,
  with sleep after a timeout, if the design chosen then avoids it.
