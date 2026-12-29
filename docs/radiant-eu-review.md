# RadiANT products in the EU: open by default

Checked by: nothing — treat as narrative.

Product design review, first written 2026-12-16 and revised 2026-12-18 against
`c6a517d4`. It leaves [ADR 0006](decisions.md#adr-0006),
[ADR 0008](decisions.md#adr-0008) and [ADR 0030](decisions.md#adr-0030)
intact. It takes a permissive reading of the rules and says where that reading
is strong and where it is a judgement. A manufacturer must assess its own
finished product, intended use and software versions. This review cannot
establish conformity or rights to third-party technology or brands, and it is
not legal advice.

**Ship open. A rider should take a RadiANT product out of the box and see it
on any ANT+ display with no account, key or pairing step.** The EU rules that
apply to most cycling products are risk-based, and the risk of an open
fitness broadcast is low. The manufacturer's job is to write that risk
decision down, disclose the open broadcast, and keep the few promises it does
make. Private mode stays an option the rider can turn on. It is never a
condition of use.

| Product | Out of the box | EU route | How firm the reading is |
|---|---|---|---|
| Bike light, radar | Open ANT+ light network, no pairing step | CRA default category, self-assessment | Firm |
| Speed, cadence, power (bike-mounted) | Open ANT+ broadcast | CRA default category, self-assessment | Firm |
| Trainer, treadmill | Open ANT+ and open BLE | CRA default category. Check RED 3(3)(d) if an app relays to the internet | Firm for an offline product |
| Heart-rate strap (worn) | Open ANT+ with a clear disclosure, and a button route to Private | RED 3(3)(e) until 10 December 2027, then CRA class I item 19 to check | A judgement. See [the strap section](#heart-rate-straps) |

## Why open is defensible

Attacks on fitness sensors rarely make sense. The radio reaches a few metres.
The data is a cadence or a heart rate that most riders publish themselves
after the ride. Nothing an attacker does persists.

Take the bike light. To turn off a rider's light an attacker must join the
light network, which means staying within ANT+ range of a moving bicycle with
radio tooling. The rider restores the light with one button press. The attack
is unlikely, its effect is small and it is undone at once. Requiring keys or
a pairing step would break the light for every existing head unit to prevent
it.

The CRA accepts this kind of argument. [Annex I, Part I(2)](https://eur-lex.europa.eu/eli/reg/2024/2847/oj/eng)
applies its technical requirements "on the basis of the cybersecurity risk
assessment referred to in Article 13(2) and where applicable". Article 13(3)
and (4) have the manufacturer record which requirements apply and justify
those that do not. So an open radio interface is a documented risk decision
with four parts: who could attack, how likely that is, what it costs the
user, and why the stronger control is disproportionate. The
[risk-assessment templates](eu/risk-assessment.md) give that decision in
fill-in form for a bike light, a speed or cadence sensor and a heart-rate
strap. They are part of a [document set](eu/README.md) that covers the rest
of what the CRA asks a manufacturer to write.

Three things the argument does not cover:

- **Vulnerability handling is not risk-conditioned.** Annex I, Part II
  applies in full: a component inventory, a contact, a way to ship fixes and
  a support period.
- **Updates.** An open telemetry link is a small risk. An unauthenticated
  firmware replacement path is not. See [updates](#updates).
- **Claims.** A product that says "private" must be private. See
  [private mode](#private-mode-must-hold-when-it-is-on).

## Heart-rate straps

The strap is the one class where the open reading is a judgement.

**Recommended: open out of the box, with disclosure.** The strap broadcasts
open ANT+ as soon as it is worn. The box and quick-start card say so. A
marked button gesture switches to Private, with distinct LED patterns for
each state, and the choice survives sleep and battery changes.

> This strap broadcasts your heart rate, beat timing and sensor ID on open
> ANT+. Nearby receivers can read and record them, and may recognise this
> strap on later rides. Hold the button for 3 seconds to switch to Private.

The case for it: open interoperability with the installed base of ANT+
displays is the intended function of the product. The rider is told before
first use. The rider controls it without a phone. The data has short range
and low sensitivity in a sport setting.

The exposure: a worn strap that handles heart rate is likely within
[RED Article 3(3)(e)](#what-the-rules-say) through 10 December 2027, and may
be a CRA class I product after that. An assessor applying EN 18031-2 strictly
may not accept an open default for heart-rate data. A manufacturer taking
this route relies on a documented intended-use argument and should expect to
defend it. This review cannot promise that defence succeeds.

**Cautious alternative: one press to open.** The strap ships quiet. The
quick-start card says "hold the button for 3 seconds for open ANT+". One
press, remembered for the life of the strap, including across battery
changes. This gives the manufacturer a "secure by default, disclosed by the
user" position for about three seconds of lifetime friction.
[Garmin's HRM 600 manual](https://www8.garmin.com/manuals/webhelp/GUID-B0181685-1501-4D08-AA9E-759D07CF5FB6/EN-GB/GUID-F3038D0B-4C93-4D16-A964-4247C2338F4D.html)
shows a button and distinct indications for open and secure connections. That
is a usability precedent. It provides no regulatory exemption.

Both routes need the same firmware: a persistent open or private setting
above the [Layer C switch](radiant-security-compat.md#115-layer-c--the-private-mode-switch),
with one build option for the first-boot state. That setting does not exist
yet. The library default stays `never`, a byte-exact ANT+ sensor.

Until it exists, a strap built on RadiANT is open only. It ships with the
disclosure and without the last sentence about Private. The
[strap risk-assessment template](eu/risk-assessment.md#template-c-heart-rate-strap)
is written for that product.

Receiving is unaffected by any of this. A head unit reads other people's open
sensors whatever its own transmit setting.

## What RadiANT gives every product

These cost the rider nothing and remove the easiest criticisms.

### Identity

The device number and serial are already random per unit. Each unit derives
them from a secret generated by its own TRNG on first boot
([ADR 0009](decisions.md#adr-0009), [ADR 0020](decisions.md#adr-0020)).
Neither is the silicon serial number. Both are stable, so a listener can
recognise a sensor on a later ride. That is inherent to ANT+ pairing and
belongs in the disclosure.

`CONFIG_RADIANT_PRODUCT_PRIVACY=y` removes the serial. Common page 81 then
carries `0xFFFFFFFF`, HR page `0x02` carries `0xFFFF` in its serial field and
BLE Device Information has no serial number. Displays pair identically. The
heart-rate strap preset ([`apps/hrm_ble/dual.conf`](../apps/hrm_ble/dual.conf))
sets it, because a strap is worn by a person. The power meter, trainer and
treadmill presets leave the serial visible, and a manufacturer who wants it
hidden adds the option to the product configuration. Before release, capture
both radios and confirm that no other field carries the serial: requested
pages, running dynamics and the advertised BLE name.

### Updates

The sensor sample apps have no over-the-air update path, so there is nothing
to attack over the radio. [`SECURITY.md`](../SECURITY.md) states what the
published images do and do not protect.

A commercial product needs a way to ship security fixes for its support
period. If that path is wireless, sign it. The Matter bridge build for the
XIAO nRF54LM20A uses MCUboot with a signed image and is the reference for the
mechanism.

**Its key is public. A product must use its own.** That build signs with
MCUboot's default ed25519 key, `root-ed25519.pem`, whose private half anyone
can download ([ADR 0027](decisions.md#adr-0027)). Its signature does not show
who built an image. Make your own key, keep it private, name it with
`SB_CONFIG_BOOT_SIGNATURE_KEY_FILE`, and do it before the first unit ships: a
board accepts updates only for the key its MCUboot was built with.

Keep
`CONFIG_ANT_DONGLE_UF2_REBOOT_REQUEST` off in commercial builds, because it
lets software enter the bootloader without anyone touching the board.

### Paperwork

The [EU document set](eu/README.md) holds a fill-in version of each
document the CRA asks for. Its [technical file index](eu/technical-file.md)
lists them all and what RadiANT supplies towards each.

- **Risk assessment.** [Templates](eu/risk-assessment.md) for a bike light,
  a speed or cadence sensor and a heart-rate strap.
- **Vulnerability handling.** [`SECURITY.md`](../SECURITY.md) covers RadiANT.
  The manufacturer publishes its own contact and policy for the product,
  from the [templates](eu/vulnerability-handling.md).
- **Component inventory.** The release SBOM, SPDX, starts with
  1.4.0: `radiant_sbom.spdx.json`. The [SBOM note](eu/sbom.md) says what it covers
  and how to produce the SBOM of a product build.
- **User information, declaration and test record.** Templates for
  [each](eu/README.md#what-is-here).

## What the rules say

**Radio Equipment Directive (RED).** From 1 August 2025 through 10 December
2027, [Delegated Regulation 2022/30, Articles 1–2](https://eur-lex.europa.eu/eli/reg_del/2022/30/oj/eng)
applies, with the [amended start date](https://eur-lex.europa.eu/eli/reg_del/2023/2444/oj/eng)
and [repeal and transition](https://eur-lex.europa.eu/eli/reg_del/2026/339/oj/eng).
Surveillance of units placed on the market in that period continues.

- **Article 3(3)(d)** covers equipment that can itself communicate over the
  internet, directly or through another device. An ANT-only light or sensor
  cannot. For a dual-radio product, document what the phone app relays. A
  sensor that only gives readings to a local app has a good argument that it
  is outside. One that syncs to a cloud service or fetches updates through
  the phone does not.
- **Article 3(3)(e)** covers internet-connected, childcare, toy and wearable
  equipment that can process personal, traffic or location data. A
  bike-mounted light or sensor with no internet path is none of those. A
  strap is worn, so treat it as in scope even offline. The same applies to a
  shoe pod or a helmet-mounted light. Check exclusions such as regulated
  medical devices.
- **Standards.** (e) maps to EN 18031-2:2024 and (d) to EN 18031-1:2024.
  Read the [Official Journal restrictions](https://eur-lex.europa.eu/eli/dec_impl/2025/138/oj/eng)
  alongside them. The cited instruments give neither a general exemption for
  warnings nor a blanket requirement to encrypt every frame. Document which
  information is public, why, who controls disclosure and how the rest is
  protected.
- **Notified body.** Under [RED Articles 16–17 and Annex V](https://eur-lex.europa.eu/eli/dir/2014/53/oj/eng),
  an in-scope product that does not fully apply the harmonised standards
  needs a notified body via Annex III or IV. For an open-by-default strap,
  talk to an assessor before freezing the product.

**Cyber Resilience Act (CRA).** [Regulation 2024/2847](https://eur-lex.europa.eu/eli/reg/2024/2847/oj/eng)
covers commercial products with a direct or indirect data connection, which
includes every RadiANT product. Article 14 reporting of actively exploited
vulnerabilities and severe incidents has applied since **11 September 2026**.
General application starts **11 December 2027**.

- **Default category.** Lights, bike-mounted sensors and trainers fit no
  Annex III entry. The manufacturer self-assesses under Article 32(1).
- **Class I, item 19.** The [implementing description](https://eur-lex.europa.eu/eli/reg_impl/2025/2392/oj/eng)
  includes wearables that regularly sense and further process health-relevant
  metrics, including fitness trackers. Compare a strap's core function with
  that text. A class I product needs third-party assessment under Article
  32(2) where harmonised standards or certification do not fully cover the
  requirements.
- Open-source components do not exempt a commercial device.

**Personal data (GDPR).** [Recitals 26 and 35, Articles 4, 9, 25 and 32](https://eur-lex.europa.eu/eli/reg/2016/679/oj/eng).
The GDPR binds whoever decides why and how personal data is processed. A
manufacturer that sells an offline sensor and runs no app or cloud generally
processes none of the rider's data itself. One that runs an app, cloud or
event service is a controller for that processing and needs a lawful basis,
any Article 9 condition for health data, minimisation, retention and
security. A rider's switch on the strap does not settle that downstream
processing. A stable device number seen repeatedly can identify a person
when combined with an account or event roster.

## Private mode must hold when it is on

Open-mode riders never meet this section. It matters because a security
claim that silently fails does more damage than no claim.

**Fix before any product offers Private:**

1. **No silent return to open.** [Layer C](radiant-security-compat.md#115-layer-c--the-private-mode-switch)
   is library-only. A temporary private session can revert to open, and a
   failed [entry callback](../radiant/src/profiles/radiant_profile_private.c)
   leaves the state in COMPAT. Build the persistent setting above this API.
   On a private request, stop clear output first, flush pending public
   packets, then start protected output. If keys, storage or channel setup
   fail, stay silent and signal the fault. A timeout, reset or battery change
   must never return the strap to open. Only a fresh local action does.
2. **Both radios together.** The [Heart Rate Service](../radiant/src/ble/radiant_ble_hrs.c)
   lets any peer subscribe with no encryption. In private mode restrict
   notifications to bonded encrypted peers or stop them, including for
   existing subscribers. Promise measurement confidentiality only. Timing
   and descriptors remain visible.

**Needed before selling Private as a cross-brand feature**, and not before:

- **Enrolment across brands.** A unique random secret per sensor,
  out-of-band provisioning, a vendor-independent import format and test
  vectors. A button limits the enrolment window. It cannot authenticate the
  peer in [the six-frame X25519 exchange](radiant-security-compat.md#117-layer-d--adding-a-receiver-to-an-existing-network).
- **Listeners are not owners.** A group member can forge readings and derive
  any command key under the same root. Keep privacy changes, enrolment and
  actuation on local controls or separately authorised commands
  ([dual-radio design, section 4](radiant-dual-radio.md#4-security-model-default)).
  Removing a lost receiver means a new root and re-enrolment.
- **Restart safety.** Exercise the [epoch reservations and join rules](radiant-security.md)
  through battery loss during a write, counter wrap, receiver restart and
  stale recordings.

## Deferred

None of the following is needed for an open product. Take each up only when
a manufacturer commits to lab certification of a private strap.

**Authenticated light networks.** Not planned. Lights use the standard open
ANT+ network.

**Post-quantum on the radio link.** No requirement today.
[ADR 0030](decisions.md#adr-0030) stays as it is: versioned provenance suites
and PQ experiments on two microcontrollers, for future signing agility.
Production uses P-256.

### Measure verified freshness

The default 16-bit tag is acceptable for this threat. A guess succeeds 1 time
in 65,536, and a forged heart-rate sample gains an attacker nothing. Riders
value battery life, easy connection and data quality above encryption.

A lab may ask for more. [NIST SP 800-38B, Appendix A](https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-38b.pdf)
calls for careful analysis below 64 bits. Longer spread tags cost delay and
verified samples. These estimates use [security sections 3.2 and 7.5](radiant-security.md#75-what-a-spread-mac-costs-in-numbers)
at 4 Hz with independent 5% packet loss, where the verified fraction is
`0.95^(2W)`.

| Window W | Tag | Delay to verdict without loss | Verified at 5% loss |
|---|---|---|---|
| 2 | 16 bits | 0.50–0.75 s | 81.5% |
| 4 | 32 bits | 1.00–1.75 s | 66.3% |
| 8 | 64 bits | 2.00–3.75 s | 44.0% |

The ordinary receive path delivers data before verification. A product that
promises verified outputs uses `DROP_UNVER`.

If a 64-bit tag becomes a requirement, compare W=8 with a self-contained
[AES-CCM](https://www.rfc-editor.org/info/rfc3610/) record over two native
frames: four bytes of framing and sequence, four of heart-rate data and an
eight-byte tag. At four frames per second that is two snapshots per second
and `0.95² = 90.25%` complete records under the same loss. It is a size
estimate with no wire allocation. The [link review](radiant-link-review.md#bench-plan-and-decision-criteria)
has the bench plan. The public HR profile does not change.

## Evidence a manufacturer can reuse

For each model and firmware revision, keep the following with the assessment.

| Question | Evidence |
|---|---|
| Does it work with existing equipment out of the box? | Stock sensor to RadiANT display and open RadiANT sensor to stock display. Setup steps (target: none), discovery time, profile fidelity, battery charge. |
| Is the open broadcast a recorded decision? | The completed [risk assessment](eu/risk-assessment.md), the disclosure text as printed, and a capture showing which identifiers are on the air. |
| Does Private hold, where offered? | Simultaneous ANT and BLE captures through first use, switching, failed transitions, timeout, reset, battery change and update. No public readings after Private takes effect. |
| Can the product be supported? | Data-flow diagram, SBOM, update test, support-period record, vulnerability contact and reporting procedure. The [technical file index](eu/technical-file.md) lists each. |

## Follow-ups

Done on 2026-12-18:

- The heart-rate strap preset hides the serial number
  ([`apps/hrm_ble/dual.conf`](../apps/hrm_ble/dual.conf)). The build asserts
  it. On an nRF54L15 DK, 390 s of ANT+ showed serial `0xFFFFFFFF` in every
  page 81 and `0xFFFF` in every page 2, and Bluetooth Device Information had
  no Serial Number. The ANT device number and the Bluetooth identity address
  are still sent, as expected.
- [`scripts/gen_sbom.py`](../scripts/gen_sbom.py) writes an SPDX SBOM for
  releases, starting with 1.4.0.
- The [EU document set](eu/README.md) covers the risk assessment, including
  a strap template, user information, vulnerability handling, the test
  record, the declaration of conformity and the technical file index.

Open:

1. A persistent open or private product setting with a first-boot build
   option, and the two private-mode fixes above. Until then RadiANT straps
   are open only.
2. Revise the strap risk-assessment template once a manufacturer has taken
   the open route to an assessor. It is a draft until then.
3. Check the document set against the harmonised standards for the CRA when
   they are cited in the Official Journal.
