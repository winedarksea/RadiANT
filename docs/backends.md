# Backends, transports and build targets

Checked by: [`scripts/build_all.ps1`](../scripts/build_all.ps1), which asserts
the link address and the compiled transport for every target in the matrix,
plus `CONFIG_ANT_DONGLE_RADIO_<X>=y` in `.config` and a build with
`ANT_MODULE_DIR` pointing at a path that does not exist. *Radio backends* and
*HAL contract* below are the shipping behaviour, per
[ADR 0001](decisions.md#adr-0001). Measurements and history behind this page are in
[evidence/backends/history.md](evidence/backends/history.md).

## Status

The shipping radio is `core`; `sdk_ant` is an explicit `-DANT_RADIO=sdk_ant`
A/B reference, built by hand and never by CI.

The MPSL arbitration gate
([`radiant_radio_nrf_gate_mpsl.c`](../radiant/src/radiant_radio_nrf_gate_mpsl.c),
`CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL`, off by default) receives beside a
running SoftDevice Controller and beside an attached, transmitting OpenThread
node:

- With no second stack, the arbiter's own cost is near zero, inside the 1.5 pp
  exit criterion.
- With Thread attached and transmitting, `[gates.coexistence]` passes in both
  roles: **0.09 % loss as MED and 0.30 % as SED, against 0.30 % for the same
  build with no second stack**.
- The sweep-rate gate (`min_sweep_rate_ratio`) is retired with the
  instrument that fed it (`tools/ab_gates.toml`). One early reading, with no
  second stack, put the sweep's air time under the gate at 94.8 % against the
  direct build's 97.7 % ([history](evidence/backends/history.md)); with a
  second stack transmitting, the sweep rate is not measured.

The gate design and the measurements are in
[`radiant-bridge.md` §7.4](radiant-bridge.md#74-the-coexistence-gate); the
first failing measurement and the five defects behind the pass are in
[§7.4.1](evidence/bridge/coexistence.md#741-first-measurement-2026-08-13--the-gate-fails)
and [§7.4.2](evidence/bridge/coexistence.md#742-five-defects-in-series--and-the-gate-now-passes).

---

## Radio backends: `sdk_ant` | `core` | `stub`

The shipping radio is `core` — the clean-room stack in `radiant/`
([ADR 0001](decisions.md#adr-0001)). No secret and no private checkout is
needed to build or publish any image in this repository. `sdk_ant`, Nordic's
prebuilt `libant.a` from a private, non-redistributable repository, is the A/B
comparison reference and is selected only by an explicit
`-DANT_RADIO=sdk_ant`; it is built by hand on a bench, never by CI, and it
writes nothing to `dist\`.

The seam below is what keeps the build independent of that repository, and it
mirrors the transport pattern in
[`apps/common/ant_transport.h`](../apps/common/ant_transport.h) exactly, because that pattern
already works and is already asserted in CI.

```
apps/common/ant_serial_bridge.c   unchanged logic; speaks only RADIANT_WIRE_*/radiant_ant_*
        |
   radiant/include/radiant/radiant_ant.h    OUR ~50-function contract  (radiant_ant_*)
   radiant/include/radiant/radiant_wire.h     OUR protocol constants     (RADIANT_WIRE_*)
        |
   +----+-----------------+----------------------+
   |                      |                      |
ant_radio_sdk_ant.c   ant_radio_stub.c    radiant/   (clean-room stack)
(thin forwarders +    (the no-op radio)         |
 BUILD_ASSERTs)                        radiant_radio_hal.h
                                                |
                    +-------------+-------------+----------+----------+
                   nRF       CC13x2/26x2     PHY62xx     CH572      EFR32 (not built)
```

| Backend | What it is | Why it exists |
|---|---|---|
| `sdk_ant` | ~50 one-line forwarders onto `libant.a`, plus a `BUILD_ASSERT` block comparing every `RADIANT_WIRE_*` constant against its `MESG_*` counterpart | **The A/B comparison reference, and nothing else** — not shipped, not built by CI, and reached only by an explicit `-DANT_RADIO=sdk_ant`. See [`sdk-ant-contract.md`](sdk-ant-contract.md) |
| `core` | The clean-room rebuild in `radiant/` | **The shipping radio** and the release default ([ADR 0001](decisions.md#adr-0001); the switchover record is [evidence/adr/0001.md](evidence/adr/0001.md#switchover-2026-08-20)). Builds with zero sdk-ant present, and is a superset — 32 channels, background scan, the RadiANT extensions |
| `stub` | A no-op radio, [`apps/common/ant_radio_stub.c`](../apps/common/ant_radio_stub.c) | The cheapest proof the seam holds. Builds in seconds, against any NCS, with no radio stack at all |

**The prefixes are load-bearing, not cosmetic.** sdk-ant's error macros are
computed expressions (`NRF_ANT_ERROR_OFFSET + INVALID_MESSAGE`), not literals,
so identical macro *names* with non-identical token sequences are a hard
redefinition error — `radiant_wire.h` and `ant_parameters.h` could never coexist in
one translation unit. `RADIANT_WIRE_`/`radiant_ant_` is what lets the shim include both and
`BUILD_ASSERT` them against each other. It also makes the bridge textually free
of Garmin's API names, which matters for the clean-room narrative.

**The shim is self-checking, for free.** If sdk-ant changes a signature the
file stops compiling; if a constant drifts the assert fires. Both checks exist
only where sdk-ant is present — exactly where they can be checked. That is why
keeping the sdk-ant backend is worth more than a fallback would be, and it is
why the backend is kept although it is out of CI and out of every released
image. **Nothing runs those asserts automatically**: they fire when somebody
builds `-Backend sdk_ant` on a bench, which is the cost of having no private
repository in CI.

### CMake decides, Kconfig mirrors

`list(APPEND ZEPHYR_EXTRA_MODULES ...)` runs *before* `find_package(Zephyr)`,
therefore before Kconfig — so a Kconfig symbol cannot decide whether sdk-ant's
Kconfig gets sourced. The choice has to be made one level up:

- an `ANT_RADIO` cache variable (`sdk_ant` | `core` | `stub`), **defaulting to
  `core` unconditionally**, with `ANT_MODULE_DIR` defaulting to
  `$ENV{SDK_ANT_DIR}`. The default does not follow whether `ANT_MODULE_DIR`
  resolves: that would make the radio a property of the *machine* rather than
  of the build, so that on any bench with the private checkout in place a bare
  `west build` would produce a proprietary image with one `STATUS` line as the
  only evidence. The two images enumerate identically. `sdk_ant` has to be
  asked for by name;
- CMake writes a generated `.conf` fragment setting `CONFIG_ANT_DONGLE_RADIO_*`,
  so `.config` records the backend and CI can assert it;
- with `core` or `stub` the module is never added and `CONFIG_ANT` never
  exists, so there is no `CONFIG_ANT=n` dance to get wrong.

Independence is then proved rather than asserted: `build_all.ps1` builds the
`core` and `stub` targets with `-DANT_MODULE_DIR=` pointing at a path that does
not exist. Success is the proof, and it costs nothing.

#### Under sysbuild, neither spelling of `-DANT_MODULE_DIR=` reaches the image

This one is not obvious and it silently destroys the proof above, so it is
written down rather than rediscovered. With sysbuild in the picture, **both
`-DANT_MODULE_DIR=` and `-Dant_dongle_ANT_MODULE_DIR=` land in the *sysbuild*
cache and neither arrives as a cache variable in the image build.** Sysbuild
exports its cache to `<build>/<image>_sysbuild_cache.txt`, and the image loads
that file onto a `sysbuild_cache` target whose properties only `zephyr_get()`
reads. `zephyr_get()` does not exist until `find_package(Zephyr)` — which is
*after* the module decision has to be made, because
`list(APPEND ZEPHYR_EXTRA_MODULES ...)` runs before it. So the one mechanism
that would deliver the value is unavailable at the only moment it matters.

`CMakeLists.txt` therefore parses `<image>_sysbuild_cache.txt` directly, ahead
of `find_package(Zephyr)`, applying `zephyr_get()`'s own precedence rules so
the answer is the same one Zephyr would have given later. Without that, a build
told to look at a nonexistent `ANT_MODULE_DIR` would quietly fall back to the
real sdk-ant checkout, link `libant.a`, **pass**, and prove nothing at all —
the worst kind of green, because the assertion it defeats is the one the whole
seam exists to make.

---

## Inside `radiant`: one nRF backend, two gates

**There is one nRF backend with a seam in it, not two backends.** A direct
backend and an MPSL backend as two implementations of `radiant_radio_hal.h`
would not really be two implementations: the 2800 lines that turn a
`struct radiant_rx_req` into RADIO registers, a TIMER compare and two (D)PPI
connections are *identical* under both, and exactly one thing differs —
whether the radio is ours whenever we want it.

And a refactor that split them **cannot be verified by this project's own
gate.** `radiant_radio_hal.h` states at length that a `t_sync`
calibration error moves RX yield "by a few tenths of a percent, at the same
order as the bench's characterised ~0.4 % collision floor, which is precisely
the range in which a real regression is easiest to mistake for noise". An A/B
run cannot detect the most likely failure of splitting that file.

So the file is not split. Who owns the RADIO is a small internal interface —
[`radiant/src/radiant_radio_nrf_gate.h`](../radiant/src/radiant_radio_nrf_gate.h) —
with two implementations:

| Gate | Answers "may I have the air?" | For |
|---|---|---|
| `radiant_radio_nrf_gate_direct.c` | always yes, immediately | **The dongle.** ~30 lines of constants; the compiler folds the branch and the emitted code is what it was |
| `radiant_radio_nrf_gate_mpsl.c` | a timeslot session on the public `mpsl_timeslot_*` API | **Combo builds** — ANT beside BLE, or beside Thread/Matter |

Selected by `CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL`, off by default.

**Direct is the default and landed first**, for a technical reason rather than a
preference: developing the link layer on timeslots from day one means debugging
two unknowns at once, and a missed slot is indistinguishable between "my
scheduler is wrong" and "the grant didn't arrive". Prove the core against
peripherals you fully control, *then* put it under timeslots — at which point
any regression is unambiguously the timeslot layer.

`BUILD_ASSERT(!IS_ENABLED(CONFIG_BT))` is conditional on the gate rather
than absolute, and the point of it is unchanged: on the direct gate, choosing
the wrong configuration for a build that also wants Bluetooth is loud at compile
time rather than silent on the air. That is the only failure mode that matters
here — two stacks each believing they own RADIO do not announce themselves, they
just lose packets.

Cost of the direct gate: HFCLK management is ours (~20 LOC, nearly free on a USB
build since USBD already holds HFXO) and one bench day for nRF52840 RADIO
anomalies. **Under the MPSL gate that line inverts**: MPSL owns the HFXO,
because every timeslot request asks for `XTAL_GUARANTEED` and MPSL turns the
crystal on and off at the timeslot's edges. What it costs instead is
`CONFIG_MPSL_HFCLK_LATENCY` — the DT `hfxo/startup-time-us`, 1650 µs on nRF54L —
built into how far ahead a request has to be placed.

Cost of the MPSL gate: a closed Nordic binary *under that gate only* — the
direct build stays free of it — and accepting that **we cannot outrank the other
stack.** `timeslot.rst` says applications should always request
`PRIORITY_NORMAL` and that other MPSL users hold priority levels above anything
an application may request; the two application-visible levels rank us against
*ourselves*. The product priority is delivered by shaping the other stack's
demand instead, and ADR 0013 records how. On EFR32 the equivalent is RAIL's own
multiprotocol command scheduling rather than MPSL; the abstraction holds because
no MPSL type or symbol appears above the gate.

### BLE coexistence is a v1 requirement, not a someday

ANT+BLE dual-broadcast is what every modern fitness sensor does, and sdk-ant's
own integration notes say ANT concurrent with anything *other than* Bluetooth
LE is untested — ANT+BLE is **the** tested combination, which is what the
S332/S340 SoftDevices exist for.

Note the asymmetry, because it decides the ordering: **the dongle never needs
BLE; a sensor does.** Nothing about a USB dongle wants a second radio protocol.
Anything built on `radiant` as a *node* — `sim/`, a CdA sensor, a telemetry
node — is where coexistence is the whole point. That is why the timeslot gate is
a later phase than the dongle, and why the dongle is not held up waiting for it.

**The asymmetry has one exception**, and it is worth stating
because it is what makes the arbiter a dongle problem after all: a combined USB
+ Thread/Matter dongle serves Zwift over USB *and* drives a fan over Matter. The
dongle still does not want BLE — it wants 802.15.4 — but it wants the same
arbiter, and it wants it while a permanent background scanner is running. See
ADR 0013.

**Coexistence gate:** a build with `CONFIG_BT=y` and a minimal BLE peripheral
advertising continuously, with `ant_verify.py` showing `loss (exact)` no worse
than +0.5 pp against the same board running ANT alone. That single number is
the whole acceptance test, and it is cheap to run. See
[`testing.md`](testing.md) for how to read it.

**That number lives in `tools/ab_gates.toml` as `[gates.coexistence]`.** The
same file's `[gates.loss_exact]` requires `max_delta_pp = 0.2`, a *tighter* bar
than the +0.5 pp stated here, and neither supersedes the other: they measure
different things. `loss_exact` compares two **backends** with nothing else on
the radio; coexistence compares the **same** backend with the second stack on
against off. Both must pass on a combined build.

Three further things belong to that block rather than to this paragraph, and
they are stated there: the arbiter's own cost with no second stack attached
(+1.5 pp is the **exit criterion** for the combined build, not a threshold to
tune), the retired sweep-rate bound (it needs the `SWEEP_DEBUG` instrument
back before it can measure what "the sweep is the elastic consumer" costs), and
`rig.second_stack`, without which a BLE-on run could be
compared against a Thread-on run and produce a figure for neither.

**`CONFIG_NET_L2_OPENTHREAD` must be as loud as `CONFIG_BT` on the direct
gate**, and for the identical reason: the 802.15.4 driver takes the RADIO
through MPSL, so a build with Thread on and the direct gate selected has two
owners and loses packets silently. `radiant/Kconfig`'s `depends on !BT ||
RADIANT_BACKEND_NRF_GATE_MPSL` covers Bluetooth. The OpenThread half is a
`BUILD_ASSERT` in `radiant_radio_nrf.c`: with `CONFIG_NET_L2_OPENTHREAD` on and
the MPSL gate off the build fails, because the 802.15.4 driver claims
`PUBLISH_ADDRESS` and `SUBSCRIBE_RXEN` at its init and never releases them.

### Booking under MPSL

[ADR 0021](decisions.md#adr-0021) is the decision; this is how the MPSL gate
behaves with `CONFIG_RADIANT_GATE_MPSL_D2` on, which it is by default on every
MPSL build (`default y if RADIANT_BACKEND_NRF_GATE_MPSL`).

Beside Thread, short notice is refused: about 80 % of requests placed 2.5 ms
ahead ([phase 0c](evidence/adr18-eval/phase-0c.md)), most below 16 ms, and none
at 16 ms or more; Thread also refuses every extension. The gate places
fresh requests `CONFIG_RADIANT_GATE_MPSL_PLACE_LEAD_US` ahead (default 24000,
a measurement recorded in its Kconfig help). A tracked slot therefore depends
only on a request placed with full notice, never on extending a grant already
running.

- **Two sessions.** The gate opens two timeslot sessions. The core **books**
  each committed operation (a tracked receive window or a transmit) with full
  notice, up to a period ahead, in whichever session is free, while a scan chunk
  runs in the other. If another booking already waits, or a bounded operation is
  armed, it is made later, while a full lead is still left
  (`book_can_wait()`, ADR 0021 decision 8). The scan runs up to
  `CONFIG_RADIANT_GATE_MPSL_D2_GAP_US` (3000 µs) before the booked instant, and the operation is then armed into its booking
  at the in-grant lead. A booking has no op id, callback or terminal, so the
  HAL's one-operation rule still holds.
- **HAL surface.** `caps.booking`, `caps.min_arm_lead_elastic_us`,
  `RADIANT_RX_ELASTIC` and `radiant_radio_book()`, all compiled out unless
  `CONFIG_RADIANT_SCHED_BOOKING` (`radiant_radio_hal.h`), which
  `CONFIG_RADIANT_GATE_MPSL_D2` selects; `book_ahead()` in `radiant_sched.c` places the
  requests oldest first, and a bounded window is booked before it is armed.
- **Early release.** A tracked window that has its frame hands its grant back
  through the grant handoff instead of running to the backstop.
- **Extension skip and stack policy.** After a run of refused extensions the
  gate stops asking for a while. The same run drives a two-state policy, OPEN
  or CONTENDED, which sets the scan placement lead: 3 ms
  (`CONFIG_RADIANT_GATE_MPSL_D2_SCAN_LEAD_US`) when open and 16 ms
  (`..._D2_CONTENDED_LEAD_US`, the measured knee beside OpenThread) when
  contended.
- **Scan tail.** A booking carries a dithered ~10 ms scan tail, armed in-grant,
  which keeps the search listening after each tracked window. A refused tailed
  booking is placed once more at plain length.
- **The join.** A committed operation within 2.5 ms of the air an earlier one
  holds joins that booking and is armed into its grant. A refused joined
  booking is re-placed at plain length, so a refusal costs the joiner and never
  the earlier slot.
- **Session count.** `CONFIG_MPSL_TIMESLOT_SESSION_COUNT` must be one higher
  than without D2, because MPSL flash sync takes its session from the same
  pool. `radiant_radio_nrf_gate_mpsl.c` `BUILD_ASSERT`s it.

Known limits: a window inside the earlier channel's acknowledged-reply exchange
cannot be served; a transmit never leads a join, so a receive within ~6.6 ms
behind a master transmit is refused; a request deferred for the other session
can be overtaken by a younger one; three tracked operations inside one lead
are untested.

### Low-power timebase and the power proxy

[ADR 0025](decisions.md#adr-0025) is the decision. Every current figure here
and in the tools is an ESTIMATE from datasheet rows: there is no current meter
on the bench.

#### `radiant_power_diag`: a struct read over SWD, not a host message

`CONFIG_RADIANT_POWER_DIAG` (default n) adds one global, `radiant_power_diag`:
0x58 bytes, every field a little-endian u32, magic `RPD1` (0x52504431),
version 1, pinned. Fields: uptime; the stack's HFXO request (cumulative µs,
requests, releases); radio TX and RX on-time and op counts; CPU active µs and
load (an own idle accumulator on two `TRACING_USER` hooks, because Zephyr's
`cpu_load_get()` floors each window); idle entries; flags; nRF54L
`CONSTLATSTAT`; and five cc26xx fields (RF core on-time, power-ups,
`nPowerUpDuration`, synth errors, radio-timer fold back-steps). A field the
build cannot measure reads 0xFFFFFFFF for the whole run.

- **One writer, a seqlock.** A system-work-queue item publishes a snapshot
  every 1 s (`seq` odd while writing, +2 per snapshot). An SWD reader retries on
  an odd or changed `seq`. The cumulative µs counters wrap at 71.6 min, so
  `CONFIG_RADIANT_POWER_DIAG_LOG_S` is capped at 3600.
- **Why not 0xF7.** A battery node has no host link, and the proxy has to be
  readable on exactly the images that have none. The offsets are
  `_Static_assert`ed. They are the contract with the readers.
- **Zero cost when off.** The hooks are empty static inlines. The stack's
  callers include the header only when the option is on, because even unused
  inline declarations renumbered GCC's `CSWTCH.n` tables and tripped the
  zero-cost symbol comparison.
- **The readers.** `scripts/jlink_peek.ps1` is a read-only J-Link sampler:
  whitelisted commands only, the `DisableAutoUpdateFW` guard first, a DHCSR
  liveness check. It takes N randomised register samples (HFXO running,
  CONSTLAT) with Wilson intervals and dumps a symbol before and after them.
  `-Symbol` and `-ExtraSymbol` read other structs, including
  `radiant_nrf_lp_stats`. `tools/ant_power_est.py` turns two snapshots,
  a `jlink_peek -Json` file or the firmware's own log lines into a
  per-component estimate with a citation per current. The method and caveats
  are in [`bench-runbook.md`](bench-runbook.md), "Power without a meter".

#### `radiant_nrf_lp_stats`: a second struct, because the first is pinned

`CONFIG_RADIANT_NRF_LP_STATS` (default y with `RADIANT_POWER_DIAG`) adds the
global `radiant_nrf_lp_stats`, magic `RPL1` (0x52504C31). There are two
layouts under one magic, told apart by `size`:

- **0x5C** on the direct build: state, sleeps, wakes, late anchors, late
  wakes, HFXO-late-at-edge-2, re-anchors, range errors, which reading each
  release took, disagreement maxima, wake slack and lateness, ASAP wakes,
  cancelled releases, spurious compares, HFXO errors, `refused`, edge order.
- **0x74** on the MPSL build, which appends `slot_awake_us` (the duty proxy
  there), the START-versus-requested-start cross-check (`start_err_n`,
  min/max/last) and `missed_releases`.

It is a separate symbol because `radiant_power_diag` has no spare field and its
layout is pinned. `g1_lpdecode.py` (under `archive/benchmarks/2026-11-18-power-g1/scripts/`)
decodes both layouts.

#### `RADIANT_NRF_LOW_POWER`: release the HFXO, keep time on the LF counter

Off by default, EXPERIMENTAL; the battery presets imply it
([`battery-builds.md`](battery-builds.md)). With it on, when the next operation
is far enough away, the backend stops the radio TIMER, releases the HFXO and
frees its CONSTLAT reference. It keeps time on the low-frequency counter the
system timer already runs.

- **Crystal only.** `depends on CLOCK_CONTROL_NRF_K32SRC_XTAL`. An RC LF clock
  (±250–500 ppm) cannot time an ANT+ period, and a synthesised LFCLK keeps the
  HFXO running anyway. The backend also refuses at run time if LFCLK is not on
  the crystal.
- **The GRTC is not on LFLPRC.** `depends on !NRF_GRTC_TIMER_SOURCE_LFLPRC`, and
  a run-time refusal when GRTC `CLKSEL` reads LFLPRC. The GRTC picks its own
  source whatever LFCLK runs from. A refusal logs, sets `refused`, and keeps the
  HFXO on for the whole run.
- **The LF counter seam.** One state machine behind a small counter interface:
  - nRF54L15: the GRTC SYSCOUNTER (1 MHz, extended 64-bit read). The GRTC and
    the radio TIMER share DPPIC20, so the anchor is one same-domain DPPI
    connection.
  - nRF52840: RTC1 (32768 Hz, 24-bit only, two user channels, write lead
    4 ticks). The anchor is one PPI channel with a FORK. The TIMER is SHUT DOWN
    after STOP (nRF52 anomaly 78). The 15-bit RTC build is refused.
  - Other parts with these timers (rest of both families, nRF5340 net core)
    build but are unmeasured.
- **The two-edge wake.** Every hand-over is an LF compare event, so it happens
  on a known LF tick:
  - *Release:* (D)PPI captures the running TIMER into CC5 on the tick. The
    interrupt then halts the TIMER, takes the release and drops the HFXO and
    CONSTLAT.
  - *Edge 1:* an interrupt requests the HFXO,
    `RADIANT_NRF_LP_HFXO_STARTUP_US` + 100 µs before edge 2.
  - *Edge 2:* (D)PPI starts the cleared TIMER on the tick,
    `LP_ARM_LEAD_US` before the operation: `ARM_SETUP_US` + 150 µs, so
    230 µs on nRF54L15 and 390 µs on nRF52840.

  The TIMER is not started on the HFXO request, because until the crystal is
  up the HF clock is HFINT (~1 %), and the error would be kept every period.
  Only LF compare events anchor the TIMER: a GRTC CAPTURE triggered while the
  CPU sleeps returns a stale SYSCOUNTER
  ([spike B1](evidence/spike-lp-clock-results.md)), so it is never used.
  Start-up defaults come from spike B1's p99.9 (800 µs nRF54L15, 500 µs
  nRF52840), else the devicetree figure, else MPSL's 1400.
- **When it sleeps.** Only when the next operation is strictly more than the
  wake lead + the LF overhead + `RADIANT_NRF_LP_KEEP_ON_US` (3000) away:
  4349 µs on the GRTC, 4167 µs on RTC1. Also not for
  `RADIANT_NRF_LP_LINGER_MS` (1000) after enable or any `PRIO_NORMAL` acquire,
  so searches, acquisition and bursts never sleep. Every failure path is
  counted. A late anchor or a late wake fails the operation through the
  existing FAILED terminal and never transmits late. An HFXO error drops the
  option to always-on for the rest of the run.
- **Behaviour change.** Each operation after a sleep depends on edge 1's
  interrupt about 1 ms earlier. Anything that holds the CPU across it costs
  that slot (counted as a late wake).

#### The MPSL variant: the timeslot START is the wake

On `RADIANT_BACKEND_NRF_GATE_MPSL` (GRTC parts only) none of the edges exist.
The crystal belongs to MPSL. Every timeslot is requested with
`MPSL_TIMESLOT_HFCLK_CFG_XTAL_GUARANTEED`, which is kept, so MPSL starts the
HFXO before each START and holds it to the end.

- The backend drops its own boot-time HFXO request once the option runs.
- At each `SIGNAL_START` it reads the GRTC in the zero-latency signal and
  restarts its TIMER from zero on that tick. This is why the MPSL variant needs
  the GRTC: an RTC1 read there would busy-wait up to a 30.5 µs tick.
- It stops the TIMER at the ACTION_END funnel and keeps time on the GRTC until
  the next START. A missed release is caught at the next START or a backstop
  and counted.
- There is no compare, no (D)PPI connection, no added interrupt, and no late
  path: a START either comes on a stable crystal or does not come.

`RADIANT_NRF54L_MPSL_CONSTLAT_HOLD` defaults to **n**. MPSL is on nrfx's
CONSTLAT reference count (`NRFX_POWER`), and MPSL's per-event acquire already
covers our timeslots (CONSTLAT on in 90 % of samples at 89 % RX duty, the
references balanced). An always-on hold would cost ~549 µA (ESTIMATE) for
nothing measured.

#### The arm guard and the grant generation, on every MPSL build

An arm served inside a held grant (a follow-on from the software interrupt, or
an arm from a preemptible thread) can be preempted between `gate_acquire()` and
`program_*()` by the zero-latency ACTION_END. Resumed, it would write MODE,
FREQUENCY, SHORTS and the rest into the other stack's live RADIO and enable
TIMER→RADIO connections inside its event, the class of fault that asserts the
SDC. The guard is on every MPSL build, whether or not low power is enabled.

- `gate_grant_gen()` (`radiant_radio_nrf_gate_mpsl.c`) is odd only while a
  timeslot's loan of the radio runs. It moves at every START and every
  hand-back.
- The claim records the generation (`arm_gen`) and marks an arm in progress,
  both under the zero-latency lock.
- `program_tx/rx/ed` run their whole register span under PRIMASK. The span
  first checks that the generation is still the claim's and still live;
  otherwise it writes nothing and fails ETIME.
- A zero-latency abort, or a deferred denial, that lands mid-arm is left to
  that arm, so the operation gets one outcome. A denial that lands while the
  arm stages is held, not dropped.

In production every scheduler arm runs inside `pass()` under `irq_lock`, so
only the MPSL ZLI can preempt it; the guard closes the path for out-of-pass
callers and the ztest fakes.

#### The TI side: an XOSC_HF release, off by default

- radiant defines its own `RFCC26XX_hwAttrs` (`radiant_ti_rf_hwattrs.c`,
  `RADIANT_CC26XX_RF_HWATTRS`, never set by hand). Its global callback feeds
  the `ti_*` fields of `radiant_power_diag`.
- `apply_power()` acts, and logs, only when the requested TX power changes, and
  caches the power only when the RF core was active.
- `RADIANT_CC26XX_XOSC_HF_RELEASE`, **default n**, sets
  `xoscHfAlwaysNeeded = false`. TI's RF driver then requests the 48 MHz crystal
  at each RF core power-up and releases it at power-down. Between slots the
  system runs on RCOSC_HF. It is enabled only in
  `radiant/samples/hr_transmitter/ti_lowpower.conf`. It is refused at compile
  time, as policy, in every image with an ANT host link (a dongle's RF core is
  rarely off, and a host link on RCOSC_HF is untested), on the cc2652p_dongle,
  and on 802.15.4/BLE coexistence builds.

#### Not built

- **TI standby.** There is no `CC26XX_LOW_POWER` option: one RF core power-up
  per slot, core on ~1.8 %, and the CC2652's estimated idle floor (~675 µA, no
  standby) dominates the TI. The estimator's `--ti-standby` what-if gives
  ~227 µA. Standby needs a power policy (`CONFIG_PM`), a timer wake for the
  next slot and a UART rework. It is deferred.
- **nRF5340 network-core low power.** RTC1 on the net core builds through the
  same seam but is unmeasured.

## HAL contract

The contract is [`radiant/include/radiant/radiant_radio_hal.h`](../radiant/include/radiant/radiant_radio_hal.h),
and that file is the normative text — where it and this section disagree, the
header wins. What follows is the part of it you need before choosing a backend
or writing one.

`radiant` is a link layer. It decides *what* goes on the air and *when*. A
backend decides *how*: which peripheral, which registers, which DMA, which
interrupt. The header is the whole of the boundary between them, and it is
written so that a second backend on a completely different vendor's radio is an
addition rather than a redesign. Four exist (nRF, with its direct and MPSL
gates; CC13x2/CC26x2; PHY62xx and CH572, both without Zephyr, in
[`radiant/port/`](../radiant/port/README.md)), one is accommodated but not built
(EFR32/RAIL), and
`radiant/tests/fake_radio.c` is what lets the core modules be tested with no
hardware.

### Six rules

They are not style preferences; each one is a specific portability failure that
has been designed out.

1. **No register semantics.** Nothing in the header names a field of any radio
   peripheral. An operation is "put this frame on the air with its address
   ending at absolute time T" or "be able to hear a matching address between T0
   and T1", and a completion callback says what happened. If a backend concept
   cannot be phrased that way it does not belong there.
2. **Absolute 64-bit microsecond timestamps everywhere.** Not ticks, not
   relative delays, not a per-backend resolution. RAIL is natively
   microsecond-based, the nRF backends run a 1 MHz timer, and the core's
   scheduler is easier to reason about and to unit-test in absolute time.
   Relative delays would push wrap and latency handling into the core, which is
   exactly where portability bugs hide.
3. **Frequency is an index 0–124 meaning 2400 + N MHz, never hertz.** That is
   how ANT itself expresses it, how RAIL's generated channel configuration
   expresses it, and it removes an entire class of unit mistakes.
4. **Power is dBm, with a raw escape hatch.** dBm is portable and is what the
   link budget is reasoned in; the raw field exists because every part has a
   small set of settings that do not land on integer dBm, and a bench sweep
   needs to reach them without a HAL change.
5. **PHY is a compile-time backend property, selected — not configured — at run
   time.** RAIL's PHY comes out of a generated blob and its parameters cannot be
   set at run time; a backend therefore advertises the PHYs it was built with
   and rejects any other. Adding the long-range coded axis
   ([ADR 0007](decisions.md#adr-0007)) grew that list and nothing
   else. **"Built with" is literal on nRF**: the coded PHY is in the list only
   when `CONFIG_RADIANT_PHY_LR_CODED=y`, which is `default n`, so a stock ANT+
   image advertises one PHY and does not pay the coded PHY's arm lead — see the
   `min_arm_lead_us` row below.
6. **Radio configuration is per-operation, never global state.** Every arm call
   carries its own `struct radiant_pkt_format`. The reason is concrete rather than
   aesthetic: tracking/TX and wildcard search need genuinely different packet
   configurations. Search matches a 3-byte on-air address `[A6 C5 devnum_lo]`,
   so its body is four bytes longer and its address two bytes shorter than
   tracking's. **A HAL with one global configuration would have been wrong from
   its first line, and it would have been discovered on the bench rather than
   here.**

   The difference is not a length field. The nRF's fixed `S0|LENGTH|S1` layout
   could not place one three bytes ahead of byte 3, but that is not the reason,
   because **there is no length field**. Byte 3 is a control byte of six independent flags whose low bits
   read 10 on a broadcast and 2 on an in-slot frame, both carrying eight payload
   bytes (`docs/evidence/spike-b-results.md`). Both ANT configurations are
   static-length; they differ in address length and body length, and that is the
   whole of it. A backend that derives its length handling from the
   `LFLEN=8 / CRCINC=1` form inherits a **broadcast-only receiver** — see the
   required-form box in `docs/ant-radio-link.md`.

### The capability query

`struct radiant_radio_caps` is what makes portability structural instead of
conditional. Core policy reads these; core policy never tests for a backend by
name, and there is no `#ifdef` on a part number anywhere above the HAL.

The **CC13x2/CC26x2** column is the first one filled in from a backend that
exists and has run on hardware rather than from a datasheet
([`radiant_radio_cc26xx.c`](../radiant/src/radiant_radio_cc26xx.c)).
Measured against the nRF backend in one A/B/A sitting: **3.74 % packet loss
against 0.14 %**, and **better** slot timing (0.0093 ms off-grid by the radio's
own clock against 0.0120 ms). See [ADR 0014](decisions.md#adr-0014) and
[the sitting](evidence/adr/0014.md#the-aba-sitting-2026-08-13).

| Field | What it says | nRF | CC13x2 / CC26x2 | EFR32 / RAIL |
|---|---|---|---|---|
| `max_filters` | Addresses matchable in one receive window. Sets the wildcard-sweep length | **8** (one base plus eight prefixes) | **2** (`syncWord0`, `syncWord1`, and nothing else) | **2** (two runtime sync words) |
| `max_addr_groups` | Distinct values of `addr[0 .. addr_len-2]` matchable in one window. Sets how many *tracked* channels can share a merged window | **2** (BASE0 and BASE1) — and this is the bound on what merging can rescue: a merged window holds a **pair** of tracked device numbers, so three tracked channels piled inside one `min_arm_lead_us` still cost the third its window. See "the merge reach" below and [ADR 0016](decisions.md#adr-0016) | **2** — but for the opposite reason: each sync word is fully independent, so this *equals* `max_filters` and the constraint never binds | **2** (two independent sync words) |
| `min_filter_hamming_bits` | Minimum bit distance between two simultaneously-armed hardware addresses before the matcher can separate them | 0 (a comparator; no constraint) | **4** — measured, and the field exists because of this part. See below | 0 (unmeasured) |
| `filter_wildcard_dev` | Can one filter match *any* device number? | **true** by default (`CONFIG_RADIANT_SEARCH_SHORT_MATCH`, default y on nRF, [ADR 0022](decisions.md#adr-0022)); false with `apps/dongle/long_match.conf` | **true** by default (the same symbol, default y on cc26xx); false with `apps/dongle_ti/ti_long_match.conf` | false |
| `addr_len_hw_max` | Longest address the hardware matcher itself handles. Informational — a shorter hardware match is completed in software, at the cost of more spurious wakeups and more receive current | 5 | **2** by default (`nSwBits` 16, the short match); **3** with `ti_long_match.conf` (`nSwBits` 24). The silicon reaches 4 (`nSwBits` is 8..32) but `nSwBits` lives in the setup command that `RF_open()` consumes and cannot be changed under a live handle, so it is fixed per build and applies to search and tracking alike | 4 |
| `max_body_len` | Largest body (bytes between address and CRC), either direction | — | — | — |
| `phys[]`, `n_phys`, `phy_switch_us` | PHYs this build supports, most-preferred first, and what switching between two of them costs the scheduler | one PHY (1 M) by default, and `phy_switch_us` is then 0 — there is nothing to switch to. `CONFIG_RADIANT_PHY_LR_CODED=y` adds the coded PHY and sets the switch cost to 20 µs, bounded not measured; the switch itself is a handful of register writes `format_write()` already performs, so it is nearly free either way | one PHY; a switch would be a fresh `RF_open` | reloads a generated configuration |
| `ramp_up_us`, `rx_to_tx_us`, `tx_to_rx_us`, `min_arm_lead_us` | The four timing budgets: transmitter ramp-up, both turnarounds, and the minimum lead an arm call needs before it fails `RADIANT_RADIO_ETIME` rather than running late. **`min_arm_lead_us` is not slack — it is the scheduler's exclusion radius**; read "the merge reach" below before changing it | measured, antenna-referenced. `min_arm_lead_us` = **168 µs** on nRF54L15 (80 setup + 40 ramp + 48 air) and **328 µs** on nRF52840 (240 + 40 + 48). With `CONFIG_RADIANT_PHY_LR_CODED=y` both grow by 288 µs — the coded PHY's 336 µs preamble+access address against 1 M's 48 µs — to 456 / 616 µs, on **every** window of **every** PHY. That symbol is `default n`, so an ANT+-only image advertises 168 / 328 µs ([ADR 0007](decisions.md#adr-0007), [ADR 0016](decisions.md#adr-0016)) | **seeded, not measured** — a P4 bench item; `min_arm_lead_us` is 600 with a separate 150 µs hard floor, split after a scheduler that subtracts the advertised figure and calls immediately produced `ETIME` on every window. Under `CONFIG_RADIANT_BACKEND_CC26XX_COEX`, `min_arm_lead_us` grows to ~1414 µs (a phy-switch lead) — see "TI coexistence" below | measured, antenna-referenced |
| `min_arm_lead_in_grant_us`, `max_window_us` | The arbitrated pair: lead once a grant is already held, and a fairness bound on window length | 0 / measured under the MPSL gate | **0 / 0 outside coex** ("this backend OWNS the radio" — the two lead figures coincide, nothing bounds a window). Under coex: **600 / ~20 ms** — see "TI coexistence" below | — |
| `rx_close_hold_us` | How much longer than the **frame itself** the receiver stays on after a window's `t_close`. `t_close` bounds a frame's `t_sync` and `t_sync` is the end of the address, so every window occupies the radio past it by the body and CRC still to arrive — the scheduler computes that part itself from the format (`radiant_frame_tail_us()`). This field is only the surplus a backend adds on top, and the scheduler charges both to whatever fills a gap in front of a committed operation. Leaving a surplus undeclared does not cost the gap filler, it costs the **committed** window: armed inside its own lead, hearing nothing. See "the tail nobody was charged for" below | **0** — `program_rx()` closes at exactly `t_close` plus the longest legal frame, which is the tail the scheduler already derives | **508 µs** (`BYTE_US + RX_END_SLOP_US`) — `endTrigger` stops sync *search* rather than reception, so the late edge needs run-up; removing that slop measured 79 % loss. Four times the frame tail, and undeclared it would land inside the next tracked window's arm lead | 0 |
| `time_resolution_ns` | How much of the last digit of a timestamp to believe | 1000 | **250** — the RAT is 4 MHz, measured at 4 000 244 ticks/s | 1000 |
| `has_sync_timestamp` | Is `t_sync` a hardware capture of the address event, or an inference? | true | true — `bAppendTimestamp`, and it is good: consecutive captures came out as exact multiples of the transmitter's period with 1–18 µs of residual | — |
| `has_rssi` | Is `rssi_dbm` populated? | true | true | — |
| `crc_in_hw` | Is the CRC computed by hardware? | true | **false** — the sync-word matcher eats the address bytes before the CRC engine sees them, and ANT's CRC covers them. Software CRC instead, which is what keeps `crc_rx` available and `radiant_crc_repair.c` usable | conditional — see below |
| `tx_power_min_dbm`, `tx_power_max_dbm` | Inclusive dBm range, for clamping and for the bench sweep's bounds | — | **−20 … +5**: `apply_power()` + `radiant_cc26xx_txp[]` (provenance: Zephyr's in-tree `ieee802154_cc13xx_cc26xx.c`, not SmartRF Studio), called from the TX arm path, so every transmit honours `req->power` ([ADR 0014](decisions.md#adr-0014); the record is [evidence/adr/0014.md](evidence/adr/0014.md)) | — |

**`min_filter_hamming_bits` exists because a correlator can make the core
deaf.** The nRF matches addresses with a comparator; the CC26x2 matches
them with a *correlator*, which scores a sliding window against a template and
fires above a threshold. Give it two templates one bit apart and every arriving
frame scores nearly equally against both — and the part resolves that by firing
on neither. Measured against a transmitter at −47 dBm sending a known
4.0049 frames per second, with one sync word set to its address and the other a
controlled distance away, out of ~30 frames each point could have received:

| distance | 1 bit | 2 bits | 4 bits | 8 bits | single word |
|---|---|---|---|---|---|
| frames | **0** | 3 | 18 | 20 | 21–24 |

Pairing `devnum_lo` `2k` and `2k+1` in set `k` — consecutive integers, one bit
apart — is free on the nRF and total deafness here, and it produces no error at
any layer: the window arms, the receiver runs, the command reports an ordinary
timeout, and the scheduler re-arms forever. So when a backend asks for
distance, `radiant_search.c` spreads each set's pair to `k` and `k ^ 0xFF`,
which is 8 bits apart, is an involution so the 128 sets still partition all 256
values exactly once, and keeps "which set holds device X" arithmetic rather
than a table.

The extreme is a *tracked* window with one filter. Setting
`syncWord1 = syncWord0` there, on the reasoning that the same word cannot match
anything the window did not ask for, is reasoning about a comparator: two
identical templates are zero bits apart, and that configuration measured 454
`EVENT_RX_FAIL` against one packet received. A one-group window sets
`syncWord1 = 0` instead, which turns the second correlator off.

The tracked merge honours the field too (scheduler rule 6).
`arm_rx_window()` will not put two filters in one window when their
hardware-matched bytes are 1 to `min_filter_hamming_bits - 1` bits apart. The
member gets its own window, or is reported MISSED, rather than leaving both
deaf. Distance 0 (one shared sync word) still merges. The predicate,
`radiant_rx_filters_separable()`, lives in the HAL header, so the scheduler,
the test fake and the cc26xx `rx_arm()` (which refuses such a window with
`ENOTSUP`) cannot disagree. Which builds the rule affects depends on how many
address bytes the hardware matches:

- **Default (short match, 2 bytes).** The sync word is the network address,
  `A6 C5` on every ANT+ channel, so ANT+-only tracking never meets the rule.
  It binds only on two networks whose addresses are 1-3 bits apart.
- **`ti_long_match.conf` (3 bytes, `A6 C5 devlo`).** For any `devnum_lo`, 92
  of the 256 possible partners (36 %) are 1-3 bits away. Those pairs do not
  share a window.

`max_filters` is the one to read twice. Wildcard search is **core-level policy
driven by the capability query**, and how it covers the 256 values of
`devnum_lo` depends on whether the backend can leave that byte to software:

- **Short match (the default, [ADR 0022](decisions.md#adr-0022)).** The nRF
  RADIO matches as few as 2 address bytes in hardware: `BALEN` 1 plus the
  prefix byte. Under `CONFIG_RADIANT_SEARCH_SHORT_MATCH` a search window
  matches `[A6 C5]` and receives `devnum_lo` as the first payload byte
  (`radiant_addr_split_rx_hw_len()`); the cc26xx does the same with a 16-bit
  sync word. The backend sets `caps.filter_wildcard_dev`, a
  `radiant_rx_filter.wild_last` filter accepts any last byte, and the sweep is
  one set on both radios.
- **Long match** (`long_match.conf` / `ti_long_match.conf`). The hardware
  matches the 3-byte address `[A6 C5 devnum_lo]`, so `devnum_lo` is part of
  the match. At `max_filters == 8`, `radiant_search.c` enumerates eight
  concrete addresses per window and sweeps **32 sets** to cover all 256
  values; at `max_filters == 2` the same policy code produces **128 sets**,
  with no HAL change.

Keeping the sweep in the core is also what keeps it *shared*: one sweep serves
every channel in SEARCHING at once, where a per-backend sweep would make eight
simultaneous long-match searches take ~64 s instead of ~8 s.

**`max_addr_groups` bounds tracked merging.** The nRF's eight logical
addresses are not eight independent addresses:
logical 0 is `BASE0 + AP0` and logical 1..7 are `BASE1 + AP1..AP7`, so a window
expresses at most **two distinct bases**. That falls out exactly right for
search and exactly wrong for tracking:

| Format | Address | Group | Prefix | Fits |
|---|---|---|---|---|
| Search, 3-byte | `[A6 C5 devnum_lo]` | `[A6 C5]`, shared by every filter | `devnum_lo` | **8** |
| Tracking, 5-byte | `[A6 C5 dnl dnh dtype]` | `[A6 C5 dnl dnh]` — carries the device number | `dtype` | **2** |

So two tracked channels share a window only if they have the same device
number, which is to say never. A scheduler that read `max_filters` for both
cases would build merged tracking windows of eight, the backend would refuse
every one with `RADIANT_RADIO_ENOTSUP`, and the refusal would be charged to
whichever channel led the merge. On a bench that reads as one healthy sensor
failing at random.

`radiant/tests/fake_radio.c` models the base constraint too, which is what lets
CI see this class of fault. **A mock more capable than the hardware certifies
the bug it was written to catch.**

ADR 0005's "32 sensors do not cost 32 windows" survives, with a corrected
number: sixteen windows rather than four. Merging still halves the cost; it does
not divide it by eight.

#### The merge reach, and why it is `min_arm_lead_us`

`radiant_sched.c`'s `arm_rx_window()` has five membership rules; rule 3 is the
one that reads a capability out of this table rather than a constant.

**Rule 3: every member must lie within the LEADER'S OWN window extended by the
merge reach, and the reach is `arm_lead()`** — not within the union accumulated
so far, which would let a chain of barely-touching windows walk the merged span
arbitrarily far. `could_join_armed()` mirrors the identical test, and the two
must agree exactly or a joinable channel either never triggers the rebuild that
would take it, or asks for one on every pass.

The reach is the arm lead because **`min_arm_lead_us` is an exclusion radius**.
`pass_step()` declares a receive window `DONE_MISSED` as soon as
`t_end < now + arm_lead`, so two windows closer together than the lead can never
be armed in sequence — merging is the only way to hear both, which is exactly
when the rule must say yes.

**Literal overlap is not enough.** It reaches only twice the tracked guard
(`radiant_channel_guard_us()`, 100 µs once locked) — about 200 µs. Everything
between that and the advertised lead would be a **bad band**: two tracked
channels landing there could neither merge nor be armed in sequence, so the
later one would be dropped deterministically every period until the two
masters' crystals drifted apart. It is invisible at one channel. With an
overlap rule it cost about 0.96 % of slots per channel at eight tracked
sensors, against a corroborating three-channel record of 0.43 / 1.24 / 0.41 %
versus 0.139 % for one ([evidence](evidence/adr/0016.md)).

The band is `max(0, L − 2G)` wide for an advertised lead `L` and a locked
guard `G` of 100 µs: zero on nRF54L15 (168 µs), 128 µs on nRF52840 (328 µs),
and 256 / 416 µs on the same parts with `CONFIG_RADIANT_PHY_LR_CODED=y`
(456 / 616 µs). Lowering the lead only narrows the band; tying the reach to the
lead removes it on every part.

What it costs: the merged window spans the dead gap between the pair rather
than only their overlap, so up to `arm_lead` of extra receive per merged pair
per period — about 0.07 % duty at 4 Hz, receive current, no airtime. Rule 4
(`RADIANT_SCHED_MERGE_SPAN_MAX_US`, 2000 µs) is unchanged and still bounds the
total span; a merged pair at Δ = 168 µs spans 368 µs.

**What it does not fix:** `max_addr_groups == 2` means a window holds two
tracked device numbers, so this rescues **pairs** — which is precisely the
pairwise bad band — and a three-way pile-up inside one lead still drops the
third. See [ADR 0016](decisions.md#adr-0016).

**When a pair cannot be served at all, the loser alternates** ([ADR 0024](decisions.md#adr-0024)).
A bounded receive that lost the last contention (expired behind another
operation, or was cut short by one) is served ahead of an earlier window that
would leave it unhearable, so neither channel loses two contended slots in a
row. The scheduler's own drops (`DONE_MISSED`, `DONE_ABORTED`) reach the host as
`EVENT_CHANNEL_COLLISION`, are charged like a denial and never count toward
`RX_FAIL_GO_TO_SEARCH`. A tracked window the arbiter refused (`DONE_DENIED`,
another radio stack took the slot) is reported the same way, never as
`RX_FAIL`; a denied master transmit stays
silent. Rule 4 caps the union only past the leader's open, so
when alternation makes the later channel the leader, the earlier one still
merges in behind it and both are heard. On a booking backend a booked window
does not give way (ADR 0024, decision 5). 0xF7 page 11 counts `slots_collided` and
`turn_yields`.

`radiant/tests/fake_radio.c`'s `min_arm_lead_us` is mutable for exactly this
reason: a preset with an unrealistic lead certifies the wrong geometry, which is
the trap `max_addr_groups` fell into above.

#### The truncated chunk's own tail

When `arm_next()` truncates a background scan chunk to fit in front of a
committed tracked window, the gap it leaves is **three** things, not two: the
lead the tracked window needs to be armed, the PHY reconfiguration between
them, and **the tail of the chunk being truncated**. A receive window does not
end at its `t_close`: `t_close` is the latest acceptable `t_sync`, and
`t_sync` is the end of the *address*, so a frame arriving at the last legal
instant still has its body and CRC to deliver and the receiver stays on for
them. Truncating to `committed - lead` would hand the entire lead to that tail
and leave the tracked window deaf; the measurement that showed it (a clean
50 % loss) is in
[evidence/backends/history.md](evidence/backends/history.md#the-tail-nobody-was-charged-for).

`fake_radio.c` ends an operation at its `t_close`, and real silicon does not.
So the guard is
`radiant_sched.test_a_truncated_scan_leaves_room_for_the_chunks_own_tail`,
which asserts the **schedule** — the gap between a truncated chunk's close and
the next tracked window's open — rather than the outcome a punctual mock cannot
produce.

The airtime half is derivable from the format and the scheduler computes it
(`radiant_frame_tail_us()`). Anything a backend holds *beyond* the frame is
`caps.rx_close_hold_us`, and the CC26x2 declares 508 µs of it.

### Reading arm leads, and the CC26x2 burst-retry reserve

How to measure a backend's leads: build with `CONFIG_RADIANT_DIAG_COUNTERS`
(on a dongle, `CONFIG_ANT_DONGLE_DIAG`) and read the 0xF7 pages with
`tools/ant_diag.py` before and after a workload ([ADR
0023](decisions.md#adr-0023)). Page 4's `min_lead_us` is the smallest
`at - now` any arm call reached the backend with. Page 2's `tx_margin_min_us`
is the smallest `t_start - earliest` `pass_step()` saw for a transmit slot:
negative means a transmit it reported MISSED, and by how much. The nRF
backend's 168/328 µs leads are component sums (see the caps table) and have not
been read through 0xF7.

A master burst on the CC26x2 needs two things from the core and the backend,
because either alone does nothing:

- **The acknowledgement window reserves the air that follows it.** A burst
  packet whose acknowledgement is missed is resent at data
  t_sync + REPLY_US + NEXT_PACKET_US (`retry_packet()`), and the next packet
  goes at the same instant. `arm_ack_window()` reserves `NEXT_PACKET_US`
  (1550 µs) past the window's close (`follow_on_us`), so both are budgeted the
  in-grant lead rather than a fresh arm's. A one-packet transfer (acknowledged
  data) has no next packet and is never retried, so it reserves nothing: under
  coex the reserve extends the RF core's `endTime` and holds the other
  client's air.
- **The non-coex cc26xx declares `min_arm_lead_in_grant_us` = 400 µs**
  (`IN_GRANT_LEAD_BASE_US`, computed as `CC26XX_IN_GRANT_LEAD_US`, between the
  150 µs `ARM_FLOOR_US` and the 600 µs `MIN_ARM_LEAD_BASE_US` that
  `MIN_ARM_LEAD_US` computes from; `radiant_radio_cc26xx.c`). The RF core is awake and nothing arbitrates, so a
  callback arm into reserved air does not owe the cold-arm cost.

Without the reserve, the CC26x2's 508 µs `rx_close_hold_us` puts the TIMEOUT
terminal the retry is armed from about 600 µs before the retry instant, the
same as `MIN_ARM_LEAD_US`, so the retry lands either side of the budget and the
transfer fails with no second chance. The nRF (168-328 µs lead, no close hold)
has a millisecond of room at the same point. The bursts that still fail against
a Garmin slave are unanswered retries, at the same class and rate as an nRF
master in the same room. The measurements are in
[evidence/backends/cc26x2-timing-2026-11-12.md](evidence/backends/cc26x2-timing-2026-11-12.md).

Under `CONFIG_RADIANT_BACKEND_CC26XX_COEX` the lead is ~1414 µs, so neither a
chained packet (ack + 1550) nor its retry can ever be armed in time from the
callback: master bursts cannot chain under coex at all. What that costs a real
coexisting build has not been measured against an 802.15.4 peer.

### TI coexistence

Selected by `CONFIG_RADIANT_BACKEND_CC26XX_COEX`, off by default. See
[ADR 0015](decisions.md#adr-0015) for the full design
and why it does not look like the nRF gate above — the short version is that
this part has no timeslot API to sit behind; coexistence is entirely a matter
of which RF-driver scheduling function posts a command
(`RF_postCmd`/`RF_scheduleCmd`) and what `RFCC26XX_schedulerPolicy`'s two
hooks decide when two clients' requests collide.

Two Kconfig symbols, not one: `..._MULTI_PATCH` swaps the RF core's resident
CPE patch to `rf_patch_cpe_multi_protocol` (mandatory once a second client
exists — the patch is fixed for the whole power cycle, see the ADR), and
`..._COEX` (which selects the patch symbol) additionally links
`radiant_radio_cc26xx_arb.c` and switches every arm call to
`RF_scheduleCmd`. Kept separate so the patch's own PHY cost is a build arm on
its own — see `docs/testing.md`'s four-arm table.

The second RF-core client is Zephyr's 802.15.4 driver (there is no BLE stack
for this part in this NCS version, and no DMM either — see the ADR). Unlike
the nRF side, the stock driver does not survive being preempted: it never
re-posts its background receive command. The fourth build arm therefore uses a
vendored fork, `radiant/coex154_ti/ieee802154_cc13xx_cc26xx.c`, which adds a
re-post branch and an `rx_active` flag; `ti_coex.conf` sets
`CONFIG_IEEE802154_CC13XX_CC26XX=n` so exactly one driver compiles. All four
arms build. Arms 2 and 3 (the patch alone, the scheduler alone) have run on
hardware; arm 4 has never run against a live 802.15.4 peer, so the fork's
re-post branch has never executed and the coexistence cost under real
contention is unmeasured.

### `t_sync` — the subtlest thing in the header

**Definition.** `t_sync` is the absolute time, on the HAL's microsecond
timebase, at which the *last bit of the on-air address was at the antenna*. Not
when the interrupt fired, not the end of the packet, not when a callback ran.
Every backend applies its own correction for demodulator group delay, filter
latency and event-capture offset, so that all of them report the same instant
for the same physical event.

**Why that instant.** It is the earliest point at which the frame is
identified, it is equally definable on transmit and on receive, and it is
independent of payload length and of PHY. Anchoring on the end of the packet
would make the reference move whenever a frame's length changed — which is
precisely what the extension axes do. Transmit is symmetric: a request names
the `t_sync` the frame should have and the backend works backwards through its
own ramp-up, preamble and address airtime, so a master's period is exact by
construction instead of silently carrying one backend's ramp-up time.

**Calibration is a measurement, not a datasheet number.** The correction
constant is measured per backend with a **wired two-board trigger**: one board
pulses a GPIO from its own address-sent event, the other captures that pulse on
the same timer it timestamps `t_sync` with, and the difference minus the known
cable and air delay is the constant. Re-measured for every new part and every
PHY, and each backend records its measured value and the date next to it. The
constants of two backends cannot be compared: nRF's is a delay in its transmit
chain and is taken off the start time, cc26xx's is how early its frame was and is
added. Both put the last address bit at the antenna at the requested `t_sync`.

**Rules the nRF, cc26xx and null backends share** are in `radiant/src/radiant_hal_shared.h`: the
refusal of malformed requests, the next operation id, which windows give way to
the arbiter, the nearest transmit power and two groups of diagnostic counters.
Register access and timing stay in each backend.

**The failure mode, which is silent — this is why the contract is written
down.** The channel state machine predicts the next master transmission from
previous `t_sync` values and centres the next RX window on the prediction. A
*constant* `t_sync` error **cancels out of the period estimate**, so the drift
PLL still locks and nothing looks wrong — but it shifts every predicted window
by that amount, eating the guard on one side and enlarging it on the other. The
window keeps catching packets until offset plus jitter reaches the edge, at
which point yield falls. There is no error code, no CRC failure, no log line:
swapping backends simply changes RX yield **by a few tenths of a percent — the
same order as the bench's characterised ~0.4 % collision floor**, which is
precisely the range in which a real regression is easiest to mistake for noise.

**The other consumer.** Extended message lib config `0xE0` reports channel ID,
RSSI and an RX timestamp to the host. That timestamp MUST derive from `t_sync`
and MUST NOT come from a host-side or thread-context clock. It is what makes
the timing figure read 0.009 ms on the radio clock rather than the ~2.6 ms a
host clock sees through USB jitter, and it is what the A/B `timing` gate in
[`testing.md`](testing.md) is read against. A backend with
`has_sync_timestamp == false` must still fill `t_sync` best-effort and MUST
clear `t_sync_exact`, so the `0xE0` timestamp's advertised accuracy degrades
instead of a worse number being reported quietly as if it were the good one.

### Other conventions worth knowing before you write a backend

- **Time never wraps for the core.** `radiant_time_t` is 64-bit absolute
  microseconds — 584,000 years — so the core may subtract two timestamps
  freely. A backend whose counter is narrower must extend it, and this is not
  hypothetical: **`RAIL_Time_t` is 32-bit microseconds and wraps every
  ~71.6 minutes**, so the EFR32 backend owns a wrap-extension counter. Putting
  that duty in the backend is the point of the rule — a dongle left plugged in
  over a weekend must not acquire a scheduling bug at minute 72.
- **CRC is expressed as a value, not a register**: width 16, poly `0x1021`
  (normal form — the implicit x^16 term is *not* part of the value, and a
  backend whose register wants `0x11021` translates it itself), init `0xFFFF`,
  no reflection, no final XOR, covering the on-air address bytes as well as the
  body.
- **Callbacks run in radio interrupt context**, at the highest priority the
  backend uses — not a work queue, not a thread. That is deliberate and will
  not change: re-arming the next operation from inside the completion callback
  is the low-jitter path and the only one that reliably meets an
  acknowledged-data turnaround. A callback may arm, abort, read the clock and
  signal an ISR-safe object; it must not block, must not retain `event->body`
  past the return, and must not do work proportional to anything.
- **One operation at a time**, with every accepted arm call producing exactly
  one terminal event, and an operation id on every event so a late event from a
  cancelled operation is recognisable rather than merely surprising.

### The EFR32 CRC finding

RAIL's CRC engine starts *after* the sync word, but ANT's CRC covers the
network address. That looks like an immediate disqualification for hardware CRC
on EFR32, and it is not, because CCITT-FALSE chains: running the CRC over a
**constant** 2-byte prefix `A6 C5` from init `0xFFFF` yields `0x233E`, so a
backend that sets `CRCINIT = 0x233E` and lets hardware CRC the remaining 13
bytes produces ANT's exact CRC over all 15. K3 derived this; it is reproduced
here because it decides whether an EFR32 backend pays a per-frame software CRC.

```
CRC-16/CCITT-FALSE(A6 C5)                     = 0x233E
CRC(init 0xFFFF, [A6 C5] + 13 bytes)          = CRC(init 0x233E, those 13 bytes)
```

**It only holds while the covered prefix is constant.** A 4-byte sync word
containing the device number varies per channel, so nothing can be folded and
the CRC must be computed in software — identical semantics, more CPU per frame,
and no hardware suppression of noise-triggered matches. That is exactly what
`caps.crc_in_hw` reports, and why it is a capability rather than an assumption.

---

### The long-range coded PHY

[ADR 0007](decisions.md#adr-0007) is the decision. The PHY is compiled in only
with `CONFIG_RADIANT_PHY_LR_CODED=y` (default n) on a part that has
`RADIO_MODE_MODE_Ble_LR125Kbit`; a stock ANT+ image advertises one PHY.

**Airtime.** FEC block 1 is always coded at S=8, whatever the data rate, and
carries the preamble, the access address, the coding indicator and TERM1:

| FEC block 1 | bits | µs at 8 µs/bit |
|---|---|---|
| preamble | 10 | 80 |
| access address | 32 | 256 |
| coding indicator | 2 | 16 |
| TERM1 | 3 | 24 |
| **total** | | **376** |

The format carries a four-byte address (free, inside FEC block 1) and a body
`[length][device type][transmission type][control]` + payload. FEC block 2 is
(body + 2 CRC bytes) × 64 µs + TERM2 24 µs:

| payload | body | frame at S=8 |
|---|---|---|
| 0 | 4 | 784 µs |
| 8 | 12 | **1296 µs** |
| 36 (longest) | 40 | **3088 µs** |

`radiant_frame_airtime_us()` is the single implementation of this, and
`test_lr.c` pins all three rows. Because the fixed 376 µs dominates, S=2 would
be only 1.64×, 2.14× and 2.93× cheaper than S=8 for these three rows (the
8-byte frame: 1296 µs against 606 µs); S=2 stays a reserved value in the schedule
block's coding field (`0` uncoded, `1` S=8, `2` S=2) and
`radiant_profile_sched_coding_implemented()` returns false for it.

**Length extension.** `RADIANT_FRAME_CFG_LR` is the one format whose length is
read from the frame (`RADIANT_LEN_FROM_BODY`): the length byte is at an offset
this project chose, in a body it defined. It is permitted only on this PHY,
because a stock receiver cannot demodulate coded PHY at all. An LR channel
never joins a merged 1 M window (`radiant_sched.c`'s membership rule is pointer
equality on the format), so the per-window cost that ruled out longer ANT
frames does not arise.

**Bounded by airtime.** `max_body_len` on the LR format is 40
(`RADIANT_RADIO_BODY_MAX`), a 4-byte header plus 36 payload bytes; both 1 M
formats stay static at 10 and 12 body bytes. A node's frame must stay under
25 % of its channel period at its announced rate, enforced by encoder refusal
in `radiant_profile_sched_check()`. The longest frame (3088 µs) needs a period
of at least 12.35 ms, so the bound engages only above ~81 Hz; `test_lr.c` pins
the boundary one count either side.

**`phy_switch_us` is a scheduling cost spent only on a change.**
`radiant_sched.c` adds it as extra arm lead on the first operation after the
PHY changes, never on an operation that stays on the PHY the radio is already
configured for. The coded PHY's longer air lead is a different thing: FEC
block 1 puts `t_sync` 336 µs after the start of transmission, against 48 µs at
1 M, owed on every coded operation, so it lives in `min_arm_lead_us`, which
advertises the worse of the two PHYs. On nRF a mode change is a handful of
register writes `format_write()` performs on every arm anyway; the value is set
small and non-zero (20 µs, bounded, not measured) so the scheduler's PHY
budgeting is live code.

**nRF52840 erratum 191** (high packet error rate on the coded PHY): Nordic's
register write goes with every mode write, set for the coded mode and cleared
for any other, and it is cleared before the RADIO returns to another stack.
Compiled only with the coded PHY. Not yet measured on air.

### Diagnostic counters (0xF7)

[ADR 0023](decisions.md#adr-0023) is the decision; the wire description is
generated into [`ant-serial-protocol.md`](ant-serial-protocol.md) from
`protocol/ant_wire.yaml`, and the layout is
`radiant/include/radiant/radiant_diag.h`. Built behind
`CONFIG_RADIANT_DIAG_COUNTERS` (on the dongles, `CONFIG_ANT_DONGLE_DIAG`), both
default n. Pages 0-2 and 5-6 are counted in the core and mean the same on every
backend; the backend's fields come from one hook, `radiant_radio_diag_get()`,
with a fixed index table both backends fill. `tools/ant_diag.py` reads them.

| page | source | `[4..7]` | `[8..11]` | `[12..15]` | `[16..19]` | `[20..23]` | `[24..27]` | `[28..31]` | `[32..35]` |
|---|---|---|---|---|---|---|---|---|---|
| 0 api | `radiant_api_stats` | sched_dones | sched_missed | sched_failed | sched_denied | slots_missed | slots_denied | rx_sched_events | xfer_no_ack |
| 1 master turnaround | new, api | posted | refused by the scheduler | skipped (no id/address) | turn dropped (not TRACKING) | done OK | done MISSED | done DENIED/FAILED/ABORTED | frames in a MASTER_RX slot |
| 2 transfer/sched | new, burst + `radiant_sched_stats` | continuation submits | continuation late | turnaround min µs | turnaround max µs | TX expiries in `pass_step` | worst TX margin µs (i32) | sched arm_rejected | sched missed |
| 3 backend A | `radiant_radio_diag_get()` | RX posted | RX refused | terminal OK | terminal empty | terminal error | status-error count | last error status | sync entries |
| 4 backend B | `radiant_radio_diag_get()` | sw-address mismatch | window-test drops | CRC fails | alternate-sync hits | RX not-OK/ignored | RX buffer full | drain latency max µs | min arm lead seen µs |
| 5 search A | `radiant_search_stats` | windows | sets_advanced | sweeps | frames_ok | crc_fail | acquired | scan_reports | timeouts |
| 6 search B | `radiant_search_stats` | cache_steers | cache_acquires | permit_rejected | rssi_rejected | decode_failed | bad_filter_index | late_events | sets_advanced_uncovered |
| 7 search/track hand-off | `radiant_radio_diag_get()` [4..15] and [28..35], `radiant_sched.c` [16..27] | search frame cut by the chunk's close | search frame cut by an abort | search END within 300 µs of the close | bounded RX armed opening late | worst such lateness µs | bounded RX expired behind a scan chunk | transmit refused: start compare behind the counter | receive window refused: start compare behind the counter |
| 8 timing | `radiant_radio_diag_get()` [4..19] and [32..35], `radiant_sched.c` [20..31] | frames in the longest drain | longest one-entry work µs (callback excluded) | longest software CRC µs | longest synchronous rx callback µs | longest scheduler pass µs (interrupts off) | most `pass_step()` iterations in one pass | passes over 100 µs | drains over 250 µs |
| 9 pass breakdown | `radiant_sched.c` [4..23], `radiant_radio_diag_get()` [24..35] | expiry sweep µs | arm decision µs (backend call and done callbacks excluded) | backend arm calls µs | `notify_done()` callbacks µs, per scheduler entry (a pass, or a backend callback's body) | `book_ahead()` µs | pass `now` → backend `now` µs | smallest early-check slack µs (i32, `0x7FFFFFFF` = no sample yet) | early-check ETIME refusals |
| 10 receive integrity | `radiant_api_stats` [4..19], `radiant_radio_diag_get()` [20..35] | crc_repaired | crc_unrepairable | crc_repair_refuted | crc_repair_implausible | frames dropped by the late-ISR guard (nRF) | worst END-interrupt lateness µs (nRF) | longest `rx_t_sync()` µs (cc26xx) | longest `rx_match()` + copies µs (cc26xx) |
| 11 scheduler contention | `radiant_sched_stats` [4..27] and [32..35], `radiant_api_stats` [28..31] | windows_merged | preempted | replans | arm_rejected | tx_armed | stale_events | slots_collided (ADR 0024) | turn_yields (ADR 0024) |
| 12 stale events by site | `radiant_sched.c` [4..23] | receive event with a frame, op retired | other receive event, op retired | frame with a filter index the window lacked | transmit event, op retired | energy-detect event, op retired (`0xFFFFFFFF` without `CONFIG_RADIANT_ED_SCAN`) | `crc_bit_dir`: bits 0-15 received 1 where 0 was sent, bits 16-31 received 0 where 1 was sent | `crc_syn_0_7`: CRC-field repairs by syndrome bit pair, one byte each | `crc_syn_8_15`: the same for syndrome bits 8-15 |
| 13 transfer outcomes | `radiant_api_stats` [4..27] | transfers the watchdog terminated | held slave command expired with no opener (tracking, or still searching if accepted while searching) | held slave command failed at RX_FAIL_GO_TO_SEARCH | held slave command sent from the reacquiring frame | failed on a wrong acknowledgement | engine or radio refused to start | not a transfer: CRC repairs refused by the payload history (`0xFFFFFFFF` without `CONFIG_RADIANT_CRC_REPAIR`) | reserved |

`sets_advanced_uncovered` is `0xFFFFFFFF` without `CONFIG_RADIANT_SEARCH_COVERAGE`.

Page 12 fields 5-7 (`[24..35]`) read `0xFFFFFFFF` unless the image has
`CONFIG_RADIANT_DIAG_CRC_BITS` (default n). With it they say which bit each
repaired-and-delivered frame (page 10 field 0) had flipped; the counts
saturate at 65534 / 254, so a field is never all-ones. Field 6 byte 0 is
syndrome bits {0,1}, the frame's last two bits on air, through field 7
byte 3 = bits {14,15}; repairs in the body are field 5's sum minus fields 6
and 7. The layout comment in `radiant_diag.h` is the reference.

Page 4 "alternate-sync hits" on cc26xx counts `syncWordId == 1` in a window
with one sync group. The one-group window sets `syncWord1 = 0`, which turns
the second correlator off, so the field reads 0 and a non-zero value is an
anomaly.

## EFR32: accommodated in the shape, not built

The six rules above are what make a Silicon Labs EFR32 backend a later addition
rather than a redesign, and three of them were written with RAIL specifically in
view: the 32-bit `RAIL_Time_t` wrap, the two-sync-word `max_filters` limit that
turns the 32-set sweep of a long-match build into 128 without touching the core, and the CRC folding
that decides whether hardware CRC is usable at all.

**Three of those six are tested for real, on different silicon.** The
CC13x2/CC26x2 backend is built, runs, and reaches all three: its timer is a
32-bit RAT that wraps every 1073 s, it has exactly two sync words and sweeps
128 sets in a long-match build (the default short match needs one set,
[ADR 0022](decisions.md#adr-0022)), and its CRC engine cannot express ANT's so the CRC is folded
into software. All three held without a HAL change. What did *not* hold was a
constraint none of the six anticipated — how far apart two simultaneously
armed addresses have to be — and
[ADR 0014](decisions.md#adr-0014) records what the
whole exercise cost. Anyone starting the EFR32 backend should read it first:
RAIL matches sync words with a correlator too, and
`caps.min_filter_hamming_bits` is currently 0 in the RAIL column because it is
*unmeasured*, not because it is known to be unconstrained.

**It is not built, and the reason it is not chosen is a number that has not
been measured.** Silicon Labs' ~-105 dBm sensitivity figure
for the xG24 is quoted for **BLE 1M** — 1 Mbps at 250 kHz deviation. ANT is
1 Mbps at ~170 kHz deviation, a different RX filter bandwidth, so the number
does not transfer, and the figure for an ANT-compatible PHY is not yet
measured. Measuring it means deriving it from the Radio Configurator and
confirming it on the bench against the nRF52840, on the same attenuated link,
transmitter and method as the Phase 4 baseline; the result, a dBm or
attenuation-equivalent figure for the ANT PHY on both parts, belongs in this
document. Committing to EFR32 on a sensitivity argument before that is
exactly the kind of assumption that costs months if the real gain is 6 dB
rather than 10.

Nothing in `radiant` waits on it.

## Backends not pursued

- **nRF24L01+**: not selected, though the frame mapping onto ShockBurst is what
  validates the whole design (the nRF24AP2 was an ANT MCU bonded to an
  nRF24L01+ core), and the HAL would not preclude one.
- **SX1280** (2.4 GHz LoRa): it can do ANT's PHY, but its CRC covers the
  payload only, so it needs software CRC; it lands near −93 dBm, worse than the
  nRF52840; and the CSS long-range mode that makes LoRa interesting is unusable
  for ANT. A two-radio gateway (ANT on 2.4 GHz, LoRa sub-GHz backhaul) is an
  *application* of the telemetry envelope, not a backend.
- **A 2 Mbps mode**: saves ~2 µA and costs ~3 dB of sensitivity, the wrong
  trade for every stated goal.
- **nRF5340 under `sdk-ant`**: sdk-ant needs a whole RPC subsystem for the
  cross-core RADIO, which is why `apps/common/ant_serial_bridge.c` branches on
  `CONFIG_ANT_NP_HOST`. `radiant` has no such constraint and runs on the
  network core; see below.

### `radiant` on the nRF5340 network core

The nRF5340 DK is a working ANT+ endpoint on the **network core**, built as
`apps/dongle -b nrf5340dk/nrf5340/cpunet -- -DANT_RADIO=core
-DRADIANT_BACKEND=nrf`. It opens, searches, acquires and tracks a
bicycle-power transmitter on an nRF54L15 DK with no measurable loss: channel
tracking, not the promiscuous capture of Spike B (the on-air record is in
[evidence/backends/history.md](evidence/backends/history.md#radiant-on-the-nrf5340-network-core)).

The port is small because almost everything in `radiant_radio_nrf.c` is
feature-detected against MDK symbols rather than against Zephyr SoC symbols —
`DPPIC_PRESENT` (the `PUBLISH_`/`SUBSCRIBE_` endpoint layer),
`RADIO_MODECNF0_RU_Msk` (fast ramp-up), `RADIO_MODE_MODE_Nrf_1Mbit` (the ANT
PHY). All three are satisfied on this core. What is specific to it:

1. **Timing constants**, the one genuinely per-series `#if` chain: a
   `SOC_COMPATIBLE_NRF53X` branch with `ARM_SETUP_US = 280`, bracketed from
   Nordic's own `nrf_802154_delayed_trx.c` figures, which rate NRF53 *slower*
   to set up a delayed operation (360/290 µs) than NRF52 (270/270) despite the
   same 64 MHz clock.
2. **`depends on … || SOC_COMPATIBLE_NRF53X`** in `radiant/Kconfig`.
3. **Transmit power**, the only genuine hardware *gap*. This core's RADIO has
   **no positive TXPOWER setting at all** — `0dBm` and then only negative,
   where nRF52840 and nRF54L15 both carry the full +2…+8 dBm ladder and
   nRF52832, nRF52810 and nRF52805 stop at +4 dBm.
   `RADIANT_NRF_TXP_MAX_DBM` feeds both the table and `caps.tx_power_max_dbm`,
   because the core clamps requested power against caps and a caps value of 8
   on a part whose ceiling is 0 would report success at a power never
   transmitted.

**That 8 dB matters when comparing loss figures.** An nRF5340 endpoint
transmits up to 8 dB weaker than a Feather at the same requested power, so a
number measured on one is not comparable with the other without accounting
for it.

**There is no USB.** The USB device peripheral is a `cpuapp` peripheral and
the RADIO is a `cpunet` peripheral, so no single image holds both, and the two
board files split the board accordingly: `nrf5340dk_nrf5340_cpuapp.conf` is USB
with no radio (descriptor and enumeration work), `nrf5340dk_nrf5340_cpunet.conf`
is radio with ANT serial out a UART. Joining them needs an IPC byte transport
plus an app-core USB bridge — the `ant_transport.h` seam is the right shape for
it, but it is two images, sysbuild wiring and a bench cycle, and it has not
been attempted.

The cpunet image also needs `apps/dongle/nrf5340_appcore` programmed
alongside it: `RESET.NETWORK.FORCEOFF` and the `PIN_CNF[n].MCUSEL` grant for
uart0's pins are both application-core-only jobs. Without it the image runs
perfectly and talks to nothing.

---

## Transports

The bridge does not know what carries its bytes. It needs a byte sink, a byte
source, and a way to signal that it has drained its input —
[ant_transport.h](../apps/common/ant_transport.h) — and exactly one of three
implementations is compiled in, chosen by `CONFIG_ANT_DONGLE_TRANSPORT_*`.

| Transport | Where it applies | Status |
|---|---|---|
| `USB_LEGACY` | nRF52/nRF53 — anything with a Nordic USBD peripheral | The shipping build. Verified against Zwift |
| `USB_NEXT` | Same, plus every nRF54 part that has USB at all | Verified on a Feather against a real host; DWC2 itself untested |
| `UART` | Parts with no USB device peripheral, e.g. nRF54L15 | Runs on the nRF54L15 DK as a host-driven ANT endpoint (see [nRF54 builds](#nrf54-builds)) |

The default follows the devicetree rather than the board name: a
`nordic,nrf-usbd` node selects the legacy stack, an `snps,dwc2` node selects the
new one, and neither means the part has no USB device peripheral and the ANT
serial protocol goes out a UART instead. CI asserts the resulting choice per
board, because a defaulted-from-hardware decision fails silently — a renamed
node would just quietly build something else.

**The new stack is not an upgrade, it is a requirement.** Every nRF54 part with
USB carries a DesignWare DWC2 controller, and Zephyr's only DWC2 driver is
[udc_dwc2.c](https://github.com/zephyrproject-rtos/zephyr/blob/main/drivers/usb/udc/udc_dwc2.c),
which belongs to the new stack. There is no `usb_dc_dwc2.c`. So on those parts
the legacy stack is not older-but-available, it is absent.

That is also why nRF52840 has not been moved over. The legacy build is the one
with hours on it against Zwift, and the new stack buys nothing there — the same
controller, the same descriptors, the same endpoints. What it buys is that
`usb_ant_class_next.c` can be tested on hardware that exists, ahead of hardware
that does not, and that the two can be measured against each other:

```powershell
west -z C:\ncs\v3.4.3\zephyr build -s C:\Users\Colin\ant_dongle\apps\dongle `
  -d C:\Users\Colin\ant_dongle\build\feather_next `
  -b adafruit_feather_nrf52840/nrf52840/uf2 -p always -- "-DEXTRA_CONF_FILE=next.conf"
```

That build enumerates as the same `0FCF:1009` with the same 16-character serial
and passes `ant_probe.py` and `ant_scan.py` identically to the legacy one. One
Kconfig warning is expected and harmless — `USB_NRFX_ATTACHED_EVENT_DELAY` lives
inside `if USB_DEVICE_DRIVER` and so does not exist in a new-stack build;
[next.conf](../apps/dongle/next.conf) explains why it needs no replacement.

One respect in which the impersonation stops being exact: DWC2 is a high-speed
controller, so an nRF54LM20A dongle enumerates at 480 Mbit/s with 512-byte bulk
endpoints where a retail stick is full speed with 64. The frames are identical
and libusb hides the packet size, but it is a visible difference.

### Which stack is faster

[`tools/ant_bench.py`](../tools/ant_bench.py) times `request capabilities` round
trips — the cheapest message with a guaranteed reply and no side effects, so
what it measures is the USB path and the bridge, not the radio. Four runs of
500 requests each, same Feather, same host, same session:

| | Legacy | New (USBD) |
|---|---|---|
| Latency mean | **0.381 ms** | 0.436 ms |
| Latency p50 | **0.361 ms** | 0.417 ms |
| Latency p90 | **0.449 ms** | 0.479 ms |
| Latency p99 | 0.796 ms | **0.787 ms** |
| Worst case seen | 2.137 ms | **1.274 ms** |
| Throughput, depth 8 | **3334 msg/s** | 2423 msg/s |
| Timeouts | 0 | 0 |
| Flash | **115 960 B** | 125 720 B |
| RAM | 42 880 B | **41 280 B** |

Run-to-run spread was under 2% on the legacy build and under 6% on the new one,
so the gaps in the central figures are real: the new stack is about 15% slower
per round trip and about 27% lower in sustained throughput, and costs ~9.8 KB
more flash while saving ~1.6 KB of RAM. Its only repeatable advantage is a
tighter worst case; p99 is a tie.

**None of this matters for the workload.** Eight ANT+ channels at 4 Hz is
32 messages a second, and the slower of the two stacks does 2400 — a margin of
75×. Both are latency-irrelevant against ANT's 250 ms message period. So the
numbers are not an argument for switching, and not much of an argument against
one either; they exist so the choice is not made on a guess.

What would eventually force the move is that the legacy stack is deprecated —
every build of it prints `Deprecated symbol USB_DEVICE_STACK is enabled` — and
one Zephyr release will remove it. Until then, shipping images stay on the
stack with hours on it against a real application, because being 27% faster at
something with 75× headroom is worth less than being known-good.

### The serial number the host sees

`CONFIG_USB_DEVICE_SN` is not the serial a host sees, despite looking like it.
Zephyr's `usb_update_sn_string_descriptor()` replaces it at runtime with the
HWINFO device ID — the nRF52840's 8-byte FICR DEVICEID — so every dongle has
has a per-unit serial. What the literal controls is how much of it survives:
Zephyr keeps the low `sizeof(SN)/2` bytes and then copies only `strlen(SN)`
characters of the hex, so a 7-character literal such as `"ANT0001"` truncates a
16-character ID to `183A618` and logs a length-mismatch warning on every boot.
The literal is a 16-character placeholder, the width that matches DEVICEID
exactly.

That per-unit serial is what `--serial` selects between when two boards
enumerate as the same `0FCF:1009`, which is every two-board bench run in
[`testing.md`](testing.md).

The ANT-level serial is a different value: the one `MESG_REQUEST` for `0x61`
returns (four bytes, little-endian), and `0xC6` returns the same plus a `0x00`.
The radiant backend's `radiant_ant_serial_number_get()` takes the last four bytes of
the same HWINFO ID, so on nRF it equals the **last eight hex digits** of the
USB serial. `tools/ant_probe.py` checks that. On the CC26xx, HWINFO returns
the IEEE MAC, so the value is its low four bytes. Both reply shapes come from
a real Garmin stick (the Zwift session in
[`archive/captures/README.md`](../archive/captures/README.md#real-exchanges-to-look-at)). Zwift asks for
both right after its reset. The sdk-ant backend has no serial to give, so it
refuses both and keeps `CAPABILITIES_SERIAL_NUMBER_ENABLED` clear. The stub
returns the fixed value `0x53545542` ("STUB").

---

## Build targets

The base build, the toolchain pairing and the flashing step are in the
[README](../README.md#building-from-source); this section is the per-target
detail — the board-specific reasoning that is worth more than the command
lines it surrounds. Every one of these is built by
[`scripts/build_all.ps1`](../scripts/build_all.ps1) in one pass.

> **The SDK is NCS v3.4.3.** Shipping images are cut from the clean-room
> backend and `build_all.ps1` defaults to v3.4.3. Only `-Backend sdk_ant`, the
> comparison build, needs `-NcsVersion v3.2.4`, and it needs it explicitly (see
> [Stub build](#stub-build) for why).
>
> **The Feather target carries the RGB activity indicator.** Its release row
> applies `rgb.conf` together with `-DEXTRA_DTC_OVERLAY_FILE=rgb_feather.overlay`;
> either without the other fails the build by design. There is no separate
> `feather_rgb` image: one Feather build of shipping shape, not two.
>
> **Every other target shows the same signal on its mono `led0`.** A 30 ms flash
> whose gap shortens from 4 s to 150 ms as sensor traffic rises, off the same
> counter and the same curve — see `apps/common/Kconfig.heartbeat_led`, and
> `CONFIG_ANT_DONGLE_HEARTBEAT_LED=n` for a build with no LED activity at all.
> On the Feather the NeoPixel takes that signal and the mono LED keeps a flat
> flash: the counter is drained by whoever reads it, so it has exactly one
> reader per image and `CONFIG_ANT_DONGLE_ACTIVITY_CLAIMED` enforces that in
> Kconfig rather than in a comment.

### nRF52840 Dongle build

Same source, different board target, and a DFU package instead of a UF2:

```powershell
west -z C:\ncs\v3.4.3\zephyr build -s C:\Users\Colin\ant_dongle\apps\dongle `
  -d C:\Users\Colin\ant_dongle\build\dongle `
  -b nrf52840dongle/nrf52840 -p always

.\scripts\package_dfu.ps1     # -> dist\radiant_dongle_nrf52840dongle.zip
```

The package is unsigned, which is correct here: the dongle ships a
signature-less bootloader, and that is why it takes firmware with no debugger
and no cable. `package_dfu.ps1` refuses an image that does not start at
`0x1000` — a Feather build starts at `0x26000` and would otherwise package
happily into a zip that installs cleanly and then does nothing.

[`boards/nrf52840dongle_nrf52840.conf`](../apps/dongle/boards/nrf52840dongle_nrf52840.conf)
settles the two differences: no UF2 output, and `CONFIG_USE_DT_CODE_PARTITION`
left *off* so the offset comes out `0x1000` rather than the `slot0_partition`
the board's devicetree names for MCUboot, which we do not use.

### Pro Micro nRF52840 build

The board's own `/uf2` variant already sets `CONFIG_BUILD_OUTPUT_UF2` and takes
its offset from `nrf52840_partition_uf2_sdv6.dtsi`, the same `0x26000` layout
the Feather uses — so it shares
[`pm_static_nrf52840_uf2_sdv6.yml`](../apps/dongle/pm_static_nrf52840_uf2_sdv6.yml) and needs
no map of its own. Build two images:

```powershell
west -z C:\ncs\v3.4.3\zephyr build -s C:\Users\Colin\ant_dongle\apps\dongle `
  -d C:\Users\Colin\ant_dongle\build\promicro `
  -b promicro_nrf52840/nrf52840/uf2 -p always

west -z C:\ncs\v3.4.3\zephyr build -s C:\Users\Colin\ant_dongle\apps\dongle `
  -d C:\Users\Colin\ant_dongle\build\promicro_synth `
  -b promicro_nrf52840/nrf52840/uf2 -p always -- "-DEXTRA_CONF_FILE=synth.conf"
```

The default uses the 32.768 kHz crystal. `synth.conf` derives that clock from
the 32 MHz crystal instead, for boards that do not have one — see the file for
what it costs and why it is not the default.

Two images rather than one because there is no way to detect this at build
time and no good way to fail at run time: without the crystal the LFXO simply
never starts, `ant_init()` never returns, and USB never comes up. The board
looks dead. Shipping both makes that a one-file retry instead of a diagnosis.

### nRF54 builds

Two nRF54 targets exist. Neither is a product yet — cheap nRF54 dongles are not
on sale — and both build with the `core` radio like every other target.

```powershell
west -z C:\ncs\v3.4.3\zephyr build -s C:\Users\Colin\ant_dongle\apps\dongle `
  -d C:\Users\Colin\ant_dongle\build\l15 -b nrf54l15dk/nrf54l15/cpuapp -p always

west -z C:\ncs\v3.4.3\zephyr build -s C:\Users\Colin\ant_dongle\apps\dongle `
  -d C:\Users\Colin\ant_dongle\build\lm20 -b nrf54lm20dk/nrf54lm20a/cpuapp -p always
```

**nRF54L15 has no USB device peripheral at all.** This is not a DK leaving a
connector unpopulated — there is no `usbd` node and no `usbhs` node in
`nrf54l_05_10_15_cpuapp.dtsi`, because there is nothing on the die. The L05 and L10 are
the same. So that target cannot be a dongle, and it is built with the UART
transport instead: `uart30` is the DK's other VCOM, so the ANT byte stream and
the log leave the board as two separate COM ports over the one debugger cable.
Point the tools at it with `--port`:

```powershell
python tools\ant_probe.py --port COM8
python tools\ant_scan.py  --port COM8 --seconds 30
```

That target runs on hardware as a host-driven ANT endpoint over the UART
transport: bench sittings drive the DK over COM8 as an ANT+ endpoint (master
or slave) ([ADR 0012 evidence](evidence/adr/0012.md),
[treadmill record](evidence/treadmill/section7-history.md)). It covers the
half the nRF52840 boards cannot — ANT, MPSL and the clock on nRF54L silicon.

**nRF54LM20A is the one nRF54L part that does have USB**, as `usbhs@5a000`,
`compatible = "nordic,nrf-usbhs-nrf54l", "snps,dwc2"`, wired up by the DK as
`zephyr_udc0`. That target is a real dongle build and uses the new USB stack
because DWC2 leaves no alternative. Build-only so far — no hardware here.

**The Seeed XIAO nRF54LM20A does not wire that USB.** Its USB-C port belongs to
a SAMD11 that runs a CMSIS-DAP debugger and a serial bridge, so the XIAO is a
UART target: `uart20` at 57600, through the SAMD11's CDC port. The board is
backported from upstream Zephyr into `boards/seeed/xiao_nrf54lm20a/` (pass
`-DBOARD_ROOT=<repo>`), is flashed with `scripts/flash_xiao.ps1`, and runs the
RGB LED as three `pwm20` channels (`rgb_xiao_nrf54lm20a.overlay`). Verified
2026-12-12: `ant_probe` passes over COM13; `ant_verify` against a 200 W power
simulator heard 482 of 482 broadcasts, with a same-window Garmin control at
480 of 482; `ant_conformance` matches the nRF reference transcript record for
record. Replacing the SAMD11 firmware to make it a USB stick needs an SWD probe
on the back pads, so a USB stick on this SoC needs a different board
([gotchas](gotchas.md#xiao-nrf54lm20a)).

Flashing either DK needs SEGGER J-Link installed. Without it `nrfutil device
list` still finds the board over its board-controller interface, and the
`JLINK` mass-storage volume will accept a copied hex and then reject it with
`FAIL.TXT: The currently active SWD interface does not support MSD drag and
drop` — which reads like a broken image rather than a missing tool.

### nRF54L needs a real 32.768 kHz crystal

On nRF52840, a board that omits the crystal can still be a dongle: build with
[synth.conf](../apps/dongle/synth.conf) and the low-frequency clock is derived from the 32 MHz
crystal the radio already requires. **That fallback does not work on nRF54L,
and the way it fails is the problem.**

Measured on an nRF54L15 DK against a live power meter, alternating builds in
one sitting (no archived log; the table was recorded with the change that added
the `BUILD_ASSERT`, commit 45dec2fc):

| Build | Broadcasts heard in 30 s |
|---|---|
| XTAL | 14 |
| SYNTH | **0** |
| XTAL | 14 |

Nothing reports a fault. `LFSYNT` is a real value in the nRF54L register map,
the clock starts, `ant_init()` returns 0, and every channel command is
acknowledged — the radio simply never receives anything. A dongle built this
way looks perfectly healthy to a host and is deaf.

The mechanism is not established, and on nRF52840 the same configuration works
and stays supported. But because the failure is silent, `apps/dongle/src/main.c` carries a
`BUILD_ASSERT` that refuses the nRF54L + SYNTH combination outright rather than
warning about it.

The practical consequence is a purchasing criterion: **an nRF54 board without a
32.768 kHz crystal cannot be made into an ANT dongle in software.** On nRF52840
a missing crystal at least announces itself, because the board never enumerates
at all. On nRF54L it would enumerate, pass `ant_probe.py`, and hear nothing.

### Stub build

`stub.conf` compiles `apps/common/ant_radio_stub.c` in place of the radio and turns on the MS
OS descriptors, so the USB half builds and enumerates against whatever NCS you
have installed. Useful for working on the USB class, or for USB debugging on a
board sdk-ant does not target:

```powershell
. .\scripts\env.ps1 -NcsVersion v3.4.3
Push-Location C:\ncs\v3.4.3
west -z C:\ncs\v3.4.3\zephyr build -s C:\Users\Colin\ant_dongle\apps\dongle `
  -d C:\Users\Colin\ant_dongle\build\stub `
  -b adafruit_feather_nrf52840/nrf52840/uf2 -p always -- "-DEXTRA_CONF_FILE=stub.conf"
Pop-Location
```

The stub links no `libant.a`, so like every `core` target it builds with the
current NCS. Only the `sdk_ant` comparison build is pinned, to **NCS v3.2.4,
toolchain bundle `fd21892d0f`**: sdk-ant v2.1.0's Kconfig keys `ANT_LIB_DIR` off
`CONFIG_SOC_SERIES_NRF52X`, and Zephyr 4.4 in v3.4.0 renamed that symbol to
`CONFIG_SOC_SERIES_NRF52`, so on v3.4.0 the link goes looking for a `libant.a`
that is not there.

---

## What each backend can do

Capacity is a backend property, and the two rows below are the reason the
rebuild is a superset rather than a clone. Both have to be sized into
`radiant_channel.c`, `radiant_sched.c` and the event queue from the first line —
retrofitting a channel-count assumption through a scheduler is far more
expensive than starting at 32.

| | ANT+ / `libant.a` | `radiant` |
|---|---|---|
| Simultaneous channels | 8 configured (`CONFIG_ANT_TOTAL_CHANNELS_ALLOCATED`), **15 maximum** (`MAX_ANT_CHANNELS`) | **32** |
| Background scan mode | advertised **off**, not implemented | **on** |
| Proximity search (`0x71`) | native (`ant_prox_search_set`), Nordic's bins | **on** where `caps.has_rssi` (nRF, cc26xx); refused and not advertised on a radio without RSSI (the null backend) |

32 is the serial protocol's natural ceiling — the burst header uses the low
5 bits for the channel number. At 4 Hz with ~400 µs windows, 8 channels is 4.8 %
radio duty and 32 is ~19 %, still comfortable, and merging the RX windows of
channels that share RF 57 means 32 tracked sensors cost 16 windows rather than
32 — two per window on nRF, which is `max_addr_groups` above and not
`max_filters`.
The per-channel state of 32 channels takes about 20 KB of RAM; `libant.a` used
2,389 B in all. A build with fewer channels sets `CONFIG_RADIANT_MAX_CHANNELS`
([`radiant/README.md`](../radiant/README.md)).

**sdk-ant's ceiling is 15, not 8** — 8 is what this build configures,
`MAX_ANT_CHANNELS` is what the stack allows. That matters for how the 32-channel
target is *tested*: `libant.a` cannot be raised to 32 by any configuration, so
there is no sdk-ant reference run to diff against. The 32-channel and
background-scan gates in [`testing.md`](testing.md) are therefore **absolute,
not relative** — a threshold the rebuild has to meet on its own terms rather
than "no worse than sdk-ant". Same for background scan, which sdk-ant
advertises off and does not implement. Everything else in the A/B is relative,
which is why these two are called out.

**Reachable two ways.** `radiant` implements background
scan at the module level through `RADIANT_SEARCH_MODE_SCAN`, and there are two
routes in from the wire. The first is ext-assign — the
`API_EXT_ASSIGN_BACKGROUND_SCAN` bit on `radiant_ant_channel_assign()`, which is what
`radiant_ant.c` reads to choose `RADIANT_SEARCH_MODE_SCAN` over
`RADIANT_SEARCH_MODE_ACQUIRE` for one channel at a time. The second is
`MESG_OPEN_RX_SCAN_MODE` (`0x5B`) itself, handled in
`apps/common/ant_serial_bridge.c`: it refuses with `RADIANT_WIRE_CLOSE_ALL_CHANNELS` unless
every channel is closed, then takes channel 0 through the same ext-assign path
in one call instead of three.

That reassign keeps the host's channel 0 setup, as Rev 5.1 §9.5.4.5 requires
("opens an already assigned and configured channel 0"). The bridge reads back
the type, network, channel ID, RF and period through the existing
`radiant_ant_*` getters, reassigns with the always-search bit and writes the
five back, so a host that set RF 57 and the ANT+ key scans there. Three
settings do not survive, because the backend-neutral API has no getter for
them: the inclusion/exclusion ID list, the low-priority search timeout and the
search priority. A master channel 0 is refused with `CHANNEL_IN_WRONG_STATE`,
since a master cannot scan. An unassigned channel 0 scans as a wildcard slave
on network 0 at RF 66, the power-on default.

The route matters: `archive/host-api/ant_dll_exports.json` records
`ANT_OpenRxScanMode` as `"zwift_uses": true` — `ZwiftApp.exe` resolves it —
and the capabilities reply `radiant` sends advertises the bit *on*, unlike
`sdk_ant`/`stub`, which report it off. Answering `INVALID_MESSAGE` to a host
that read that advertisement would be the exact trap
[`docs/gotchas.md`](gotchas.md) warns about, and `tools/ant_features.py` would
not catch it: its coverage check walks only `ADVANCED_OPTIONS_3`, and this bit
lives in `ADVANCED_OPTIONS_2`. The conformance
transcript still records `MESG_OPEN_RX_SCAN_MODE` as excluded, deliberately —
see `tools/ant_conformance.py`'s `EXCLUDED` list — because opening a real
scanning channel puts the radio on air and breaks the transcript's
determinism, independent of whether the message is implemented.

**Proximity search.** `radiant` enforces `0x71` at the
ACQUIRE claim in `radiant_search.c` (`radiant_search_id_filter.min_rssi_dbm`,
counted in `stats.prox_rejected`), with Nordic's approximate nRF51 bin levels
(table in [`ant-serial-protocol.md`](ant-serial-protocol.md#proximity-search-0x71)),
and clears it on acquisition as ANT does. The capability bit and the setter
follow `caps.has_rssi`, so the advertisement and the filter cannot disagree.
The two stacks do not share a bin table: sdk-ant's bins are its own, and their
levels are not published beyond Nordic's approximate figures, so a bin is
"about the same distance" on both and not more.

The optional features below are the other axis: what exists past the messages a
fitness app sends. The answer is a backend property too — sdk-ant can do
encryption and cannot do event buffering; `radiant` v1 does neither, which is
where its −38 % flash estimate comes from.

## Optional features

Past the messages a fitness app sends, ANT carries a set of optional features —
the ones Dynastream's [nRF51 and ANTUSB-m tech
bulletin](https://www.thisisant.com/developer/resources/tech-bulletin/new-nrf51-and-antusb-m-features)
introduced. Which are worth bridging is decided by what a host can actually
call, and that is answerable rather than arguable: on Windows every ANT
application reaches the stick through `ANT_DLL.dll`, so its export table bounds
what any of them can ask for, and the subset Zwift resolves is plain strings in
`ZwiftApp.exe`.

The **In `ANT_DLL`** column is derived from
[`archive/host-api/ant_dll_exports.json`](../archive/host-api/ant_dll_exports.json),
which records every export with its ordinal, message id, and whether sdk-ant
implements it, the bridge bridges it and Zwift resolves it.
[`tools/ant_features.py`](../tools/ant_features.py) reads that JSON rather than
hardcoding the column, so the table and the tool cannot drift apart — if you
edit a cell here, edit the JSON, not the cell.

| Feature | Message | In `ANT_DLL` | In sdk-ant | Bridged |
|---|---|---|---|---|
| Advanced burst | `0x78` config, `0x72` data | `ANT_ConfigureAdvancedBurst` | yes | **yes** |
| Selective data updates | `0x7A`, `0x7B` | `ANT_ConfigSelectiveDataUpdate` | yes | **yes** |
| Event filter | `0x79` | `ANT_ConfigEventFilter` | yes | **yes** |
| Fast channel initiation | ext assign `0x10` | `ANT_AssignChannelExt` | yes | **yes**, passed through |
| Async transmission channel | ext assign `0x20` | `ANT_AssignChannelExt` | yes | **yes**, passed through |
| Single channel encryption | `0x7D`–`0x7F` | **nothing** | yes | reads always; writes behind a Kconfig |
| Event buffer | `0x74` | `ANT_ConfigEventBuffer` | **nothing** | no — and not advertised |
| High duty search | `0x77` | `ANT_ConfigHighDutySearch` | **nothing** | no |
| NVM user space | `ANT_NVM_*` | `ANT_ConfigUserNVM` | **nothing** | no |

**Zwift calls none of them.** Of the ~40 ANT functions it resolves, not one is
on this list, so nothing here is on the path that matters for the shipping use
case. What decided the three that are implemented is that a host *could* reach
them and the stack can do them — advanced burst in particular, because ANT-FS
file transfers use it, and because `MESG_ADV_BURST_DATA_ID` was already accepted
while the message that switches advanced burst on was not, which is a dongle
that takes 24-byte host blocks and can never send one. The capabilities form of
0x78 reports 8 bytes as the maximum packet size. On the core and stub backends
packets on air are 8 bytes, and host blocks of 16 or 24 bytes are still
accepted and fragmented; the sdk-ant backend passes the SoftDevice's reply
through. ANT Message Protocol and Usage Rev 5.1:
sec 9.5.7.7 p.123 defines the capability maximum as a size the device can send
or receive; sec 9.5.2.27 pp.82-83 allows a smaller maximum.

Encryption is the case that needed a switch. `ant_crypto_channel_enable()` and
friends exist in sdk-ant, so the three writes are perfectly implementable — and
they are implemented, behind `CONFIG_ANT_DONGLE_ENCRYPTION`, off by default:

```powershell
west ... -- "-DEXTRA_CONF_FILE=encryption.conf"
```

Off, because `ANT_DLL.dll` exports no encryption call at all, so no host on this
platform can send `0x7D`–`0x7F`. That makes the cost one-sided. The messages
cannot help any application that exists, and what they *can* do is put a channel
into AES-CTR mode, which changes what the radio does per message on the path a
fitness app depends on — note that `ant_crypto_channel_enable()`'s own
documentation requires advanced burst to be on first, so entering that mode
changes the burst configuration too. A shipping image should not carry the
ability to be put somewhere nothing asked for; a build that wants to experiment
can have it for one flag and 1.6 KB of flash.

The read side is unconditional. Those are getters and cannot change what the
radio does. One thing they *can* do is mislead, which is why
`tools/ant_features.py` compares each reply against what was written.

**Compiling the writes in is not enough to make encryption work, and that is the
real argument for the default.** sdk-ant's `CONFIG_ANT_ENCRYPTED_CHANNELS`
defaults to `0`, so `ant_init()` passes `ucNumberOfEncryptedChannels = 0` to
`ant_stack_config()` and — see the `#if CONFIG_ANT_ENCRYPTED_CHANNELS > 0` in
`init/ant_init.c` — never registers the `fpRANDGet` and `fpECBEncrypt`
callbacks at all. With the writes bridged and that left at zero, measured on the
Feather: setting the crypto ID and the custom user data both succeed, and
`MESG_SET_ENCRYPT_KEY` fails with `INVALID_PARAMETER_PROVIDED` (51), because the
valid key index range is `[0, num encrypted channels - 1]` and that range is
empty.

So on-by-default would ship a feature that answers two of its messages and
refuses the one that matters — the advertised-but-partial trap from the gotchas,
moved one layer in. Raising `CONFIG_ANT_ENCRYPTED_CHANNELS` is what would make
it real, and that is not a free switch either: encrypted channel state is
allocated from the same `m_ant_stack_buffer` the eight ordinary channels live
in (`ANT_ENABLE_GET_REQUIRED_SPACE`), and an encrypted channel is larger than a
plain one. It relays out the memory of the stack a fitness app is using, to
enable something no application on this platform can ask for.

`ENCRYPTION_INFO_SET_RNG_SEED` is refused even with the writes compiled in.
sdk-ant calls it "platform specific" and defines no size for it anywhere, and
the stack does not take its randomness from the host in any case —
`ant_stack_funcs_register()` hands it an `fpRANDGet` callback at init. Refusing
beats handing the library a pointer of a length nobody documents.

The last three cannot be done here at any price: sdk-ant's `ant_interface.h`
exposes no API for event buffering, high duty search or user NVM. `ant_np.c`
handles `0x77` only in the nRF5340 network-processor passthrough, and its
implementation is commented out even there.

**The capability bits are left alone.** High duty search and encryption are
advertised in `ant_capabilities_get()`'s advanced options 3 byte and are not
bridged, which is a mismatch — but clearing those bits would make this dongle
report something a real ANT USB-m does not, and hosts do read those bytes to
decide what they are talking to. Reporting an ANTUSB-m's capabilities and
declining the message is closer to the device being impersonated than reporting
capabilities no ANTUSB-m has ever reported. `tools/ant_features.py` knows which
mismatches are deliberate and fails on any that are not:

```sh
python tools/ant_features.py
```

It walks every optional bit, probes the message behind it with an "off"
configuration, and round-trips each set/get pair — which is the only check that
catches a payload offset wrong by one, the failure the encryption and SDU
replies had.

