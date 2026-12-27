# Risk-assessment templates: bike light, speed or cadence sensor, heart-rate strap

Checked by: nothing — treat as narrative.

Fill-in starting points for the cybersecurity risk assessment that the
[Cyber Resilience Act](https://eur-lex.europa.eu/eli/reg/2024/2847/oj/eng)
(CRA) asks of a manufacturer under Article 13(2)–(4). They record the
decision to ship an open ANT+ product and the reasons for it. The
[EU review](../radiant-eu-review.md) explains the reading of the rules behind
them. The completed assessment is item 3 of the
[technical file](technical-file.md).

Templates A and B are for bike-mounted products, where the open reading is
firm. Template C is for a worn heart-rate strap, where it is a judgement, and
has [its own conditions](#template-c-heart-rate-strap).

These are templates. The manufacturer owns the assessment, checks each line
against the finished product and the Official Journal text, and keeps the
result in the technical documentation. Nothing here is legal advice or a
statement of conformity.

## When a template fits

Templates A and B assume all of the following. If one is false, the assessment
needs more than the template.

- The product is mounted on the bicycle. It is not worn on the body, a shoe
  or a helmet.
- It has no path to the internet. If it has BLE, a phone app reads or
  configures it locally and relays nothing to a cloud service.
- It has no over-the-air firmware update, or the update is signed and
  verified on the device.
- It stores no account, location or health data.
- The CRA applies to it as a default-category product: it matches no entry
  in Annex III or IV.

## How to fill one in

1. Complete the product record.
2. Read each threat row. Change the likelihood, impact or decision where the
   product differs. Delete nothing: a row that does not apply says why.
3. Complete the requirements table. Every line of Annex I, Part I(2) gets
   "met", "met by" or "not applicable, because".
4. Complete the Part II checklist. Those duties do not depend on the risk
   assessment and cannot be argued away.
5. Print the disclosure line in the [user information](user-information.md).
6. Date and sign it. Review it at each firmware release and when a
   vulnerability is reported.

## Product record

| Field | Entry |
|---|---|
| Manufacturer, model, hardware revision | |
| Firmware version and RadiANT version | |
| Intended use | |
| Reasonably foreseeable misuse | |
| Radio interfaces and what each carries | |
| Physical interfaces (USB, debug pads, button) | |
| Data stored on the device | |
| Update method and who can perform it | |
| Support period (CRA Article 13(8)) | |
| Vulnerability contact | |

## Template A: bike light

**Intended use.** A front or rear bicycle light. It broadcasts its state on
ANT+ device type `0x23` and joins an ANT+ light network formed by a head
unit, which can then change its mode. The profile is described in
[device profiles, section 3.21](../device-profiles.md#321-bike-lights-device-types-0x23-and-0x24).

**Condition.** The light has a physical control that restores light output
whatever the network has commanded. Confirm this on the product and record
the test. The risk decision below depends on it.

**Assets.** The light output. The light's mode and battery state. Its 16-bit
device number.

| Threat | Likelihood | Impact | Decision |
|---|---|---|---|
| A nearby attacker joins or imitates the light network and turns the light off or changes its mode | Very low. Needs radio tooling held within a few metres of a moving bicycle for the duration | Low and recoverable. The rider restores the light with one button press. Nothing persists | Accept. The network stays open so any ANT+ head unit can control the light |
| An attacker replays recorded commands | Very low, same conditions | Same as above | Accept |
| A listener reads light state and battery level | Possible within range | Negligible. The light is visibly on or off | Accept. The data is public by nature |
| A listener recognises the device number on a later ride | Low. Short range, and the number identifies a light, not a person | Low | Accept and disclose. The number is 16 bits made from the chip's ID. It stays the same for the light's life and says nothing about who bought it |
| Radio jamming stops network control | Low | Low. The light keeps its last mode and its button works | Accept. No protocol measure prevents jamming |
| Someone with the light in hand replaces its firmware | Low. Needs physical possession | Medium for that unit only | State the control: debug port locked, bootloader entry needs a physical action |
| Over-the-air firmware replacement | Not applicable if there is no wireless update. Otherwise assess | High if unauthenticated | No wireless update, or signed images verified on the device |

**Why authentication is disproportionate.** Authenticated light control
needs a key shared between the light and every head unit that may control
it. No installed head unit supports that, so the light would lose its main
function with existing equipment. The risk avoided is an unlikely,
short-lived nuisance that the rider corrects by hand.

**Disclosure line.**

> This light uses open ANT+. A compatible bike computer nearby can connect
> to it and change its mode. Press the button at any time to set the light
> yourself.

## Template B: speed or cadence sensor

**Intended use.** A wheel-hub or crank sensor. It broadcasts wheel or crank
revolution counts and event times on ANT+ (device types `0x79`, `0x7A`,
`0x7B`), and optionally on the Bluetooth Cycling Speed and Cadence Service.
It accepts no commands that change what it measures.

**Assets.** Revolution counts and timing. Battery state. The 16-bit device
number.

| Threat | Likelihood | Impact | Decision |
|---|---|---|---|
| A listener reads speed or cadence | Possible within a few metres | Negligible. The values are observable by watching the rider and reveal nothing about health or location | Accept. Open broadcast is the product's function |
| A listener recognises the device number on a later ride | Low. Short range, and the number identifies a sensor, not a person | Low | Accept and disclose. The number is random per unit and is not a hardware serial. Build with `CONFIG_RADIANT_PRODUCT_PRIVACY=y` so no serial number is sent |
| An attacker imitates the sensor to feed a display false values | Very low. Needs the device number and proximity for the duration | Low. A wrong speed reading, corrected when the attacker leaves range. No safety function depends on it | Accept |
| Radio jamming | Low | Low. The display shows a dropout | Accept |
| Someone with the sensor in hand replaces its firmware | Low. Needs physical possession | Medium for that unit only | State the control: debug port locked, bootloader entry needs a physical action |
| Over-the-air firmware replacement | Not applicable if there is no wireless update. Otherwise assess | High if unauthenticated | No wireless update, or signed images verified on the device |

**Why encryption is disproportionate.** An encrypted broadcast is invisible
to every existing ANT+ display. The data protected is a revolution count.

**Disclosure line.**

> This sensor broadcasts speed and cadence on open ANT+. Any compatible
> receiver nearby can read them.

## Template C: heart-rate strap

Not yet tested with an assessor. Template C records the
[recommended strap route](../radiant-eu-review.md#heart-rate-straps): open
out of the box, with disclosure. Read that section first. A strap is worn and
senses a health-related value, so two things differ from Templates A and B.

- Until 10 December 2027 a strap is likely within the Radio Equipment
  Directive's Article 3(3)(e). An assessor applying EN 18031-2 strictly may
  not accept an open default. Speak to one before freezing the product.
- From 11 December 2027 a strap may be a CRA class I product (Annex III,
  wearables that monitor health). Compare its function with the
  [implementing description](https://eur-lex.europa.eu/eli/reg_impl/2025/2392/oj/eng).
  A class I product that does not fully apply harmonised standards needs a
  notified body, and this assessment becomes that body's input.

**Template C assumes:**

- The strap sends heart rate and beat timing. It stores no history, account,
  location or profile.
- It has no path to the internet. If it has BLE, a phone app reads it
  locally. An app that uploads readings is the app maker's processing and
  needs its own assessment.
- It is sold as sports equipment. It makes no medical claim.
- It has no over-the-air firmware update, or the update is signed and
  verified on the device.
- The build hides the serial number. The
  [`apps/hrm_ble` dual preset](../../apps/hrm_ble/dual.conf) sets
  `CONFIG_RADIANT_PRODUCT_PRIVACY=y`.

**Intended use.** A chest or arm strap that broadcasts heart rate on ANT+
device type `0x78`, and optionally on the Bluetooth Heart Rate Service, to
any compatible watch, bike computer, trainer or gym display within a few
metres. Reaching displays the wearer has not paired with, such as a gym
treadmill or a training partner's computer, is part of the intended use.

**Assets.** The heart-rate value and beat timing. Battery state. The 16-bit
device number.

| Threat | Likelihood | Impact | Decision |
|---|---|---|---|
| A listener within range reads the wearer's heart rate | Possible within a few metres, for as long as the listener stays that close | Low. A momentary exercise heart rate with no name attached. Most wearers share the same value with a gym display or publish it after the activity | Accept and disclose. Open broadcast is the product's function. The wearer is told before first use |
| A listener records heart rate over time and links it to a known person | Low. Needs repeated proximity to one person, and knowledge of who they are | Medium. A long record can suggest fitness or a health condition | Accept and disclose. State the residual risk in the user information. Offer Private only if the product implements it |
| A listener recognises the device number, or the Bluetooth address, on a later occasion | Low. Short range | Low to medium. It shows the same strap was present, not who wore it | Accept and disclose. Both are random per unit and no serial number is sent. Both stay the same for the life of the strap. State how the wearer can change them, if the product offers that |
| An attacker imitates the strap to feed a display false values | Very low. Needs the device number and proximity for the duration | Low. A wrong reading on a sports display. The product is not a medical device and no treatment or alarm depends on it | Accept. State the non-medical use in the user information |
| Radio jamming | Low | Low. The display shows a dropout | Accept |
| Someone with the strap in hand replaces its firmware | Low. Needs physical possession | Medium for that unit only | State the control: debug port locked, bootloader entry needs a physical action |
| Over-the-air firmware replacement | Not applicable if there is no wireless update. Otherwise assess | High if unauthenticated | No wireless update, or signed images verified on the device |

**Why encryption by default is disproportionate.** An encrypted broadcast is
invisible to every ANT+ display in use today, so the strap would lose its
function with the equipment its buyers own. What it would protect is an
exercise heart rate at a range of a few metres. The wearer is told about the
open broadcast before first use and can stop it at any time by taking the
strap off.

**What weakens this assessment.** A medical or wellness-diagnosis claim. An
app that uploads. Stored history. Marketing to children. A "private" or
"secure" claim that the product does not keep in every state.

**Disclosure text.** Print it on the box or quick-start card, where the buyer
sees it before first use.

> This strap broadcasts your heart rate and a sensor ID on open ANT+ whenever
> you wear it. Receivers within a few metres can read and record them, and
> may recognise this strap on a later occasion. It is sports equipment and
> not a medical device.

For a product that implements a private mode which holds through reset and
battery change, add the line below. RadiANT does not provide that setting
yet ([follow-ups](../radiant-eu-review.md#follow-ups)), so do not print it
for a product built on today's library.

> Hold the button for 3 seconds to switch to Private.

**Requirements table entries that differ for a strap.** Use the table below
and replace these lines.

| Requirement | Entry for an open strap |
|---|---|
| (b) Secure by default configuration | Open broadcast is the default by documented risk decision, above, and is disclosed before first use. State the reset method |
| (e) Confidentiality of data | Heart rate is sent in the clear by intended function and with disclosure. No other personal data is held or sent. State the residual risk as in the threat table |
| (g) Data minimisation | Met by: heart rate and beat timing only. No serial number on either radio. No history is stored |

## Requirements table

One table serves Templates A and B, and Template C with the changes above. Letters follow Annex I, Part I(2). Check
them against the Official Journal text before signing.

| Requirement | Entry for an open light or sensor |
|---|---|
| (a) No known exploitable vulnerabilities at release | Met by: release check of the component inventory against published advisories. Record the date |
| (b) Secure by default configuration, with a reset to the original state | Open broadcast is the default by documented risk decision, above. State the reset method |
| (c) Security updates | Met by: state the update method and how users are told. If updates are wired or by return, say so |
| (d) Protection from unauthorised access | Not applicable to the open radio interface, because of the risk decision above. Applies to the debug port and bootloader: state the control |
| (e) Confidentiality of data | Not applicable, because the product holds and sends no confidential data. The broadcast is public by intended function |
| (f) Integrity of data, commands and firmware | Radio data and commands: not protected, by the risk decision above. Firmware: state the control |
| (g) Data minimisation | Met by: only profile data is sent. No serial number on the air |
| (h) Availability of essential functions | Met by: the light's button and stored mode work with no network. A sensor keeps broadcasting |
| (i) No harm to the availability of other devices and networks | Met by: fixed transmit period and power within the radio standard. The product relays no traffic |
| (j) Limited attack surface | Met by: list the interfaces. Shell, logging and software bootloader entry are off in the release build |
| (k) Reduced impact of an incident | Met by: no credentials or user data on the device. A compromised unit affects only itself |
| (l) Security logging | Not applicable, because the device has no user accounts, no access control events and no storage or channel for logs |
| (m) Secure removal of user data | State the factory reset. Not applicable if no user data or settings are stored |

## Part II checklist

These apply in full whatever the risk assessment says.

- [ ] A component inventory in a machine-readable format (SBOM) covering at
      least top-level dependencies. See [the SBOM note](sbom.md).
- [ ] A published contact for vulnerability reports and a coordinated
      disclosure policy. See [vulnerability handling](vulnerability-handling.md).
- [ ] A process to fix and release security updates without delay for the
      support period, free of charge.
- [ ] A reporting procedure for actively exploited vulnerabilities and
      severe incidents under Article 14, in force since 11 September 2026.
- [ ] [User information](user-information.md) under Annex II: the contact,
      the support period end date, the intended use and the disclosure line.

## What breaks a template

Reassess from the start if the product gains any of these. Template C has
its own list above.

- A cloud account or an app that uploads data.
- Wireless firmware update.
- A worn form: clip-on, helmet or shoe mount (Templates A and B).
- A command that affects safety beyond the light's own output, such as a
  brake-light relay driven from another device's data.
- Stored personal data of any kind.
