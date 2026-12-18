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
| [`device-profiles/rd-hrm-pro-onair-2026-12-11.md`](device-profiles/rd-hrm-pro-onair-2026-12-11.md) | A Garmin HRM-Pro's running dynamics on air, receive-only (2026-12-11): RD at 8070 hopping among the four frequencies with page 4 byte [1] tracking it, page 4 rare or absent, HR pages 0x71/0x72 colliding with the compat allocation. |
| [`device-profiles/rd-bench-2026-12-11.md`](device-profiles/rd-bench-2026-12-11.md) | Running dynamics send and receive on air (2026-12-11). hrm_ble strap and rd_display: pass after page 70 went acknowledged. A Garmin watch shows our RD once the RD channel carries the heart-rate transmission type. The bridge's passive link follows byte [1] and publishes 8 fields (emulated strap). Open: MPSL starves the first master's back channel; HRM-Pro items 3-5. Matter RAM +336 B. |
| [`notes/ble-running-dynamics-notes.md`](notes/ble-running-dynamics-notes.md) | Where the facts for a Garmin-compatible BLE Running Dynamics strap come from. Not implemented. |
| [`adr/`](adr/) | One record per decision that has investigation or bench material behind it: `adr/00NN.md` is the evidence for that ADR in [`../decisions.md`](../decisions.md), moved verbatim from the old per-ADR files. |
| [`treadmill/section7-history.md`](treadmill/section7-history.md) | The treadmill bench record, 2026-08-15 to 2026-08-17: the old section 7 of the treadmill reference, including the retired 7.4a, 7.4b and 7.7-7.9 (acknowledged-transfer defects and the receive-replay flood). |
| [`bench/2026-08-15-sittings.md`](bench/2026-08-15-sittings.md) | The bench sittings planned on 2026-08-15 and the fitness readings behind the runbook's "Before anything" check. |
| [`bench/2026-11-18-power-gates.md`](bench/2026-11-18-power-gates.md) | Power-proxy gates GA, A4, GC1, C2 and G1 (2026-11-18): ESTIMATES from the power-diag struct and datasheet rows. |
| [`bench/2026-12-14-act-0b-transport.md`](bench/2026-12-14-act-0b-transport.md) | Command latency from a control to an actuator over every RadiANT and BLE candidate (2026-12-14 and 12-15), then the receiver-initiated lever link, its standby beacon and several pairs side by side. |
| [`bench/2026-12-15-act-link.md`](bench/2026-12-15-act-link.md) | BLE against the receiver-initiated RadiANT link for a shift lever (2026-12-15): latency, missed presses and measured radio time on both ends, quiet and busy; and the MPSL fault that silenced a 120 Hz master. |
| [`bench/2026-12-16-ble-modulation.md`](bench/2026-12-16-ble-modulation.md) | ANT frames sent with BLE's 1 Mbit/s modulation (2026-12-16): about 3 dB better on a Garmin stick and two nRF receivers, acknowledged data, bursts and timing unchanged; and a PB-03F (PHY6222) sending heart-rate pages that a Garmin stick tracks. |
| [`bench/2026-12-16-act-forward.md`](bench/2026-12-16-act-forward.md) | Forwarding a front shift from one gear changer to another over BLE or RadiANT (2026-12-16): latency, losses and radio time, the connection event length that decides the tail, and slower scanning for a closed lever link. |
| [`bench/2026-12-16-conn-event-len.md`](bench/2026-12-16-conn-event-len.md) | Whether the sensor apps need shorter Bluetooth connection events (2026-12-16): no gain on the treadmill app, and why each other app was left alone. |
| [`bench/2026-12-16-nrf52-small-parts.md`](bench/2026-12-16-nrf52-small-parts.md) | The nRF backend on the nRF52 DK (2026-12-16): nRF52832 loss, acknowledged data and transmit power, the nRF52810 and nRF52805 in emulation, two Bluetooth apps, and the clock conflict that stopped an NFC tag. |
| [`bench/2026-12-16-two-pairs.md`](bench/2026-12-16-two-pairs.md) | Two RadiANT drivetrains side by side (2026-12-16): presses lost and delayed with equal beacon rates, with different rates and on separate frequencies. |
| [`bench/2026-12-17-phy62xx-light.md`](bench/2026-12-17-phy62xx-light.md) | RadiANT's own stack on a PB-03F (PHY6222) as a bike light (2026-12-17): its own channel, acknowledged commands, main and secondary light, a Garmin Edge and a Varia, and the secondary's slot move under a crossing main. |
| [`bench/2026-12-18-mixed-light-network.md`](bench/2026-12-18-mixed-light-network.md) | A PB-03F light and a Zephyr light on the nRF52 DK in one network (2026-12-18): both role pairs, 45 minutes held, and the Zephyr light's slot move on air. |
| [`bridge/coexistence.md`](bridge/coexistence.md) | The bridge's 802.15.4 coexistence measurements: P3.5's reverse-direction frame loss (old section 7.3c) and the 2026-08-13 Thread gate arms, failing then passing after five defects (old sections 7.4.1 to 7.4.3). |
| [`bridge/history.md`](bridge/history.md) | How the bridge reference's text changed and why: passages it no longer carries, moved verbatim. Narrative, not measurements. |
| [`security/spec-history.md`](security/spec-history.md) | How sections 1 to 10 of the security specification changed: earlier drafts, review findings and the fixes they led to, the section 7.4 amendment stack and the first `0xE0`-`0xE4` message-ID allocation. Narrative, moved verbatim. |
| [`security/size-history.md`](security/size-history.md) | The security cost table and ceiling commentary of section 5.6 as measured per review (2026-11-06 to 2026-11-23), and the descriptor authentication frame's size and timing. |
| [`security/compat-history.md`](security/compat-history.md) | Dated status notes and fix records from the compat security section (section 11). |
| [`security/provenance-history.md`](security/provenance-history.md) | The 2026-11-28 spike-ride figures and round notes behind the provenance carriage rules (section 12.3.11, 12.3.12). |
| [`telemetry/history.md`](telemetry/history.md) | How the 0x60 telemetry envelope's draft wording changed and why: amendments, closed TODO items, the 0x27 allocation and the pre-ADR-0022 handoff figures. Narrative, not measurements. |
| [`backends/history.md`](backends/history.md) | Superseded wording of the backends reference: the pre-switchover radio, the coexistence defect history, the bugs behind `max_addr_groups` and `min_filter_hamming_bits`, the nRF5340 on-air check and the dated feature notes. Narrative, with the measurements quoted. |
| [`backends/cc26x2-timing-2026-11-12.md`](backends/cc26x2-timing-2026-11-12.md) | CC26x2 arm leads read through 0xF7 on the LaunchXL, the burst-retry deadline, and the A/B of its fix against a Garmin slave (2026-11-12). |
| [`testing/history.md`](testing/history.md) | Bench results and superseded wording from the testing page: the first Linux twister run, the sdk-ant CI token, the CC26xx Phase C loss re-sweep (2026-08-14), the LaunchXL backchannel investigation and the USB read-timeout floor. |
| [`matter/build-history.md`](matter/build-history.md) | The Matter arm's build history: the flash/RAM progression on the nRF54L15, the endpoint-2 before/after, the nRF52840 `#if` gaps and stack defaults as first found, and superseded bridge-behaviour notes. |
| [`matter/hardware-bringup.md`](matter/hardware-bringup.md) | Matter hardware bring-up: package G on the nRF54L15 DK, the Feather Matter-over-Thread commissioning run with a live strap, the 2026-12-05 coexistence short run, and the nRF54L15 DK first-time onboarding (2026-11-30 and 12-01). Formerly `docs/g-hardware-bringup.md`. |
| [`device-profiles/not-pursued.md`](device-profiles/not-pursued.md) | The candidate-profile table and the full reasoning for the e-bike and paddling profiles that were not pursued, from the device profiles reference; also the superseded §3.4 page 84 and conformance-vector wording, the §3.18 source-rule date, acked-transfer defect and gate 4 date, and the §5.1 authenticated-descriptor date. |
| [`gotchas/history.md`](gotchas/history.md) | Superseded wording from the gotchas page (the README move note, endpoint order before 2026-08-22, the nRF5340 notes). |
| [`hrm/history.md`](hrm/history.md) | Superseded wording from the heart-rate node reference: the strap origin, the identity gap before ADR 0020, the dated dual-radio run. |
| [`adr18-eval/`](adr18-eval/) | ADR 0018 evaluation: the phase 0 MPSL facts, the candidate reports d2 and a, the phase 3 and 4 reports, and their raw logs. Start at `summary.md`. |
