# RadiANT products and the FCC Part 15 exemptions

Checked by: nothing — treat as narrative.

Product review, written 2026-12-18 against `43c4c280`, and updated the same
day from the full text of KDB 772105 D01 and KDB 896810 D02. It takes a permissive
reading of the rules and grades each reading. A manufacturer must assess its
own finished product, how it is marketed and how it is used. This review
cannot establish compliance and is not legal advice. Before relying on a
reading graded below **Strong**, ask a TCB or test lab, or send the FCC a
KDB inquiry through [apps.fcc.gov/kdb](https://apps.fcc.gov/kdb/).

**The exemptions in [§15.103](https://www.law.cornell.edu/cfr/text/47/15.103)
can remove the Subpart B test of a product's digital electronics. They never
remove the radio's certification.** Every RadiANT product transmits, so it is
an intentional radiator under Subpart C, and that radio
[must be certified](https://www.law.cornell.edu/cfr/text/47/15.201). The FCC's
exempt-devices guidance (KDB 772105 D01) says the exemption "applies ONLY to the
digital logic within a product". It also says that a Bluetooth or Wi-Fi
transmitter in the same product "does not qualify under any Section 15.103
exemptions and requires an equipment authorization under the certification
procedure".

**So the cheapest US route has two parts:**

1. **The radio:** a module that already has an FCC grant, used within that
   grant's limits ([Use the module inside what was tested](radiant-link-review.md#use-the-module-inside-what-was-tested)).
2. **The rest of the product:** an exemption from this document, so that no
   Subpart B test or SDoC is needed.

With both, the maker may avoid outside test fees. Check the
[finished host and radio configuration](radiant-home-emc-testing.md#check-the-radio-before-designing-the-board)
and the obligations listed under [what an exemption still leaves](#what-an-exemption-still-leaves).
A chip-down design, which has no certified module, still pays for a full
Subpart C certification. An exemption saves it only the Subpart B part.

## The rules

Quoted from the Cornell LII copy of 47 CFR, last amended 7 August 2025. Check
the [current eCFR text](https://www.ecfr.gov/current/title-47/chapter-I/subchapter-A/part-15/subpart-B/section-15.103)
before relying on the wording.

- **§15.103, opening:** the listed devices "are subject only to the general
  conditions of operation in §§ 15.5 and 15.29" and are exempt from the
  technical standards and other requirements of Part 15.
- **§15.103(a):** "A digital device utilized exclusively in any transportation
  vehicle including motor vehicles and aircraft."
- **§15.103(d):** "A digital device utilized exclusively in an appliance,
  e.g., microwave oven, dishwasher, clothes dryer, air conditioner (central or
  window), etc."
- **§15.103(f):** "Digital devices that have a power consumption not exceeding
  6 nW."
- **§15.103(h):** digital devices whose highest frequency generated and used is
  below 1.705 MHz, and which are not powered from or connected to the AC mains.
- **§15.103(i):** equipment that contains more than one device is not exempt
  "unless all of the devices in the equipment meet the criteria for exemption."
- **§15.3(k), a separate route:** an intentional radiator under Subpart C that
  contains a digital device "is not subject to the standards for digital
  devices, provided the digital device is used only to enable operation of the
  radio frequency device and the digital device does not control additional
  functions or capabilities."

### The FCC's guidance

Two FCC publications explain how §15.103 is applied. Both were read in full:

- **KDB 772105 D01 v01r01**, *Part 15 Equipment Authorization Exemptions*,
  9 April 2020.
- **KDB 896810 D02 v01r02**, *Supplier's Declaration of Conformity: Frequently
  Asked Questions*, 2 July 2018. Question 6 is the part about vehicles.

Before relying on either, check
[apps.fcc.gov/kdb](https://apps.fcc.gov/kdb/) for a newer revision. They add
the following to the rule's text.

- **Watercraft count as vehicles.** KDB 772105 restates (a) as "Digital devices
  used EXCLUSIVELY in any transportation vehicle, including motor vehicles,
  aircraft, and watercraft". The rule itself does not mention watercraft.
- **Marketing and the connector show what the product is for.** FAQ question 6
  says a phone charger that plugs into a car's 12 V outlet is exempt: "As long
  as the product is not marketed for applications other than use within a
  vehicle, its connection through the 12 V auxiliary power outlet is sufficient
  to demonstrate that a cellular phone charger is intended for use only within
  a transportation vehicle".
- **The vehicle exemption covers devices used while the vehicle moves.** The
  same answer: "The exemption is only intended for digital devices which
  operate primarily when the vehicle is in motion, such as on a road or highway
  where the potential for interference is low." It excludes an electric
  vehicle's charger that charges while parked on the mains, because "in a
  residential environment such as a home garage or driveway, the potential for
  interference by both AC line conducted emissions and radiated emissions is
  greater."
- **Appliances means household chores and room climate. Exercise equipment is
  named as not exempt.** KDB 772105 defines an appliance as a device "designed
  to heat, cool, or move something by converting electrical energy into heat or
  motion". It then limits the exemption to "basic housekeeping appliances",
  and says it "is not intended to apply to all home-use products that may
  contain digital logic". Its table of non-exempt devices lists "Exercise
  Equipment", "Portable Personal Fan Heaters" and hair dryers. Its exempt table
  lists "Room Fan Heater", room and central air conditioners, and humidifiers.
  The digital circuitry "must be contained within the major appliance, not
  remotely connected".
- **One non-exempt function removes the exemption from the whole device.** "If a
  device performs more than one function and all those functions do not meet
  the criteria for exemption, the device does not qualify".
- **General-purpose computing is not exempt.** Footnote 8: devices "used for
  universal data processing functions, electronic computations, recording,
  filing, sorting, storage and retrieval, and networking are not considered to
  be exempt digital devices."
- **Consumer health products are named as not exempt.** Under (c), "consumer
  blood pressure meters, bathroom scales, and digital thermometers" are not
  test equipment. Under (e), "over-the-counter blood pressure gauges and
  digital thermometers" are not specialised medical devices.
- **Subassemblies need no authorization of their own.** Section 4: a board
  "sold to an equipment manufacturer for further fabrication" needs none, and
  the manufacturer who buys it must obtain the authorization for the finished
  product ([§15.101(d)](https://www.law.cornell.edu/cfr/text/47/15.101)). This
  covers only the digital side of a bare RadiANT board sold to a maker. Its
  radio is still an intentional radiator. To be built into products as a
  module, the board needs a modular grant.

## Which exemptions can apply

| Exemption | Can a RadiANT product use it? |
|---|---|
| (a) transportation vehicle | **Candidate for exclusive vehicle use.** The FCC's guidance names watercraft. Applying it to bicycles, e-bikes and e-scooters is our interpretation |
| (d) appliance | **Rarely.** The FCC limits it to housekeeping and room-climate machines, and names exercise equipment as not exempt. Treadmills, trainers, rowers and strength machines are out. A fan is the only candidate, see [below](#built-into-an-appliance-15103d) |
| §15.3(k) radio-only digital logic | A sensor whose processor only takes a reading and sends it. A partly separate route, see [below](#the-other-route-153k) |
| (f) 6 nW | **No.** It limits the whole device's power consumption, not the radio's output or its duty-cycled average. An nRF52 in System OFF draws about 0.3-0.4 µA at 3 V, about 1 µW. With its RTC running, it draws about 4.5 µW. Both are roughly a thousand times the limit before the radio ever runs |
| (h) below 1.705 MHz | **No.** The 32 MHz crystal and the 2.4 GHz synthesizer rule it out |
| (b), (c), (e), (g) | No. Utility or industrial control, test equipment, specialised medical devices and passive add-ons. The FCC's guidance names bathroom scales and consumer blood-pressure meters as not exempt under (c) or (e), so neither covers a scale, CGM or blood-pressure product |
| §15.101 subassembly | Only for a bare board sold to a manufacturer to build in, and only for its digital side. Its radio still needs a modular grant |

## The vehicle exemption for bicycles

**The argument:**

- **The rule's list is open.** "Any transportation vehicle *including* motor
  vehicles and aircraft" gives examples. It is not a closed list. A bicycle,
  e-bike, e-scooter or boat carries a person from place to place, which is the
  ordinary meaning of a transportation vehicle.
- **Watercraft provide an analogy.** KDB 772105 lists watercraft without
  specifying how they are propelled. That supports an argument for including
  human-powered vehicles. We found no FCC determination on bicycles.
- **The FCC's two tests fit bike products well.** FAQ question 6 asks whether
  the product is marketed for any use other than in the vehicle, and whether it
  operates "primarily when the vehicle is in motion, such as on a road". A
  bicycle is ridden on the road. A wheel speed sensor transmits only while the
  wheel turns, and does nothing useful off the bike.
- **The physical fit is evidence too.** For the charger, the FCC accepted the
  12 V outlet as "sufficient to demonstrate" vehicle use. By the same logic,
  mounting that only fits a bicycle shows the same thing: a derailleur hanger,
  a seatpost clamp, a tyre valve or a crank-arm fitting. Record it in the
  claim.
- **"Exclusively" depends on use and marketing.** The FCC's charger answer turns
  on how the product is marketed. A product sold and labelled only for a
  bicycle has the strongest case. A product also sold for other uses, such as an
  indoor trainer, a spin bike, a backpack or a treadmill, weakens its claim to
  be used "exclusively" in a vehicle. Indoor use is also exactly what the FCC
  says the exemption is not for: a stationary device "in a residential
  environment", where the risk of interference is greater.

**The strongest case is equipment built into the vehicle.** That covers an
e-bike's motor controller, display, integrated lights and integrated radar, and
an e-scooter's controller. This is the role the rule's own examples play in
motor vehicles and aircraft. Clip-on accessories are next. A device worn on
the body is the weakest case, because the person wearing it is not a vehicle.

### Charging

**Charging is the exception.** FAQ question 6 excludes "a
battery charger and associated digital electronics on-board a vehicle that is
used for charging the vehicle's battery while parked and connected to AC power
lines". By the same reading, an e-bike's off-board charger is not covered, and
neither is any on-board charging electronics while it is plugged in. Buy a charger that has its own compliance,
or test the charging path.

**Read it the same way for an accessory with its own battery**, such as a clip-on light or radar that charges
over USB. The FAQ names only the vehicle's battery, so this is our cautious reading, not the FCC's words. But the light
is then parked in a home and powered from the mains through the adapter, which is the case the FAQ worries about.
[§15.107(d)](https://www.ecfr.gov/current/title-47/section-15.107) also counts power drawn through another device
as a connection to the mains. And if charging counts as a function that does not qualify, §15.103(i) takes the whole
device out of the exemption, not only while it charges. So for such a product we recommend the Supplier's
Declaration of Conformity, unless the FCC confirms the exemption. The grades below leave this question open.

## Device by device

These grades assume the FCC accepts the underlying classification.
- **Strong** means the product closely fits the exclusive use described.
- **Good:** the claim is reasonable, but some sold variants or uses fall
  outside it.
- **Arguable:** there is a plausible reading, but it is untested. Ask before
  relying on it.
- **Weak:** we would not rely on it.
- **No:** the exemption does not apply.

"Vehicle use only" in the marketing means the product description, packaging
and manual describe use on the vehicle and nothing else.

### Built into or mounted on a bicycle, e-bike, e-scooter or boat: §15.103(a)

| Product | ANT+ / RadiANT type | Grade | Notes |
|---|---|---|---|
| E-bike or e-scooter motor controller, display or battery management | LEV `0x14` | **Strong** | Built into the vehicle. Charging while plugged into the mains is the exception, see above |
| Lights built into an e-bike | Bike Lights `0x23`/`0x24` | **Strong** | Part of the vehicle |
| Radar built into an e-bike | Bike Radar `0x28` | **Strong** for the digital part | **The radar sensor is a second intentional radiator** with its own certification. Only the digital logic is exempt |
| Clip-on bike light | Bike Lights `0x23`/`0x24` | **Strong** | Marketed for the bicycle. §15.3(k) does not help here, because the LED driver is an additional function, so this exemption is the one that matters. This grade is for a light that does not charge from the mains or USB. [One that does](#charging) is **Arguable** until the FCC has answered. If the light also works as a USB device on a computer, it does not, because "if a device performs more than one function and all those functions do not meet the criteria for exemption, the device does not qualify" |
| Clip-on rear radar | Bike Radar `0x28` | **Strong** for the digital part | As above: the radar transmitter needs its own grant |
| Electronic shifting: derailleur, gear changer, shifter | Shifting `0x22`; RadiANT gear changer (kind 7) | **Strong** | Part of the drivetrain |
| Dropper seatpost, suspension | `0x73`/`0x74` V2 ([radiant-actuator.md](radiant-actuator.md)) | **Strong** | Components of the bicycle |
| Tyre pressure sensor | TPMS `0x30` | **Strong** | Mounted in the tyre. Car TPMS units still carry their own radio grants, which shows the radio is never exempt |
| Bike speed sensor | `0x7B`, `0x79` | **Strong** | Useful only on a turning wheel. Selling it for a turbo trainer or spin bike weakens the claim. §15.3(k) may apply as well |
| Bike cadence sensor, crank-mounted | `0x7A`, `0x79` | **Good** | Cadence sensors are often also sold for spin bikes, and a stationary bike is not a transportation vehicle. Strong if marketed for road use only |
| Power meter: pedals, crank, spider, hub | Bicycle Power `0x0B` | **Good** | Mounted on the bicycle. Weaker if marketed for an indoor bike. A power meter built into a trainer is exercise equipment, so it has **no** exemption |
| Handlebar remote | Controls `0x10` | **Good** | Mounted on the handlebar and marketed for the bike. A general-purpose remote is **Weak** |
| Bike computer or head unit | Receives the profiles above | **Arguable** | Mounted on the bike and used while riding. But it records and stores rides, and footnote 8 of KDB 772105 says "recording" and "storage and retrieval" are not exempt functions. Our reading is that the footnote is about general-purpose devices, and that a unit built only for the bike is not one. A USB data link to a computer, a phone app sync or Wi-Fi upload each weaken it further. The receive-only radio still needs authorization as a digital device |
| E-bike lock or immobilizer, bike side | Presence lock recipe ([§6.4](device-profiles.md#64-presence-lock)) | **Strong** | Part of the vehicle. The fob the rider carries is **Weak** |
| Bike aero or wind sensor | Apparent-wind recipe ([§6.1](device-profiles.md#61-apparent-wind)) | **Good** | Mounted on the bike, and it measures riding conditions |
| Boat speed or boat-mounted sensor | `0x0B`/`0x7A` as used by paddle and rowing products ([§7.2](device-profiles.md#72-water-sports--rowing-and-paddling)) | **Strong** | KDB 772105 names watercraft, with or without a motor |
| Paddle or oar power meter | `0x0B` | **Good** | It is used only in a boat, and the FCC names watercraft. It is held in the hand and removable, which is the reason this is not Strong. A rowing-machine variant is exercise equipment and has **no** exemption |
| Bike-mounted temperature sensor | Environment `0x19` | **Arguable** | Usually sold for bike, backpack or general use. Arguable if marketed and mounted for the bike only. Otherwise **Weak** |

### Built into an appliance: §15.103(d)

The FCC reads "appliance" narrowly. It means machines for washing, cleaning,
cooking and food preparation, and equipment that conditions a home's water or
air ([the FCC's guidance](#the-fccs-guidance)). **Its list of non-exempt
devices names exercise equipment**, so a treadmill, trainer, rower or strength
machine cannot use this route. A permissive reading cannot get past a named
exclusion. Those products are under [No exemption](#no-exemption).

The exemption belongs to the appliance maker, for the appliance's own digital
electronics, which must be inside the appliance. A RadiANT radio module built
into the appliance still needs its own grant.

| Product | Type | Grade | Notes |
|---|---|---|---|
| Smart fan | RadiANT `0x62` | **Arguable** | The FCC's exempt list includes "Room Fan Heater" and air conditioners, and its non-exempt list includes "Portable Personal Fan Heaters". A fan that cools a room is on the exempt side. A fan sold to point at a rider on an indoor trainer, which is what `0x62` is designed for, is closer to the personal fan, and it is an accessory to exercise equipment. A fan with no heater is on neither list, so we grade it Arguable, not Weak. Market it as a room fan. The fan's controller must be inside the fan, and a remote control or head unit sending it commands is not part of the exemption |

### No exemption

| Product | Type | Why not |
|---|---|---|
| Heart-rate strap, core or body temperature, muscle oxygen | `0x78`, `0x7F`, physiological-temperature recipe, `0x1F` | Worn on the body. The person is not a vehicle or an appliance |
| CGM, blood pressure | RadiANT `0x61`, `0x12` | Worn on the body. §15.103(e) excludes medical devices sold at retail, and the FCC's guidance names "over-the-counter blood pressure gauges" |
| Home or gym treadmill console | FE-C `0x11`, treadmill app | The FCC names "Exercise Equipment" as not an exempt appliance. A gym treadmill is not a household appliance either |
| Motorised strength machine | Strength `0x66` provisional ([radiant-strength.md](radiant-strength.md)) | Exercise equipment, as above |
| Smart trainer, indoor bike, rowing machine | FE-C `0x11` | Exercise equipment. It is not a vehicle either, because it does not carry anyone, and it is used stationary in the home, which is where the FCC says the risk of interference is greater |
| Bathroom weight scale | Weight Scale `0x77`, `apps/scale` | The FCC's guidance names "bathroom scales" as not exempt, and a scale is not a housekeeping appliance |
| Foot pod, running dynamics pod | SDM `0x7C`, Running Dynamics `0x1E` | See [running shoes](#running-shoes-are-not-a-vehicle) |
| Strength rep counter worn on the body or a bar | Strength `0x66` | Not built into a machine |
| Pet or asset tracker | Tracker `0x29` | Not limited to a vehicle |
| Air quality sensor | Air-quality recipe | Not limited to a vehicle. Arguable only if built into one |
| USB dongle, the TI stick | `apps/dongle`, `apps/dongle_ti` | §15.3(k)'s note says computer peripherals "are digital devices". It needs both Subpart B and Subpart C |
| Home bridge (Matter, Thread, Wi-Fi) | `apps/dongle_thread`, bridge | Powered from the mains, and not inside an appliance. The FCC also names "networking" as a function that is not exempt |

### Running shoes are not a vehicle

The argument goes: a foot pod is used only on a running shoe, running is
transport, so the pod is used exclusively in a transportation vehicle. **We
grade it Weak and recommend not relying on it.**

- **A vehicle carries a person or goods.** A shoe is worn, not ridden, and a
  runner moves themselves.
- **The rule's examples point the other way.** Motor vehicles and aircraft
  carry people. The FAQ's test talks about a vehicle in motion, not a person in
  motion.
- **Accepting it would prove too much.** If a shoe counts, so does almost
  anything a person wears, so a heart-rate strap would be exempt as well. A
  reading that removes the limits of the exemption is unlikely to survive.

A device on something that does carry the rider, such as inline skates, a
skateboard or a wheelchair, is closer to the bicycle case. We grade those
**Arguable**. No RadiANT product targets them today.

## The other route: §15.3(k)

§15.3(k) works differently. It does not ask where the product is used. It asks
what the processor does. If the digital logic "is used only to enable
operation of the radio frequency device" and "does not control additional
functions or capabilities", the product's Subpart C certification covers it.
In that case Subpart B never applies.

- **A simple sensor may qualify on any vehicle, or on none.** For example, a
  processor that reads a reed switch or a strain gauge and sends the reading.
  Whether taking a reading is an "additional function" is untested. We grade it
  **Arguable** and use it as a fallback, not a first argument.
- **Anything that does more than sense does not qualify.** That includes an LED
  driver, a motor, a display, a USB port or a charger. For a light or an
  actuator, use §15.103(a).
- **It helps worn sensors more than anything else.** A heart-rate strap has no
  §15.103 exemption, but it might fall under §15.3(k).

## When no exemption applies

A product with no exemption, such as a heart-rate strap, a scale or a trainer,
declares its digital electronics under a Supplier's Declaration of Conformity
(SDoC). The SDoC FAQ (KDB 896810 D02) keeps that cheap:

- **No accredited lab is needed.** Question 3: "with the new SDoC procedure it
  is not necessary to have testing performed at an accredited testing
  laboratory." [Testing and declaring it yourself](radiant-link-review.md#testing-and-declaring-it-yourself)
  covers how.
- **Someone in the US is responsible.** Question 4: this is the manufacturer,
  the assembler or the importer. A US retailer can agree to take it on. The
  records may be kept abroad, but test reports and samples must reach the FCC
  "at no cost" when it asks.
- **No FCC logo is needed.** Question 5. The compliance statement is still
  required.
- **Include the radio in the frequency calculation.** FAQ question 10
  distinguishes the intentional and unintentional portions of a composite
  system. With a highest frequency of 2.480 GHz, [§15.33](https://www.law.cornell.edu/cfr/text/47/15.33)
  gives 12.4 GHz under (b)(1) for the digital portion and 24.8 GHz under
  (a)(1) and (5) for the transmitter. The FAQ's overall 24 GHz example uses
  2.4 GHz. For a certified module used within its grant, KDB 996369 D04 v02
  §3.2 recommends the (b) range as the minimum for the additional host
  investigation. See [how far to scan](radiant-home-emc-testing.md#how-far-to-scan)
  before planning a test.
- **A product that only receives still needs an SDoC.** Question 14: a receiver
  above 960 MHz is exempt from the receiver rules, but "a receiver, regardless
  of the frequency of operation, that uses digital circuitry is classified as a
  digital device".

## What an exemption still leaves

- **No harmful interference, ever.** [§15.5](https://www.law.cornell.edu/cfr/text/47/15.5):
  the operator must stop using a device that causes interference, and the FCC
  can order it.
- **Inspection.** [§15.29](https://www.law.cornell.edu/cfr/text/47/15.29): the
  FCC may inspect the device, and may ask for samples.
- **The FCC still recommends the limits.** §15.103 says that although it is not
  mandatory, the manufacturer of an exempted device is strongly recommended to
  meet the technical standards. A noisy LED driver next to a GPS antenna is a
  bad product even when it is exempt.
- **Everything else is still required:** the radio module's grant, its
  integration conditions and its "Contains FCC ID" label. §15.103(j) also
  denies the exemption to equipment from an entity on the FCC's Covered List,
  so check the equipment
  producer as well as the module and its grant.
- **Write the claim down.** Record which paragraph applies and why, with the
  marketing text that limits the product to the vehicle. Keep it with the
  product records, as an SDoC would be kept.
- **Other markets have no such exemption.** The EU applies the EMC
  requirements of the Radio Equipment Directive to every bicycle product, and
  [radiant-eu-review.md](radiant-eu-review.md) covers the EU side. Canada,
  through ISED, has its own rules, which this review has not checked.

## What this means for the pre-certification tools

The planned pre-certification checks keep their value for exempt products:

- **Look for interference risks.** Compare the product on and off and check
  nearby receivers. A quiet sweep cannot establish that interference will
  never occur.
- **Look for changes from the certified mode.** Compare power, bandwidth,
  timing and band edges. Confirm actual coverage against the grant.
- **Record missing evidence.** Report the measured margin only where the
  setup supports it. Mark unknown, masked and unmeasured ranges. The
  [home screening procedure](radiant-home-emc-testing.md#home-measurements-that-are-worth-keeping)
  explains what can be shared with the EU assessment and where the test
  methods differ.

## Open questions

1. Whether the FCC has ruled that a bicycle is a "transportation vehicle". We
   found no such ruling either way. KDB 772105 names watercraft with no motor,
   which supports a bicycle, but does not name it. A KDB inquiry from a
   manufacturer with a real product would settle it.
2. Whether a fan with no heater, sold to cool a rider on a trainer, is a room
   fan (exempt) or a personal fan (not exempt). The FCC's guidance invites
   appliance questions through its inquiry form.
3. Whether a bike computer that records rides is excluded by footnote 8 of
   KDB 772105.
4. Whether the cadence, power and speed sensors meet §15.3(k), meaning whether
   taking a sensor reading is an "additional function".
5. ISED's equivalent rules for Canada.
6. Before relying on this document, check that KDB 772105 D01 v01r01 and
   KDB 896810 D02 v01r02 are still the current revisions.
