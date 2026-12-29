# EU document set for RadiANT products

Checked by: `tools/test_gen_sbom.py` for the SBOM generator only. Everything
else here is narrative, and none of it is machine-verified.

Fill-in documents for a manufacturer placing a RadiANT product on the EU
market under the [Cyber Resilience Act](https://eur-lex.europa.eu/eli/reg/2024/2847/oj/eng)
(CRA, Regulation (EU) 2024/2847). They assume the position in the
[EU review](../radiant-eu-review.md): the product ships with open ANT+, and
the manufacturer records why that is a proportionate risk decision.

The manufacturer owns every document it signs. These are starting points
written by engineers. They are not legal advice and they establish no
conformity. Check each against the Official Journal text and the finished
product.

## What is here

| Document | CRA basis | What you do with it |
|---|---|---|
| [Risk assessment](risk-assessment.md) | Article 13(2)–(4), Annex I | Pick the template for your product (bike light, speed or cadence sensor, heart-rate strap), adjust the rows, sign it |
| [User information](user-information.md) | Article 13(18), Annex II | Fill in and ship with the product, on paper or online |
| [Vulnerability handling](vulnerability-handling.md) | Annex I Part II, Articles 13(8) and 14 | Adopt the disclosure policy, the reporting procedure and the support-period record |
| [SBOM](sbom.md) | Annex I Part II(1) | Take the RadiANT release SBOM as input and produce the SBOM of your own build |
| [Test record](test-record.md) | Annex VII(6) | Run the listed checks on a production unit and keep the results |
| [Declaration of conformity](declaration-of-conformity.md) | Article 28, Annexes V and VI | Complete and sign once the rest is done |
| [Technical file index](technical-file.md) | Article 31, Annex VII | The list of everything to keep for 10 years, with where each item comes from |

The technical file index is the one to start from. It lists every other
document here and what RadiANT already supplies for each.

## Use your own signing key

If your product checks a signature before it installs firmware, **sign with a
key that only you hold.** RadiANT's one signed build, the Matter image for the
XIAO nRF54LM20A, uses MCUboot's default ed25519 key, `root-ed25519.pem`. Its
private half is public, so the signature does not show who built an image
([ADR 0027](../decisions.md#adr-0027)). Set
`SB_CONFIG_BOOT_SIGNATURE_KEY_FILE` to your key before the first unit ships:
a board accepts updates only for the key its MCUboot was built with.

## Dates

- **11 September 2026.** Reporting of actively exploited vulnerabilities and
  severe incidents (Article 14) applies. This is the only CRA duty in force
  today, and it covers products already on the market.
- **11 December 2027.** Everything else applies to products placed on the
  market from that day.

## Bike lights: flashing

This is road law, not the CRA. Some markets forbid a flashing light on a
bicycle. One example is Germany:
[StVZO §67](https://www.gesetze-im-internet.de/stvzo_2012/__67.html) says flashing
headlights and tail lights are not permitted, and requires lights of an
approved type. For such a market build the light with
`CONFIG_BIKE_LIGHT_STEADY_ONLY=y` (`LIGHT_STEADY_ONLY=1` on a CH572 or
PB-03F): see the [maker guide](../radiant-light-maker-guide.md#europe). The
option governs this light only: another light in the network that has flash
modes can still be told to flash through it. Patterns a maker adds in code are not
checked. It does not give the approval.

## What this set assumes

- A default-category product: it matches no entry in Annex III or IV. The
  manufacturer assesses conformity itself (Article 32(1), module A in
  Annex VIII). A heart-rate strap may be class I. The
  [strap template](risk-assessment.md#template-c-heart-rate-strap) says what
  changes.
- No internet path, no account and no cloud service. A product with any of
  those needs more than these documents.

## What it leaves out

- **Radio Equipment Directive.** Radio, safety and EMC conformity, and the
  cybersecurity articles 3(3)(d) and (e) that apply through 10 December
  2027. The [EU review](../radiant-eu-review.md#what-the-rules-say) covers
  which products those reach.
- **GDPR.** It binds whoever runs an app, cloud or event service that
  processes riders' data.
- **CE marking, importer and distributor duties.** Articles 19–22 and 30.
- **Rights to third-party technology and brands**, including ANT+
  membership and logos.
