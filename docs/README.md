# Documentation index

Checked by: `scripts/check_links.py` for every relative link and anchor below,
`.github/workflows/linkcheck.yml` for the external URLs, and the README
line-cap job in `.github/workflows/ci.yml:391-402` for rule 4 below.

`README.md` is the product: how to get a dongle working, and what to do when it
does not. This directory is everything else — the reasoning, the measurements,
the protocol references and the decisions. The split is deliberate and rule 1
below is what keeps it.

## Reading order

1. **[`architecture.md`](architecture.md)**: how the pieces fit together. It
   traces a host command down to the radio and a sensor sample out to MQTT or
   Matter, and names the integration surface, the backends, identity and
   storage, and the shipping images.
2. **The references** below. Each one owns its topic.
3. **[`decisions.md`](decisions.md)**: the architecture decision records, one
   section per ADR under a stable `#adr-00NN` anchor, each with its constraints
   on code. Its index table gives every decision in one line.
4. **[`evidence/`](evidence/README.md)**: the measurements and history behind
   the decisions and references. Start at its index to find which record holds
   a number.

---

## References

### Start here

| Document | What it is for |
|---|---|
| [`radiant/README.md`](../radiant/README.md), [`radiant/docs/integration.md`](../radiant/docs/integration.md) | Using RadiANT in your own Zephyr firmware: the west entry, the Kconfig, the `radiant_ant_*` API and a worked receiver |
| [`architecture.md`](architecture.md) | How a host command and a sensor sample move through the code, the public headers and the serial protocol, the two backend axes, identity and storage, the released images, and the design principles with their ADRs |
| [`gotchas.md`](gotchas.md) | The non-obvious constraints the code is shaped around. Several look like a generic "USB doesn't work" failure from the outside. Read this before debugging anything |
| [`testing.md`](testing.md) | The FE-C control regression bench, every tool, the CI host-tests job, the four verification tiers, and how to read a bench result without measuring the instrument |
| [`bench-runbook.md`](bench-runbook.md) | Repeatable bench checks by equipment and by test: what each needs, its steps, pass criteria and traps. Read the fitness check first; it says when to judge on same-window controls instead |

### The radio, the seam and the host protocol

| Document | What it is for |
|---|---|
| [`radiant-link-review.md`](radiant-link-review.md) | Engineering review of RadiANT-to-RadiANT improvements while preserving ANT+ interoperability. Leads with the goal that a small maker can sell a low-risk product with no licence or certification fees (pre-certified modules, very cheap BLE chips, self-testing). Also covers controller collisions, the frequency of fast beacons, phone setup by NFC, what was dropped and why, and the next bench experiments |
| [`backends.md`](backends.md) | The `core` (shipping) / `sdk_ant` (A/B reference) / `stub` radio seam, the nRF backend and its direct and MPSL gates, the HAL contract, the CC26x2 backend, the USB and UART transports, the per-board build targets, and the optional ANT features each backend can do |
| [`sdk-ant-contract.md`](sdk-ant-contract.md) | The ~50 functions the bridge calls. This is the specification `radiant` must satisfy — not a description of sdk-ant, a statement of what has to exist to replace it |
| [`ant-serial-protocol.md`](ant-serial-protocol.md) | The host↔dongle serial protocol: framing, the SYNC-in-checksum rule with a worked XOR, the generated message tables, the RadiANT extension messages `0xF1`-`0xF8`, and the capabilities reply `080800b23200fd8d0f` decoded bit by bit |
| [`ant-radio-link.md`](ant-radio-link.md) | The clean-room on-air reference, and **the only permitted link-layer source for `radiant`**. Every fact carries an inline provenance tag — `[rev5.1 §x]`, `[rtl_433]`, `[measured]`, `[inferred]` — so what is known can be told apart from what is assumed |
| [`ti-dongle-usb-identity.md`](ti-dongle-usb-identity.md) | Making the CC2652P stick visible to Zwift: why the CP2102N stick is a different shape of device from the nRF one, what `ANT_DLL` will accept, and the USBXpress shim (`scripts/zwift_ant_shim.ps1`) that lets it open the stick's COM port |

### Profiles and the telemetry envelope

| Document | What it is for |
|---|---|
| [`device-profiles.md`](device-profiles.md) | **Every device profile in one place.** ANT+ profiles as an interoperability target (page layouts, accumulators, common pages, transmission rates), the RadiANT device types, the published `0x60` schema recipes, and where the code lives |
| [`profile-registry.md`](profile-registry.md) | The public registry of device types and pages claimed — ours or a third party's by PR — with the allocation process and the collision risk stated honestly |
| [`radiant-telemetry.md`](radiant-telemetry.md) | Device type `0x60`: field kinds and the accumulate-by-default rule, the descriptor page, the field-type vocabulary, sparse mode, the reliable-command page, the sync handoff, and the MQTT parallel |
| [`radiant-dual-radio.md`](radiant-dual-radio.md) | Design guideline for RadiANT-defined profiles that also have a BLE GATT service: three layers, the conventions table, UUIDs, security, latency classes. Not for the established ANT+/BLE pairs. Draft |
| [`radiant-actuator.md`](radiant-actuator.md) | Dropper Seatpost V2 (`0x73`) and Suspension V2 (`0x74`) on both radios: requirements, procedures, lifecycle, authority, failure behaviour, security. Draft, not built |
| [`radiant-strength.md`](radiant-strength.md) | Strength training (`0x66`, provisional): rep counters, velocity sensors and motorised resistance machines, as component kind 6. Reps and sets aligned with the FIT `set` record; machine control sketched as a second stage. Draft with the owner's rulings and the interoperability review folded in, not built |
| [`radiant-shifting.md`](radiant-shifting.md) | Controlled shifting (`0x67`, provisional): any lever with any derailleur, hub gear or gearbox, as component kind 7. Levers send inputs, the gear changer owns the gears and a remappable input map; the pairing session; the stock Shifting `0x22` optional beside it for displays. Draft with owner rulings, not built |

### The bridge and Matter

| Document | What it is for |
|---|---|
| [`radiant-bridge.md`](radiant-bridge.md) | What a receiver does after decoding: the sample bus, sinks, binding and identity, the rule evaluator, the 802.15.4 coexistence gate, the Matter plane (with §8.6, what the bridge stores and what boot does with an unreadable store) and the MQTT plane |
| [`matter-bringup.md`](matter-bringup.md) | The `matter.conf` arm of `apps/dongle_thread` — the CHIP stack, Nordic's vendored bridge core and the ANT-to-Matter glue — on `nrf54l15dk` and `nrf52840dk`: flash and RAM, the vendored-file liability list, Kconfig read-back traps, what runs on which thread, credentials and endpoint identity, and what has run on hardware |

### Reference designs and bench instruments

| Document | What it is for |
|---|---|
| [`hrm-reference-design.md`](hrm-reference-design.md) | `apps/hrm_ble`, the heart-rate node, as the design a manufacturer copies: the `hrm_sensor.h` push seam, porting to a board, the fourteen-item production checklist (identity met by the firmware since ADR 0020), the three drift checks, bench verification, and why the BLE intervals are an arbitration policy rather than a power setting |
| [`treadmill-reference-design.md`](treadmill-reference-design.md) | `apps/treadmill`, the fitness-equipment node: FE-C and SDM masters plus FTMS and RSC over BLE on one radio, the `treadmill_source.h` seam, the unit conversions and their tests, who is allowed to command, the nine-item production checklist, the bench procedure, and gym occupancy |
| [`smart-trainer-reference-design.md`](smart-trainer-reference-design.md) | `apps/smart_trainer`: ANT+ FE-C and BLE FTMS Indoor Bike from one image, the `trainer_source.h` seam, Control Point to FE-C mapping, identity and bonding, device provenance, the production checklist and the build rows |
| [`trainer-sim.md`](trainer-sim.md) | `apps/trainer`, the FE-C trainer simulator: the plain dual-profile trainer, the ACK-fault instrument image, its shell and fault model, and measuring a dongle with `tools/fec_ack_sweep.py` |
| [`battery-builds.md`](battery-builds.md) | The battery preset for `apps/power_meter`, `apps/hrm_ble` and the levers of `apps/remote`: what `lowpower.conf` turns off, the sw0 sense overlay, power meter idle sleep and heart-rate off-body standby, where the remaining current goes, estimating it without a meter, the accepted TI residual, and the P1-P6 bench recipes |
| [`compatibility-matrix.md`](compatibility-matrix.md) | **The release gate for the dual-radio reference designs.** The required devices and apps per product, the checks each row runs with the other radio off and on, the pass criteria, the protocol-tool preconditions, and the "manufacturer-ready" wording gate. Results are filled on the bench |

### Security and provenance

The security specification is three files that share one set of section
numbers.

| Document | What it is for |
|---|---|
| [`radiant-security.md`](radiant-security.md) | Sections 1-10: threat model, the two payload switches (`X_AUTH`, `X_CONF`), the identity tiers that replace `X_PRIV`, key establishment, the host messages, and the honest limits |
| [`radiant-security-compat.md`](radiant-security-compat.md) | Section 11: compat mode, the same primitives on an ANT+ device type — the capability beacon, the two attestation tiers, the private-mode switch, receiver enrolment and the compat page allocation |
| [`radiant-eu-review.md`](radiant-eu-review.md) | Product design review for EU products: open by default and why that is defensible, the heart-rate strap options, what private mode must fix, manufacturer evidence and what is deferred |
| [`radiant-fcc-exemptions.md`](radiant-fcc-exemptions.md) | US Part 15 exemptions, product by product: which RadiANT products may skip the Subpart B test (the vehicle exemption for bike, e-bike and boat products, the appliance exemption and why exercise equipment is excluded, §15.3(k)), why the radio still needs a grant, why 6 nW and running shoes do not work, and what the SDoC FAQ says for products with no exemption |
| [`radiant-home-emc-testing.md`](radiant-home-emc-testing.md) | Selling a small batch without outside testing fees. Covers developer kits, field trials, FCC module grants and SDoC, EU Module A, reusable reports, home screening, shared sites and a release worksheet |
| [`radiant-light-maker-guide.md`](radiant-light-maker-guide.md) | For a small maker of bike lights: choose the module, build `light.conf;module.conf`, change pins and power, check the light, decide go or no-go, choose the route, label, sign and keep records. US first |
| [`eu/`](eu/README.md) | Fill-in documents for a manufacturer selling in the EU under the Cyber Resilience Act: risk assessments (bike light, speed or cadence sensor, heart-rate strap), user information, vulnerability handling, SBOM, test record, declaration of conformity and the technical file index |
| [`radiant-provenance-spec.md`](radiant-provenance-spec.md) | Section 12, normative: device provenance — signed statements, verifier sessions, the verifier and race-server rules, the ANT and Bluetooth LE carriages |
| [`provenance-manufacturer-guide.md`](provenance-manufacturer-guide.md) | Device provenance for a manufacturer: which images have it, the factory provisioning step, the measurement-source and vouch policy a product driver supplies, the shells a provenance image refuses, the flash and RAM cost, and PSA key store sizing |
| [`provenance-registry.md`](provenance-registry.md) | The trust side of provenance: who may issue certificates, the issuer registry under `registry/provenance/`, the verifier's policy file, revocation, and the trust fixtures |
| [`provenance-ble-carriage.md`](provenance-ble-carriage.md) | The Bluetooth LE provenance service and its framing, the host relay, and the bench proof, with a separate Weight Scale Service in the scale simulator |
| [`provenance-platform-note.md`](provenance-platform-note.md) | Device provenance for a race platform: what "eligible" and "scored power verified" mean, what the platform must supply, the SPV rules, and the accepted residuals |

### Project

| Document | What it is for |
|---|---|
| [`decisions.md`](decisions.md) | Every architecture decision record, with its status, the decision as it stands, its constraints on code and a link to its evidence |
| [`preservation.md`](preservation.md) | What `archive/` holds, why each item is or is not redistributable, and the 10 MB budget |
| [`third-party.md`](third-party.md) | Everything this project depends on that it does not own, and the licence position of each |

## Evidence

[`evidence/README.md`](evidence/README.md) indexes the records behind the
decisions and references: the Spike A and Spike B radio captures that every
`[measured]` tag in `ant-radio-link.md` cites, the Matter flash spike, the P4
coexistence defects, the provenance and scale bench sittings, the per-ADR
evidence under `evidence/adr/`, the ADR 0018 evaluation, and per-topic history
for the references that were rewritten in present tense. A record is not
rewritten when a later measurement supersedes it, and a reference cites a
record instead of repeating its numbers.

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
[`Kconfig`](../apps/dongle/Kconfig), [`Kconfig.transport`](../apps/common/Kconfig.transport)
and the tops of `apps/common/*.c` and
`radiant/src/*.c` stay exactly where they are.** They are read at the moment somebody edits the file, which is the moment
the reasoning is needed; moved into `docs/` they rot within two changes and are
read by nobody. Documents here link *to* them. This is the one place where
duplication-by-omission beats tidiness, and rule 1 does not override it.
