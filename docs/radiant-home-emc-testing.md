# Declaring a RadiANT product from home measurements

Checked by: nothing — treat as narrative.

Product review, written 2026-12-18 against `43c4c280`. It asks whether a small
maker can declare a RadiANT product's EMC, in the US and the EU, from a
[tinySA Ultra](https://tinysa.org/wiki/) and an open-air setup, and pay no lab
at all. The rule texts below were read in the sources linked. ANSI C63.4 is
sold by IEEE and was not read. This review cannot establish compliance and is
not legal advice.

**The short answer:**

| Part | Home measurements enough? |
|---|---|
| US, the radio | **No.** It [must be certified](https://www.law.cornell.edu/cfr/text/47/15.201). Use a module that has a grant |
| US, the other electronics (Part 15 Subpart B) | **First try an [exemption](radiant-fcc-exemptions.md).** If none applies, a self-tested SDoC is legal and needs no accredited lab. But the rules expect ANSI C63.4 on a validated site, and the FCC's FAQ has the finished product searched to about 24 GHz. An open-air tinySA setup is neither. [Closing the gaps](#us-closing-the-gaps) makes it defensible. We grade it **Arguable**|
| EU, EMC (RED Article 3(1)(b)) | **Yes.** Self-declaration under Module A is always allowed for EMC, and harmonised standards are voluntary. Your own measurements plus a written assessment are a documented route. For a battery-only product, the harmonised immunity tests are only ESD and an RF field, so the [immunity assessment](#the-immunity-assessment) is short |
| EU, the radio (Article 3(2)) | **Not with the tinySA alone.** The harmonised standards measure the finished product's emissions in EN 300 328, a radio standard, up to 12.75 GHz. Article 3(2) needs a notified body unless that standard is applied in full. The tinySA Ultra reaches about 6 GHz. Leaning on the module's report above that is **Arguable**. A rented analyser and horn for 6-12.75 GHz [close the gap](#emissions-in-the-eu) with no lab |
| EU, cybersecurity, safety, RF exposure | Not covered here. See [what this leaves out](#what-this-leaves-out) |

Products that are AC-powered, safety-related or medical are outside this
review. See [which products suit this route](#which-products-suit-this-route).

## Who may do the testing

**US.** Testing for a Supplier's Declaration of Conformity (SDoC) needs no
accredited lab:

- [§2.948(a)](https://www.law.cornell.edu/cfr/text/47/2.948) requires an
  accredited lab only for "equipment authorized under the certification
  procedure".
- The FCC's [2017 order](https://docs.fcc.gov/public/attachments/FCC-17-93A1.pdf)
  (FCC 17-93, paragraph 11) says: "We adopt our proposal to permit testing under
  the SDoC process to be performed by laboratories that have not obtained
  accreditation."
- The FCC's SDoC FAQ (KDB 896810 D02, question 3, as quoted in
  [radiant-fcc-exemptions.md](radiant-fcc-exemptions.md#when-no-exemption-applies))
  agrees: "it is not necessary to have testing performed at an accredited
  testing laboratory."
- [§2.938(b)(1)(ii)](https://www.law.cornell.edu/cfr/text/47/2.938) lets the
  test record name "the test laboratory, company, or individual performing the
  testing".
- **The FCC can ask to see the testing.** Paragraph 8 of the order says "we can
  demand for review the testing upon which self-certification relies".

**EU.** The [RED](https://eur-lex.europa.eu/legal-content/EN/TXT/?uri=CELEX:32014L0053),
Article 17(2), lets the manufacturer use "internal production control set out
in Annex II" (Module A) for every essential requirement in Article 3(1). That
includes 3(1)(b), EMC. No notified body is involved. The Commission's
[RED Guide](https://ec.europa.eu/docsroom/documents/33162) (October 2026
edition, section 2.8(b)) says: "for the essential requirements set out in
Article 3.1.a, 3.1.b and 3.4 of the RED, the possibility to demonstrate
conformity with these essential requirements by means other than using the
harmonised standards is not linked to the involvement of a notified body,
because the manufacturer has always the discretion to use Module A". The
manufacturer "may seek the assistance of a third party (e.g. laboratory)", but
does not have to.

## US: what a self-tested SDoC must meet

Quoted from the Cornell LII copy of 47 CFR.

- **The procedure.** [§15.31(a)(4)](https://www.law.cornell.edu/cfr/text/47/15.31):
  "Unintentional radiators are to be measured for compliance using ... ANSI
  C63.4-2014".
- **Another procedure is allowed, with a duty attached.** §15.31(b): parties
  "are urged to use these measurement procedures. Any party using other
  procedures should ensure that such other procedures can be relied on to
  produce measurement results compatible with the FCC measurement procedures."
  The procedure and the equipment list are kept with the SDoC data.
  [§2.947(a)(3)](https://www.law.cornell.edu/cfr/text/47/2.947): "Any
  measurement procedure acceptable to the Commission may be used".
- **The site.** §15.31(d): "to the extent possible, on an open area test site.
  Test sites other than open area test sites may be employed if they are
  properly calibrated so that the measurement results correspond to what would
  be obtained from an open area test site."
- **The facility record.** [§2.948(b)](https://www.law.cornell.edu/cfr/text/47/2.948)
  requires anyone measuring for an SDoC to "compile a description of the
  measurement facilities employed". The responsible party keeps it and gives it
  to the FCC on request. For radiated emissions, (b)(1)(vii) asks for "a plot of
  site attenuation data". §2.948(d) applies C63.4's site-attenuation clauses
  "when the measurement method used requires the testing of radiated emissions
  on a validated test site", with revalidation at least every three years.
- **The detector.** [§15.35(a)](https://www.law.cornell.edu/cfr/text/47/15.35):
  below 1 GHz the limits assume a CISPR quasi-peak detector. The responsible
  party "may demonstrate compliance ... using measuring equipment employing a
  peak detector function" with the same bandwidths. Above 1 GHz, §15.35(b)
  uses an average detector with "a minimum resolution bandwidth of 1 MHz", and a
  peak limit 20 dB above the average limit.
- **The distance.** §15.31(f)(1): at or above 30 MHz, another distance is
  allowed if the measurement is not in the near field and the equipment can
  detect the levels. Results are extrapolated at 20 dB per decade.
- **The frequency range.** [§15.33(b)(1)](https://www.law.cornell.edu/cfr/text/47/15.33)
  sets the top of the scan from the highest frequency used in the device: up to
  108 MHz scans to 1 GHz, and 108-500 MHz scans to 2 GHz.
- **The limits.** [§15.109(a)](https://www.law.cornell.edu/cfr/text/47/15.109),
  Class B at 3 m: 100 µV/m (40 dBµV/m) at 30-88 MHz, 150 (43.5) at 88-216 MHz,
  200 (46) at 216-960 MHz and 500 (54) above 960 MHz.
- **Battery-only products skip the conducted test.** [§15.107(a)](https://www.law.cornell.edu/cfr/text/47/15.107)
  applies to "equipment that is designed to be connected to the public utility
  (AC) power line". A product charged from a mains adapter is usually tested
  with it.
- **The 2.4 GHz receiver is not the issue.** [§15.101(b)](https://www.law.cornell.edu/cfr/text/47/15.101):
  receivers above 960 MHz "are exempt from complying with the technical
  provisions of this part". The processor and its clocks are what Subpart B
  measures.

**How far to scan.** The clocks alone set a low range. An nRF52 runs its CPU at
64 MHz, so it scans to 1 GHz. An nRF54L or the nRF5340's application core runs
at 128 MHz, so it scans to 2 GHz. Count every clock, including USB's 48 MHz.
**But the FCC treats the product as one system with its radio.** The SDoC FAQ,
question 10, has a host that contains a certified module tested as a composite
system, and for a 2.4 GHz radio the search runs to the tenth harmonic, about
24 GHz ([as quoted](radiant-fcc-exemptions.md#when-no-exemption-applies)).
Everything above the tinySA's reach is the radio's own harmonics. See
[above 6 GHz](#above-6-ghz).

## US: closing the gaps

C63.4 describes a site with a metal ground plane, a turntable and an antenna
raised from 1 to 4 m to find the strongest reading. It also asks for a
quasi-peak receiver and a calibrated antenna. An open-air tinySA setup differs
from it at each step. Treat each difference as a stated deviation under
§15.31(b). Close it so that the result can only read high, never low.

| C63.4 or the rule | tinySA open-air setup | How to close the gap |
|---|---|---|
| A ground-plane site, with a site-attenuation plot | Grass, and no plot | **Lay a metal ground plane** ([the site](#the-site)). The reflection is then the one C63.4's limits assume, and no allowance is needed. Only the missing plot remains a deviation. Without a plane, add **6 dB** to the height-scan maximum: that is the most a perfect ground reflection can add |
| The antenna raised from 1 to 4 m, keeping the highest reading | A fixed antenna | **Scan the height** at each emission found, on a non-conductive mast. A fixed height can sit in a reflection null and read low by more than any allowance covers. That is true with or without a ground plane |
| Quasi-peak, or peak, at the CISPR 120 kHz bandwidth | No 120 kHz setting: [0.2 to 850 kHz](https://tinysa.org/wiki/pmwiki.php?n=TinySA4.Specification) in steps, with 100 and 300 kHz either side. Its QUASI PEAK hold mode is not documented as meeting CISPR | Use the peak detector at **300 kHz** with max hold. A wider filter reads the same for a steady tone and higher for broadband noise, so it is conservative. Do not average, and do not use the quasi-peak mode |
| Above 1 GHz: average detector, 1 MHz | 850 kHz at most | Compare the **peak** reading with the **average** limit. Needed only for a 128 MHz part, which scans to 2 GHz |
| Scan 30 MHz to 1 GHz | Normal mode stops at [800 MHz](https://tinysa.org/wiki/pmwiki.php?n=TinySA4.Specification) (the comparison page says 900 MHz). Ultra mode covers the rest, but above about 750 MHz [its filter is bypassed](https://tinysa.org/wiki/pmwiki.php?n=TinySA4.Ultra) and images appear | Normal mode as high as it goes, then Ultra mode with spur removal on. Check each peak above 800 MHz by retuning, and treat one that moves as an image |
| A calibrated antenna | Whatever antenna is to hand | A half-wave dipole has a calculable factor, ideally about 20·log10(f in MHz) − 31.9 dB/m. Pre-scan with any antenna, then measure each emission found with a dipole cut for its frequency. An antenna sold with a calibration table also works |
| 3 m | Any distance | Use 3 m. 1 m is allowed under §15.31(f) above about 50 MHz, outside the near field at λ/2π. Subtract 9.5 dB to extrapolate to 3 m, and record that you did |
| Signals strong enough to detect | ±2 dB absolute accuracy. −102 dBm at 30 kHz without the LNA | Turn the LNA on above about 300 MHz (see below). With the LNA on, the attenuator is out of circuit and the input [overloads easily](https://tinysa.org/wiki/pmwiki.php?n=TinySA4.Limitations), so put a 1 GHz low-pass filter ahead of it to keep the product's own 2.4 GHz signal out |
| The strongest direction | — | Rotate the product through 8 positions on each of 3 faces, in both antenna polarisations, with max hold |
| A quiet site | Broadcast and phone signals, and the tinySA's own 48 MHz harmonics, which its makers warn about | Sweep first with the product off and keep that trace. Keep the analyser away from the antenna. Retest any emission that falls on an ambient signal at 1 m |

### The site

**A metal ground plane and three sweeps** bring the setup close to the site
that C63.4's limits assume. The dimensions below are our suggestions. C63.4
sets its own, and we have not read it.

- **The plane.** Galvanised welded mesh, aluminium sheet or foil-faced board.
  Keep openings and gaps well under a tenth of the shortest wavelength, which is
  3 cm at 1 GHz. Overlap the seams and bond them with clamps or conductive tape.
  Cover the whole area between the product and the antenna, and extend about
  1 m past each. At 3 m that is roughly 5 by 3 m.
- **The product** sits on a non-conductive table 80 cm above the plane, the
  tabletop height usually given for C63.4. Turn it by hand.
- **The antenna** goes on a non-conductive mast that it can slide up from 1 to
  4 m.
- **Clear space** around it, away from buildings, fences, cars and overhead
  wires.

**The three sweeps:**

1. **Ambient.** The product off, everything else in place. Keep the trace. It
   also catches the tinySA's own harmonics.
2. **Pre-scan.** The product on, with any antenna within 1 m. Rotate the
   product with max hold, and list each frequency that rises above the ambient.
   This is fast, and it finds the few frequencies worth the slow step.
3. **Final.** At 3 m over the plane, for each listed frequency:
   - a narrow span with max hold;
   - the height scanned from 1 to 4 m;
   - both polarisations;
   - the product rotated.

   Keep the maximum, and correct it for the antenna factor and the cable and
   filter loss. A dipole cut for each listed frequency is practical, because
   the list is short.

**Can it detect the limit?** For an ideal dipole with no cable loss, the limit
at 3 m arrives at the analyser as:

| Frequency | Limit | Dipole factor | Level at the input |
|---|---|---|---|
| 50 MHz | 40 dBµV/m | 2 dB/m | −69 dBm |
| 200 MHz | 43.5 dBµV/m | 14 dB/m | −78 dBm |
| 900 MHz | 46 dBµV/m | 27 dB/m | −88 dBm |

The specified floor of −102 dBm at 30 kHz is about −92 dBm at 300 kHz. That is
enough at 50 MHz but not at 900 MHz, where Ultra mode's floor is not documented.
With the LNA, the specified −145 dBm at 200 Hz is about −117 dBm at 300 kHz. A
real dipole and cable lose a few dB more. **Show the noise floor in the record:**
§15.31(f)(1) asks that "the signal levels needed to be measured at the distance
employed can be detected".

**Margin.** After adding the antenna factor, cable and filter loss, and the 6 dB
site allowance when there is no ground plane, we suggest declaring only with at least **6 dB** to the limit.
The analyser alone is ±2 dB, and the dipole's real factor differs from the ideal
one. A small battery product with an nRF module and no cables is usually far
below the limits. The case that fails is an LED driver or motor driver that
switches fast, and that is the one to fix first.

**The record** ([§2.938(b)](https://www.law.cornell.edu/cfr/text/47/2.938))
must:

- name the person who tested;
- describe "how the device was actually tested, identifying the measurement
  procedure and test equipment";
- include photographs of the setup for the highest radiated emission;
- list any changes made to pass;
- carry the tester's signature and that of the responsible party's official;
- include the [compliance statement](https://www.law.cornell.edu/cfr/text/47/2.1077)
  supplied with the product.

Add the facility description from §2.948(b), the list of deviations and the
reasoning for each, and the margin.

**Ask the FCC.** A [KDB inquiry](https://apps.fcc.gov/kdb/) is free. Send the
procedure above, including [above 6 GHz](#above-6-ghz), and ask whether it is
acceptable under §2.947(a)(3) and §15.31(b) for an SDoC of a battery-only
product. A yes moves this route from **Arguable**
to **Good** but a generic, vague "must follow ANSI" answer is probably all they will give. Until then, a maker who wants certainty pays for one lab session.
Home measurements still cut that to a single visit.

### Above 6 GHz

The tinySA Ultra measures to about 6 GHz, and the Ultra+ to 7.3 GHz. The
composite search, and the spot check that the FCC's module integration guidance
asks for ([radiant-link-review.md](radiant-link-review.md#use-the-module-inside-what-was-tested)),
both run to about 24 GHz. A digital clock of 128 MHz or less puts nothing near
the limits up there. What is there are the radio's harmonics, which the
module's grant test measured with the module's own antenna.

So the record makes the same argument the EU file does:

1. the module's grant and test report;
2. evidence that the module is used as its grant requires, with the same
   antenna, power and layout;
3. a tinySA comparison of the module alone against the finished product, up to
   6 GHz, including the second harmonic near 4.9 GHz.

This is the largest deviation in the procedure, and it is the main thing the KDB
inquiry should ask about. A maker who cannot accept the risk buys one lab sweep
from 6 to 24 GHz.

## EU: Module A from your own measurements

### The rules

- **RED Article 17(4):** for the radio requirements, 3(2) and 3(3), a
  manufacturer that "has not applied or has applied only in part harmonised
  standards" must use a notified body (Annex III or IV). There is no such
  condition for 3(1)(a) safety or 3(1)(b) EMC.
- **The EMC requirement** (EMCD [2014/30/EU](https://eur-lex.europa.eu/legal-content/EN/TXT/?uri=CELEX:32014L0030)
  Annex I, through RED 3(1)(b)):
  - emissions must not exceed "the level above which radio and
    telecommunications equipment or other equipment cannot operate as
    intended";
  - the equipment must have "a level of immunity to the electromagnetic
    disturbance to be expected in its intended use which allows it to operate
    without unacceptable degradation of its intended use".
- **The assessment.** EMCD Annex II, point 2: "an electromagnetic compatibility
  assessment of the apparatus, on the basis of the relevant phenomena". Point 3:
  the documentation "shall include an adequate analysis and assessment of the
  risk(s)".
- **Without harmonised standards:** RED Annex V(d) asks for "descriptions of
  the solutions adopted to meet the essential requirements". It also asks the
  manufacturer to say which parts of a harmonised standard were applied.
- **Harmonised standards are voluntary.** The
  [Blue Guide](https://eur-lex.europa.eu/legal-content/EN/TXT/?uri=CELEX:52022XC0629(04)),
  section 4.1.2.3: "Manufacturers can choose whether or not to apply such
  harmonised standards". Without them, there is no presumption of conformity,
  and the manufacturer must show conformity "by the use of other means of their
  own choice".

### What the harmonised standards test on a battery-only product

These standards are free from ETSI. The versions read were
[EN 301 489-1](https://www.etsi.org/deliver/etsi_en/301400_301499/30148901/)
V2.2.3, [EN 301 489-17](https://www.etsi.org/deliver/etsi_en/301400_301499/30148917/)
V3.3.1 and [EN 300 328](https://www.etsi.org/deliver/etsi_en/300300_300399/300328/)
V2.2.2. The last two are cited in the Official Journal, and 489-17 cites 489-1.

| Test | Applies? | Level and pass criterion |
|---|---|---|
| Enclosure emissions under EN 301 489 | **No.** 489-1, clause 8.1.1: "not required for radio equipment as it is covered by the appropriate standard under article 3.2". 489-17's change history says otherwise, its normative text does not ([below](#emissions-in-the-eu)) | — |
| ESD (EN 61000-4-2) | Yes, on "all exposed surfaces" | ±4 kV contact, ±8 kV air. A transient phenomenon, so 489-17's criterion B: it may falter during the discharge but must recover. Clause 5.3 asks that "the communications link is maintained and that there is no loss of user control functions or loss of critical stored data", and clause 6.3 forbids unintended transmission |
| RF field (EN 61000-4-3) | Yes | 3 V/m, 80-6000 MHz, 80 % AM at 1 kHz, excluding 2280-2603.5 MHz around the product's own band. Criterion A: a packet error rate of 10 % or less or, for "equipment transmitting sporadic messages", "no loss of the wireless transmission function" |
| Fast transients, RF common mode | No: only for cables longer than 3 m | Record that no port was tested and why (489-1 clause 9.4.1) |
| Surges, dips, mains harmonics, vehicle transients | No: AC mains or vehicle power only | — |
| Spurious emissions under EN 300 328 | Yes, and this is a **radio** test (3(2)) | See below |

Under 489-1 clause 7.0, "the decision and the justification not to apply any
particular test to any particular port shall be recorded."

**A note on 489-17.** Its Official Journal entry says the standard "does not
confer a presumption of conformity" to 3(1)(b) "if its clause 6 is applied". We
did not find out why. It matters only to a manufacturer claiming the
presumption. A Module A assessment does not rely on it.

### Emissions in the EU

**The law and the standards split emissions differently.**

- **In the directives,** the host's digital emissions are EMC, under 3(1)(b).
  Module A with your own assessment is allowed for them.
- **In the harmonised standards,** the finished product's radiated emissions
  are measured once, as EN 300 328's spurious emissions, under 3(2).
  EN 300 328 measures everything leaving the enclosure, so the digital noise is
  included.

A maker who wants Module A for the radio must apply EN 300 328 in full, so the
3(1)(b) freedom does not remove that measurement. Article 17(4) allows no
partial application of 3(2) without a notified body.

**On EN 301 489-17 V3.3.1.** Its change history (Annex B) lists "Scope of
radiated emissions requirements expanded to cover enclosure port of radio
equipment" against V3.3.1. Its normative text says the opposite. Clause 1 says
"emissions from the enclosure port of the radio equipment are not included in
the present document". The note under the emissions table says they "are out of
scope ... as they are within the scope of the applicable article 3.2 radio
standard". Annex A, row 1, covers only "Enclosure of ancillary equipment
measured on a standalone basis". We follow the normative text. Either way, the
measurement is the same scan.

The limits, with our approximate free-space field at 3 m (field in dBµV/m =
EIRP in dBm + 95.2, and EIRP = ERP + 2.15 dB):

| Mode | Range | Limit | About, at 3 m |
|---|---|---|---|
| Receiving or idle | 30 MHz-1 GHz | −57 dBm e.r.p. in 100 kHz | 40 dBµV/m |
| Receiving or idle | 1-12.75 GHz | −47 dBm e.i.r.p. in 1 MHz | 48 dBµV/m |
| Transmitting | 30 MHz-1 GHz, broadcast bands (47-74, 87.5-118, 174-230, 470-694 MHz) | −54 dBm e.r.p. | 43 dBµV/m |
| Transmitting | 30 MHz-1 GHz, elsewhere | −36 dBm e.r.p. | 61 dBµV/m |
| Transmitting | 1-12.75 GHz | −30 dBm e.i.r.p. in 1 MHz | 65 dBµV/m |

The receive limit below 1 GHz is about the same as the FCC's 30-88 MHz Class B
limit. **The same home scan, with the same corrections, serves both markets.**
EN 300 328 allows radiated measurements (clause 5.3.5) on an open area site, a
semi-anechoic room or a fully anechoic room (Annex B). V2.2.2 sets no maximum
measurement uncertainty that we could find.

**What the tinySA cannot reach is 6 to 12.75 GHz.** That range holds the
radio's third, fourth and fifth harmonics: about 7.2-7.45, 9.6-9.9 and
12.0-12.4 GHz. The module's EN 300 328 report measured them, on the module's
board. The host's ground plane and enclosure can change how strongly they
radiate.

**Reusing the module's report.** The RED Guide (section 2.8(b)) lets a
manufacturer "use assessments performed previously for components or parts",
but warns they "may not be sufficient to demonstrate conformity of the whole
radio equipment".

- **The conducted results carry over cleanly** when the module is used exactly
  as its maker instructs, with the approved antenna, layout and power setting.
  These are output power, bandwidth, hopping, the out-of-band mask and
  receiver blocking.
- **Radiated spurious emissions do not carry over.** A market surveillance
  authority could decide that EN 300 328 was not applied in full to the
  finished product. Article 17(4) would then require a notified body, and the
  Module A declaration would not stand.

So with the tinySA alone, the radio side is **Arguable**. The technical file
then holds:

1. the module's report;
2. evidence that the module is used as its maker instructs;
3. a tinySA comparison of the module alone against the finished product, from
   30 MHz to 6 GHz, showing the host adds nothing new near the limits.

**Close the gap without a lab** by measuring 6 to 12.75 GHz yourself:

- **Rent the equipment for a day:** a spectrum analyser that reaches 13 GHz and
  a horn antenna with a calibration table.
- **Only three narrow bands need looking at**, so it is a short session.
- **The result:** with that scan in the file, EN 300 328's spurious test has
  been applied in full to the finished product. The radio side is then
  **Good** for a product whose only addition is a sensor or a button.
- **A product with an LED or motor driver** stays a step lower, because that
  is where new emissions come from.

**Declare an output power below 10 dBm e.i.r.p.** EN 300 328 drops the duty
cycle, medium utilisation and adaptivity tests for power "less than 10 dBm".
At exactly 10 dBm they apply.

### The immunity assessment

For a battery-only product, the assessment answers the two phenomena in the
table above, and records why the others do not apply. A defensible one has
four parts:

1. **The intended use and what "unacceptable degradation" means for it.** A
   speed sensor that misses a message and resumes has degraded acceptably. RadiANT
   already treats a lost message as normal, and the receiver holds the last value.
   A light that changes mode unprompted, or a derailleur that shifts, has not.
2. **The design measures:**
   - ESD diodes on every exposed contact, such as charging pads or a button;
   - a sealed case, so that air discharge reaches only the seams;
   - a solid ground plane;
   - a watchdog that restarts into a safe state;
   - settings stored with a checksum, so a reset cannot corrupt them;
   - no cable longer than 3 m.
3. **Cheap evidence:**
   - the product running beside a phone in a call and a Wi-Fi router, with the
     packet error rate logged, which is a realistic field from the intended
     environment;
   - discharges to the seams and contacts from an ESD simulator, if one can be
     borrowed, checking for recovery;
   - neither replaces the swept tests, and the file should say so.
4. **The parts of EN 301 489-17 applied**, by clause, and the solutions adopted
   for the rest. Annex V(d) asks for both.

## Which products suit this route

| Product | Fit | Why |
|---|---|---|
| Speed, cadence, power, heart-rate, temperature, TPMS sensors | **Good** | Battery-only, no cables, and a lost message is harmless |
| Bike light, radar, handlebar remote | **Good**, if a brake or turn signal is not involved | An LED driver is the likeliest new emission. A brake or turn signal that fails is a safety matter, which weakens a written immunity case |
| Shifting, dropper post, suspension actuators | **Arguable** | An unintended movement is a safety matter, and 489-17 forbids any "loss of user control functions". Pay for the swept immunity tests |
| E-bike controller, display, battery management | **No** | In the EU a standard e-bike is assessed with EN 15194, which includes its own EMC tests. In the US, use the [vehicle exemption](radiant-fcc-exemptions.md) instead |
| Mains-powered products: home bridge, treadmill console, fan | **No** | Conducted emissions, surges, transients and dips need a LISN and generators this setup does not have |
| CGM, blood pressure | **No** | Medical-device rules apply |
| USB dongle | **Weak** | It is a computer peripheral with a cable port. The FCC treats it as a digital device, and the EU adds its cable tests |

## What this leaves out

A RadiANT product is radio equipment, so the whole RED applies, not only EMC.
Two more parts of it apply to every product. Each needs its own assessment in
the technical file.

- **Cybersecurity, RED Article 3(3)(d), (e) and (f)**, in force from 1 August
  2025 until the Cyber Resilience Act replaces it.
  [radiant-eu-review.md](radiant-eu-review.md#what-the-rules-say) covers which
  RadiANT products it reaches. A wearable such as a heart-rate strap is in
  scope even offline. It also covers the trap that matches the one above: a
  product in scope that does not apply EN 18031 in full needs a notified body.
- **Safety and RF exposure, RED Article 3(1)(a).** It applies "with no voltage
  limit", so unlike the Low Voltage Directive it covers a coin-cell sensor.
  Module A applies, so this is also self-declared. The usual standards are
  EN 62368-1 (battery, heat and enclosure) and EN 62479. EN 62479 lets
  low-power equipment show RF-exposure compliance without measurement. The
  [declaration template](eu/declaration-of-conformity.md) already lists both.

RoHS, WEEE, the battery rules and CE-marking duties are also outside this
review.

## What the pre-certification tools should do

`tools/tinysa_compare.py` compares RadiANT's spectrum with BLE's. A second
script for emissions should:

- **Load correction tables** for the antenna factor, cable loss and filter
  loss, and apply them on the host. The tinySA has a 20-point
  [correction table](https://tinysa.org/wiki/pmwiki.php?n=TinySA4.MenuTree),
  but whether it can hold an antenna factor is not documented.
- **Scan in segments:**
  - normal mode up to its limit;
  - Ultra mode above that, with every peak above 800 MHz retuned to reject
    images;
  - peak detector, 300 kHz, max hold, and no averaging.
- **Run the [three sweeps](#the-site):**
  - the ambient, with the product off;
  - the pre-scan, which lists the frequencies above the ambient;
  - the final measurement of each frequency, prompting the operator through
    heights, polarisations and rotations and keeping the maximum;
  - flag each emission within a few dB of the ambient.
- **Draw the limit lines:**
  - FCC §15.109 Class B;
  - the EN 300 328 receive and transmit limits, converted as above;
  - extrapolation from 1 m, and the 6 dB site allowance, each switchable and
    printed on the plot.
- **Report the margin in dB**, never "pass", together with the noise floor at
  each frequency.
- **Write the record:** the §2.938(b) fields, the §2.948(b) facility
  description, the list of deviations, the photographs the operator supplies,
  and the module-alone vs finished-product comparison for the EU file.

## Open questions

1. Read ANSI C63.4-2014, and check that the 6 dB allowance and the deviations
   table match its clauses 4.2 (instrumentation) and 5 (sites).
2. Measure the tinySA Ultra's noise floor in Ultra mode at 800 MHz to 1 GHz,
   with and without the LNA.
3. Why EN 301 489-17 V3.3.1 loses the presumption when its clause 6 is applied,
   and why its change history claims radiated emissions from radio equipment
   when its normative text excludes them.
4. Canada (ISED) and the UK, which this review has not checked.
