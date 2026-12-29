# What is ready

Checked by: `scripts/check_links.py` for the links. Nothing checks the words
against the bench records.

This is the state of each part on 2026-12-29. A status is never higher than
the [bench records](evidence/README.md) show.

| Word | Meaning |
|---|---|
| **Ready** | Published in a release and tested for its use, within the limits named |
| **Preview** | Works on development boards. Expect gaps, and test it yourself before you build on it |
| **Demo** | Shows the protocol with simulated sensing or actuation |
| **Not ready** | Not built, or not to be relied on |

No status here means that a product is certified, qualified or legal to sell.

| Part | Status | What that rests on, and what is missing |
|---|---|---|
| USB dongle, the released nRF52840 images | **Ready** | In [releases](https://github.com/winedarksea/RadiANT/releases/latest); [compared with a Garmin stick](../README.md#why). Uses Garmin's USB IDs: [see below](#garmins-usb-ids) |
| Matter and MQTT bridge | **Preview** | No image published yet. [What was and was not tested](../apps/dongle_thread/README.md#which-build-do-you-want) |
| Bike light on nRF52 and nRF54 ([`apps/bike_light`](../apps/bike_light/README.md)) | **Preview** | Runs light networks on boards. [Not proven](radiant-light-maker-guide.md): radio grant coverage, finished hardware, battery life |
| Bike light on CH572 | **Preview** | [Networks, and a Garmin Edge](evidence/bench/2026-12-25-ch572.md), on USB power only. Flash timing and range not measured |
| Button and off mode on the CH572 light | **Not ready** | Not built |
| Bike light on PB-03F | **Preview** | [Networks, and a Garmin Edge](../radiant/port/phy62xx/README.md#tested). Off mode, button and flash timing not tried; receives less well than a Garmin stick |
| Flash sync between riders on CH572 and PB-03F | **Not ready** | Not built. Lights of one network do sync |
| Trainer on CH572, ANT+ and Bluetooth at once | **Demo** | [Simulated brake and rider](../radiant/port/ch572/README.md#the-trainer). Not a qualified Bluetooth stack; anyone near can take control |
| Trainer on PB-03F | **Not ready** | Not built |
| Sensor, trainer and treadmill examples in [`apps/`](../apps/) | **Demo** | Readings are simulated. A product adds its own sensor |
| Heart-rate strap, Private mode | **Not ready** | [Not built](radiant-eu-review.md#private-mode-must-hold-when-it-is-on): RadiANT straps broadcast openly |
| Controlled shifting, `0x67` v1 (provisional) | **Preview** | [Tested peers](#tested-peers-of-0x66-and-0x67) below. The gear changers are simulated |
| Bluetooth shift lever | **Preview** | The [first press after its link ended](evidence/bench/2026-12-27-side-work.md#5-bluetooth-lever-the-first-press-after-its-link-has-ended) was lost 2 times in 12 |
| Strength, `0x66` v1 (provisional) | **Demo** | Simulated sensing. [No bench record yet](#tested-peers-of-0x66-and-0x67) |
| Other equipment parts ([`apps/equipment`](../apps/equipment/README.md): seat post, suspension, brake and more) | **Demo** | Simulated devices. Most bench blocks [have no record yet](../TODO.md) |

## One chip for both radios

Of the two cheap chips, use the **CH572** when a machine needs ANT+ and
Bluetooth at once: it has run both together, as a demo
([record](evidence/bench/2026-12-25-ch572.md)). The PB-03F port runs RadiANT
only.

## Tested peers of 0x66 and 0x67

"v1" is the byte layout frozen on 2026-12-18 in
[radiant-shifting.md](radiant-shifting.md) and
[radiant-strength.md](radiant-strength.md). Both device types are provisional
claims, so they may still change. No product of another maker speaks either.

- **Shifting:** this repository's gear changer (`apps/equipment`) and levers
  (`apps/remote`) on nRF52840 and nRF54L15 boards
  ([two levers](evidence/bench/2026-12-26-two-levers.md),
  [forwarded front shifts](evidence/bench/2026-12-23-ecomp-forwarding.md)).
  Two levers pressed within 10 ms of each other lose about one press in ten,
  and the lever shows it.
- **Strength:** the host tests check the bytes against
  [reference vectors](../tests/vectors/ecomp/strength.json). There is no bench
  record in this repository.

## Garmin's USB IDs

The dongle enumerates as `0FCF:1009`, the IDs of Garmin's ANT USB-m stick,
because host software finds a stick by them. This is an open risk, not a
settled question ([ADR 0003](decisions.md#adr-0003)). Do not take it into a
product without your own view of it.
