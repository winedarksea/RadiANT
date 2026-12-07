# 2026-12-07 master-slot check and 54L15 receiver check

Follow-up to `2026-12-06-garmin-compare`, with two questions:

1. Does the master-slot fix stop the faster master losing slots on a
   multi-master transmitter?
2. Was the 54L15's 12-06 receive flag caused by the firmware or by where the
   board sat?

Rig: `rig.toml` in each run folder, a copy of
`tools/compare_rigs/2026-12-07-l15-check.toml`. All boards sat in a rough
circle about 10 cm apart.

## Images

- **Before** = the compare-3 images (b7462e72) on the 54L15 and the 5340
  net core.
- **After** = 48dc50cc (wip/master-slot-repost). That commit has three parts:
  - A: a skipped master slot raises 0x09.
  - B: a listening master posts its next slot from the turnaround close.
  - C: tool changes.

  Images for the after runs:
  - 54L15 DK: build_all `l15` row, hex sha256
    `eb26b0da4528b1df4ec7623bfcee3aa40759b4459b353c6d9d153228ab861447`,
    flashed without erase.
  - 5340 DK net core: apps/dongle cpunet, `zephyr.hex` sha256
    `a0813ff35c792c97edf0ec4ed78466816a242c602ae46817fff363facbb56cb0`.
  - The app core was not changed.
- The Dongle (f7ad680f) and the Pro Micro (b7462e72) were **not** reflashed.
- Builds ran at Idle priority during the before window.

## E1–E3: round C ramp, 8 sensors, 120 s (`before/`, `after/`)

"Sent %" is the transmitter's EVENT_TX count divided by its expected slots.

| sensor | sent % before | sent % after | Garmin loss before → after | ProMicro | Dongle |
|---|---|---|---|---|---|
| #54253 radar (faster master) | **86.13** | **99.34** | 22.56 → 9.45 | 14.52 → 0.73 | 14.97 → 1.35 |
| other 7 sensors | 99.00–99.67 | 99.17–99.67 | 4.2–9.2 → 4.4–8.7 | 0.2–1.7 → 0.6–1.2 | 0.2–1.9 → 0.6–1.4 |

What changed:

- **Pacing.** Before, the ant_sim pacing check FAILED on both transmitters,
  with 60 slots sent on the wall-clock fallback. After, every
  message was paced by EVENT_TX, with 0 fallbacks.
- **Slot accounting.** EVENT_TX plus the new 0x09 collisions matches the
  expected slot count to within one slot on every channel.
- **Radar loss.** The radar's receiver loss now matches the other sensors'.

**The ≥99.5 % sent target was NOT met.** CSC, HR and SDM reached 99.34, 99.34
and 99.17 %. What remains is 2–7 reported collisions per channel per 120 s,
which is within the before window's spread. Those slots are now *reported*;
they are not a second scheduler bug.

## E4: the 54L15 as receiver, round A loss + ladder (`l15rx/`)

The 5340 transmitted. The 54L15 received beside the Garmin, the Pro Micro and
the Dongle, in the same window.

| receiver | loss % | ladder knee | verdict vs Garmin |
|---|---|---|---|
| Garmin (reference) | 0.17 | -28.89 dBm | |
| Pro Micro | 0.08 | -27.74 dBm | loss Equal, ladder Worse (+1.15 dB) |
| Dongle | 0.00 | -33.33 dBm | loss Equal, ladder Better (-4.44 dB) |
| 54L15 | 0.00 | -28.57 dBm | loss Equal, ladder **Equal** (+0.32 dB) |

- Every receiver lost 0 % at every ladder step down to -20 dBm, and 7.5–12.9 %
  at -40 dBm.
- The knees fall in the -20/-40 gap, so they are interpolated within that
  bracket. Read the ladder verdicts as coarse.
- **Conclusion:** at ~10 cm the 54L15 receives as well as the Garmin. The
  12-06 flag came from where the board sat, not from its receive path, so it
  needs no TODO.

## E5: acquire with jitter, round C, 20 cycles (`acquire/`)

Acquire was rerun with the new jitter: each cycle waits a random delay of up
to one 8182-count period, the same delay for every receiver. The jitter is
recorded in `summary.json`.

| receiver | median | Q1–Q3 | acquired | verdict vs Garmin |
|---|---|---|---|---|
| Garmin (reference) | 0.13 s | 0.09–0.19 | 20/20 | |
| Pro Micro | 0.12 s | 0.11–0.16 | 20/20 | Equal |
| Dongle | 0.12 s | 0.09–0.17 | 20/20 | Equal |

- **The 12-06 phase lock is gone.** Times spread from 0.02 to 0.45 s from cycle
  to cycle, with no sawtooth. All three receivers rise and fall together,
  because they share one delay per cycle.
- The medians sit near half a period, which is what the jitter should give.
- The 12-06 acquire figures should be read with that run's phase-lock caveat.

Chart: `acquire/charts/acquire.svg`, drawn with `tools/compare_charts.py`.
This is the acquisition chart to use in place of 12-06's. The firmware in its
footnote was set by hand with `--commit`, because the rig's meta string
describes the before and after runs.
