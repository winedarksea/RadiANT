# Bridge coexistence measurements, 2026-08-13 and P3.5

Checked by: nothing re-runs this record. It is the text of
`docs/radiant-bridge.md` sections 7.3c and 7.4.1 to 7.4.3 (with the banner that
headed them) as of commit a6f18c68, moved here unchanged when section 7.4 was
rewritten as a summary of where the gate stands. Only relative link paths were
adjusted for the new location. The section numbers below are the old ones:
7.3c, 7.4.1, 7.4.2, 7.4.2a and 7.4.3 are retired in the reference and are not
reused, so a citation of "`radiant-bridge.md` section 7.4.2" means the section
of that number in this file. The present summary, its limits and the open
measurements are in
[the bridge reference, section 7.4](../../radiant-bridge.md#74-the-coexistence-gate).

Two later facts bear on this text. The 15.4 driver panic in 7.3c's warning box
is bug 24, fixed by the `RADIO_IS_OURS()` guard
([`../p4-coexistence-bugs.md`](../p4-coexistence-bugs.md#bug-24-shared-radio-registers-written-with-no-timeslot-held)).
*Correction, 2026-12-06:* section 7.4.2a's "Better than 99.8 % of sends
complete inside 128 µs in both roles" overstated SED: its own table gives
2384/2400 = 99.3 % for SED and 2397/2400 = 99.9 % for MED. The sentence now
reads "better than 99.3 % (MED 99.9 %, SED 99.3 %)"; nothing else was
edited.

The banner's "superseded for the bridge arms" still holds: these arms ran on
images from before the pinned self channels of the reference's section 10.1b.

---

## 7.3c P3.5 measured — 21.8 %, and §7.3a's arithmetic holds

The reverse-direction measurement §7.3a asks for: 802.15.4 frame loss *caused by*
ANT blackouts, taken with `coex154` on an nRF54L15 DK against a generator on an
nRF5340 DK, 150 s per arm at 50 frames/s, loss over the received sequence span.

| Arm | PSDU 127 (~4.25 ms) | PSDU 40 (~1.28 ms) |
|---|---|---|
| Bench floor — `radiant` not linked | 4.16 % / 5.42 % (repeat) | 2.05 % |
| **1** — arbiter up, 0 ANT channels | 4.88 % / 4.71 % (repeat) | 1.86 % |
| **2** — 8 masters, offsets spread | **21.78 %** | **10.47 %** |
| 3 — 8 masters, offsets bunched | 7.23 % — **confounded, do not use** | not taken |

**Attributable cost (arm 2 − arm 1): 16.9 pp at 127 bytes, 8.6 pp at 40 bytes.**
Arm 1 moved 0.17 pp across an A/B/A and the floor moved 1.26 pp, so bench noise
is ≈ ±1.3 pp and the 16.9 pp is about thirteen times it.

**§7.3a predicted 18 % for this row, or 24 % with the follow-on reserve.
Measured 21.8 % absolute — inside the bracket, 2.2 pp short of the pessimistic
figure.** The arithmetic in that section is confirmed rather than merely
plausible. Whether 21.8 % trips its "revisit the Matter data model before P7"
trigger is a judgement call and is deliberately left open here: it is far closer
to the pessimistic figure than to the headline one, and the 24 % threshold is
not literally cleared.

**An arbiter with no competitor costs nothing measurable.** Arm 1 against the
unlinked floor is ~0.5 pp, inside the noise. That is the closest thing to an
arbitration-only measurement available, and it agrees with the forward-direction
result in §7.4.2.

**What these numbers actually measure, stated because it is easy to overclaim.**
On nRF54L there is no build of the 15.4 driver without MPSL, so arm 1 is
15.4-*with*-an-arbiter-and-no-competitor. The 16.9 pp is therefore the cost of a
second stack's **demand**, not the cost of arbitration.

Three caveats that bound this result:

- **Arm 3 does not measure clustering, so §7.3a's "clustering is guaranteed
  rather than avoidable" assertion is still untested.** With all offsets at
  zero the scheduler can only place one window per period: gate counters over
  the same window show `granted=2089` (~34/s ≈ 8 masters × 4.06 Hz) for spread
  against `granted=285` (~4.6/s ≈ **one** master) for bunched. Bunched is not
  "same duty, clustered" — it is one-eighth the duty. Testing it needs a
  scheduler that can stack coincident windows, or a different way to force
  clustering.
- **The instrument perturbs the measurement, badly, and the figures above are
  the quiet build.** With `CONFIG_RADIANT_SWEEP_DEBUG=y` the same arm reads
  27.9 % against 21.8 % — 6 pp of instrument — because `prj.conf` sets
  `LOG_MODE_IMMEDIATE=y` and the gate's ~1 Hz multi-hundred-byte dump is written
  synchronously in context. Recorded in `coex154/rx_ant.conf`.
- **The raw console captures were not retained**, unlike the P4 arms in
  `build/p4logs`. The numbers above are as reported from live readings and have
  not been re-derived from a saved artefact. Re-take before quoting them
  anywhere load-bearing.

### What was changed in response: the end margin is now split by grant class

The 16.9 pp is the cost of this stack's **demand** for air, so the lever is the
size of the reservation rather than anything about arbitration. The gate charged
every reservation a single 2000 µs hand-back margin (`END_MARGIN_US`), sized for
the *extendable* class — an elastic grant asks MPSL to grow itself from that
compare, so its margin must contain `MPSL_TIMESLOT_EXTENSION_MARGIN_MIN_US` as
well as the signal path.

A tracked receive window and a transmit can never reach `ACTION_EXTEND` (the
`SIGNAL_TIMER0` case is gated on `g.extendable`), so MPSL's extension minimum
never bound them and they were paying for it anyway. They are now charged
`END_MARGIN_FIXED_US` = 750 µs, which covers the signal path alone: Nordic's own
timeslot sample measures that at ~166 µs, 250 µs was measured *asserting* during
this gate's bring-up, and 750 is 3× the value that actually failed.
`END_MARGIN_EXTEND_US` stays at 2000 µs for the elastic class, and
`GRANT_OVERHEAD_US`/`MAX_WINDOW_US` — the ceiling handed to the scheduler — stay
computed from it, since that ceiling must hold for the longest overhead any
class carries.

Effect: **1250 µs off every tracked-window and every transmit reservation**,
about 38 % of a ~7500 µs tracked slot's footprint. The compare that ends the
grant does not move — it marks the end of the *air*, which is the same instant
either way — so this is reserved-and-unused air handed back, not a retiming.

**It is not measured yet, and the failure mode is not a lost packet.** An end
margin that is too small is an MPSL **overstay assert**, which halts the
board. Before §7.3c's arms are re-taken, the change owes a **60 min 8-master
soak with zero MPSL asserts and `overstayed == 0`** in the gate dump (`over=`
and the new `em=` field beside `len=` in the `gate:` line; `late_disarm` must
stay 0 and `grant_end_calls` must keep matching `granted`).

**`foreign=0` on channel 26 is not evidence of a deaf receiver.**
`coex154/Kconfig` picks channel 26 because it is furthest from BLE
advertising and most Wi-Fi, so there is normally no ambient traffic there to
hear. Pointing an OpenThread leader's multicast pings at it
(`ot ping ff02::1 100 60 0.3`) moved `foreign` from 5 to 123, with the code
exactly as committed — no fix required. Do not read a quiet channel as a
broken receive path.

> ### ⚠ A REAL COEXISTENCE DEFECT FOUND WHILE TAKING THIS, AND IT IS NOT
> ### `coex154`'s
>
> Under contention the 15.4 driver panics:
> `NRF_802154_ASSERT(radio_is_disabled)` at `nrf_802154_trx.c:380`, from
> `wait_until_radio_is_disabled()` inlined into `rxframe_finish()`. The driver
> finishes an RX, triggers `TASKS_DISABLE`, spins `MAX_RAMPDOWN_CYCLES` waiting
> for `RADIO->STATE == DISABLED` — and never sees it, because the gate has taken
> the RADIO and ramped it back up.
>
> It was made survivable **inside `coex154` only**, by overriding the `__weak`
> `nrf_802154_assert_handler()` to count instead of `k_panic()`; that is what
> allowed the A/B to be taken at all, and `drv_assert` is printed beside every
> loss figure. **A run with `drv_assert > 0` is a lower bound on a broken
> configuration, not a clean measurement.** The figures in the table have
> `drv_assert = 0`.
>
> The underlying race is untouched and is latent even in the quiet build —
> zero hits across ~20 minutes of quiet runs is absence of evidence, not a
> guarantee. It is the same seam as the sweep-window routing leak in §7.4.2:
> both are the 15.4 driver and the gate disagreeing about who holds the RADIO
> at an instant MPSL thinks is settled.

## 7.4 The coexistence gate (results as recorded)

> **The recorded baselines below are SUPERSEDED for the bridge arms (2026-11-03).**
> §10.1b changed what the self channels do on air — pinned channels, no
> discovery outside the pairing window, and `bridge.conf` no longer the
> byte-identical pre-packages-A-C image (its off arm is now a one-row table on
> the same code path). The numbers stay as history; they describe images that
> no longer exist, and the gate is to be re-measured on the new ones before
> anything is concluded from them.

### 7.4.1 First measurement, 2026-08-13 — the gate FAILS

Six arms in one sitting on an nRF54L15 DK. Baselines:
[`2026-08-13-radiant-coex-thread-med.json`](../../../archive/benchmarks/2026-08-13-radiant-coex-thread-med.json),
[`2026-08-13-radiant-coex-thread-sed.json`](../../../archive/benchmarks/2026-08-13-radiant-coex-thread-sed.json).

| Arm | ANT delivered | Thread send latency, worst | MAC retries | Failed sends |
|---|---|---|---|---|
| Control (no OpenThread) | **961 / 961**, loss −0.01 %, twice, 25 min apart | — | — | — |
| MED, ANT loaded | **0 / 961** | 270 µs (260 µs idle) | 96 (144 idle) | 0 of 2400 |
| SED, ANT loaded | **0 / 961** | 347 µs (296 µs idle) | 330 (76 idle) | 0 of 2400 |

Against the **+0.5 pp** bar this is a decisive fail, and not a loss figure in
any useful sense: 100 % here means *the channel never acquired*. With the
Thread load transmitting, 22 796 scan chunks were placed and **none
completed** — the loaded arm is a receiver that never starts, not a degraded
control arm. Arbitration itself was ruled out as the cause: the same rig
without OpenThread measured 961/961 twice, A/B/A delta 0.00 pp. The
grant-abort invariant held throughout — `grant_end_calls` tracked `granted`
exactly (15 449/15 449 MED, 13 687/13 687 SED) with `late_disarm`,
`idle_disarm`, `overstayed` and `invalid_return` all zero, across 131
`EXTEND_FAILED`s and an arbiter refusing 39–47 % of everything asked of it.

Formal verdict, from `ant_ab.py` against `[gates.coexistence]`:

```
| coexistence (second stack on) | 0.000 % | 100.000 % | <= second-stack-off + 0.5 pp | FAIL |
  second stack: thread_med; 100.000 % is over the 1.5 % ceiling on its own
```

Identical for `thread_sed`. **Root cause was found the same day and the gate
now passes — see §7.4.2.** It was five separate defects in series, each
hiding the ones behind it. This section's numbers are superseded and kept
only as the record of the failing measurement.

One limitation bounds the absolute figures above: the reference master was
`tools/ant_sim.py` driving a Dongle, which `baseline.schema.json` deliberately
refuses as a baseline transmitter, so `loss (exact)` is absent from every arm
and these absolutes cannot be read against the ~0.4 % floor. Arm-to-arm
deltas are unaffected.

### 7.4.2 Five defects in series — and the gate now PASSES

All found and fixed the same day. Numbers below are independently re-measured on
the fixed tree, not carried over from the work that produced the fixes.
Baselines: [`…-med-fixed.json`](../../../archive/benchmarks/2026-08-13-radiant-coex-thread-med-fixed.json),
[`…-sed-fixed.json`](../../../archive/benchmarks/2026-08-13-radiant-coex-thread-sed-fixed.json).

| arm | before | after | vs control |
|---|---|---|---|
| p4ctrl, 240 s | 961/961 | 959/962, **0.30 %** | — |
| p4med, 240 s | **0 of 961** | 960/961, **0.09 % — PASS** | **−0.21 pp** |
| p4sed, 240 s | **0 of 919** | 957/960, **0.30 % — PASS** | **0.00 pp** |
| ztest, 3 apps | — | **672 pass, 0 fail** (core 627, api 22, gate 23) | — |

`ant_ab.py` against `[gates.coexistence]`, both roles:

```
| coexistence (second stack on) | 0.300 % | 0.090 % | <= second-stack-off + 0.5 pp | PASS |   (MED)
| coexistence (second stack on) | 0.300 % | 0.300 % | <= second-stack-off + 0.5 pp | PASS |   (SED)
```

An ANT+ channel and an attached, transmitting OpenThread node now share one
radio at no measurable cost to either: the contended MED arm measured very
slightly *better* than the control, which is scatter rather than a real
advantage, and the Thread side completed 2400 sends per arm with zero failures.
The arbiter is close to free — 4 of 970 requests blocked in MED, 16 of 986 in
SED.

**The pre-fix sitting's "SED is harder than MED" correction does not survive**,
and §7.3b's caveat should be read with that in mind: on the fixed build the
direction is the same but the magnitude is negligible (1.6 % of requests blocked
against 0.4 %), so that finding was mostly measuring bug 23 rather than the
role. Neither role is a worst case at this load. Do not lean on either claim
without re-measuring at higher sensor counts.

### 7.4.2a The scheduler cost, from the Thread side

§7.4.2 reports what coexistence costs **ANT+**. This is the other direction, and
it is the column the §7.4 tables never had: what arbitration costs **Thread**.
It is not a new sitting — every number is read out of the consoles
`scripts/p4_arm.ps1` already captured on 2026-08-13 (`thread lat us:` and
`thread mac d:`), which nothing had ever tabulated.

| | p4ctrl (control) | p4med (Thread MED) | p4sed (Thread SED) |
|---|---|---|---|
| MAC frames sent, cumulative | — (no load) | 2 407 | 4 935 |
| MAC retries | — | 20 (0.83 %) | 32 (0.65 %) |
| CCA failures / aborts / busy | — | **0 / 0 / 0** | **0 / 0 / 0** |
| Send latency ≤ 128 µs | — | 2 397 | 2 384 |
| Send latency 128–256 µs | — | 3 | 16 |
| Send latency > 256 µs | — | **0** | **0** |
| Worst single send | — | **311 µs** | **431 µs** |
| Gate requests blocked | 0 of 965 | 4 of 970 | 16 of 986 |
| Gate `eagain` | 7 | 49 | 82 |
| Grant skew | 0 | 8 548 | 6 055 |

**Reading it.** Arbitration is close to invisible to Thread. Better than 99.3 %
of sends complete inside 128 µs in both roles (MED 99.9 %, SED 99.3 %), nothing at all lands beyond
256 µs, and the worst single send in either arm is 431 µs — against an ANT+
window that recurs every 250 ms. There were **no** CCA failures, aborts or busy
returns in either role, which is the result that matters most: the 802.15.4 MAC
never found the air taken when it went to use it. The retry rate (0.65–0.83 %)
is ordinary 802.15.4 behaviour at this scale and does not differ meaningfully
between the roles.

The SED arm is the slightly more contended one on every column that moves
(16 blocked against 4, 82 `eagain` against 49, a 431 µs worst case against
311 µs), the same direction §7.4.2 found from the ANT+ side and the same
negligible magnitude. Neither role is a worst case at this load. These
scheduler-cost numbers are the Thread stack's own account of its own sends
and are unaffected by §7.4.1's transmitter limitation (below), which bears
only on the ANT+ loss column.

### 7.4.3 Re-taking the three arms against an admissible transmitter — OUTSTANDING

§7.4.1's limitation stands and is the reason the loss column above is missing.
The fix is to re-take all three arms with `apps/sim` **firmware** as the master
rather than a host script driving a dongle.

**That transmitter now exists and is proven** (2026-08-15): `apps/sim` builds on
the v3.2.4 pairing and runs on an nRF54L15 DK, and a Feather DUT decoded it at
100.06 W against 100 and 80.09 rpm against 80 with clean accumulator continuity.
`apps/sim` also builds for `nrf52840dk` and the Feather, so the rig is
Feather-as-master / L15-as-DUT / nRF5340-DK-as-Thread-peer.

**It is nevertheless blocked, and not on equipment.** Three back-to-back A-leg
repeats on that rig measured 7.94 %, 4.87 % and 7.04 % loss — a 3.07 pp spread
against `repeat_a_max_delta_pp = 0.35`, whose own rule voids a sitting. A
coexistence delta of 0.5 pp cannot be read out of a bench with 3 pp of run-to-run
scatter, so re-taking the arms today would produce numbers that look like
results and are not. See the header of `tools/ab_gates.toml` for the full
measurement and the likely cause (a real trainer broadcasting three device types
continuously on the ANT+ frequency). Power that down, confirm the A1/A2 delta is
inside 0.35 pp, and this becomes one sitting.

Five defects were found and fixed the same day to reach §7.4.2's PASS,
each hiding the ones behind it: a doubled endpoint-register snapshot in
`radiant_radio_init()` that undid the per-grant routing swap; the swap set
being decided by a one-time boot-order race rather than re-read at every
grant entry — **the actual root cause of the 0 % in §7.4.1**, since an empty
mask left the swap compiled in but permanently inert and the 802.15.4 driver
wrote its own `PUBLISH_ADDRESS`/`SUBSCRIBE_RXEN` over ours, unrefused and
unlogged, so every granted timeslot ran to its TIMER0 end with the operation
still armed and was reported `DONE_DENIED`; the RADIO NVIC line being enabled
once at startup rather than per grant — on nRF54L the Timeslot API user must
enable and disable it itself, and OpenThread's own teardown disabled the same
vector from under it; `elastic_skew_us` moving a reservation's `start`/`end`
without moving the staged operation's `t_open`/`t_close`, which was
self-sustaining (each `ETIME` refusal fed the skew another step) and was
removed rather than repaired; and a stale `TIMER0`/`CC0` compare left over
from the previous grant, which latched `EVENTS_COMPARE0` and fired
`SIGNAL_TIMER0` ~14 µs into a window not due to open until 231 µs, closing it
immediately — invisible on every control arm because grants there follow each
other too closely for the stale compare to survive (stale-compare counter:
0 in control, 963 of 965 grants in a contended arm), fixed with a single
`nrf_timer_event_clear()` in the same three-step ordering `gate_release()`
already used elsewhere. Full per-bug detail is in git history and the
consoles listed in [`archive/captures/coex/`](../../../archive/captures/coex/README.md)
(moved to a release asset that is not uploaded yet).

**Still open, and neither costs tracked packets:**

- **Long sweep/ED windows can still lose their routing** to the 802.15.4
  driver's in-grant `nrf_radio_reset()`, because their grants are tens of
  milliseconds — wide enough to contain the MPSL work queue being scheduled.
  A discovery-*speed* cost beside a second stack, unmeasured as a rate, and
  not costing tracked packets.
- **The `DONE_DENIED` livelock is fixed** (`CONFIG_RADIANT_SEARCH_DENIAL_ESCAPE`):
  a chunk that is always denied left `dwell_remaining` unchanged and the
  sweep never left the set (observed frozen on set 3, re-arming ~110×/s).
  After eight consecutive zero-credit denials, one eighth of the set's dwell
  budget is now credited instead, so a fully-denied set completes in ≤64
  denials (~0.6 s) and a fully-denied sweep in ~19 s against a healthy
  8.3 s — a quantum credit, not a pointer advance, so the seen cache still
  steers re-acquisition. Compiled out where no arbiter exists; counted as
  `denial_escapes` on the SWEEP debug line, deliberately not in the `0xF6`
  health reply.
- **`radiant/tests/CMakeLists.txt` never listed `src/profiles/radiant_profile_rd.c`**,
  so `radiant_profile_rd`'s 25 tests had never run once. Fixed; they pass.
