# Conformity test record template

Checked by: nothing — treat as narrative.

A record of the checks that back the entries in the
[risk assessment](risk-assessment.md). It is item 6 of the
[technical file](technical-file.md): reports of tests that verify conformity
with [CRA](https://eur-lex.europa.eu/eli/reg/2024/2847/oj/eng) Annex I,
Parts I and II.

Run it on a production unit with release firmware. A development board
proves little about a locked production unit. Repeat it for each firmware
release that changes an interface, and keep every completed copy.

No harmonised standard defines these tests for an open sports sensor yet.
The list is the set of claims the risk-assessment templates make, each
turned into something a person can observe. Add a test for every claim your
own assessment adds.

## Record

| Field | Entry |
|---|---|
| Product, model, hardware revision | |
| Unit serial or batch | |
| Firmware version and image checksum | |
| RadiANT version and commit | |
| Tester, date, place | |
| Equipment: receiver, sniffer, phone, debug probe, with versions | |

## Tests

"Annex I" names the requirement each test supports, as lettered in the risk
assessment's requirements table.

| # | Annex I | Test | Expected result | Result and evidence |
|---|---|---|---|---|
| 1 | I(2)(a) | Compare the build's SBOM with published advisories for each component | No known exploitable vulnerability applies, or each is assessed and recorded | |
| 2 | I(2)(b) | Take a new unit from its packaging and pair it with an unmodified ANT+ display | It appears and works with no set-up step. The behaviour matches the disclosure text | |
| 3 | I(2)(b), (m) | Perform the factory reset in the user information, then repeat test 2 | The unit returns to its as-shipped state. Any stored setting is gone | |
| 4 | I(2)(c) | Install a firmware update by the method in the user information | The update installs. The new version can be read back | |
| 5 | I(2)(c), (f) | Wireless update only: offer the unit an unsigned image, an image signed with the wrong key and one signed with [MCUboot's public default key](README.md#use-your-own-signing-key) | All three are refused. The unit keeps running the old firmware | |
| 6 | I(2)(d), (j) | Connect a debug probe to the production unit | The debug port is locked. Reading flash fails | |
| 7 | I(2)(d), (j) | Try to enter the bootloader without the physical action | It cannot be entered by radio or by a USB command | |
| 8 | I(2)(j) | Connect every physical port and list what it exposes | No shell or log output. Only the interfaces in the risk assessment are present | |
| 9 | I(2)(e), (g) | Record 10 minutes of ANT+ with a second radio. Decode every page, including requested pages | Only the profile's data is present. The serial number field reads "not supplied" if the product hides it. No field carries data the user information does not mention | |
| 10 | I(2)(e), (g) | Bluetooth products: scan the advertising data and read every characteristic from an unpaired phone | The same. Device Information has no serial number if the product hides it. The advertised name holds no personal data | |
| 11 | I(2)(h) | Light: with no head unit present, operate every mode from the button. Then have a head unit set a mode and override it from the button | The button always works. The light keeps its mode when the head unit goes out of range | |
| 12 | I(2)(h) | Sensor or strap: run for 30 minutes next to a busy 2.4 GHz source, such as a Wi-Fi router and several other sensors | It keeps broadcasting. The display recovers after any dropout with no action from the user | |
| 13 | I(2)(h), (k) | Send the unit malformed and unexpected radio traffic: wrong-length and out-of-range commands, a flood of requests | It does not crash, hang or change stored settings. It resumes normal operation | |
| 14 | I(2)(i) | Measure the transmit period and power in normal operation and during test 13 | Both stay within the values declared for radio conformity. The unit relays no traffic | |
| 15 | II(5), (6) | Send a test message to the published vulnerability contact | A person answers within the time the policy promises | |
| 16 | II(7), (8) | Follow the published update instructions as a customer would, from a clean computer or phone | The update can be found, its origin can be checked, and it installs free of charge | |

## Tests only for a product that offers Private

Leave these out for a product with no private mode. Keep them all if the
box, manual or app uses the word "private" or "secure" about the radio
link.

| # | Test | Expected result | Result and evidence |
|---|---|---|---|
| P1 | Switch to Private. Record ANT+ and Bluetooth together through the switch | No readable measurement on either radio after the switch takes effect | |
| P2 | In Private, remove and refit the battery, let the unit sleep and wake, and wait past any timeout | It stays Private in every case | |
| P3 | In Private, force a failure: full storage, a missing key, an interrupted switch | It goes silent and signals a fault. It never falls back to open broadcast | |
| P4 | In Private, connect an unpaired phone over Bluetooth | The phone receives no measurement | |
| P5 | Return to open with the documented local action | Open broadcast resumes. Nothing other than that local action causes it | |

RadiANT's library switch does not pass P2 to P4 today. The
[EU review](../radiant-eu-review.md#private-mode-must-hold-when-it-is-on)
lists what a product has to add first.

## What RadiANT has already tested

These reduce what you need to test. They do not replace a test on your
unit.

- Protocol behaviour against stock head units and sensors: the
  [compatibility matrix](../compatibility-matrix.md).
- Host-side and on-target unit tests on every change: [testing](../testing.md).
- For the `apps/hrm_ble` dual preset, the build asserts that
  `CONFIG_RADIANT_PRODUCT_PRIVACY=y` took effect and that the Bluetooth
  Device Information Service has no Serial Number characteristic.

## Sign-off

All tests passed, or each failure is recorded with its assessment.

[Name, function, date, signature]
