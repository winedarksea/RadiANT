# Future components: Brake, Active Aero, Tire Pressure Actuator, Fan

**Status (2026-12-18): v1 bytes frozen (actuator plan Phase 1a), for owner
review. Device types are provisional.** Built: all four kinds on both radios,
with simulated reference devices in `apps/equipment` (`brake_*.conf`,
`aero_*.conf`, `tire_*.conf`, `fan_*.conf`). The frozen bytes of
each kind are its pages, declarations and the *v1 freeze* subsections
3.12, 4.11, 5.14 and 12.15; the common model they rely on is
[radiant-actuator.md](radiant-actuator.md) Part 3. Section 7's additions to the common model, and
section 12.11's, are folded in there.

**Earlier status (2026-12-17, owner rulings folded in): extensible draft.** The actuator plan builds a first
version of each kind (the mandatory set plus the optional parts it names, on
both radios, with simulated reference devices). The owner answered every
question of this draft on 2026-12-14 (section 9). What remains for the
plan's Phase 1 is to claim the device types as provisional and to freeze the
v1 byte layouts. The byte layouts here are provisional, but every one of
them fits a RadiANT page, so implementation can start from them. A second
external review (2026-12-17) is folded in, with four owner rulings of that
date (section 10.2). A third review of the same day compared the model
with the CAN bus; its clear gains are folded in, with three more rulings
(section 10.3).

**2026-12-18: a fourth kind, the fan (kind 8, section 12), was added.** It
replaces the smart fan profile `0x62` of
[device-profiles.md](device-profiles.md) section 5.2, which nothing used
(withdrawn 2026-12-18; the fan's page map is section 3.27 there).
The owner accepted all four of its recommendations on 2026-12-18 (section
12.13).
Everything else in this document is about the first three kinds unless it
says otherwise.

Brakes and active aero do not exist today as electronic products that speak
a radio protocol. A few tire pressure actuators have shipped, each with its
own protocol. The aim is a profile that **works well for the first devices
and can grow once they gather feedback**. Two makers should be able to build
interoperable prototypes today, however different their mechanics. Section
2 gives the rules shared by all three kinds: how the profile grows, where
decisions are made, the encoding rules and the page categories. Facts from
the web research are marked as such in section 11, with sources. Everything
else is design. Section 10 lists how each point of the three external
reviews was handled.

All three are new **component kinds** of the *Equipment Component Service*
of [radiant-actuator.md](radiant-actuator.md) (owner rulings 2026-12-14: one
service, future kinds kept in view, and a name that does not tie it to
bicycles). The kinds are written for bicycles, because that is where the
first devices will be. Nothing in them stops a motorcycle, a kart or
another sport's equipment from using the same kind. They follow the design guideline
[radiant-dual-radio.md](radiant-dual-radio.md) and reuse the actuator
model: procedures, lifecycle, roles, controller table, security, events and
parameters. This document states what is **different or new**. Where it
says nothing, the actuator specification applies as it stands.

| Kind | What it is | Commands | Closest existing kind |
|---|---|---|---|
| Brake | A disc brake that reports what the rider asks of it and what it does, and an ABS unit's state | Configuration and query only. No command applies or releases braking force | Suspension (reports travel and decisions) |
| Active Aero | An aerodynamic element that moves between positions, on a command or by its maker's firmware | Position, stop, lock, mode, configuration | Suspension (semantic positions, automatic mode, decision reasons) |
| Tire Pressure Actuator | A device that inflates or deflates a tire, or only one of the two, by a pump, a reservoir or a vent | Set pressure, hold, step, mode, configuration | Dropper (a target reached over time; some devices move only one way) |
| Fan (section 12, added 2026-12-18) | A fan that moves air at the operator: a trainer, treadmill or desk fan | Speed, stop, step, mode, oscillation | Aero (a requested and a current setting, open loop allowed) |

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
| 6 | Strength: rep counters, velocity sensors and resistance machines. Not a bicycle part, so drafted apart, in [radiant-strength.md](radiant-strength.md) |
| 7 | Gear changer (controlled shifting): derailleurs, hub gears and gearboxes, shifted by any paired lever. Drafted apart, in [radiant-shifting.md](radiant-shifting.md) |
| 8 | Fan: trainer, treadmill and desk fans (section 12, added 2026-12-18) |
| 9-239 | Reserved for future kinds (a derailleur clutch, a height-adjustable stem, ...) |
| 240-252 | Manufacturer |
| 253-255 | Sentinels (section 2.3) |

Each kind adds one Data characteristic (`Brake Data`, `Aero Element
Data`, `Tire Data`) and its RadiANT state pages. There are no range
characteristics in v1 (actuator decision 18).
Feature, Control Point, Status, RACP and Event stay shared.

**Why not the Fitness Machine Service.** FTMS describes stationary machines
of six types (treadmill, cross trainer, step climber, stair climber, rower,
indoor bike). A brake, an aero element or a tire actuator on a vehicle is
none of them, and FTMS has no private range to add one: its unassigned types
and feature bits are reserved for the SIG
([radiant-strength.md](radiant-strength.md) sections 1.1 and 10.5). These
kinds borrow its structure instead, one service with a Data characteristic
per kind. A smart trainer stays an FTMS and FE-C device.

### 1.2 Device types

**One type per kind** (owner ruling 2026-12-14), provisional: `0x63` brake,
`0x64` aero element, `0x65` tire actuator, all free in the recommended claim
range `0x60`-`0x6F` of [profile-registry.md](profile-registry.md). This
matches the ruling that kept `0x73`/`0x74` as separate types, and a receiver
that wants brakes searches for the brake type. The registry's rule is to
claim a type once its fields have settled, and it has no provisional status
today. Phase 1 adds one: a **provisional** claim reserves the number and
publishes the v1 schema, so prototypes can use it, and it may be withdrawn
(section 2.1, rule 4). The three claims become final when the beta ends.
The fan would keep `0x62`, the type of the profile it replaces (section
12.1).

The alternative, one shared component type with the kind on page 48, was
turned down. It needs one claim for all future kinds, but a receiver would
have to open a channel to learn what it found.

**On BLE the kind is in the advertising** (owner ruling 2026-12-17). Every
kind shares the one Equipment Component Service UUID, so without it a
scanner would have to connect to each component and read Feature to learn
what it is. A component advertising the service **must** include service
data under the service's UUID, as FTMS advertises its machine type:

| Byte | Field |
|---|---|
| 0 | Component kind (section 1.1) |
| 1 | Bit 0 pairing window open (*ready to pair*, guideline section 5.5); bit 1 also has RadiANT; bits 2-7 reserved |
| 2-3 | Position: scheme and value, as bytes 2-3 of common declaration 1 (section 2.12) |

Under the 128-bit RadiANT base UUID this takes 22 of the 31 bytes of a
legacy advertisement (AD type `0x21`), so a service UUID list, if one is
sent, goes in the scan response. With a SIG-assigned 16-bit UUID (guideline
section 5.1) it would take 8 (AD type `0x16`). This is the identity part
only. The connectionless data broadcast of the guideline (section 3) stays
optional and is not defined here.

### 1.3 Feature bits

Bits 0-15 keep their meaning from section 4 of the actuator specification.
**Bits 16-31 become kind-specific**: their meaning depends on the kind.
The dropper keeps 16-23 and suspension keeps 24-31 as drafted, so nothing
changes for them. Brake, Aero and Tire define their own 16-31 (sections
3.10, 4.10 and 5.12).

**Feature bits are for structure only** (second review, 2026-12-17). A bit
announces an optional page, field group or command group: something a
receiver must know about to parse what it hears or to command the
component. Anything descriptive or for display is a declaration (section
2.12). With version 1 kept and retire-and-replace (section 2.1), a bit is
never reused, so this rule is what keeps 16 bits enough. Bit 31 of every
kind stays reserved. A kind that runs out grows by declarations, not by an
"extended bits" flag, as strength already rules
([radiant-strength.md](radiant-strength.md) section 4.4).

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
one field of it. Sections 3.5, 4.7, 5.9 and 12.7 list the first-version
set of each kind.

---

## 2. Rules shared by all three kinds

These rules are also the shared layer that other kinds reuse (strength and
shifting refer to them). So their normative terms are not tied to a bicycle
(owner ruling 2026-12-17): the **operator** is the person using the
equipment, and the **activity state** (section 2.9) says whether it is in
use. On the kinds of this document the operator is the rider, and the
activity state is the riding state. Examples keep saying *rider*.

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
8. **A BLE Data characteristic grows only at its end** (second review,
   2026-12-17; proposed for the guideline at Phase 1). Its fields are
   packed with no length headers, so a receiver cannot step over a field it
   does not know. As in the SIG's own packed characteristics: a new flag
   bit's field goes after every existing field, in wire order; a receiver
   parses the fields of the bits it knows, in order, and stops at the first
   set bit it does not know, keeping what it has parsed; and a list (the
   measurement records) carries its element count and fixed-size elements,
   so its length is known. Rule 1's "ignores it" means this on BLE. There
   is no "extended flags" bit: a kind that has used its flag bits grows by
   measurement records and declarations, which take any number of new ids.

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
| What a component always enforces itself | Guards that do not depend on anyone's algorithm: limits, the lock, valves normally closed, the operator wins, a stale input never trusted | 4.6, 5.8 |

**Who decides, in practice** (owner ruling 2026-12-14):

1. **The usual decision maker is the rider's head unit or watch.** It
   already hears the bike's sensors, on either radio. It decides, and it
   commands the component as an ordinary controller, with a slot and a
   role, through the same commands a rider uses. No sensor data has to be
   passed on to the component for this. The operator-wins rule (the
   actuator specification's rider-wins rule, section 8) applies to it as to
   any automation.
2. **The secondary path is direct listening.** A component maker's app
   (most likely on BLE) pairs with the component, scans for the bike's
   other sensors and binds the component to them, or the maker gives the
   component a pairing step of its own (section 2.13). The component then
   listens to those sensors itself, and its own firmware decides (its
   automatic mode, actuator section 4, bit 1). Section 2.13 says what the
   profile standardises of this: the reporting, and nothing of the
   algorithm.

So **no command carries sensor data to a component**. A controller sends
commands, and a component that wants another sensor's data listens to that
sensor.

The coordinator in the dongle and the host tool **runs presets the rider
asks for** and **bridges data to user devices** (the dongle's MQTT topics).
It carries no decision rules of its own. The brake-light relay of section
3.8 maps one signal onto one existing light command and is the only mapping
it carries.

### 2.3 Encoding rules

Types and sentinels follow the guideline (section 2.1: the top three values
of an unsigned type, the bottom three of a signed one). This draft adds
five rules, proposed for the guideline at Phase 1:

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
5. **Percent fields are uint8 in 1 % steps, 0-100**, the form of the GATT
   Battery Level. They are not the GATT Percentage 8 (0.5 % steps, 0-200),
   whose finer step none of these kinds needs. Phase 1's field dictionary
   states this once for all five kinds.

### 2.4 Page categories and the snapshot sequence

A RadiANT page is 8 bytes. With the page number in byte 0, **7 bytes
remain**, and a page in an `X_AUTH` secured range loses byte 7 to the tag
byte ([radiant-security.md](radiant-security.md) section 3.2). The secured
range is one contiguous run of page numbers per channel (section 5.5 of
that document; pages 1-15 by default). **Every kind's page 1 leaves byte 7
free** for the tag (owner ruling 2026-12-17). So a component that turns
`X_AUTH` on sets the range to **page 1 alone**, and its other pages keep
their byte 7. The live state a display needs is then verifiable the same
way on every kind. A controller that needs another page authenticated
reads it with a Query command, whose response is tagged towards that
controller (actuator section 10.1), or over a bonded BLE link. Every page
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

**Snapshot sequence (SEQ).** Every page that reports sampled values carries
a 4-bit SEQ: in bits 0-3 of byte 1 on a fixed-layout state page, and in
bits 0-3 of byte 7 on a measurement record page (section 2.5) and on page
33. The brake's application summary pages (3-5) carry none, because the
application number joins them. The component increments SEQ each time it publishes a new set of
values sampled together. Pages with the same SEQ belong to the same
snapshot, so a receiver can join a pressure from page 1 with a temperature
from page 5 and know they were measured together. Two rules keep the 4 bits
unambiguous: SEQ advances at most once per message, and an extended page is
sent within 15 messages of its snapshot, or not at all (it waits for the
next one). On BLE one notification is one snapshot, so SEQ is not needed
there.

**Page 33 carries the SEQ current when it is sent**, and its progress and
time remaining are computed from that snapshot. A repeat of page 33 takes
the latest SEQ, never the one of the change that started the procedure, so
it obeys the 15-message rule however long it is repeated. The procedure
number, not SEQ, says which procedure it is.

### 2.5 Measurement records

Quantities a kind does not have a fixed field for go in a **measurement
record**, one per page, rotating through the quantities the component
declares. One format serves raw brake measurements, the inputs a component's own
automation uses, tire ambient pressure and anything promoted later. A new quantity needs a
new id, not a new page.

| Byte | Field |
|---|---|
| 0 | Page number (the kind's record page) |
| 1 | Quantity id (dictionary below; `0xF0`-`0xFC` manufacturer, level **X**) |
| 2-3 | Value: type, unit and sentinels from the dictionary entry for that id |
| 4 | Bits 0-1 validity: 0 valid, 1 provisional (settling, estimated, uncalibrated), 2 stale (older than its timeout), 3 invalid (fault or unavailable). Bits 2-3 source: 0 own sensor, 1 another sensor or component, heard directly (section 2.13), 2 reserved (a controller; no command carries a measurement in v1), 3 model or estimate. Bits 4-5 calibration: 0 calibrated, 1 factory values, 2 needs calibration, 3 not applicable. Bit 6 used by the component's automation now. Bit 7 triggered the last automatic decision |
| 5-6 | Age, uint16, 1 ms, saturating at `0xFFFC` (65.5 s or more) |
| 7 | Bits 0-3 SEQ; bits 4-7 reserved |

On BLE the same record (bytes 1-6) is an element of a list in a Data flag
group, preceded by a count.

**Quantity dictionary** (provisional; the field dictionary of guideline
layer 1 holds it from Phase 1):

| Id | Quantity | Type, unit |
|---|---|---|
| 1 | Wheel speed | uint16, 0.01 m/s |
| 2 | Brake applied (heard from a brake component) | uint16: 0 released, 1 applied |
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
| 18-27 | Proposed by the strength (18-25) and shifting (26-27) drafts | |
| 28-239 | Reserved | |

The dictionary is one list for every kind, so a brake, a strength machine
and a later kind share one id for the same quantity. Ids are allocated in
order. Blocks by physical domain were considered (second review) and not
used: they would spend ids and tell a parser nothing. Which ids a
component's record pages rotate through is common declaration 3 (section
2.12).

Each input a component uses carries **its own** source, age and validity.
A fresh speed and a stale wind reading can sit side by side, and a decision
maker sees which is which.

**Age counts from the original measurement**, not from when the packet was
built or when the value reached the component that reports it. This holds
for every measurement age in this draft, such as the tire's (section 5.3).
A component that passes on a value from a wired bus or another radio adds
the time the value has already spent on the way. When the source goes
quiet, the age keeps growing, and past the input's timeout the value is
*stale*. A value with no age field of its own becomes *not available*. The
last value heard is never repeated as if it were fresh.

### 2.6 Decision reasons and command reasons

Every automatic change made by a component's own firmware carries a
**decision reason** (as for suspension) and, through bit 7 of the
measurement record, the input that triggered it. The event that logs it
records the triggering input's value at the moment of decision.

A controller may attach a **command reason** (one byte, optional) to a
Motion or Mode command. Its high nibble is a class and its low nibble a
detail, with the values of the common table
([radiant-actuator.md](radiant-actuator.md) section 12.7: for external
automation 0 other, 1 speed, 2 terrain, 3 route, 4 schedule, 5
physiology). The component does not act on it.
It records it in the procedure and in the event, so "pressure dropped to
2.1 bar" in the log can say "external automation: terrain, by the head unit
in slot 3". This is how decisions made outside RadiANT stay explainable.

### 2.7 Common page fields

**Last procedure** (1 byte on a primary page): bits 0-3 the lifecycle state
of actuator section 7 (15 = none since boot), bits 4-7 the controller slot
(15 = none). The full identity is on page 33. A primary page with no byte
to spare carries the **state alone** in 4 bits (15 = none since boot), as
aero page 1 does, so an observer that missed page 33 still sees how the
last procedure ended.

**Page 33, procedure status** (provisional; the broadcast form, which is
untagged. The form tagged towards one controller is longer, and its
carriage is chosen in Phase 0B):

| Byte | Field |
|---|---|
| 0 | 33 |
| 1 | Bits 0-3 lifecycle state; bits 4-7 controller slot |
| 2-3 | Procedure number, low 16 bits (the RadiANT counter, or the BLE procedure id) |
| 4 | Reason, for every state that has one (*pending: waiting for wheel speed*, *blocked: battery*, *rejected: out of range*, ...); for Completed, the completion basis (section 2.8) |
| 5 | Progress, % (0-100; `0xFF` unknown, `0xFD` not supported) |
| 6 | Estimated time remaining, uint8, 1 s, saturating at `0xFC` (`0xFF` unknown, `0xFD` not supported) |
| 7 | Bits 0-3 SEQ; bits 4-7 the class of the command reason (section 2.6) |

**Too hot (a common reason).** A component that pauses to cool says so with
the reason *too hot*, so a display can show "cooling down, 18 s" and not a
device that looks stuck:

- Before the change starts, the procedure is *pending: too hot*. Like any
  pending procedure, it expires at the command's maximum age.
- During the change, it stays *executing*, with the reason *too hot*. The
  time remaining (byte 6) includes the pause, and the pause counts towards
  the execution limit where a kind has one.

A pause to cool is normal operation, not a fault. A component that can no
longer do its job because of heat reports a fault (section 2.14).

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

### 2.9 Activity state (the riding state)

The actuator specification says "while riding" means riding mode plus
motion of the component in the last 60 s. That works for suspension. It
does not work for an aero element, a tire or a brake, whose own inactivity
says nothing about whether the bike is moving. So every component has an
**activity state**: whether the equipment is in use. On the kinds of this
document it is the **riding state**, and *active* means the bike is
moving. Another kind names its own instance with the same rules, as
strength's *load state* does ([radiant-strength.md](radiant-strength.md)
section 7.3).

| Value | Meaning |
|---|---|
| Stationary | A declared source says the equipment is not in use (here: the bike is not moving) |
| Active | A declared source says it is in use (here: *riding*) |
| Unknown | No source, or the source is stale |

The component declares its sources: its own wheel sensor, its own IMU, or
a speed sensor it is bound to and hears directly (section 2.13), with that
reading's age. **Unknown counts as active** for every rule that refuses
something "while active" (in this document, "while riding"). So a
component with no source refuses configuration until the operator confirms
at the component.

**Confirming *stationary* is not pairing** (second review, 2026-12-17). A
component with no source has a **confirmation action** at the component: a
short local action, such as a short press of the button whose long press
opens the pairing window. It confirms *stationary* and opens nothing, so
unlocking an aero element at a trailhead does not open a pairing window.
The action that opens the pairing window confirms *stationary* as well, so
a first setup, which happens inside the window, needs no second press. A
confirmation holds *stationary* for a declared time (a parameter, 60 s by
default) or until a source says *active*. A component with neither a
source nor any control at the component is never stationary, and so can
never be configured: such a design needs one of the two. The activity
state is shown on page 52 and in Status.

### 2.10 Security defaults for these kinds

Telemetry stays readable by anyone, as for every kind. Commands are
authenticated, as for every kind (actuator section 10). For these three
kinds, which can deflate a tire or move bodywork at speed, this table gives
the least a component with **windowed pairing** asks for each operation:

| Operation | Minimum |
|---|---|
| Read live telemetry (state pages, Data, Feature, Status) | Public |
| Read history and the controller table | A slot |
| Aero position, stop, mode, lock | A slot paired in the physical-action window (rider remote, coordinator, head unit) |
| Tire set pressure, step, hold, presets, maintain | A slot paired in the window |
| Aero unlock | Configuration app or service tool, paired in the window, stationary |
| Tire installation limits (section 5.4) | Configuration app or service tool, paired in the window, stationary |
| Brake configuration and calibration | Configuration app or service tool, paired in the window, stationary |
| Use a brake state, or any other sensor's data, to drive automation | A fresh source. Verifying it is optional (below) |

**Open pairing is the manufacturer's choice on these kinds too** (owner
ruling 2026-12-14, keeping fourth-round ruling 8 for every kind). A
manufacturer may ship a component that admits any controller, with the role
it declares (actuator section 10.2). The floors of that section hold: the
declared policy and role are shown in Feature and on page 48, so a head
unit can tell the rider what any nearby controller may do, and 2 slots stay
reserved for windowed pairing. The external review asked to narrow open
pairing here to observation and bench setups. That was not adopted.

For a maker deciding its own policy: every shipping wireless bicycle
actuator the research looked at needs a physical action to pair (SRAM AXS,
Shimano Di2, Fox Neo, TRP and Classified), and the EU Cyber Resilience Act
asks for a secure default configuration from 11 December 2027 (section
11). The profile leaves the choice with the maker.

**Verifying sensor data is optional** (owner ruling 2026-12-14). Most
riders have nobody beside them trying to forge a wheel speed. A component
or a user device may act on telemetry it has not verified. Where a maker
or a rider wants assurance, the existing means apply: `X_AUTH` on the
source's pages, or a bonded BLE link. This is about **data**. It changes
nothing for **commands**, which always carry authentication.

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
- **The members are the configured ones**, not the ones heard at the
  moment. For the group's state, a configured member that does not answer
  counts as *failed: member missing*, so a group never reads *Completed*
  over a silent member. The member's own report should say *unknown* when
  its command went out and nothing came back (it may have run unheard), and
  *failed: member missing* when nothing was sent to it (the host tool and
  the dongle's coordinator, `act_coord.c`, both do). A member whose send
  finds the dongle's command queue full is tried again once and then ends
  *failed: busy* (owner ruling 19).

### 2.12 Declaration records

A kind's declarations (what the component is, and what it can do) need more
room than the feature bits give. On RadiANT they are sent as **declaration
records** on page 57, one per page, in the discovery rotation and on
request. A new declaration needs a new id, not a new page. Pages 58 and 59
stay reserved for the kinds.

**Caching.** A controller may keep a component's declarations, parameter
descriptors and limits for as long as the configuration revision (pages 48
and 49, or Feature) is unchanged. The component raises that revision
whenever any of them changes, a calibration included.

**Several records under one id.** A declaration that is a list (the aero
position list, id 19; shifting's gear table) sends one record per entry,
and byte 2 of each record says which entry it is. A page 70 request names
page 57, the id in descriptor byte 1, and the entry in descriptor byte 2
(`0xFF` for every entry, and for a declaration with one record). So one
lost entry can be asked for alone.

| Byte | Field |
|---|---|
| 0 | 57 |
| 1 | Declaration id: 1-15 common to every kind, 16-239 the kind's own, `0xF0`-`0xFC` manufacturer (level **X**) |
| 2-7 | Value, laid out per id (below, and sections 3.10, 4.3 and 5.5). Unused bytes are `0xFF` |

Common ids:

| Id | Declaration | Bytes 2-7 |
|---|---|---|
| 1 | Position | 2 position scheme: 0 unspecified (byte 3 is then 0), 1 wheel or axle, 2 body, 3 frame, 4 station, `0xF0`-`0xFC` manufacturer. 3 the position in that scheme (below). 4-7 reserved |
| 2 | Activity-state sources (section 2.9) | 2 bit 0 own wheel sensor, bit 1 own IMU, bit 2 a bound speed sensor (section 2.13), bit 3 a confirmation action at the component, apart from pairing; bits 4-7 reserved. 3-4 how long a confirmation at the component holds *stationary*, uint16, 1 s. 5-7 reserved |
| 3 | Measured quantities (C: with a measurement record page) | 2 record index, from 0. 3 number of records. 4-7 up to four quantity ids (section 2.5) that the record page rotates through, manufacturer ids included; `0xFF` unused. One record per four ids |

**Position schemes** (owner ruling 2026-12-17). A wheeled vehicle stays
exactly SIG TPMS. The other schemes let a component that is not at a wheel
say where it is, instead of *not set*:

| Scheme | Byte 3 |
|---|---|
| 1 Wheel or axle | The SIG TPMS *Sensor Position* values: 0 not set, 1 centre front, 2 centre rear, 7-30 by axle and side. A bicycle or a motorcycle uses 1 and 2 |
| 2 Body (worn) | Bits 0-3 the part: 0 not set, 1 head, 2 torso, 3 arm, 4 hand or wrist, 5 leg, 6 foot, 14 other. Bits 4-5 side: 0 centre or none, 1 left, 2 right. Bits 6-7 reserved |
| 3 Frame | Bits 0-1 along: 0 centre, 1 front, 2 rear. Bits 2-3 across: 0 centre, 1 left, 2 right. Bits 4-5 height: 0 middle, 1 top, 2 bottom. Bits 6-7 reserved. The value 3 of each pair is reserved |
| 4 Station | An index from 1, counted from the front (a rowing seat from the bow), or as the machine numbers its stations or cables. 0 not set |

A helmet vent sends scheme 2, head. A component told apart by its type
alone (a derailleur) may send scheme 0.

On BLE the same records, 7 bytes each (the id and the value), follow the
feature bits in the Feature characteristic. Feature is a static table, and
a client reads it with GATT Read Long when it is longer than one ATT
payload. An aero element with 16 positions sends about 20 records, some
150 bytes. The 512-byte limit of an attribute value holds about 70
records.

### 2.13 Inputs from other sensors: direct listening

A component whose own firmware reacts to another sensor (a fairing that
stows on a brake signal, an aero element that needs wheel speed from the
bike's speed sensor) **listens to that sensor itself**. Its maker's app
binds it to the sensor (section 2.2). The profile standardises three
things, so that any head unit can see what the component is doing:

- **What it hears is reported.** Each input is a measurement record
  (section 2.5) with the source *another sensor or component*, its own age
  and its own validity.
- **A stale input is never used.** Each input has a timeout, a parameter.
  An input older than its timeout is reported *stale*, and the component's
  guards apply (sections 4.6 and 5.8).
- **Verification is optional** (section 2.10). A component may listen to an
  open broadcast. One that has been given the source's key verifies
  `X_AUTH`, and ignores a source whose verdict fails.

The binding itself (which sensor, on which radio, with which key if any) is
the maker's business in v1: manufacturer parameters, set by the maker's app
or by any pairing step the maker gives the product. A maker may let a rider
pair a component to **any ordinary ANT+ or BLE sensor, of any make**, such
as a bike speed sensor, and run its automation from it: the sensor needs no
key and no RadiANT support. This is not the pairing of a controller, so the
rules for controllers (slots, roles, the pairing window, the security level)
do not apply to it.
It becomes a standard parameter group once two makers have done it (section
2.1, rule 3). A source may be any sensor the component's radio can hear: a
RadiANT or ANT+ master (a bike speed sensor, a brake component), or a BLE
peripheral.

### 2.14 Faults

Page 1 of every kind has a fault bit. **Page 53 says what is wrong**, in
terms a display can show for a maker it has never met. It is **mandatory**
for every component that can set its fault bit (owner ruling 2026-12-17).
A simple component may send one fixed record, with the part and the failure
type *unknown*.

**Page 53, one record per fault:**

| Byte | Field |
|---|---|
| 0 | 53 |
| 1 | Bits 0-3 reserved. Bits 4-7 record type: 0 fault (this layout), 1 the failed-tag counts of actuator section 10.1 (laid out at Phase 1), 2-15 reserved |
| 2 | Bits 0-3 index of this record, from 0. Bits 4-7 number of records, 0-15 |
| 3 | Severity: 0 notice, 1 degraded (it works, with less capability or accuracy), 2 not working. 3-254 reserved. `0xFF` no fault |
| 4 | Part (below) |
| 5 | Failure type (below) |
| 6 | Maker's code, 0-254, for the maker's own app. `0xFF` none |
| 7 | Reserved |

| Value | Part | Failure type |
|---|---|---|
| 0 | Other | Other |
| 1 | Battery or supply | Too high |
| 2 | Actuator (motor, servo, pump) | Too low |
| 3 | Valve | Disconnected, or no signal |
| 4 | Sensor | Implausible or erratic |
| 5 | Mechanism (linkage, lock) | Jammed or stalled |
| 6 | Radio or bus | Not calibrated |
| 7 | Storage or configuration | Too hot |
| 8 | Consumable (pads, reservoir) | Leaking |
| 9 | Control system (ABS) | Worn or used up |
| 10 | Reserved | Internal error (electronics or firmware) |
| 11-239 | Reserved | Reserved |
| `0xF0`-`0xFC` | Manufacturer | Manufacturer |
| `0xFF` | Unknown | Unknown |

- **Present faults only** (owner ruling 2026-12-17). A record goes when its
  fault goes. A fault that needs `CLEAR_FAULT` or a restart is present
  until then. Past faults are in the event history, where the component has
  one.
- **The fault bit means a real fault** (owner ruling 2026-12-17): it is set
  while any record is *degraded* or *not working*. A *notice*, such as pads
  getting low, is on page 53 and in the events, and does not set the bit.
- **Order**: the most severe first. A component with nothing wrong answers
  a request with one record: count 0 and bytes 3-6 `0xFF`.
- **When it is sent**: when the list changes, in the slow rotation while
  the list is not empty, and on request (page 70).
- **A value a receiver does not know** is shown as *other*. An unknown
  severity counts as *degraded*. The maker's code adds detail, and never
  replaces the part and the failure type.
- **A fault event** carries bytes 3-6 of the record, so live faults and
  history read the same way.
- **On BLE**, bytes 2-6 are an *Equipment Component Status* notification
  when the list changes, and the answer to a Control Point query.

Examples: a brake's wheel-speed sensor unplugged is *degraded, sensor,
disconnected*. A vent that cannot move is *not working, mechanism, jammed*.
A fading tire battery is *notice, battery, too low*.

**Part 1 is the battery or supply only** (owner ruling 22, 2026-12-19).
A fault of the mechanism, a motor or a sensor names that part, never part
1, which a display reads as a battery fault. The records the reference
model and firmware raise, each checked against the table above:

| Kind | When | Severity, part, failure |
|---|---|---|
| Every kind | The battery reading is lost (actuator 12.13) | 0 notice, 1 battery, 3 disconnected |
| Brake | The engagement sensor is lost (3.6) | 1 degraded, 4 sensor, 3 disconnected |
| Aero | A jam (4.5) | 2 not working, 5 mechanism, 5 jammed |
| Tire | The pressure sensor is lost (5.6) | 2 not working, 4 sensor, 3 disconnected |
| Tire | A leak (5.6) | 1 degraded, 0 other, 8 leaking |
| Gear changer | An impact release ([radiant-shifting.md](radiant-shifting.md) section 6, rule 4) | 2 not working, 5 mechanism, 3 disconnected: the motor let go of the linkage |
| Fan | The tachometer fails (12.6) | 1 degraded, 4 sensor, 3 disconnected |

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

**ABS off by a command is the maker's choice, off by default** (owner
ruling 2026-12-19). Turning ABS off lowers a safety margin, which the rule
above forbids to an input, yet *Set ABS Mode* (section 3.12) names *Off*
as mode 0. The two meet here: a brake refuses *Set ABS Mode* 0 with
*rejected: not supported* (reason 11) unless its maker sets kind feature
bit 20, *ABS off by command* (section 3.10). Bit 20 is clear by default. A
maker that leaves it clear typically lets the rider turn ABS off only
through its own app (NFC or BLE), outside this profile; page 1 then reports
ABS state 4 *off by rider* as for any other way it was turned off. With bit
20 set, mode 0 is a Mode command like the others: from a role the
permission table allows, and only while *stationary*. No automation and no
advisory input turns ABS off either way. This is the common rule for
anything a component does not offer
([radiant-actuator.md](radiant-actuator.md) section 12.2): the feature bit
declares it, and the refusal is the one every unoffered item gets.

### 3.2 One component per brake

A front and a rear brake are two components, each with its own device
number and service instance. A group ties them, as for fork and shock. The
brake's **position** is a declaration (section 2.12): front or rear on a
bicycle, and an axle and a side on a vehicle with more wheels. An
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

**Fallback** (second review, 2026-12-17). While engagement is *not
available* (its sensor faulted or calibrating), the application signal is
demand, if demand is available, so a brake light still follows the lever.
A receiver sees the fallback from the two fields on page 1 and needs no
flag. With neither available, the application signal is not available, and
the relay of section 3.8 treats that brake as silent.

### 3.4 Who uses the data

| Consumer | What it uses | Latency that matters |
|---|---|---|
| Brake light (own bike only) | Application signal | Best effort (section 3.7) |
| Head unit, phone, dongle (ride analysis) | Application summaries, ABS episodes, counters | None: pages, events and history |
| An external automation (a head unit app that firms the suspension on braking) | A **fresh** application signal, verified if the automation wants that (section 3.8) | Best effort |
| Rider display (as on Bosch Kiox) | ABS ready, fault, mode; the last braking's duration and distance | Class D |
| Service tool | Pad wear, rotor temperature, calibration, fault history | Class D |

### 3.5 What a first brake must have

| | Level | Items |
|---|---|---|
| Live data | **M** | Demand or engagement (at least one), their validity, application count, change age, fault (page 1) |
| | **O** | Effort (page 1); ABS state on page 1 and ABS detail on page 2; application summaries (pages 3-5); measurement records (page 6) |
| Control | **M** | Query (feature, declarations, state, parameters) |
| | **O** | Configuration (thresholds, wheel circumference, ABS mode); service (calibration, counter reset) |
| Declarations | **M** | Position; demand source; engagement source; report refresh interval |
| | **C** | Effort source and full scale (if effort is reported); measured quantities (with page 6) |
| Common | **M** | Fault, battery, discovery, session id |
| Later | | Recording sessions (high-rate traces), braking work (layout fixed on page 5), advanced diagnostics |

### 3.6 Pages

**Page 1, brake state (M).** Byte 7 is kept free, as on every kind's page
1, so page 1 can be put in an `X_AUTH` secured range, for a consumer that
wants to verify it (sections 2.4 and 3.8).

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
| 1 | Bits 0-3 SEQ. Bits 4-7 ABS mode category: 0 other, 1 road or all-round, 2 off-road or trail, 3 low grip (wet, snow), 4 heavy load (cargo, touring), 14 manufacturer, 15 unknown. *Off* is ABS state 4 on page 1, not a category |
| 2 | ABS mode: the manufacturer's mode number. Names come from the parameter descriptors, so a head unit can show "Trail" without a table of its own. The category of byte 1 lets it show an icon before it has fetched them |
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
| 3, timing | 1-2 application number (the count value it started with); 3-5 start, uint24, 10 ms of device uptime (the session id says which boot), wrapping (section 2.3 rule 1). It wraps every 46.6 h, which a brake that sleeps between rides instead of restarting reaches within one session. A receiver uses it to order and space applications: the wrapped difference of two starts is exact while they are less than 46.6 h apart; 6-7 duration, uint16, 10 ms, saturating at `0xFFFC` (655 s or more). A summary is sent only after its application has ended, so the duration is always known |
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

### 3.7 Reporting is best effort

**Brake data and brake lights are informational. They are not a real-time
safety function** (owner ruling 2026-12-14). The profile sets no latency
target for a brake report and no test gate. A short loop from lever to
light is worth having, and it is not required.

What a brake does, so that the loop is as short as its link allows:

- It declares a **report refresh interval**: how often page 1 is sent while
  the brake is applied. The declared interval must be one the brake keeps.
  While applied, page 1 goes at least every second message, whatever else
  is due, such as an event burst or a summary. A stale-session clear
  window (actuator section 14.1) is the one exception: it holds the
  channel for its few messages, and page 1 goes in the first message
  after it. The interval's least value
  and default is therefore 250 ms, two messages of the 8 Hz channel
  (review 2026-12-19: a 100 ms default could not be met, and a relay
  cancelled while the lever was still down).
- It sends a change of the application signal at its next transmit
  opportunity, and repeats it on the following messages. One lost packet
  then costs one period, not a whole application.
- Page 1 carries the **change age** (section 3.6), so a receiver knows how
  old an edge is when it arrives.
- On BLE the application signal goes out as a notification at once on a
  connection, and as an advertising update for observers.

What to expect. These are facts about the links, not requirements:

- A RadiANT component transmits only in its own slot. A brake on a 4 Hz
  channel reports an edge up to 250 ms late, and one on 8 Hz up to 125 ms.
- A Bike Lights light is commanded only in its own slot, on its 8.02 Hz
  channel (124.6 ms a message). That hop alone has a P95 of about 118 ms. A
  secondary light behind a main light adds about one more period.
- So lever to light through the relay of section 3.8 takes roughly 0.1 to
  0.4 s. The accelerometer brake lights sold today wait for the bike to
  slow, which takes longer. For scale, a fast-rising lamp gains a following
  driver about 135-170 ms over an incandescent one, and no regulation found
  sets any figure (section 11).

The plan measures the loop once on the bench and records it. It does not
tune for it.

### 3.8 The brake-light relay and automation

A coordinator (the dongle, or a host tool) may relay a brake's application
signal to lights as the Bike Lights page 34 Brake Override. This is a
**relay**, not a decision (section 2.2): it maps one signal onto one
existing light command. It is best effort and deliberately simple.

1. **Own bike only.** A brake lights the lights of its own bike: those on the
   same light network as the coordinator. It never reaches another rider's
   lights. Group sync across riders ([device-profiles.md](device-profiles.md)
   section 3.21) carries the blink phase only, never a brake state.
2. **Any brake lights it.** The light is on while any of the bike's brakes
   reports applied. Releasing one brake does not cancel another.
3. **Refresh while applied.** The coordinator re-sends page 34 *force* at
   least every 1 s, so a long application stays lit past a light's override
   cap.
4. **Release, or silence, clears it.** When every brake is released, or has
   not been heard for 3 of its refresh intervals (a declared interval under
   250 ms counts as 250 ms, the shortest a brake's page 1 keeps), the
   coordinator sends *cancel* three times. A held lever therefore keeps the
   light on until the brake falls silent. If all three are lost, the light's own cap ends the
   override: 5 s in RadiANT lights
   ([device-profiles.md](device-profiles.md) section 3.21). The ANT+ profile
   gives the override no length, so a foreign light's cap is unknown, which
   is why the coordinator always cancels.

**A RadiANT light that is off stays off** (owner ruling 78). Mode 0, a head
unit's plain *off*, is truly off and ignores the *force*. A rider who wants
only the brake light picks the optional custom mode 61, dark except when
braking ([device-profiles.md](device-profiles.md) section 3.21). The
coordinator sends the same page 34 either way and the light decides. The
ANT+ profile does not say what a foreign light that is off does with a
*force*.

The relay acts on page 1 as it hears it, unverified. A forged brake light
only annoys, and rule 4 and the cap bound it.

**Automation that uses a brake signal** (a head unit app that firms the
suspension on braking, a maker's fairing that stows) runs on a user device
or in a maker's firmware, not here. It needs a *fresh* signal, and the
change age and the refresh interval tell it how fresh. Verifying the signal
is optional (section 2.10). A brake that offers verification puts page 1
under `X_AUTH`. Two properties of `X_AUTH` matter to a consumer
([radiant-security.md](radiant-security.md) section 3.2): the verdict
arrives W to 2W-1 messages after the data, and one lost packet makes its
whole window *unverifiable*. Unverifiable is not *failed*. Only a failed
verdict means a forgery.

### 3.9 Commands, events, parameters

- **Commands**: Query, Configuration and Service only. *Set ABS mode* is a
  Mode command, refused while riding (section 2.9). Calibrate effort zero
  and full scale (service). Reset service counters (service). There is
  **no Motion class**.
- **Communication-loss behaviour**: not applicable, because nothing moves.
  Declared *not applicable* (14) in page 49 subpage 1 byte 5, the value
  the v1 freeze gives (section 3.12) and actuator section 9 lists.
- **Events**: application (the summary), ABS episode, ABS fault and
  recovery, pad wear low, over-temperature, sensor fault, calibration
  changed.
- **Parameters** (standard ids from Phase 1): engagement threshold (% of
  effort, or a pressure), wheel circumference (for speed and distance),
  report refresh interval, pad-wear warning level, over-temperature warning
  level.

### 3.10 Declarations and feature bits

Declared in Feature and as declaration records (section 2.12):

- **Position** (M): common declaration 1.
- **Demand source** (M): lever switch, lever position sensor, other,
  not supported.
- **Engagement source** (M): line pressure threshold, caliper force, rotor
  torque, other, not supported. At least one of demand and engagement is
  supported.
- **Effort source and full scale** (C): lever travel (%), line pressure
  (bar), force (N), torque (N·m).
- **Measured quantities** (C, with page 6): the measurement ids page 6
  rotates through, as common declaration 3 (section 2.12).
- **Report refresh interval** (M).

| Id | Declaration | Bytes 2-7 |
|---|---|---|
| 16 | Sources (M) | 2 demand source: 0 other, 1 lever switch, 2 lever position sensor, `0xFD` not supported. 3 engagement source: 0 other, 1 line pressure threshold, 2 caliper force, 3 rotor torque, `0xFD` not supported. 4 effort source: 0 other, 1 lever travel, 2 line pressure, 3 force, 4 torque, `0xFD` not supported. 5 report refresh interval, uint8, 10 ms. 6-7 reserved |
| 17 | Effort full scale (C) | 2 the quantity id of the effort source (section 2.5: 8, 9, 10 or 11). 3-4 the value that reads as 100 % effort, in that quantity's type and unit. 5-7 reserved |

Kind-specific feature bits: 16 ABS detail, 17 application summaries, 18
distance and work, 19 measurement records, 20 ABS off by command (*Set ABS
Mode* 0 is taken; only with bit 16; section 3.1), 21-31 reserved.

### 3.11 Security notes

A **forged application** can light someone's brake light. Section 3.8 bounds
that: silence clears it, and the light's own cap ends it. A brake light
follows its brakes through the coordinator, which pairs them by device
number. Brake data is informational, and nothing may depend on it for
safety (section 3.1).

### 3.12 v1 freeze (Phase 1a)

Pages 1-6 and declarations 16-17 above are v1. The rest, against the
common model ([radiant-actuator.md](radiant-actuator.md) Part 3):

| Item | v1 |
|---|---|
| Kind opcode `0x10` | `SET_ABS_MODE`: 0 the maker's ABS mode number (parameter 21's enumeration); 1 [reason]. Mode class; refused while riding (*blocked: not stationary*). Without bit 16: *Op Code Not Supported*. Mode 0 (*Off*) without bit 20: *rejected: not supported* (11; on BLE *Invalid Parameter*), checked after the range (a mode above the last is *out of range*) and before the activity (section 3.1) |
| Calibrate (`0x0E`) | Routine 1 effort zero, 2 effort full scale |
| Reset Counters (`0x0F`) | Group 1 the service counters (pages 2-5 counts) |
| Command set | Query, Configuration and Service only: no Motion class; latency class *no command class* on page 49 |
| Parameters | 16 engagement threshold, uint8, % of effort. 17 wheel circumference, uint16, 1 mm. 18 report refresh interval, uint8, 10 ms, 25-100, default 25 (250 ms: section 3.7). 19 pad-wear warning level, uint16, 0.01 mm. 20 over-temperature warning level, sint16, 0.1 °C. 21 ABS mode, enumeration with the maker's mode names (read; set with `0x10`) |
| Events | 16 application summary (application number, uint16; peak effort, %; ABS episodes, uint8). 17 ABS episode (episode count, uint16; duration, uint16, 10 ms). 18 pad wear low (pad remaining, uint16, 0.01 mm; `0xFF` x2). 19 over-temperature (rotor temperature, sint16, 0.1 °C; `0xFF` x2). ABS faults and sensor faults are the common fault events; calibration is common event 9 |
| Communication loss | Declared *not applicable* (14) |
| Brake Data (`0x0130`) | Flags (uint16); page 1 byte 1 bits 4-7 (demand, engagement); application count (uint16); change age; effort; page 1 byte 6. Bit 0: ABS detail (page 2 bytes 1 bits 4-7, 2-7: 7 bytes). Bit 1: application summary, 13 bytes: page 3 bytes 1-7 (number uint16, start uint24, duration uint16), then page 4 bytes 2-7 (peak effort, episodes, entry and exit speed uint16); page 4's application-number byte is not repeated. Bit 2: distance and work (4 bytes). Bit 3: measurement records. Bits 4-15 reserved |
| Page map | [device-profiles.md](device-profiles.md) section 3.24 |
| Vectors | `tests/vectors/ecomp/brake.json` |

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

No major race body found allows moving aerodynamic parts.

- **UCI.** Article 1.3.024 prohibits "any device, added or blended into the
  structure, that is destined to decrease, or which has the effect of
  decreasing, resistance to air penetration". Outside mountain bike racing,
  a technical innovation may not be used until the UCI has approved it
  (article 1.3.004).
- **World Triathlon** carries the same fairing text (competition rules 5.2
  c and 5.2 l). IRONMAN's rules are reported to prohibit fairings as well.
- **IHPVA** allows fairings. It forbids aerodynamic devices powered from
  non-human sources (3.1.1) and geometry that can be altered during use
  (3.1.6).

So every element has a **lock** (section 4.5).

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
| Position list | C (discrete) | Up to 16 entries: position %, a **semantic id** (Home, Deployed, Intermediate, Open, Closed, Custom *n*), and a manufacturer name through the parameter descriptors. A semantic id other than Custom appears at most once in a list, so `SET_POSITION` is never ambiguous: a second intermediate stop is Custom *n* |
| Effects | M | Two bitmasks, *rises when moving towards 100 %* and *falls when moving towards 100 %*, over: drag, cooling, side force (crosswind sensitivity), stability, downforce, noise, other. A vent: cooling and drag rise. A fairing: drag falls, side force rises |
| Feedback | M | None (open loop), estimated (counted steps or a model, with a reference routine), measured (a sensor) |
| Motion time | M | Two values in ms: home to 100 %, and 100 % to home. Asymmetric times are allowed from the start |
| Power-loss behaviour | M | What the **mechanism** does with no power: holds, returns to home, goes to 100 %, unknown (a back-drivable servo). A property of the hardware, separate from any commanded fallback |
| Fallback position | M | Where the element goes when **commanded** to fall back (communication loss, an input lost, low battery): a position %, or *hold*. **No default**: a maker must declare it. A vent may fall back open, because open is the cooling-safe state |
| Lock position | M | Where the element holds while locked: a position %, or *where it is*. It must be a position the element can ride in indefinitely |

The declaration records (section 2.12), besides the common position (scheme
2, head, for a helmet):

| Id | Declaration | Bytes 2-7 |
|---|---|---|
| 16 | Element (M) | 2 element type: 0 other, 1 vent, 2 fairing or panel, 3 spoiler or wing, 4 airbrake, 5 cockpit position, `0xF0`-`0xFC` manufacturer. 3 bits 0-1 feedback: 0 none, 1 estimated, 2 measured; bits 2-3 power-loss behaviour: 0 holds, 1 returns to home, 2 goes to 100 %, 3 unknown; bit 4 discrete positions (0 = continuous); bit 5 the fallback is *hold*; bit 6 the lock position is *where it is*; bit 7 home is the lowest-profile end. 4 resolution, % (continuous), or the number of positions (discrete). 5 fallback position, % (when bit 5 is 0). 6 lock position, % (when bit 6 is 0). 7 reserved |
| 17 | Effects (M) | 2 the mask *rises towards 100 %*. 3 the mask *falls towards 100 %*. In both: bit 0 drag, 1 cooling, 2 side force, 3 stability, 4 downforce, 5 noise, 6 other, 7 reserved. 4-7 reserved |
| 18 | Motion times (M) | 2-3 home to 100 %, uint16, 1 ms, saturating. 4-5 100 % to home, the same. 6-7 reserved |
| 19 | Position list entry (C, discrete) | 2 entry index, 0-15. 3 number of entries. 4 position, %. 5 semantic id: 0 home, 1 deployed, 2 intermediate, 3 open, 4 closed, 16-31 custom 1-16, `0xF0`-`0xFC` manufacturer; ids 0-4 at most once per list. 6-7 reserved. One record per entry |
| 20 | Automatic triggers (O, with automatic mode) | 2 the triggers the maker's automation uses, for display only: bit 0 speed, 1 braking, 2 cornering, 3 crosswind, 4 gradient, 5 temperature, 6 other, 7 reserved. 3-7 reserved |

### 4.4 Position: requested, estimated, measured

The primary page reports **requested** and **current** position separately,
with the **basis** of the current one:

| Basis | Meaning | Example |
|---|---|---|
| Measured | A sensor reads it | Potentiometer, encoder, a smart servo's position report |
| Estimated | Counted or modelled since the last reference | A stepper with a referencing run, as car flap motors have |
| Assumed | The commanded position, after the motion time, with no confirmation | A hobby servo |
| Unknown | Nothing is known | An estimated element before its reference run, or after power loss with a back-drivable mechanism |

A *Completed* procedure carries the same basis (section 2.8), except that
a motion completed before the reference run reports *assumed*, because 3
is *already there* among the completion bases. An element with estimated
position reports *unknown* on page 1 from every power-up, the first boot
included, until its reference routine has run, and may run it at power-up,
as car shutter motors do (the reference: `radiant_act_aero_reference_done`;
the first boot added 2026-12-19). Its lock reached before then is *not
verified* (4.5).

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
| Locked, not verified | At the lock position by assumption (open loop, or an estimated element before its reference run since power-up) |
| Lock failed | The lock position was not reached (jam, fault). A fault event is raised |

Rules:

- **Locking** is a Mode command, allowed while riding. While teach is open it
  starts no move (actuator section 16.6). **Unlocking** is a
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
- **STOP during the lock motion** (owner ruling 2026-12-19, actuator
  section 9): the lock motion finishes and the element locks. A
  manufacturer that chooses another policy gives the lock up: the element
  is *unlocked*. A lock motion ended by the common rule of a gate is *lock
  failed*. The element is never left *moving to lock position* with
  nothing moving.
- **STOP during the fallback** (review d55671e7, actuator section 9): the
  fallback to the safe position finishes; a `STOP` never reverses it while
  its cause (a low battery, inputs lost, communication loss) stands. A
  `STOP`'s return elsewhere is an ordinary move under a fault or a low
  battery: it ends there, unless it is going to the safe position. In
  teach a `STOP` starts no return (actuator section 16.6). Under a
  critical battery the fallback in progress finishes unless the
  manufacturer's policy is *keep* (which stops it where it is), and the
  element stays *at fallback* (owner ruling 43).
- **A jam** is a fault (*not working, mechanism, jammed*): the motion ends
  *failed: fault* and a lock in progress *lock failed*. `CLEAR_FAULT` or a
  restart ends it, and the element moves again (triage 2026-12-19).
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
| Live data | **M** | Mode, requested position, position and its basis, moving, lock state, fault, last procedure state (page 1) |
| | **C** | Decision reason and input records on page 2 (with automatic mode) |
| Control | **M** | `MOVE_TO(%)` and `SET_POSITION(semantic id)`, `STOP`, `LOCK`, `UNLOCK` |
| | **O** | `SET_MODE(MANUAL \| AUTO)`, `APPLY_PRESET`, `CALIBRATE` (reference run), `CLEAR_FAULT` |
| Declarations | **M** | Element type, range, supported positions, effects, feedback, motion times, power-loss behaviour, fallback position, lock position |
| | **O** | Automatic triggers (declaration 20, with automatic mode) |
| Common | **M** | Fault, battery, discovery, authenticated control |
| Later | | Signed lock state; cycle counter. Actuator current and temperature exist now as **O** measurement ids 16-17 |

### 4.8 Pages

**Page 1, element state (M).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ. Bits 4-7 mode: 0 manual, 1 automatic, 2 transport, 3 service, 4 degraded, 14 manufacturer, 15 unknown |
| 2 | Requested position, % (0-100). Meaningful only when *request present* is 1 (section 2.3, rule 4) |
| 3 | Position, % (0-100; `0xFF` unknown, `0xFE` not available) |
| 4 | Bits 0-1 basis: 0 measured, 1 estimated, 2 assumed, 3 unknown. Bit 2 moving. Bit 3 fault present. Bit 4 rider override active. Bit 5 at fallback by rule (cleared when the element's own automation, or the rider at the element, moves it away, or a command does, section 4.9). Bit 6 request present: a requested change is outstanding, set while a move to byte 2's position is in flight and cleared when it ends (owner ruling 2026-12-19; the same meaning on every kind). Whether the element is open or closed is its position, byte 3. Bit 7 reserved |
| 5 | Bits 0-2 lock state (section 4.5: 0 unlocked to 5 lock failed; 7 unknown). Bits 3-6 last procedure, the state alone (section 2.7; the slot is on page 33). Bit 7 reserved |
| 6 | Decision reason of the last automatic change (section 4.6; `0xF0`-`0xFC` manufacturer) |
| 7 | The `X_AUTH` tag byte when page 1 is secured (section 2.4); otherwise `0xFF` |

The semantic position is not sent: a receiver derives it from the position
and the declared position list.

**Page 2, input records (C, automatic mode; bit 16)**: section 2.5's format,
rotating through the inputs the element uses.

### 4.9 Commands, latency, failure

- **Commands**: `MOVE_TO(%)`, `SET_POSITION(semantic id)`, `STOP`,
  `CANCEL`, `LOCK` (Mode), `UNLOCK` (Configuration), and the optional set
  of section 4.7. A target outside the position range is *rejected: out of
  range*, never clamped. A continuous element takes a target at its nearest
  resolution step and reports the accepted target, as a tire does (section
  5.6). An element with discrete positions accepts only those, and any other
  target is *rejected: out of range*.
- **Latency class**: C (150 ms) is expected for most elements. An element
  whose maker's automation reacts to braking declares B.
- **Communication loss**: *Hold* by default. An element may declare
  *fallback after T*. Locked elements hold (section 4.5). After that
  fallback, the maker's automation, or the rider with the element's own
  button or lock control, or any controller's command moving the element
  away from its fallback position ends *at fallback* (page 1 byte 4 bit 5),
  and T does not run again until a controller whose role may command motion is heard (owner
  rulings 83 and 88, 2026-12-22; actuator section 9).
- **Battery** (owner rulings 43, 44 and 45, 2026-12-19, and 47,
  2026-12-20; actuator section 9): below the low threshold the element
  goes to its fallback position, unless locked. A low battery is a
  warning: the rider may override the fallback with a move of their own
  (the element is then no longer *at fallback*), and the next reading of
  the same level does not overrule them. A rider's move already in flight
  when the battery becomes low finishes, as for every other motor kind,
  and the fallback does not run for that crossing, then or when the move
  ends: the rider has overridden it. With no rider's move in flight (the
  element at rest, or the maker's automation moving, which ends) the
  fallback runs. The maker's automation does not override it. Below the critical
  threshold (likely to fail the action; the manufacturer's, half of low
  when unset, so 5 % with the default low of 10 %) the element goes on to
  its fallback, or stays at it: the rider's moves are *blocked: battery*,
  except a move to the fallback position itself (the safe state, always
  taken), a rider's move in flight ends *failed: battery*, and no command,
  `STOP` included, clears *at fallback*. A battery back above the critical
  threshold takes the rider's moves again, and one no longer low the
  automation's; either, moving the element away from its fallback, ends
  *at fallback* (owner ruling 89, 2026-12-22). A lost battery reading is
  neither low nor critical (actuator 12.13).
- **Events**: change (with the reason, the triggering input and its value),
  lock state change, fallback entered (with the reason), reference run,
  jam, fault.
- **Parameters** (standard ids from Phase 1): minimum dwell, input timeout,
  maximum moves per minute (wear and battery). A maker's automation
  thresholds are manufacturer parameters until they settle.

### 4.10 Feature bits

16 input records page; 17-31 reserved. Which triggers a maker's automation
uses is display information, so it is declaration 20, not feature bits
(section 1.3).

### 4.11 v1 freeze (Phase 1a)

Page 1, page 2 and declarations 16-20 above are v1. Page 1 byte 6 takes the
common decision-reason table (actuator section 12.7; `0xFF` none since
boot).

| Item | v1 |
|---|---|
| Commands | Common only: `MOVE_TO` (`0x28`), `SET_POSITION` (`0x29`, the semantic ids of declaration 19), `STEP` (`0x2A`, O), `STOP`, `CANCEL`, `LOCK`, `UNLOCK`, `SET_MODE`, `INPUT`. No kind opcodes |
| Parameters | 16 minimum dwell, uint16, 0.1 s. 17 maximum moves per minute, uint8. The input timeout is common parameter 7 |
| Events | Common only: 2 change, 10 lock, 11 fallback, 9 reference run, 3 and 4 faults (a jam is a fault) |
| Feature bits | 16 input records page, 17-31 reserved |
| Aero Element Data (`0x0140`) | Flags (uint16); mode; requested position; position; page 1 byte 4; page 1 byte 5. Bit 0: decision reason. Bit 1: input records. Bits 2-15 reserved |
| Page map | [device-profiles.md](device-profiles.md) section 3.25 |
| Vectors | `tests/vectors/ecomp/aero.json` |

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
  January 2026, and the UCI stopped authorising the system for the 2026
  season, because it could no longer be bought.
- **Scope Atmoz.** An air reservoir in the hub, filled by hand pump, with a
  mechanical valve and two wireless buttons, at about 0.5 bar/s either way.
  The UCI authorised built-in tire pressure management in professional
  road racing from 1 April 2022, describing a system with no moving parts
  or compressors.
- **Truck and tractor central tire inflation (CTIS).** Fixed modes with a
  speed cap each, pressure measured with the line static, a check 30 s
  after each change, a fault when a change outlasts its allowed time, and a
  shut-off when a leak outruns the pump. SAE J1939 carries target and
  current pressure per channel, a mode and fault flags.

**Direction is a capability.** A device may only add pressure (a pump or a
cartridge that tops up), only remove it (a vent valve), or do both. Each
declares which, and a one-way device implements the part that applies.

### 5.2 One component per tire, measuring what it controls

- **One component per tire**, with its **position** declared. A group ties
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
| Measurement age | Page 2, joined to page 1 by SEQ | M | Time since the reading was taken, so a stale value is visible |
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
| Position | M | Common declaration 1 (section 2.12) |
| Directions | M | Inflate, deflate, both (also feature bits 16 and 17) |
| Inflation source | C (inflate) | Wheel-driven pump (with its minimum speed), electric pump, refillable reservoir, single-use cartridge, other |
| Deflation method | C (deflate) | Vent to ambient, return to reservoir, other |
| Nominal rates | M | One for each direction the device supports, in 0.1 hPa/s. A wheel-driven pump also gives hPa/km |
| Measurement quality | M | Section 5.3 |
| Hardware floor and ceiling | M | hPa |
| Valves normally closed | M | Must be *yes*: power loss never vents a tire. Declared so a tool can check it |

The declaration records (section 2.12), besides the common position:

| Id | Declaration | Bytes 2-7 |
|---|---|---|
| 16 | Mechanism (M) | 2 inflation source: 0 other, 1 wheel-driven pump, 2 electric pump, 3 refillable reservoir, 4 single-use cartridge, `0xFD` not supported (a deflate-only device). 3 deflation method: 0 other, 1 vent to ambient, 2 return to reservoir, `0xFD` not supported (an inflate-only device). 4 bit 0 valves normally closed (always 1); bit 1 measurement mode: 0 continuous, 1 static only; bits 2-7 reserved. 5 minimum wheel speed of a wheel-driven pump, uint8, 0.1 m/s (`0xFD` not supported). 6-7 settle time, uint16, 1 ms (static only; `0xFFFD` otherwise) |
| 17 | Nominal rates (M) | 2-3 inflate, uint16, 0.1 hPa/s. 4-5 deflate, the same. 6-7 inflate per distance, uint16, 1 hPa/km (a wheel-driven pump). `0xFFFD` for each one the device lacks |
| 18 | Measurement quality (M) | 2-3 accuracy, the fixed part, uint16, 1 hPa. 4 accuracy, the part that scales, uint8, 0.1 % of reading (`0xFD` if the maker states none). 5 resolution, uint8, 1 hPa. 6-7 minimum tolerance, uint16, 1 hPa |
| 19 | Hardware limits (M) | 2-3 floor, hPa. 4-5 ceiling, hPa. 6-7 reserved |

### 5.6 Commands and target behaviour

| Command | Class | Level | Meaning |
|---|---|---|---|
| `SET_PRESSURE(target)` | Motion | M | Absolute: go to *target* hPa. The primary command. Safe to repeat |
| `HOLD` | Motion | M | Close the valves, stop the pump, and set the target to the last valid pressure (while air still settles, see section 5.7). In Maintain mode the target is the maintained setpoint, so `HOLD` sets it there: "stop here" |
| `CANCEL` | Motion | M | End the current procedure; the same as `HOLD` for this kind, **in every mode** (owner ruling 2026-12-17). In Maintain mode the pressure reached becomes the setpoint, so nothing tops it back up afterwards |
| `STEP(up \| down)` | Motion | O | Set a new target one configured step from its base (the up and down steps may differ; the base is in the table below). Carries the request sequence of actuator section 6 |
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
| What `STEP` steps from | In Maintain mode, the target (the setpoint). In Manual mode, the target while a change is executing or pending, so quick presses stack; otherwise the **current pressure**, if valid and no older than the step basis age (a parameter), and if not, *blocked: measurement stale*. A target left over from a finished change is never the base, so a tire that has drifted or been let down by hand steps from where it is (second review, 2026-12-17) |
| Duplicate request (same procedure identity) | The existing procedure's result is returned; nothing runs again (actuator section 6) |
| New command during an active change | The common supersession rule: the old procedure ends *superseded*, and the new target applies from the current state |
| Measurement invalid or stale when a change would start | *Blocked: measurement stale*. The device may first take a static reading, inside the command's validity |
| Sensor fails during a change | Valves close; the procedure ends *failed: sensor*; a fault is raised |
| Waiting for wheel speed (a wheel-driven pump) longer than the command's validity | *Expired*. While waiting it is *pending* with the reason *waiting for wheel speed*: waiting is not failing |
| A change runs past its execution limit | Valves close; *failed: timeout* |
| The pump must cool before or during a change | Valves closed while it waits. *Pending* or *executing* with the reason *too hot* (section 2.7). If the pause outlasts the execution limit, *failed: too hot*. A leak effort already running (5.8 rule 6) keeps its own deadline through the pause: when it is spent the change ends *failed: leak* with event 18, cooling or not (review d55671e7) |
| Reservoir or cartridge exhausted mid-change | Valves close; *failed: reservoir empty*, with the pressure reached. This holds whether the pressure comes from a real sensor or from the device's own estimate, for as long as the change still needs air. The pressure reported is the last reading, unchanged. A change already within tolerance of its target, or past it, needs no more air: it settles and completes (review 2026-12-19) |
| After a change or a Maintain top-up that failed or expired | **The tire rests where it is** (owner ruling 2026-12-19): no target is put back, the target is cleared (page 1 bytes 4-5 `0xFFFF`, *target set* 0), and Maintain does not try again on its own. A new command sets the next target. A low battery is rule 5's: the target becomes the pressure reached. Nothing retries without end |

**Order of checks.** Two implementations must give the same answer when
several rows apply, so a component tests a pressure command in this order
and answers with the first row that applies:

1. authentication and role (actuator section 8);
2. installation limits set (*blocked: not configured*);
3. target inside the effective limits (*rejected: out of range*);
4. lock, mode and a critical battery (*blocked*, with the reason; a low
   battery is a warning, owner ruling 44);
5. measurement valid and fresh (*blocked: measurement stale*);
6. already within tolerance (*completed*, basis *already there*);
7. direction (*rejected: direction not supported*).

So a deflate-only device asked for a target a few hPa above its current
pressure, but inside the tolerance, completes and does not refuse. `HOLD`
and `CANCEL` pass only check 1: they are always obeyed, as `STOP` is, while
riding too (actuator section 8).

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
| Maintain | O (inflate-capable only) | The component's own firmware keeps the pressure in a band around the target: tops up a slow leak, temperature and altitude drift. Never deflates on its own unless it declares *maintain both ways* (feature bit 24) |

**Maintain stays on when the rider commands** (owner ruling 2026-12-27). It
only serves the pressure the rider chose. So `SET_PRESSURE`, `STEP` and
`APPLY_PRESET` give it a new setpoint, and it goes on from there. After a
`HOLD`, a `CANCEL` or a `STOP` during a top-up or a change, the pressure
reached is the setpoint, and nothing pumps back to the old one. It is not an
automation that a rider's command overrides (actuator section 8 rule 1). A
rider's command against a pressure that a coordinator or a head unit has set
starts an override as on every kind, and Maintain stays on then too. Maintain
ends with a `SET_MODE`, a fault that degrades the device, or a restart. A failed change or top-up leaves it on with no target, so the tire rests
until the next command (section 5.6).

**The pressure reached is the one at rest.** A reading taken while air flows,
or before it has settled, is off (section 5.3). So after a stop the target
follows the valid readings until the first one taken at least the settle time
after the air stopped, and that one stays. The settle time is the declared
one, or 3 s on a device that declares none. Until then Maintain starts
nothing, and without a reading it does not start at all: a pump that the rider
stopped stays stopped, and a tire that settles higher is not let out by
*maintain both ways*. This holds for `HOLD`, `CANCEL`, `STOP` and the stop at a
low battery, in every mode, and for a stop that comes just after a change has
ended. If no air flowed, for example because the change was still *pending*,
the reading in hand counts at once. A `STEP` in this time steps from the newest
reading, which is the target then. A new pressure that is accepted ends the
wait.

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
4. **Communication loss: no new changes.** An executing change finishes,
   because it is bounded. Then nothing more happens until a command arrives.
   Maintain mode keeps running on the device's own sensor. This is the
   declared behaviour *Hold* of actuator section 9. It is not the `HOLD`
   command, which stops a change.
5. **Low battery: stop.** As the `HOLD` command does: valves closed, and
   a change in progress ends *failed: battery*; the tire rests where it
   is. The stop runs when the battery becomes low and again when it
   becomes critical (owner ruling 43, actuator section 9), not at every
   reading. A low battery is a warning (owner ruling 44): a later rider
   command overrides the stop and runs, while Maintain's own top-ups wait
   for the battery. A critical battery refuses new changes (*blocked:
   battery*); `HOLD` and `STOP`, the safe state (a closed valve), are
   always obeyed.
6. **Leaks.** A falling pressure faster than the *leak threshold* raises a
   *leak* event and fault. If a loss outruns the inflation rate, the pump
   keeps inflating for a bounded **leak effort** the manufacturer sets
   (for its battery and heat; the reference 120 s), so the pressure falls
   more slowly and the rider has time to react. Then the change ends
   *failed: leak*, event 18 *puncture suspected* says so, and the tire
   rests where it is (owner ruling 2026-12-19), so a reservoir or a battery
   is never emptied into a hole (the CTIS rule). Maintain does not start
   again on its own. The rule is the same whether the pressure comes from
   a real sensor or from the device's own estimate, for as long as the
   change still needs air; a real reading is reported as measured, never
   lowered by an estimated loss. Nothing else that holds the change, such
   as a pause to cool or a wheel pump waiting for speed, extends the
   effort (review d55671e7).
7. **Measure before trusting.** A change starts only from a valid, fresh
   measurement (section 5.6). A device that measures only static verifies
   the result after its settle time before reporting *completed, measured*.
8. **Waiting is not failing.** A wheel-driven pump below its minimum speed
   leaves the procedure *pending: waiting for wheel speed* until it can run
   or the command's validity ends.

### 5.9 What a first tire actuator must have

| | Level | Items |
|---|---|---|
| Live data | **M** | Pressure, validity, target and *target set*, activity, mode, fault (page 1); measurement age, last verified pressure, last procedure (page 2); effective limits (page 3) |
| | **C** | Reservoir page 4 (reservoir or cartridge source) |
| | **O** | Thermal and rates page 5; measurement records page 6; estimated time remaining (page 33) and inflation capacity (page 4) |
| Control | **M** | `SET_PRESSURE`, `HOLD`, `CANCEL`; installation limits |
| | **O** | `STEP`, presets, maintain, lock |
| Declarations | **M** | Position, directions, rates, measurement quality, hardware limits, valves normally closed |
| | **C** | Inflation source, deflation method |
| Common | **M** | Fault, battery, discovery, authenticated control |
| Later | | Pump energy, valve and pump cycle counters, sealant detection, temperature-compensated cold pressure |

### 5.10 Pages

Pressure is **uint16 in hPa** (1 hPa = 1 mbar), **gauge**, over 0-65.5 bar,
on both radios (owner ruling 2026-12-14). Gauge pressure is what a rider
sets and what a tire's and a rim's limits are written in, and it does not
move with altitude. This follows the deployed ANT+ tire pressure sensors.
It is neither the GATT Pressure type (uint32, 0.1 Pa) nor the Tire Pressure
of the SIG TPMS Service (absolute pressure in 1/16 kPa, 15 bits, to
20.5 bar). A device that also exposes the stock TPMS service converts
there: absolute = gauge + ambient, and 1 hPa is 1.6 TPMS steps.

Rates are **sint16 in 0.1 hPa/s**, positive while inflating, and
saturating. A wheel-driven pump at its minimum speed manages about 2 hPa/s, and
a vent can pass several hundred.

**Page 1, tire state (M).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ. Bits 4-7 activity: 0 idle, 1 inflating, 2 deflating, 3 measuring (settling), 4 pending (the reason is on page 33), 14 manufacturer, 15 unknown |
| 2-3 | Pressure, hPa |
| 4-5 | Target, hPa. Meaningful only when *target set* is 1 |
| 6 | Bits 0-1 measurement validity (section 5.3). Bit 2 target set. Bit 3 fault present. Bit 4 locked. Bits 5-7 mode: 0 manual, 1 maintain, 2 transport, 3 service, 4 degraded, 6 storage, 7 unknown (the common list in 3 bits; storage moved from 5 to 6 at Phase 1a) |
| 7 | The `X_AUTH` tag byte when page 1 is secured (section 2.4); otherwise `0xFF` |

The validity on page 1 already says when a reading cannot be trusted. Its
age is on page 2, which joins page 1 by SEQ.

A coordinator that passes the pressure on as a measurement, such as the
dongle's bridge adapter (`apps/dongle_thread/src/act_kind_tire.c`), does
so only when it is valid or provisional, and only when the page 2 of the
same SEQ gives a measurement age that, plus the time since that page 2
arrived, is within 10 s. A page 2 that finds the reading fresh posts it,
so the pressure does not wait for page 1 to change.
That is the default step basis age (parameter 23), the age at which the
tire itself calls its reading stale. Until a page 2 arrives, the pressure
waits. A stale, unavailable or faulted reading is not posted again as a
new sample. The raw validity is still posted, for diagnostics (review
2026-12-19).

**Page 2, verification and procedure (M).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ. Bits 4-7 source of the current target: 0 none, 1 rider, 2 preset, 3 coordinator, 4 external automation, 5 maintain (loss), 6 maintain (temperature or altitude), 7 safety stop (leak), 14 manufacturer, 15 unknown |
| 2-3 | Last verified pressure, hPa |
| 4 | Age of the verified pressure, uint8, 1 s, saturating at `0xFC` |
| 5 | Last procedure (section 2.7) |
| 6 | Bit 0 installation limits set. Bits 1-7 reserved |
| 7 | Measurement age of the pressure on page 1 of the same SEQ, uint8, 0.25 s, saturating at `0xFC` (63 s or more) |

**Page 3, effective limits (M).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ; bits 4-7 reserved |
| 2-3 | Effective floor, hPa (`0xFFFE` not available: installation limits not set) |
| 4-5 | Effective ceiling, hPa (the same) |
| 6-7 | Configured tolerance, hPa |

**Page 4, reservoir (C, bit 19).** Sent, with bit 19 set, by every
inflating device whose source is a refillable reservoir or a single-use
cartridge (declaration 16 byte 2 value 3 or 4).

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
| 4-5 | Rate, sint16, 0.1 hPa/s, measured while changing, saturating |
| 6-7 | Leak rate, sint16, 0.1 hPa/min, estimated at rest; positive means loss; saturating (about 3.3 bar/min). A tubeless slow leak of 1 bar a day is about 7; the smallest step is 0.14 bar a day |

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
  reservoir empty, leak, sensor, too hot, timeout.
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
page, 21 lock, 22 measurement records page, 23 relative steps, 24 maintain
both ways (maintain mode may also deflate), 25-31 reserved.

### 5.13 Tire pressure telemetry for existing head units

Tire pressure monitoring stays the stock pair, **ANT+ Tire Pressure `0x30`
and the SIG TPMS Service**, each followed as published (owner ruling,
third round). A tire actuator **may also** open the stock profile on the
same device number, as a combined radar and tail light opens Bike Lights
beside its radar, so a head unit that knows only TPMS still shows the
pressure. The actuator's own pages are authoritative for target, activity
and mode. This waits for the TPMS plan, which must first pin the `0x30`
page layout.

### 5.14 v1 freeze (Phase 1a)

Pages 1-6 and declarations 16-19 above are v1.

| Item | v1 |
|---|---|
| Kind opcode `0x10` | `SET_PRESSURE`: 0-1 target, uint16, hPa; 2 [reason] |
| Common commands | `HOLD` (`0x2C`), `CANCEL`, `STEP` (`0x2A`, O: request sequence, then *n* = +1 up or -1 down, by the step parameters), `APPLY_PRESET` (`0x09`), `SET_MODE` (0 manual, 1 maintain), `LOCK`, `UNLOCK`, `SET_PARAMETER` |
| Parameters | 16 installation floor, 17 installation ceiling, 18 operating floor, 19 operating ceiling (uint16, hPa). 20 step up, 21 step down (uint16, hPa). 22 tolerance (uint16, hPa). 23 step basis age (uint8, 1 s). 24 maximum change per command (uint16, hPa). 25 execution limit (uint16, 1 s; 0 = derived from the declared rate). 26 maintain band (uint16, hPa). 27 leak threshold (sint16, 0.1 hPa/min). 28 deflation speed ceiling (sint16, 0.1 hPa/s; 0 off). 29 preset pressure (list of up to 15, uint16, hPa; names on the descriptor's name subpages) |
| Events | 16 change completed (from, uint16; to, uint16, hPa). 17 leak detected (leak rate, sint16, 0.1 hPa/min; pressure, uint16). 18 puncture suspected, when an inflation ends after its leak effort (5.8 rule 6): pressure, uint16; net rate, sint16, 0.1 hPa/s, the inflation rate less the loss (negative). 19 reservoir low (level, %; cartridges left; `0xFF` x2). 20 reservoir empty (`0xFF` x4). 21 refused by limit (target, uint16; the limit it crossed, uint16). 22 installation limits changed (floor, uint16; ceiling, uint16). A valve fault and a pump stall are fault events. Events 19 and 20 are defined, but the reference has no trigger for them yet |
| Tire Data (`0x0150`) | Flags (uint16); page 1 bytes 1 bits 4-7, 2-6; page 2 bytes 1 bits 4-7, 2-7; page 3 bytes 2-7. Bit 0: reservoir (page 4 bytes 2-7). Bit 1: thermal and rates (page 5 bytes 2-7). Bit 2: measurement records. Bits 3-15 reserved |
| Page map | [device-profiles.md](device-profiles.md) section 3.26 |
| Vectors | `tests/vectors/ecomp/tire.json` |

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
| 4 | Continuously positioned aero panel | Measured position, asymmetric motion times, a maker's automatic mode with input records: its own sensors, and one bike speed sensor it is bound to and hears directly (section 2.13) |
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
- the lock across a power cycle;
- forward compatibility: a BLE Data notification with a flag bit and field
  the receiver does not know (section 2.1, rule 8), and a page 70 request
  for one lost entry of a multi-entry declaration (section 2.12);
- a tire `STEP` after the pressure drifted from a finished target, and
  `CANCEL` in Maintain mode (section 5.6);
- a brake whose engagement sensor fails while the lever is held (section
  3.3), with its page 53 record appearing and going;
- a notice that leaves the fault bit clear, and a second, more severe fault
  that takes the first place in the list (section 2.14);
- a relayed measurement whose source goes quiet (section 2.5);
- a pump that pauses to cool during a change (section 2.7);
- a group with one configured member switched off (section 2.11).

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

**Folded in (Phase 1a, 2026-12-18).** Every item below is now normative in
[radiant-actuator.md](radiant-actuator.md); each item names its section there, and that
document's section 27 maps them all.

1. **The component kind** field in Feature and page 48 (section 1.1). *Folded in: actuator section 12.1, 18.1.*
2. **Kind-specific feature bits 16-31** (section 1.3). This changes no bit
   of the dropper or suspension. *Folded in: actuator section 12.1, 18.3.*
3. **Requirement levels M, C, O, X** for every item (section 1.4). *Folded in: actuator section 12.2.*
4. **Retire-and-replace** as the way out of a wrong early design, with the
   version kept at 1 (section 2.1). *Folded in: actuator section 12.2.*
5. **Decisions outside RadiANT**: the profile standardises data, commands,
   reporting and guards, not algorithms. A head unit or watch decides and
   commands, and no command carries sensor data to a component (section
   2.2). *Folded in: actuator section 12.3.*
6. **Encoding rules**: wrapping counters without sentinels, saturation below
   the sentinels, manufacturer enumerations at `0xF0`-`0xFC`, absent kept
   apart from unknown (section 2.3). *Folded in: actuator section 12.4.*
7. **Page categories and the snapshot sequence** (section 2.4). *Folded in: actuator section 12.5.*
8. **Measurement records** with a per-input source, age, validity and
   calibration, and a shared quantity dictionary (section 2.5). *Folded in: actuator section 12.6.*
9. **Command reasons** from controllers, recorded with the procedure
   (section 2.6). *Folded in: actuator section 12.7.*
10. **The one-byte last procedure and the page 33 layout** (section 2.7). *Folded in: actuator section 12.8, 14.3.*
11. **The completion basis** on *Completed* (section 2.8). *Folded in: actuator section 12.8.*
12. **An activity state** with *unknown* counted as active, and a
    confirmation of *stationary* at the component apart from pairing
    (section 2.9). Bicycle kinds call it the riding state, strength the load
    state. This replaces the 60 s motion rule of actuator section 8 for
    every kind. *Folded in: actuator section 12.9.*
13. **Group outcomes per member** (section 2.11). *Folded in: actuator section 12.10.*
14. **A report direction with no command behind it**, best effort, with a
    declared refresh interval and a change age (section 3.7), and a **kind
    with no Motion class** (the brake). *Folded in: actuator section 12.11.*
15. **An inhibit (lock) independent of the mode**, persisting across power
    loss and beating the commanded fallback (section 4.5). *Folded in: actuator section 12.12.*
16. **Mechanical power-loss behaviour declared apart from the commanded
    fallback** (section 4.3). *Folded in: actuator section 12.13.*
17. **Direction as a capability** and the reason *direction not supported*
    (section 5.6). A passive dropper post, which only releases, is the same
    idea in another kind. *Folded in: actuator section 12.14.*
18. **Validity and execution limits kept apart**, and *pending* on a
    physical precondition rather than *failed* (section 5.6). *Folded in: actuator section 12.15.*
19. **A consumable** besides the battery, and *reservoir empty* (section
    5.10). *Folded in: actuator section 12.13.*
20. **Limits refused, never clamped**, for every absolute command, and
    **limits layered** (hardware, installation, operating, effective) where
    a kind has them (section 5.4). *Folded in: actuator section 12.14.*
21. **Declaration records** on page 57, and the page ranges a kind may use:
    state pages 1-15 and kind declarations 57-59 (sections 2.4 and 2.12). *Folded in: actuator section 12.1, 12.16, 21.*
22. **A position declaration** with a scheme: the SIG TPMS position values
    for a wheel or axle, and body, frame and station schemes, in place of
    "front, rear, other" (section 2.12). *Folded in: actuator section 12.16, 21.*
23. **Direct listening**: a component bound to another sensor reports what
    it hears as measurement records. The binding stays a manufacturer
    matter in v1 (section 2.13). *Folded in: actuator section 12.3.*
24. **The service name**: *Equipment Component Service*, so the model is
    not tied to bicycles (owner ruling 2026-12-14). *Folded in: actuator section 12.1, 23.1.*
25. **Domain-neutral terms** in the shared rules: *operator* and *activity
    state* (section 2; owner ruling 2026-12-17). *Folded in: actuator section 12.19.*
26. **Kind, position and pairing window in BLE service data**, mandatory
    for the service (section 1.2). The guideline's conventions table keeps
    the connectionless data broadcast optional. *Folded in: actuator section 12.18, 23.8.*
27. **Feature bits for structure only**, bit 31 reserved, no extension flag
    (section 1.3); and **BLE Data grows only at its end**, a receiver
    stopping at the first unknown flag (section 2.1, rule 8). *Folded in: actuator section 12.1, 12.2.*
28. **Byte 7 of every page 1 free** for the `X_AUTH` tag (section 2.4), and
    page 33 carrying the current SEQ. *Folded in: actuator section 12.5, 14.3.*
29. **Measured quantities as a common declaration** (id 3), and **page 70
    naming an entry** of a multi-entry declaration (section 2.12). *Folded in: actuator section 21, 22.*
30. **A standard fault record** on page 53: severity, part, failure type and
    a maker's code, mandatory for every kind that can set its fault bit,
    dropper, suspension, strength and shifting included (section 2.14). The
    failed-tag counts of actuator section 10.1 become a second record type
    on that page. *Folded in: actuator section 12.17, 20.2.*
31. **Age from the original measurement**, across every hop (section 2.5). *Folded in: actuator section 12.6.*
32. **The reason *too hot***, common to every kind (section 2.7). *Folded in: actuator section 12.8, 15.5.*
33. **Two clarifications**: declarations may be cached while the
    configuration revision is unchanged (section 2.12), and a group's
    members are the configured ones (section 2.11). *Folded in: actuator section 12.10, 12.16.*

## 8. Owner rulings this draft relies on

All of 2026-12-14 unless dated.

- **Decisions outside RadiANT** (section 2.2). The usual decision maker is
  the rider's head unit or watch. Direct listening, bound by a maker's app,
  is the secondary path.
- **Version 1 through the beta** (ruling of 2026-11-08, confirmed): section
  2.1.
- **Open pairing is the manufacturer's choice on every kind** (section
  2.10).
- **Brake data and brake lights are informational and best effort**
  (sections 3.7 and 3.8).
- **Verifying sensor data is optional** (section 2.10). Commands stay
  authenticated.
- **Equipment Component Service** is the service's name.
- **Domain-neutral shared terms and position schemes** (2026-12-17;
  sections 2, 2.9 and 2.12).
- **Kind in BLE advertising, mandatory** (2026-12-17; section 1.2).
- **Byte 7 free on every page 1** (2026-12-17; section 2.4).
- **Tire `CANCEL` is `HOLD` in every mode** (2026-12-17; section 5.6).
- **The fault record is mandatory, lists present faults only, and a notice
  does not set the fault bit** (2026-12-17; section 2.14).
- **The fan joins as a component kind, replacing the `0x62` smart fan
  profile, which may be deleted** because nothing uses it and it is in beta
  (2026-12-18; section 12).

No departure from an earlier ruling remains in this draft.

## 9. The draft's questions, as the owner ruled (2026-12-14 and 2026-12-17)

| # | Question | Ruling | External review |
|---|---|---|---|
| 1 | Device types | One per kind: `0x63`, `0x64`, `0x65`, claimed as provisional at Phase 1 | Agreed |
| 2 | Brake scope | Report only. Advisory inputs deferred, with no opcode allocated | Agreed |
| 3 | Brake light | The coordinator relays the application signal as Bike Lights page 34, by the four rules of section 3.8. Best effort, and unverified | Asked for freshness and authentication. Freshness is kept; authentication is optional |
| 4 | Brake report latency | No target and no test gate. Informational and best effort; measured once and recorded | Proposed 50 ms P95 end to end. Not adopted: the Bike Lights channel alone exceeds it |
| 5 | Race lock | An inhibit independent of the mode, persistent, beating the fallback. Never presented as legality. A signed state is deferred | Agreed |
| 6 | Aero fallback position | Declared per element, with no default | Agreed |
| 7 | Tire pressure sensing | Mandatory | Agreed |
| 8 | Tire puncture policy | Stop inflating when the loss outruns it. Alternatives deferred until tested | Agreed |
| 9 | Stock TPMS beside the actuator | Allowed as an optional parallel profile, once the TPMS plan has pinned it | Agreed |
| 10 | Automation from terrain or route | Not in the component. A head unit or watch does it through commands with a command reason | Agreed |
| 11 | Open pairing for these kinds | The manufacturer's choice, as for `0x73`/`0x74` (fourth-round ruling 8, kept) | Asked to tighten. Not adopted |
| 12 | Beta versioning | Version 1, with retire-and-replace | Asked to allow a major version. Not adopted |
| 13 | Service name | *Equipment Component Service* | New, from the owner |
| 14 | Tire pressure format | uint16 hPa, gauge, on both radios, not the SIG TPMS format (section 5.10) | New, from the 2026-12-14 research |
| 15 | Inputs from other sensors | No command carries sensor data. A head unit decides and commands, or a component listens directly (sections 2.2 and 2.13) | New, from the review of this draft |
| 16 | Scope of the shared layer (2026-12-17) | Domain-neutral terms (*operator*, *activity state*) and position schemes. Kinds stay concrete; the quantity dictionary is not regrouped | Second review: proposed |
| 17 | BLE advertising (2026-12-17) | Service data with kind, flags and position, mandatory (section 1.2) | Second review: proposed |
| 18 | `X_AUTH` on page 1 (2026-12-17) | Byte 7 free on every kind's page 1: aero keeps the last procedure state in spare bits, tire moves its measurement age to page 2 | Second review: proposed |
| 19 | Tire `CANCEL` in Maintain (2026-12-17) | The same as `HOLD`: the pressure reached becomes the setpoint | Second review: asked to state it |
| 20 | Fault record (2026-12-17) | Mandatory for a component that can set its fault bit; present faults only, with past ones in the event history; a notice does not set the bit (section 2.14) | Third review: proposed a record with active, latched and historical states |

## 10. External reviews and how they were handled

### 10.1 First review (2026-12-14)

| Review point | Handling |
|---|---|
| Pages larger than 7 bytes | **Adopted.** Every page re-laid to fit: the brake summary is three pages, the aero inputs are records, and the tire thermal group gave ambient pressure to a record |
| Four page categories, shared snapshot id | **Adopted** (section 2.4), as a 4-bit SEQ |
| Sentinel collisions | **Adopted** (section 2.3) |
| Mandatory, conditional, optional, experimental | **Adopted** (section 1.4), with a first-version table per kind |
| Incompatible major version during beta | **Not adopted** (owner ruling, question 12): retire-and-replace instead |
| Brake: demand, engagement, effort apart | **Adopted** (section 3.3); deceleration excluded as a per-brake source |
| Brake: timestamps, session, ABS episodes and cycles, validity, raw values, work | **Adopted** (pages 2-6); the session through the common session id; the work layout fixed, the value optional |
| Brake-light consumer rules, end-to-end latency | **Adopted in part** (sections 3.7, 3.8). The owner ruled brake data and brake lights informational and best effort, so the relay keeps four simple rules and there is no latency target |
| Defer ABS advisory commands | **Adopted** (section 3.1) |
| Aero: geometry apart from effect; multiple effects; feedback; asymmetric times; power-loss apart from fallback | **Adopted** (section 4.3) |
| Aero: requested, estimated, measured, unknown; *Completed* for open loop | **Adopted** (sections 4.4, 2.8) |
| Aero: lock as an independent inhibit with states; lock against fallback; not legality | **Adopted** (sections 4.2, 4.5) |
| Aero: per-input source, age, validity; standardise reporting, not algorithms | **Adopted** (sections 2.2, 2.5, 4.6), in line with the owner's ruling that decisions stay outside RadiANT |
| Tire: measurement quality in the core | **Adopted** (section 5.3) |
| Tire: every target case; validity apart from execution | **Adopted** (section 5.6) |
| Tire: remove the universal hookless 5 bar; four limits | **Adopted** (section 5.4); the research confirmed the width table |
| Tire: per-member group outcomes; time remaining; capacity | **Adopted** (sections 2.11, 2.7, 5.10) |
| Security: stronger defaults per operation | **Adopted** for a component with windowed pairing (section 2.10). The open-pairing narrowing was **not adopted** (owner ruling, question 11) |
| A riding state with unknown | **Adopted** (section 2.9) |
| A small first release per kind | **Adopted** (sections 3.5, 4.7, 5.9) |
| Answers to the ten questions | Recorded beside each ruling (section 9) |
| Conformance simulator, identical outcomes on both radios | **Adopted** (section 6), with a seventh device (deflate-only) |

### 10.2 Second review (2026-12-17)

| Review point | Handling |
|---|---|
| A1. Feature bits spent on display hints; add a bit-31 escape hatch | **Adopted as a rule** (section 1.3): bits for structure only, aero's automatic triggers moved to declaration 20, bit 31 reserved. The escape-hatch flag is **not adopted**, as for strength (its review point C1): declarations already grow without limit |
| A2. Brake's 48-bit quantity mask, not shared, blind to manufacturer ids | **Adopted** as common declaration 3, a list of ids in records of four (section 2.12) |
| A3. BLE packed flags cannot skip an unknown field | **Adopted** (section 2.1, rule 8): append only, stop at the first unknown set bit, lists carry a count. The "extended flags" bit is **not adopted**, for the reason in A1 |
| B4. Kind in BLE advertising service data | **Adopted, mandatory** (owner ruling; section 1.2) |
| B5. Byte 7 free on aero and tire page 1 | **Adopted** (owner ruling; section 2.4). Aero keeps the last procedure's state in byte 5's spare bits; the tire's measurement age moves to page 2 |
| B6. Page 70 cannot ask for one entry of a list; Feature size | **Adopted** (section 2.12): descriptor byte 2 names the entry; Feature is read with Read Long |
| B7. SEQ on a repeated page 33 | **Adopted** (section 2.4): page 33 carries the current SEQ |
| C8. Tire `STEP` from a stale target | **Adopted** (section 5.6), without a time window: in Manual mode the target is the base only while a change is executing or pending |
| C9. Leak rate too coarse | **Adopted**: 0.1 hPa/min (section 5.10) |
| C10. Tire `CANCEL` in Maintain mode | **Stated** (owner ruling): the same as `HOLD` in every mode (section 5.6) |
| C11. Ambiguous aero semantic ids | **Adopted** (section 4.3): ids other than Custom at most once per list |
| C12. Brake start-time wrap; failover to demand; ABS mode category | **Adopted** (sections 3.3, 3.6). The start is a wrapping counter; the application signal falls back to demand; page 2 byte 1 carries a 4-bit mode category |
| C13. Confirming *stationary* opens the pairing window | **Adopted** (section 2.9): a separate confirmation action, declared in common declaration 2 |
| Part 2. Scope: personal mobility and sports equipment, not general IoT; FTMS not stretched | **Agreed**, as the service name already implies (section 1.1). Shared terms and position schemes adopted (owner ruling). Grouping the quantity dictionary by physical domain is **not adopted** (section 2.5). Kinds stay concrete |

### 10.3 Third review: lessons from the CAN bus (2026-12-17)

The aim was not to copy CAN, only to take what is clearly worth having.

| Review point | Handling |
|---|---|
| 1. Structured faults (as J1939) | **Adopted, trimmed** (section 2.14): severity, part, failure type and a maker's code. **Not adopted**: a *latched* state (a fault is present until cleared), past faults on the page (the event history has them), a subject that is either a part or a quantity id (one byte with two meanings), and an occurrence count |
| 2. Gateways: age across hops, no repeating of old values | **Adopted** for every component (section 2.5), without a gateway concept |
| 2. Gateways: a multi-component advertising bit | **Not adopted.** A controller finds every service instance when it connects. To be looked at again with a real product |
| 3. A configuration revision counter | **Already in the mandatory core** (actuator section 3). What a controller may cache is now stated (section 2.12) |
| 4. Cooling down and derating | The reason *too hot* is **adopted** (section 2.7). A *derated* state is **not adopted**: severity *degraded* with *too hot* says it |
| 5. A *fault reaction active* state | **Not adopted.** Fault and moving are separate bits already, and aero also has *at fallback by rule* |
| 6. Expected group members | **Already covered** by the outcome per member and *member missing*. Now stated (section 2.11) |
| Leave out: dynamic page mapping, real-time control, raw diagnostic sessions | **Agreed.** None is in the draft |

## 11. Research basis (Sonnet web research, 2026-12-14)

**Fact** means the research found a source; **inference** means the
research or this document concluded it. "Search result" marks a fact seen
only in a search summary, not in a loaded page. A second pass on 2026-12-14
loaded the UCI regulations, the World Triathlon and IHPVA rules, the UCI's
2022 press release, the SIG TPMS Service and the ANT+ Bike Lights profile,
and corrected the entries below. Still not read: the Bosch help pages, the
ANT+ LEV profile, CiA 454, the ISO and ETRTO standards (members-only or
paywalled) and IRONMAN's own rulebook. Claims that rest on those are marked.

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
  NHTSA's interpretation letters say FMVSS 108 has no time threshold either,
  and one treats a 50 ms difference between two lamps as not discernible
  (<https://www.nhtsa.gov/interpretations/14714ztv>, search result).
  Fast-rising lamps (LED, neon) shortened following drivers' reactions by
  about 130-170 ms against slow incandescent ones (Sivak, UMTRI-93-37):
  <https://swov.nl/en/publicatie/reaction-times-neon-led-and-fast-incandescent-brake-lamps>
  (search result). No brake-to-lamp delay limit was found in any regulation.
- Fact: wireless brake lights with a sensor at the lever exist (Overade
  OxiBrake, ABUS HYP-E), on unnamed 2.4 GHz links, and none publishes a
  latency. <https://newatlas.com/bicycles/overade-oxilum-oxibrake-bicycle-helmet-brake-light>
  (search result). Reviewers describe accelerometer brake lights as visibly
  late, and no maker publishes a detection time.
- Fact: the ANT+ Bike Lights profile (D00001621 Rev 2.0, members-only; this
  project's reading of it is [device-profiles.md](device-profiles.md)
  section 3.21) makes the light the channel master at 4084 counts, 8.02 Hz,
  or 124.6 ms a message. A controller is a slave and sends page 34 in the
  light's slot. Page 34 byte 5 bits 2-3 are the Brake Override: 1 force, 2
  cancel. The profile gives a forced brake no duration, and it names "a
  brake lever" as an example of a controller. The 5 s cap is RadiANT's own.
- Inference: a command to a light waits up to one message, so that hop has a
  mean of about 62 ms and a P95 of about 118 ms before any retry, and a
  secondary light behind a main light adds about one more period.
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
  and target pressure. The maker went bankrupt in January 2026. The UCI told
  teams on 25 March 2026 that it no longer authorised the system for the
  2026 season, because "it was impossible to obtain this equipment
  commercially" (by inference article 1.3.006; no report names the article).
  <https://www.bikeradar.com/news/uci-explains-visma-lease-a-bike-gravaa-ban>.
  Its sensor accuracy is not published.
  <https://www.bikeradar.com/news/gravaa-kaps-gravel-inflator>,
  <https://velo.outsideonline.com/gravel/gravel-gear/gravaa-wheels-tire-pressure-adjustment-gimik-great/>,
  <https://road.cc/news/just-in-time-for-paris-roubaix-uci-bans-gravaa-on-the-fly-tyre-pressure-adjustment-system-three-months-after-company-declared-bankrupt>
- Fact: Scope Atmoz holds a hand-filled air reservoir in the hub, with a
  mechanical valve and two wireless buttons, at about 0.5 bar/s, over ANT+
  and BLE, tubeless only, with a custom minimum and maximum.
  <https://www.scopecycling.com/product/atmoz/>,
  <https://www.bikeradar.com/news/2023-paris-roubaix-scope-atmoz/>
- Fact: the UCI's press release authorised "built-in management systems for
  tyre pressure" in professional road cycling from 1 April 2022, under
  articles 1.3.004 and 1.3.006. It names no product. It describes one
  system, which "does not contain any moving parts or compressors". That
  sentence describes the system and is not stated as a rule.
  <https://www.uci.org/pressrelease/uci-authorises-built-in-management-systems-for-tyre-pressure/6snRuAREqGyGeJ4dFZZcRb>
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
  reconstruction gives, on page 1, a role in byte 1 (1 front, 2 rear) and
  the pressure in bytes 6-7 as uint16 hPa, and alarm thresholds on a
  configuration page. It does not say gauge or absolute.
  <https://github.com/bitmeal/sks_airspy_ant_community_fw/blob/master/doc/ANT_TPMS_profile.md>
- Fact: the SIG TPMS Service 1.0 (`0x1860`, adopted 2026-08-10) carries Tire
  Pressure as **absolute** pressure in 1/16 kPa in the low 15 bits of a
  uint16 (to 2047.875 kPa; bit 15 "may be inaccurate"; `0xFFFF` could not
  measure), with an accuracy in 0.5 kPa, and Tire Temperature as a uint8 in
  1 °C with an offset of 60. Its Sensor Position is one octet: 0 not set, 1
  centre front, 2 centre rear, 3-6 spares, 7-30 by axle and side. Its text
  says only "vehicular applications" and shows a car and a truck.
  <https://www.bluetooth.com/specifications/specs/tire-pressure-monitoring-system-service-2/>.
  The SIG lists no service, adopted or draft, for shifting, suspension,
  seatposts, e-bikes or bike lights.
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
- Fact: UCI article **1.3.024** prohibits "any device, added or blended into
  the structure, that is destined to decrease, or which has the effect of
  decreasing, resistance to air penetration or artificially to accelerate
  propulsion, such as a protective screen, fuselage form fairing or the
  like". Article 1.3.004: "Except in mountain bike racing, no technical
  innovation ... may be used until approved by the UCI." Article 1.3.005: a
  rider with equipment not yet accepted is refused the start. (UCI
  Regulations Part 1, version of 19.10.2026, loaded:
  <https://assets.ctfassets.net/761l7gh5x5an/MiBPXV3F9Y4jGKqffTUNr/5d3842a851946a9d416273b67bd50ae5/1-GEN-20261019-E.pdf>.)
  The first draft of this document cited "1.2.034", a wrong number taken
  from a news article
  (<https://www.cyclingnews.com/news/bianchi-oltre-rcs-air-deflectors-are-illegal-uci-confirms>);
  1.2.034 is about an organiser's insurance.
- Fact: World Triathlon's competition rules prohibit fairings in 5.2 c) (i),
  with the UCI's wording, and in 5.2 l): "any devices or materials ...
  added, attached, or blended into the structure of the bicycle which have
  the effect of reducing the resistance to air penetration" (rules of
  2026-04-29, loaded). IRONMAN's rules are reported to prohibit fairings
  and "additional equipment that has the effect of reducing wind
  resistance" (secondary sources only, and they disagree on the rule
  number: <https://www.slowtwitch.com/triathlon/make-the-fairing-rules-make-sense-again>).
- Fact: the IHPVA rules (revision of August 2018, loaded:
  <https://www.ihpva.org/rules.htm>) allow fairings. 3.1.1: "Control
  devices, cooling fans, powered aerodynamic devices, etc., may not be
  powered from non-human sources." 3.1.6: "The vehicle geometry may not be
  alterable during use except for steering purposes".
- Not found: any race body that explicitly permits actively moving
  aerodynamic parts, or any precedent for an official checking a locked
  electronic state.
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

Pairing and security:

- Fact: every shipping wireless bicycle actuator looked at needs a physical
  action on the component to pair a controller: SRAM AXS, Reverb AXS and
  RockShox Flight Attendant (hold the AXS button on each component;
  <https://www.sram.com/en/learn/mountain/how-to-guides/axs-pairing-guide>,
  search result), Shimano Di2 12-speed (a QR code on the shifter, or a
  button within a window), Fox Transfer Neo and Live Valve Neo (a button on
  each side, then a press to accept:
  <https://tech.ridefox.com/bike/owners-manuals/3029/2025-transfer-neo-seatpost-owner's-guide>),
  TRP and Classified. No shipped product was found that accepts commands
  from an unpaired controller. Scope Atmoz and Gravaa KAPS publish nothing
  on pairing.
- Fact: the one published attack (MakeShift, USENIX WOOT 2024, on Shimano
  Di2) was a record-and-replay from 10 m. The link was encrypted; what it
  lacked was replay protection. Shimano fixed it in firmware.
  <https://www.usenix.org/conference/woot24/presentation/motallebighomi>.
  The session id and counter of actuator section 6 are this profile's
  answer to it.
- Fact: the EU Cyber Resilience Act (Regulation 2024/2847, Annex I) asks
  that a product "be delivered with a secure by default configuration" and
  "ensure protection from unauthorised access by appropriate control
  mechanisms". Its main obligations apply from 11 December 2027. Whether a
  given bicycle component is in its scope was not established.
  <https://www.european-cyber-resilience-act.com/Cyber_Resilience_Act_Annex_1.html>
- Fact: the closest SIG precedent for commanding a physical, safety-relevant
  action, the Insulin Delivery Service, asks for an authenticated bond
  (security mode 1 level 3) and offers an **optional** end-to-end counter
  and CRC on control point writes. That matches this profile's choice to
  reserve end-to-end signed BLE commands and not require them.
- Fact: pre-release items are handled elsewhere by provisional identifiers
  that are withdrawn and replaced, not by version bumps: Matter's
  provisional features cannot be certified and may be removed, and the
  IETF's provisional registrations may be "changed, reassigned ... or
  removed entirely" (<https://www.rfc-editor.org/rfc/rfc8126.html>).
- Inference: a default of windowed pairing is what every comparable product
  ships. Open pairing stays a maker's declared choice (owner ruling).

---

## 12. Fan (kind 8)

**Added 2026-12-18; the owner accepted all four recommendations of section
12.13 the same day, and Phase 1a froze its v1 bytes (section 12.15).** The fan comes after the research section because it was added
to this document after the first three kinds. Its numbers keep the other
sections where they were.

### 12.1 Scope, and the profile it replaces

A **fan** moves air at a person using equipment: a fan in front of an
indoor trainer, treadmill or rower, or a pedestal or desk fan beside the
operator. One fan head that is controlled on its own is one component. A
unit with two heads controlled separately exposes two service instances,
as a box that drives fork and shock does (actuator section 5). A fan may
be mains-powered or battery-powered.

A fan is not a bicycle part. It is in this document, and not in a document
of its own as strength and shifting are, because it is small and reuses the
shared rules of section 2 as they stand.

**This kind replaces the smart fan profile, device type `0x62`** (formerly
device-profiles.md section 5.2, withdrawn on 2026-12-18). That profile was
drafted on 2026-08-11, before the Equipment Component Service existed. It
puts the fan on the Generic Telemetry envelope `0x60`, with page `0x10`
commands. It has no BLE service, so it misses the rule that every
RadiANT-defined profile also has one. It only recommends authenticated
commands, and a controller shares no code with the other kinds. Nothing
implements it, and no device or receiver uses it. It is in beta, so the
owner ruled that it may be deleted (2026-12-18).

| | Profile `0x62` (2026-08-11) | Fan, kind 8 |
|---|---|---|
| Speed | Current and target, 0-100 % | The same, as *speed* and *requested speed* (section 12.3) |
| Control loop | The head unit's; the fan holds no thresholds | The same (section 12.2) |
| Fan mode | One 4-bit enumeration: off, manual, sleep, oscillate | A mode (manual, automatic, manufacturer). Oscillation is separate, and off is speed 0 (section 12.3) |
| Radios | RadiANT only, the `0x60` envelope | RadiANT pages, and the Equipment Component Service on BLE |
| Commands | Page `0x10` *set level* and *set mode*. `X_AUTH` recommended | Page 32 and the Control Point, always authenticated (actuator section 10) |
| Battery | Page 82 optional for a mains fan | Conditional on a battery (section 12.6) |
| Device type | `0x62` | `0x62`, kept (owner ruling 2026-12-18) |

Done at Phase 1a (2026-12-18): device-profiles.md section 5.2 and its
`pagemap-0x62` table gave way to a pointer and to section 3.27 there, with
the new page map; the `0x62` rows of
[profile-registry.md](profile-registry.md) are the fan kind's, status
`provisional`; and [radiant-bridge.md](radiant-bridge.md) section 8.4a now
reaches a RadiANT fan through the Control Point and page 32.

**Keeping `0x62`.** Rule 4 of section 2.1 says a withdrawn type is not
reused, so that an early device is never misread. No device has ever sent
`0x62`, so nothing can be misread. The number is also in the claim range
`0x60`-`0x6F`, next to the other component types.

### 12.2 Who decides the speed

Section 2.2 applies unchanged. The fan is an actuator from 0 to 100 % with a
mode. It does not receive heart rate, power or speed, and it holds no
thresholds. The old profile reached the same conclusion for the same
reason.

- **The usual decision maker is the head unit, watch or training app.** It
  already hears heart rate, power and speed. It sends `SET_SPEED` with the
  command reason *external automation* (section 2.6). A controller that
  follows a live signal sends a new target when the target changes, not
  with every sample.
- **Direct listening is the secondary path** (section 2.13). A fan whose
  maker's app binds it to a heart rate strap or a speed sensor runs its
  own automatic mode (common bit 1). The fan reports each input it hears
  as a measurement record and gives each automatic change a decision
  reason. The profile does not define the curve from input to speed.
- **The RadiANT bridge drives a kind-8 fan as an ordinary controller,**
  holding a slot with the head unit role. That is the "RadiANT fan" sink
  of radiant-bridge.md section 8.4a. The Matter fan of that section is a
  different fan, with no ANT radio, and nothing here changes it.

### 12.3 Speed, steps and oscillation

- **Speed is a percentage of the fan's own maximum**, uint8, 0-100 (section
  2.3, rule 5). 0 is off. There is no separate off state: the old
  profile's *off* is speed 0.
- **Requested and current speed are reported separately**, so a head unit
  can show a fan spinning up rather than report a lag as an error. A *changing* bit
  is set while the fan spins up or down.
- **The current speed has a basis**, as an aero position has (section
  4.4): *measured* (a tachometer), *estimated* (a model), *assumed* (open
  loop, for example a triac or PWM drive with no tachometer: the requested
  speed once the declared spin time has passed) or *unknown*.
- **A stepped fan rounds up.** Most mains fans have a few fixed speeds. A
  fan with *N* running speeds maps a percentage to a step as the Matter Fan
  Control cluster does: step = ceil(*N* × percent / 100). It reports a step
  back as floor(step × 100 / *N*) %. On a three-speed fan, 1-33 % is step 1
  and reads back as 33 %. Every target from 0 to 100 is valid on every fan,
  so a head unit's heart rate loop works on a fan whose steps it has never
  read. The requested speed on page 1 is the value after rounding.
- **The lowest running speed rounds up too.** A continuous fan that cannot
  turn slower than some speed declares it (declaration 16). It takes any
  target from 1 % up to that speed as that speed.
- **Why rounding is not a clamp.** Section 7, item 20, refuses an
  out-of-limit absolute target and never clamps it, so that a head unit
  never shows a value the component will not reach. Rounding keeps that
  promise, because the value the fan accepts is the one it reports. It
  rounds up so that a nonzero request never turns a fan off. The owner
  accepted this exception (2026-12-18; actuator section 12.14).
- **Oscillation (O, bit 16)** is on or off, separate from speed and mode,
  like Matter's Rock setting. Version 1 does not tell left-right from
  up-down or round rocking.
- **Not in v1:** Matter's sleep and natural wind patterns, and reverse
  airflow. A maker may offer a pattern as a manufacturer mode (mode 14,
  level **X**).

**Modes** use aero's page 1 values, so a receiver needs one table: 0
manual (the default: changes only on a command or at the fan's own
controls), 1 automatic (the maker's automation, common bit 1), 3 service, 4
degraded, 14 manufacturer, 15 unknown (the common list, actuator section
12.7). Transport (2), setup (5) and storage (6) do not apply to a fan.

**The fan's own controls rank as the rider remote.** That means its
buttons, its dial and a remote shipped with it. Under rule 1 of actuator
section 8 they override automation and a head unit, and *operator override*
is shown on page 1. While the override lasts, a head unit's `SET_SPEED` is
*blocked: overridden*. It ends as rule 2 of that section says. The
override timeout defaults there to 0 (until told otherwise), which would
leave a head unit's loop locked out for good. So **a fan sets its own
override timeout, 10 minutes by default** (common parameter 1 = 600; owner
ruling 2026-12-18).

### 12.4 Declarations

Declaration records (section 2.12), besides the common ones:

| Id | Declaration | Bytes 2-7 |
|---|---|---|
| 16 | Fan (M) | 2 bits 0-1 feedback: 0 none (open loop), 1 estimated, 2 measured; bits 2-3 reserved (the power source is common declaration 4, actuator section 21); bit 4 stepped (0 = continuous); bits 5-7 reserved. 3 running speeds (stepped: 1-100), or resolution in % (continuous). 4 lowest running speed, % (continuous; `0xFD` when stepped, where step 1 is the lowest). 5-7 reserved |
| 17 | Spin times (M) | 2-3 from stopped to 100 %, uint16, 1 ms, saturating. 4-5 from 100 % to stopped (coasting), the same. 6-7 reserved |

The common position declaration (id 1) is optional for a fan. A fan aimed at
the operator may use scheme 3, read relative to the operator's equipment.
A fan in front of a trainer is *front*, and one at its side is *centre*
along and *left* or *right* across.

Communication-loss behaviour is in the common discovery data (actuator
section 9), not in a fan declaration.

### 12.5 Commands

| Command | Class | Level | Meaning |
|---|---|---|---|
| `SET_SPEED(%)` | Motion | M | Go to the speed, rounded as section 12.3 says. 0 stops the fan. Safe to repeat |
| `STOP` | Motion | M | Speed 0. Only authentication and role are checked, so it is always obeyed |
| `CANCEL` | Motion | M | Ends the current procedure. The speed reached becomes the requested speed. A fan on its way to 0 goes on, so no `CANCEL` undoes a `STOP` |
| `STEP(up \| down)` | Motion | O, bit 18 | One step on a stepped fan, or the configured step on a continuous one (a parameter, 10 % by default). The base is the requested speed, so quick presses add up. No wrap: up from 0 goes to the lowest running speed, down from the lowest running speed stops the fan, and the ends saturate (Matter's Step command without its wrap) |
| `SET_MODE(MANUAL \| AUTO \| manufacturer n)` | Mode | O | Section 12.3 |
| `SET_OSCILLATION(on \| off)` | Mode | O, bit 16 | Section 12.3 |
| `SET_PARAMETER` | Configuration | O | Step size, override timeout, communication-loss time |
| `CLEAR_FAULT` | Service | O | |

- **Completion.** A procedure is *executing* until the speed reaches the
  requested speed, and then *completed* with its basis (section 2.8). An
  open-loop fan completes after the declared spin time, with the basis
  *assumed*.
- **Latency class**, declared for each radio, covers the start of the
  change and not the spin-up, as for the tire (section 5.11). Class D (1 s)
  is enough for a fan. A fan on a 4 Hz RadiANT channel answers within one
  period, 250 ms. Class C (150 ms) needs 8 Hz, or BLE.
- **Events**: speed change (the reason, and for an automatic change the
  input that triggered it, with its value), mode change, override start and
  end, fallback entered, fault.

### 12.6 Activity state, communication loss, power

- **A fan's activity state is always *stationary*.** Nothing a fan does is
  unsafe to configure while it runs. So no fan operation waits for a
  confirmation at the fan, and declaration 2 lists no sources. This is the
  first kind with no operation gated on activity (owner ruling
  2026-12-18).
- **Communication loss**: *Hold* is the default (actuator section 9). A fan
  may instead declare *safe position after T*, where the safe position is
  stopped. Holding keeps a rider's air through a head unit restart, but it
  also leaves a fan running after the rider has walked away. So a head
  unit or app that drives a fan sends `STOP` when its activity ends.
  Against a fan that declares *safe position after T*, a head unit that
  holds a speed with nothing to change keeps the timer alive: any of its
  commands does, a Query included (actuator section 9, owner ruling
  2026-12-19), sent when nothing else went out for T/6. When the fan's own
  automation, the rider with the fan's own controls, or a command starts it
  again after such a stop, it no longer reports *at fallback* (page 1 byte 4
  bit 5), and T does not run again until a controller whose role may command
  motion is heard (owner rulings 83 and 88, 2026-12-22). Nor does T run
  before one is heard since power-up: a fan started at its own knob with no
  controller around keeps running (owner ruling 91, 2026-12-22).
- **Battery is conditional.** A mains fan sends neither page 82 nor the
  Battery Service. It says so with the power source in common declaration
  4, so a
  head unit shows no battery instead of an unknown one. A battery fan below
  its critical threshold refuses increases (*blocked: battery*) and still
  obeys decreases and `STOP`; an increase in progress ends *failed:
  battery* when the battery becomes critical. Below the low threshold the
  battery is a warning (owner ruling 44, 2026-12-19): the rider's
  increases are taken, and only the fan's automation is refused an
  increase.
- **Faults** use page 53 (section 2.14). For example: a blocked blade is
  *not working, mechanism, jammed or stalled*. A failed tachometer is
  *degraded, sensor, disconnected*, and the basis falls to *assumed*. A
  thermal cut-out is *not working, actuator, too hot*. A motor that pauses
  to cool reports the reason *too hot* (section 2.7).

### 12.7 What a first fan must have

| | Level | Items |
|---|---|---|
| Live data | **M** | Mode, requested speed, speed and its basis, changing, fault, operator override, last procedure state (page 1) |
| | **C** | Decision reason (page 1, with automatic mode); input records on page 2 (with direct listening) |
| | **O** | Oscillation state |
| Control | **M** | `SET_SPEED`, `STOP`, `CANCEL` |
| | **O** | `STEP`, `SET_MODE`, `SET_OSCILLATION`, `SET_PARAMETER`, `CLEAR_FAULT` |
| Declarations | **M** | Fan (feedback, power source, steps or resolution, lowest running speed), spin times |
| | **O** | Position |
| Common | **M** | Fault, discovery, authenticated control |
| | **C** | Battery (battery-powered fans) |
| Later | | Reverse airflow, wind patterns, measured air speed at the operator, power drawn |

### 12.8 Pages

**Page 1, fan state (M).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ. Bits 4-7 mode (section 12.3) |
| 2 | Requested speed, % (0-100), after rounding. Meaningful only when *request present* is 1 (section 2.3, rule 4) |
| 3 | Speed, % (0-100; `0xFF` unknown) |
| 4 | Bits 0-1 basis: 0 measured, 1 estimated, 2 assumed, 3 unknown. Bit 2 changing. Bit 3 fault present. Bit 4 operator override active. Bit 5 at fallback by rule (stopped after communication loss; cleared when the fan's own automation, or the rider at the fan, or a command, starts it again, section 12.6). Bit 6 request present: a requested change is outstanding, set while the fan is on its way to byte 2's speed (owner ruling 2026-12-19). Bit 7 oscillating (0 when bit 16 is not set) |
| 5 | Bits 0-3 last procedure, the state alone (section 2.7; the slot is on page 33). Bits 4-7 reserved |
| 6 | Decision reason of the last automatic change, the common table (actuator section 12.7: 16 heart rate, 17 power, 5 speed, 10 temperature, 18 schedule, 11 operator, 12 input lost, ...), `0xF0`-`0xFC` manufacturer, `0xFF` none since boot. The draft's own values 0-7 are withdrawn |
| 7 | The `X_AUTH` tag byte when page 1 is secured (section 2.4); otherwise `0xFF` |

**Page 2, input records (C, direct listening; bit 17)**: section 2.5's
format, rotating through the inputs the fan's automation hears. The
quantity dictionary has no heart rate or power yet. Phase 1 adds them if a
first fan with direct listening needs them, and until then a maker uses
manufacturer ids.

The common pages apply as for every kind: 33 (procedure status), 48 and 49
(discovery), 53 (faults), 57 (declarations), 70 (request), 80 and 81, and
82 only on a battery fan.

**On BLE**, the *Fan Data* characteristic carries page 1. Its fields are,
in order: flags (uint16), mode, requested speed, speed, the status bits of
byte 4, and the last procedure state. Then come the fields that the flags
announce: bit 0 the decision reason, and bit 1 the input records (a count,
then the elements of section 2.5). Bits 2-15 are reserved, and the
characteristic grows only at its end (section 2.1, rule 8). A fan has no
range characteristic, because its range is always 0-100 %. The kind (8)
is in the advertising service data, as for every kind (section 1.2).

### 12.9 Feature bits

16 oscillation, 17 input records page, 18 relative steps, 19-30 reserved,
31 reserved (section 1.3). Automatic mode is common bit 1.

### 12.10 Security

Section 2.10's model, with a fan's floors:

| Operation | Minimum |
|---|---|
| Read live telemetry | Public |
| Read history and the controller table | A slot |
| Speed, stop, step, mode, oscillation | A slot whose role may send Motion and Mode (actuator section 8) |
| Parameters | A configuration app or service tool. A fan is always *stationary* (section 12.6) |

Commands are authenticated, as on every kind. Open pairing is the maker's
choice, as on every kind. On a fan it costs least: a stranger in open
pairing can change how fast a fan turns, and nothing else.

### 12.11 Changes to the common model

These are additions to section 7. None changes a byte of an existing kind.
**All three are folded in** (Phase 1a, 2026-12-18), as marked.

1. **Battery conditional on a battery.** Actuator core item 5 makes the
   battery mandatory. A mains-powered component of any kind omits page 82
   and the Battery Service, and declares that it has no battery. *Folded
   in: actuator sections 3 (item 5), 12.13 and 21 (common declaration 4).*
2. **Rounding up on a stepped or floored scale.** An absolute target on a
   kind whose range is continuous to the controller, but stepped or
   floored at the component, is rounded up and reported. This is a stated
   exception to item 20 (section 12.3). *Folded in: actuator section
   12.14.*
3. **A kind with no activity gating**: its activity state is always
   *stationary* (section 12.6). *Folded in: actuator section 12.9.*

### 12.12 Conformance

When the fan is adopted, the simulator of section 6 gains an eighth
reference device: **a three-speed mains fan, open loop**. It exercises
rounding up (a target of 10 % becomes step 1, read back as 33 %), no
battery, `STEP` at both ends, an override from the fan's own controls that
blocks a head unit until its timeout, and *stop after T* on communication
loss.

### 12.13 Questions for the owner (ruled 2026-12-18)

| # | Question | Recommendation |
|---|---|---|
| 1 | Keep device type `0x62` for the fan kind? | Yes. No device ever sent it (section 12.1). **Ruled: yes** |
| 2 | Round stepped and floored targets up, as Matter does, instead of refusing them? | Yes. A head unit's loop then works on any fan, and the value accepted is reported (section 12.3). **Ruled: yes** |
| 3 | Make a fan's activity state always *stationary*? | Yes. Nothing on a fan needs a stationary check (section 12.6). **Ruled: yes** |
| 4 | What should end an override from the fan's own controls? | A timeout set by the fan, with 10 min suggested, so a head unit's loop comes back on its own. Actuator section 8 is unchanged. **Ruled: yes, 10 min by default** |

All four were accepted by the owner on 2026-12-18.

### 12.14 Research basis (2026-12-18)

- Fact: the Matter Fan Control cluster, read in the connectedhomeip copy of
  NCS v3.4.3 (`src/app/clusters/fan-control-server/fan-control-server.cpp`
  and `src/app/zap-templates/zcl/data-model/chip/fan-control-cluster.xml`).
  Percent to speed is `ceil(SpeedMax × percent / 100)`, and speed to
  percent is `floor(speed / SpeedMax × 100)`. FanMode is Off, Low, Medium,
  High, On, Auto or Smart. The Rock bitmap has left-right, up-down and round. The Wind
  bitmap has sleep and natural wind. Airflow direction is forward or
  reverse. A Step command takes increase or decrease.
- Fact: the dongle already drives a Matter fan through On/Off and Level
  Control client bindings ([radiant-bridge.md](radiant-bridge.md) section
  8.4).
- Not researched: how today's smart trainer fans are controlled. An
  unverified recollection, not a loaded source: some, such as Wahoo's KICKR
  Headwind, follow heart rate or speed by pairing the sensor themselves.
  That is the direct listening path of section 12.2.

### 12.15 v1 freeze (Phase 1a)

The bytes above are v1. The command and number allocations against the
common model ([radiant-actuator.md](radiant-actuator.md) section 15.1):

| Item | v1 |
|---|---|
| `SET_SPEED(%)` | Common `MOVE_TO` (`0x28`) |
| `STEP(up \| down)` | Common `STEP` (`0x2A`): request sequence, then *n* (+1 up, -1 down) |
| `STOP`, `CANCEL`, `SET_MODE`, `CLEAR_FAULT`, `SET_PARAMETER` | Common (`0x05`, `0x06`, `0x07`, `0x0D`, `0x22`) |
| `SET_OSCILLATION` | Kind opcode `0x10`: 0 on (1) or off (0); 1 [reason]. Without bit 16: *Op Code Not Supported* |
| Parameters | Common 1 (override timeout, default 600 s), 2 and 3 (communication loss). Kind 16: step size of a continuous fan, uint8, %, 1-100, default 10 |
| Events | Common only: 2 automatic change (speed before and after), 5 mode, 10-13, 3 and 4 faults. No kind events in v1 |
| Declarations | 16 fan, 17 spin times; common 4 power source (M) |
| Feature bits | 16 oscillation, 17 input records page, 18 relative steps, 19-31 reserved |
| Page map | [device-profiles.md](device-profiles.md) section 3.27 |
| Fan Data (`0x0180`) | Flags (uint16); mode; requested speed; speed; page 1 byte 4; last procedure state (uint8, bits 0-3). Bit 0: decision reason (uint8). Bit 1: input records (count, then 6-byte records). Bits 2-15 reserved |
| Vectors | `tests/vectors/ecomp/fan.json` |
