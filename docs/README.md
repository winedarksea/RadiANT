# Documentation index

Checked by: `scripts/check_links.py` for every relative link and anchor below,
`.github/workflows/linkcheck.yml` for the external URLs, and the `readme-cap`
job in `.github/workflows/ci.yml` for rule 4 below.

**New here?** To use a dongle, read the [project README](../README.md). To
understand how RadiANT works, read [Architecture](architecture.md): the parts,
how a message travels, and the design principles. **Before you build on a part,
see [what is ready](status.md).** For anything else, find what you want to do
below.

## Use RadiANT in your own firmware or host tool

| I want to | Read |
|---|---|
| Send or receive ANT+ in a Zephyr project | [`radiant/README.md`](../radiant/README.md) to add the module and run a sample, then the [integration guide](../radiant/docs/integration.md) |
| Run it on a chip without Zephyr (PB-03F, CH572, or a new one) | [`radiant/port/README.md`](../radiant/port/README.md) |
| Write a PC or phone program that talks to the dongle | [`ant-serial-protocol.md`](ant-serial-protocol.md): framing, every message, and RadiANT's own |
| Look up a profile's pages: ANT+, or RadiANT's own | [`device-profiles.md`](device-profiles.md) |
| Send readings that no ANT+ profile covers | [`radiant-telemetry.md`](radiant-telemetry.md): device type `0x60`, which describes its own fields |
| Claim a device type or a page number | [`profile-registry.md`](profile-registry.md) |

## Build a product

| I want to build | Read |
|---|---|
| A bike light, as a small maker | [`radiant-light-maker-guide.md`](radiant-light-maker-guide.md): from a certified module to a light you can sell. The firmware is [`apps/bike_light`](../apps/bike_light/README.md) |
| A heart-rate strap | [`hrm-reference-design.md`](hrm-reference-design.md) |
| A smart trainer | [`smart-trainer-reference-design.md`](smart-trainer-reference-design.md) |
| A treadmill | [`treadmill-reference-design.md`](treadmill-reference-design.md) |
| A speed or cadence sensor | [`radiant/samples/csc_sensor`](../radiant/samples/csc_sensor/) |
| A power meter, a shift lever, or any sensor on a coin cell | [`battery-builds.md`](battery-builds.md) |
| A seat post, fork or shock | [`radiant-actuator.md`](radiant-actuator.md), which is also the common model of every part that takes commands. The firmware is [`apps/equipment`](../apps/equipment/README.md) |
| A brake, aero element, tire pressure actuator or fan | [`radiant-future-components.md`](radiant-future-components.md) |
| A derailleur, or a shift lever | [`radiant-shifting.md`](radiant-shifting.md). The lever's firmware is [`apps/remote`](../apps/remote/README.md) |
| Strength equipment | [`radiant-strength.md`](radiant-strength.md) |
| A new profile on both RadiANT and Bluetooth | [`radiant-dual-radio.md`](radiant-dual-radio.md), the design guideline |

Before you release or sell it:

| I want to | Read |
|---|---|
| Know which apps and devices it must work with | [`compatibility-matrix.md`](compatibility-matrix.md): the release gate for the reference designs |
| Test and sell a small batch without lab fees | [`radiant-home-emc-testing.md`](radiant-home-emc-testing.md) |
| Know whether a US exemption applies | [`radiant-fcc-exemptions.md`](radiant-fcc-exemptions.md) |
| Sell in the EU | [`radiant-eu-review.md`](radiant-eu-review.md) for the reasoning, [`eu/`](eu/README.md) for the documents to fill in |
| Know what a review found missing before release, and what was done | [`release-readiness-2026-12-28.md`](release-readiness-2026-12-28.md) |

## Bridge sensors to a smart home

| I want to | Read |
|---|---|
| Build and pair the MQTT or Matter bridge | [`apps/dongle_thread/README.md`](../apps/dongle_thread/README.md) |
| Know what it publishes, how it pairs, and how it shares the radio | [`radiant-bridge.md`](radiant-bridge.md) |
| Work on the Matter build: memory, vendored files, threads, credentials | [`matter-bringup.md`](matter-bringup.md) |

## Secure a link, or prove where data came from

| I want to | Read |
|---|---|
| Know what is protected, encrypt or authenticate a channel | [`radiant-security.md`](radiant-security.md) (sections 1-10) |
| Add security to an ANT+ profile that stock receivers still read | [`radiant-security-compat.md`](radiant-security-compat.md) (section 11) |
| Encrypt the CH572 trainer's Bluetooth link | [`ch572-ble-encryption.md`](ch572-ble-encryption.md) |
| Add signed measurements to a product | [`provenance-manufacturer-guide.md`](provenance-manufacturer-guide.md) |
| Accept signed measurements in a race platform | [`provenance-platform-note.md`](provenance-platform-note.md) |
| Implement or check provenance itself | [`radiant-provenance-spec.md`](radiant-provenance-spec.md) (section 12), its [Bluetooth carriage](provenance-ble-carriage.md), and [who may issue certificates](provenance-registry.md) |

## Fix a problem or run a test

| I want to | Read |
|---|---|
| Debug anything | [`gotchas.md`](gotchas.md) first: several traps look like "USB doesn't work" |
| Run the tests, find a tool, read a bench result | [`testing.md`](testing.md) |
| Repeat a bench check | [`bench-runbook.md`](bench-runbook.md) |
| Test how a dongle controls a trainer | [`trainer-sim.md`](trainer-sim.md) |
| Make Zwift see the TI CC2652P stick | [`ti-dongle-usb-identity.md`](ti-dongle-usb-identity.md) |

## Work on the radio

| I want to | Read |
|---|---|
| Build for another board, or port to another chip | [`backends.md`](backends.md): backends and their contract, transports, build targets |
| Know what is on the air | [`ant-radio-link.md`](ant-radio-link.md). It is **the only permitted link-layer source for `radiant`**, and every fact says how it is known |
| Replace the link layer under the dongle | [`sdk-ant-contract.md`](sdk-ant-contract.md): the functions the serial bridge calls |
| See what is proposed for the link, and why | [`radiant-link-review.md`](radiant-link-review.md) |

## Know why, or check a source

| I want to | Read |
|---|---|
| Know why something is as it is | [`decisions.md`](decisions.md): every decision in one line, then in full |
| Find the measurement behind a number | [`evidence/README.md`](evidence/README.md). A record is not rewritten when a later one supersedes it |
| Check a licence, or what a build depends on | [`third-party.md`](third-party.md) |
| Know what `archive/` holds | [`preservation.md`](preservation.md) |

---

## Four rules that keep this from rotting

**1. No duplication. `README.md` links; `docs/` owns.** If a fact is in both
places, one of them is already wrong and nobody can tell which. There is one
deliberate exception: **the frame checksum covers the `0xA4` SYNC byte** is
stated in both [`gotchas.md`](gotchas.md) and
[`ant-serial-protocol.md`](ant-serial-protocol.md), because its absence cost a
week, and two implementations that agree only with each other were the result.
A second exception needs an argument as good.

**2. Every document opens with a `Checked by:` line** naming the test,
generator or script that fails if the document drifts. If nothing checks it,
the line reads literally:

```
Checked by: nothing — treat as narrative.
```

That is not an apology. A reader then knows whether CI would have caught an
error or the text is somebody's memory of a bench session.
[`gotchas.md`](gotchas.md) carries that line and is still the most valuable file
in the tree.

**3. Generated regions are delimited, and CI diffs them.** What
`scripts/gen_ant_wire.py` writes from `protocol/ant_wire.yaml` sits between
markers. Hand-editing inside them fails the build.

**4. The README line cap is enforced in CI** (`< 450` lines). It is crude, and
it sends the next 200-line addition to `docs/`.

## One thing that does not move into `docs/`

**The header comments in [`synth.conf`](../apps/dongle/synth.conf),
[`stub.conf`](../apps/dongle/stub.conf), [`prj.conf`](../apps/dongle/prj.conf),
[`Kconfig`](../apps/dongle/Kconfig), [`Kconfig.transport`](../apps/common/Kconfig.transport)
and the tops of `apps/common/*.c` and `radiant/src/*.c` stay where they are.**
They are read when somebody edits the file, which is when the reasoning is
needed. Documents here link *to* them, and rule 1 does not override this.
