# Provenance specification (section 12): ride figures and round notes

Checked by: nothing — treat as narrative. This is a record of the ride figures
and review-round notes that
[`../../radiant-provenance-spec.md`](../../radiant-provenance-spec.md) used to
carry inline, moved here verbatim when the specification was rewritten to state
current rules only. The 2026-11-28 figures come from the stock-receiver spike
ride (an nRF54L15 DK running the spike's `ride` image, Zwift on a Garmin USB-m
stick, a Garmin Edge 1040 on `0x0B`), before the FE-C fairness rules (F3) and
the `0x0B` twice-in-four rule (C2) existed; [`../adr/0026.md`](../adr/0026.md)
says where its raw results are kept. The bench sitting that followed is
[`../provenance-bench-results-20261201.md`](../provenance-bench-results-20261201.md).

## 12.3.11 FE-C carriage: the ride figures

Under a controller
  commanding about once every 1.3 s (Zwift, measured 2026-11-28) page 71 is
  pending almost always, and provenance gets about every second available
  slot 3; without F3, page 71 alone took every slot 3 in the ride.

**What a test of F1 to F5 asserts** (2a):

## 12.3.12 Bicycle Power carriage: the spike ride

0.960 pages
   per second, fewer with page 82. The 2026-11-28 ride saw 24.4 % under C1
   alone.

6. **The ride's 1.00 s.** The 2026-11-28 spike applied C1 only. A provenance
   page next to the 80/81 pair then made three slots without page `0x10`, a
   1.00 s gap, and a window with one page `0x10` in four, which P1 does not
   allow. C2 removes that case.

**What a test of these rules asserts** (2b, over at least 10,000 slots with…

## Review and decision tags removed from the reference

Each row is a rule the reference still states, with the review item or
decision that introduced it. The tag was dropped from the reference text.

| Section | Rule | Source |
|---|---|---|
| §12.1.8 | A close latches at acceptance, with no wait | owner ruling, ninth review round |
| §12.4.6 | Calibration age has a limit per clock | owner 2026-12-01 |
