# Device provenance: a note for race platforms

What a virtual-race platform gets from RadiANT's device provenance in
Milestone 1, what it must supply, and what the receipt does not prove. The
normative rules are [`radiant-provenance-spec.md`](radiant-provenance-spec.md) section 12
(12.2 for the verifier and race server, 12.6 for the limits); the reference
implementation is `tools/ant_race_server.py`, `tools/ant_race_scorer.py` and
`tools/ant_race_relay.py`. Device makers read
[`provenance-manufacturer-guide.md`](provenance-manufacturer-guide.md).

Every numeric value here marked **provisional** is a verifier policy value
(`RacePolicy` in `tools/ant_race_server.py`), never a wire field, and the
phase C bench (step 4e) settles it. Figures marked **[PLACEHOLDER]** are
waiting for a measurement.

## 1. Two answers on every receipt

A receipt answers two separate questions about one entrant's ride.

**Eligible** answers "may this ride stand?". It is decided by:

- the certificate chain and revocations;
- settings eligibility (every signed setting in the platform's policy);
- **sustained** energy disagreement over a window of at least the eligibility
  threshold (5 min, provisional; the 20 min and whole-ride windows always
  count), after setting aside one short stretch;
- unscored time;
- the race evidence: a verified signed close for every session covering race
  time (a session without one has unknown calibration, so the ride is not
  eligible, R148); at least two judged race points per session chain (R154);
  no gun or finish straddle longer than 64 s (R166), where a first point that
  may lie on either side of the gun opens the start straddle, and time from
  the gun to the first point certainly after it counts in the budget below
  when no point is certainly before it (R180);
- **one budget** of 300 s (and 60 s where you set it) shared by uncovered
  race time, settings-excluded time and time in intervals longer than the
  maximum gap, with no second counted twice (R176; reason "long gaps:
  excluded time", or "excluded time: not covered and settings" when there
  are no long gaps);
- no one-key flag (12.2.9) and, in competition mode, no change of device key.

**Scored power verified** (SPV) answers "did the power you scored agree with
the authenticated meter, window by window, at the stated tolerance?". It
requires an eligible ride and every judged window verified (12.2.7 lists the
conditions). It is an agreement claim about the scored stream, never a claim
about which device produced each scored sample.

A ride can be eligible and not SPV: that is the normal state for a ride with
a short unresolved stretch, and it means "nothing found that changes standing,
but not every window could be shown to agree". Below the threshold a
discrepancy is "effort not verified", reported with its joules, standing
unchanged.

A receipt is `preliminary` while any window is pending, a signed close
could still arrive, or the entrant's scored feed input is still open: the
platform ends the input (`close_feed`) once its scorer has sent everything for
the ride, and no receipt goes final before that. It is final once it is not
preliminary, covers a time at or after the entrant's race end and is not after
the server's clock; the first final receipt is then served for every time at or
after that race end and never changes (R157), so feed input after the close,
a later finish and a revocation learned later are not applied to it. A receipt
served before the race ended is not final, even with `preliminary` clear. A
signed close arriving later is reported "late". A weigh-in is unverified for
W/kg when its scale was revoked by the weigh-in's time (its request, not the
reading's later arrival) and that is learned before the W/kg receipt is
final.

## 2. What the platform must supply

- **The reference live scoring feed, obtained from the platform** (12.2.7,
  12.4.4). Milestone 1 refuses every other production method by name, and
  competition mode refuses anything obtained through the rider.
- **The scheduled gun time and the expected finish time** for each entrant
  (R161). The server tightens checkpoints to T = 4 s from 40 s before to 40 s
  after the gun and from 40 s before the expected finish until the finish is
  recorded. Without them the lines are judged at the race's own T (16 s by
  default) and the coarser bounds of section 4 apply.
- **The finish crossing, to the scorer** (`Scorer.finish_line()` in the
  reference, R167d, R173c): no accumulated average may span the finish line.
  A platform scorer must stop averaging across the line the same way.
- **A policy file** in competition mode (12.2.9), connection tokens over a
  confidential transport (12.4.1), and the event's set of races for the
  one-key check.
- **A decision on one-key flags** (R178, below): the server does not pick a
  winner.

## 3. The SPV rule set (pass 2, R158 to R174) and what each can give a cheat

Before pass 2 only 4 of 18 honest corpus rides were SPV: the reference
scorer's hold-then-0 W made FE-C rides under loss "under-scored", crank holds
into coasts read as over-credit, and the accumulated method had defects. Pass
2 changed the rules below. Each relaxed rule states the most a cheater can
gain under it.

**The target (R158).** On a 54-ride honest corpus (three seeds for each of 18
source x loss x kind combinations, 5 to 8 % scattered and clustered loss,
judged after at least 400 s of tail or on final receipts), every ride is
eligible at the 300 s and 60 s thresholds and at least 80 % are SPV. The
corpus test fails below that. Pass 2's analysis measured 54/54 SPV and 54/54
eligible, with "effort not verified" falling from 4.03 to 2.29 per hour;
without the crank hold allowance 43/54 (80 %). Post-bench figure with the
settled values: **[PLACEHOLDER: 4e corpus re-run]**.

| Rule | What changed | Most a cheat gains |
|---|---|---|
| R159 | FE-C fetch: RESENDs name only frames already passed, are paced to the device's drain, and the race server allows 330 s per fetch (provisional) | nothing: server fetch behaviour, nothing scored |
| R160, R171 | Scorer method follows the authenticated class: FE-C and the `0x0B` trainer accumulated (20 s horizon, provisional), crank meters instantaneous; stale-average rebase fixed; FE-C accumulated `g_sched` 1.25 s (page 25 every 1.25 s under 1 Hz commands). A feed using another method is never SPV | the event term is `g_sched x P_event` once per window, as for every source; not cumulative per hour, since long windows are still held to the 2 % fraction. The method cannot be chosen by the rider |
| R161, R169, R172 | Line densification to T = 4 s around the gun and finish (T = 8 s when two-slot FE-C refuses 4 s; never re-requested in the same window; waits while another session is opening or the relay is silent) | nothing: it only tightens. Every fallback leaves the race's own T in place, i.e. the pre-pass-2 bound |
| R162, R167c, R174 | Edge allowance: a window's `P_event` also takes the interval on each side; nothing beyond the finish line raises it; the finish straddle takes its own interval and its race-side neighbour | ride ceiling unchanged at about 19.4 kJ/h (about 2 %); R174's own share at most +76 J once per ride |
| R163 | A window that is only under-scored counts toward SPV, provided no window of any length or nesting over-credits beyond its allowance | nothing: under-scoring gives the rider less, and the over-credit guard stops pairing it with a neighbour's excess |
| R164, R167a, R170, R173b | Crank hold allowance, power meter class only: a held-value over-credit window within min(1 kJ, 2.5 s x `P_event`) counts toward SPV, up to 2 kJ per race hour of distinct over-allowance joules across all window lengths | at most 1 kJ per window and 2 kJ per race hour (0.22 % of a 250 W hour); honest crank rides in the corpus needed 43 to 1,366 J/h. Its verdict stays "held-value over-credit", and eligibility is unchanged except once per ride at the first race point (R167a) |
| R165 | Rejected: setting aside a short stretch for SPV | (it let 79 server spike cases through) |
| R166, R176 | Eligibility bounds: straddle over 64 s not eligible; long gaps count as excluded time; one 300 s budget | nothing: it only tightens |
| R167b, R168, R173a | Finish straddle SPV bound min(32 s, 2 x the T in effect + 4 s): 12 s at T = 4 s; the gun keeps 32 s (starts are honestly spiky) | finish: a held close moves at most 9.9 kJ at T = 4 s (at most 15.9 kJ for two-slot FE-C at T = 8 s), below the pre-pass-2 11.8 to 17.9 kJ. Gun: section 4 |

## 4. Accepted residuals (Milestone 1)

Each is reported on the receipt or bounded by a stated figure. None turns a
cheat into a verified ride beyond the figure given.

- **Energy across a line** (R133, R140, R148 correction). The race side of a
  gun, finish or intermediate straddle may carry up to that interval's
  verified total, bounded by `boundary_resolution_s` (32 s, provisional) x the
  rider's power there, and reported per line and per segment as `far_max_j`.
  Measured: 19 kJ across the gun after a genuine 900 W pre-gun effort and one
  dropped checkpoint; 6 kJ into a 60 s segment; **12.0 kJ across the finish**
  with the relay holding the server's close 20 s at 900 W after the line
  (reported `far_max_j` 18.9 kJ, so the receipt bounds it). A 30 s hold gives
  a 33 s straddle and "resolution not met". Densification (R161) and the
  finish bound (R168, R173a) bring the finish figure to at most 9.9 kJ where
  the schedule ran (above). A server-requested short T ahead of every line,
  making intermediate lines resolvable too, is a follow-up after Milestone 1.
- **The gun** (R167b, R179). The gun keeps the 32 s bound by owner decision:
  800 W start spikes are honest. Before the boundary ceiling (race side capped
  at 2,500 W x race-side seconds, provisional), a bad phase moved +17.3 to
  +23.9 kJ, inside the gun straddle's `far_max_j`. After the ceiling, the
  most that keeps SPV is **+18.7 kJ** (7.8 s race side); +15.9 to 17.3 kJ at
  11.8 s, +12.3 kJ at 15.8 s, and +9.7 kJ at 3.8 s, where 6.5 kW scored is now
  a straddle mismatch. With a delaying relay (R182): +19.3 kJ with SPV kept at
  2.2 s up-link delay (+14.2 kJ at 3.8 s race side), and +20.9 kJ at 6 s
  delay with the ride eligible but not SPV. Once per ride, inside R140's
  bound.
- **The finish without densification** (R179). A relay that withholds set T
  keeps the 32 s finish bound: +17.6 kJ (31.4 s straddle, 11.8 s race side),
  once per ride, inside R140's bound. Where densification ran the finish
  stays at most 9.9 kJ (T = 4 s) or 15.9 kJ (two-slot FE-C, T = 8 s).
- **Certificate injection** (R177, R181, R182). A nearby radio that injects
  another device's genuine but refused certificate while the server fetches
  the rider's certificate cannot refuse the rider for good: a refusal is
  final only once one of the server's stored opening statements verifies
  under that certificate's key (which needs the other device's key). Until
  then the entrant is re-probed every 60 s, so replaying the certificate in
  the pen can hold the rider out of a session, a 60 s re-probe each time,
  bounded at 8 chain checks per fetch window (`cert_checks_per_fetch`);
  mid-race it only stops new sessions. An honest device whose certificate is
  revoked is never final in the pen either: it is re-probed every 60 s, never
  opens, and its receipt reads "no accepted certificate" (not eligible). A
  certificate that merely fails its chain is a failed fetch: fetched again,
  and after 90 s the entrant is "no provenance" and probed again. The
  receipt's provenance block shows `certificate_refused`,
  `certificate_refused_unproven` and `vouch_refused` separately.
- **One crank hold at the first race point** (R167a) may decide eligibility,
  at most once per ride, within min(1 kJ, 2.5 s x `P_event`).
- **Honest cost, open** (R183). An honest 900 W sprint from the gun on a relay
  with 4 s or more of up-link delay is a start straddle mismatch, so the ride
  is not eligible. It comes from the wide-placement rule (R101: a wide straddle
  takes the largest race-side energy over the feasible offsets). Relaxing it
  at the start line loosens a security rule, so it waits for an owner
  decision after the bench. Late joiners on 3 to 6 s relays riding flat, and a
  sprint at 3 s delay, are eligible.
- **A short burst in the last 4 s before the finish** keeps SPV with +0.4 to
  +0.9 kJ over a race judged at T = 16 s, once per ride (trainer 738 to 844 J
  against 346 to 539 J; crank 1.2 to 1.5 kJ against 0.76 to 1.1 kJ): a
  densified 4 s interval sees a burst's full power where a 16 s interval
  averaged it. A 20 s sprint through the line gains nothing.
- **Decisive windows** (R147). A race can mark decisive windows with a
  required T. The timing test is fail-closed: an honest decisive window
  shorter than about 300 s is "resolution not met (timing)" at the default
  T = 16 s, and a 100 s window still is at a required T = 4 s (8 s straddles,
  `far_max_j` about 4 kJ against a 10 % detection budget). A 300 s decisive
  window at T = 4 s verifies. A race that wants a short decisive window
  requires T = 2 s or uses a longer one. Phase C tunes the detection fraction
  (10 %, provisional) and the minimum decisive window.
- **Carriage denial** (R146). A nearby radio holding the other session slot
  within the rate limits, or a RESEND stream for a held close, can delay
  certificates, statements, closes and opening statements. Because a session
  without a verified close is never eligible, this denies verification and
  never yields it; no stronger than jamming.
- **The rider's relay** can hold a signed session to SLOTS_FULL for up to
  300 s (denial), and an RF-only dropout in the pen is carried as a live
  session up to its life bound (about 35 min).
- **One-key flags** (R178). A one-key flag means one device key served two
  entrants in overlapping race time in the event. An attacker within radio
  range of the victim's trainer, with a genuine session of their own on it,
  can raise it against an honest rider; in a remote race that needs a shared
  room. Both entrants' receipts carry the flag and name each other, and both
  rides lose SPV and eligibility; **the platform resolves it** (registration
  records, which entrant owns the device, a re-ride), not the server.
- **A different certified device.** A relay can carry the provenance of a
  certified device other than the one the rider is on. Provenance proves
  what a genuine device measured and that your scored stream agreed with it,
  not who produced it.
- **The treadmill** (R149) serves provenance on FE-C only: a receiver that
  pairs only with a foot pod does not see the provenance treadmill.

## 5. What a receipt does not prove

Who is riding; physical cheats; measurement accuracy; an in-range but
dishonest calibration; instantaneous power or shape inside one interval;
anything when the device key can be extracted (every image in this repository
is development grade). 12.6 is the full list.

## 6. Values the bench settles

Phase C step 4e settles, then re-runs the 54-ride corpus: the decisive window
minimum and detection fraction (R147), `boundary_resolution_s`, close-due
tuning, the set-aside span, RESEND pacing and the 330 s fetch timeout (R159),
the 20 s accumulated horizon (R160), the densification T and span (R161), the
crank hold limits (R164), the 64 s straddle bound (R166) and the finish
margin (R168). **[PLACEHOLDER: settled values, phase C 4e.]**
