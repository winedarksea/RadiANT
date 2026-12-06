# 0026 — Device provenance: the decision gate, and the rule for provisional values

- **Status:** accepted (owner, plan review 2026-11-28). The decisions below are
  taken; the values marked **provisional** are confirmed or moved by phase C
  (package 7c), which amends this record. Milestone 1 of the provenance run.
- **Date:** 2026-11-28
- **Decides:** which channel a dual-profile trainer serves provenance on; how
  FE-C-only devices and the treadmill share FE-C slot 3; the `0x0B` cap; how
  the tick latch is armed; where provenance is on by default; the floor and
  default T; the session cap; the failure budgets and policy windows; and the
  rule that keeps every provisional value off the wire.
- **Spec:** `docs/radiant-security.md` section 12 (12.1 and 12.2
  transport-neutral, 12.3 the ANT carriage, 12.3.12 the `0x0B` derivation, 12.5
  the provisional values).
- **Related:** [0008](0008-antplus-additive-pages-and-compat-security.md)
  (additive pages on ANT+ device types; section 11's compat layer, which
  provenance excludes on a channel), [0017](0017-fec-treadmill-control.md)
  (FE-C control, page 71), [0024](0024-contended-slots-alternate-and-are-collisions.md)
  (the two-master crossing every 205 s that a trainer serving on `0x0B` makes
  with itself).

> **Provenance.** Written from this project's own design, its spike ride and
> build sizes, and its source. The `0x0B` transmission facts in section 12.3.12
> come from the ANT+ Bicycle Power device profile (`D00001086` Rev 5.1, Table
> 7-2 and section 14), which ADR 0002 permits for profile documentation; they
> are stated as facts, not quoted. Nothing here derives from sdk-ant or from
> `libant.a`.

---

## Context

The provenance design (thirteen revisions, owner decisions settled) left the
spike to decide several values before phase 1 writes the spec. The plan review
of 2026-11-28 moved the spike runs that were not yet done (S-A crypto timing,
S-B scheduler and airtime, S-C relay and echo bracket) to the bench phase after
implementation, and took the decisions now from the evidence already in hand:

- **The stock-receiver ride, 2026-11-28** (8 segments of 40 s, nRF54L15 DK
  running S-B's `ride` image, Zwift on a Garmin USB-m stick, a Garmin Edge 1040
  on `0x0B`; results in `docs/spike-ride-results-20261128.md` at commit d2dbdc33,
  local tag `archive/prov-spike`, with the raw console, sniffer and head-unit files beside
  that branch's build output):
  - FE-C: **no provenance page was sent.** Zwift commands about every 1.3 s;
    the spike's hook put page 71 first with no fairness, and page 71 took every
    slot 3.
  - `0x0B`: 11.9 % of slots against a 12.5 % target and 24.4 % against 25 %,
    never two in a row. The Edge recorded no dropout and no held value; the
    owner saw nothing odd on either screen.
  - The longest `0x0B` power-page gap went from 0.75 s to 1.00 s at one in
    four.
- **S-A's build sizes** (`docs/spike-run-sheet-SA.md` at commit d2dbdc33, local tag
  `archive/prov-spike`, final): PSA P-256 costs about +27 to +34 KB flash and +7.5 to +8.5 KB RAM on
  both nRF54L15 (CRACEN) and nRF52840 (Oberon) for `apps/trainer` and a `0x0B`
  master; the treadmill BLE + HR row costs +10.4 KB / +4.6 KB because PSA is
  already linked for SMP.

## Decision

| # | Decision | Taken | Evidence | Phase C confirms with |
|---|---|---|---|---|
| 1 | Serving channel, dual-profile trainer | **`0x0B`** (Bicycle Power). Its FE-C channel carries no provenance page and stays byte-identical | Ride: clean at 12.5 % and 25 %; no controller traffic and no page 71 on `0x0B` | Bench item 8 (radio regression gate) |
| 2 | FE-C-only devices and the treadmill | **Slot-3 hook with three-way fairness** between page 71, on-request pages and provenance (section 12.3.11, F1 to F5): unchanged from provenance off while provenance is idle; round robin while it is pending, so page 71 waits at most 14 messages (19 across a common-page group) and provenance gets at least one available slot 3 in three; inside provenance a pending notice or transfer is owed one slot in three | The design. The ride's zero came from the spike hook, which had no fairness | S-B FE-C runs with 1 Hz commands; Zwift on the FE-C-only configuration |
| 3 | `0x0B` cap | **One provenance page in any four slots, never back to back; 1.00 s stated worst power-page gap** | Ride segment 6 | Section 12.3.12's derivation (done here, see below); bench item 8 |
| 4 | How the tick latch is armed | **On events the device already has, with no timer of its own.** The latch instant for a tick boundary is the earliest of: the first measurement update covering it; while at least one session is open and no update has covered it within one nominal update period `U`, the first transmit event on the serving channel after that; signing a statement (every crossed boundary is latched first, waiting at most `min(U, 1 s)` for an update to cover a fresh one; a close latches at acceptance with no wait); and a settings change (every crossed boundary is latched before the change applies). A measuring device therefore latches exact energy. Compiled in with no verifier present, the transmit-event and signing points never happen, so there is no extra wake-up. Section 12.1.8 states this as observable behaviour (refined in review rounds 1 and 2, below) | Goal 2 (no cost to ordinary users); review round 1 | S-B idle wake-ups under `lowpower.conf`; a coasting crank-event meter's checkpoints with a session open |
| 5 | Default-on in `apps/trainer` and `apps/power_meter` | **nRF54L15 and nRF52840, provisional.** Fallback: nRF54L15 only | S-A sizes above | S-A timings: keygen at init, sign, ECDH, ACK timing while signing, forced NVS erase |
| 6 | Floor and default T | **FE-C floor 4 s, provisional** (the design's fallback); **`0x0B` floor 2 s**; **default T 16 s** | The design's 9.3 % derivation (T = 2 s needs 12.5 % and FE-C gives about 9.3 % under 1 Hz commands) | S-B checkpoint delivery at 2 s and 4 s, with and without commands |
| 7 | Session cap and admission | **`_SESSIONS` default 2, with section 12.1.10's admission rule, provisional** | The design | S-B "every obligation at once" |
| 8 | Failure budget `F`, race-wide cap `R`, policy windows | **Reference figures, provisional** (12.5: `F` 16, `R` 64, `F_dev` 64, eligibility threshold 5 min, tolerance 2 %, the reconstruction bound falling with gap length, the event power cap 2,000 W, the set-aside span of 2 x the granted T capped at 2 s x `P_event`) | The design | Bench item 5 (failed-MAC rate with CRC repair on and off), the honest-ride gate |

### The rule for provisional values

**Each provisional value is a Kconfig default or a verifier policy value. None
is a wire field, and none sits inside a frozen vector.** When phase C moves one,
package 7c changes the default and its tests and amends this record. **A move
that would touch a frozen vector or section 12's wire format goes to the
owner.** Section 12.5 lists every provisional value with its kind; the phase B
audit checks that nothing provisional reached a vector.

The provisional values that are not in the table above but follow the same
rule (Kconfig defaults set by section 12 where the design gave no figure):
`F_dev` 64, the checkpoint budget (FE-C 0.25, `0x0B` 0.5625 checkpoint pages
per second), the hold time (30 s), the device rate limits (12.3.10), the
"no provenance" probe count (6), the reconstruction bound (2,000 W to 60 s,
1,500 W to 300 s, 1,000 W beyond), the event power cap on `P_event` (2,000 W),
the set-aside span (2 x the granted T, at most 2 s x `P_event`), `g_sched`
per channel type, the keepalive limit (4 per second per slot) and the
reference scorer's jitter tolerance (25 % of the channel period). Phase C
confirms them with the same runs as rows 7 and 8.

**A vector whose content depends on a provisional value carries that value as
an explicit input** (for example the reconstruction bound, or the floor T and
budget that decide a granted T). So phase C moving a default changes which
input a new run uses, never the content of a frozen vector.

### The `0x0B` cap, derived (row 3)

Section 12.3.12 proves the cap against the Bicycle Power profile's rules for a
power-only sensor: page `0x10` at least twice in every four messages, pages 80
and 81 at least once every 121 messages, calibration responses broadcast on
request with no deadline. It adds one rule the ride did not apply:

- **C2, twice in four.** Provenance never brings a four-slot window below two
  page `0x10`: no provenance page in slots `m = 117, 118, 0, 1` (next to pages
  80 and 81) or within three slots of a page 82. The ride's 1.00 s gap was a
  provenance page next to the 80/81 pair, which left one page `0x10` in four
  and is not what the profile allows.
- **C3, every other page keeps its slot.** Pages 80, 81 and 82 and calibration
  responses take exactly the slots they take with provenance off.

With C1 (the cap), C2 and C3 the worst power-page gap is three slots, **0.749 s,
under the 1.00 s ceiling** this record states. Page `0x10` runs at 2.979 Hz over
a whole 121-message cycle without page 82 (2.913 Hz with page 82 at once every
61 messages) and 3.004 Hz over whole four-slot windows away from the 80/81 pair.
Pages 80 and 81 keep their slots (every 121 messages, 30.21 s); provenance adds
no delay to a calibration response (C4); and provenance takes at most 29 of
every 121 slots (24.0 %). The 1.00 s figure stays the stated ceiling and the
test bound; the derivation shows the margin under it. (The plan's "page `0x10`
at 3 Hz" holds over stretches without the 80/81 pair; over a full cycle it is
2.98 Hz, accepted by the main session in review round 1.)

### Review round 1: the latch (row 4)

Review round 1 found that a latch armed only on the measurement update leaves
a stale tick when updates pause: a crank-event meter that is not pedalled
sends no update, so its opening statement would name an old tick, its
checkpoints would stop through a coast, a re-anchor fetched mid-coast would be
stale, and an entrant on a stationary meter in the pen could never become
ready. The ruling keeps "no timer of its own" and adds two latch points that
cost no wake-up: before signing any statement or close, and, while a session
is open, at each transmit event the device already performs. With no session
open the second does nothing, so compiled in with no verifier present the
device is still free. A boundary latched at one of those points with no update
since takes the energy credited so far: exact for a coasting meter, whose
power is zero. A statement's tick is then at most one tick plus one channel
period before the device took its manifest, which is how far section 12.2.5
widens the opening and re-anchor brackets on the early side.

**Review round 2 refined it.** The transmit-event point applies only when no
measurement update has covered the boundary within one nominal update period
`U` (the device is coasting or its updates paused); otherwise the update
covering it latches it, so a device that is measuring latches exact energy.
Signing a statement waits at most `min(U, 1 s)` for an update to cover a
boundary it has just crossed (round 3: never into the next boundary); a close
never waits. A settings change latches every crossed boundary before it applies,
with or without a session. The only residual placement error is part of one
event-driven revolution in progress at a transmit-event or settings-change
latch, carried by the next checkpoint and inside the event term (section
12.2.1).

### Review round 2: one honest hold (row 8)

Round 1 put the scorer's hold cap into the window allowance. Round 2 reverted
it: the allowance is the design's event term (the scorer's scheduled gap or one
revolution) times a **verified-side** power (the highest verified interval
average in the window, capped by policy), so nothing the scored side reports
can widen it. A single hold is handled where eligibility is decided: a window
at or above the eligibility threshold decides on its sustained excess, with
the largest excess inside 2 x the granted T set aside, capped at 2 s x
`P_event` (round 3), and a 20 min window joins the reference list. One hold,
dropout or short burst is reported in its short windows as held-value
over-credit or mismatch, is "effort not verified" under the reference
competition policy, and leaves eligibility unchanged. Section 12.2.7 works
cases 8, 9, 17, 20 and 22.

### Also recorded

- **Heart rate is not a provenance target.** Its page byte is 7-bit (the
  toggle), so the manufacturer-specific range `0xE0`-`0xFF` cannot be
  expressed. Provenance is on `0x0B` and `0x11` in v1; `0x77` is milestone 2.
- **`apps/smart_trainer` is not a provenance target in milestone 1.** It gets a
  compiled-out zero-cost row only, and is the natural host for milestone 3.
- **Provenance and compat are mutually exclusive on a channel in v1** (one
  scheduler client seam on `0x0B`); both configured is refused at init.

## Phase C: which rows it confirms, and with what

| Row | Confirmed by | What would move it |
|---|---|---|
| 1 | Bench item 8 at T = 16 s, each relay topology, same-window controls; the stock Zwift ride (item 6) as the compatibility gate | A power-page gap, rate or command-latency regression on `0x0B` beyond the gate's margin; a stock receiver reacting to `0xF5`/`0xF6`. Fallback: serve on FE-C with the 4 s floor |
| 2 | S-B FE-C runs with 1 Hz commands; Zwift on the FE-C-only configuration | Provenance starved of slot 3, or page 71 beyond 14 messages |
| 3 | Bench item 8 | A receiver showing a dropout or held value at the cap |
| 4 | S-B idle wake-ups under `lowpower.conf`, provenance off against on-but-idle | Any extra wake-up with no verifier present |
| 5 | S-A timings on both SoCs | Keygen, sign or ECDH disturbing ACK timing, or NVS erase under load: fall back to nRF54L15 only |
| 6 | S-B checkpoint delivery at T = 2 s and 4 s with and without commands | FE-C delivery at 4 s under commands below the bench's target: raise the FE-C floor |
| 7 | S-B "every obligation at once" (a 2 s and a 16 s session, a transfer and a notice) | The longest checkpoint gap or the transfer time out of bounds: lower the cap or tighten admission |
| 8 | Bench item 5, the honest-ride gate (case 24) | Honest sessions terminated per ride-hour above zero with CRC repair on, or a false-ineligibility rate above the target |

## Consequences

- Package 2a builds the FE-C slot-3 hook with the fairness of row 2, and 2b the
  `0x0B` seam with C1 to C5 and the tests section 12.3.12 lists.
- Section 12 pins every wire byte; the generated examples in
  `tools/vectors/provenance/examples.md` stay provisional until vector set 1 is
  frozen. After that a wire change needs the owner; a provisional value never
  does, because none is on the wire.
