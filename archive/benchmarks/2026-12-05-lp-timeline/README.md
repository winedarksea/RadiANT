# Stream E1: where the LP master's remaining ~15 µA goes, and what E2 may cut (2026-12-05)

Analysis only. No firmware was changed or built, and no board was touched. Inputs: `radiant/src/radiant_radio_nrf_lp.c`
and `_lp.h`, `radiant_radio_nrf.c`, `radiant/src/ant_api/radiant_ant.c` (`api_post_master_rx()`, the terminal path),
`radiant/include/radiant/radiant_transfer.h`, the Zephyr/nrfx clock driver in NCS v3.4.0, and these archives:
`2026-11-18-power-g1`, `-g1-diag`, `-g1-h3`, `2026-11-18-power-ga` (runbook "Power without a meter"),
`2026-11-19-power-g2`, `-g2-garmin`, `-b5-rerun`, `2026-11-16-ti-reply-timing`, and `docs/spike-lp-clock-results.md`.

**Every current here is an ESTIMATE**: typical datasheet rows from `tools/ant_power_est.py` times the software proxies
of G1 arm B. `scripts/lp_timeline.py` does all of the arithmetic, and its output is in `lp_timeline_out.txt`.
Reference point: the L15 `hr_transmitter`, direct backend, LP on, 4.06 slots/s, bidirectional master. That is
**40.3 µA** (`B_est_counter`): CONSTLAT 9.3 (counter duty), HFXO 3.2, CPU 12.6, RX 8.8, TX 2.9, floor 2.9.

## Summary

| Rank | Candidate | Saving, µA (ITIMER3 / X2 row) | Risk | Is the data there? | E2 action |
|---|---|---|---|---|---|
| 1 | **H2**: CONSTLAT off in the master's TX→RX gap (1.73 ms), back on 100 µs before the RX ramp | **3.3** (3.6 CONSTLAT − ≤0.37 for one more wake) | Medium: depends on how far errata 20 reaches, and adds a timed edge | Code analysis only. Needs a power A/B and on-air A/B/A | Implement behind `CONFIG_RADIANT_NRF_LP_CONSTLAT_GAP`, **default n** until P6 passes |
| 2 | **C-E**: narrow the master reply window from [1940, 2440] to about [2070, 2340] µs after t_sync | **3.3** (2.9 for ±150 about 2190) | **High in the field**: a slave that replies outside the window fails silently, and only the slave sees it | Partly. Garmin USB-m, TI and radiant-nRF replies all fall in 2159–2268. No other head unit has been measured | Add the Kconfig knobs with today's defaults (**no behaviour change**). Narrow only in the battery preset, and only after the reply survey below |
| 3 | **H1**: request CONSTLAT at the HFXO callback (XOTUNED), not at EDGE 1 | **1.5** | Low. Start-up is the same with and without CONSTLAT (spike S4). No DPPI-timed edge falls in that span | Yes for start-up (S4). The anchor checks still need a bench run | **Implement, default on** once P6 passes |
| 4 | **C-B**: a 108 µs release lead (LP_MIN_LEAD) instead of 300 µs, after an *empty* turnaround only | **0.6** (0.45) | Low | G1's 4147 µs fits the 300 µs grace exactly. Release-cancel behaviour still needs a bench check | **Implement** |
| 5 | C-F: mask the CLOCK XOSTARTED interrupt, which the driver ignores (1 wake per slot) | ≤0.37, likely ~0.1 | Low-medium: writes a register the driver owns | Wake count explained exactly (5 per slot, below) | Optional. Skip this release |
| 6 | C-C: `LP_HFXO_STARTUP_US` 800 → 700 | 0.32 (0.24) | Medium: late EDGE 2 means a lost slot. One board, room temperature only. G1's TI hypothesis | Needs a start-up distribution on more boards and temperatures | **Do not change** |
| 7 | C-D: `LP_EDGE2_ISR_US` 150 → 100 | 0.16 (0.12) | Medium: late wakes | Needs the minimum wake slack (only the maximum is recorded) | **Do not change** |
| — | Sleep in the TX→RX gap; listen only every Nth slot | — | — | Rejected (see below) | — |

**E2 scope:** H1 + C-B (~2.1 µA, low risk), plus H2 behind a default-off Kconfig (~3.3 µA more if P6 passes), plus the
C-E knobs at today's values. Together, H1 + H2 + C-B come to **~5.4 µA, 13 % of 40.3 µA**. C-E would add ~3.3 µA,
but only once the survey supports it. That is ~8.6 µA of the plan's "up to ~15 µA". The rest is the TX and RX radio
physics, the floor, and the CPU term (Stream A's 20 Hz API tick).

H1, H2, C-B, C-C, C-D and C-F apply only to the direct LP backend. The MPSL build (the `hrm_ble` BLE images) has its
own timeline, and MPSL owns CONSTLAT there. H1 and H2 apply only to the nRF54L, because the nRF52840 has no CONSTLAT
term. C-E applies to every backend and SoC, the TI included.

## Step 1: the 4.15 ms HFXO request, broken down

The model reproduces G1's measured 4147 µs per request (`hfxo_req_us` / requests, B and B2). Times are relative to
the master frame's t_sync:

| Span | µs | Source |
|---|---|---|
| EDGE 1 → EDGE 2 | 900 | `LP_HFXO_LEAD_US` = `LP_HFXO_STARTUP_US` 800 + `RADIANT_LP_HFXO_ISR_MARGIN_US` 100 |
| EDGE 2 → TX t_from | 230 | `LP_ARM_LEAD_US` = `ARM_SETUP_US` 80 + `LP_EDGE2_ISR_US` 150 |
| TX t_from → t_sync | 88 | `air_lead_us()`: 40 µs ramp + 6 B × 8 µs |
| t_sync → reply-window close | 2440 | `api_post_master_rx()`: `SLOT_REPLY_US` 2190 + `ACK_GUARD_US` 250 |
| window close → RX terminal | 149 | close-compare tail + DISABLED ISR (the `rx_close_hold_us` comment in `radiant_radio_nrf.c`) |
| terminal → release committed; release ISR | ~40 | fitted: measured total minus the cited spans |
| release grace | 300 | `LP_RELEASE_GRACE`, taken in `lp_reconsider()` |
| **Total** | **4147** | measured 4147 |

What the breakdown shows:

- **The excess over the simulator is the reply window.** A one-way master would hold the request for ~1.73 ms,
  which is the simulator's ~1.7 ms. The bidirectional excess is 2420 µs: CONSTLAT 5.40 + HFXO 1.71 = **7.1 µA**, the
  "~7 µA never broken down" in the plan.
- **Keep-on plays no part.** Between the TX terminal (~+120 µs) and the RX window's t_from (+1852 µs) there are
  1732 µs. The sleep test (`radiant_lp_should_sleep`) needs more than the wake lead (1130) + the LF overhead
  (2 × 108 + 1 = 217 on the GRTC) + `LP_KEEP_ON_US` (3000), which is 4347 µs. Even at the Kconfig floor of 500, the
  bar is 1847 µs, so the gap is spent awake at every legal setting.
- **The release takes the 300 µs grace, not the 108 µs minimum.** The master RX terminal arms nothing.
  `api_sched_done()` takes no action for an `API_SLOT_MASTER_RX` and only gives `api_event_sem`. So
  `lp_terminal_done()` → `lp_reconsider()` finds `OP_NONE` and commits the release with `LP_RELEASE_GRACE`. The API
  thread then posts the next master TX, and the arm lands in `LP_RELEASING` and is planned by the release edge.
- **CONSTLAT follows the request exactly.** `lp_hfxo_on_locked()` requests it and `lp_hfxo_off_locked()` frees it.
  That is why the CONSTLAT term (9.25 µA) is the HFXO duty times 0.55 mA.

| Cost per µs per slot, at 4.06 slots/s | µA |
|---|---|
| CONSTLAT (ION_IDLE11 − ION_IDLE0) | 0.00223 |
| HFXO outside the radio (ITIMER3 row; X2 row 0.00014) | 0.00096 |
| Radio RX (IRADIO_RX0) | 0.01379 |
| CPU, per wake per slot (G1 average 35 µs per wake) | 0.371 per wake |

## Step 2: the master reply window

**What the spec says.** Nothing usable. The repo holds no ANT PDF (`git ls-files` finds none, under the clean-room
policy ADR 0002). The Rev 5.1 material cited across the repo gives no reverse-direction microsecond figure.
`docs/ant-radio-link.md` records the turnaround as `[measured]` (Spike B: 2186 µs and 2191 µs). `radiant_transfer.h`
builds `RADIANT_TRANSFER_SLOT_REPLY_US` 2190 from those, and `ACK_GUARD_US` 250 from the observed burst range plus
~155 µs of margin. "Follow the ANT spec" therefore does not constrain the window. Interoperability does.

**What the bench has seen.** Slave reply t_sync minus master TX t_sync:

| Slave | Range, µs | Source |
|---|---|---|
| Garmin USB-m, acked (1487 replies, 5 arms) | **2160–2268**. Arm means drift 2198–2222, A and B alike | `2026-11-19-power-g2-garmin` |
| Garmin USB-m, burst opener | **2159–2267** | same |
| Garmin, Spike B / 2026-11-11 | 2176–2215; acks to our 0x8A at 2209 and 2218 | `ant-radio-link.md`, `radiant_transfer.h` |
| TI (radiant cc26xx), acked / opener | 2206–2208 / 2187–2209 | `2026-11-19-power-g2(-garmin)` |
| radiant nRF slave (Pro Micro) | 2160–2191 | `2026-11-16-ti-reply-timing` |
| **Envelope** | **2159–2268** (centre ~2214) | |

**Today's window** is [1940, 2440] in sync time. The radio is on from +1852 to the terminal: 640 µs per slot, 8.8 µA.
Against the envelope it leaves 219 µs of margin at the early edge and 172 µs at the late edge.

**Minimum window.**
- The master's own share of the timing error is zero: the window is placed on the master's own hardware t_sync
  capture, and the TI's acked reply moves by less than 0.3 µs with LP on (G2).
- What the window has to absorb is each slave's turnaround spread, plus a burst opener's prediction error. Under LP
  that error is +7.6 µs on a radiant slave (G2), and about 12 µs per missed period at 50 ppm.
- The data supports [2070, 2340] (margins of 89 µs and 72 µs). That cuts 230 µs of RX on-time and 100 µs of
  request, for **~3.3 µA**. ±150 about 2190 ([2040, 2340]) gives 2.9 µA.
- There is indirect evidence for an early edge near 2070. A Garmin master's own reply window has its early edge near
  +2085 ± 40 µs: before the cal fix, its window drifted across the TI's +2085 replies, and whole sessions passed or
  failed (`2026-11-16-ti-reply-timing`). A field slave that replied much earlier than ~2100 would fail against Garmin
  sensors. Nothing bounds the late edge except the 2268 seen here.

**Why this ranks behind H2 even with the same µA.** The failure is silent and lands on hardware we do not have. A head
unit that replies outside the window sees its acked page fail: power-meter calibration, the HR request page, an FE-C
command. Rev 5.1 §5.4.3 gives a single acked packet no retry. The master sees nothing, and no bench gate on our own
receivers can see it either. Only three slave implementations have been measured, and two of them are radiant. Hence
the knobs, today's defaults, and the survey (recipe R-E) before any preset narrows the window.

## Step 3: the five extra wakes per slot

G1: B minus A is +20.31 idle entries/s (exactly 5.00 per slot) and +0.715 ‰ CPU (176 µs per slot, 35 µs per wake on
average). The A image's 25.35/s is also explained, which is a check on the method. The API thread's 50 ms
`k_sem_take` timeout restarts at every `api_event_sem` give:
- A: TX terminal + RX terminal + 4 ticks per slot = 6 × 4.06, + 1 Hz power_diag = 25.4.
- One-way (GA arm C): 5 × 4.06 + 1 = 21.3. Measured 21.29.

The five LP wakes, in slot order:

| # | Wake | When | Mergeable? |
|---|---|---|---|
| 1 | Release edge (GRTC anchor compare: CC5 captures the TIMER, the ISR stops it and releases) | terminal + 300 µs | **No.** It is the exact LF↔TIMER capture. Merging it into the terminal ISR means spinning 108–300 µs at 2.6 mA, which costs ~1.2–3.2 µA against 0.37 saved |
| 2 | EDGE 1 (GRTC HF compare: HFXO and CONSTLAT request) | t_sync − 1218 | Only through DPPI from the GRTC compare to CLOCK `TASKS_XOSTART` and POWER `TASKS_CONSTLAT`, which bypasses the onoff manager. Research only |
| 3 | **CLOCK HF_STARTED (XOSTARTED)** | EDGE 1 + ~192 µs (S4) | **Yes, cheaply.** On the nRF54L15, `NRF_CLOCK_HAS_HFDOMAIN` = 1, so `nrfx_clock_xo_start()` enables `NRF_CLOCK_INT_HF_STARTED_MASK` along with XOTUNED. Both the nrfx handler and Zephyr's `clock_event_handler()` ignore it (`case ...HF_STARTED: break` under `NRF_CLOCK_HAS_XO_TUNE`). Candidate C-F |
| 4 | CLOCK XOTUNED → onoff → `lp_hfxo_cb()` | EDGE 1 + ~655 µs (S4 p50) | Only if EDGE 2's work moves into it (programming the op against a TIMER that has not started yet). That saves a wake plus ~150 µs of the EDGE 2 lead (~0.85 µA), but it is a rework of the fold. Research only |
| 5 | EDGE 2 (GRTC anchor compare: DPPI starts the TIMER; the ISR loads the fold and grants) | t_sync − 318 | See #4 |

S4's timestamps (XOSTARTED p50 192 µs, XOTUNED p50 606 µs, callback p50 655 µs) put #2, #3 and #4 hundreds of
microseconds apart, so each one is a separate return to idle. That is why the count is exactly five. Removing #3 is
the only cheap merge. The XOSTARTED ISR is trivial, so the real saving is nearer 0.1 µA than the 0.37 µA G1 average.

## Candidates in detail (for E2)

The arithmetic is in `scripts/lp_timeline.py`. "µs saved" means per slot.

### H1: CONSTLAT from the HFXO callback, not from EDGE 1 (~1.5 µA)

- **Mechanism.**
  - Errata 20 asks for CONSTLAT while the RADIO is in use (runbook, A4).
  - Constant-latency mode is also what keeps (D)PPI task latency fixed. The anchoring edges need that: the release
    capture, EDGE 2's TIMER START, and TIMER→TXEN/RXEN.
  - Between EDGE 1 and the HFXO callback, nothing is timed by DPPI and the radio is off.
  - Spike S4: HFXO start-up is the same in both modes (p99.9 677 vs 679 µs).
  - CONSTLAT is therefore off for ~655 µs more per slot: 655 × 0.00223 = **1.46 µA**.
- **Change.** In `radiant_radio_nrf_lp.c`:
  - Remove `lp_constlat(true)` from `lp_hfxo_on_locked()`.
  - Call it in `lp_hfxo_cb()`'s success branch (`lp.hfxo_ready = true;`), so the synchronous-ready case is covered
    too.
  - Keep it in `lp_degrade_locked()`.
  - `lp_hfxo_off_locked()` is unchanged.
  - With EDGE 2 before the callback (`hfxo_late_edge2`), the segment is already inexact and re-anchored after the
    callback, which by then has CONSTLAT.
  - Gate it with `CONFIG_RADIANT_NRF_LP_CONSTLAT_AT_XO_READY` (bool, default y on the nRF54L once P6 passes) so the
    old timing can be A/B'd.
- **Risk.** If constant latency mattered to the HFXO start or to XOTUNE, S4 would have shown it. It did not. The
  remaining risk is an anchoring edge that falls before the callback on some path other than `hfxo_late_edge2`. The
  `disagreements` and `last_disagree_q` counters detect that.

### H2: CONSTLAT off in the TX→RX gap (~3.3 µA)

- **Mechanism.**
  - For 1732 µs after the master's TX terminal, the radio is DISABLED and the only pending timed event is
    `CC_START`→RXEN.
  - Free CONSTLAT at the TX terminal. Re-request it from a compare at RX t_from − 100 µs (`LP_CONSTLAT_GAP_LEAD_US`),
    which covers wake-from-WFI latency in low-power mode.
  - Saving: (1732 − 100) × 0.00223 = 3.64 µA, minus one wake (≤0.37) = **~3.3 µA**.
  - With C-E's later early edge, the gap grows by 130 µs (+0.29 µA).
- **Change** (`CONFIG_RADIANT_NRF_LP_CONSTLAT_GAP`, default n; `..._GAP_LEAD_US`, default 100, range 50–500):
  - **When.** A TX terminal leaves an RX armed whose t_from is more than lead + 200 µs away, and there is no linger, no
    pending re-anchor, and `timer_at_anchor`.
  - **Then.** `lp_constlat(false)`, and arm the LP HF channel (it is free while `LP_AWAKE`) as a new `LP_HF_CONSTLAT`
    compare at t_from − lead, whose ISR calls `lp_constlat(true)`.
  - **Abort or re-arm.** On any abort or re-arm before the edge, take CONSTLAT back at once (in `gate_acquire()`, the
    abort path and `lp_commit_release_locked()`).
  - **Late edge.** If the compare ISR runs later than t_from − 10 µs, count it in a new diag-only symbol (see R-H) so
    a late re-request is visible. There is no spare TIMER CC: CC0-4 plus CC5 (the anchor) use all six on TIMER20.
    The GRTC is the timer for this compare.
  - **As built (review 2026-12-05).** The ISR alone was not enough: the scheduler pass holds `irq_lock` for up to
    ~215 µs, and the TX terminal's own event wakes it inside the gap, so the compare's ISR can run after RXEN. For the
    gap only, the compare's event is connected through DPPI to POWER `TASKS_CONSTLAT` (`SUBSCRIBE_CONSTLAT`, offset
    0x0B0 in the nRF54L15 MDK; GRTC in the PERI domain to POWER in the LP domain through PPIB22/30, one
    `nrfx_gppi` connection allocated at init). The ISR only takes nrfx's reference. If the connection cannot be
    allocated, the gap is never entered. The lead stays 100 µs: it no longer has to cover interrupt latency.
    Counters: `radiant_nrf_lp_constlat_gaps`, `_late` (the software take later than t_from − 10 µs, informational)
    and `_hw_miss` (the ISR found `CONSTLATSTAT` clear, so the DPPI did not act).
- **Risk.**
  - Errata 20's wording has to be read in the Nordic errata document; it is not in the repo. "Radio in use" versus
    "radio can be active" decides whether an armed but DISABLED radio needs CONSTLAT.
  - The precedent supports the narrow reading. MPSL acquires CONSTLAT per event and releases between events (A4 on
    hardware: CONSTLAT tracks the radio duty with `HOLD=n`), and the MPSL L15 images ride Zwift that way.
  - A re-request that runs late would ramp the RX in low-power mode. On RX that is a start-latency question, not a
    TX-timing one.
  - Adds one wake per slot.

### C-E: master reply window knobs (~3.3 µA if narrowed)

- **Change.**
  - In `radiant/Kconfig`, add `RADIANT_MASTER_REPLY_EARLY_US` and `RADIANT_MASTER_REPLY_LATE_US` (int, range 50–250,
    default 250 each).
  - In `api_post_master_rx()` (`radiant_ant.c`, Stream A's file: E2 rebases on A), use
    `t_open = t_sync + SLOT_REPLY_US − EARLY` and `t_close = t_sync + SLOT_REPLY_US + LATE`.
  - Add `BUILD_ASSERT(LATE <= RADIANT_TRANSFER_ACK_GUARD_US)`, so the follow-on reserves
    (`API_FOLLOW_ON_MASTER_RX_US`, `..._TX_US`), which stay on `ACK_GUARD_US`, still cover the window.
  - Leave `RADIANT_TRANSFER_ACK_GUARD_US` itself alone. It also sizes the burst and opener-ACK windows
    (`radiant_burst.c`) and the tracked follow-on.
- **Battery preset value.** Early 120, late 150, but **only** if R-E finds every surveyed slave inside
  [2070 + 50, 2340 − 50]. The default build keeps 250/250.

### C-B: short release lead after an empty turnaround (~0.6 µA)

- **Mechanism.**
  - The 300 µs grace exists so that an arm made right after a terminal can call the release off. That is the real
    case after a heard frame: in G2-Garmin, `release_cancels` = 550 for 550 slave transfers, because the ACK or
    reply arms after the terminal.
  - After a window that heard nothing and ran to its close, no follow-on can arm. The API thread's next-TX post lands
    in `LP_RELEASING` (planned by the edge) or, if later, in `LP_ASLEEP`, where `lp_plan_locked()` plans it with no
    extra wake.
  - 192 µs × (0.00223 + 0.00096) = **0.61 µA**.
- **Change.**
  - In `deliver_terminal()` (`radiant_radio_nrf.c`, the final `LP_HOOK`), capture
    `empty = (kind == OP_RX && st == RADIANT_RADIO_STATUS_TIMEOUT && !radiant_op.rx_any)` before `core_cb_rx()`,
    which may re-arm and reset `radiant_op`.
  - Pass it to `lp_terminal_done(empty)` → `lp_reconsider(lead)`, with `LP_MIN_LEAD` when empty and
    `LP_RELEASE_GRACE` otherwise.
  - `lp_settle()`'s and the other callers keep their leads.
- **Risk.** Another channel's near operation (within ~4.3 ms) posted by the API thread more than 108 µs after an
  empty terminal now meets `LP_ASLEEP` and becomes an `asap_wake`: one more HFXO start, and possibly `late_wakes`.
  This matters only with several channels open, so the recipe includes a two-channel arm.

### C-C, C-D, C-F: not this release

- **C-C** (start-up 800 → 700, 0.32 µA).
  - S4 measured a 679/680 µs maximum, on one DK at room temperature. Crystal start-up grows with cold and ageing.
  - A short allowance shows as `hfxo_late_edge2`, which costs a re-anchor and can cost the slot.
  - G1-diag rejected start-up settle time as the TI cause (3000 and 10000 µs did not help), so shortening is not
    predicted to worsen the TI. But this is the knob the plan flags, and the saving is small.
  - It needs a request→callback distribution on the shipping board, across temperature, first.
- **C-D** (EDGE 2 lead 150 → 100, 0.16 µA). Only `max_wake_slack_us` is kept, and it is the since-boot value from the
  boot event. The minimum slack in steady state is unknown.
- **C-F** (mask XOSTARTED, ≤0.37 µA, probably ~0.1). It writes the CLOCK `INTENCLR` that the nrfx driver owns.

### Rejected

- **Sleeping in the TX→RX gap.** It would need `KEEP_ON` below its floor. It adds a second HFXO restart per slot, four
  more wakes (~1.5 µA) and an unmodelled start transient, all to save ~600 µs of HFXO. It would also double the
  restarts that G1-H3 tied to the TI's last-bit errors.
- **Listening every Nth slot.** In a bidirectional channel the slave may reply in any slot, and a single acked packet
  gets no retry (Rev 5.1 §5.4.3).

## Stream A question: does the LP build still need a clock read every 71.6 minutes?

**No, while LP is running. Yes when it is not, and in every non-LP build. Keep the bound.**

- Asleep, `radiant_radio_now()` → `lp_now_locked()` reads the extended LF count:
  - GRTC: `z_nrf_grtc_timer_read()`, a 52-bit hardware SYSCOUNTER.
  - RTC1: `z_nrf_rtc_timer_read()`, whose 24-bit wrap the system timer driver extends on its own.
  Neither depends on our reads (`range_errors` 0 in every G1 window).
- Each wake starts the TIMER from zero and reloads `radiant_clock.base` from the LF count, with `last` = 0
  (`radiant_lp_wake()`, `lp_timer_sw_start_locked()`). The 32-bit fold therefore only has to survive one awake
  segment.
- An awake segment with no operation lasts at most the linger (`RADIANT_NRF_LP_LINGER_MS` ≤ 60 s). After that,
  `lp_reconsider()` releases. Every operation folds the clock at arm time (`clock_counter_at()`) and at its terminal.
- The exception is `LP_OFF`: refused at init (`refused` = 1: LFCLK not the crystal, no LF channel or DPPI) or degraded
  after an HFXO error (`refused` = 2). There the TIMER runs forever on the plain 32-bit fold, exactly as in a non-LP
  build, and needs a read at least once per wrap.
- The API layer cannot see `lp.state`. Stream A should keep `CONFIG_RADIANT_API_IDLE_WAKE_MS` (default 60 s) for every
  build. In a running LP build it costs nothing beyond the wake itself: an asleep `radiant_radio_now()` reads only the
  GRTC/RTC and does not start the HFXO.

## Bench recipes (for the main thread; none run here)

**Common.**
- L15 DK J-Link 001057737173.
- Images: `radiant/samples/hr_transmitter`, `-DEXTRA_CONF_FILE=lowpower.conf;power_diag_quiet.conf`. Arm A is master;
  arm B adds the candidate's Kconfig. Build with E2's hand west from `C:\ncs\v3.4.0` into `build\e2_*`, and read
  `.config` back for the symbol.
- Flash only with `scripts/flash_sim_jlink.ps1 -Serial 001057737173`. Read only with `scripts/jlink_peek.ps1`, in
  bursts at the default 150–450 ms spacing, never more than 4 s between reads (the G1 SWD-death note).
- Write the pass criteria down before the sitting.
- Judge loss only on same-window controls (bench loss floor 5–8 %, A/B/A interleaved).
- 52840 DK for C-B/C-E (P6 needs both boards). **Never** flash a battery image on the Pro Micro.
- Prerequisite: TI COM11 is code 19 until the usbser admin fix. Without it, the TI receiver arms need the RTT path or
  must wait.
- Afterwards, restore the L15 bench image (bench-state memory).

**R-P: power proxy A/B, per candidate.** Arms A, B, A, B (600 s each, G1 protocol `g1_arm.py --burst`). Per arm:

```powershell
.\scripts\jlink_peek.ps1 -Preset nrf54l15 -Serial 001057737173 -Samples 200 `
    -ElfPath build\e2_<arm>\hr_transmitter\zephyr\zephyr.elf -Decode -Json pd_<arm>.json
.\scripts\jlink_peek.ps1 -Preset nrf54l15 -Serial 001057737173 -Symbol radiant_nrf_lp_stats ...   # before and after
python tools\ant_power_est.py --board nrf54l15dk pd_<arm>.json            # and --hfxo-row X2
```

Pass: the predicted proxy moves, and **every** lp_stats fault counter stays 0 in the window (`late_wakes`,
`late_anchors`, `hfxo_late_edge2`, `range_errors`, `hfxo_errors`, `spurious`, `edge_order`, `refused`, and
`disagreements` with `last_disagree_q` ≤ 1 µs).

| Candidate | Expected proxy change (B vs A) |
|---|---|
| C-B | `hfxo_req_us` per request 4147 → ~3955; `asap_wakes` 0 |
| C-E (if run) | RX µs per op 640 → ~410; request → ~4047 |
| H1 | request unchanged; CONSTLAT 1.68 % → 1.42 % |
| H2 | CONSTLAT → 0.75 % with H1 (1.02 % alone); idle entries +4.06/s; CPU ‰ up by ≤0.15 |
| C-F | idle entries −4.06/s |

CONSTLAT at ~1 % cannot be resolved with 200 samples per arm (G1: 4/256). For H1 and H2, E2 should add a diag-only
`radiant_nrf_lp_constlat_us` counter: a **separate symbol** under `CONFIG_RADIANT_NRF_LP_STATS`, like `lp_stats`
itself. It is not a field of a versioned struct, so no version bump. Read it with `-ExtraSymbol`, and work out the
CONSTLAT term by hand as 0.5492 mA × its duty. The fallback is ≥1000 samples per arm, which resolves H1 + H2
(expected ~7.5 against 17 hits) but not H1 alone.

**R-A: on-air same-window A/B/A, every candidate.**
- L15 transmits HR #12345 (only one #12345 on air).
- Receivers in the same 600 s window: the Garmin USB-m (reference, `ant_multi_verify.py`/`ant_compare.py`, power
  level 3), the TI dongle_ti receiver with its 0xF7 diag before and after, and a second nRF receiver.
- Arms A1 B1 A2 B2 A3.
- Pass:
  - B loss inside the A spread at each receiver.
  - TI RX_FAIL and `crc_fail` (0xF7) inside the A spread, judged separately: H1 and H2 touch the anchors, and G1's
    TI excess is a last-bit CRC effect.
  - Off-grid period stddev on each receiver's radio clock ≤ A + 1 µs (G1's `g1_verify.py` intervals). This is the
    H1/H2 timing-jitter check.

**R-K: acked and bidirectional pages, every candidate (C-B and C-E above all).**
- **FE-C.** `apps/trainer` on the L15, `lowpower.conf`, with G2's turnaround histogram
  (`archive/benchmarks/2026-11-19-power-g2/g2_instrumentation.patch`, bins widened to 1900–2500 µs). G2-Garmin's
  protocol: `fec_ack_sweep.py --sim-port COM3 --serial 006 --preset ideal --count 300` and `g2g_burst.py --bursts 100`,
  then the TI legs (`--port COM11 --baud 57600`).
  - Pass: Garmin window-miss rate inside A's spread (G2-Garmin: 3.7–5.4 %); bursts inside A's spread; trainer
    `too_early` = 0; no reply in the histogram outside the arm's window.
  - For C-B, `release_cancels` should stay ≈ the number of transfers, and `asap_wakes` and `late_wakes` 0.
- **HR request page and power-meter calibration.** The master is `hr_transmitter`, then `power_meter` once its LP
  build lands (Stream B). The Garmin USB-m is a bidirectional slave (0x00) and sends 300 acked requests at 1 Hz: page
  70 to the HR master, page 1 calibration request 0xAA to the power meter.
  - Count TX_COMPLETED against TX_FAILED at the Garmin, and the master's answering page.
  - The driver is `ant_fec_control.py --request-page`'s send/attempt loop. Its exit code is FE-C specific (page 71),
    so bench prep needs a ~20-line generic variant.
  - Pass: completion inside the A spread, judged same-window.
- **Two-channel arm for C-B.** A master plus a second open channel whose slot falls within 4 ms of the first (for
  example two `hr_transmitter` channels, or `power_meter` with its provenance channel). Pass: `asap_wakes` and
  `late_wakes` 0, and no loss excess.

**R-E: reply-offset survey (before any C-E preset value).** Measure each available slave's reply t_sync minus the
master frame's t_sync, at least 300 replies per slave across two sessions:
- **FE-C head units:** the trainer histogram (R-K).
- **HR and power slaves:** the L15 promisc sniffer (`radiant/spike/promisc`, `--no-sysbuild`, COM3 @ 115200 with DTR,
  `sniff.py`/`ana.py` from `2026-11-16-ti-reply-timing`), with a radiant master on the 52840 DK. The slave's
  turnaround does not depend on the master.
- **Slaves:** Garmin USB-m (done: 2159–2268), a USB2 stick (0FCF:1008, nRF24AP2) if one is on the bench, a Garmin
  Edge or watch sending the calibration and HR request pages, and an Android phone with an ANT radio service.
- **Decision rule:** the battery window is [min − 50, max + 50] over every slave surveyed, and never narrower than
  [2070, 2340]. Fewer than three non-radiant slave families measured means no preset change.

**R-H: H2's late re-request.** In the H2 arms, `radiant_nrf_lp_constlat_hw_miss` must read 0 (as built, see H2).
`radiant_nrf_lp_constlat_late` is recorded but is not a gate: with the DPPI restore, a late ISR is harmless. Also run
30 min with the console UART on (`power_diag.conf`) to load the interrupt mix, and check again.

## Files

- `README.md`: this analysis.
- `scripts/lp_timeline.py`: the timeline and the candidate arithmetic. It imports `tools/ant_power_est.py`'s current
  rows. Run it with the NCS toolchain's Python, `-I`.
- `lp_timeline_out.txt`: its output, with the ITIMER3 row and the X2 lower bound.
