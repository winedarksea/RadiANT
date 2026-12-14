# Future bicycle components: Brake, Active Aero, Tire Pressure Actuator (draft)

**Status (2026-12-14, revised after external review): extensible draft. Not
built yet; device types are provisional.** The actuator plan builds a first
version of each kind (the mandatory set plus the optional parts it names, on
both radios, with simulated reference devices). It claims the device types
provisionally and freezes the v1 byte layouts at its Phase 1 owner review,
which also answers section 9. The byte layouts here are provisional, but
every one of them fits a RadiANT page, so implementation can start from
them.

Brakes and active aero do not exist today as electronic products that speak
a radio protocol. A few tire pressure actuators have shipped, each with its
own protocol. The aim is a profile that **works well for the first devices
and can grow once they gather feedback**. Two makers should be able to build
interoperable prototypes today, however different their mechanics. Section
2 gives the rules shared by all three kinds: how the profile grows, where
decisions are made, the encoding rules and the page categories. Facts from
the web research are marked as such in section 11, with sources. Everything
else is design. Section 10 lists how each point of the external review was
handled.

All three are new **component kinds** of the *Bicycle Component Service* of
[radiant-actuator.md](radiant-actuator.md) (owner ruling 2026-12-14: one
service, future kinds kept in view). They follow the design guideline
[radiant-dual-radio.md](radiant-dual-radio.md) and reuse the actuator
model: procedures, lifecycle, roles, controller table, security, events and
parameters. This document states what is **different or new**. Where it
says nothing, the actuator specification applies as it stands.

| Kind | What it is | Commands | Closest existing kind |
|---|---|---|---|
| Brake | A disc brake that reports what the rider asks of it and what it does, and an ABS unit's state | Configuration and query only. No command applies or releases braking force | Suspension (reports travel and decisions) |
| Active Aero | An aerodynamic element that moves between positions, on a command or by its maker's firmware | Position, stop, lock, mode, configuration | Suspension (semantic positions, automatic mode, decision reasons) |
| Tire Pressure Actuator | A device that inflates or deflates a tire, or only one of the two, by a pump, a reservoir or a vent | Set pressure, hold, step, mode, configuration | Dropper (a target reached over time; some devices move only one way) |

---

## 1. Where they fit

### 1.1 Kind codes

The Feature characteristic and discovery page 48 carry a **component
kind**. Provisional values:

| Kind | Component |
|---|---|
| 1 | Seatpost (dropper) |
| 2 | Suspension |
| 3 | Brake |
| 4 | Active aero element |
| 5 | Tire pressure actuator |
| 6-239 | Reserved for future kinds (controlled shifting, a derailleur clutch, a height-adjustable stem, ...) |
| 240-252 | Manufacturer |
| 253-255 | Sentinels (section 2.3) |

Each kind adds one Data characteristic (`Brake Data`, `Aero Element
Data`, `Tire Data`), its range characteristics and its RadiANT state pages.
Feature, Control Point, Status, RACP and Event stay shared.

### 1.2 Device types

**One type per kind**, provisional: `0x63` brake, `0x64` aero element,
`0x65` tire actuator, all free in the recommended claim range `0x60`-`0x6F`
of [profile-registry.md](profile-registry.md). This matches the ruling that
kept `0x73`/`0x74` as separate types, and a receiver that wants brakes
searches for the brake type. The registry's rule is to claim a type once its
fields have settled. The plan claims these at Phase 1 marked
**provisional**, so prototypes can use them, and makes them final when the
beta ends.

The alternative, one shared "Bicycle Component" type with the kind on page
48, was considered. It needs one claim for all future kinds, but a receiver
would have to open a channel to learn what it found.

### 1.3 Feature bits

Bits 0-15 keep their meaning from section 4 of the actuator specification.
**Bits 16-31 become kind-specific**: their meaning depends on the kind.
The dropper keeps 16-23 and suspension keeps 24-31 as drafted, so nothing
changes for them. Brake, Aero and Tire define their own 16-31 (sections
3.10, 4.10 and 5.12).

### 1.4 Requirement levels

Every field, page, command and declaration in this draft has one of four
levels:

| Level | Meaning |
|---|---|
| **M** Mandatory | Every implementation of the kind provides it |
| **C** Conditional | Mandatory when a named capability is advertised (for example the reservoir page when the inflation source is a reservoir) |
| **O** Optional | Independently discoverable, by its own feature bit or declaration |
| **X** Experimental | A manufacturer extension (section 2.1, rule 3). No interoperability guarantee |

A maker can build a useful subset: the **M** items, plus any **O** items it
wants, each announced on its own. Nobody has to claim a whole group to use
one field of it. Sections 3.5, 4.7 and 5.9 list the first-version set of
each kind.

---

## 2. Rules shared by all three kinds

### 2.1 How the profile grows: early devices first, expansion later

The first products will be prototypes from one or two makers, and the
fields that matter will only become clear in use. So the profile is built
to grow without breaking a receiver that knows only the first version.

1. **A small mandatory set per kind, everything else optional** (section
   1.4). A device that has a field says so, by a flag bit on BLE and a
   feature bit or declaration on RadiANT. A receiver that does not know a
   bit ignores it.
2. **Growth is additive.** New fields take new flag bits, new pages or new
   measurement ids (section 2.5). New enumeration values are appended.
   Reserved values read as *unknown* (guideline section 2.2). The profile
   version stays 1 for the whole beta (owner ruling).
3. **Experiments go in the manufacturer range first.** A maker trying a new
   quantity uses a manufacturer measurement id (section 2.5), manufacturer
   pages, parameter ids or event codes, or a Generic Telemetry (`0x60`)
   channel alongside. The apparent-wind recipe
   ([device-profiles.md](device-profiles.md) section 6.1) is the house
   precedent. A field is **promoted** once it has settled: a defined unit
   and range, and evidence from a real device. Promotion gives it a
   standard id or bit. It never adopts the manufacturer encoding in place,
   so an early device is never misread.
4. **A wrong design is retired, not changed.** If use shows that a v1 field
   or page is wrong, it is **retired**: its bit, page or id is never reused,
   and the corrected definition takes a new one. A device stops sending the
   retired item, and a receiver that still knows it simply stops seeing it.
   This gives the beta a way out of an early mistake without a version
   bump. If a whole kind turns out wrong, its provisional device type is
   withdrawn and a new one claimed.
5. **Every enumeration has *Other* and a manufacturer range**, so an
   element or a trigger the draft did not foresee can be reported now and
   named later.
6. **The parameter mechanism carries tuning.** Thresholds, hysteresis and
   dwell times are parameters with descriptors (actuator section 4, bit 2).
   A maker can expose a new parameter in the manufacturer range before it is
   standardised.
7. **Feedback has a path.** The event ring, the counters, and the reserved
   *recording sessions* group (bit 8) are where field data comes from.

### 2.2 Where decisions are made

**RadiANT carries the data and the commands. Decisions are made elsewhere**
(owner ruling 2026-12-14). "Smart" reactions, such as stowing a fairing at
speed, dropping tire pressure for a gravel sector, firming the suspension
when the brake goes on, or adjusting shifting to the terrain, are not
implemented in RadiANT. They run on user devices (a head unit app, a phone
app, a rider's own script on the dongle's MQTT) or in a component maker's
own firmware. This profile lets them happen. It does not define how they
decide.

What the profile does standardise:

| Concern | What is standard | Section |
|---|---|---|
| The data a decision needs | Measurement records: a value with its source, age and validity, so a decision maker never mistakes a stale input for a fresh one | 2.5 |
| The commands that act on it | The kind's commands, with roles and authority as for every actuator | 3.9, 4.9, 5.6 |
| Why something changed | A decision reason on every automatic change, and a **command reason** a controller may attach to its own commands ("terrain", "speed"), recorded in the event log | 2.6 |
| What a component always enforces itself | Guards that do not depend on anyone's algorithm: limits, the lock, valves normally closed, the rider wins, a stale input never trusted | 4.6, 5.8 |

A component **may** have an automatic mode in its own firmware (actuator
section 4, bit 1). That is the maker's algorithm, and the profile asks only
that it report its decisions and respect the guards. An external decision
maker acts as an ordinary controller, with a slot and a role, through the
same commands a rider uses. The rider-wins rule (actuator section 8)
applies to it as to any automation.

The coordinator in the dongle and the host tool **relays data** (for
example a brake's state, with its age, to an aero element that asked for
it) and **runs presets the rider asks for**. It carries no decision rules of
its own. The brake-light relay of section 3.8 maps one signal onto one
existing light command and is the only mapping it carries.

### 2.3 Encoding rules

Types and sentinels follow the guideline (section 2.1: the top three values
of an unsigned type, the bottom three of a signed one). This draft adds
four rules, proposed for the guideline at Phase 1:

1. **Wrapping counters use the whole range and have no sentinels.** An
   application count wraps from `0xFFFF` to `0x0000`, passing through
   `0xFFFD`-`0xFFFF` like any other value. A device that does not keep the
   counter says so by its feature bit or flag, never by a value. A counter
   restarts at 0 only when the component's session id changes (actuator
   section 6), so a receiver that sees a new session id knows a counter
   reset is not a flood of events.
2. **Saturating fields stop below the sentinels.** A uint8 saturates at
   `0xFC` and a uint16 at `0xFFFC`, meaning "this value or more". A sint16
   saturates at `0x8003` and `0x7FFF`. So an age of 2.53 s in 10 ms units
   is sent as `0xFC` ("2.52 s or more"), not as `0xFD` (*not supported*).
3. **Enumerations reserve `0xF0`-`0xFC` for manufacturers**, below the
   sentinels. A 4-bit enumeration uses 15 as *unknown* and 14 as
   *manufacturer*. A 2-bit or 3-bit field defines its own top value.
4. **Absent is not unknown.** When a field can be legitimately empty (a
   tire with no target set), a separate bit says so. *Unknown* stays
   reserved for "should have a value, but none is known".

### 2.4 Page categories and the snapshot sequence

A RadiANT page is 8 bytes. With the page number in byte 0, **7 bytes
remain**, and a page in an `X_AUTH` secured range loses byte 7 to the tag
byte ([radiant-security.md](radiant-security.md) section 3.2). Every page
in this draft fits. Fields that did not fit in the first draft were split
across pages or moved into measurement records.

Every kind sends four categories of page:

| Category | Contents | RadiANT pages | Transmission |
|---|---|---|---|
| Primary state | Everything a live display needs | Page 1 of each kind | Most messages |
| Extended state | Measurements, diagnostics, decision inputs, summaries | Pages 2-15 | Interleaved more slowly, or on request (page 70) |
| Procedure status | Command identity, progress, result | Page 33 (common, section 2.7) | At every change, repeated, and on request |
| Discovery | Capabilities, declarations, limits | Pages 48-49 (common) and 57-59 (kind declarations) | Every 64th message, and on request |

On BLE the same split holds: primary and extended state are flag groups of
the Data characteristic, procedure status is the Status characteristic, and
discovery is Feature, the range characteristics and the parameter
descriptors.

**Snapshot sequence (SEQ).** Bits 0-3 of byte 1 of every state page carry a
4-bit SEQ. The component increments it each time it publishes a new set of
values sampled together. Pages with the same SEQ belong to the same
snapshot, so a receiver can join a pressure from page 1 with a temperature
from page 5 and know they were measured together. Two rules keep the 4 bits
unambiguous: SEQ advances at most once per message, and an extended page is
sent within 15 messages of its snapshot, or not at all (it waits for the
next one). On BLE one notification is one snapshot, so SEQ is not needed
there.

### 2.5 Measurement records

Quantities a kind does not have a fixed field for go in a **measurement
record**, one per page, rotating through the quantities the component
declares. One format serves raw brake measurements, aero decision inputs,
tire ambient pressure and anything promoted later. A new quantity needs a
new id, not a new page.

| Byte | Field |
|---|---|
| 0 | Page number (the kind's record page) |
| 1 | Quantity id (dictionary below; `0xF0`-`0xFC` manufacturer, level **X**) |
| 2-3 | Value: type, unit and sentinels from the dictionary entry for that id |
| 4 | Bits 0-1 validity: 0 valid, 1 provisional (settling, estimated, uncalibrated), 2 stale (older than its timeout), 3 invalid (fault or unavailable). Bits 2-3 source: 0 own sensor, 1 another component (relayed), 2 bridge or host, 3 model or estimate. Bits 4-5 calibration: 0 calibrated, 1 factory values, 2 needs calibration, 3 not applicable. Bit 6 used by the component's automation now. Bit 7 triggered the last automatic decision |
| 5-6 | Age, uint16, 1 ms, saturating at `0xFFFC` (65.5 s or more) |
| 7 | Bits 0-3 SEQ; bits 4-7 reserved |

On BLE the same record (bytes 1-6) is an element of a list in a Data flag
group, preceded by a count.

**Quantity dictionary** (provisional; the field dictionary of guideline
layer 1 holds it from Phase 1):

| Id | Quantity | Type, unit |
|---|---|---|
| 1 | Wheel speed | uint16, 0.01 m/s |
| 2 | Brake applied (relayed from a brake component) | uint16: 0 released, 1 applied |
| 3 | Lean angle | sint16, 0.1 ° |
| 4 | Apparent wind yaw | sint16, 0.001 rad (as the apparent-wind recipe) |
| 5 | Apparent wind speed | uint16, 0.01 m/s |
| 6 | Gradient | sint16, 0.01 % |
| 7 | Air temperature | sint16, 0.01 °C |
| 8 | Lever position | uint16, 0.01 % of travel |
| 9 | Brake line pressure | uint16, 0.01 bar |
| 10 | Brake force | sint16, 1 N |
| 11 | Brake torque | sint16, 0.1 N·m |
| 12 | Deceleration | sint16, 0.01 m/s² |
| 13 | Rotor temperature | sint16, 0.1 °C (rotors reach 300-450 °C, beyond GATT's 0.01 °C Temperature) |
| 14 | Pad remaining | uint16, 0.01 mm |
| 15 | Ambient pressure | uint16, 1 hPa, absolute |
| 16 | Actuator current | uint16, 1 mA |
| 17 | Actuator temperature | sint16, 0.01 °C |
| 18-239 | Reserved | |

Each input a component uses carries **its own** source, age and validity.
A fresh speed and a stale wind reading can sit side by side, and a decision
maker sees which is which.

### 2.6 Decision reasons and command reasons

Every automatic change made by a component's own firmware carries a
**decision reason** (as for suspension) and, through bit 7 of the
measurement record, the input that triggered it. The event that logs it
records the triggering input's value at the moment of decision.

A controller may attach a **command reason** (one byte, optional) to a
Motion or Mode command. Its high nibble is a class (rider, preset, external
automation, service) and its low nibble a detail (for external automation:
speed, terrain, route, schedule, other). The component does not act on it.
It records it in the procedure and in the event, so "pressure dropped to
2.1 bar" in the log can say "external automation: terrain, by the head unit
in slot 3". This is how decisions made outside RadiANT stay explainable.

### 2.7 Common page fields

**Last procedure** (1 byte on a primary page): bits 0-3 the lifecycle state
of actuator section 7 (15 = none since boot), bits 4-7 the controller slot
(15 = none). The full identity is on page 33.

**Page 33, procedure status** (provisional; the broadcast form, which is
untagged. The form tagged towards one controller is longer, and its
carriage is chosen in Phase 0B):

| Byte | Field |
|---|---|
| 0 | 33 |
| 1 | Bits 0-3 lifecycle state; bits 4-7 controller slot |
| 2-3 | Procedure number, low 16 bits (the RadiANT counter, or the BLE procedure id) |
| 4 | Reason for a terminal state other than Completed; for Completed, the completion basis (section 2.8) |
| 5 | Progress, % (0-100; `0xFF` unknown, `0xFD` not supported) |
| 6 | Estimated time remaining, uint8, 1 s, saturating at `0xFC` (`0xFF` unknown, `0xFD` not supported) |
| 7 | Bits 0-3 SEQ; bits 4-7 the class of the command reason (section 2.6) |

### 2.8 Completion basis

The actuator specification defines *Completed* as "done, and the actual
state matches the request". An open-loop element, such as a hobby servo
with no position feedback, cannot know that. So *Completed* carries a
**completion basis** in its reason byte:

| Basis | Meaning |
|---|---|
| 0 Measured | A sensor confirms the state reached |
| 1 Estimated | Counted steps or a model, since the last reference |
| 2 Assumed | Open loop: the declared motion time has passed with no fault seen |
| 3 Already there | Nothing had to move (for example a tire already within tolerance) |

A head unit can then show "100 %" for a measured position and "100 % (not
confirmed)" for an assumed one.

### 2.9 Riding state

The actuator specification says "while riding" means riding mode plus
motion of the component in the last 60 s. That works for suspension. It
does not work for an aero element, a tire or a brake, whose own inactivity
says nothing about whether the bike is moving. So every component has a
**riding state**:

| Value | Meaning |
|---|---|
| Stationary | A trusted source says the bike is not moving |
| Riding | A trusted source says it is moving |
| Unknown | No trusted source, or the source is stale |

The component declares its sources (own wheel sensor, own IMU, a relayed
wheel speed with its age). **Unknown counts as riding** for every rule that
refuses something "while riding". So a component with no source refuses
configuration until the rider confirms at the component (the physical
action of the pairing window) or a relayed speed reads zero. The riding
state is shown on page 52 and in Status.

### 2.10 Security defaults for these kinds

Telemetry stays readable by anyone, as for every kind. For these three
kinds, which can deflate a tire or move bodywork at speed, the defaults are
tighter than the actuator specification's:

| Operation | Minimum |
|---|---|
| Read live telemetry (state pages, Data, Feature, Status) | Public |
| Read history and the controller table | A slot |
| Aero position, stop, mode, lock | A slot paired in the physical-action window (rider remote, coordinator, head unit) |
| Tire set pressure, step, hold, presets, maintain | A slot paired in the window |
| Aero unlock | Configuration app or service tool, paired in the window, stationary |
| Tire installation limits (section 5.4) | Configuration app or service tool, paired in the window, stationary |
| Brake configuration and calibration | Configuration app or service tool, paired in the window, stationary |
| Use a brake state to drive automation | A verified, fresh source (section 3.8) |

**Open pairing** (actuator section 10.2) stays available for these kinds
only for **observation and declared bench setups**. A component that admits
open-pairing controllers with any motion or configuration role sets a
*bench configuration* flag in Feature, and a head unit shows it. This is
narrower than the fourth-round ruling, which leaves the open-pairing role
to the manufacturer for `0x73`/`0x74`. It is owner question 11.

### 2.11 Group operations

A preset or a coordinated command over several components (front and rear
tire, or tires and suspension) has a **group procedure** in the coordinator
and one procedure per member.

- While any member is non-terminal, the group shows the least advanced
  member state. A rear tire *pending: waiting for wheel speed* keeps the
  group *pending*, even if the front is *completed*.
- When all are terminal, the group is *Completed* if all completed,
  *Partially completed* if at least one completed, and otherwise the
  terminal state shared by all members, or *Failed* if they differ.
- The coordinator reports **each member's outcome** as (component, state,
  reason or basis), on its result topic and in the host tool. A head unit
  can then show "front 2.0 bar, rear waiting for speed".
- Each member's own page 33 and Status carry its own procedure as usual.

---

## 3. Brake (kind 3)

### 3.1 Scope: report, never actuate

A brake component **reports**. It never applies or releases braking force
because of a wireless command, and nothing it reports may be the only input
to a safety function.

- **Actuation and any ABS modulation stay on the brake's own wired path.**
  Every shipping electronic brake system found in the research is wired
  (Bosch eBike ABS, Blubrake, Magura cut-off switches). The one wireless
  brake research system (Saarland) did not ship.
- **Motor cut-off stays wired.** An e-bike's brake cut-off switch to the
  motor controller is not replaced by this profile. A motor controller may
  *also* listen, for logging.
- **Reported state is advisory.** A brake light, a head unit, or an
  automation that acts on it must stay safe if the report is late, lost or
  forged.

**Advisory inputs to braking are deferred.** Anti-lock functions that might
one day take an input through this protocol need a concrete implementation
and a safety case first. No command class or opcode is allocated. One rule
is recorded for any future proposal: an input may only **raise** a safety
margin ("low grip ahead: use the more sensitive ABS mode"), never lower
one, and never apply or release a brake.

### 3.2 One component per brake

A front and a rear brake are two components, each with its own device
number and service instance. A group ties them, as for fork and shock. The
**wheel** is a declaration: front, rear, other (a tandem or a trailer). An
ABS unit reports on the component of the brake it modulates. Bosch's ABS,
for example, modulates only the front brake and watches the rear wheel for
lift.

### 3.3 Three signals: demand, engagement, effort

What the rider asks and what the brake does are different, and they come
from different sensors. Today's products each measure one of them: a lever
switch measures demand, a force or torque sensor measures effort, and an
ABS unit knows its control state. None reports all three. The brake reports
them separately:

| Signal | Meaning | Typical sources |
|---|---|---|
| **Demand** | The rider is operating the lever | Lever switch (in most e-bike levers a Hall switch and a magnet, binary), lever position sensor |
| **Engagement** | The brake is actually engaged: pads on the rotor | Line pressure above a threshold, caliper force, rotor torque |
| **Effort** | How hard: measured or estimated magnitude | Lever travel, line pressure, force or torque, normalised to the declared full scale |

- Each signal declares its **source** (section 3.10), or *not supported*.
- A **lever switch alone** is a complete minimum implementation: demand from
  the switch, engagement and effort not supported. A switch's polarity varies
  by maker, so the component reports the logical *demand*, never the raw
  contact.
- Under ABS, demand stays on while engagement and effort vary. Reporting them
  apart is what lets a log show an intervention.
- **Deceleration is not a brake signal.** A deceleration says the bike
  slowed, not which brake did it, so it is never a source of demand or
  engagement for one brake. A light's own IMU brake (as on most tail lights
  with a brake function today) stays the light's local source
  (`RADIANT_LIGHT_OVR_BRAKE_LOCAL`). Deceleration may still be a measurement
  record (id 12) on a brake that has one.

The **application signal** is engagement if the brake senses it, and demand
otherwise. The application count, the change age and the application
summaries follow it.

### 3.4 Who uses the data

| Consumer | What it uses | Latency that matters |
|---|---|---|
| Brake light (own bike only) | Application signal | Report latency, end to end (section 3.7) |
| Head unit, phone, dongle (ride analysis) | Application summaries, ABS episodes, counters | None: pages, events and history |
| An external automation (a head unit app that firms the suspension on braking) | A **verified, fresh** application signal (section 3.8) | Report latency |
| Rider display (as on Bosch Kiox) | ABS ready, fault, mode; the last braking's duration and distance | Class D |
| Service tool | Pad wear, rotor temperature, calibration, fault history | Class D |

### 3.5 What a first brake must have

| | Level | Items |
|---|---|---|
| Live data | **M** | Demand or engagement (at least one), their validity, application count, change age, fault (page 1) |
| | **O** | Effort (page 1); ABS state on page 1 and ABS detail on page 2; application summaries (pages 3-5); measurement records (page 6) |
| Control | **M** | Query (feature, declarations, state, parameters) |
| | **O** | Configuration (thresholds, wheel circumference, ABS mode); service (calibration, counter reset) |
| Declarations | **M** | Wheel; demand source; engagement source; report latency class; report refresh interval |
| | **C** | Effort source and full scale (if effort is reported) |
| Common | **M** | Fault, battery, discovery, session id |
| Later | | Recording sessions (high-rate traces), braking work (layout fixed on page 5), advanced diagnostics |

### 3.6 Pages

**Page 1, brake state (M).** Byte 7 is kept free so page 1 can be put in an
`X_AUTH` secured range for the verified path (section 3.8).

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ. Bits 4-5 demand, bits 6-7 engagement, each: 0 released, 1 applied, 2 not available (sensor fault or calibrating), 3 not supported |
| 2-3 | Application count, uint16, wrapping (section 2.3 rule 1). +1 at each new application. An observer that missed a short press still sees that one happened |
| 4 | Change age: time since the application signal last changed, uint8, 10 ms, saturating at `0xFC` (2.52 s or more) |
| 5 | Effort, %, 0-100 (`0xFD` not supported, `0xFE` not available, `0xFF` unknown) |
| 6 | Bits 0-2 ABS state: 0 not fitted, 1 ready, 2 intervening, 3 fault (normal braking remains), 4 off by rider, 5 unavailable (for example a wheel-speed sensor lost), 7 unknown. Bit 3 fault present (details on page 53). Bit 4 calibration needed. Bits 5-7 reserved |
| 7 | The `X_AUTH` tag byte when page 1 is secured; otherwise `0xFF` |

The ABS *intervening* state is a live flag, separate from the fault, as in
motorsport ABS units that carry "ABS active", the lamp and the brake switch
as separate signals.

**Page 2, ABS detail (O, bit 16).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ; bits 4-7 reserved |
| 2 | ABS mode: the manufacturer's mode number. Names come from the parameter descriptors, so a head unit can show "Trail" without a table of its own |
| 3-4 | ABS episode count, uint16, wrapping. An **episode** is one continuous intervention, from the first pressure release to the end of control |
| 5-6 | Modulation cycle count, uint16, wrapping. One release-and-reapply cycle within an episode |
| 7 | Wheel-lift count, uint8, wrapping |

Bosch displays "how often ABS activates" without defining it. This profile
defines both counts, so a figure means the same on every device.

**Pages 3-5, application summary (O, bit 17; page 5 bit 18).** One summary
per application, sent after it ends, repeated, and logged as an event. The
pages of one summary share the application number.

| Page | Bytes 1-7 |
|---|---|
| 3, timing | 1-2 application number (the count value it started with); 3-5 start, uint24, 10 ms of device uptime (the session id says which boot); 6-7 duration, uint16, 10 ms, saturating (`0xFFFF` while still applied) |
| 4, result | 1 application number, low byte; 2 peak effort, %; 3 ABS episodes during it, uint8, saturating; 4-5 entry speed, uint16, 0.01 m/s; 6-7 exit speed, same unit (speeds need a speed source, **C**) |
| 5, distance and work | 1 application number, low byte; 2-3 distance, uint16, 0.1 m (what the Bosch Kiox shows); 4-5 braking work, uint16, 10 J (layout fixed now; a device without it sends *not supported*); 6-7 reserved |

**Page 6, measurement records (O, bit 19)**, the format of section 2.5,
rotating through the raw quantities the brake declares: lever position,
line pressure, force, torque, deceleration, rotor temperature, pad
remaining. Each record carries its own validity and calibration state.

**High-rate data stays off the broadcast.** Research instruments sample
brake force or torque at 100-1000 Hz. That is a logging stream for the
reserved *recording sessions* group, fetched over a BLE connection or a
RadiANT burst transfer.

On BLE, `Brake Data` carries the same fields as flag groups: page 1's fields
are always present, the others behind their flags.

### 3.7 Report latency, end to end

The actuator specification's latency classes measure a **command** to the
actuator. A brake has no command on its hot path, but it has a **report**
path. A brake component therefore declares a **report latency class**,
using the same letters.

- The target for a brake light is **50 ms P95, provisional and
  experimental**. It is measured over the **complete path**: from the
  physical application (the switch edge) to the light's output changing,
  including the relay, its repeats, and packet loss. A 4 Hz page alone gives
  up to 250 ms.
- **No standard sets this figure.** UN R48 says only that stop lamps light
  when the braking system signals, and StVZO section 67 allows a brake-light
  function on a bicycle tail light with no timing at all. The 50 ms target
  is this project's own. The scale that matters: fast-rising lamps shorten a
  following driver's reaction by about 130-170 ms against slow incandescent
  ones, so a relay that adds much more than 50 ms gives back most of what a
  modern lamp gains.
- On RadiANT a component transmits only in its own slot. So a brake either
  runs a fast channel period, or uses the option Phase 0B may provide: a
  change sent on the next fast-grid opportunity. An application edge is
  repeated on the next messages, so one lost packet costs one period, not a
  whole application.
- On BLE, the application signal goes out as a notification at once on a
  connection, and as an advertising update for observers.

### 3.8 The brake-light relay and automation

A coordinator (the dongle, or a host tool) may relay a brake's application
signal to lights as the Bike Lights page 34 Brake Override. This is a
**relay**, not a decision (section 2.2): it maps one signal onto one
existing light command. It behaves as follows.

0. **Own bike only.** A brake lights the lights of its own bike: those on the
   same light network as the coordinator. It never reaches another rider's
   lights. Group sync across riders ([device-profiles.md](device-profiles.md)
   section 3.21) carries the blink phase only, never a brake state.
1. **Any brake lights it.** The light is on while any paired brake reports
   applied. Releasing one brake does not cancel another.
2. **Refresh while applied.** While a brake reports applied, it sends page 1
   at least every *report refresh* interval (declared; at most 100 ms on a
   class B link). The coordinator re-sends page 34 *force* at least every
   1 s, so a long application stays lit past a light's override cap.
3. **Stale reports expire.** A brake not heard for 3 refresh intervals while
   applied counts as released, and the coordinator counts a *brake input
   lost*.
4. **A missed release still clears.** When every brake is released or
   stale, the coordinator sends *cancel* three times (index-0 commands are
   broadcast and unacknowledged). If all three are lost, the light's own cap
   ends the override: 5 s in RadiANT lights
   ([device-profiles.md](device-profiles.md) section 3.21). The ANT+ profile
   gives the override no length, so a foreign light's cap is unknown, which
   is why the coordinator always cancels.
5. **A missed press still shows.** An application count that advanced while
   page 1 shows released (a press entirely between two received pages) gives
   a pulse of 500 ms, so the light still flashes.
6. **Optimistic for the light, verified for automation.** The light acts at
   once on an unverified page 1, because a forged brake light only annoys,
   and the expiry and the cap bound it. An **automation** acts only on a
   verified, fresh application signal: on RadiANT, page 1 under `X_AUTH`
   with the bike's group key, verified within the freshness limit; on BLE,
   a notification on a bonded, encrypted link. `X_AUTH`'s verdict arrives
   W to 2W-1 messages later ([radiant-security.md](radiant-security.md)
   section 3.2), which is why the light does not wait for it. If a verdict
   fails, the coordinator cancels the override and counts the forgery.

### 3.9 Commands, events, parameters

- **Commands**: Query, Configuration and Service only. *Set ABS mode* is a
  Mode command, refused while riding (section 2.9). Calibrate effort zero
  and full scale (service). Reset service counters (service). There is
  **no Motion class**.
- **Communication-loss behaviour**: not applicable, because nothing moves.
  Declared as *Hold*.
- **Events**: application (the summary), ABS episode, ABS fault and
  recovery, pad wear low, over-temperature, sensor fault, calibration
  changed.
- **Parameters** (standard ids from Phase 1): engagement threshold (% of
  effort, or a pressure), wheel circumference (for speed and distance),
  report refresh interval, pad-wear warning level, over-temperature warning
  level.

### 3.10 Declarations and feature bits

Declared in Feature and on pages 57-59:

- **Wheel** (M): front, rear, other.
- **Demand source** (M): lever switch, lever position sensor, other,
  not supported.
- **Engagement source** (M): line pressure threshold, caliper force, rotor
  torque, other, not supported. At least one of demand and engagement is
  supported.
- **Effort source and full scale** (C): lever travel (%), line pressure
  (bar), force (N), torque (N·m).
- **Measured quantities** (O): the measurement ids page 6 rotates through.
- **Report latency class** (M) and **report refresh interval** (M).

Kind-specific feature bits: 16 ABS detail, 17 application summaries, 18
distance and work, 19 measurement records, 20-31 reserved.

### 3.11 Security notes

A **forged application** can light someone's brake light. Section 3.8 bounds
that (expiry, the cap) and keeps it away from automation (the verified path
only). A brake light follows its brakes through the coordinator, which
pairs them by device number.

---

## 4. Active Aero (kind 4)

### 4.1 Scope

An **aero element** is one moving aerodynamic part, or a set of parts that
always move together: helmet vents, a deployable fairing or panel, a
spoiler or wing, an airbrake, a bar or cockpit position. One element is one
component, with its own device number. A group ties the elements of one
bike, as for fork and shock. A helmet is a component like any other.

This is the least mature of the three kinds. The research found one
automatic bicycle example, a vented helmet research prototype driven by a
hobby servo with no position feedback. So the draft stays **mechanically
neutral**: it says what an element declares and reports, and leaves the
mechanism and any control algorithm to the maker (section 2.2). The
patterns come from car shutters and spoilers, motorcycle active aero and
the 2026 Formula 1 movable wings (section 11).

### 4.2 Race rules

No major race body found allows moving aerodynamic parts. The UCI forbids
added fairings and aerodynamic devices (article 1.2.034), and technical
innovations need its prior approval. World Triathlon and IRONMAN forbid
equipment that reduces air resistance. The IHPVA rules forbid powered
aerodynamic devices and geometry that changes during use. So every element
has a **lock** (section 4.5).

**A locked element is not thereby legal.** The lock says the element will
not move. Whether the element is allowed in a given race at all is for the
race's officials. No field, name or display text of this profile may say or
imply "race legal".

### 4.3 Declarations: geometry, effect, feedback

Each element **declares** what it is and how it moves, so a head unit can
show an element it has never seen and an external decision maker can reason
about it:

| Declaration | Level | Values |
|---|---|---|
| Element type | M | Vent, fairing or panel, spoiler or wing, airbrake, cockpit position, other; manufacturer range |
| Position range | M | 0-100 %. 0 % is the declared **home** end (for most elements the lowest profile); the declaration says which physical end it is |
| Supported positions | M | Continuous (with a resolution in %), or a list of discrete positions |
| Position list | C (discrete) | Up to 16 entries: position %, a **semantic id** (Home, Deployed, Intermediate, Open, Closed, Custom *n*), and a manufacturer name through the parameter descriptors |
| Effects | M | Two bitmasks, *rises when moving towards 100 %* and *falls when moving towards 100 %*, over: drag, cooling, side force (crosswind sensitivity), stability, downforce, noise, other. A vent: cooling and drag rise. A fairing: drag falls, side force rises |
| Feedback | M | None (open loop), estimated (counted steps or a model, with a reference routine), measured (a sensor) |
| Motion time | M | Two values in ms: home to 100 %, and 100 % to home. Asymmetric times are allowed from the start |
| Power-loss behaviour | M | What the **mechanism** does with no power: holds, returns to home, goes to 100 %, unknown (a back-drivable servo). A property of the hardware, separate from any commanded fallback |
| Fallback position | M | Where the element goes when **commanded** to fall back (communication loss, an input lost, low battery): a position %, or *hold*. **No default**: a maker must declare it. A vent may fall back open, because open is the cooling-safe state |
| Lock position | M | Where the element holds while locked: a position %, or *where it is*. It must be a position the element can ride in indefinitely |

### 4.4 Position: requested, estimated, measured

The primary page reports **requested** and **current** position separately,
with the **basis** of the current one:

| Basis | Meaning | Example |
|---|---|---|
| Measured | A sensor reads it | Potentiometer, encoder, a smart servo's position report |
| Estimated | Counted or modelled since the last reference | A stepper with a referencing run, as car flap motors have |
| Assumed | The commanded position, after the motion time, with no confirmation | A hobby servo |
| Unknown | Nothing is known | An estimated element before its reference run, or after power loss with a back-drivable mechanism |

A *Completed* procedure carries the same basis (section 2.8). An element
with estimated position reports *unknown* until its reference routine has
run, and may run it at power-up, as car shutter motors do.

### 4.5 The lock

The lock is an **inhibit flag, independent of the mode**. A locked element
keeps its mode (manual or automatic) and resumes it when unlocked, but
nothing moves it while locked.

| Lock state | Meaning |
|---|---|
| Unlocked | |
| Lock requested | Accepted, not started |
| Moving to lock position | The one motion allowed while locked |
| Locked, verified | At the lock position, measured or estimated |
| Locked, not verified | At the lock position by assumption (open loop, or after a restart without a reference) |
| Lock failed | The lock position was not reached (jam, fault). A fault event is raised |

Rules:

- **Locking** is a Mode command, allowed while riding. **Unlocking** is a
  Configuration command from a windowed configuration slot, refused unless
  the riding state is stationary (sections 2.9 and 2.10).
- **The lock persists across power loss** (NVM), unlike the modes. A battery
  swap does not unlock a bike before a race.
- **The lock beats the commanded fallback.** While locked, communication
  loss, an input lost or a low battery move nothing. A locked element holds.
- **Power loss is mechanical.** If the power-loss behaviour moves the
  element away from its lock position, nothing can stop that. At restart a
  locked element reports *moving to lock position*, returns to it, and
  then reports *locked, verified*, *locked, not verified* or *lock failed*.
- **Lock and fallback may differ.** A maker that declares a lock position
  other than its fallback position accepts that a locked element will not
  fall back. That is why section 4.3 requires the lock position to be safe
  to ride in indefinitely.
- A **signed lock state** that an official could trust is deferred
  (guideline section 4.5). The nearest precedent, Formula 1's wing position
  sensors wired to the FIA's standard ECU, is a wired, sealed system, not a
  radio claim.

### 4.6 Automatic mode and the guards

A component may have its own automatic mode (common bit 1): the maker's
algorithm, in the maker's firmware. Smarter decisions (from route, terrain,
power or a rider's plan) run on user devices and act through commands
(section 2.2). Either way, the profile standardises the **inputs** and the
**reporting**, not the algorithm.

- **Inputs** are measurement records (section 2.5), each with its own
  source, age and validity, on page 2. Bit 6 marks the inputs the
  automation is using, and bit 7 the one that triggered the last change.
- **Each automatic change** carries a decision reason: speed, braking,
  cornering, crosswind, gradient, temperature, rider, input lost, battery,
  fault, lock, other, manufacturer.
- An external decision maker's commands carry a **command reason** (section
  2.6).

Guards every element enforces, whoever decides:

1. **An input older than its timeout is not used.** If an input the
   automation needs goes stale, the element goes to its fallback position
   (reason *input lost*). It may keep running on its own fresh sensors.
2. **The rider wins** (actuator section 8, rule 1). A rider command overrides
   automation until the override ends.
3. **No oscillation.** Automation keeps a minimum dwell between changes, a
   parameter. Cars do the same: a McLaren P1 wing raises at 130 km/h,
   lowers at 50 km/h, and waits 5 s against cycling.
4. **Power-up**: the element starts at its fallback position (or its lock
   position, if locked) and makes no automatic move until its inputs are
   fresh.

**Recommended defaults** for a maker's automation (not requirements, since
effects differ by element): no change that raises side force or lowers
stability while braking or leaning past a threshold; deploy and stow
thresholds as a pair with hysteresis.

### 4.7 What a first aero element must have

| | Level | Items |
|---|---|---|
| Live data | **M** | Mode, requested position, position and its basis, moving, lock state, fault, last procedure (page 1) |
| | **C** | Decision reason and input records on page 2 (with automatic mode) |
| Control | **M** | `MOVE_TO(%)` and `SET_POSITION(semantic id)`, `STOP`, `LOCK`, `UNLOCK` |
| | **O** | `SET_MODE(MANUAL \| AUTO)`, `APPLY_PRESET`, `CALIBRATE` (reference run), `CLEAR_FAULT` |
| Declarations | **M** | Element type, range, supported positions, effects, feedback, motion times, power-loss behaviour, fallback position, lock position |
| Common | **M** | Fault, battery, discovery, authenticated control |
| Later | | Signed lock state; cycle counter. Actuator current and temperature exist now as **O** measurement ids 16-17 |

### 4.8 Pages

**Page 1, element state (M).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ. Bits 4-7 mode: 0 manual, 1 automatic, 2 transport, 3 service, 4 degraded, 14 manufacturer, 15 unknown |
| 2 | Requested position, % (0-100; `0xFF` no request since boot) |
| 3 | Position, % (0-100; `0xFF` unknown, `0xFE` not available) |
| 4 | Bits 0-1 basis: 0 measured, 1 estimated, 2 assumed, 3 unknown. Bit 2 moving. Bit 3 fault present. Bit 4 rider override active. Bit 5 at fallback by rule. Bits 6-7 reserved |
| 5 | Bits 0-2 lock state (section 4.5: 0 unlocked to 5 lock failed; 7 unknown). Bits 3-7 reserved |
| 6 | Decision reason of the last automatic change (section 4.6; `0xF0`-`0xFC` manufacturer) |
| 7 | Last procedure (section 2.7) |

The semantic position is not sent: a receiver derives it from the position
and the declared position list.

**Page 2, input records (C, automatic mode; bit 16)**: section 2.5's format,
rotating through the inputs the element uses.

### 4.9 Commands, latency, failure

- **Commands**: `MOVE_TO(%)`, `SET_POSITION(semantic id)`, `STOP`,
  `CANCEL`, `LOCK` (Mode), `UNLOCK` (Configuration), and the optional set
  of section 4.7. A target outside the supported positions is *rejected:
  out of range*, never rounded. An element with discrete positions accepts
  only those.
- **Latency class**: C (150 ms) is expected for most elements. An element
  whose maker's automation reacts to braking declares B.
- **Communication loss**: *Hold* by default. An element may declare
  *fallback after T*. Locked elements hold (section 4.5).
- **Battery**: below the low threshold the element goes to its fallback
  position and stays there (*blocked: battery* for other moves), unless
  locked.
- **Events**: change (with the reason, the triggering input and its value),
  lock state change, fallback entered (with the reason), reference run,
  jam, fault.
- **Parameters** (standard ids from Phase 1): minimum dwell, input timeout,
  maximum moves per minute (wear and battery). A maker's automation
  thresholds are manufacturer parameters until they settle.

### 4.10 Feature bits

16 input records page; 17-23 reserved; 24-31 automatic triggers the maker's
automation uses (speed, braking, cornering, crosswind, gradient,
temperature, two reserved), for display only.

---

## 5. Tire Pressure Actuator (kind 5)

### 5.1 Scope and what already exists

A **tire pressure actuator** changes a tire's pressure on command, while
riding or stopped. Unlike brakes and aero, this has shipped on bicycles, so
the draft starts from real devices (section 11):

- **Gravaa KAPS.** A membrane pump in each hub, driven by wheel rotation,
  with a clutch. It inflates only above about 7 km/h, at roughly 1 bar per
  km. Deflation is near instant and works at a standstill. Bar buttons step
  the pressure, and the inflate and deflate steps can differ. Garmin and
  Wahoo show current and target pressure. The maker went bankrupt in
  January 2026, and in April 2026 the UCI declared it ineligible.
- **Scope Atmoz.** An air reservoir in the hub, filled by hand pump, with a
  mechanical valve and two wireless buttons, at about 0.5 bar/s either way.
  The UCI approved it in 2022, on the basis of no motors or compressors.
- **Truck and tractor central tire inflation (CTIS).** Fixed modes with a
  speed cap each, pressure measured with the line static, a check 30 s
  after each change, a fault when a change outlasts its allowed time, and a
  shut-off when a leak outruns the pump. SAE J1939 carries target and
  current pressure per channel, a mode and fault flags.

**Direction is a capability.** A device may only add pressure (a pump or a
cartridge that tops up), only remove it (a vent valve), or do both. Each
declares which, and a one-way device implements the part that applies.

### 5.2 One component per tire, measuring what it controls

- **One component per tire**, with the **wheel** declared. A group ties
  front and rear. A hub pair that works as master and slave (KAPS) is still
  two components. A box that drives both tires exposes two service
  instances (actuator section 5).
- **Pressure sensing is mandatory.** The component measures the pressure it
  controls. Without that it cannot enforce a floor or a ceiling. A separate
  TPMS sensor may be an extra input, with its age, but never the only guard.
- **Gauge pressure**, relative to ambient, as every bicycle gauge and TPMS
  reads it. Ambient pressure is an optional measurement record (id 15),
  because altitude changes gauge pressure.

### 5.3 Measurement quality

A pressure is only as useful as the device's confidence in it. Some
mechanisms measure only when the valves are closed and the air has settled,
as CTIS does. So measurement quality is part of the mandatory set.

| Item | Where | Level | Purpose |
|---|---|---|---|
| Measurement validity | Page 1 | M | 0 valid; 1 provisional (settling, or measured while flowing); 2 unavailable (for example mid-change on a device that cannot measure then); 3 faulted |
| Measurement age | Page 1 | M | Time since the reading was taken, so a stale value is visible |
| Last verified pressure, and its age | Page 2 | M | The last reading taken static and settled, kept apart from provisional readings |
| Accuracy | Declaration | M | ± hPa, or ± % of reading, as the maker states it (bicycle sensors are published at ±1-2 %) |
| Resolution | Declaration | M | hPa. Targets are taken at this resolution |
| Minimum tolerance | Declaration | M | The tightest tolerance the device can deliver. A configured tolerance below it is refused |
| Measurement mode | Declaration | M | Continuous, or static only (valid between operations) |
| Settle time | Declaration | C (static only) | ms after a change before a reading is valid |

### 5.4 Pressure limits

There is no universal bicycle pressure limit. The ISO/ETRTO hookless
recommendations, as Schwalbe publishes them, run from 5.5 bar for 18-24 mm
tires down to 1.5 bar for 75-84 mm. The tire's and the rim's own maxima
apply as well, and the lowest one wins. Some rim makers publish their own
figures by tire width, some above 5 bar. Hooked rims follow the tire's and
the rim's markings. No standard minimum exists. So the protocol carries
limits and never fixes them. Four kinds of limit exist:

| Limit | Set by | Where |
|---|---|---|
| **Hardware** | The device: what its pump, valve and sensor can do | Declaration (M) |
| **Installation** | The owner, for the tire and rim actually fitted: the lowest of the tire's maximum, the rim's maximum and the width table that applies; and a floor for burping and rim roll on that setup | Configuration parameters (M), set in the window by a configuration app, stationary |
| **Operating** | The rider: a narrower band for normal use (for example road 4.5-5.0 bar) | Configuration parameters (O) |
| **Effective** | The component: the intersection of the three | Page 3 (M), enforced locally |

- **Installation limits are required before any change.** Until they are
  set, every pressure change is *blocked: not configured*, and page 3 says
  so. A head unit can then lead the owner to the setup screen. The device
  never ships with an assumed rim limit.
- Installation limits must lie inside the hardware limits, and operating
  limits inside installation limits. A configuration that breaks that is
  refused.
- The component enforces the effective limits itself, whoever commands it.

### 5.5 Declarations

| Declaration | Level | Values |
|---|---|---|
| Wheel | M | Front, rear, other |
| Directions | M | Inflate, deflate, both (also feature bits 16 and 17) |
| Inflation source | C (inflate) | Wheel-driven pump (with its minimum speed), electric pump, refillable reservoir, single-use cartridge, other |
| Deflation method | C (deflate) | Vent to ambient, return to reservoir, other |
| Nominal rates | M | Inflate and deflate, in hPa/s. A wheel-driven pump also gives hPa/km |
| Measurement quality | M | Section 5.3 |
| Hardware floor and ceiling | M | hPa |
| Valves normally closed | M | Must be *yes*: power loss never vents a tire. Declared so a tool can check it |

### 5.6 Commands and target behaviour

| Command | Class | Level | Meaning |
|---|---|---|---|
| `SET_PRESSURE(target)` | Motion | M | Absolute: go to *target* hPa. The primary command. Safe to repeat |
| `HOLD` | Motion | M | Close the valves, stop the pump, and set the target to the last valid pressure |
| `CANCEL` | Motion | M | End the current procedure; the same as `HOLD` for this kind |
| `STEP(up \| down)` | Motion | O | Move the **target** by the configured step (the up and down steps may differ). Carries the request sequence of actuator section 6 |
| `APPLY_PRESET(n)` | Mode | O | A stored pressure (Road, Gravel, Cobbles, Wet, Custom *n*) |
| `SET_MODE(MANUAL \| MAINTAIN)` | Mode | O | Section 5.7 |
| `LOCK`, `UNLOCK` | Mode, Configuration | O | Section 5.7 |
| `SET_PARAMETER` | Configuration | M | Installation limits (M), and the optional parameters of section 5.11. Refused unless stationary |

**Every case defined:**

| Situation | Behaviour |
|---|---|
| Target outside the effective limits | *Rejected: out of range*. Never clamped: a clamp would let a head unit show a pressure the tire will never reach |
| Target needs a direction the device lacks | *Rejected: direction not supported* (refines `0x03` Invalid Parameter). A deflate-only device refuses a target above the current pressure; `STEP(up)` on it likewise |
| Target finer than the resolution | Taken at the nearest resolution step, and the accepted target is reported |
| Installation limits not set | *Blocked: not configured* |
| Target already within tolerance | *Completed* at once, basis *already there* |
| First `STEP` with no target set | Based on the current pressure, if valid and no older than the step basis age (a parameter). Otherwise *blocked: measurement stale* |
| Duplicate request (same procedure identity) | The existing procedure's result is returned; nothing runs again (actuator section 6) |
| New command during an active change | The common supersession rule: the old procedure ends *superseded*, and the new target applies from the current state |
| Measurement invalid or stale when a change would start | *Blocked: measurement stale*. The device may first take a static reading, inside the command's validity |
| Sensor fails during a change | Valves close; the procedure ends *failed: sensor*; a fault is raised |
| Waiting for wheel speed (a wheel-driven pump) longer than the command's validity | *Expired*. While waiting it is *pending* with the reason *waiting for wheel speed*: waiting is not failing |
| A change runs past its execution limit | Valves close; *failed: timeout* |
| Reservoir or cartridge exhausted mid-change | Valves close; *failed: reservoir empty*, with the pressure reached |

**Validity and execution are separate limits.** The command's maximum age
(actuator section 6) governs how long it may wait to **start**: a pending
change older than that is *expired*. The **execution limit** governs how
long it may **run** once started: a parameter, by default derived from the
declared rate and the size of the change. A wheel-driven pump may need a
minute to finish a change that a controller would not wait a minute to see
begin.

### 5.7 Modes

| Mode | Level | Behaviour |
|---|---|---|
| Manual (default) | M | Changes only on command |
| Maintain | O (inflate-capable only) | The component's own firmware keeps the pressure in a band around the target: tops up a slow leak, temperature and altitude drift. Never deflates on its own unless it declares *maintain both ways* |

Plus the common modes: transport, service, storage, degraded. A **lock**
(optional, bit 21) inhibits every change, persists across power loss, and
is set and cleared as for aero. Unlike aero it is not mandatory, because
the UCI has authorised pressure management systems in road racing.

Pressure changes from route, terrain or a ride plan are **not part of the
component** (section 2.2). A user device makes them through `SET_PRESSURE`,
with a command reason such as *external automation: terrain*.

### 5.8 Safety rules

These are guards the component enforces itself, whoever commands it.

1. **Valves are normally closed.** Losing power, the battery or the radio
   never vents a tire.
2. **Every change is bounded** in amount and time: at most the *maximum
   change per command* parameter, and at most the execution limit. There is
   no open-ended "deflate while held".
3. **Effective limits are enforced at the component** (section 5.4).
4. **Communication loss: Hold.** An executing change finishes, because it is
   bounded. Then nothing more happens until a command arrives. Maintain mode
   keeps running on the device's own sensor.
5. **Low battery: Hold.** Valves closed, and new changes *blocked: battery*.
   Holding is the safe state.
6. **Leaks.** A falling pressure faster than the *leak threshold* raises a
   *leak* event and fault. If a loss outruns the inflation rate, inflation
   stops, so a reservoir or a battery is not emptied into a hole (the CTIS
   rule). Topping up through a puncture is not offered in v1.
7. **Measure before trusting.** A change starts only from a valid, fresh
   measurement (section 5.6). A device that measures only static verifies
   the result after its settle time before reporting *completed, measured*.
8. **Waiting is not failing.** A wheel-driven pump below its minimum speed
   leaves the procedure *pending: waiting for wheel speed* until it can run
   or the command's validity ends.

### 5.9 What a first tire actuator must have

| | Level | Items |
|---|---|---|
| Live data | **M** | Pressure, validity, measurement age, target and *target set*, activity, mode, fault (page 1); last verified pressure, last procedure (page 2); effective limits (page 3) |
| | **C** | Reservoir page 4 (reservoir or cartridge source) |
| | **O** | Thermal and rates page 5; measurement records page 6; estimated time remaining (page 33) and inflation capacity (page 4) |
| Control | **M** | `SET_PRESSURE`, `HOLD`, `CANCEL`; installation limits |
| | **O** | `STEP`, presets, maintain, lock |
| Declarations | **M** | Wheel, directions, rates, measurement quality, hardware limits, valves normally closed |
| | **C** | Inflation source, deflation method |
| Common | **M** | Fault, battery, discovery, authenticated control |
| Later | | Pump energy, valve and pump cycle counters, sealant detection, temperature-compensated cold pressure |

### 5.10 Pages

Pressure is **uint16 in hPa** (1 hPa = 1 mbar), gauge, over 0-65.5 bar.
This follows the deployed ANT+ tire pressure sensors rather than the GATT
Pressure type (uint32, 0.1 Pa, absolute). Rates are **sint16 in hPa/s**,
positive while inflating.

**Page 1, tire state (M).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ. Bits 4-7 activity: 0 idle, 1 inflating, 2 deflating, 3 measuring (settling), 4 pending (the reason is on page 33), 14 manufacturer, 15 unknown |
| 2-3 | Pressure, hPa |
| 4-5 | Target, hPa. Meaningful only when *target set* is 1 |
| 6 | Bits 0-1 measurement validity (section 5.3). Bit 2 target set. Bit 3 fault present. Bit 4 locked. Bits 5-7 mode: 0 manual, 1 maintain, 2 transport, 3 service, 4 degraded, 5 storage, 7 unknown |
| 7 | Measurement age, uint8, 0.25 s, saturating at `0xFC` (63 s or more) |

**Page 2, verification and procedure (M).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ. Bits 4-7 source of the current target: 0 none, 1 rider, 2 preset, 3 coordinator, 4 external automation, 5 maintain (loss), 6 maintain (temperature or altitude), 7 safety stop (leak), 14 manufacturer, 15 unknown |
| 2-3 | Last verified pressure, hPa |
| 4 | Age of the verified pressure, uint8, 1 s, saturating at `0xFC` |
| 5 | Last procedure (section 2.7) |
| 6 | Bit 0 installation limits set. Bits 1-7 reserved |
| 7 | Reserved |

**Page 3, effective limits (M).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ; bits 4-7 reserved |
| 2-3 | Effective floor, hPa (`0xFFFE` not available: installation limits not set) |
| 4-5 | Effective ceiling, hPa (the same) |
| 6-7 | Configured tolerance, hPa |

**Page 4, reservoir (C, bit 19).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ; bits 4-7 reserved |
| 2 | Reservoir level, % of usable charge. 0 means no inflation is possible |
| 3-4 | Reservoir pressure, uint16, 10 hPa (to 655 bar, for a CO2 cartridge) |
| 5 | Cartridges left |
| 6-7 | Estimated inflation capacity: how much this tire's pressure could still rise, hPa (O) |

**Page 5, thermal and rates (O, bit 20).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ; bits 4-7 reserved |
| 2-3 | Tire air temperature, sint16, 0.01 °C (GATT Temperature). Pressure rises about 0.17 bar per 10 °C |
| 4-5 | Rate, sint16, hPa/s, measured while changing |
| 6-7 | Leak rate, sint16, hPa/min, estimated at rest; positive means loss |

**Page 6, measurement records (O, bit 22)**: section 2.5's format, for
ambient pressure (id 15) and later quantities.

Progress and the estimated time remaining of a change are on page 33
(section 2.7).

### 5.11 Lifecycle, latency, parameters, events

- **A change takes seconds.** The procedure is *executing* until the
  pressure is within tolerance of the target (*completed*, with its basis).
  Page 33 and Status carry progress and the estimated time remaining at a
  declared interval, so a head unit can draw it. Failure reasons: out of
  range, direction not supported, not configured, measurement stale,
  reservoir empty, leak, sensor, timeout.
- **Latency class** covers the start of the change, not its end. C (150 ms)
  is enough for a bar button. The rates are a separate declaration.
- **Parameters**: installation floor and ceiling (M); operating floor and
  ceiling; step up and step down; tolerance; step basis age; maximum change
  per command; execution limit; maintain band; leak threshold; deflation
  speed ceiling (off by default: no bicycle figure exists); preset
  pressures.
- **Events**: change completed (from, to, duration, basis), leak detected,
  puncture suspected, reservoir low and empty, refused by limit, valve
  fault, pump stall, installation limits changed.

### 5.12 Feature bits

16 inflate, 17 deflate, 18 maintain, 19 reservoir page, 20 thermal and rates
page, 21 lock, 22 measurement records page, 23 relative steps, 24-31
reserved.

### 5.13 Tire pressure telemetry for existing head units

Tire pressure monitoring stays the stock pair, **ANT+ Tire Pressure `0x30`
and the SIG TPMS Service**, each followed as published (owner ruling,
third round). A tire actuator **may also** open the stock profile on the
same device number, as a combined radar and tail light opens Bike Lights
beside its radar, so a head unit that knows only TPMS still shows the
pressure. The actuator's own pages are authoritative for target, activity
and mode. This waits for the TPMS plan, which must first pin the `0x30`
page layout.

---

## 6. Conformance simulator and the acceptance criterion

An independent developer should be able to build a controller against
reference devices **before** any hardware exists. The plan provides seven
simulated reference devices, each on both radios:

| # | Device | What it exercises |
|---|---|---|
| 1 | Binary brake lever | The minimum brake: demand from a switch only; engagement and effort not supported |
| 2 | Hydraulic brake with ABS | Demand, engagement and effort apart; ABS episodes and cycles; summaries; measurement records |
| 3 | Two-position helmet vent | Open loop (basis *assumed*), discrete positions, fallback open, lock |
| 4 | Continuously positioned aero panel | Measured position, asymmetric motion times, a maker's automatic mode with input records |
| 5 | Reservoir pressure adjuster | Both directions, reservoir page, static-only measurement with a settle time |
| 6 | Wheel-driven inflate-only adjuster | *Pending: waiting for wheel speed*, expiry, *direction not supported* on deflate |
| 7 | Deflate-only vent | *Direction not supported* on inflate; a preset with device 6 that completes partially |

Each comes with **reference vectors per binding**: the RadiANT pages and the
GATT values of single records, and **scenario traces**. A trace is a timed
list of inputs, with the bytes and outcomes they must produce. The traces
cover:

- packet loss (a press missed between pages, a lost cancel);
- restarts (a new session id with a procedure outstanding; counters reset);
- stale and invalid measurements and inputs;
- duplicate and out-of-order commands;
- supersession during a running change;
- partially completed group operations;
- the lock across a power cycle.

**Acceptance criterion for the v1 draft:** for every trace, the RadiANT and
BLE implementations **decode to identical logical records and produce
identical procedure outcomes**. A controller written by someone who has
read only this specification and the guideline passes the conformance run
against all seven devices.

---

## 7. What the common model gains

Writing these three kinds against the actuator model is a design check of
that model, as the guideline's appendix does for the aerodynamics sensor and
the rep counter. The check passes, with these additions to the actuator
specification and the guideline, made at their Phase 1:

1. **The component kind** field in Feature and page 48 (section 1.1).
2. **Kind-specific feature bits 16-31** (section 1.3). This changes no bit
   of the dropper or suspension.
3. **Requirement levels M, C, O, X** for every item (section 1.4).
4. **Retire-and-replace** as the way out of a wrong early design, with the
   version kept at 1 (section 2.1).
5. **Decisions outside RadiANT**: the profile standardises data, commands,
   reporting and guards, not algorithms (section 2.2).
6. **Encoding rules**: wrapping counters without sentinels, saturation below
   the sentinels, manufacturer enumerations at `0xF0`-`0xFC`, absent kept
   apart from unknown (section 2.3).
7. **Page categories and the snapshot sequence** (section 2.4).
8. **Measurement records** with a per-input source, age, validity and
   calibration, and a shared quantity dictionary (section 2.5).
9. **Command reasons** from controllers, recorded with the procedure
   (section 2.6).
10. **The one-byte last procedure and the page 33 layout** (section 2.7).
11. **The completion basis** on *Completed* (section 2.8).
12. **A riding state** with *unknown* counted as riding (section 2.9). This
    replaces the 60 s motion rule of actuator section 8 for every kind.
13. **Group outcomes per member** (section 2.11).
14. **A report latency class**, measured end to end (section 3.7), and a
    **kind with no Motion class** (the brake).
15. **An inhibit (lock) independent of the mode**, persisting across power
    loss and beating the commanded fallback (section 4.5).
16. **Mechanical power-loss behaviour declared apart from the commanded
    fallback** (section 4.3).
17. **Direction as a capability** and the reason *direction not supported*
    (section 5.6). A passive dropper post, which only releases, is the same
    idea in another kind.
18. **Validity and execution limits kept apart**, and *pending* on a
    physical precondition rather than *failed* (section 5.6).
19. **A consumable** besides the battery, and *reservoir empty* (section
    5.10).
20. **Limits refused, never clamped**, for every absolute command, and
    **limits layered** (hardware, installation, operating, effective) where
    a kind has them (section 5.4).

## 8. Owner rulings this draft relies on, and departures

- **Decisions outside RadiANT** (owner, 2026-12-14): section 2.2.
- **Version 1 through the beta** (owner ruling 2026-11-08) is kept. The
  review asked to allow an incompatible major version during the beta.
  Retire-and-replace (section 2.1) covers the same need without a bump.
  Question 12 asks the owner to confirm.
- **Open pairing** for these kinds is narrower than the fourth-round ruling
  (section 2.10). Question 11.

## 9. Questions for the owner

The external review's recommendation is given with each.

1. **Device types**: one per kind, `0x63`/`0x64`/`0x65`, claimed as
   provisional at Phase 1. *Review: agrees.*
2. **Brake scope**: report only; advisory inputs deferred, with no opcode
   allocated. *Review: agrees, defer entirely.*
3. **Brake light**: the coordinator relays the application signal as Bike
   Lights page 34, with the rules of section 3.8: optimistic for the light,
   verified and fresh for automation. *Review: support the relay, with
   freshness and authentication.*
4. **Brake report latency**: 50 ms P95, end to end, as an experimental
   target. *Review: agrees.*
5. **Race lock**: an inhibit independent of the mode, persistent, beating
   the fallback; never presented as legality; signed state deferred.
   *Review: agrees.*
6. **Aero fallback position**: declared per element, with no default.
   *Review: require a declaration.*
7. **Tire pressure sensing**: mandatory. *Review: agrees.*
8. **Tire puncture policy**: stop inflating when the loss outruns it;
   alternatives deferred until tested. *Review: agrees.*
9. **Stock TPMS beside the actuator**: allowed as an optional parallel
   profile, once the TPMS plan has pinned it. *Review: agrees.*
10. **Automation from terrain or route**: not in the component; a user
    device does it through commands with a command reason (section 2.2,
    which follows the owner's ruling). *Review: leave it out, keep room to
    extend.*
11. **Open pairing for these kinds**: observation and declared bench setups
    only; aero and tire motion only from windowed slots (section 2.10).
    This narrows fourth-round ruling 8 for kinds 3-5. *Review: tighten.*
12. **Beta versioning**: keep version 1 with retire-and-replace (section
    2.1), or allow an incompatible major version during the beta? *Review:
    allow a major version.*

## 10. External review (2026-12-14) and how it was handled

| Review point | Handling |
|---|---|
| Pages larger than 7 bytes | **Adopted.** Every page re-laid to fit: the brake summary is three pages, the aero inputs are records, and the tire thermal group gave ambient pressure to a record |
| Four page categories, shared snapshot id | **Adopted** (section 2.4), as a 4-bit SEQ |
| Sentinel collisions | **Adopted** (section 2.3) |
| Mandatory, conditional, optional, experimental | **Adopted** (section 1.4), with a first-version table per kind |
| Incompatible major version during beta | **Not adopted** pending the owner (question 12): retire-and-replace instead |
| Brake: demand, engagement, effort apart | **Adopted** (section 3.3); deceleration excluded as a per-brake source |
| Brake: timestamps, session, ABS episodes and cycles, validity, raw values, work | **Adopted** (pages 2-6); the session through the common session id; the work layout fixed, the value optional |
| Brake-light consumer rules, end-to-end latency | **Adopted** (sections 3.7, 3.8) |
| Defer ABS advisory commands | **Adopted** (section 3.1) |
| Aero: geometry apart from effect; multiple effects; feedback; asymmetric times; power-loss apart from fallback | **Adopted** (section 4.3) |
| Aero: requested, estimated, measured, unknown; *Completed* for open loop | **Adopted** (sections 4.4, 2.8) |
| Aero: lock as an independent inhibit with states; lock against fallback; not legality | **Adopted** (sections 4.2, 4.5) |
| Aero: per-input source, age, validity; standardise reporting, not algorithms | **Adopted** (sections 2.2, 2.5, 4.6), in line with the owner's ruling that decisions stay outside RadiANT |
| Tire: measurement quality in the core | **Adopted** (section 5.3) |
| Tire: every target case; validity apart from execution | **Adopted** (section 5.6) |
| Tire: remove the universal hookless 5 bar; four limits | **Adopted** (section 5.4); the research confirmed the width table |
| Tire: per-member group outcomes; time remaining; capacity | **Adopted** (sections 2.11, 2.7, 5.10) |
| Security: stronger defaults per operation | **Adopted** as the draft's default (section 2.10); the open-pairing narrowing is question 11 |
| A riding state with unknown | **Adopted** (section 2.9) |
| A small first release per kind | **Adopted** (sections 3.5, 4.7, 5.9) |
| Answers to the ten questions | Recorded beside each question (section 9) |
| Conformance simulator, identical outcomes on both radios | **Adopted** (section 6), with a seventh device (deflate-only) |

## 11. Research basis (Sonnet web research, 2026-12-14)

**Fact** means the research found a source; **inference** means the
research or this document concluded it. "Search result" marks a fact seen
only in a search summary, not in a loaded page. Several primary documents
(UCI regulations, the Bosch help pages, the ANT+ Bike Lights and LEV
profiles, CiA 454, ISO and ETRTO standards) would not load, are
members-only or are paywalled. The claims about them need checking against
the primary text before anything is frozen.

Brakes:

- Fact: Bosch eBike ABS reads a wheel-speed sensor on each wheel about 200
  times a second, modulates only the front brake, and detects rear-wheel
  lift. An ABS fault disables ABS and leaves normal braking. The displays
  show the ABS mode, the duration and distance of the last braking, and
  "how often ABS activates", which Bosch does not define.
  <https://road.cc/ebiketips/content/news/first-ride-bosch-abs-for-e-bikes-662>,
  <https://ebike-mtb.com/en/bosch-ebike-abs-2023-review/>,
  <https://www.bosch-ebike.com/us/products/abs>,
  <https://www.bosch-presse.de/pressportal/de/en/maximum-braking-performance-with-the-bosch-ebike-abs-pro-270337.html>
- Fact: Blubrake uses a front wheel-speed sensor and a frame IMU, not
  pressure sensing. Early versions vibrated the lever; later e-bike versions
  modulate front pressure.
  <https://road.cc/content/tech-news/213546-italian-company-blubrake-develops-electronic-anti-lock-braking-system>,
  <https://ebike-mtb.com/en/blubrake-abs-g2-anti-lock-braking-system-review/>
  (search result)
- Fact: e-bike brake switches are binary: typically an omnipolar Hall switch
  with a magnet on the lever, one per lever, whose output the controller uses
  to cut assist and to drive the brake light.
  <https://www.allegromicro.com/-/media/files/application-notes/an296382-sensors-in-ebikes-guide.pdf>.
  They come in normally-open and normally-closed forms, with no common pinout
  (Magura HIGO, Tektro HD-E5140):
  <https://www.bike-components.de/en/Magura/3-finger-Ball-Head-Brake-Lever-HIGO-Closer-for-MT4e-MT5e-p82708>,
  <https://www.treefortbikes.com/Tektro-HD-E5140-E-Bike-Disc-Brake>
- Fact: no bicycle product with a hydraulic line pressure output, or a lever
  with an analog position output, was found. A patent describes a pressure
  sensor in the lever, caliper or line driving a Bluetooth brake light:
  <https://image-ppubs.uspto.gov/dirsearch-public/print/downloadPdf/10343597>
  (search result)
- Fact: the Sensitivus caliper brake force sensor (now discontinued)
  measured ±4500 N above 100 Hz, as an analog output to a data logger.
  <https://sensitivus.com/products/brake-force-sensor/caliper-brake-sensor/>.
  BrakeAce measures rotor torque with strain gauges, reported over Bluetooth
  to a phone at 100-1000 Hz (sources differ):
  <https://bikerumor.com/brakeace-wireless-braking-analysis-mtb-tool-promises-to-make-you-a-faster-rider/>
- Fact: a motorsport ABS kit (Bosch Motorsport M4/M5) carries "ABS active",
  the ABS lamp, the brake light switch, front and rear brake pressure and a
  fault set as separate CAN signals.
  <https://aimsports.com/download/ecu/racing/can2/CAN2_Bosch_ABS_100_eng.pdf>.
  No public CAN definition was found for production motorcycle or e-bike
  ABS, for CiA 454 (EnergyBus), Shimano STEPS or the Bosch eBike system.
- Fact: today's bicycle brake lights (Garmin Varia, Magicshine Seemee,
  Supernova, Lezyne) detect braking with an accelerometer in the light, or
  take a wired signal from an e-bike drive. No reaction latency is published.
  <https://forums.garmin.com/sports-fitness/cycling/f/varia-series/113549/varia-tail-light-brake-light-function>,
  <https://road.cc/content/review/magicshine-seemee-200-279009> (search
  result)
- Fact: StVZO section 67(4) allows a tail light to carry a brake-light
  function at UN R50 intensity, and sets no trigger or timing.
  <https://www.gesetze-im-internet.de/stvzo_2012/__67.html>. UN R48 says
  stop lamps light when the braking system gives its signal, with no
  maximum delay: <https://nsai.ie/images/uploads/certification-automotive/UNECE-R48-04.pdf>.
  Fast-rising lamps (LED, neon) shortened following drivers' reactions by
  about 130-170 ms against slow incandescent ones (Sivak, UMTRI-93-37):
  <https://swov.nl/en/publicatie/reaction-times-neon-led-and-fast-incandescent-brake-lamps>
  (search result)
- Fact: the ANT+ Bike Lights profile is members-only. Nothing public was
  found on its brake override or any timeout. The 5 s cap is RadiANT's own
  (device-profiles section 3.21).
- Fact: no commercial bicycle rotor-temperature or pad-wear sensor was found.
  Peak rotor temperatures are reported at about 300-450 °C and more.
  <https://cyclingweekly.com/news/product-news/is-heat-build-up-in-disc-brakes-something-to-worry-about-310878>.
  A pad is called worn below 2.5 mm of material:
  <https://www.ternbicycles.com/en/support/kb/348017/how-check-brake-pad-wear>
- Fact: a Saarland University wireless brake reached 250 ms from grip to
  brake and was never a product.
  <https://cordis.europa.eu/article/id/33925-scientists-develop-wireless-bicycle-brake->
- Unverified: EN 15194 reportedly sets a motor stop distance with a lever
  cut-off switch (a secondary source:
  <https://sensitivus.com/insights/eu-rules-and-regulations-e-bikes/>). It is
  not used here, because motor cut-off stays wired (section 3.1).
- Inference: demand, engagement and effort come from different sensors and
  are reported apart; actuation and ABS modulation stay wired; reported state
  is advisory; high-rate data belongs on a logging path; deceleration cannot
  say which brake acted; the brake-light latency budget is this project's
  own.

Tire pressure:

- Fact: Gravaa KAPS uses a wheel-driven membrane pump in each hub with a
  clutch, inflates only above about 7 km/h (reported at 0.8-1.2 bar per km),
  deflates near instantly at a standstill, and steps pressure from bar
  buttons with separate inflate and deflate steps. Head units show current
  and target pressure. The maker went bankrupt in January 2026, and in April
  2026 the UCI declared it ineligible, citing commercial availability. Its
  sensor accuracy is not published.
  <https://www.bikeradar.com/news/gravaa-kaps-gravel-inflator>,
  <https://velo.outsideonline.com/gravel/gravel-gear/gravaa-wheels-tire-pressure-adjustment-gimik-great/>,
  <https://road.cc/news/just-in-time-for-paris-roubaix-uci-bans-gravaa-on-the-fly-tyre-pressure-adjustment-system-three-months-after-company-declared-bankrupt>
- Fact: Scope Atmoz holds a hand-filled air reservoir in the hub, with a
  mechanical valve and two wireless buttons, at about 0.5 bar/s, over ANT+
  and BLE, tubeless only, with a custom minimum and maximum. The UCI's April
  2022 statement authorised built-in tire pressure management in
  professional road racing, on the basis of no moving parts or compressors.
  The reports conflict on whether KAPS was approved under the same
  statement. <https://www.scopecycling.com/product/atmoz/>,
  <https://www.bikeradar.com/news/2023-paris-roubaix-scope-atmoz/>,
  <https://bikerumor.com/scope-atmoz-tire-pressure-management-system-uci-approval>
- Fact: Schwalbe's hookless guidance gives the ISO/ETRTO hookless maximum by
  tire width: 5.5 bar (18-24 mm), 5 (25-29), 4.5 (30-34), 4 (35-39), 3.5
  (40-44), 3 (45-54), 2.5 (55-64), 2 (65-74), 1.5 (75-84). The tire's and
  the rim's own maxima also apply, and the lowest wins; rim makers often
  state less than the tire.
  <https://www.schwalbe.com/media/1f/82/33/1706602649/Hookless_Info_EN.pdf>.
  Continental: the lowest stated value is the one to follow, and pressure
  rises about 0.17 bar per 10 °C:
  <https://www.continental-tires.com/us/en/tire-knowledge/hookless-vs-hooked-rims/>.
  ENVE publishes its own maxima by rim model and tire width, some above
  5 bar on hookless rims: <https://enve.com/pages/tire-pressure>. The ISO
  and ETRTO texts are paywalled and were not read.
- Fact: no standard minimum tire pressure, and no maker's minimum for
  burping or rim roll, was found. Giant publishes a minimum per tire size,
  not tied to burping: <https://www.giant-bicycles.com/global/tire-pressure>
  (search result).
- Fact: published bicycle pressure sensor accuracy is about ±1-2 %: SRAM
  TyreWiz 2.0 ±2 % at 0.1 psi resolution
  (<https://www.sram.com/en/quarq/models/wh-trwz-e1>, search result), SKS
  Airspy ±1 % over 0-8.3 bar (search result), Outrider ±0.7-1.4 % and TL
  Mini ±2 %
  (<https://bikerumor.com/outrider-tl-mini-wireless-bicycle-tire-pressure-monitor/>).
  The Quarq TyreWiz reports about once per second:
  <https://dcrainmaker.com/2018/04/tirewiz-cycling-pressure.html>
- Fact: military CTIS uses fixed pressure modes with a speed cap each,
  measures with the central line sealed, checks pressure 30 s after a change
  and every 15 min, and shuts off when a leak outruns inflation. A patent
  declares a fault when the allowed period expires before the target is
  reached. <https://patents.google.com/patent/US5179981>,
  <https://trucks5ton.tpub.com/TM-9-2320-272-24-1/TM-9-2320-272-24-10363.htm>,
  <https://data.epo.org/gpi/EP0344002A2> (search result),
  <https://trucks25tonv1-2.tpub.com/TM-9-2320-365-10/css/TM-9-2320-365-10_263.htm>.
  Fendt VarioGrip runs 0.6-2.5 bar, set per axle:
  <https://www.fendt.com/int/tractors/fendt-variogrip>
- Fact: SAE J1939 carries tire pressure control per channel (steer, drive,
  trailer): target pressures, current pressures, a mode and status message,
  and per-tire condition messages with pressure, temperature, leak rate and
  sensor faults. <https://csselectronics.com/pages/j1939-pgn-list>,
  <https://static.nhtsa.gov/odi/tsbs/2018/MC-10141869-9999.pdf>. The mode
  value table was not found.
- Fact: the ANT+ Tire Pressure profile (`0x30`) is unratified. A community
  reconstruction gives pressure in hPa on page 1, and alarm thresholds on a
  configuration page.
  <https://github.com/bitmeal/sks_airspy_ant_community_fw/blob/master/doc/ANT_TPMS_profile.md>
- Not found: bicycle burp and rim-roll floors, natural leak rates, a bicycle
  deflation speed limit, and how KAPS or Atmoz measure during a change. These
  are therefore parameters and declarations, not constants.
- Inference: normally-closed valves, bounded changes, refusal instead of
  clamping, hold on communication loss or low battery, measure static before
  trusting, layered limits.

Active aero:

- Fact: the Dynaero helmet is a research prototype whose vents a micro hobby
  servo closes on fast descents and sprints and opens on slow climbs, with
  no position feedback; closed and open differ by about 3.7 % in drag. The
  article says it would not be legal under current racing rules.
  <https://newatlas.com/bicycles/shape-shifting-bike-helmet-aerodynamics-dynaero>
- Fact: UCI article 1.2.034 prohibits fairings and aerodynamic devices added
  to the structure.
  <https://www.cyclingnews.com/news/bianchi-oltre-rcs-air-deflectors-are-illegal-uci-confirms>.
  Technical innovations need UCI approval (articles 1.3.004-005; search
  result for the UCI regulations, not loaded). World Triathlon and IRONMAN
  prohibit equipment that reduces air resistance:
  <https://www.slowtwitch.com/triathlon/make-the-fairing-rules-make-sense-again>,
  <https://tri247.com/triathlon-news/elite/ironman-competition-rules-cracks-down-shortcuts-new>.
  The IHPVA rules (3.1.1, 3.1.6) forbid powered aerodynamic devices and
  geometry that changes during use: <https://www.ihpva.org/rules.htm>. No
  precedent was found for an official checking a locked electronic state.
- Fact: automotive LIN flap actuators keep a target and an actual position
  apart, mark the position invalid until a referencing run (a stall against
  an end stop), report step loss, thermal and under-voltage flags, and drive
  to a stored secure position when the bus is lost (onsemi NCV70627:
  <https://www.onsemi.com/download/data-sheet/pdf/ncv70627-d.pdf>). Ford
  active grille shutters recalibrate at engine start and open fully after
  more than 10 s without LIN
  (<https://fordedgeforum.com/topic/23521-shuttersdampers>, a forum quoting
  the service manual).
- Fact: the 2026 Formula 1 technical regulations (C3.10.11, C3.11.7) allow
  two wing positions only, a transition of at most 400 ms, a mechanically
  linked position sensor wired to the FIA standard ECU, and a return to the
  "Corner Mode" position on failure.
  <https://api.fia.com/system/files/documents/fia_2026_f1_regulations_-_section_c_technical_-_iss_17_-_2026-04-28.pdf>.
  DRS closes by airflow when hydraulic pressure is released:
  <https://www.autosport.com/f1/news/bahrain-gp-tech-briefing-how-drs-works-and-how-it-can-go-wrong-4466194/4466194/>
- Fact: car spoilers deploy and stow at different speeds. A Porsche 911
  extends at 50 mph and retracts at 19 mph (search result:
  <https://www.manualsdir.com/manuals/186358/porsche-911-carrera.html?page=70>)
  and warns when the spoiler fails
  (<https://www.manualslib.com/manual/1870968/Porsche-911.html?page=214>). A
  McLaren P1 wing raises at 130 km/h and lowers at 50 km/h, with a 5 s delay
  against cycling:
  <https://www.manualslib.com/manual/1643049/Mclaren-P1.html?page=70>
- Fact: small servos with position feedback exist: an analog wiper output
  (<https://www.adafruit.com/product/1404>), and smart serial servos that
  report position, load, voltage and temperature (Feetech ST3215:
  <https://www.waveshare.com/wiki/ST3215_Servo>; Dynamixel XL-320, which goes
  limp on a protective shutdown:
  <https://emanual.robotis.com/docs/en/dxl/x/xl320/>). No source states
  whether an unpowered small servo holds its position.
- Fact: production and prototype motorcycle active aero (CFMoto, Honda and
  QJ Motor patents, Moto Guzzi V100 deflectors) deploys by speed or IMU.
  <https://www.speedweek.com/en/a/aero-is-becoming-a-playground-active-wings-in-supersport-and-touring-bikes>
- Fact: aero sensors (Aerosensor, Notio Konect, Body Rocket, Velosense)
  measure dynamic pressure, yaw, air density and CdA, and pair over ANT+ or
  Bluetooth. <https://thisisant.com/directory/aerosensor>,
  <https://www.bikeradar.com/news/notio-konect-provides-all-your-aero-data-without-a-wind-tunnel/>
- Inference: the lock, the declared fallback, the position basis, power-loss
  behaviour declared apart from the fallback, the dwell guard.
