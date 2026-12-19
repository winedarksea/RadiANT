# Selling a small batch of RadiANT devices without paying a test lab

Checked by: nothing — treat as narrative.

Review date 2026-12-18. The example is a battery-powered 2.4 GHz sensor with
one radio, no external cables and no safety function. This is a design and
evidence plan. No particular build, module grant or home site has been cleared
for sale. Check the rules and standards in force for the actual release.

**Decide what you will sell and choose the radio and firmware before laying
out the board.** Ask for the grant, integration manual, test reports and
access to the test modes first. A supplier that shares those
may save more than a cheaper module. Batch size and a “beta” label give no
general relief in either market.

| What you want to ship | Route worth trying | What could stop it |
|---|---|---|
| A finished product in the US | Use a [certified module within its grant](#check-the-radio-before-designing-the-board). Check separately whether the [digital electronics qualify for an exclusion or exemption](#us-digital-electronics). | A different radio mode, unsupported antenna or body-worn use can defeat grant reuse. An extra digital function can defeat an exemption. |
| A non-exempt US digital device with that module | The US responsible party can use a Supplier's Declaration of Conformity (SDoC) with its own or shared [measurement facilities](#us-measurements-and-records). | An unvalidated site, incompatible receiver or gaps in frequency coverage leave the measurements incomplete. |
| A finished product in the EU | The manufacturer can use [internal production control (Module A)](#eu-internal-production-control) for safety and EMC. It can also do so for spectrum and applicable Article 3(3) requirements with full applicable harmonised coverage. | Missing coverage for those latter requirements triggers a notified body route. A module's CE mark alone supplies no such coverage. |
| A development board or a field trial | [Classify the transaction first](#what-can-go-to-a-customer-before-release). Some development kits may be sold to qualifying buyers. | General retail, a finished device or a customer keeping a working trial unit can change the answer. |

**You can avoid outside testing fees if you can obtain the evidence yourself.**
Options include borrowing a suitable facility and reusing applicable results.
Equipment, calibration, standards access and other obligations may still cost
money. A [tinySA Ultra](https://tinysa.org/wiki/pmwiki.php?n=TinySA4.Specification)
is useful for [finding problems at home](#home-measurements-that-are-worth-keeping).
We have no basis for declaring a new finished sensor from those traces alone.

## What can go to a customer before release

Start with what the buyer receives, why they receive it and who controls
its use. Keep the offer, agreement, intended user, serial numbers and
disposition with the project. The two markets have different rules.

### United States

[47 CFR §2.803](https://www.ecfr.gov/current/title-47/section-2.803)
covers marketing, including offers and advertising for sale.
[§2.805](https://www.ecfr.gov/current/title-47/section-2.805) separately
covers operation before authorisation. Permission for one activity does
not imply permission for the other. Imports have [separate conditions](https://www.law.cornell.edu/cfr/text/47/2.1204).

| Activity | Conditions that matter |
|---|---|
| Sell an evaluation kit | Meet the sole-purpose [§2.1 definition](https://www.law.cornell.edu/cfr/text/47/2.1) for component evaluation or end-product software development. Under §2.803(d)(2)(iv), limit sales to product developers, software developers and system integrators. Include the prescribed notice **and** label verbatim. Design the transmitter to meet all relevant technical rules. Establish a lawful basis for operation too. |
| Supply a subassembly to another manufacturer | [§15.101(d)(1) and (e)](https://www.law.cornell.edu/cfr/text/47/15.101) provide narrow routes for further fabrication and qualifying digital subassemblies. Identify the actual integrator and what remains to be built. Address the transmitter separately. A bare board can still be a finished device. |
| Evaluate a pre-production Part 15 device in the field | For §2.805(d), comply with the operating rules, use a listed purpose, apply the required off-site labelling and retrieve or disable units at the end. For example, loan numbered sensors to riders for a defined test and log returns. This provision alone gives no right to sell them. For contained experiments see §2.805(c). |
| Take conditional orders | Follow §2.803(d)(2)(i), including prominent disclosures, ownership and 60-month records. No end-user delivery before authorisation. For SDoC, even transfer to other entities under this route must wait. Certification has separate, limited pre-sale logistics provisions. |
| Make up to five for personal use | [§15.23](https://www.law.cornell.edu/cfr/text/47/15.23) requires personal use, no marketing and no construction from a kit. Zero of those five may be marketed under this exception. |

The [§15.103(c) test-equipment exemption](https://www.law.cornell.edu/cfr/text/47/15.103)
concerns what the instrument does exclusively in industrial, commercial or
medical testing. A sensor **being tested** does not qualify on that basis.

### European Union

Under the [Radio Equipment Directive (RED), Articles 2, 6 and 10](https://eur-lex.europa.eu/legal-content/EN/TXT/?uri=CELEX:02014L0053-20260530),
commercial supply can include giving a unit away. A first sale to a business
can count. An [online offer targeting EU end users](https://eur-lex.europa.eu/eli/reg/2019/1020/oj/eng)
can already count as making equipment available (Regulation 2019/1020,
Article 6). Do not copy the US conditional-order approach into an EU shop.

- **Custom evaluation kit.** RED Article 1(2) and Annex I point 4 exclude
  custom-built kits for professionals solely for R&D at R&D facilities.
  The Commission's [RED Guide](https://ec.europa.eu/docsroom/documents/33162)
  §1.7.3.6 describes a specific customer or joint project. Keep its design
  brief and use restrictions. A stock board sold repeatedly to developers
  or a consumer assembly kit generally falls outside this exclusion. Check
  other applicable legislation and spectrum rules separately.
- **Genuine validation.** The [Blue Guide §2.3](https://eur-lex.europa.eu/legal-content/EN/TXT/?uri=CELEX:52022XC0629(04))
  distinguishes transfer for testing or validation while still in manufacture
  from placing completed units on the market. Define the unfinished work,
  test protocol, custody and return. Check national permission to transmit
  before field use (RED Guide, footnote 16). Calling a retail shipment a
  trial or retaining title alone does not establish this case.
- **Demonstration.** RED Article 9(2) allows display at fairs and similar
  events with a visible notice restricting supply and use until compliant.
  Demonstration also requires the Member State's measures against interference,
  electromagnetic disturbance and health or safety risks.

**Example.** A company commissions a custom sensor board to develop receiver
software in its R&D facility. Assess the two kit routes independently. If the
next batch is 20 finished sensors for riders to keep, use the finished-product
routes below, even if every rider agrees to send bug reports.

## Check the radio before designing the board

For the US Part 15 transmitters here, [§15.201](https://www.law.cornell.edu/cfr/text/47/15.201)
normally requires certification. A suitable [§15.212 modular approval](https://www.law.cornell.edu/cfr/text/47/15.212)
can avoid a fresh transmitter application. A development board, a chip and a
module with a valid modular grant are different purchases.

1. Match the exact part, revision and FCC ID to the [FCC authorisation
   records](https://www.fcc.gov/oet/ea/fccid), grant notes, exhibits and
   integration instructions. Check whether approval is limited to specific
   hosts or installations. Verify the grant remains usable.
2. Compare antenna type and gain, layout and keep-out, supply, shielding,
   enclosure, simultaneous transmitters and RF exposure in final use. A
   separation condition that works on a bench may rule out a wearable.
3. Compare **every enabled mode**, frequencies, data rate, modulation,
   power, packet timing and update paths. Save the build hash and settings.
   [§2.1043(a)](https://www.law.cornell.edu/cfr/text/47/2.1043) allows software
   changes without further filing where they do not affect RF emissions.
   [RadiANT's BLE modulation experiment](radiant-link-review.md#use-the-module-inside-what-was-tested)
   changes the packet format relative to BLE. Matching the PHY setting or
   passing a bandwidth check alone cannot establish unchanged emissions.
   Prefer a module with a documented matching proprietary mode. If uncertain,
   take the exact differences to the grantee before relying on the grant.
   Change the design or obtain the necessary authorisation if outside it.
4. For Europe, request the EU declaration **and underlying reports**, including
   the antenna, test firmware and operating configurations. Record which
   results [apply to the finished product](#reusing-module-results). Ask for
   permission to retain the evidence and, separately, to publish any shared
   data. A supplier's US grant cannot answer this question.

**Check the 1 mW US exposure exemption.** For a single RF source,
[§1.1307(b)(3)(i)(A)](https://www.law.cornell.edu/cfr/text/47/1.1307)
allows exemption from routine RF exposure evaluation at any separation if
available maximum time-averaged power is at most 1 mW. Document the worst
permitted operating mode and tolerances. A nominal 0 dBm setting alone is
insufficient. For multiple sources see (b)(3)(ii). Exposure limits, grant
conditions and transmitter certification still apply.

If the business can sell an **unchanged, already compliant finished device**
with a separate accessory, first consider acting as a distributor. Keep its
identity, instructions and approved configuration intact. Check importer and
distributor duties. Own-brand sales, modified firmware or integration into a
new product need fresh analysis under RED Articles 12–14 and
[FCC §2.909](https://www.law.cornell.edu/cfr/text/47/2.909) and
[§2.924](https://www.law.cornell.edu/cfr/text/47/2.924).

## US digital electronics

Consider each function of the finished design. Keep a short written case
against the actual hardware, firmware, mounting, manual and sales page.

- [§15.3(k)](https://www.law.cornell.edu/cfr/text/47/15.3) excludes digital
  logic solely enabling radio operation with no additional functions.
  A separate sensor calculation, logging or LED controller needs scrutiny.
  We have no FCC determination that taking a sensor reading qualifies.
- [§15.103(a), (i) and (j)](https://www.law.cornell.edu/cfr/text/47/15.103)
  cover exclusive transportation-vehicle use, mixed functions and Covered
  List restrictions. A road-bike-only wheel sensor is a candidate by analogy.
  We found no FCC ruling specifically accepting bicycles. A trainer mode
  undermines exclusivity. The [product grades](radiant-fcc-exemptions.md)
  are engineering judgements. Ask the [FCC Knowledge Database (KDB)](https://apps.fcc.gov/kdb/)
  about a borderline case or plan for SDoC.
- A supported exemption can eliminate the digital test and SDoC. Preserve
  transmitter compliance, integration and labelling, and the obligations under
  [§15.5](https://www.law.cornell.edu/cfr/text/47/15.5) and
  [§15.29](https://www.law.cornell.edu/cfr/text/47/15.29) concerning interference
  and inspection. Otherwise check [§15.101](https://www.law.cornell.edu/cfr/text/47/15.101)
  for the applicable authorisation route.

**Design out a test where practical.** A replaceable cell with no provision
for AC-connected operation avoids AC line conducted measurements under
[§15.107(d)](https://www.law.cornell.edu/cfr/text/47/15.107) and
[§15.207(c)](https://www.law.cornell.edu/cfr/text/47/15.207). Operation while
charging, an AC adapter or indirect power through a mains-connected host can
bring them back. Record the power paths, including service and USB modes.

## US measurements and records

[§2.906](https://www.ecfr.gov/current/title-47/section-2.906) permits the US
[responsible party](https://www.law.cornell.edu/cfr/text/47/2.909) to perform
SDoC measurements. No routine FCC filing or accredited test lab is needed for
that procedure. Screen both equipment producer and measurement facility for
the restrictions in §2.906(a) and (d). New FCC certification has different
[accreditation requirements](https://www.law.cornell.edu/cfr/text/47/2.948).

### How far to scan

Suppose the highest frequency generated or used anywhere in the product is
**2.480 GHz**. Verify this against actual clocks, synthesisers, tuning ranges
and modes. Use [§15.33](https://www.law.cornell.edu/cfr/text/47/15.33) and
[§2.947(f)](https://www.law.cornell.edu/cfr/text/47/2.947) together.

| Question | Upper frequency in this example | Basis |
|---|---|---|
| What if the only electronics were digital and topped out at 64 MHz? | 1 GHz (2 GHz for 128 MHz) | §15.33(b)(1). A clock-only calculation misses the radio in a composite host. |
| What range applies to the unintentional portion of this composite and the recommended certified-module host investigation? | **12.4 GHz** | §15.33(b)(1) uses the fifth harmonic above 1 GHz, capped at 40 GHz. Include the transmitter frequency. |
| What range applies to the intentional transmitter investigation? | **24.8 GHz** | §15.33(a)(1) and (5) use the higher applicable range, here the tenth harmonic. Check what the module grant and report already cover. |

The older [KDB 896810 D02 FAQ, Q10](https://www.kiel.re.kr/image/download/fcc_sdoc_faq.pdf#page=4)
gives a **24 GHz** overall example at 2.4 GHz and distinguishes the two
portions. For the narrower question of installing an already certified module,
[KDB 996369 D04 v02 §§3.1–3.2 and note 6](https://studylib.net/doc/25429011/996369-d04-module-integration-guide)
specifically recommends a composite investigation using §15.33(b) as its
minimum, with transmitter frequencies included. The [FCC also explains grant
reuse](https://docs.fcc.gov/public/attachments/FCC-25-71A1.pdf) for compliant
integration. Check both document numbers in the [FCC KDB](https://apps.fcc.gov/kdb/)
for revisions. These links to the guidance texts are copies.

A qualifying installation need not repeat the entire transmitter certification.
Exercise the finished system with the radios operating together where designed
to do so. Look for mixing, enclosure effects and new host emissions. Apply
each part's own limits and the composite rule. Do not compare the wanted
carrier to a digital Class B limit or assume every signal above 6 GHz came
from the module. If the grant, integration instructions or operating modes
leave a gap, identify it explicitly and resolve it with the grantee or FCC.

### What a shared site must provide

- **Method.** [§15.31(a)(4), (b) and (d)](https://www.law.cornell.edu/cfr/text/47/15.31)
  point to [ANSI C63.4-2014](https://law.resource.org/pub/us/cfr/ibr/inc/ieee/ieee.c63.4.2014.pdf)
  with [FCC exclusions](https://www.law.cornell.edu/cfr/text/47/15.38).
  Read the incorporated edition and the exceptions for the selected limits.
  Clauses 8.3.1 and 8.3.2 distinguish exploration and
  final measurements. Below 1 GHz the final investigation covers the full
  required range, with azimuth, antenna height (1–4 m) and both polarisations
  varied. Re-maximise at the final site. Follow the separate method above
  1 GHz. Include worst operating modes, cables and accessories under §15.31.
  For multiple accessory ports, §15.31(i) allows representative accessories
  with one of each port type exercised, saving a test of every combination.
- **Site.** An open-area site needs more than a metal plane. For methods
  requiring a validated site, [§2.948(d)](https://www.ecfr.gov/current/title-47/section-2.948)
  specifies C63.4-2014 §5.4.4 or C63.4a-2017 for 30 MHz–1 GHz,
  C63.25.1-2018 for 1–18 GHz and a separate provision above 18 GHz.
  Revalidate at intervals of at most three years. Check the actual distance,
  test volume, frequency coverage and dates. Keep the §2.948(b) description,
  including photos, dimensioned layout, equipment, calibration and site
  attenuation plot. An independent lab that performed the tests may hold
  the description under (b)(3)(i).
- **Receiver.** [§15.35](https://www.law.cornell.edu/cfr/text/47/15.35)
  generally permits CISPR quasi-peak or **peak at the same bandwidth** through
  1 GHz. This can save a quasi-peak receiver if the peak results meet the
  limits. A peak over the limit warrants quasi-peak follow-up. Above 1 GHz
  the default is average with at least 1 MHz resolution bandwidth (RBW)
  and a separate peak ceiling 20 dB higher. Account for pulses and retain
  the averaging method where applicable.
- **Distance and limits.** For [§15.109(a), (c) Class B](https://www.law.cornell.edu/cfr/text/47/15.109)
  use 3 m where practicable. The tighter limit applies at a boundary.
  §15.31(f)(1) permits other distances at or above 30 MHz subject to
  near-field and detectability conditions, with 20 dB/decade extrapolation.
  A 1 m trace alone cannot establish those conditions.

| Frequency | Class B at 3 m | Approximate field |
|---|---:|---:|
| 30–88 MHz | 100 µV/m | 40.0 dBµV/m |
| 88–216 MHz | 150 µV/m | 43.5 dBµV/m |
| 216–960 MHz | 200 µV/m | 46.0 dBµV/m |
| Above 960 MHz | 500 µV/m | 54.0 dBµV/m |

**An alternative method is worth developing.** Under §15.31(b) demonstrate
compatible results. [§2.947(a) and (g)](https://www.law.cornell.edu/cfr/text/47/2.947)
require an acceptable procedure and adequate data for each technical
requirement, or an FCC-acceptable justification for omitted data. Check for
specific mandates such as the §15.31(a)(4) note for §15.109(g)(2). Send the
actual method, paired comparisons, uncertainty and missed-signal analysis
to the KDB if relying on an unusual approach. A list of deviations or a
generic reply supplies no evidence of equivalence.

### What the US responsible party keeps

Use [§2.938(a)–(f)](https://www.ecfr.gov/current/title-47/section-2.938)
as the checklist. Keep the design and changes, production controls, results,
test dates, tester, methods and instruments, unit and support equipment IDs,
cable types, lengths and arrangements, modifications and all compliance data.
Include at least two detailed setup drawings or photos documenting the highest
radiated and, where applicable, line-conducted emissions. Obtain the tester's
and responsible official's signatures. Include the signed §2.938(b)(2)
Covered List certification as of first importation or marketing, and check
the effective wording at release. Retain SDoC records for two years after
marketing permanently ends, longer for a pending notified proceeding.

Supply the [§2.1077 compliance information](https://www.law.cornell.edu/cfr/text/47/2.1077)
and retain a copy. Check product identification, the external module reference
when required (for example, “Contains FCC ID” plus the actual ID), and applicable
[§15.19 labelling](https://www.law.cornell.edu/cfr/text/47/15.19),
[§15.21 warnings](https://www.law.cornell.edu/cfr/text/47/15.21) and
[§15.105 user information](https://www.law.cornell.edu/cfr/text/47/15.105).
The FCC may [request evidence or samples](https://www.law.cornell.edu/cfr/text/47/2.945).

**One representative unit can cover an identical run.** Under §2.906(b)
and [§2.908](https://www.law.cornell.edu/cfr/text/47/2.908), ordinary production
variation is allowed. Keep a controlled bill of materials, firmware and
production check. Reassess a new regulator, PCB, radio setting or enclosure
before extending the result to it.

## EU internal production control

[RED Articles 16–17 and Annex II](https://eur-lex.europa.eu/legal-content/EN/TXT/?uri=CELEX:02014L0053-20260530)
let the manufacturer perform its own conformity assessment without hiring a
lab or notified body in the following cases.

| Essential requirement | When can the manufacturer choose Module A? |
|---|---|
| Article 3(1)(a) health, safety and RF exposure, and 3(1)(b) EMC | Always available under Article 17(2). Alternative technical evidence is allowed. The manufacturer must demonstrate conformity for anything lacking a presumption. |
| Article 3(2) spectrum and each applicable Article 3(3) requirement, including cybersecurity where triggered | Apply the relevant standards cited in the Official Journal in full for the applicable requirements, taking account of restrictions. Where unavailable, unused or only partly applied, use a notified body for those requirements under Annex III (EU-type examination then internal production control) or IV (full quality assurance). |

Check the [Commission's RED standards list and underlying Journal decisions](https://single-market-economy.ec.europa.eu/single-market/goods/european-standards/harmonised-standards/radio-equipment_en)
for scope, editions, restrictions and withdrawal dates at release. A justified
inapplicable clause differs from an applicable test you skipped. Assess all
intended operating conditions and possible configurations, plus reasonably
foreseeable conditions for safety. RED governs the radio product's assessment
and file, even though Article 3(1)(b) draws its protection objectives from
[EMC Directive Annex I](https://eur-lex.europa.eu/eli/dir/2014/30/oj/eng).

### Reusing module results

The [RED Guide §2.8(b)](https://ec.europa.eu/docsroom/documents/33162)
allows reuse of relevant component assessments. **Map each result to the
finished product.** A good report may save repeat work. Neither conducted
nor radiated results transfer automatically.

| Report covers | Compare with the shipping unit | If different or missing |
|---|---|---|
| Power, power density, occupied bandwidth, out-of-band emissions | Radio revision, supply, firmware, modulation, payloads, timing, channel plan, antenna gain | Obtain matching data or run the affected tests. A BLE report may omit the actual RadiANT mode. |
| Transmitter and receiver spurious emissions | Test board, antenna, enclosure, PCB return paths, clocks, converters and attached leads | Identify any uncovered cabinet or antenna radiation. Measure the finished configuration where existing data cannot show coverage. |
| Receiver blocking and performance | Receiver category, packet format, sensitivity, data rate, channel and performance metric | Demonstrate the applicable blocking criterion with the actual receive mode. A quiet emissions plot says nothing about blocking. |
| EMC, safety and exposure | Ports, housing, touch points, placement on a person, simultaneous modes and fault behaviour | Assess the new risks and test unresolved ones. Keep the rationale for each reuse decision. |

For every row retain the report ID and page, standard and clause, original
configuration, differences, reasoning, new data and reviewer. If an applicable
spectrum clause remains uncovered, complete it or change assessment route.

### Emissions in the EU

For wideband 2.4 GHz equipment within its scope, use
[ETSI EN 300 328 V2.2.2](https://www.etsi.org/deliver/etsi_en/300300_300399/300328/02.02.02_60/en_300328v020202p.pdf).
Determine the equipment type under §4.2 first. A fixed-channel RadiANT mode
should be checked against the non-frequency-hopping (non-FHSS) requirements
even if the chip also supports hopping. Do not infer scope from band alone.

**A real design saving.** For non-FHSS operation, §§4.3.2.4–6 give exclusions
below **10 dBm e.i.r.p.** for duty cycle and transmission timing, medium
utilisation and adaptivity as applicable. Set a maximum that includes antenna
gain and production spread, verify it and prevent higher settings in shipping
firmware. At exactly 10 dBm the low-power exclusion ends. The other applicable
requirements, including power density, bandwidth, unwanted emissions and
receiver blocking, remain. Use Annex A to inventory them.

For integral antennas, tables 12–13 give these non-FHSS spurious limits.
Use the defined spurious domain for transmit, with separate out-of-band tests.

| State | Frequency | Radiated power limit |
|---|---|---|
| Receive only | 30 MHz–1 GHz | −57 dBm ERP in 100 kHz |
| Receive only | 1–12.75 GHz | −47 dBm EIRP in 1 MHz |
| Transmit | 47–74, 87.5–118, 174–230 and 470–694 MHz | −54 dBm ERP in 100 kHz |
| Transmit | Other bands from 30 MHz to 1 GHz | −36 dBm ERP in 100 kHz |
| Transmit | 1–12.75 GHz within the spurious domain | −30 dBm EIRP in 1 MHz |

**Plan the whole search.** Clauses 5.4.9 and 5.4.10 call for transmitter
and receive-only investigations. For non-FHSS, cover the lowest and highest
operating channels and the specified worst-case transmit settings. Provide
test firmware that holds those states and document equivalence to production.

1. Search the applicable spectrum across **30 MHz–1 GHz and 1–12.75 GHz**.
   Harmonics near 7.4, 9.9 and 12.4 GHz are useful clues. A three-window
   search misses other spurs. Signals can also come from the host.
2. Use the prescribed peak/max-hold pre-scan. RBW/video bandwidth pairs are
   100/300 kHz and 1/3 MHz respectively. Observe the point counts, filter
   shape and dwell, especially for infrequent bursts. Aim for a noise floor
   at least 12 dB below the limits. Individually measure candidates at or
   above the limit or within 6 dB below it using the specified time-domain
   RMS procedure. That 6 dB selects candidates for follow-up.
3. For radiated tests use §§5.4.9.2.2 and 5.4.10.2.2 with Annexes B and C.
   Account for site, orientations, maximisation, calibration and substitution.
   **Annex C.4 offers a useful shared-site option.** With fixed measurement
   antennas and reproducible unit placement, verified site calibration
   corrections can replace individual substitution measurements. Save the
   geometry and verified corrections for that setup. A relative fixture
   alone cannot give absolute radiated power.

A borrowed 13 GHz analyser and horn can contribute. Check the rest of the
chain, site and procedures across **both** bands. A US field-strength plot
converted to free-space power cannot on its own establish an ETSI result.
Share the fixture, configuration control and raw data wherever compatible,
and evaluate each method separately.

### The immunity assessment

For a cable-free portable sensor, start with
[EN 301 489-1 V2.2.3](https://www.etsi.org/deliver/etsi_en/301400_301499/30148901/02.02.03_60/en_30148901v020203p.pdf)
and [EN 301 489-17 V3.3.1](https://www.etsi.org/deliver/etsi_en/301400_301499/30148917/03.03.01_60/en_30148917v030301p.pdf).
Use the port tables in clause 7 and document exclusions. Revisit them for
charging, external signal leads, vehicle power, mains or ancillary equipment.
Part 17's scope and emissions table exclude the radio enclosure emission
test despite the wording of its change history. Keep the spectrum evidence
above and separately assess any host disturbance risks under 3(1)(b).

| Phenomenon | Useful reference conditions from these editions |
|---|---|
| Electrostatic discharge (ESD) | Part 1 §9.3 references EN 61000-4-2, with ±4 kV contact and ±8 kV air, as applicable. Include exposed surfaces and required indirect discharges. Check transient criterion B, recovery, stored data and unintended transmission in standby or receive. |
| Radiated RF immunity | Part 1 §9.2 references EN 61000-4-3, 3 V/m, normally 80% AM at 1 kHz, 80–6000 MHz. For this band Part 17 §4.3.2 excludes 2280–2603.5 MHz. Observe continuous criterion A and the relevant link performance throughout. |

**Why objective criteria matter.** [Decision (EU) 2025/893, recital 7 and
entry 169](https://eur-lex.europa.eu/eli/dec_impl/2025/893/oj/eng) explains
the restrictions on Part 17. It omits emissions below 9 kHz and uses subjective
performance criteria. There is no presumption for that omitted parameter,
and applying clause 6 gives no presumption under Article 3(1)(b). Module A
remains available. Address both points explicitly in the assessment.

For a wheel sensor, drive a known pulse sequence and capture the reference,
received counts, timestamps, resets and settings before, during and after
exposure. Set acceptable packet loss, maximum stale time, recovery time and
count error **before** running the test. Justify each against intended use.
Part 17 clause 6 uses a 10% packet or frame error threshold where supported
and a functional test otherwise. A receiver holding a stale speed indefinitely
could hide a failed sensor. Check for unintended transmissions too.

Describe ESD protection, return paths, enclosure seams and recovery design.
A phone or router nearby can expose a bug, particularly in-band. It cannot
demonstrate a calibrated swept field. If using alternative EMC evidence,
explain how it covers the expected disturbances, what remains uncertain and
why performance is acceptable. Obtain stronger evidence for unresolved risks.
A safety-related light, actuator, medical product or mains-powered device
needs a separate assessment beyond this example.

### Before EU supply

- Assess Article 3(1)(a) including battery hazards and RF exposure even at
  low voltage. Check [cybersecurity scope](radiant-eu-review.md#what-the-rules-say)
  for the actual functions and date, including indirect internet connectivity
  and wearables processing personal, location or traffic data. Check any
  other applicable Article 3 requirements, including common charging rules.
- Under RED Articles 10 and 21 and Annexes II and V, retain the risk analysis,
  design and manufacturing details, firmware versions, instructions, standards
  and clauses applied, alternative solutions, calculations, reports, declaration
  and production controls. Maintain conformity across changes. Keep the file
  and declaration for ten years after placing the equipment on the market.
- Complete CE marking, traceability, contact details, applicable language
  versions, frequency bands, maximum RF power and restrictions. Supply the
  full declaration or RED Annex VII simplified declaration with the exact
  address of the full text. The [repository template](eu/declaration-of-conformity.md)
  includes Cyber Resilience Act wording. Its CRA-only short form cannot
  serve as the RED declaration.
- Check the EU-based economic operator requirement in [Regulation 2019/1020,
  Article 4](https://eur-lex.europa.eu/eli/reg/2019/1020/oj/eng) and separately
  assess RoHS, WEEE, battery, product safety and other applicable duties
  and fees. This review covers only the radio and EMC routes in detail.

## Home measurements that are worth keeping

Use [the spectrum test builds](../radiant/samples/spectrum_tx/README.md)
and [`tools/tinysa_compare.py`](../tools/tinysa_compare.py) for the BLE
comparison. For a finished product also compare the same radio on its
reference board and inside the production enclosure. Keep each run repeatable.

1. **Define the run.** Record the unit, build, battery, channel, payload,
   event interval, power and operating state. Include receive, sleep/wake,
   highest traffic, and switching loads at several duty cycles. Photograph
   the geometry, with distance, height, orientation, cables and antenna.
2. **Check the chain.** Save a terminated-input trace, a known source check
   and an ambient sweep with the device off. Record RBW, detector, sweep
   points, dwell, attenuation, preamp, filters and instrument firmware.
   Check for overload by varying attenuation and comparing corrected levels.
   Protect the input from the carrier. A filter only helps inside its known
   passband. Repeat the reference check at the end.
3. **Search and repeat.** Sweep overlapping segments, long enough to
   catch intermittent signals. Rotate the device, vary height and use both
   polarisations. Hold everything else constant when changing one design
   feature. Repeat peaks with another span or instrument to check images.
   Mark masked, overloaded, uncalibrated and unsearched regions explicitly.
   A quiet trace with insufficient sensitivity is inconclusive.
4. **Investigate changes.** Use a close probe to locate a source, then
   repeat at the original distance. Save raw traces including the baseline,
   settings and photos for each revision. Never subtract an ambient trace
   to manufacture a clean result. Recheck suspect bands at a quieter site.

### From receiver power to a field estimate

For a matched 50 Ω input, with uncorrected readings and consistent reference
planes, use the following engineering calculation at each frequency.

```text
input dBµV  = input dBm + 106.99
field dBµV/m = input dBµV + antenna factor dB/m
               + cable and filter loss dB − external preamp gain dB
```

For example, −88 dBm at 900 MHz with a 27 dB/m antenna factor, 2 dB loss
and no preamp gives **48 dBµV/m**, about 2 dB above the 3 m Class B reference.
This hypothetical result merits investigation. Use measured corrections
at the actual frequency. Do not double-count instrument gain, substitute
an ideal dipole for calibration or report field strength from a near-field
probe. Convert the measured floor by the same path.

| Tempting shortcut | What it misses |
|---|---|
| Add 6 dB for grass, or declare with 6 dB to spare | Reflections can cancel as well as reinforce. A metal plane alone does not validate a site. No fixed allowance covers a null, overload or missing band. |
| Use 300 kHz peak instead of CISPR 120 kHz, or compare 850 kHz peak with a 1 MHz average limit | Filter shape, detector response and burst timing matter. Neither is the specified substitution. The [Ultra specifications](https://tinysa.org/wiki/pmwiki.php?n=TinySA4.Specification) list filters up to 850 kHz and give sensitivity examples at 30 MHz. Measure sensitivity across the actual band. |
| Use a 1 m sweep and subtract 9.54 dB automatically | The inverse-distance calculation assumes conditions that the close setup may violate. Keep the raw distance and use it for comparison. |
| Call the unobserved spectrum clean | The original Ultra's approximately 6 GHz reach leaves gaps for both examples. Max hold cannot recover a burst the sweep missed. |

### A shared facility for makers

For the example above, a community site covering **30 MHz–12.75 GHz** could
serve both the US certified-module host investigation and the EU spurious
search with different procedures. It would still need suitable equipment
for the other tests. Start with one frequency band and publish its limitations.

**First milestone for a shared open-area site.** For 30 MHz–1 GHz under
[C63.4-2014 §§5.4.1–5.4.4 and Annex D](https://law.resource.org/pub/us/cfr/ibr/inc/ieee/ieee.c63.4.2014.pdf#page=46),
lay out the clear area and conductive plane from Figure 5 for the chosen
distance. The standard discourages discontinuities over 3 cm, including
gaps between electrical bonds. With the mast and turntable in place, measure
normalised site attenuation in both polarisations and compare with the ideal
values. The site criterion is ±4 dB. That tolerance applies to the site
validation, never as a correction to a product reading. Confirm validation
in the first year for new or changed sites. A separate validation applies
above 1 GHz under §2.948(d).

**Then build the open measurement workflow.**

1. **Make the site reproducible.** Version the layout, test volume, antenna
   positions, correction tables, calibration records and validation results
   by band. Use a repeatable source to check drift each session. A drift
   check supplements formal site validation.
2. **Measure what the cheap setup misses.** Run the same units and modes
   at the home setup and a suitable reference site. Include steady tones,
   bursts, broadband noise and a switching driver. Remove and reposition
   between runs. Publish disagreement by band, worst under-reading, missed
   peaks and repeatability. Reserve other units for independent checks.
3. **Budget uncertainty.** Include receiver response, antenna calibration,
   cable loss, gain, mismatch, site, positioning and repeatability. State
   the decision rule and applicable standard. Investigate disagreement
   before relying on the method. No universal margin fixes unknown errors.
4. **Automate the paperwork.** Extend the existing comparison workflow to
   save raw data and hashes, correction sources and validity ranges, operator,
   settings, photos, uncertainty, margins and a coverage map by mode and band.
   Reject extrapolation beyond calibration data, stale calibration and missing inputs.
   Have software flag gaps and draft reports for review. Keep measured values
   distinct from predictions and human conclusions.

### Release worksheet

Copy this table for each hardware and firmware combination. Example entries
are illustrative, with no measured results. For each open item record who
will resolve it and the evidence needed before relying on that route.

| Decision | Example entry for a replaceable-cell wheel sensor | Evidence to attach |
|---|---|---|
| Customer and use | 20 riders keep the units. Treat as retail. | Offer, manual, markets, traceable batch and build ID |
| US transmitter | Proprietary frames on a BLE-capable module. Grant coverage open. | FCC ID, grant notes, mode comparison, antennas, exposure, integration checks |
| US digital | Also advertised for indoor trainers. Plan for Class B SDoC. | Function analysis, US responsible party, facility record, signed report and user information |
| EU spectrum | Confirm non-FHSS scope and actual maximum EIRP. | Clause-by-clause report mapping, uncovered tests, final host results and assessment route |
| EU EMC and safety | Wheel counts and stale readings monitored. | Risk analysis, acceptance criteria, test logs, exposure and battery assessment |
| Other release duties | Determine applicable cyber and market obligations. | Applicable acts, declarations, labels, instructions, economic operators, production checks and change log |

With only the example entries, **hold retail release**. A clear record of
which requirement lacks evidence lets a maker seek just the missing capability,
borrow it, redesign around it or limit the activity to a genuine development
route that meets its own conditions.
