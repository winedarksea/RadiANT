# User information template

Checked by: nothing — treat as narrative.

The information and instructions a product must come with under
[CRA](https://eur-lex.europa.eu/eli/reg/2024/2847/oj/eng) Article 13(18) and
Annex II. Supply it on paper or online, in a language the buyers of each
country can read. Keep it available for 10 years after the product is placed
on the market, or for the support period if that is longer.

Replace every `[bracketed]` entry. Delete nothing: where a section does not
apply, the template says what to write. Numbers in the headings are the
Annex II points. The support period end date (point 7) must also be visible
at the time of purchase (Article 13(19)), so put it on the box or the
product page as well.

---

## Security and support information for [product name]

### 1. Manufacturer

[Company name or registered trademark]
[Postal address]
[Email address or contact form]
[Website]

### 2. Reporting a security problem

Report a suspected vulnerability to [security@example.com]. A person reads
every report. Our disclosure policy is at [URL of the published policy].

### 3. Product

[Product name], model [model number], hardware revision [revision].
The firmware version is shown [where: in the companion app / on the bike
computer's sensor details page / on the label].

### 4. Intended use and security properties

[Product name] is [a bicycle light / a speed and cadence sensor / a
heart-rate strap] for sport and leisure use. It sends
[its data: light mode and battery level / wheel and crank revolutions /
heart rate and beat timing] by radio to compatible displays within a few
metres.

- **Open ANT+.** [Disclosure line from the risk assessment, word for word.]
- **Bluetooth.** [Delete if none.] A phone or watch can connect and read the
  same data. Connections are not encrypted.
- **Identifier.** The product sends a sensor ID so a display can find it
  again. The ID is random for each unit. It is not a serial number and holds
  no information about you.
- **Stored data.** The product stores [no personal data / list].
- **Internet.** The product has no connection to the internet.
- [Heart-rate strap only.] This product is sports equipment. It is not a
  medical device and must not be used for diagnosis or treatment.

### 5. Circumstances that may lead to a security risk

- Anyone within radio range, a few metres, can receive what the product
  sends. [Strap: someone who is often near you could record your heart rate
  over time.]
- [Light only.] A compatible bike computer within range can change the
  light's mode. Press the button at any time to set the light yourself.
  Check the light before riding in the dark.
- Firmware from any source other than [manufacturer] may make the product
  unsafe or unreliable. Install only firmware we publish.
- [Add any product-specific circumstance from the risk assessment.]

### 6. EU declaration of conformity

The full EU declaration of conformity is at [exact URL].

### 7. Support period

We provide security updates for this product, free of charge, until
**[month and year]**. After that date it keeps working, and we no longer fix
security problems in it.

### 8. Instructions

**(a) First use and use during the product's life.** No security set-up is
needed. [Fit the battery and wake the product.] It is ready when
[indication].

**(b) Changes that affect security.** [List settings that change what is
sent or who can connect, or write: The product has no settings that affect
security.]

**(c) Security updates.** [Describe the method: connect by USB and copy the
file we publish / use the companion app / return to a dealer.] We announce
updates at [URL or channel]. [State how the user can confirm the installed
version.]

**(d) End of use.** [Hold the button for N seconds to restore factory
settings before you sell or dispose of the product. / The product stores no
user data or settings, so there is nothing to erase.] Dispose of it as
electronic waste.

**(e) Automatic updates.** The product does not install updates
automatically. [If it does, say how to turn that off.]

**(f) Integration.** Not applicable. The product is not intended to be built
into other products. [A module or component maker replaces this with the
information an integrator needs to meet Annex I.]

### 9. Software bill of materials

[We do not publish the bill of materials. It is available to market
surveillance authorities on request. / It is published at URL.]

---

## Notes for the manufacturer

- Point 4 must agree with the [risk assessment](risk-assessment.md). The
  disclosure line is the same text in both.
- Point 5 lists the accepted risks from the threat table in plain words. A
  risk the assessment accepts and the user is never told about is harder to
  defend than one that is disclosed.
- Bluetooth: the reference Heart Rate Service lets any device connect and
  subscribe with no pairing. Check what your own services require and make
  the Bluetooth line match.
- Point 7: the date comes from the
  [support-period record](vulnerability-handling.md#3-support-period-record).
- Do not describe the product as "secure", "private" or "encrypted" unless
  that holds in every state, including after a reset and a battery change.
