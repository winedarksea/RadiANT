# What is ready

Checked by: `scripts/check_links.py` for the links. Nothing checks the words
against the bench records.

This is the state of each part on 2026-12-30. A status is never higher than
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
| Matter and MQTT bridge | **Preview** | The first image, for the XIAO nRF54LM20A, comes with 1.4.0; none for MQTT. [What was and was not tested](../apps/dongle_thread/README.md#which-build-do-you-want) |
| Bike light on nRF52 and nRF54 ([`apps/bike_light`](../apps/bike_light/README.md)) | **Preview** | Runs light networks on boards. [Flashes timed](evidence/bench/2026-12-29-lights.md) on an nRF52 DK, against the two lights below on one desk; not on an nRF54. [Not proven](radiant-light-maker-guide.md): radio grant coverage, finished hardware, battery life |
| Bike light on CH572 | **Preview** | [Networks, and a Garmin Edge](evidence/bench/2026-12-25-ch572.md), on USB power only. [Flashes timed](evidence/bench/2026-12-29-lights.md) on one desk. Range not measured |
| Button and off mode on the CH572 light | **Preview** | [Off and wake worked](evidence/bench/2026-12-30-hands-on.md) on one board, with a wire as the button. A real button and the current in off mode are not tried |
| Bike light on PB-03F | **Preview** | [Networks, and a Garmin Edge](../radiant/port/phy62xx/README.md#tested). Going off passed from the console, up to the chip's last step. [Flashes timed](evidence/bench/2026-12-29-lights.md) on one desk. [KEY2, off and wake worked](evidence/bench/2026-12-30-hands-on.md#h3-pb-03f-light) on one kit; the current in off mode is not measured. It receives less well than a Garmin stick |
| Flash sync between riders (nRF52, CH572, PB-03F) | **Preview** | On by default wherever it fits. One of each of the three lights [flashed within 7.3 ms](evidence/bench/2026-12-29-rider-sync.md) of each other on one desk, 99 % of flashes within 3.2 ms. Not tested: range, more than three riders (only [in simulation](evidence/bench/2026-12-29-light-sync-simulation.md)), an Edge, and what it takes from a battery. Lights in one network share a clock (page `0xF8`): in the runs that passed, one of each of the three lights on one desk [flashed within 4.3 ms](evidence/bench/2026-12-29-lights.md) of each other, outside the seconds after a mode change, a gap or a reset. |
| Trainer on CH572, ANT+ and Bluetooth at once | **Demo** | [Simulated brake and rider](../radiant/port/ch572/README.md#the-trainer). Not a qualified Bluetooth stack; anyone near can take control |
| Trainer on PB-03F, ANT+ or Bluetooth, never both | **Demo** | [Each ran for an hour](evidence/bench/2026-12-30-pb03f-trainers.md) on one bench, loaded into RAM, with a PC or a Garmin stick. Simulated brake and rider. Those images were built before the last merge; the merged ones [ran for about 11 minutes each](evidence/bench/2026-12-30-pb03f-trainers.md#the-merged-images-a-short-confirmation) and passed. No Edge, phone or Zwift tried. The Bluetooth one has no pairing, and its own answer time was not shown to be within 2 µs of 150 |
| Sensor, trainer and treadmill examples in [`apps/`](../apps/) | **Demo** | Readings are simulated. A product adds its own sensor |
| Heart-rate strap, Private mode | **Not ready** | [Not built](radiant-eu-review.md#private-mode-must-hold-when-it-is-on): RadiANT straps broadcast openly |
| Controlled shifting, `0x67` v1 (provisional) | **Preview** | Tested only with this repository's [own levers and gear changer](#tested-peers-of-0x66-and-0x67). The gear changers are simulated |
| Bluetooth shift lever | **Preview** | [None of 200 first presses](evidence/bench/2026-12-30-first-press.md) after its link had ended was lost, with one lever and one gear changer on a bench, and none of 3 after the real 20 minutes. The code before lost 16 of 80. Not tested: several levers, a phone beside it, current. The gear changers are simulated |
| Strength, `0x66` v1 (provisional) | **Demo** | Simulated sensing. [Not tested with another maker's product](#tested-peers-of-0x66-and-0x67). [One bench sitting](evidence/bench/2026-12-20-ecomp.md#b6-strength-12-22) with a stick and a PC: not passed, the phone step not run |
| Other equipment parts ([`apps/equipment`](../apps/equipment/README.md): seat post, suspension, brake and more) | **Demo** | Simulated devices. [Bench blocks B1-B7](evidence/bench/2026-12-20-ecomp.md) on development boards: only the tire block met its limits, after failed runs. The rest [is open](../TODO.md) |

## One chip for both radios

Of the two cheap chips, use the **CH572** when a machine needs ANT+ and
Bluetooth at once: it has run both together, as a demo
([record](evidence/bench/2026-12-25-ch572.md)). The PB-03F has one or
the other in an image, never both; each has run for an hour on one bench, also as
a demo ([record](evidence/bench/2026-12-30-pb03f-trainers.md)).

## Tested peers of 0x66 and 0x67

"v1" is the byte layout frozen on 2026-12-18 in
[radiant-shifting.md](radiant-shifting.md) and
[radiant-strength.md](radiant-strength.md). Both device types are provisional
claims, so they may still change. No product of another maker speaks either. A CI job builds the strength, gear-changer
and lever images for the nRF54L15 and nRF52840 DKs (`equipment-lever` in
[`ci.yml`](../.github/workflows/ci.yml)); building them is not running them.

- **Shifting:** this repository's gear changer (`apps/equipment`) and levers
  (`apps/remote`) on nRF52840 and nRF54L15 boards
  ([two levers](evidence/bench/2026-12-26-two-levers.md),
  [forwarded front shifts](evidence/bench/2026-12-23-ecomp-forwarding.md)).
  With two levers pressed within 10 ms of each other, every lost press was on
  the same lever (`b`): about one in five of its presses in a pair. The current
  firmware showed each of them as failed.
- **Strength:** the host tests check the bytes against
  [reference vectors](../tests/vectors/ecomp/strength.json). One bench sitting
  read it with a Garmin stick and a PC, and
  [did not pass](evidence/bench/2026-12-20-ecomp.md#b6-strength-12-22).

## Garmin's USB IDs

The dongle enumerates as `0FCF:1009`, the IDs of Garmin's ANT USB-m stick,
because host software finds a stick by them. This is an open risk, not a
settled question ([ADR 0003](decisions.md#adr-0003)). Do not take it into a
product without your own view of it.
