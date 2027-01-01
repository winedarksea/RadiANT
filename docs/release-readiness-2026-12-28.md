# RadiANT production release review, 28 December 2026

Checked by: `scripts/check_links.py` for the links. Nothing checks the words.

Some wording was edited for publication. The findings are the same.

## Outcomes, 2026-12-30

What was done about each finding by the end of 2026-12-30, before 1.4.0 was
tagged. The review's findings below are unchanged, some wording was edited; its line links into `TODO.md` and the
source point at `40bc0587`, which it reviewed. A merged change is not a bench
result; the [status table](status.md) says what has been run.

| Finding (section) | Done | Still open |
|---|---|---|
| Combined production claim on hold; one named light first (decision) | Each part has its own [status](status.md), `c1372e04`. No part is called a finished product | Radio measurements and tests on finished hardware |
| Conformity file and CRA reporting (1) | SBOM starts with 1.4.0 and the public MCUboot key is warned about, `c1372e04` | Per product: assessments, tests, declaration. A reporting contact and a rehearsal |
| Strap Private mode (1) | Listed as not ready in the [status table](status.md), `c1372e04` | Not built |
| Road use of flashing lights (1) | [Steady-only build option](device-profiles.md#321-bike-lights-device-types-0x23-and-0x24), `96a28b50`; maker guide and EU documents say when to use it, `6004c0d0`; [6 of 6 runs](evidence/bench/2026-12-29-lights.md#steady-only-images) stayed steady beside a flashing main light | Boot, button and restored state of that build are tested on the PC only. Each target market's other lamp requirements |
| Vendor rights and fees (2) | None; [third-party.md](third-party.md) states each position | PB-03F and CH572 library licence terms, legal clearance, Bluetooth qualification, US host testing, Garmin USB IDs |
| Module conditions (3) | `LIGHT_CERTIFIED_MODULE` checks the power after rounding, and refused settings are tested, `1eee80ef` | The grantee's written position; 6 dB bandwidth and restricted bands at a lab. No CH572 module's grant was checked |
| Flash timing, one bike (4) | [Measured](evidence/bench/2026-12-29-lights.md) for three lights, each as main and as secondary: within 4.3 ms in the runs that passed. Runs that failed are on record, and the light and tool faults behind them are fixed | No other maker's product was timed: the other main light was our own tool. LED power is not measured. One desk only |
| Sync across riders (4) | On by default where it fits, `d3827bf0`; [bench](evidence/bench/2026-12-29-rider-sync.md): two faults found and fixed (`1404daea`, `11944d86`), then in step within 7.3 ms, with some limits missed | Range, two nRF lights, a head unit, battery cost; more than three riders only in simulation |
| Cheap battery products (4) | CH572 button and off mode, battery hook, product build settings, `f8090fad`. [Button, off and wake worked](evidence/bench/2026-12-30-hands-on.md) on one board of each chip, and the CH572 product build ran on a charger | Several of those checks were shorter than planned. Current, a real battery, a real CH572 button, two units of one batch. Each PB-03F unit needs its own device number |
| Trainer control without pairing (4) | Stays, by the owner's decision; the [source says so](../radiant/port/ble/ble_ftms.h), `942261c7`. The CH572's pairing button [worked](evidence/bench/2026-12-30-hands-on.md#h4-the-trainers-pairing-button) on one board | Anyone near can take control. Bluetooth qualification; takeover, stop and safe limits on a real machine |
| No PB-03F trainer (4) | ANT+ and Bluetooth trainer images, one radio each, `20f71f6c`, `7d34eaaf`. [Each ran for an hour](evidence/bench/2026-12-30-pb03f-trainers.md) on one bench, from RAM; two faults found there are fixed, `9bc10102`, `1191b639`. Both radios at once is not planned | The images as merged since then [ran for about 11 minutes each](evidence/bench/2026-12-30-pb03f-trainers.md#the-merged-images-a-short-confirmation) and passed, not for an hour. Edge, phone, Zwift, a start from flash, range. The Bluetooth image's own answer time is not shown to be within 2 µs of 150 |
| Lever's first press after its link ended (5) | 20 ms advertising, `94553a7c`, still lost 5 of 27. Directed advertising, `b79ea334`: [0 of 200 lost, and 0 of 3 after the real 20 minutes](evidence/bench/2026-12-30-first-press.md) | Several levers, or a phone at the same time. The 200-press standby and forwarding checks ([TODO](../TODO.md#equipment-component-service)) |
| Near-simultaneous presses and timing offset (5) | The owner accepted the offset's delay on 2026-12-27, `87e339bf`; it is on by default | Two presses within 10 ms can lose one; documented as a limit |
| Gear changer beside heavy Bluetooth (5) | None | Simulation only, kept apart from the board results in [TODO](../TODO.md#equipment-component-service) |
| Strength acceptance (5) | Sustained 600-attempt run judged on what was transmitted, `182b88ff`; runbook B6 corrected, with RadiANT recovery, Bluetooth history and MTU 23 as steps of their own | Not run on the bench. Sensing is simulated; no other maker's receiver |
| Strength and shifting: revision and peers (5) | [Stated](status.md#tested-peers-of-0x66-and-0x67), `c1372e04` | Both types stay provisional |
| B6 capture and TODO's archive (5) | [Record of blocks B1-B7](evidence/bench/2026-12-20-ecomp.md), `90b962d7` | Only the tire block met its limits; the raw files are not in git |
| `steer_drop` compiler warning (checks) | Fixed, with a one-entry queue test scenario, `7aa95090`, `fe4a8e83` | |
| Runtime stack margin not measured (checks) | Measured on the three lights ([record](evidence/bench/2026-12-29-rider-sync.md)). The nRF light's work queue had 40 B left and now has 2 KB, `e69c272e`; six sensor and trainer apps, the Bluetooth-only component and the Bluetooth lever have 3 KB, and the apps' Arm builds check it, `25f4c644`, `9cc55923` | The check is an estimate; the sensor and trainer apps' 3 KB has not been measured on a board |
| Full test suites and release workflow not run (checks) | Strength, gear-changer and lever images build in CI, `671e3cb9` | CI and the release workflow have not run on these commits. The full check of the final commit is still to do |

Open before a tag, or found while the review was worked through:

| Item | Done | Still open |
|---|---|---|
| Thread dongle bench test with ADR 0021 decisions 14 and 15, which the owner asked for before any release (2026-12-22) | [PASS](evidence/bench/2026-12-31-thread-dongle.md) on 2026-12-31, in the third run | Bursts to it beside a tracked sensor fail in images with MPSL burst extension, which no released image has ([TODO](../TODO.md)) |
| CH572 modulation index | A build setting, `1eee80ef` | [Not compared](evidence/bench/2026-12-29-lights.md#ch572-modulation-ab-not-done): the desk gave no link weak enough. The default stays 0.3125, so a certified build sets 0.5 |
| CH572 light sends some slots late or not at all with rider sync | Accepted by the owner as a known limit, 2026-12-30 ([record](evidence/bench/2026-12-29-rider-sync.md)) | The cause is not confirmed |
| Simulated trainer overshoots when it goes from resistance to target power | None; the change waits until after 1.4.0 | [TODO](../TODO.md#bike-lights-and-the-small-chips-after-v140) |
| FE-C page 25 showed a power before its sum had it | Fixed with a host test, `9bc10102`; [on the bench](evidence/bench/2026-12-30-pb03f-trainers.md) 0 of 1900 steps wrong in an hour (PB-03F) | The same fix has not run on the CH572 or a Zephyr board |
| Version and release notes | 1.4.0, `4f8a35a3`; one CHANGELOG section for everything since 1.3.0 | The heading's date, and the release settings in [TODO](../TODO.md#release) |

Reviewed `40bc0587` (tree version 1.3.1). Five GPT-6 Luna reviewers each covered one area.
The release decision below also uses local checks, source inspection and a recount of the strength bench data.

**Hold the combined production claim.** The best first candidate is a RadiANT-only nRF52840
light on one named module, controlled by a head unit. The product still needs radio and
finished-hardware evidence. The cheap ports and new profiles are useful to developers today.
The [shipping manifest](../release/shipping.toml) lists dongles, a Matter image and an SBOM.
This review concerns product use of the source and examples. It does not assess every dongle image.

| Area | Decision for core use | What would change the decision |
|---|---|---|
| EU | Manufacturer guidance is usable. Hold EU market and road-use claims. | Complete the named product's conformity file and test the light modes allowed in each target market. |
| Minimum fees | The RadiANT-only build avoids the optional Garmin stack and Bluetooth implementation. A fee-free finished product is unproven. | Document the rights, module authorization and host compliance route for one bill of materials. |
| Pre-certified BLE module | The nRF light constrains its transmitter. Grant coverage remains open. | Confirm the exact configuration with the grantee and close the RF measurement gaps. |
| CH572 and PB-03F | Both run networked lights. Neither has demonstrated the requested multi-maker flash timing. Only CH572 demonstrates simultaneous FE-C and FTMS. | Measure LED edges and power on real lights. Close the trainer control and qualification gaps. |
| Shifting and strength | Native shifting is promising. BLE reconnect loses presses. Strength v1 reporting needs a corrected acceptance run. | Pass the reconnect and forwarding tests, then verify strength scheduling and recovery against known inputs. |

## 1. EU use

The [technical file](eu/technical-file.md), [test record](eu/test-record.md) and
[vulnerability procedure](eu/vulnerability-handling.md) are templates. For each product, identify the
hardware and firmware, reconcile its actual components with the [source inventory](eu/sbom.md),
complete the applicable radio, safety, EMC and cybersecurity assessment, record tests on production
units, and supply the declaration, markings, instructions and production controls.
See the [Radio Equipment Directive, Articles 3, 10 and 17](https://eur-lex.europa.eu/eli/dir/2014/53/oj/eng).

For in-scope manufacturers, [CRA reporting](https://digital-strategy.ec.europa.eu/en/policies/cra-reporting)
has applied since 11 September 2026. Assign a working contact and rehearse reporting an actively
exploited vulnerability or severe incident. Check app connectivity and wearable use separately.
The [RED cybersecurity transition](https://eur-lex.europa.eu/eli/reg_del/2026/339/oj/eng) covers
applicable products placed on the market through 10 December 2027. The
[strap review](radiant-eu-review.md#heart-rate-straps) still describes a persistent Private switch as future work.

**Synchronized flashing needs a country-specific road-use decision.** For example,
[Germany's StVZO §67(3)–(4)](https://www.gesetze-im-internet.de/stvzo_2012/__67.html)
prohibits blinking bicycle headlamps and rear lamps. The [shared mode mask](../apps/bike_light/src/light_glue.h#L39)
advertises modes 6 and 7 and enables beacons. Removing flash from the button sequence alone leaves
[remote settings and connect-state requests](../radiant/src/profiles/radiant_light_master.c#L668)
available. For a steady-only version, restrict the advertised modes and test boot, restored state,
button, network join and remote commands. Check the finished lamp's other local requirements as well.

## 2. Lowest-fee route

Start with the Apache-2.0 RadiANT core, no `sdk-ant`, no Bluetooth service or branding.
Keep compatibility claims separate from endorsement. The [dependency inventory](third-party.md#L33)
ties the proprietary stack royalty to the optional backend. [NOTICE](../NOTICE#L76) leaves legal
clearance open. Obtain the PB-03F vendor's licence terms for its compiled driver, and WCH's terms
for the linked CH572 radio library. The [two SDK entries](third-party.md#L146)
explain why access to source or a build is insufficient to settle redistribution.

For a Bluetooth product, budget separately for [Bluetooth SIG qualification](https://www.bluetooth.com/develop-with-bluetooth/qualify/).
The [2026 fee schedule](https://www.bluetooth.com/fee-schedule/) lists a $12,000 full Adopter
qualification fee. Check [design reuse and fee applicability](https://qualification.support.bluetooth.com/hc/en-us/articles/26893759944589-Product-Qualification-Fees-and-Receipt-Numbers)
before costing a product line.

In the US, keep the [intentional transmitter](https://www.law.cornell.edu/cfr/text/47/15.201)
and the [digital-device exemption](https://www.law.cornell.edu/cfr/text/47/15.103) separate.
The [bicycle-only interpretation](radiant-fcc-exemptions.md) is unsettled. Document the actual uses
and charging arrangement. Budget for host testing and a Supplier's Declaration of Conformity
unless the exemption is supportable. An indoor trainer needs its own assessment.

## 3. Operating within a BLE module's tested conditions

The [nRF assertions](../apps/bike_light/src/main.c#L89) constrain the starter light to 2457 MHz,
BLE 1 Mbit/s transmit modulation, no coded PHY and at most level 4 (+4 dBm). The packets are
still ANT frames. Compare the actual waveform, antenna, power, exposure and integration instructions
with the exact grant. Obtain the grantee's written position and resolve any required authorization
change under [§15.212](https://www.law.cornell.edu/cfr/text/47/15.212) and
[§2.1043](https://www.law.cornell.edu/cfr/text/47/2.1043).

The [spectrum bench](evidence/bench/2026-12-25-spectrum.md#L6) could not establish 6 dB bandwidth
or absolute restricted-band emissions. PB-03F missed the project's relative 2 dB comparison twice
at 0 dBm. That result alone cannot establish a regulatory failure. Obtain appropriate measurements
on the final configuration before relying on the proposed route.

**Power settings are board-specific.** [Level 3 defaults to 0 dBm](../radiant/port/light/light_config.h#L68).
On the PB-03F, [level 4 rounds to +5 dBm](../radiant/port/phy62xx/radiant_radio_phy62xx.c#L306).
For any constrained build, enforce limits after hardware rounding and test rejected configurations.
The bare-metal lights lack the nRF checks. No CH572 module approval was established here.

## 4. Cheap lights and dual-radio machines

**One bike.** Both ports use the [shared light application](../radiant/port/light/light_main.c#L7).
RadiANT's [page 0xF8](device-profiles.md#L2538) provides a common phase to implementations
that understand it. The [mixed-maker model](../apps/bike_light/tests/clock/src/net.c#L153)
uses different manufacturer IDs with the same implementation. The [Garmin and CH572 run](evidence/bench/2026-12-25-ch572.md#L92)
and [45-minute PB-03F run](evidence/bench/2026-12-25-phy62xx-bench.md#L13) demonstrate
network control. They do not establish synchronized optical output with an independent maker.
Measure both lamps' edges against an agreed tolerance in both main/secondary roles, with sequential
mode changes, loss, relock and drift. Name the peer implementations that pass.

**Across riders.** The nRF app scans for page 0xF9. Both cheap ports explicitly
[disable group sync](../radiant/port/light/light_main.c#L971) because their receive filters need a
specific device number. If independent bikes must converge, implement discovery and test convergence
and battery cost. This gap does not prevent 0xF8 within a single network.

**Battery products.** [CH572 rejects a physical button](../radiant/port/ch572/light/light_chip.h#L17)
and lacks button wake from off. PB-03F has code for both but lacks physical verification and
[defaults to device number 23171](../radiant/port/phy62xx/README.md#L85). Provision unique IDs,
test two units from one batch, then verify off, wake, retained mode and current on the final battery.
The [CH572 rescue timer](../radiant/port/ch572/ch572_board.c#L257) sends both default bench
images back to the loader after 20 seconds without a configured USB host. Set
`CH572_RESCUE_USB_MS=0` for standalone operation and verify cold start and continuous operation unplugged.

**Fitness machines.** The [CH572 simulated trainer](../radiant/port/ch572/README.md#L153)
shares control between FE-C and FTMS. The [encrypted retest](ch572-ble-encryption.md#L189) completed
496/496 Bluetooth commands and acknowledged 1,729/1,804 FE-C commands on the first try in one hour.
The [FTMS write path](../radiant/port/ble/ble_ftms.c#L67) still accepts unencrypted control.
The [pairing button](../radiant/port/ch572/README.md#L214) controls new bonds only.
Enforce the chosen controller policy on both radios, pass the unencrypted-write rejection test,
qualify the Bluetooth design, and exercise takeover, disconnect, stop and safe limits on a real
machine. [PB-03F has no corresponding simultaneous trainer](radiant-link-review.md#L248).

## 5. Shifting and strength

**Shifting.** The [native two-lever bench](evidence/bench/2026-12-26-two-levers.md#L21)
lost 0/297 lone presses with the shipping retry rule. It lost 64/592 near-simultaneous presses,
all indicated, with no duplicate shifts. Chords can wait if excluded from v1. The
[timing offset](evidence/bench/2026-12-26-timing-offset-runbook.md#L589) reduced losses from
37/448 to 0/448 beside another changer, with a P95 penalty of 8.8 ms beside Bluetooth against
3 ms allowed. Record the accepted trade-off explicitly.

Ordinary reconnect is a blocker for a BLE lever. [Two of twelve first presses](evidence/bench/2026-12-27-side-work.md#L74)
did nothing after disconnection in the shortened idle test. Fix reconnect without executing stale
inputs. Repeat at real idle duration and finish the [200-press standby and forwarding checks](../TODO.md#L259)
under representative phone load. Keep the [heavy-load simulation](../TODO.md#L231) separate from board results.

**Strength.** Scope v1 to reporting, sets, configuration and declared history. The
[seven examples](../apps/equipment/src/kind_strength.c#L11) simulate sensing. Optional live curves
and [motorized resistance](radiant-strength.md#L10) can wait. The current
[B6 instructions](evidence/bench/2026-12-19-ecomp-runbook.md#L381) need three corrections.

1. The [simulator](../apps/equipment/src/kind_strength.c#L123) generates attempts every 500 ms
   for five seconds, then rests for five. Add a sustained five-minute run at 120/min with 600
   known completions. Keep the intermittent run for set transitions.
2. Compare sender timestamps and [page 2 attempt IDs](radiant-strength.md#L745) against that
   input. Page 33 is for command results. Separate RF loss from missing transmissions. Verify
   paired recovery within the [32-page RadiANT limit](radiant-strength.md#L822) and BLE history separately.
3. Test Attempt and Set on BLE at MTU 23. Require Live only when advertised. Include a real
   sensor or deterministic machine input and an independent receiver before claiming interoperability.

The local B6 archive referenced by [TODO](../TODO.md#L283) contains `b6_run1.csv`
(SHA-256 `c95c8fc143c4fcb41b4f5b0d3c97c7550d0f37104523b28195a150f8f7dae839`).
Of 2,400 rows over 300 seconds, 2,178 had pages and 222 were marked failed.
Decoding page 2 bytes 1–2 little-endian yields 547 copies and 296 distinct IDs in 177–476.
IDs 183, 234, 330 and 398 were absent from that receiver's capture. This cannot establish a
sender defect. `b6_gatt_pc.log` records MTU 65. Preserve a reproducible B6 result with the
release candidate. Both [0x66](radiant-strength.md#L1) and [0x67](radiant-shifting.md#L1)
remain provisional. Publish the supported revision and peers before promising compatibility.

## Checks performed for this review

All 1,224 tests across 17 selected Python modules passed. They covered equipment, light control,
BLE components, FE-C, shifting, lever and radio bench tools, pages, release packaging and SBOM
generation. The registry check passed, all 251 equipment vectors agreed, and the license check
passed for 1,436 tagged source files. These checks do not clear vendor rights.

Seven local builds linked successfully. Sizes below come from the linker. They do not measure
runtime stack margin. The PB-03F executes its image from RAM.

| Build | Flash used, bytes | RAM used, bytes |
|---|---:|---:|
| Feather nRF52840 starter light with module settings, NCS 3.4.3 | 107,736 | 22,016 |
| PB-03F light, default | — | 55,124 of 59,336 |
| CH572 light, default | 71,992 | 8,816 |
| CH572 light, standalone without console | 69,164 | 8,768 |
| CH572 trainer, BLE security enabled | 90,780 | 9,968 |
| CH572 trainer, pairing button and indicator | 92,920 | 9,968 |
| CH572 trainer, same buttons and standalone operation | 92,888 | 9,968 |

The Feather configuration has Bluetooth disabled, group sync and BLE modulation enabled,
coded PHY off and power level 3. The CH572 builds used GCC 12.2. Its trainer builds warn about
an array subscript in [steer_drop](../radiant/src/radiant_search.c#L266). With a one-entry queue,
[push_steer](../radiant/src/radiant_search.c#L235) caps the count at one, so the copy loop should
never run. Add a one-entry regression check before treating that warning as resolved.

No new hardware, RF, optical, road or machine-safety tests were run. The full C and Python suites
and release workflow were outside this targeted review. Bench results above refer to the builds
identified in the individual records. The regulatory findings are engineering guidance for product review.
