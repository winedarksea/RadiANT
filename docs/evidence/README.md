# Evidence

Checked by: `scripts/check_links.py` for every link in this index; each linked
document's own `Checked by:` line says what checks its numbers.

These documents hold the measurements behind claims in the decisions, the code
comments and the reference docs. They are records: a measurement is not
rewritten when a later one supersedes it, and the later document says so.

| File | What it measured |
|---|---|
| [`spike-a-results.md`](spike-a-results.md) | Spike A (2026-08-09): a bare nRF RADIO receiving real ANT+ broadcasts, with raw frame bytes and CRC status. Partly superseded by Spike B on byte 3. |
| [`spike-b-results.md`](spike-b-results.md) | Spike B: broadcast and acknowledged exchanges from promiscuous captures; byte 3 is a control byte, not a length. Checked by `archive/spikes/promisc/spike_b_analyse.py`. |
| [`spike-lp-clock-results.md`](spike-lp-clock-results.md) | Pass B1 (2026-11-18): whether the HFXO can be dropped between radio operations while an LF-anchored TIMER keeps the 1 MHz timebase, on the nRF54L15 DK and the Pro Micro. Gate G0 passed. |
| [`p4-coexistence-bugs.md`](p4-coexistence-bugs.md) | Four defects between the MPSL-arbitrated radio path and the stacks that share the radio (bugs 24 to 27), and the fix for each. |
| [`matter-flash-spike.md`](matter-flash-spike.md) | Flash and RAM budget of Matter with RadiANT on one nRF54L15: flash does not rule it out, RAM is the constraint. |
| [`provenance-bench-results-20261201.md`](provenance-bench-results-20261201.md) | Provenance milestone 1, bench sitting 1 (2026-12-01): short race, MITM, smart trainer serving, and a no-verifier A/B. |
| [`scale-bench-results-20261201.md`](scale-bench-results-20261201.md) | Provenance milestone 2 weight scale on air (2026-12-01): weigh-in phases 11 and 13. |
| [`zwift-fec-validation.md`](zwift-fec-validation.md) | FE-C against the 2026-10-19 bench gates (failed) and the 2026-11-17 Zwift acceptance ride (passed). |
| [`notes/ble-running-dynamics-notes.md`](notes/ble-running-dynamics-notes.md) | Where the facts for a Garmin-compatible BLE Running Dynamics strap come from. Not implemented. |
| [`adr/`](adr/) | One record per decision that has investigation or bench material behind it: `adr/00NN.md` is the evidence for that ADR in [`../decisions.md`](../decisions.md), moved verbatim from the old per-ADR files. |
| [`treadmill/section7-history.md`](treadmill/section7-history.md) | The treadmill bench record, 2026-08-15 to 2026-08-17: the old section 7 of the treadmill reference, including the retired 7.4a, 7.4b and 7.7-7.9 (acknowledged-transfer defects and the receive-replay flood). |
| [`bench/2026-08-15-sittings.md`](bench/2026-08-15-sittings.md) | The bench sittings planned on 2026-08-15 and the fitness readings behind the runbook's "Before anything" check. |
| [`bench/2026-11-18-power-gates.md`](bench/2026-11-18-power-gates.md) | Power-proxy gates GA, A4, GC1, C2 and G1 (2026-11-18): ESTIMATES from the power-diag struct and datasheet rows. |
| [`security/spec-history.md`](security/spec-history.md) | How sections 1 to 10 of the security specification changed: earlier drafts, review findings and the fixes they led to, the section 7.4 amendment stack and the first `0xE0`-`0xE4` message-ID allocation. Narrative, moved verbatim. |
| [`security/size-history.md`](security/size-history.md) | The security cost table and ceiling commentary of section 5.6 as measured per review (2026-11-06 to 2026-11-23), and the descriptor authentication frame's size and timing. |
| [`security/compat-history.md`](security/compat-history.md) | Dated status notes and fix records from the compat security section (section 11). |
| [`security/provenance-history.md`](security/provenance-history.md) | The 2026-11-28 spike-ride figures and round notes behind the provenance carriage rules (section 12.3.11, 12.3.12). |
| [`telemetry/history.md`](telemetry/history.md) | How the 0x60 telemetry envelope's draft wording changed and why: amendments, closed TODO items, the 0x27 allocation and the pre-ADR-0022 handoff figures. Narrative, not measurements. |
| [`adr18-eval/`](adr18-eval/) | ADR 0018 evaluation: the phase 0 MPSL facts, the candidate reports d2 and a, the phase 3 and 4 reports, and their raw logs. Start at `summary.md`. |
