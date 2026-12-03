# Workstream 1a report: honest-ride SPV forensics (saved by the main session from the agent's hand-back)

Agent commits: wip/prov-spa 8efda2e9, 60a4e9fd. Results: spa/results/f_*.json (final runs);
forensics spa/forensics_*.csv; corpus helper spa/harness.py (SEEDS54, run_many); rule modes
spa/rulemode.py; probes spa/probes.py run|compare <mode>; attack sweeps spa/attacks.py,
spa/attacks2.py.

Main-session recount from the saved JSON (2026-11-30): f_base 13/54 SPV, 52/54 eligible at 300 s;
f_fix 54/54 eligible at both thresholds; f_fixADP (fetch fix + iv + v + vi): 42/54 SPV without rule i,
43/54 with i, 54/54 with i+iis, max forgiven hold 1,366 J/h (cap 2,000).

## 1. Baseline, 54 rides (63 ride-hours)
Seeds 0..53, unchanged case 24 generator (3 per combination; 0..17 = today's corpus, reproduces
0/18 lose eligibility, 4/18 SPV): eligible 52/54 at 300 s, 50/54 at 60 s; SPV 13/54 (24 %);
effort-not-verified 4.03/h (300 s), 3.05/h (60 s).
- Seeds 22, 40 (FE-C, two slots, crossings): "no signed close", receipt still preliminary at the 150 s
  tail (two FE-C closes under 1 Hz commands take longer). With a 400 s tail: 54/54 eligible at 300 s,
  51/54 at 60 s. The 1b gate must judge after a >=400 s tail or on final receipts.
- Seeds 28, 34 at 60 s: opening statement lost at the RESEND cap -> race not covered.

## 2. Causes (1,991 non-verified rows)
- 1,609 under-scored: hold-then-0 W across gaps > 2 s; 1,579 are FE-C (crossings 863, scattered 508, clusters 208).
- 178 held over-credit into crank coasts; 38 across sprint ends.
- 38 allowance collapse: P_event < 50 W in whole-coast intervals (phase B finding 4).
- 99 resolution-not-met in one ride: seed 48 lost 4 single-copy checkpoints in a row (80 s gap).
- 9 rides with 40-64 s straddles.

## 3. Accumulated method: two server/model defects and one scorer defect
- tools/ant_race_server.py:265: FE-C accumulated g_sched 0.25 s, but under 1 Hz commands page 25
  arrives every 1.25 s (always slot 2; slot 3 goes to page 71/provenance; FecSchedule,
  ant_provenance_model.py:1565). The back-fill moves energy up to 1.25 s against an allowance 5x too
  small. 1.25 s fixes the new mismatch/held windows and the under-scored growth.
- tools/ant_race_scorer.py:585, :608: after a span with no average, the new baseline holds a stale
  _last_avg marked fresh; a coast is scored at pre-coast power (seed 34: 181 W through a 16 s 0 W coast,
  lost eligibility). Holding the new page's instantaneous power restores 54/54 eligible.
- Scorer design: the 2.25 s horizon discards the accumulator, so crossing gaps (4.75-7.25 s) still score
  0 W. 20 s horizon is right for time-synchronous sources (FE-C, 0x0B trainer); wrong for crank-event
  meters (9/18 ineligible from coasts). Crank meters stay instantaneous.
- The simulator is consistent; not the defect.

## 4. Rule combinations (54 rides)
fix = FE-C fetch fix + 400 s tail. iv = per-source scorer method (FE-C and 0x0B trainer accumulated with
rebase fix, 20 s horizon, FE-C g_sched 1.25 s; crank instantaneous). v = T = 4 s from gun-40 s to gun+40 s
and from finish-40 s. vi = P_event also includes the interval each side of the window. iis = strict (ii):
event-driven sources only; per window <= min(1 kJ, 2.5 s x P_event); 2 kJ/h per ride cap. Today's
tolerance for comparison: 900 J per sprint window, 19.4 kJ/h (2.15 % of a 250 W hour).

| Combination | SPV | Eligible 300/60 s | env/h | Worst attack beyond today | Probes/cases that change |
|---|---|---|---|---|---|
| today | 24 % | 96/93 % | 4.03 | baseline | none |
| fix | 28 % | 100/100 % | 4.13 | 0 | Case27; R148g RESEND count |
| fix + i | 48 % | 100/100 % | 4.13 | 0 (moved energy capped by allowance) | R95 under-scored-only ride becomes SPV (intended) |
| fix + i + ii, cap 2/3 kJ/h | 78/83 % | 100/100 % | 4.13 | +1.0/+1.46 kJ per window; <= cap/h | none |
| fix + i + ii, no cap | 83 % | 100/100 % | 4.13 | +2.2 kJ/window; +8.1 kJ/h (0.9 %) | none |
| fix + i + iii | 57 % | 100/100 % | 4.13 | +1.0 kJ/window; +3.1 kJ/h | 79 server spike cases (iii alone) + Case08: REJECT |
| fix + iv | 61 % (i+iis 70 %) | 100/100 % | 2.98 | FE-C acc allowance rises to today's instantaneous level | Case23 (expects 0.25 s) |
| fix + v | 26 % (i+ii 2 kJ: 93 %) | 100/96 % | 4.14 | 0 for SPV; p86(b) becomes eligible | p86b; Case06 late; Case09 verified; R135/R141 geometry |
| fix + vi | 35 % (i+iis 76 %) | 100/100 % | 2.75 | +0.24 kJ/window | Case02 honest pair verified |
| fix + iv + v + vi + i | 80 % (43/54) | 100/100 % | 2.29 | +0.24 kJ/window; 0/h | iv + v + vi + R95 |
| fix + iv + v + vi + i + iis | 100 % (54/54) (93 % with 1 kJ/h cap) | 100/100 % | 2.29 | crank only: +1.0 kJ/window, <= 2 kJ/h (0.22 %) | none beyond row above |

Honest forgiven over-credit on the 11 crank rides using iis: 43-1,366 J/h; largest honest per-window 551 J.

Probe coverage per mode: tools/test_ant_race_acceptance.py (all but the case 24 corpus),
tools/test_ant_race_server.py (212), scratch suites 4cs_sec2-4cs_sec7, p41, p43, p44, p50, p51, p80, p82,
p82b, p84b (1-4), p85, p86, p88, p88b. Rules i, ii, iis, iv, vi: nothing ineligible/not-SPV today becomes
eligible/SPV except the intended R95 case. Rule v: p86(b) flips to eligible (the set-T request 40 s
before the line refreshes the idle timer, so a close the relay holds 250 s survives; same state as p86(a),
eligible today = the phase B eligibility gap, not a new mechanism). Recommended combination + loose
eligibility bound makes p86 a/b and p80 b-e ineligible (checked). Case 17 sticky watts ineligible in every mode.

Densification: session-page share around each line 7.2 % (one slot) vs 2.3 % mid-race; about 0.16 % of a
70 min race; ~5 % fewer legacy power pages in the 40 s before each line. No device change (set T and the
two-grant schedule R126 exist). The server's line schedule must never request a coarser T than the race's
own and must return to default_t_code, not 16 s.

## 5. FE-C fetch fix (server only)
Cause: (a) tools/ant_race_server.py:1447-1477: the early RESEND names unsent first-pass frames; the device
ignores them but counts them toward its cap of 4 (ant_provenance_model.py:1087); further RESENDs fire every
~3.5 s while the device drains the previous repair queue at ~2.7 s/frame. In FEC_LATE the cap was spent in
45 s, the object abandoned at the 90 s timeout, the open retried after the gun. (b) Case 27: verifier
fetch_timeout_s = 150 (ant_provenance_verifier.py:626) gives up a statement whose frames, starved by
notices, were still arriving.
Fix: early RESEND names only frames behind the last one received; a gap is "quiet" only after
max(3 s, 2 x observed frame interval); a tail RESEND waits max(20 s, 3 x interval); no new RESEND while the
last one's queued frames may still be draining ((queued + 1) x interval + 2 round trips); RacePolicy sets
the verifier's fetch_timeout_s to 330 s.
Results: FEC_LATE opens before the gun and is eligible; case 27 0/3 fetches abandoned; FE-C corpus 18/18
eligible at both thresholds (today 16/18, 14/18).
Touches: server only; no device C, no session protocol, no frozen vectors. Set2 pins fetch_timeout_s=150
as a literal (gen_provenance_set2.py:81), so the VerifierPolicy default stays. Test expectations to update:
Case27 test_repeated_changes (first epoch now reported, no span); R148g RESEND count (close verifies with 4).

## 6. Eligibility gap
| Eligibility bound | Without densify | With densify |
|---|---|---|
| Strict (SPV's: interval <= 64 s, straddle <= 32 s, no uncovered time) | 8/54 lose eligibility | 0/54 |
| Loose (interval <= 128 s, straddle <= 64 s, uncovered <= 60 s) | 0/54 | 0/54 |
Probes closed by either: p80 b-e, p84b 1-4, p86 a/b (p82, p82b already ineligible). Honest cost outside
the corpus: mid-race outages 5/50 server random rides fail (loose), 9/50 (strict); the R154 short-gap
control test; Case25 cold entrant 60 s before the gun. Softer alternative: time inside an over-long
interval counts as excluded time against the 300 s threshold: closes p80, p84b, p86(b), not p86(a)
(224 s straddle, +27 kJ).

## 7. Agent's recommendation (all values provisional, never in vectors)
Adopt fetch fix, iv, v, vi, i, iis (2 kJ/h cap; per window <= min(1 kJ, 2.5 s x P_event); event-driven
sources only), and the loose eligibility bound (or the excluded-time option). Do not adopt iii.
Result 100 % SPV, all eligible, effort-not-verified 4.03/h -> 2.29/h. Without iis exactly 80 % (43/54,
+/-6 %); every remaining failure is a crank coast hold.

## Open risks
Simulator is not the platform (re-measure hold rule and cap on air, bench 4d); two-slot FE-C closes take
> 150 s to finalise; single-copy checkpoints (4 lost in a row -> 80 s gap, seed 48); the loose bound makes
honest mid-race outages > 128 s cost eligibility; 54 rides is about +/-6 %.
