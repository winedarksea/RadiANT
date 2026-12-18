# Technical file index

Checked by: nothing — treat as narrative.

The technical documentation a manufacturer draws up before placing a product
on the market and keeps for market surveillance authorities
([CRA](https://eur-lex.europa.eu/eli/reg/2024/2847/oj/eng) Article 31,
Annex VII). Nobody receives it routinely. An authority can ask for it, so it
has to exist, be complete and be current.

Keep one file per product model. Update it when a firmware release changes
anything it describes. Keep it for 10 years after the product is placed on
the market, or for the support period if that is longer.

Each line below is one Annex VII item. "From RadiANT" is what the project
already provides. "From you" is what only the manufacturer can supply.

| | Annex VII item | From RadiANT | From you | Done |
|---|---|---|---|---|
| 1(a) | Intended purpose | The intended-use paragraph of the [risk-assessment template](risk-assessment.md) | Your product's own description | ☐ |
| 1(b) | Software versions that affect conformity | The RadiANT release tag and its [changelog](../../CHANGELOG.md) | Your firmware version, the RadiANT version and commit it builds on, your build configuration files | ☐ |
| 1(c) | Photographs or drawings: external features, marking, internal layout | None | Photographs of the product, its label and its circuit board | ☐ |
| 1(d) | User information and instructions | [Template](user-information.md) | The completed sheet in each language sold | ☐ |
| 2(a) | Design and development: architecture, how components fit together | [Architecture](../architecture.md), the reference design for your product ([heart rate](../hrm-reference-design.md), [smart trainer](../smart-trainer-reference-design.md), [treadmill](../treadmill-reference-design.md)), [device profiles](../device-profiles.md) | A block diagram and data-flow diagram of your product: sensor, processor, each radio, each physical port, the phone app if any | ☐ |
| 2(b) | Vulnerability handling: SBOM, disclosure policy, contact address, secure distribution of updates | The release [SBOM](sbom.md), [`SECURITY.md`](../../SECURITY.md) for the component | Your SBOM, your published [policy and procedure](vulnerability-handling.md), proof the contact address works, a description of your update path | ☐ |
| 2(c) | Production and monitoring processes, and their validation | The release workflow's pinned inputs, checksums and build attestation, described in [`SECURITY.md`](../../SECURITY.md) | How you build release firmware, who can sign or publish it, how units are programmed and locked in production, how you watch for advisories | ☐ |
| 3 | Cybersecurity risk assessment, and how Annex I Part I applies | [Templates](risk-assessment.md), the [EU review](../radiant-eu-review.md) for the reasoning | The completed, signed assessment | ☐ |
| 4 | Information used to set the support period | None | The [support-period record](vulnerability-handling.md#3-support-period-record) | ☐ |
| 5 | Harmonised standards, common specifications or certification applied. Where none, the solutions adopted | None. RadiANT claims conformity with no standard | The list, or "none applied" with a pointer to items 3 and 6 as the description of the solutions adopted | ☐ |
| 6 | Reports of tests that verify conformity with Annex I Parts I and II | [Compatibility matrix](../compatibility-matrix.md) and [testing](../testing.md) describe how the reference builds are tested | The completed [test record](test-record.md) for a production unit | ☐ |
| 7 | Copy of the EU declaration of conformity | [Template](declaration-of-conformity.md) | The signed declaration | ☐ |
| 8 | SBOM, on a reasoned request from an authority | See 2(b) | See 2(b) | ☐ |

## Product identification

Outside Annex VII, and checked at the same time (Article 13(15) and (16)):

- ☐ A type, batch or serial number on the product, or on the packaging
  where the product is too small.
- ☐ The manufacturer's name or trademark, postal address and a digital
  contact on the product, the packaging or an accompanying document.
- ☐ The support end date, at least month and year, visible at the time of
  purchase (Article 13(19)).

The serial number on the label and the serial number on the radio are
separate things. A product built with `CONFIG_RADIANT_PRODUCT_PRIVACY=y`
sends no serial and still carries one on its label.

## Evidence worth keeping per firmware release

- The build inputs: your configuration files, the RadiANT commit, the SDK
  version.
- The image checksum, and the signature if the image is signed.
- The SBOM of that build and the date it was checked against advisories.
- A short radio capture from a production unit showing which identifiers
  are on the air. It backs the data-minimisation line of the risk
  assessment.
- The test record.

## When to reopen the file

- A firmware release that adds an interface, a setting or stored data.
- A change of radio module, bootloader or update method.
- A reported vulnerability, whatever the outcome.
- Any item in "What breaks a template" in the
  [risk assessment](risk-assessment.md#what-breaks-a-template).
