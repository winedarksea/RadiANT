# Documentation index

Checked by: `.github/workflows/linkcheck.yml` for the external URLs, and the
README line-cap step in `.github/workflows/ci.yml:286` for rule 4 below.

`README.md` is the product: how to get a dongle working, and what to do when it
does not. This directory is everything else — the reasoning, the measurements,
the protocol references and the decisions. The split is deliberate and rule 1
below is what keeps it.

---

## The documents

| Document | What it is for |
|---|---|
| [`gotchas.md`](gotchas.md) | The non-obvious constraints the code is shaped around. Each entry cost real time to find, and several look like a generic "USB doesn't work" failure from the outside. Read this before debugging anything |
| [`testing.md`](testing.md) | Every tool, the CI host-tests job, the four verification tiers and their gates, and — the part that is not opinion — how to read a bench result without measuring the instrument |
| [`backends.md`](backends.md) | The `core` (shipping) / `sdk_ant` (A/B reference) / `stub` radio seam, the two `radiant` radio backends, the USB and UART transports, the per-board build targets, and the optional ANT features each backend can do |
| [`sdk-ant-contract.md`](sdk-ant-contract.md) | The ~50 functions the bridge calls. This is the specification `radiant` must satisfy — not a description of sdk-ant, a statement of what has to exist to replace it |
| [`ant-serial-protocol.md`](ant-serial-protocol.md) | The host↔dongle serial protocol: framing, the SYNC-in-checksum rule with a worked XOR, the generated message tables, and the capabilities reply `080800b23200fd8d0f` decoded bit by bit |
| [`ant-radio-link.md`](ant-radio-link.md) | The clean-room on-air reference, and **the only permitted link-layer source for `radiant`** — a core agent reads this instead of anything of Garmin's. Every fact carries an inline provenance tag — `[rev5.1 §x]`, `[rtl_433]`, `[measured]`, `[inferred]` — so what is known can be told apart from what is assumed |
| [`spike-a-results.md`](evidence/spike-a-results.md) | What Spike A measured on the bench: a bare nRF RADIO, configured from `ant-radio-link.md` alone, receiving real ANT+ broadcasts with no software in the bit path. The primary record — every `[measured]` tag in `ant-radio-link.md` cites it, and the raw logs it was read from are in [`../archive/captures/radio/`](../archive/captures/radio/). Measured on nRF54L15; the nRF52840 confirmation has not happened |
| [`spike-b-results.md`](evidence/spike-b-results.md) | Spike B, promiscuous and acknowledged-exchange captures: what the fourth byte of an ANT frame actually is (a **control byte and not a length**), the four measured data/acknowledgement pairs, the one-bit burst sequence, the 1.55 ms turnaround, and every microsecond figure `radiant_transfer.h` is built on |
| [`device-profiles.md`](device-profiles.md) | **Every device profile in one place.** ANT+ profiles as an interoperability target (page layouts, accumulators, common pages, transmission rates), the RadiANT profile device types, and the published `0x60` schema recipes. Absorbed the former `ant-plus-profiles.md` and `new_device_profiles.md` |
| [`profile-registry.md`](profile-registry.md) | The public registry of device types and pages claimed — ours or a third party's by PR — with the allocation process and the collision risk stated honestly |
| [`radiant-telemetry.md`](radiant-telemetry.md) | The generic telemetry envelope: field kinds, the descriptor page, the MQTT mapping, and the accumulate-by-default rule |
| [`radiant-bridge.md`](radiant-bridge.md) | What a receiver does after decoding: the sample bus, the sink registry, the binding table, the Thread/Matter/MQTT/BLE planes, and the 802.15.4 coexistence gate that decides whether a single-chip bridge exists at all |
| [`bench-runbook.md`](bench-runbook.md) | The three sittings that need a person, with the images already built and the traps already found. Read the fitness check first: the bench cannot currently repeat inside the gate, and a bench that cannot repeat produces numbers that look like results |
| [`matter-flash-spike.md`](evidence/matter-flash-spike.md) | Whether Matter and RadiANT fit on one nRF54L15, measured before any more Matter code is written. Flash was the feared wall and is not one — 676 KB spare; RAM goes to ~76 % and is the number to watch. What the spike does **not** answer, including the three-client interlock during commissioning |
| [`matter-bringup.md`](matter-bringup.md) | The `matter.conf` arm of `apps/dongle_thread` on real hardware: the CHIP stack, Nordic's vendored bridge core, and the ANT-to-Matter glue, on `nrf54l15dk` and `nrf52840dk` — the shipping arrangement, as distinct from the flash-spike's bare template |
| [`p4-coexistence-bugs.md`](evidence/p4-coexistence-bugs.md) | The four defects found between RadiANT's MPSL-arbitrated radio path and the stacks it shares the radio with, and what fixed each: a panic with no timeslot held, two gates that got no air at all, and kernel calls from a zero-latency interrupt |
| [`evidence/`](evidence/README.md) | The measurement records behind the decisions and code comments: the spike and bench results, and the ADR 0018 evaluation. Start here to find which document holds a number. |
| [`hrm-reference-design.md`](hrm-reference-design.md) | `apps/hrm_ble`, the heart-rate node, as the design a manufacturer copies: the `hrm_sensor.h` seam and why it is push rather than poll, the port-to-your-board checklist, the nine-item production checklist and the provisioning gap that makes two of them unachievable today, the drift bug that escaped 681 ztests and the three checks that now cover it, and why the BLE intervals are an arbitration policy rather than a power setting |
| [`battery-builds.md`](battery-builds.md) | The battery preset for `apps/power_meter` and `apps/hrm_ble`: what `lowpower.conf` turns off, the sw0 sense overlay and the image-prefixed flags, power meter idle sleep and heart-rate off-body standby, where the remaining ~40 µA goes, the `jlink_peek` + `ant_power_est` recipe, the accepted TI residual, and the P1-P4 bench recipes |
| [`treadmill-reference-design.md`](treadmill-reference-design.md) | `apps/treadmill`, the fitness-equipment node: two ANT+ masters (FE-C `0x11` and SDM `0x7C`) and two BLE services (FTMS and RSC) on one radio, the `treadmill_source.h` seam and the one thing it has that a chest strap does not — it is **told** things, over two protocols, and they have to agree. The five-unit conversion table and the factor-of-two cadence trap, the seven-item production checklist with the two items nothing in this tree can satisfy, the bench procedure, and why a gym's occupancy roll-up needs nothing new on the treadmill at all |
| [`compatibility-matrix.md`](compatibility-matrix.md) | **The release gate for the dual-radio reference designs.** The required devices and apps per product (HRM, treadmill, smart trainer), the checks each row runs with the other radio off and on, the pass criteria (discovery 10 s, re-advertise 2 s, data 10 s, ANT+ loss against `[gates.coexistence]`), the `ftms-conformance` and `reconnect-soak` preconditions, and the "manufacturer-ready" wording gate. Results are filled on the bench |
| [`radiant-security.md`](radiant-security.md) | Threat model, the two payload switches (`X_AUTH`, `X_CONF`), the identity tiers that replace `X_PRIV`, key establishment, and the honest limits — no unlinkability, group-key forgery, the spread-MAC injection window and its forgery bound |
| [`provenance-manufacturer-guide.md`](provenance-manufacturer-guide.md) | Device provenance for a manufacturer: which images have it (on by default in the trainer, power meter and smart trainer; opt-in on the treadmill), the factory provisioning step (`provenance pubkey`, `prov cert`), the measurement-source and vouch policy a product driver supplies, the shells a provenance image refuses, the flash and RAM cost of default-on, and PSA key store sizing beside BLE SMP |
| [`provenance-ble-carriage.md`](provenance-ble-carriage.md) | Bluetooth LE provenance service, host relay, and bench proof, with a separate Weight Scale Service in the scale simulator |
| [`provenance-platform-note.md`](provenance-platform-note.md) | Device provenance for a race platform: what "eligible" and "scored power verified" mean, what the platform must supply (the scoring feed, gun and expected finish times, the finish crossing, one-key flag decisions), the pass 2 SPV rules with the most each can give a cheat, and the accepted residuals with their measured figures |
| [`preservation.md`](preservation.md) | What `archive/` holds, why each item is or is not redistributable, and the 10 MB budget |
| [`third-party.md`](third-party.md) | Everything this project depends on that it does not own, and the licence position of each |
| [`decisions/`](decisions/) | Architecture decision records — see below |

### Decisions

| ADR | Records |
|---|---|
| [`0001`](decisions/0001-backend-selection-and-release-default.md) | When `radiant` becomes the release default, and the Tier 3 evidence required first. **Resolved 2026-08-20**: the acceptance passed, release artifacts are cut from `-DANT_RADIO=core`, and the sdk-ant CI job is gone — the switchover was a decision recorded here, not a drift. sdk-ant remains the A/B comparison reference |
| [`0002`](decisions/0002-clean-room-policy.md) | The clean-room policy: permitted sources, forbidden sources, and why the posture is graded rather than absolute. **This must exist before the first line of `radiant`** — one person disassembling `libant.a` once contaminates the rebuild retroactively, and there is no way to prove afterwards that it did not happen |
| [`0003`](decisions/0003-naming-trademark-and-usb-identity.md) | The RadiANT name and its mandatory qualifier, the trademark posture, why `0FCF:1009` and the descriptor strings stay, and the driver-free host-access experiment |
| [`0004`](decisions/0004-license-apache-2-0.md) | Apache-2.0 over MIT/BSD, for §3's express patent grant with a retaliation clause, plus `NOTICE` |
| [`0005`](decisions/0005-extension-inside-ant-plus.md) | Why the extensions live inside network `A6 C5` rather than on a separate network |
| [`0006`](decisions/0006-security-v1-scope-and-x-priv-withdrawal.md) | Security v1 is `X_AUTH` + `X_CONF`; `X_PRIV` is rejected rather than deferred, with the reasons recorded so it is not re-proposed, and the identity tiers that replace it |
| [`0007`](decisions/0007-long-range-phy.md) | The long-range PHY is Bluetooth LE Coded at S=8, and the length extension it unlocks, permitted only where the PHY already makes us invisible. **Amended 2026-08-15:** the arm-lead cost it accepted was assessed as single-channel slack and is a multi-channel exclusion radius, so the PHY is now behind `CONFIG_RADIANT_PHY_LR_CODED`, `default n` |
| [`0008`](decisions/0008-antplus-additive-pages-and-compat-security.md) | Additive pages are permitted on ANT+ device types, `0x79` is excluded permanently, and the compat security layer is three layers with a **two-tier** attestation — identity Tier I on by default at 1.2% of slots, data Tier II off |
| [`0009`](decisions/0009-hostless-node-identity.md) | The hostless node: one monotonic NVM counter is the epoch and the pairing-scalar index, `K_dev` is provisioned at manufacture (amended by 0020: generated on the device at first boot), and the counter advances **before** the pairing pubkey goes on the air |
| [`0010`](decisions/0010-bridge-two-planes.md) | The bridge is two planes over one Thread network: MQTT carries the values (Matter has no heart-rate cluster), Matter carries the derived semantics and the actuator control — and Matter is implemented even in an MQTT-only build, because its commissioning is how the device joins Thread |
| [`0011`](decisions/0011-never-a-border-router.md) | The bridge rebroadcasts but never routes. Duty cycle was the wrong metric — ~4 % ANT duty clips ~18 % of full-size 802.15.4 frames — and the rule that decides a role is **blast radius**, not radio time. A 2-in-1 border router needs a second radio, which is a BOM decision |
| [`0012`](decisions/0012-adaptive-frequency.md) | Leaving 2457 MHz, slowly and out loud. The mechanism stands; its stated motivation — a fixed Wi-Fi interferer — was refuted on the bench 2026-08-11, and the cause of the residual ~0.5% loss is open again |
| [`0013`](decisions/0013-sweep-is-the-elastic-consumer.md) | Under an arbiter the sweep gives way and tracked slots are inviolate — the product priority is delivered by shaping demand, because MPSL will not let us outrank the other stack |
| [`0014`](decisions/0014-second-vendor-port-what-it-cost.md) | What a second vendor's silicon cost: the HAL seam held, and the three things it did not anticipate — one new capability field, PHY parameters that cannot be inherited, and a measurement discipline learned the hard way |
| [`0015`](decisions/0015-cc26xx-coexistence-design.md) | CC26xx coexistence is two Kconfig symbols and an RF-scheduler policy, not a portable gate — there is no timeslot API on this part to sit behind |
| [`0016`](decisions/0016-merge-reach-is-the-arm-lead.md) | `min_arm_lead_us` is the scheduler's **exclusion radius**, not slack, so the RX-window merge reach is derived from it. Closes the band in which two tracked channels could neither merge nor be armed in sequence — invisible at one channel, ~1 % per channel at eight |
| [`0017`](decisions/0017-fec-treadmill-control.md) | FE-C page 51 "Track Resistance" **is** the treadmill incline command — the spec is written treadmill-first and the trainer reading is the fallback — so no RadiANT-private incline page is invented. Also: a capability bit and its command page move together or a controller reports the machine as broken; the BLE name goes in the scan response and what that costs; and an amendment to ADR 0003 on shipping no trademarked default device name |
| [`0018`](decisions/0018-search-listens-through-the-arm-lead.md) | *Proposed.* Under MPSL a search is deaf for three `min_arm_lead_us` (24.4 ms) every tracked period — after the tracked slot, between two chunks, before the next slot — so a second master in those ~30 % of phases is never discovered (measured 5/17 failing, every failure inside the band, 5/5 found once nothing is tracked). Not the shared-radio tradeoff: measured with the other stack silent and MPSL refusing nothing, it is one placement notice per grant boundary, with the boundaries phase-locked to the tracked slot. Revised 2026-11-07: MPSL's 100 ms grant ceiling means holding the elastic grant through the tracked boundary (candidate a, with a bridging extension decided at the placement deadline) takes the deaf fraction from ~30 % locked to ~21 % drifting, not to zero; closing the rest needs the next request pipelined behind the live grant (candidate d, a follow-on) |
| [`0020`](decisions/0020-k-dev-is-generated-on-first-boot.md) | `K_dev` is generated on the device from its own TRNG on the first boot that finds **no** `K_dev` record — never on a read error — so Tier 0 runs with no factory step and no secret outside the chip. Amends 0009 decision 2. A full erase re-rolls the device number; the trainer fixture opts out |
| [`0025`](decisions/0025-power-diag-struct-and-lp-timebase.md) | A power proxy instead of a meter: the `radiant_power_diag` struct (`RPD1`, read over SWD by `jlink_peek.ps1`, priced by `ant_power_est.py`) and `radiant_nrf_lp_stats` (`RPL1`). `RADIANT_NRF_LOW_POWER` (default n, LF crystal only) releases the HFXO and keeps time on the GRTC or RTC1 with a two-edge wake; on MPSL the timeslot START is the wake. The grant-generation arm guard on every MPSL build, the TI XOSC_HF release (default n), what is not done, and the gate outcomes - **every current an ESTIMATE**: ~811 µA to ~36-41 µA on the nRF54L15, G1 PASS with an owner-accepted TI-only residual, G4 PASS on a steady-state anchor reading, B5 PASS at equal TX power, G2 PASS on master-side timing, TI standby deferred (owner, 2026-11-19) |
| [`0026`](decisions/0026-device-provenance-decision-gate.md) | Device provenance (verified race power), Milestone 1 decision gate: a dual-profile trainer serves on `0x0B`; FE-C-only devices and the treadmill share FE-C slot 3 three ways (page 71 within 14 messages); `0x0B` cap one page in four, never back to back, plus twice-in-four for page `0x10` (worst power-page gap 0.75 s under the stated 1.00 s); the tick latch rides the measurement update with no timer; default-on on nRF54L15 and nRF52840, FE-C floor 4 s, `_SESSIONS` 2, `F`/`R` and policy windows all **provisional**, and the rule that no provisional value is ever a wire field or inside a frozen vector. Spec: `docs/radiant-security.md` section 12 |
| [`0027`](decisions/0027-matter-test-credentials.md) | The hobby Matter release commissions with CHIP's test DAC and the default passcode 20202021, on purpose: there is nowhere to show a per-device code, and the passcode works only during the 15-minute window while the fabric table is empty. Marked by `CONFIG_ANT_DONGLE_TEST_MATTER_CREDENTIALS`, warned at boot, and refused by the release check unless the row opts in. An actuator endpoint, a way to show a code, wider distribution or a controller that refuses test devices reopens it |
| [`0028`](decisions/0028-matter-endpoint-identity-frozen.md) | Matter endpoint identity is frozen at first release. The UniqueID forms (18-character derived, 21-character measured with `t` and the field type, over the FNV-1a 64 `StableKey` of devnum, device type and ttype), the `br/*` key names, record format 2 and marker 1 are pinned by golden vectors in `tests/matter_storage`. A re-rolled device number makes new entities, and a later change needs a migration, never a new vector |

---

## Four rules that keep this from rotting

A docs tree decays into a graveyard by default. These four are what stop it,
and three of the four are machine-enforced precisely because the fourth kind of
discipline is what produced a 1200-line README.

**1. No duplication. `README.md` links; `docs/` owns.** If a fact is in both
places, one of them is already wrong and nobody can tell which. There is
exactly one deliberate exception: **the frame checksum covers the `0xA4` SYNC
byte** is stated in both [`gotchas.md`](gotchas.md) and
[`ant-serial-protocol.md`](ant-serial-protocol.md), because its absence cost a
week and because two independent implementations agreeing with each other and
with nothing else in the world is the failure it produced. That exception is
argued, not assumed — do not add a second one without the same argument.

**2. Every document opens with a `Checked by:` line** naming the test,
generator or script that fails if the document drifts. If nothing checks it,
the line reads literally:

```
Checked by: nothing — treat as narrative.
```

That is not an apology and it is not a placeholder. It is the whole point:
unverifiable prose becomes *visibly* unverifiable, so a reader knows whether
they are looking at something CI would have caught or at somebody's memory of a
bench session. [`gotchas.md`](gotchas.md) carries exactly that line and is
still the most valuable file in the tree — narrative is not a lesser status,
it is a labelled one.

**3. Generated regions are delimited, and CI diffs them.** Anything produced by
`scripts/gen_ant_wire.py` from `protocol/ant_wire.yaml` sits between explicit
markers. The generator's `--check` mode regenerates and diffs; CI fails on
drift. Hand-editing inside the markers is a build failure, not a review
comment.

**4. The README line cap is enforced in CI** (`< 450` lines). Crude, and that
is the merit of it: it sends the next 200-line addition to `docs/` by
construction rather than by discipline.

## One thing that does not move into `docs/`

**The prose header comments in [`synth.conf`](../apps/dongle/synth.conf),
[`stub.conf`](../apps/dongle/stub.conf), [`prj.conf`](../apps/dongle/prj.conf),
[`Kconfig`](../apps/dongle/Kconfig) and the tops of `apps/common/*.c` and
`radiant/src/*.c` stay exactly where they are.** They are read at the moment somebody edits the file, which is the moment
the reasoning is needed; moved into `docs/` they rot within two changes and are
read by nobody. Documents here link *to* them. This is the one place where
duplication-by-omission beats tidiness, and rule 1 does not override it.
