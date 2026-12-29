# Strength Training (`0x66`, provisional): rep counters, velocity sensors and resistance machines

**Readiness: demo** ([what is ready, and the tested peers](status.md)).

**Status (2026-12-18): v1 bytes frozen at Phase 1 of the Equipment
Component Service plan, for the owner's desk review. The device type is a
provisional claim in the registry.** Built: the kind on both radios, with seven
simulated reference devices in `apps/equipment` (`strength_*.conf`), none of
which declares Strength Live Data. Not built: section 7. Every page,
declaration, command and BLE record has its final v1 layout in this
document (sections 4 and 6), and section 11 lists every choice the freeze
made where the draft was open. Reference vectors are in
`tests/vectors/ecomp/strength.json`. Section 7 (resistance control) stays
out of v1 (owner ruling 2026-12-18). An interoperability review
(2026-12-14) and an engineering review (2026-12-17) are folded in: section
9 says what was taken from each and what was not.

This is the rep counter that the design guideline
([radiant-dual-radio.md](radiant-dual-radio.md)) and the actuator plan list
as a later sensor-first profile. It is widened to cover what connected
strength equipment measures today: reps, velocity, range of motion, force,
power, the set, and the left and right sides. It also sketches how a
motorised resistance machine would be **controlled** (section 7). That part
is a second stage and is not in the first build.

Strength is proposed as a **component kind of the *Equipment Component
Service*** of [radiant-actuator.md](radiant-actuator.md), the service the
owner named so that the model is not tied to bicycles. It is a
report-first kind like the brake: it reports, and takes configuration
commands. A motorised machine adds motion commands (section 7). The draft
follows the guideline in full, and reuses by reference the rules of
[radiant-future-components.md](radiant-future-components.md) section 2
(requirement levels, how a profile grows, encoding rules, page categories,
SEQ, measurement records, declaration records) and the actuator model
(procedures, lifecycle, roles, controller table, security). Where this
document says nothing, those apply as they stand. Facts from the web research are listed
with sources in section 10. Everything else is design.

---

## 1. Where it fits

### 1.1 Why a new profile

| Option | Why not |
|---|---|
| Fitness Equipment (FE-C `0x11`) | No strength equipment type. Major ANT+ profiles stay strictly aligned with ANT+, and ADR 0008 rule 1 forbids modified page layouts, so strength cannot be added |
| Fitness Machine Service (FTMS) | Six machine types, none of them strength, and no field for a rep, a set or a load in kg. Only the Bluetooth SIG can add one (below) |
| A section of [radiant-future-components.md](radiant-future-components.md) | That document is about bicycle parts, and its shared rules assume a bike (riding state, race rules, a bike coordinator with Climb and Descent presets, the brake-light relay). Strength uses the same service model but needs none of those, so it has its own document. Kind 6 is noted in that document's kind table |
| Generic Telemetry (`0x60`) recipe | A recipe suits one or two fields. A rep and a set are structured records with their own lifecycle, history and a link to a set log. Also, the guideline already names the rep counter as a profile in its scope |

So this is a **RadiANT-defined dual-radio profile** with its own device type
and its own component kind. Neither radio has a strength profile today
(section 10), so there is nothing to align with byte for byte. The data
model instead follows the records that watches and apps already keep
(section 3.1).

**Why FTMS cannot be expanded to cover it.** FTMS is the right service for
the machines it defines, and the rule of the guideline
([radiant-dual-radio.md](radiant-dual-radio.md), scope) is to use it there.
Strength falls outside it (FTMS 1.0.1, section 10.5):

- **No private range.** The unassigned machine types, feature bits and
  Training Status codes are all *Reserved for Future Use*. Using them would
  break conformance, and the SIG may later give them another meaning.
- **No record per movement.** Its data is continuous machine data and
  session totals. The nearest field is the rower's stroke count, and a
  strength device that used it would appear in every app as a rower.
- **No load.** Its target resistance is a unitless level in one byte. A
  motorised machine needs a load in kg, per side, with the eccentric part
  apart (section 7.2).

What carries over is the structure: one service with a Data characteristic
per kind, a Control Point, Status notifications and supported ranges.

**The cost is adoption.** An app that speaks FTMS today gets nothing from
this profile until its maker adds support. That is a known risk of the
profile, and section 8.1 says where FTMS can still help.

**Quality goal** (owner ruling 2026-12-15): the design is to be of a quality
the Bluetooth SIG could adopt. The BLE binding is therefore written as the
SIG writes services (guideline section 3). No step of an approval process is
planned for now.

### 1.2 Device classes

| # | Device class | What it measures | Knows the load? | Examples (section 10) |
|---|---|---|---|---|
| 1 | Rep counter | Reps and sets, from motion | No | Watch-style IMU counters, weight-stack add-ons, the OpenBarbell string encoder |
| 2 | Bar or body velocity sensor (IMU) | Velocity, range of motion, phase timing | No (told by the app) | Vmaxpro/Enode, PUSH, Output Sports |
| 3 | Linear position transducer | Displacement and velocity, directly | No (told by the app) | GymAware |
| 4 | Flywheel (isoinertial) sensor | Angular velocity, power, concentric and eccentric, force, ROM | Inertia, not a mass | Exxentric kMeter on kBox/kPulley |
| 5 | Motorised resistance machine | Force and cable position per side, so everything above | Yes: it produces the load | Vitruvian, Tonal, Speediance, Beyond Power Voltra, OxeFit (with force plates), Kabata (motor-selected dumbbells) |
| 6 | Instrumented, motor-set or pneumatic gym machine | Stack or lever position, the load; on a pneumatic machine also velocity, power and force per rep | Yes, if motor-set, sensed or pneumatic | EGYM Smart Strength, Technogym Biostrength, Keiser A400 and A420 (pneumatic) |
| 7 | Isometric force gauge or dynamometer | Force over a hold: peak and mean force, hold time | No: it measures force, not a load | Tindeq Progressor (climbing), Hawkin TruStrength |

One profile serves all seven. A device announces what it measures by feature
bits (section 4.4), and a receiver reads the bits before it uses a field.

### 1.3 Device type, service and kind

- **One device type, `0x66`, provisional**, from the recommended claim
  range `0x60`-`0x6F` of [profile-registry.md](profile-registry.md). It is
  the next free type after the provisional `0x63`-`0x65` of the bicycle
  kinds. A receiver that wants strength data searches for one type, whatever
  the device class, and a motorised machine runs one channel, not two. Per
  the registry rule, it is claimed once the fields settle.
- **Component kind 6, *Strength***, the next free kind after
  the bicycle kinds 1-5. On BLE a strength device exposes one instance of
  the *Equipment Component Service*. It shares Feature, Control Point,
  Status, RACP and Event with every kind, and adds the strength Data
  characteristics (section 6). On RadiANT it uses the common component
  pages: control 32, results 33, events 34, discovery 48-49, parameters
  50-51, declarations 57.
- **Report first, like the brake.** Every strength device reports on its
  own, with no controller. The configuration commands of section 4.7 are
  each optional and announced one by one (owner ruling 2026-12-14). Only a
  motorised machine will announce the Motion class (feature bit 27, v2),
  and its commands are those of section 7.

Why a kind and not a separate *Strength Training Service* (considered, and
ruled by the owner 2026-12-14): the configuration commands need the actuator command protocol
anyway, which brings the session id, the controller table and the common
discovery page. A separate service would duplicate all of that, or would put
two discovery layouts on one channel, both wanting page 48. A kind gets it
for free, and so does the control part later. What a separate service would
buy is a phone scanning by service UUID for "a strength sensor". The kind in
the Feature characteristic and the advertised Appearance give that too, as
the actuator specification says of its own kinds (section 5).

The SIG itself adopts one service per domain, not a service shared by brakes
and cable machines. So, for the quality goal of section 1.1, nothing in the strength
pages, groups, opcodes or records may depend on a bicycle concept. Wrapping
them in a separate service would then be mechanical, if it is ever wanted.

### 1.4 Requirement levels

M, C, O and X as in future-components section 1.4. Section 5 gives the
first-version set per device class.

---

## 2. Rules taken from the common model, and what differs

Taken as they stand from [radiant-future-components.md](radiant-future-components.md):

| Rule | Section there |
|---|---|
| How the profile grows: small mandatory set, additive growth, experiments in the manufacturer range, retire-and-replace, version 1 through the beta | 2.1 |
| Encoding rules: wrapping counters with no sentinels, saturation below the sentinels, manufacturer enumerations at `0xF0`-`0xFC`, absent kept apart from unknown, percent as uint8 in 1 % steps | 2.3 |
| Page categories and the 4-bit SEQ | 2.4 |
| Measurement records and the quantity dictionary (this profile adds ids, section 4.3) | 2.5 |
| Declaration records on page 57 (this profile adds ids, section 4.5) | 2.12 |

What differs:

1. **No riding state.** It means nothing here. This kind's instance of the
   common activity state (future-components section 2.9) is the **load
   state** (section 7.3), which comes with resistance control (v2). **In
   v1 a strength device has no activity gating**, as the fan has none
   (actuator section 12.9): its activity state is always *stationary* and
   it declares no sources. A set in progress is not an activity state; the
   commands it blocks say so themselves (reason 64).
2. **Two record IDs besides SEQ.** A rep and a set are events, not samples.
   The pages of one attempt carry its **attempt ID**, and the pages of one
   set its **set ID**, as the brake's application summary pages carry the
   application number: in full on one page, the low byte on the others.
   They carry no SEQ. Unlike the brake's counter, these IDs never repeat
   within a session (section 3.5).
3. **Decisions outside RadiANT, applied to training.** Estimated 1RM,
   load-velocity profiles, readiness and strength scores, form feedback,
   programme progression and "what weight next" are the app's or the
   machine's business. The profile carries the measurements they need,
   defined precisely (section 3.2), and nothing of the algorithm. The
   **guards** a motorised machine enforces itself (spotter, the lock, the
   load limits) are standardised as declarations, parameters and reasons
   (section 7.5), as future-components section 2.2 does for the bicycle
   kinds.

---

## 3. Data model

### 3.1 What it aligns with

Watches and apps already record strength work as **sets**: an exercise, a
set index, a set type, a rep count, a weight and a duration. The FIT `set`
message (global number 225) is the form Garmin devices write. Health
Connect's `ExerciseSegment` and the set exports of apps such as Hevy and
Strava carry the same core. None of them carries velocity, power or
anything per rep (section 10).

So the profile is built in two layers:

- **The set record** carries what the FIT `set` message and a Health
  Connect `ExerciseSegment` carry. The mapping is not lossless in every
  cell: section 8.2 marks each field as exact, derived or omitted. Weight
  is in FIT's unit, 1/16 kg. Exercise identity is FIT's `exercise_category`
  and `category_subtype`.
- **The rep record** carries what the set formats lack: per-rep velocity,
  range of motion, phase timing, force and power, as defined by the
  velocity-based training literature (section 3.2).

### 3.2 Terms and metric definitions

| Term | Definition |
|---|---|
| Attempt | One movement cycle: an eccentric phase, a concentric phase, and the pauses between them, in the order the exercise uses (a squat starts eccentric, a deadlift concentric). Or one hold. Every finalized cycle or hold is an attempt, counted or not (section 3.5) |
| Hold | An isometric attempt: force against a resistance that does not move (an isometric pull, a plank, a grip or finger-board hang, a machine's isometric mode). It has no concentric phase, so no MCV. Its main measures are its time, its peak force and its mean force. Attempt flag *hold* |
| Rep | A counted attempt |
| Concentric phase | The part of a rep where the load moves against its resistance (the lift). Starts when velocity in the lifting direction crosses the device's start threshold, and ends at zero velocity |
| Eccentric phase | The part where the load moves with its resistance (the lowering) |
| Isometric time | Time at near-zero velocity inside a rep (bottom and top pauses), summed. For a hold, the hold's own duration |
| Mean force | Mean force over the concentric phase, or over the whole hold |
| Mean and peak eccentric power | Force times velocity over the eccentric phase, as magnitudes: the power the user absorbs. The defining measure of flywheel (isoinertial) training, where eccentric overload means eccentric power above concentric |
| Set | A run of attempts with no gap longer than the rest timeout (a parameter), or as started and ended by a controller or at the device. Its boundaries in time are in section 3.8 |
| Load | The external resistance: the mass on the bar, the pinned stack, or the force a motor is commanded to produce, expressed as an equivalent mass (force / 9.80665 m/s²). Always the total, with the sides explicit (section 3.7) |
| Mean concentric velocity (MCV) | Mean velocity over the whole concentric phase, in m/s. **The primary velocity metric** |
| Mean propulsive velocity (MPV) | Mean velocity over the propulsive part of the concentric phase only: the part where acceleration is greater than -9.81 m/s² (Sánchez-Medina 2010). Optional |
| Peak velocity (PV) | The highest instantaneous velocity in the concentric phase. Used for ballistic lifts |
| Range of motion (ROM) | Displacement from the start to the end of the concentric phase, in the direction of motion |
| Mean and peak concentric power | Force times velocity over the concentric phase, mean and highest instant. A device that does not measure force computes the force from the load as m (g + a) |
| Velocity loss (VL) | `(V_ref - V_last) / V_ref`, in percent, with V_ref the **fastest** rep's MCV in the set (the reference most studies use). A device may declare the first rep as its reference instead (declaration 20). Never below 0. The exact rules are in section 3.6 |
| Attempt flags | Partial (ROM below the device's threshold), assisted (the machine reduced the load during the rep), failed (the concentric phase stalled and did not finish; always also not counted), not counted (a failed attempt, or a calibration or warm-up rep the device does not count, the "pre-reps" of some machines), unilateral side (left or right), hold (an isometric attempt) |

Estimated 1RM, the minimum velocity threshold and load-velocity profiles
are **not** defined here. They are computed by apps from MCV and load
(section 2, item 3).

### 3.3 Field dictionary entries

This profile's entries in the guideline's layer-1 dictionary (v1). Sentinels as in
guideline section 2.1. Saturation as in future-components section 2.3.

| Field | Type, unit | Range | Note |
|---|---|---|---|
| Load | uint16, 1/16 kg | 0-4095.75 kg | FIT `weight` (scale 16). **Always the total** external load (section 3.7). The stored unit is always kg. The user's display unit is a declaration, not a field |
| Velocity, mean or peak | uint16, 1 mm/s | 0-65.5 m/s | Concentric magnitudes |
| Velocity, live | sint16, 1 mm/s | ±32.7 m/s | Positive in the lifting direction |
| Displacement, ROM | uint16, 1 mm | 0-65.5 m | |
| Position, live | sint16, 1 mm | ±32.7 m | From the device's zero (cable fully in, bar at the start). Signed, because a bar zeroed at the top of a squat or a jump goes below its zero |
| Force | uint16, 1 N | 0-65.5 kN | Force plates reach several kN |
| Power | uint16, 1 W | | Concentric, or eccentric (absorbed) power, both as magnitudes |
| Phase duration | uint16, 1 ms | 0-65.5 s | |
| Isometric time | uint16, 10 ms, saturating | 0-655 s | Also a hold's duration |
| Set duration | uint24, 1 ms | 0-4.6 h | FIT `duration` (scale 1000) |
| Set start age | uint24, 0.1 s, saturating | 0-19.4 days | How long ago the set started, at the moment of sending (section 3.8). Saturated means "this or more", which dates nothing |
| Rest before a set | uint16, 1 s, saturating | 0-18.2 h | Saturated means "this or more", which is no rest length (section 8.2) |
| Attempt ID, set ID | uint16 | 0-65535 | Section 3.5. Never reused within a session, so no sentinels |
| Attempts in set, reps counted | uint8 | 0-252 | Exact, never saturated: a set closes at 252 attempts (section 3.5) |
| Velocity loss | uint8, 1 % | 0-100 | Section 3.6 |
| Balance | uint8, 1 % | 0-100 | The left side's share of the mean concentric force, 50 = even |
| Exercise category, subtype | uint16 each | | FIT `exercise_category` and `<category>_exercise_name` values. FIT's own *unknown* (65534) would read as *not available* here, so it is sent as the *unknown* sentinel `0xFFFF`. With no exercise set, page 12 carries *unknown* in both (rule 4 of 2.3 is met by the feature bit and the sentinel). `0xF000`-`0xFFFC` in either field is the **manufacturer's** (rule 3 of 2.3, read for a uint16), for a movement FIT has no code for: a rehab protocol, a grip, a jump test. Its meaning is the maker's, named by page 80. A manufacturer subtype may sit under a FIT category |

### 3.4 Set flags and set end reasons

**Set flags** (bits, on page 11): bit 0 warm-up, bit 1 drop set, bit 2 to
failure, bit 3 assisted (a spotter intervened), bit 4 eccentric overload,
bit 5 the velocity-loss reference is the first rep (clear: the fastest;
section 3.6), bit 6 the load varied within the set (section 3.7), bit 7
reserved. Bits 0-4 clear means a normal working set. FIT's own `set_type`
(active or rest) is implied: every set record is *active*, and the rest
before it is a field (section 3.3).

**Set end reason** (uint8 enumeration). This is its own table, not a
reason code: the common reason codes (actuator section 15.5) never appear
in this field, and a receiver never reads it through that table.

| Value | Reason |
|---|---|
| 0 | Rest timeout: no rep for the rest timeout (automatic detection) |
| 1 | Ended by a controller |
| 2 | Target reps reached (a controller set a target) |
| 3 | Velocity-loss stop: the device's own stop rule, with its threshold a parameter |
| 4 | Failure: the last rep stalled |
| 5 | Load disengaged (a motorised machine) |
| 6 | Fault |
| 7 | Session ended or power loss |
| 8 | Attempt limit: the set reached 252 attempts. The next attempt opens a new set |
| 9 | Ended at the device (a button) |
| 10-239 | Reserved |
| `0xF0`-`0xFC` | Manufacturer |
| `0xFF` | Unknown |

### 3.5 Record identity and counting

Added after the interoperability review (section 9): the first draft joined
a rep's pages by an 8-bit counter that named no set and repeated after 256
reps.

**Attempt.** Every finalized movement cycle is an *attempt*, whether or not
it counts as a rep: failed, partial and uncounted ones included. A *rep* is
a counted attempt.

**Identity** (owner ruling 2026-12-14). A record is identified by the
component, its session id (actuator section 6: the boot session, not the
athlete's workout), and a 16-bit ID:

- A **set ID** is allocated when a set starts, and an **attempt ID** when an
  attempt is finalized. Both start at 0 in a new session and rise by one.
  Every attempt names its parent set. Every closed set gives its first
  attempt ID and its number of attempts, so the attempts of set S are
  exactly that range.
- **An ID is never reused within a session.** A component that has used
  attempt or set ID `0xFFFF` draws a new session id before it allocates
  again. It does so with no set in progress (a set in progress is closed
  first, end reason 7). This is the ordinary session change of the actuator
  model: controllers re-read and carry on.
- **None yet** is said by a bit, not a value (rule 4 of 2.3): page 1 has a
  bit for "an attempt has been finalized in this session" and one for "a
  set has been started in this session".
- **A set has at most 252 attempts.** At 252 it closes (end reason 8), so
  the two counts of a set are always exact. An **empty set** (started by a
  controller, ended with no attempt) is a valid record: 0 attempts, 0 reps,
  and a first attempt ID that is ignored.
- The same IDs are used on both radios, in stored records and in bridge
  output. A bridge that hears one component on both radios treats the two
  as one source only when it is paired to both and they show the same
  session id. It never merges two sources because the exercise, the times
  or the counters happen to match.

**Counting.** The reps of a set are exactly its attempts with the
*not counted* flag clear. *Failed* always sets *not counted*. *Partial* and
*assisted* are independent of counting and of each other: whether a partial
attempt counts is the device's policy (the partial-ROM threshold is a
parameter), and the flag says what it decided. Page 9 owns the final
counted total of a set. A receiver's own tally never overrides it.

**What a receiver does** (the same on both radios):

| Case | Rule |
|---|---|
| The same record again (same session, same ID) | It fills fields that were missing. It never adds a rep or a set |
| Two copies that disagree | The first is kept and a diagnostic is raised. The device never changes a finalized record |
| A detail page with only the low byte of an ID (section 4.2) | It belongs to the head page with that low byte received within the last 64 messages (8 s). With no such head page it is discarded. The device sends no detail page before the last copy of its head page (section 4.6), so a lost first copy never orphans a detail that the second copy could have joined, and the receiver needs no buffer |
| A gap in attempt IDs | The missing attempts are marked *missing*. They are not guessed from totals. A paired controller may ask for them (section 4.6) |
| A new session id | Every unfinished join is dropped. Records of the old session are kept under the old session id |
| Joined in the middle of a set | The set is *incomplete* until page 9 arrives, and stays marked so if earlier attempts were never received |

The device, for its part, never sends pages of two different attempts with
the same low byte within 64 messages of each other. Live reps cannot
collide (256 attempts take far longer), so the rule only ever delays a
history reply.

How the device keeps it (the same for sets and their pages 9-13): it
remembers which record each of its last 64 messages named. A history
reply's head page (page 2, or page 9) waits while a different record with
its low byte went out in the last 63 messages, or is about to go live: a
live head or detail page still queued, the set in progress, or the attempt
in progress (for 8 s after its first movement). A live page never waits.
If a live attempt nobody could foresee takes the low byte of a reply whose
head already went, the reply's remaining detail pages of that attempt are
not sent; the controller asks again. OWNER-PENDING: the 8 s foresight of
the attempt in progress is the reference model's choice; an attempt that
begins after a reply's head went and ends within 64 messages of it can
still share its low byte.

### 3.6 Velocity rules

So that two devices given the same reps report the same set:

- **Eligible** attempts are the counted attempts that have a valid MCV.
- **Fastest**: the highest MCV among them, the earliest on a tie.
- **Mean**: the arithmetic mean of their MCVs, rounded once to the nearest
  mm/s, halves up.
- **Velocity loss** `= (V_ref - V_last) / V_ref`, rounded once to the
  nearest percent, halves up, and never below 0. V_last is the last
  eligible attempt. V_ref is the fastest (the default, and the reference
  most studies use) or, if the device says so, the first eligible attempt.
  The rule in force is a bit in the set record (section 3.4) and
  declaration 20. With no eligible attempt, or V_ref of zero, velocity loss
  is *not available*.
- **A hold is never eligible.** It has no MCV, so a set of holds has no
  velocity loss and no set velocity.
- **Angular speed stays angular.** A device that cannot determine linear
  travel (a flywheel without a known spool radius) sends the linear
  velocity fields as *not supported* and reports angular velocity as a
  measurement record (id 24). It never converts with an assumed radius.

Example: counted MCVs of 500, 600 and 450 mm/s, with an uncounted 800
between them, give fastest 600, mean 517, and a loss of 25 % (reference
fastest) or 10 % (reference first).

### 3.7 Load

No convention exists for what a logged weight means: FIT and Health Connect
do not say, Garmin users enter the pair of dumbbells, most logging apps one
dumbbell, and the cable machines speak per cable or per arm (section
10.4). Two handles at 20 kg each are logged as 20 or as 40. The profile
therefore fixes one meaning (owner ruling 2026-12-14):

- **Load is always the total** external load the attempt moved: both
  handles, both dumbbells, the whole bar. For a unilateral attempt (side
  flag left or right) it is that side's load.
- **Sides are explicit.** A two-sided device (feature bit 20) also sends
  the left side's load, and the right is the total minus the left. If it
  does not know the split it sends *unknown*. Nobody infers equal sides
  from a missing value.
- **What kind of number it is** is declared (declaration 22): entered by
  the user or an app, the selected stack or plates, the equivalent mass of
  a commanded motor force, or a measured resistance; and where it is taken
  (at the implement, the stack, or the motor and cable).
- **Capable is not the same as known.** Feature bit 24 says the device
  produces, measures or can be told the load. A load it does not know right
  now is the *unknown* sentinel, never 0.
- **A set's load** is the highest total load among its counted attempts,
  and set flag bit 6 says the load varied (a drop set, a per-rep
  progression). The attempts keep their own loads.
- **Export.** A destination with one weight per set gets the set's load,
  which is the total. An exporter that writes to a per-dumbbell app may
  halve a two-sided, even load, and must say that it did.

### 3.8 Time

- **An automatic set** starts at the first movement of its first attempt
  and ends when its last attempt ends. The rest timeout only confirms that
  the set is over. The waiting belongs to the rest, not to the set.
- **A controller's Start Set** opens the set, but its recorded start is
  still the first movement, so durations compare across devices. With no
  attempt at all, start and end are the moment of the command and the
  duration is 0.
- **End Set** takes effect at once. An attempt in progress is finalized as
  partial and not counted, in the set being closed. A set started by a
  controller is still closed by the rest timeout, unless the timeout
  parameter is set to 0 (never). Start Set while a set is in progress is
  *blocked: busy*, refined to strength reason 64 *set in progress*.
- **Changes never rewrite a finalized record.** A new load, exercise or set
  type applies from a named attempt or the next set (section 4.7).
- **A set is dated by its age, not by a clock.** The set record carries how
  long ago the set started, computed at the moment of sending, as the
  common model already does for measurement ages. A receiver subtracts it
  from its own time. The error is the transport delay, at most a message
  period or two. A stored set whose age the device no longer knows (it lost
  power and has no clock) carries *unknown*, and a receiver leaves that set
  undated. A **saturated** age (19.4 days or more, encoding rule 2) is
  treated the same: it says the set is old, not when it was. **A receiver
  never dates a set by when it happened to receive it.**

---

## 4. RadiANT binding

### 4.1 Channel

Period **4096 (8 Hz)** (owner ruling 2026-12-14), frozen for v1. Block B6
of the bench sitting checks the guarantees of section 4.6 on air at 120
attempts a minute. A single period is chosen on purpose: Environment
`0x19`'s two legal periods make every receiver try both. RF channel 57 and
transmission type `0x05`, as the other RadiANT-defined types.

8 Hz does not carry every metric of every rep. The first draft sent five
rep pages twice each, ten messages, which a one-second rep does not have:

| Time per attempt | Messages at 8 Hz | Left after ten |
|---|---:|---:|
| 1 s | 8 | -2 |
| 1.5 s | 12 | 2 |
| 2 s | 16 | 6 |

So the channel guarantees the essentials and fits the rest in as it can
(section 4.6).

### 4.2 Page map

| Page | Category | Content | Level |
|---|---|---|---|
| 1 | Primary state | Phase, last attempt, current set, reps counted, live velocity loss | M |
| 2 | Attempt head | Attempt ID, set ID, flags, MCV | M |
| 3 | Attempt detail | Peak velocity, ROM, MPV | C: bit 16 or 17 |
| 4 | Attempt detail | Phase timing | C: bit 29 |
| 5 | Attempt detail | Power and force | C: bit 18 or 19 |
| 6 | Attempt detail | Load, total and left | C: bit 24 |
| 7 | Attempt detail | Balance, time to peak velocity, eccentric velocity | C: bit 20 or 21 |
| 8 | Extended state | Measurement record (live samples, flywheel quantities) | C: bit 22 or 26 |
| 9 | Set summary | Set ID, first attempt, attempts, reps, end reason | M |
| 10 | Set summary | Start age and duration | M |
| 11 | Set summary | Rest before, set flags, velocity loss, set index | M |
| 12 | Set summary | Exercise and load | C: bit 24 or 25, or told the exercise |
| 13 | Set summary | Set velocity | C: bit 16 |
| 14 | Primary state, machine | Reserved for section 7 | |
| 15 | Attempt detail | Eccentric power and mean force | C: bit 30 or 18 |
| 32, 33 | Component command, procedure status | Configuration commands (section 4.7); motion commands on a machine (section 7) | M |
| 34 | Component event | Set ended, tare done; calibration and faults as the common events; a machine's guard interventions (section 7.5) | M |
| 48, 49 | Component discovery | Common layout: kind 6, feature bits, session id, revisions, command set | M |
| 50, 51 | Parameter descriptor, value | Rest timeout, thresholds (section 4.7) | C: bit 2 |
| 52 | Sessions | As the actuator page map | M |
| 54-56 | Usage and service, coordination and presets, statistics | As the actuator page map. Coordination and presets (55) is not used | O |
| 53 | Faults | The common fault record ([radiant-future-components.md](radiant-future-components.md) section 2.14) | C: it can set the fault bit |
| 57 | Declarations | Section 4.5 | M |
| 70 | Request | Common page requests; history for a paired controller (section 4.6) | M |
| 80, 81, 82 | Common | Manufacturer, product, battery | M (82: C, battery powered) |
| `0xF0`-`0xFF` | Extensions | Manufacturer | X |

**Rules for every page of this kind.** All multi-byte fields are
little-endian. Sentinels are those of the guideline (section 2.1):
*unknown* `0xFF`/`0xFFFF`/`0xFFFFFF`, *not available* `0xFE`/`0xFFFE`/
`0xFFFFFE`, *not supported* `0xFFFD` and so on; signed fields use `0x8000`,
`0x8001`, `0x8002`. A saturating field stops at `0xFC`, `0xFFFC` or
`0xFFFFFC` (encoding rule 2). Reserved bits are sent as 0 and ignored.
Reserved bytes, and bytes a page does not use, are sent as `0xFF` and
ignored. An ID field has no sentinel: it is meaningful only where the page
says so.

**Page 1, primary state.** Byte 7 is left free so that page 1 alone can be
an `X_AUTH` secured range, as the brake does. **Page 1 has no mode field
and no last-procedure byte**, an exemption from actuator sections 12.7 and
12.8: in v1 a strength device is always *manual* and takes no `SET_MODE`,
and the last procedure is on page 33 only. Resistance control (v2) adds
both on page 14.

| Byte | Bits | Field | Unit, range | Invalid |
|---|---|---|---|---|
| 0 | | Page number | 1 | |
| 1 | 0-3 | SEQ | 0-15, wrapping | |
| 1 | 4-7 | Phase | 0 idle, 1 eccentric, 2 bottom pause, 3 concentric, 4 top pause, 5 resting between sets, 6 holding (a hold in progress), 7-13 reserved, 14 manufacturer | 15 unknown |
| 2 | | Attempt ID of the last finalized attempt, low byte | 0-255. Meaningful only with byte 5 bit 5 set; `0xFF` otherwise | |
| 3 | | Set ID of the current (or last) set, low byte | 0-255. Meaningful only with byte 5 bit 6 set; `0xFF` otherwise | |
| 4 | | Reps counted in the current (or last) set | 0-252, exact (section 3.5). 0 before the first set | |
| 5 | 0 | Set in progress | | |
| 5 | 1 | Load engaged: a motor holds the load (class 5). 0 on a device without a motor | | |
| 5 | 2 | Fault (section 2.14 of future-components; page 53 says what) | | |
| 5 | 3 | Calibrating | | |
| 5 | 4 | The last finalized attempt was not counted | | |
| 5 | 5 | An attempt has been finalized in this session | | |
| 5 | 6 | A set has been started in this session | | |
| 5 | 7 | Reserved | | |
| 6 | | Velocity loss so far in this set | uint8, 1 %, 0-100 (section 3.6) | `0xFE` no eligible attempt yet, or no set; `0xFD` without feature bit 16 |
| 7 | | `X_AUTH` tag byte, or `0xFF` | | |

Bytes 2 and 3 are meaningful only when bits 5 and 6 are set. Page 1 shows
loss: a receiver that sees the attempt byte advance by more than its head
pages account for knows which attempts it missed.

**Page 2, attempt head.** The one page that makes an attempt a record. It
carries both IDs in full, as the brake's timing page carries the full
application number. It carries no SEQ: the attempt ID joins its pages.

| Byte | Bits | Field | Unit, range | Invalid |
|---|---|---|---|---|
| 0 | | Page number | 2 | |
| 1-2 | | Attempt ID | uint16, 0-65535 (section 3.5) | |
| 3-4 | | Set ID of the attempt's set | uint16, 0-65535 | |
| 5 | 0 | Partial | | |
| 5 | 1 | Assisted | | |
| 5 | 2 | Failed (always also *not counted*) | | |
| 5 | 3 | Not counted | | |
| 5 | 4-5 | Side | 0 both, 1 left, 2 right | 3 unknown, also what a one-sided device with no notion of left and right sends |
| 5 | 6 | Stored: sent in answer to a history request, not live | | |
| 5 | 7 | Hold: an isometric attempt | | |
| 6-7 | | MCV | uint16, 1 mm/s, 0-65532, saturating | `0xFFFE` a hold, or not measured this attempt; `0xFFFD` without feature bit 16 |

**Pages 3-7 and 15, attempt detail.** Byte 0 is the page number. Byte 1
carries the low byte of the attempt ID, and the page belongs to the head
page with that low byte (section 3.5). Every value is a magnitude, uint16,
saturating at `0xFFFC`, *not available* `0xFFFE` when the device could not
measure it for this attempt, and *not supported* `0xFFFD` where the column
says so.

| Page | Bytes 2-3 | Bytes 4-5 | Bytes 6-7 | Sent with |
|---|---|---|---|---|
| 3 | Peak velocity, 1 mm/s (`0xFFFD` without bit 16) | ROM, 1 mm (`0xFFFD` without bit 17) | MPV, 1 mm/s (`0xFFFD` without bit 21) | Bit 16 or 17 |
| 4 | Concentric duration, 1 ms | Eccentric duration, 1 ms | Isometric time, 10 ms (0-655.32 s): a rep's pauses, or a hold's duration | Bit 29 |
| 5 | Mean concentric power, 1 W (`0xFFFD` without bit 19) | Peak concentric power, 1 W (`0xFFFD` without bit 19) | Peak force, 1 N (`0xFFFD` without bit 18) | Bit 18 or 19 |
| 6 | Total load, concentric, 1/16 kg (`0xFFFF` unknown) | Left side's load, 1/16 kg (`0xFFFD` on a one-sided device, `0xFFFF` if the split is not known) | Total load, eccentric, 1/16 kg (`0xFFFF` unknown; equal to the concentric load without eccentric overload) | Bit 24 |
| 7 | Time to peak velocity from the start of the concentric phase, 1 ms (`0xFFFD` without bit 21) | Mean eccentric velocity, 1 mm/s (`0xFFFD` without bit 21) | Byte 6: balance, uint8, 1 %, the left side's share, 0-100 (`0xFE` not available, `0xFD` without bit 20). Byte 7: reserved, `0xFF` | Bit 20 or 21 |
| 15 | Mean eccentric power, 1 W (`0xFFFD` without bit 30) | Peak eccentric power, 1 W (`0xFFFD` without bit 30) | Mean force, 1 N (`0xFFFD` without bit 18) | Bit 30 or 18 |

A hold sends the same pages as any other attempt, as its feature bits
decide. Its velocities and powers are *not available*, its concentric and
eccentric durations are *not available*, and its ROM is 0. Its time is the
isometric time on page 4, and its forces are on pages 5 and 15.

A device that measures ROM but not velocity (bit 17 without bit 16) sends
page 3 with the two velocities as *not supported*, and page 2 with MCV as
*not supported*.

**Page 8, measurement record**: the common format of future-components
section 2.5, unchanged (SEQ in byte 7), with the quantities of section 4.3.

**Pages 9-13, set summary.** Page 9 carries the set ID in full. Pages
10-13 carry its low byte in byte 1 and belong to the page 9 with that low
byte, by the rule of section 3.5. They carry no SEQ.

| Page | Bytes | Field | Unit, range | Invalid |
|---|---|---|---|---|
| 9 | 1-2 | Set ID | uint16 | |
| 9 | 3-4 | First attempt ID of the set | uint16. Ignored when byte 5 is 0 (an empty set) | |
| 9 | 5 | Attempts in the set | uint8, 0-252, exact | |
| 9 | 6 | Reps counted | uint8, 0-252, exact | |
| 9 | 7 | Set end reason | Section 3.4 | `0xFF` unknown |
| 10 | 1 | Set ID, low byte | | |
| 10 | 2-4 | Start age, at the moment of sending (section 3.8) | uint24, 0.1 s, saturating at `0xFFFFFC` (19.4 days or more) | `0xFFFFFF` unknown |
| 10 | 5-7 | Set duration | uint24, 1 ms, saturating at `0xFFFFFC` (4.66 h or more) | |
| 11 | 1 | Set ID, low byte | | |
| 11 | 2-3 | Rest before this set | uint16, 1 s, saturating at `0xFFFC` (18.2 h or more) | `0xFFFF` unknown: the first set of a session, or not known |
| 11 | 4 | Set flags | Section 3.4 | |
| 11 | 5 | Velocity loss at the end of the set | uint8, 1 %, 0-100 | `0xFE` no eligible attempt; `0xFD` without bit 16 |
| 11 | 6 | The set's index in the exercise, from 0 (Health Connect `setIndex`): the number of sets since the exercise last changed or the session began | uint8, saturating at `0xFC` | |
| 11 | 7 | Reserved, `0xFF` | | |
| 12 | 1 | Set ID, low byte | | |
| 12 | 2-3 | Exercise category | uint16, FIT `exercise_category`; `0xF000`-`0xFFFC` manufacturer (section 3.3) | `0xFFFF` unknown, also when no exercise is set |
| 12 | 4-5 | Exercise subtype | uint16, FIT `<category>_exercise_name`; `0xF000`-`0xFFFC` manufacturer | `0xFFFF` unknown |
| 12 | 6-7 | The set's load (section 3.7) | uint16, 1/16 kg, saturating at `0xFFFC` (4095.75 kg) | `0xFFFF` unknown; `0xFFFD` without bit 24 |
| 13 | 1 | Set ID, low byte | | |
| 13 | 2-3 | Fastest MCV in the set | uint16, 1 mm/s | `0xFFFE` no eligible attempt |
| 13 | 4-5 | Mean MCV of the eligible attempts (section 3.6) | uint16, 1 mm/s | `0xFFFE` no eligible attempt |
| 13 | 6 | The fastest attempt's ID, low byte (unique within the set) | Meaningful only when bytes 2-3 carry a value; `0xFF` otherwise | |
| 13 | 7 | Reserved, `0xFF` | | |

Page 12 is sent for every set by a device with bit 24 or 25, and by any
device that has been told the exercise (Set Exercise). Page 13 is sent with
bit 16.

**Page 14** is reserved for the Motion class of section 7 (owner ruling
2026-12-18). A v1 device never sends it, and a v1 receiver ignores it.

### 4.3 Measurement record quantities

Page 8 uses the record format of future-components section 2.5 unchanged.
These ids are this profile's entries in the shared quantity dictionary
(v1). Sentinels as the guideline; every value saturates as encoding rule 2.

| Id | Quantity | Type, unit | Range | Invalid |
|---|---|---|---|---|
| 18 | Position (bar or cable, or the left cable), from the device's zero | sint16, 1 mm | ±32.765 m | `0x8000` unknown, `0x8001` not available |
| 19 | Velocity, live, positive in the lifting direction | sint16, 1 mm/s | ±32.765 m/s | `0x8000`, `0x8001` |
| 20 | Force, left | uint16, 1 N | 0-65532 N | `0xFFFF`, `0xFFFE` |
| 21 | Force, right | uint16, 1 N | 0-65532 N | `0xFFFF`, `0xFFFE` |
| 22 | Force, total | uint16, 1 N | 0-65532 N | `0xFFFF`, `0xFFFE` |
| 23 | Flywheel moment of inertia | uint16, 0.00001 kg·m² | 0-0.65532 kg·m² | `0xFFFF`, `0xFFFE` |
| 24 | Flywheel angular velocity, a magnitude | uint16, 0.01 rad/s | 0-655.32 rad/s | `0xFFFF`, `0xFFFE` |
| 25 | Position, right side (the left uses id 18) | sint16, 1 mm | ±32.765 m | `0x8000`, `0x8001` |

Which of these a device's page 8 rotates through is common declaration 3.

The units match what a deployed machine already sends: the Vitruvian
monitor record carries each cable's position in mm, velocity in mm/s and
load in 0.01 kg (section 10.3).

**RadiANT does not carry force or position curves.** At 8 Hz a live
record arrives every few hundred milliseconds at best, which shows a cable
moving but cannot draw a rep's force curve. A curve is a BLE feature
(section 6.1, the optional Strength Live Data characteristic). It has no
RadiANT counterpart, so it is outside the parity test (section 6.3).

### 4.4 Feature bits (page 48 and the Feature characteristic)

Bits 0-15 keep their meaning from the actuator specification (section 4).
Of those, a strength device uses bit 2 (adjustable parameters) and bit 6
(event history). Bit 3 (powered movement) and bit 4 (presets) come with
resistance control in v2; a v1 device leaves them clear, so page 55 is not
used. Bits 16-31 are kind-specific (future-components section 1.3):

| Bit | Capability |
|---|---|
| 16 | Velocity (MCV on page 2, page 3, page 13) |
| 17 | Range of motion (page 3) |
| 18 | Force measured (peak force on page 5, mean force on page 15) |
| 19 | Power (measured, or computed from a known load; declaration 16 says which) |
| 20 | Two sides (left load, balance) |
| 21 | Extra velocity metrics (MPV, time to peak velocity, eccentric velocity) |
| 22 | Live samples (page 8, and the Strength Live Data characteristic) |
| 23 | Automatic set detection |
| 24 | Load capable: the device produces, measures or can be told the load (section 3.7) |
| 25 | Exercise recognition by the device itself |
| 26 | Flywheel quantities (ids 23, 24) |
| 27 | Reserved for resistance control (section 7, v2): 0 in v1 |
| 28 | Stored history for a paired controller (section 4.6) |
| 29 | Phase timing (page 4) |
| 30 | Eccentric power (page 15) |
| 31 | Reserved |

**Bits are not the way the profile grows.** Bit 31 is the last one, and it
stays reserved. Resistance control needs only bit 27: what a machine
supports under it (programmes, limits, ramp rates, guards) is in
declarations (section 7), as FTMS keeps its supported ranges apart from its
feature bits. A later strength capability is a declaration too, or a field
that is *not supported* inside a group that already has a bit.

**Unsupported, absent and lost are three different things.** A clear
feature bit means the group is never sent. With the bit set, the group
exists for **every** attempt or set, with *not available* in a field the
device could not measure that time. So a receiver that has the bit and no
page knows the page was lost or was not sent live (section 4.6), never
that the device had nothing to say.

A manufacturer capability is a manufacturer declaration (page 57,
`0xF0`-`0xFC`), not a bit.

### 4.5 Declarations (page 57)

Common ids 1-15 as in future-components section 2.12 (id 1, position, is
sent with scheme 0, unspecified, or scheme 4 by a machine that numbers its
stations or cables), and common id 4, power source (M), of actuator
section 21. This profile's own:

Every record is page 57 of future-components section 2.12: byte 0 is 57,
byte 1 the id, bytes 2-7 as below. Bytes marked reserved, and bytes a
record does not use, are `0xFF`. In every enumeration below, values not
listed are reserved, `0xF0`-`0xFC` are the manufacturer's and `0xFF` is
*unknown*. Each id has one record.

| Id | Declaration | Byte | Field |
|---|---|---|---|
| 16 | Measurement method (M) | 2 | Method: 0 other, 1 IMU on the bar or implement, 2 IMU on the body, 3 linear position transducer, 4 motor encoder, 5 flywheel encoder, 6 weight-stack sensor, 7 force plate, 8 camera, 9 load cell in line with a strap, cable or hold |
| | | 3 | Mount: 0 not set, 1 bar, 2 handle, 3 stack, 4 wrist, 5 other body, 6 anchor or strap |
| | | 4 | Movement axis: 0 not set, 1 vertical, 2 along the cable or guide, 3 magnitude in three dimensions, 4 angular |
| | | 5 | Power basis: 0 no power, 1 measured force, 2 a model from the told external load alone, m (g + a), 3 motor estimate, 4 a model from the system mass: the user's body mass plus the external load. Values 2 and 4 can differ several times over (a jump squat with a 20 kg bar and an 80 kg user: five times), so a receiver never compares them |
| | | 6-7 | Reserved |
| 17 | Velocity sampling (M for classes 2-5) | 2-3 | Sample rate, uint16, 1 Hz (`0xFFFF` unknown) |
| | | 4-5 | Stated velocity accuracy, uint16, 1 mm/s (`0xFFFF` if the maker states none) |
| | | 6-7 | Reserved |
| 18 | Limits (M for classes 5, 6) | 2-3 | The highest load the device can produce or measure, uint16, 1/16 kg (`0xFFFD` if it has no load) |
| | | 4-5 | The highest force, uint16, 1 N (`0xFFFD` if it measures no force) |
| | | 6-7 | Reserved |
| 19 | Display unit (O) | 2 | 0 other, 1 kg, 2 lb (FIT `weight_display_unit`) |
| | | 3-7 | Reserved |
| 20 | Velocity-loss reference (C: bit 16) | 2 | 0 fastest rep, 1 first rep. Set flag bit 5 of each set agrees with it |
| | | 3-7 | Reserved |
| 21 | Detection thresholds (M for classes 2-5) | 2-3 | Concentric start threshold, uint16, 1 mm/s |
| | | 4-5 | Pause criterion: the time below the threshold that ends a phase, uint16, 1 ms |
| | | 6 | Partial-ROM threshold, uint8, 1 % of the set's reference ROM, 0-100 (`0xFD` if the device never marks a partial attempt) |
| | | 7 | Reserved |
| 22 | Load basis (M) | 2 | Basis: 0 not known, 1 entered by the user or an app, 2 selected stack or plates, 3 equivalent mass of a commanded force, 4 measured resistance |
| | | 3 | Where it is taken: 0 not set, 1 at the implement, 2 at the stack, 3 at the motor or cable |
| | | 4 | Resistance source: 0 not set, 1 gravity (free weight, plates or a stack), 2 motor, 3 flywheel inertia, 4 pneumatic, 5 elastic or spring, 6 hydraulic, 7 magnetic or eddy-current brake, 8 body weight alone |
| | | 5-7 | Reserved |
| 23 | Schedule and storage (M) | 2 | The fastest attempt rate at which the guarantees of section 4.6 hold, uint8, attempts per minute, 120-252 |
| | | 3 | Reserved |
| | | 4-5 | Stored sets kept, uint16 (0 without feature bit 28) |
| | | 6-7 | Stored attempts kept, uint16 (0 without feature bit 28) |

Where a declaration 21 field is also a parameter (section 4.7), the record
shows its present value, and the configuration revision rises when it
changes.

Declarations 16 and 21 are what tells a coaching app whether two devices'
numbers are comparable. The power bit alone does not.

**Load that is not a weight.** On a pneumatic, elastic, hydraulic or
magnetic machine the load field is the equivalent mass of the force the
device states (load basis 3 or 4), and declaration 22 byte 4 says that its
source is not gravity. A receiver does not treat it as a barbell's load:
an elastic load changes with position and a hydraulic one with speed. A
machine whose resistance has no one value sends *unknown*.

### 4.6 Schedule and history

**What the channel guarantees** (owner ruling 2026-12-14), at any attempt
rate up to the declared one (declaration 23; every device supports at
least 120 per minute, an attempt every half second, the shortest rep in
the literature, section 10.4):

| Guarantee | Bound |
|---|---|
| Page 1 | Never more than two messages in a row without it. While a pairing window is open, three (owner ruling 2026-12-19): the window's page 60 goes in every even message |
| The attempt head (page 2), first copy | Within 2 messages of the attempt's end |
| The set pages 9, 10, 11, first copy | Within 16 messages of the set's close |
| Discovery (pages 48, 49, 57) | At least once per 64 messages, as the common model, up to one message late: when page 1 or a first head copy is due in the same message, discovery goes in the next |
| A command result (page 33) | Within 4 messages of the change |

Everything else uses the messages that are left, in this order: a second
copy of the head page; set pages 12 and 13 and second copies of 9-11; the
detail pages 3-7 and 15 of the newest attempt, then of the one before; live
measurement records. **No detail page goes before the last copy of its
head page**, so a receiver that hears either copy can join every detail
that follows (section 3.5).

What is dropped first, when there is no room: live records, which are
never queued; then the detail pages of any attempt once two newer attempts
have ended, or 32 messages have passed. A head page is never dropped in
favour of a detail page.

What that means in practice, with every optional metric enabled:

| Time per attempt | Messages | Page 1 | Head, two copies | Left for six detail pages |
|---|---:|---:|---:|---:|
| 0.5 s | 4 | 2 | 1 (one copy) | 1 |
| 1 s | 8 | 3 | 2 | 3 |
| 2 s | 16 | 6 | 2 | 8 |

These are counts of messages, not measurements. At one rep a second a
receiver gets every rep's identity, flags and MCV, and about three of the
six detail pages. At two seconds it gets everything. **A receiver that missed a broadcast has missed it**, as with
any ANT+ sensor: the profile does not re-broadcast on request to the
public (owner ruling 2026-12-14).

Above the declared rate the device still allocates an ID for every
attempt, so page 1 shows what was lost. It sends each head page once if it
can, the oldest first.

**History is for a paired controller** (owner ruling 2026-12-14; it
replaces the first draft's public recovery of the last two sets, which on
shared gym equipment would have given the previous user's set to whoever
came next).

- It is optional (feature bit 28). A device without it keeps nothing.
- It needs a controller slot on RadiANT and a bonded, encrypted link on
  BLE (RACP, section 6.2), as actuator history does. On RadiANT the
  request is the `Query` command carrying the page 70 record request
  (actuator decision 38), and every page of the reply is in the tagged
  form of actuator section 14.3 for that slot, so the controller knows it
  is genuine. The tag does not hide the pages: like the live attempt
  pages, they are readable on the air while they are sent. Only a paired
  controller can cause them to be sent.
- A reply re-sends the stored pages. Every head page in it has the
  *stored* bit set, carries its original IDs, and is followed by that
  attempt's detail pages. A set is re-sent as pages 9-13. The request
  names records by ID: one attempt, one set with its attempts, or
  everything from an ID onwards. Its page 70 layout is the common model's
  history request ([radiant-actuator.md](radiant-actuator.md), page 70).
  Its filter type names the record stream as RACP's does (section 6.2):
  `0x10` attempt ID, `0x11` set ID (`0x01` is the common event stream).
  The operators are RadiANT's: *all*, *greater or equal*, *first* and
  *last*, over IDs of the current session; *less or equal* and *within
  range* are BLE only. A set is answered with its attempts first.
- **RadiANT history is of the current session.** Its pages carry no session
  id, so IDs can only mean this session. Records of earlier sessions (a
  sensor that rebooted, or logged in a bag with no phone) download over BLE
  only, through RACP (section 6.2), which fits the dual-radio split: BLE
  for connections, RadiANT for data out (owner ruling 2026-12-17). A page
  naming an earlier session is additive, if a RadiANT-only logger ever
  needs it.
- **RadiANT fetches the newest few attempts; the full history is fetched
  over BLE** (owner ruling 2026-12-22). A RadiANT reply is queued whole, and
  the queue holds 32 pages: a longer reply is refused with *Procedure not
  completed* (8) and no records. An attempt takes a head page and a page for
  each detail the device has, so about six attempts of a device with four
  detail pages fit, or one short set. The very first attempt can be asked
  for with *first*, and nothing in between. RACP over BLE has no such limit
  (section 6.2). A `Query` over the BLE Control Point is bounded too, to 16
  pages: use RACP there.
- A stored record that the device has since overwritten is answered *no
  records*. It is never filled in from totals.
- The storage limit is declared in sets and in attempts (declaration 23).
  The oldest records go first, a set together with its attempts.
- A maker of equipment for shared gyms should clear the stored records
  when a new controller is paired.

### 4.7 Configuration commands

**No strength device needs a controller to do its job** (owner ruling
2026-12-14). Every device reports complete sets on its own: it detects
sets automatically (feature bit 23) or has a means at the device to start
and end one. It still carries the mandatory core of the actuator model
(session id, discovery, the controller table), as the brake does. Each
command below is **optional and announced on its own** in the command set
of the discovery data, so an app reads what a device accepts and never
assumes it.

These are **configuration** commands only. They move nothing, but they
change what the device records, so they are authenticated as for every
RadiANT-defined profile: the actuator command protocol on RadiANT (a slot
key and a tag, [radiant-actuator.md](radiant-actuator.md) section 10.1),
and a bonded, encrypted link on BLE. Open pairing is the manufacturer's
choice, as for every kind. A bar sensor will often allow it.

They travel on the shared Control Point (page 32 on RadiANT), in the
kind's own opcode range, which this kind numbers `0x10`-`0x1F`. The body
below (opcode, then parameters, little-endian) is the same on both radios:
it is what the BLE Control Point carries and what the RadiANT carriage
wraps ([radiant-actuator.md](radiant-actuator.md), page 32). The response
is the common one: `0x80`, the request opcode, a result code, then the
response parameters listed here. The maximum age, the command reason and
the procedure identity travel as the common model carries them for every
command.

| Opcode | Command | Parameters | Response parameters | Rules |
|---|---|---|---|---|
| `0x00` | Request Control | As the common model | As the common model | |
| `0x10` | Start Set | Target reps, uint8: 1-252, or 0 for no target | Set ID of the new set, uint16 | *Blocked: busy* (strength reason 64, *set in progress*) while a set is in progress. A target set to the attempt cap is allowed; above 252 is *Invalid Parameter* |
| `0x11` | End Set | None | None | With no set in progress: *Completed*, basis *already there*, so a repeat is harmless |
| `0x12` | Set Exercise | Category, uint16; subtype, uint16 (FIT values, section 3.3) | None | Applies to the current set if it has no attempt yet, otherwise from the next set. `0xFFFF` in both clears the exercise. `0xFFFD` or `0xFFFE` in either is *Invalid Parameter* |
| `0x13` | **Record External Load** | Total load, uint16, 1/16 kg (0-`0xFFFC`, or `0xFFFF` to forget the told load); the left side's load, uint16, 1/16 kg (0 up to the total, `0xFFFD` not supported, `0xFFFF` unknown); the first attempt ID it applies to, uint16 | That first attempt ID, uint16 | The attempt ID must be at least the next ID the device will allocate (an attempt in progress gets that ID when it ends). A lower one is *Invalid Parameter*. So is a left load above the total, or a left load other than `0xFFFD` on a one-sided device. One told load waits at a time: a second one replaces a waiting one |
| `0x14` | Set Set Type | Set flags, uint8: bits 0-4 of section 3.4; bits 5-7 must be 0 | None | Applies to the set in progress, or with none in progress to the next set. A set bit 5-7 is *Invalid Parameter* |
| `0x15` | Tare or Zero Position | None | None | *Blocked: busy* (strength reason 64, *set in progress*) while a set is in progress |
| `0x20` | Get Parameter Descriptor | Parameter id, uint8 | The descriptor, as the common model | Feature bit 2 |
| `0x21` | Get Parameter | Parameter id, uint8 | The value, as the parameter table below | Feature bit 2 |
| `0x22` | Set Parameter | Parameter id, uint8; the value | None | Feature bit 2. Out of the descriptor's range: *Invalid Parameter*, never clamped |
| `0x30`-`0x3F` | Reserved for resistance control (section 7) | | | *Op Code Not Supported* in v1 |
| others in `0x10`-`0x1F` | Reserved | | | *Op Code Not Supported* |

**Record External Load only tells the device a number to write down.** It
was called Set Load in the first draft, which read as a command to a
machine. It names the first attempt it applies to, and the response
returns that ID. An attempt ID that is already finalized is refused as an
invalid parameter: the device does not rewrite records, and an app
corrects its own log. A command that changes the resistance a machine
produces will have its own opcode in the reserved range, **never this
one**, so a logging app written for v1 can never change a physical load,
on this machine or a later one.

A command reason (future-components section 2.6) may be attached, so a set
ended by an app's velocity-loss rule records it.

**Parameters** (feature bit 2), in the kind's parameter ids. Each has a
descriptor on page 50 and a value on page 51, in the common formats. A
device without bit 2 still has its own values, and shows those that are
thresholds in declaration 21.

| Id | Parameter | Type, unit | Range | Default |
|---|---|---|---|---|
| 16 | Rest timeout: no attempt for this long closes the set (end reason 0) | uint16, 1 s | 0 = never, 1-3600 | The device's; 30 s recommended |
| 17 | Partial-ROM threshold | uint8, 1 % of the set's reference ROM | 0-100 | The device's |
| 18 | Velocity-loss stop threshold (end reason 3) | uint8, 1 % | 0 = off, 1-100 | 0 |
| 19 | Concentric start threshold | uint16, 1 mm/s | The device's descriptor | The device's |
| 20 | Pause criterion | uint16, 1 ms | The device's descriptor | The device's |

**Events** (page 34 and the Event characteristic), in the kind's event
codes. The common layout carries the code and its data:

| Code | Event | Data |
|---|---|---|
| 16 | Set closed | Set ID, uint16; set end reason, uint8 (section 3.4's table, not a reason code); reps counted, uint8 |
| 17 | Tare or zero done | None |

A calibration's result is the common event 9 *calibration changed* (0
done, 1 failed), and one in progress shows in the *calibrating* bit of
page 1. Faults use the common fault event.

---

## 5. Conformance: what each device class must have

One table for implementers. M, C and O as in section 1.4. Blank means not
applicable.

| Item | Rep counter (1) | Velocity sensor (2, 3) | Flywheel (4) | Machine (5) | Gym machine (6) | Force gauge (7) |
|---|---|---|---|---|---|---|
| Pages 1, 2, 9, 10, 11 | M | M | M | M | M | M |
| Sets with no controller (bit 23, or a means at the device) | M | M | M | M | M | M |
| Velocity: MCV on page 2, pages 3 and 13 (bit 16) | | M | M, if linear travel is known (section 3.6) | M | O | |
| ROM on page 3 (bit 17) | O | M | M | M | O | |
| Phase timing, page 4 (bit 29) | O | O | O | O | O | M (the hold time) |
| Power or force, page 5 (bits 18, 19) | | C: power when it knows the load | M (power) | M | O | M (force) |
| Eccentric power, page 15 (bit 30) | | O | M | O | O | |
| Holds (attempt flag bit 7) | O | O | | O | O | M |
| Load, pages 6 and 12 (bit 24) | O | C: when it accepts Record External Load | | M | M, if motor-set, sensed or pneumatic | |
| Two sides, left load and balance (bit 20) | | O | O | M, if two cables | O | |
| Measurement records, page 8 | | O | M (ids 23, 24) | O | O | O (id 22) |
| Exercise on page 12 | C: when told or recognised | C | C | C | C | C |
| Discovery 48, 49; declarations 4 (power source, common), 16, 22, 23 | M | M | M | M | M | M |
| Declaration 19 (display unit) | O | O | O | O | O | O |
| Declaration 20 (velocity-loss reference) | | O | O | O | O | |
| Declarations 17, 21 | | M | M | M | O | |
| Declaration 18 (limits) | | | | M | M | O |
| Mandatory core of the actuator model | M | M | M | M | M | M |
| Each configuration command (section 4.7) | O | O (Record External Load recommended) | O | O | O | O |
| Parameters, pages 50, 51 (bit 2) | O | O | O | O | O | O |
| Stored history (bit 28) | O | O | O | O | O | O |
| Resistance control (section 7) | | | | v2 | v2 | |

A flywheel has no load in kilograms. It leaves feature bit 24 clear and
declares its inertia as record 23.

A force gauge has no load either: what it measures is the force. Each hold
is an attempt with the *hold* flag. Its time is on page 4, its peak force
on page 5 and its mean force on page 15 (feature bit 18). A grip or a
finger-board hang that FIT has no code for is a manufacturer exercise
(section 3.3).

A velocity sensor that is told no load still reports velocity. Its power
fields are *not available* until it is told one.

---

## 6. BLE binding

### 6.1 One Equipment Component Service instance, kind 6

Shared with every kind, unchanged: Feature (kind 6, the bits of section
4.4, then the declaration records of section 4.5), Control Point (the
opcodes of section 4.7; section 7 is not in v1), Status, RACP and
Event. The kind adds:

| Characteristic | Properties | Content |
|---|---|---|
| Strength Data | Read, Notify | Page 1's fields, laid out in section 6.2. Notified on a change of phase or set state. **A client reads it once after enabling notifications**, so a phone that connects in the middle of a set has the state at once. The device may also notify once at subscription, but no client relies on that, as in the SIG's own services |
| Strength Attempt Data | Notify | One record per attempt (section 6.2) |
| Strength Set Data | Notify | One record per set (section 6.2) |
| Strength Live Data | Notify, optional: in the table exactly when the device declares feature bit 22 (owner ruling 2026-12-22; layout in section 6.2). None of the reference devices of section 1.2 does | Flags; a sample sequence number (uint16, the index of the notification's first sample, a wrapping counter as rule 1 of 2.3); the low bytes of the current set ID and of the last finalized attempt ID, as on page 1; then position, velocity and force per side, at the device's declared rate. Several samples per notification, with a sample count and interval, so a whole force curve can reach a phone (section 4.3). A device drops samples from its own queue under congestion, and the sequence number shows the gap. The samples before the attempt byte changes belong to the attempt that was then in progress |

Attribute security as the guideline's section 3: everything is readable
and notifiable without encryption except the Control Point and RACP, and
except stored records: **a record with the *stored* bit is notified only on
the connection whose RACP request asked for it, and only while that link
is bonded and encrypted.** No other subscriber of Attempt Data or Set Data
receives it (ruling 8: history is for a paired controller). Both
of those are written and **indicated**, as the guideline's Control Point and
the SIG's RACP are, never notified.

### 6.2 Record layouts

The first draft said "a flags field, then the fields". That is not enough
for two makers to agree, and a full attempt does not fit one notification
at the default ATT MTU of 23, which leaves 20 bytes of value (section
10.4). The layouts below are the v1 layouts. All fields are little-endian
and encoded as on RadiANT, with the same units, ranges and sentinels
(section 4.2). Reserved bits are sent as 0 and ignored.

**Strength Data** (read, notify), 10 bytes, never split:

| Bytes | Field |
|---|---|
| 0-1 | Flags, uint16. Bit 0 More Data, always 0 (this value is never split). Bits 1-15 reserved: bit 1 is kept for the Motion class group of section 7 |
| 2 | Bits 0-3 phase (page 1 byte 1 bits 4-7). Bits 4-7 reserved |
| 3-4 | Attempt ID of the last finalized attempt, uint16, in full. Meaningful only with byte 8 bit 5 |
| 5-6 | Set ID of the current (or last) set, uint16, in full. Meaningful only with byte 8 bit 6 |
| 7 | Reps counted in the current (or last) set (page 1 byte 4) |
| 8 | State bits (page 1 byte 5) |
| 9 | Velocity loss so far (page 1 byte 6) |

On BLE the IDs are in full, so a phone joins this value to the Attempt and
Set records without the low-byte rule. There is no SEQ: one notification
is one snapshot.

**A record is a header and whole groups.** A group is the content of one
RadiANT page, without the page number and the ID bytes. A group is never
split across notifications, and every notification repeats the header. So
each notification can be decoded on its own, and a lost one loses exactly
its groups and nothing else.

Header, 6 bytes for an attempt and 4 for a set:

| Bytes | Field |
|---|---|
| 0-1 | Flags, uint16. Bit 0 **More Data**: 1 if further notifications of this record follow, 0 on the last (the guideline's rule, section 3, as in FTMS). Bit 1 stored (sent through RACP, not live). Bits 2-5 the notification's index within the record, from 0 (up to 16 notifications). Bits 6-13 the groups present **in this notification**, in the order of the tables below. Bit 14 an extension block is present in this notification. Bit 15 reserved |
| 2-3 | Attempt ID (attempt record) or set ID (set record), uint16 |
| 4-5 | Set ID, uint16 (attempt record only) |

Groups of an attempt record, in order:

| Flag bit | Group | Bytes | Fields, in byte order | Sent with |
|---|---|---:|---|---|
| 6 | Head | 3 | Attempt flags, uint8 (page 2 byte 5); MCV, uint16 | Always, in notification 0 |
| 7 | Motion | 6 | Peak velocity; ROM; MPV (page 3 bytes 2-7) | Bit 16 or 17 |
| 8 | Timing | 6 | Concentric duration; eccentric duration; isometric time (page 4 bytes 2-7) | Bit 29 |
| 9 | Power | 6 | Mean concentric power; peak concentric power; peak force (page 5 bytes 2-7) | Bit 18 or 19 |
| 10 | Eccentric | 6 | Mean eccentric power; peak eccentric power; mean force (page 15 bytes 2-7) | Bit 30 or 18 |
| 11 | Load | 6 | Total load concentric; left load; total load eccentric (page 6 bytes 2-7) | Bit 24 |
| 12 | Extra | 5 | Time to peak velocity; mean eccentric velocity; balance (page 7 bytes 2-6) | Bit 20 or 21 |
| 13 | Session | 4 | Session id, uint32 | Only in a stored record of an earlier session, in notification 0 |

Groups of a set record, in order:

| Flag bit | Group | Bytes | Fields, in byte order | Sent with |
|---|---|---:|---|---|
| 6 | Close | 5 | First attempt ID, uint16; attempts, uint8; reps counted, uint8; end reason, uint8 (page 9 bytes 3-7) | Always, in notification 0 |
| 7 | Time | 6 | Start age, uint24; duration, uint24 (page 10 bytes 2-7) | Always |
| 8 | Result | 5 | Rest before, uint16; set flags, uint8; velocity loss, uint8; set index, uint8 (page 11 bytes 2-6) | Always |
| 9 | Exercise and load | 6 | Category, uint16; subtype, uint16; load, uint16 (page 12 bytes 2-7) | As page 12 |
| 10 | Velocity | 6 | Fastest MCV, uint16; mean MCV, uint16; the fastest attempt's ID in full, uint16 (meaningful only when the fastest MCV carries a value) | Bit 16 |
| 11, 12 | Reserved | | | |
| 13 | Session | 4 | As above | As above |

Inside a group that is sent, a field the device does not support carries
the *not supported* sentinel, as on the page.

An **extension block** follows the groups of a notification when its bit
14 is set: one length byte L (0-13), then L bytes. A decoder that does not
know it skips it by its length. It obeys the rule for groups: it is never
split, so it is **at most 14 bytes with its length**, which fits one
notification beside an attempt's header at MTU 23. It goes in the last
notification of the record. More than that is a new group, under a
reserved bit.

**Packing.** A device fills notification 0 with the Head (or Close) group
and, when present, the Session group, then adds the other groups in order,
as many whole groups as fit in ATT_MTU - 3 bytes with the header, and
starts a new notification for the next group that does not fit. Within a
notification the groups appear in flag-bit order. A full attempt is 38
bytes of groups: four notifications at MTU 23 (Head and Motion; Timing and
Power; Eccentric and Load; Extra), one at an MTU of 47 or more. A full set
is 28 bytes: two notifications at MTU 23 (Close, Time and Result; Exercise
and load, and Velocity). The 4-bit index leaves room for twelve more
notifications, so growth does not hit the header.

**Reassembly.** A record is complete when the notification with More Data
0 has arrived and no index was skipped. Groups of a skipped notification
are *missing*, exactly as a lost page is, and are never guessed. A record
whose last notification has not arrived within 2 s, or before a
notification of another record, is closed as incomplete. The link layer
already retries, so the device does not: what is lost in a disconnection
is fetched through RACP by a bonded client.

**Strength Live Data** (notify, optional, feature bit 22):

| Bytes | Field |
|---|---|
| 0 | Flags: bit 0 two sides (each sample carries the right side after the left); bit 1 position present; bit 2 velocity present; bit 3 force present; bits 4-7 reserved |
| 1-2 | Sample sequence number, uint16, wrapping (encoding rule 1): the index of this notification's first sample |
| 3 | Set ID of the current (or last) set, low byte (as page 1 byte 3) |
| 4 | Attempt ID of the last finalized attempt, low byte (as page 1 byte 2) |
| 5 | Sample count n, uint8, at least 1 |
| 6-7 | Sample interval, uint16, 0.1 ms |
| 8- | n samples. Each is position (sint16, 1 mm, as record 18), velocity (sint16, 1 mm/s, as record 19) and force (uint16, 1 N), each only if its flag is set, for the only or left side; then the same fields for the right side when bit 0 is set (position as record 25). Force is the total (record 22) on a one-sided device, and the left and right forces (records 20, 21) on a two-sided one |

A device sends as many whole samples as fit. The samples before the
attempt byte changes belong to the attempt that was then in progress.

**RACP** uses the opcodes, operators and response codes of the Bluetooth
Record Access Control Point (section 10.4). Opcodes: 1 report stored
records, 3 abort, 4 report number of stored records; the device answers
with 5 number of stored records (a uint16) and 6 response code. Delete (2)
is answered *Op Code Not Supported*. Operators: 1 all, 3 greater or equal,
4 within range, 5 first, 6 last; 2 less or equal is also accepted. The
request is the opcode, the operator, then the filter type, uint8, and for
the operators that take one an operand: one uint16 (or two for *within
range*). Filter type `0x10` is the attempt ID and `0x11` the set ID, of the
current session; `0x01` is the common event stream
([radiant-actuator.md](radiant-actuator.md) section 23.6), and any other is
*Operand Not Supported*. *All*, *first* and *last* take no operand; their
filter-type byte names the stream, and without it they mean events.

- Filter type `0x10` returns attempt records only. `0x11` returns sets,
  each after its own attempts.
- Records come oldest first, through Attempt Data and Set Data with the
  *stored* bit, on the requesting connection alone (section 6.1).
- *All* also returns records of earlier sessions, each with its Session
  group. That is BLE's alone: RadiANT history is of the current session
  (section 4.6, owner ruling 2026-12-17).
- A request for records that have been overwritten is answered *No
  records found* (6).
- **A reply can be as long as the store** (owner ruling 2026-12-22). The
  device reads the records from its store as the link takes them. It sends
  the response code after the last one: *Success* only if every selected
  record was sent.
- The request selects the records. One stored during the transfer is not
  part of it: the client had it live. One overwritten before its turn is
  left out, the others are still sent, each once, and the transfer ends
  with *Procedure not completed* (8). A set overwritten during its own
  attempts ends the same way: its attempts already sent stand, its set
  record never comes. A client that gets 8 may ask again.
- A record, once begun, is sent whole, as it was when it was begun, and
  no other record, live or stored, goes between its notifications on that
  link (*Reassembly*, above). Stored records and live values take turns:
  after a stored record goes everything live that was queued by then, then
  the next stored record. So a live value waits behind one stored record at
  most, and a stored record behind one queue of live values, however fast
  they come.
- **The connection interval.** While a transfer runs on a link slower than
  50 ms, the device asks the central for 30 to 50 ms, and for its idle
  parameters again 5 s after the response is confirmed (actuator section
  23.6). From a 1 s interval the change takes the link about 7 s. A central
  that refuses or ignores it still gets the whole reply, slowly: at 1 s and
  three values an event, with the reference queue of 32, a record of three
  notifications waits behind at most 24 live values: 9 s a record, about 10
  minutes for 64 attempts. With an attempt lifted every second it is nearer
  2.5 s a record.
- One transfer runs at a time. Another request, from any client, is
  answered with the ATT error *Procedure Already in Progress* (`0xFE`).
  *Abort* from the client that asked ends the transfer after the record
  begun, with the response to the *Abort* alone; another client's *Abort*
  does not touch it. It also ends, with no response, when the link goes, is
  no longer encrypted, or loses its bond or its controller slot. A client
  that has not subscribed to the record's characteristic, or whose link
  takes nothing for a second and four connection intervals, gets *Procedure
  not completed*.
- *Report number* counts the records a *report* with the same operand
  would send, attempt and set records alike.

### 6.3 What the two radios share

The field dictionary, the IDs, the feature bits and the declarations are
the same. The parity test of the guideline (section 2) applies: the page
vectors and the GATT vectors of one attempt, and of one set, decode to the
same record. Vectors are published at MTU 23 and at an MTU that takes a
whole record. Strength Live Data has no RadiANT form and is outside the
test, and so are records of earlier sessions, which only RACP returns.

---

## 7. Control of a motorised machine (second stage, sketch)

**Not in the first build.** It is sketched so that the first build does not
close it off. The owner ruled that it comes later, and that disengage is
open to any slot (section 9, rulings 5 and 7).

### 7.1 What users rely on, and what follows for the profile

The external overview listed what owners of these machines rely on and what
they turn off. The research confirmed the features and their names, but
**not** the user sentiment: no forum or review evidence was retrievable for
the complaints (section 10.3). The table is therefore a design hypothesis,
to be checked with the first users.

| Feature | Evidence | What the profile does |
|---|---|---|
| Weight on and off from a handle button or a ring, without reaching for a screen | Tonal Smart Handles turn the weight on and off; Speediance's ring activates, pauses and adjusts it; a community ESP32 dial exists for the Vitruvian | `ENGAGE` and `DISENGAGE` from a remote, as a dropper release comes from a bar remote. Disengage is the easy direction (7.4) |
| A spotter that unloads when a rep stalls, and burnout (drop-set) modes | Tonal *Spotter* and *Burnout*; Technogym automated drop sets | The machine's own guard. The profile selects it and reports each intervention with a decision reason (7.5) |
| Eccentric overload and chains or reverse chains | Every machine researched has an eccentric mode; chains on Tonal, Speediance, Voltra | Load programmes (7.2) |
| Local control without a subscription | Tonal's modes need its membership; Voltra and Speediance are reported to work without one; the Vitruvian community apps exist because owners feared an orphaned machine (its domain once lapsed and locked users out) | Everything here works locally, on either radio, with no server |
| Mid-rep load changes from automatic adjustment (Tonal *Smart Flex*), reportedly turned off by many | Complaints unconfirmed | A commanded load change takes effect at the next rep boundary, or ramps at a declared rate (7.4, rule 4). A machine's own position-dependent mode is a programme the user chose |
| Form feedback from load heuristics, reportedly disliked | Complaints unconfirmed | Not in the profile. A machine maker or an app may do it, outside RadiANT |

### 7.2 Resistance control

A machine announces feature bit 27 and gains the Motion class. Nothing else
changes: the same kind, channel and service instance. Its commanded state
(engaged, programme, commanded load per side) goes in a further flag group
of Strength Data, and on RadiANT in state page 14. Its load commands use
their own opcodes (`0x30`-`0x3F`, section 4.7), never the logging command
Record External Load.

**Load programme.** The machine holds one programme, per side where the
machine has two. It is a **resistance envelope** of a few parameters, not
a choice among exclusive modes, so that settings can combine: chains with
eccentric overload, a damper on a curve. Voltra lists Eccentric, Chains and
Inverse Chains as *modifiers* of its weight-training mode, not as modes of
their own (section 10.6). Whether two can be on at once is unconfirmed for
Voltra and for Tonal. The envelope says either case, and it is fewer
parameters than the modes it replaces.

| Envelope parameter | Meaning | A weight stack |
|---|---|---|
| Concentric load, at the start and at the end of the ROM | Linear in position between the two. Further curve points are a manufacturer extension until two makers agree | Both the stack's load |
| Eccentric load, at the start and at the end of the ROM | The same, on the way down | As the concentric |
| Damping, N per m/s | Force added in proportion to speed | 0 |
| Speed cap, mm/s | The machine lets the cable move no faster, and resists with whatever force the user applies up to the ceiling. 0 holds the cable still | None |
| Force ceiling, N | Never exceeded, whatever the other parameters ask | The machine's limit |

The familiar modes are settings of it:

| Mode | Envelope |
|---|---|
| Constant | One load everywhere |
| Eccentric-weighted | Eccentric loads above the concentric |
| Chains, reverse chains, band | The end load above the start (chains: heavier at the top), or below it (reverse chains: lighter at the top) |
| Velocity-dependent (damper) | Damping, loads 0 |
| Speed-limited (isokinetic) | A speed cap and a ceiling, loads 0 |
| Isometric | A speed cap of 0 at a position, and a ceiling |

Three programmes are not an envelope, and stay modes beside it:

| Mode | Parameters | Behaviour |
|---|---|---|
| Effort-matched | Eccentric load as a percentage of the force the user produced in the concentric phase; a ceiling | The load follows the user's own effort, rep by rep |
| Per-rep progression | An envelope, a load step per rep, up or down, and a floor and ceiling | Applied by the machine at each rep boundary, as programmed. A fixed programme, not a decision |
| Manufacturer | | `0xF0`-`0xFC` |

What a machine supports (which parameters, their ranges, the modes) is
declared, not given feature bits (section 4.4).

**Settings are defined by behaviour, never by a vendor's name.** The names
disagree: Speediance's *Chain* mode is heavier at the bottom and lighter at
lockout: the opposite of Tonal's Chains, and what other machines call
inverse or reverse chains. A
position curve therefore states its load at the start and at the end of the
range, and a display shows the shape. How the machines researched map
(section 10.3; a vendor name with no clear published behaviour is a
manufacturer mode):

| Envelope setting or mode | Vendor names |
|---|---|
| Constant | Speediance Standard; Voltra Weight Training; Vitruvian Old School; EGYM Classic |
| Eccentric-weighted | Tonal Eccentric; Speediance Eccentric (120-150 %); Voltra eccentric; Vitruvian Eccentric Only; EGYM Eccentric; Technogym eccentric overload |
| Chains, reverse chains, band | Tonal Chains; Speediance Chain (reverse chains by this profile's definition); Voltra Resistance Band and Custom Curves; Technogym elastic |
| Velocity-dependent | Voltra Damper; Technogym viscous |
| Speed-limited | Speediance Constant or Fixed Speed; Voltra Isokinetic (0.1-1.0 m/s); EGYM Isokinetic |
| Effort-matched | Vitruvian Echo (eccentric 0-150 %) |
| Isometric | Voltra Isometric (to 1779 N) |
| Assistance guards (7.5), not modes | Tonal Spotter and Burnout; Voltra assist |
| Manufacturer | Vitruvian Pump, TUT, TUT Beast; Tonal Smart Flex; EGYM Adaptive, Explosive, Max Out |

### 7.3 Commands, states and the load state

| Class | Commands |
|---|---|
| Motion | `ENGAGE`, `DISENGAGE`, `SET_RESISTANCE` (concentric, eccentric, per side), `ADJUST_RESISTANCE` (a number of steps up or down, with the request sequence of a relative command, for a dial) |
| Mode | `SET_PROGRAMME`, `SET_MODE` (training, setup, service, storage), `APPLY_PRESET`. The inhibit is not a mode: it is the separate lock of section 7.4, so it means the same in every mode |
| Configuration | Guard parameters, limits, communication-loss behaviour |
| Service, Controllers, Query | As the actuator specification |

**A dial counts steps, not kilograms.** `ADJUST_RESISTANCE` carries a
number of steps. The step is the machine's own increment in the user's
display unit (declaration 19), and the machine applies it to its current
target and rounds to that unit. A dial that sent kilograms would drift: a
1 lb step rounded to 1/16 kg (7/16 kg, 0.96 lb) loses about 0.35 lb in
ten clicks. A controller that knows the exact value it wants sends
`SET_RESISTANCE`.

**Load state** is this kind's activity state (future-components section
2.9), in place of the riding state: *engaged*, *ramping* (the load
coming on or going off at the declared rate, or a low pre-tension that
keeps the cable taut before a set), *disengaged* or *unknown*. **Ramping
and unknown count as engaged.** Every rule that refuses something "while
riding" refuses it while engaged. So a programme or a limit is never
changed under a loaded cable, and a display can still show that the load
is only on its way.

### 7.4 Guards the machine always enforces

None of these depends on a radio, a controller or anyone's algorithm:

1. **Disengage always works** (owner ruling 2026-12-14). It is accepted from any slot, whatever
   its role, in any mode, and is never *blocked* by authority or the
   inhibit. The machine's own button does the same. A disengage request
   arriving during a disengage is answered *completed*.
2. **Engage needs everything right.** A rider-class slot, training mode, no
   inhibit, a fresh command (a maximum age of 200 ms by default; a late
   engage is a wrong engage), and the machine's own readiness check (handles
   or bar in the start position, cable under the declared slack). Otherwise
   *blocked*, with the reason.
3. **Load comes on and goes off at a declared rate.** No step from zero to
   full load. The ramp time is a declaration.
4. **No surprise load changes.** A `SET_RESISTANCE` or `ADJUST_RESISTANCE` while engaged
   takes effect at the next rep boundary, or ramps at the declared rate if
   the machine declares mid-rep changes. A load above the declared limit is
   refused, never clamped (future-components section 7, item 20).
5. **The inhibit (a child lock).** As the aero lock: independent of the
   mode, kept across power loss, and nothing engages while it is on. Set and
   cleared by the configuration app or at the machine.
6. **Communication loss never engages.** The declared behaviour is one of
   *hold* (the machine's own guards keep running), *disengage after T*, or
   *dead-man* (engaged only while a remote keeps sending keep-alives, as a
   momentary dropper release; a missing keep-alive disengages after three
   intervals).
7. **Power loss.** What the machine does mechanically (the cable goes
   slack, or a brake holds it) is declared apart from the commanded
   behaviour, as the aero element does.

**These guards are not a safety certification.** Motorised strength
equipment falls under ISO 20957-1:2024 (which covers motor-driven
equipment and draws on ISO 12100 and IEC 60335-1), ISO 20957-2:2024 for
strength equipment with electrical resistance, and UL 1647 in North
America. No public text found says anything about remote control of the
motor (section 10.3). A maker's own risk assessment decides whether a
radio command may engage a load at all. The profile only says what a
machine that allows it must also do.

The Vitruvian protocol shows why rule 1 matters: the community apps found
no stop command, only a reset that the machine also treats as a recovery
stop (section 10.3).

**Latency.** Disengage from a dedicated remote: class B (50 ms) proposed.
Engage and load changes: class C. A phone reaches only C or D, which is
fine for everything but a remote's disengage.

### 7.5 The machine's own decisions

Spotter, burnout, velocity-loss stops, "disengage at the top of the last
rep" and "disengage after N seconds still" are the machine's firmware.
The profile standardises their **selection** (a parameter each, with a
threshold where one is common to makers) and their **reporting**: every
intervention is an event with a decision reason, and the rep it happened in
carries the *assisted* or *failed* flag.

| Decision reason (provisional) | Meaning |
|---|---|
| Spotter: stall | Velocity fell below the threshold mid-rep; load reduced |
| Burnout step | Load stepped down after a stalled rep, to continue the set |
| Velocity-loss stop | The set's velocity loss reached the threshold; disengaged |
| Final rep complete | Disengaged at the top of the target rep |
| Idle | No movement for the idle time; disengaged |
| Overspeed | The cable moved faster than the safe limit (a released handle); disengaged |
| Slack | The cable went slack under load; disengaged |
| Manufacturer | `0xF0`-`0xFC` |

### 7.6 Roles and security

The actuator roles, with *rider remote* used by a handle or ring remote
(a role is a code; actuator section 5). Security as future-components
section 2.10, read for this kind: engage and load commands need a slot
paired in the physical-action window; programmes, limits and the inhibit
need the configuration app or service tool, disengaged; disengage needs any
slot. Open pairing stays the manufacturer's choice, as ruled for every kind.
A maker of a machine for shared gyms should know that open pairing there
lets a stranger's phone engage a machine that someone else is using.

---

## 8. Interoperability

### 8.1 Receivers

- **The dongle** bridges reps and sets to MQTT, as the other profiles, with
  set records in the shape of section 8.2.
- **Watches and head units** need software that knows this profile.
  Garmin's Connect IQ cannot write native FIT `set` messages from a watch
  app, so a Connect IQ field can show reps and velocity but cannot add sets
  to the watch's own strength activity (section 10). A phone app writing
  FIT files or Health Connect records can.
- **Strength is never sent as FE-C or FTMS.** Neither has a field for a rep,
  and a set sent as rowing strokes or bike data would be a false record.
- **A cardio mode should use FTMS** (owner ruling 2026-12-15). Some strength
  machines also have a mode that is one of the FTMS machine types, such as
  rowing on a cable machine. In that mode the machine **should** also expose
  the Fitness Machine Service with that type, beside the strength service,
  so that existing apps work with it. This is a recommendation, not a
  condition of conformance. The FTMS data covers the cardio mode only: it
  does not carry strength work, and no set is recorded from cardio strokes.

### 8.2 Mapping

The first draft called this mapping lossless. It is not, in every cell.
Each cell is marked **E** exact, **D** derived by the exporter, or
**-** omitted (the destination has no place for it).

| This profile | FIT `set` (225) | Health Connect `ExerciseSegment` | App exports (Hevy, Strava) |
|---|---|---|---|
| Set start (receiver time minus start age) | D `start_time` | D `startTime` | D |
| Set duration | E `duration` (ms) | D `endTime` = start + duration | E `duration_seconds` |
| Reps counted | E `repetitions` | E `repetitions` | E reps |
| Attempts that did not count | - | - | - |
| Load (the total, section 3.7) | E `weight` (1/16 kg) | E `weight` (Mass) | D: `weight_kg`, halved for a per-dumbbell app, and marked so |
| Left and right loads, a varied load | - (developer fields at most) | - | - |
| Exercise category, subtype | E `category`, `category_subtype` | D `segmentType` (a mapping table, coarser; the original codes are kept beside it) | D exercise title |
| Set index in the exercise | D `message_index` (an order in the file, not this index) | E `setIndex` (from 0, restarting per exercise) | E `set_index` |
| Set flags | - (every set is `active`) | - | D warm-up, drop set, failure |
| Rest before | D a separate `set` with `set_type` rest, ending at this set's start | D a segment of type rest, ending at this set's start | - (implied) |
| Display unit (declaration 19) | E `weight_display_unit` | - | D units setting |
| Attempt records, velocity, power, ROM | - (developer fields at most) | - | - |
| (not in the profile) RPE | | `rateOfPerceivedExertion` | `rpe` |

Rules for an exporter:

- A set with an *unknown* start age is written without a time, or not at
  all if the destination requires one (Health Connect does). It is never
  given the time it was received.
- A *saturated* start age is treated as *unknown*.
- An *unknown* or *saturated* rest is left out. No rest record is invented.
- A manufacturer exercise code (section 3.3) is written as FIT's own
  *unknown* (65534). The maker's name for it may go in a developer field.
- FIT writes a rest as its own `set` message after the active one (section
  10.4). The exporter makes it from this profile's rest-before of the
  **next** set.
- The set index here restarts at 0 when the exercise changes. The order of
  messages in a file is the exporter's own.

RPE is the user's rating, entered in an app. The device never has it.

### 8.3 Release test

From the interoperability review. A sensor from one maker, a watch from a
second and a phone app from a third: the watch joins in the middle of a
set, the phone connects after it, the dongle hears both radios, and
several messages are lost. **All of them end with the same workout: no rep
twice, no rep in the wrong set, no invented value, and the same fields
marked missing.** The dongle exports the set once.

Two independent implementations consume the same published byte fixtures,
and their records and missing-field marks are compared.

| Fixture | Required result |
|---|---|
| Set A has attempts 254 and 255, with 255 not counted. Set B begins at 256. A paired controller has A re-sent while B is in progress | A has two attempts and one rep. B has one. The re-sent details attach to A |
| Lose a detail page, duplicate page 9, join in the middle of the set, then fetch the rest over BLE as a bonded client | One set, first incomplete, then complete. No rep or set twice |
| Reboot with a record half received, IDs starting again at 0 in the new session, then ask for history that has been overwritten | Nothing joined across the two sessions. An explicit *no records* |
| Counted MCVs of 500, 600 and 450 mm/s, with an uncounted 800 between | Fastest 600, mean 517 mm/s, loss 25 % by the fastest or 10 % by the first |
| A full attempt at MTU 23, with the middle notification lost, then fetched through RACP | No invented field. The recovered record equals the large-MTU decode and the RadiANT decode |
| 60 attempts at one per second with every metric, then 20 at two per second, with set changes, discovery and a history reader | Page 1 gaps, head and set-page delays within section 4.6. Detail received live and recovered, and the depth of the send queue, are measured and recorded |

The first prototype shows the first two rows end to end, with a passive
sensor, a watch-style receiver and the bridge. They carry the decisions
most likely to go wrong between two makers.

---

## 9. Owner rulings (2026-12-14)

The eight questions of the first draft, as the owner answered them. The
text above already says each.

| # | Question | Ruling |
|---|---|---|
| 1 | Shape | **Kind 6 of the Equipment Component Service, one device type `0x66`** (provisional). Not a separate Strength Training Service (section 1.3) |
| 2 | Channel period | **8 Hz (4096), essentials guaranteed.** Page 1, one head page per attempt and the set's close are guaranteed. The other metrics use what is left. Measured on the bench before it freezes (sections 4.1, 4.6) |
| 3 | Exercise identity | **FIT `exercise_category` and subtype** (section 3.3) |
| 4 | Load unit | **1/16 kg, as FIT** (section 3.3) |
| 5 | Control in the first build, or later | **Later.** Section 7 stays a sketch |
| 6 | What the simplest device must carry | **A passive baseline, with commands announced one by one.** Every device reports complete sets with no controller. It carries the mandatory core of the actuator model. Each configuration command is optional (sections 4.7, 5) |
| 7 | Disengage from any slot | **Yes, always**, whatever the role, the authority, the mode or the lock (section 7.4) |
| 8 | Recent history public on request | **No. History is for a paired controller only**, as with ANT+ sensors: a receiver that missed a broadcast has missed it, a device rarely re-broadcasts, and a paired user can ask (section 4.6). The owner chose this over the first draft's public recovery and over a public replay limited to the current workout |

**After the interoperability review** (2026-12-14). Three of its points
needed the owner:

| # | Question | Ruling |
|---|---|---|
| 9 | How an attempt is identified | **16-bit attempt and set IDs, and a new session before either would repeat.** Both in full on the head page, the low byte on the detail pages (sections 3.5, 4.2) |
| 10 | What Load means | **Always the total, with the sides explicit.** No inferred even split (section 3.7) |
| 11 | Where the review's new shared rules live | **Nothing is added to the RadiANT model without a very clear value, and the design is not to be over-engineered.** So the rules stay in this document and are kept small. The common model is not changed |

How each review point was handled:

| Review point | Handling |
|---|---|
| 1. Attempt identity, set membership, counting rules, duplicates, reboot | **Adopted** (section 3.5), with 16-bit IDs (ruling 9) |
| 1. A stable component identity across radios | **Adopted in part.** The existing session id serves: a bridge joins the two radios only when paired to both and the session ids match. No new field |
| 1. History replies with their own full-ID context; replay scoped to a workout and cleared on handoff | **Not adopted** (ruling 8). History is for a paired controller, so there is no public replay to scope. Kept: the *stored* bit, original IDs, a storage limit in attempts as well as sets, and the 252-attempt cap that keeps counts exact |
| 2. A budget for continuous use | **Adopted** (sections 4.1, 4.6): guarantees, an order for the rest, what is dropped first, a declared fastest rate |
| 3. A BLE binding that works at MTU 23 | **Adopted** (section 6.2): byte layouts, whole groups, an index and More Data in every notification, an extension length, a snapshot at subscription (since 2026-12-17, a read after subscribing, section 6.1), vectors at two MTUs |
| 4. Load semantics | **Adopted** (section 3.7, ruling 10) |
| 4. Velocity rules | **Adopted** as proposed (section 3.6) |
| 4. Measurement method | **Adopted** (declarations 16, 21, 22) |
| 4. Time: set boundaries, command precedence | **Adopted** (section 3.8) |
| 4. Time: session ticks, tick scale, wrap rules and an anchor to receiver time | **Adopted in part** (ruling 11). A set carries its age at the moment of sending, as the common model's measurement ages do. That needs no tick, no anchor and no wrap rule, and an undatable stored set says *unknown* |
| 4. Export mapping | **Adopted** (section 8.2) |
| 5. One conformance table, class 6, presence rules | **Adopted** (sections 4.4, 5) |
| 5. Record External Load with its own opcode and a named attempt; no inhibit in the mode list | **Adopted** (sections 4.7, 7.3) |
| Release test | **Adopted** (section 8.3), with history read by a paired controller |

Changed without a ruling, because the layouts followed from the above: the
pages were renumbered (a head page 2, set pages 9-13, the measurement
record on page 8), the rest before a set moved to page 11, and the motion
commands of section 7 were renamed `SET_RESISTANCE` and
`ADJUST_RESISTANCE`.

**On FTMS and scope** (2026-12-15), after a reviewer called FTMS the future
direction of fitness support:

| # | Question | Ruling |
|---|---|---|
| 12 | FTMS in a strength machine's cardio mode | **Recommended**, beside the strength service (section 8.1) |
| 13 | A proposal to the Bluetooth SIG | **Build to SIG approval quality, with no approval process for now** (section 1.1) |
| 14 | Narrow the first build because adoption is uncertain | **No. The scope stays**: the first-version sets of section 5, with motor control later (ruling 5) |

**After the engineering review** (2026-12-17). The review found layout
bugs, missing measures and v2 hazards, and asked whether the profile
should grow past strength machines. Four points needed the owner:

| # | Question | Ruling |
|---|---|---|
| 15 | Grow past strength machines | **No new domain and no rename**: continuous cardio stays FTMS (ruling 12). Equipment with the same set-and-attempt model is brought in where the research confirms it is a good long-term fit: **holds** (isometric attempts), a **resistance source** in declaration 22, a **manufacturer range** of exercise codes (sections 3.2, 3.3, 4.5), and with them device class 7, the **isometric force gauge**, and pneumatic machines in class 6 (section 1.2). What the research did not support stays out (section 10.6) |
| 16 | Eccentric power and mean force | **Attempt detail page 15** and feature bit 30 (sections 4.2, 4.4) |
| 17 | History of earlier sessions | **Over BLE only, documented.** RadiANT history is of the current session (section 4.6) |
| 18 | The v2 load programme | **A composable envelope**, with three programmes left as modes (section 7.2) |

How each review point was handled:

| Review point | Handling |
|---|---|
| A1. Isometric time saturates at 2.52 s | **Adopted**: uint16 in 10 ms on page 4 (0-655 s, long enough for a hold), and a 6-byte Timing group. The unit is kept, so only the width changed |
| A2. Set start age and rest should go *unknown* on overflow, not saturate | **Adopted in substance.** The common rule stays (a saturated value means "this or more", encoding rule 2), and a saturated age or rest dates nothing and makes no rest record (sections 3.3, 3.8, 8.2) |
| A3. A 2-bit notification index; extension blocks larger than a notification | **Adopted**: a 4-bit index, and an extension block of at most 13 bytes (section 6.2). The wider Timing group and the new Eccentric group already need four notifications at MTU 23 |
| A4. Detail pages orphaned when the first head copy is lost | **Adopted by a device rule, not a receiver buffer**: no detail page goes before the last copy of its head page (sections 3.5, 4.6). That removes the case. A receiver buffer would only add state |
| A5. Live position unsigned | **Adopted**: sint16 (section 3.3, records 18 and 25) |
| A6. History parity across sessions | Ruling 17 |
| B1. Eccentric power, mean force | Ruling 16 |
| B2. Attempt offset from the set start | **Not adopted.** It needs a page of its own. A cluster or rest-pause set can be sent as separate sets, as FIT and logging apps keep them, and live alignment between two sensors is by time of receipt. Additive later as a new page if a device needs it |
| B3. Power from system mass or external load | **Adopted**: declaration 16 power basis 2 is the external load alone, and 4 the system mass (section 4.5) |
| B4. Live Data sequence number and attempt link | **Adopted** (section 6.1) |
| C1. Feature bits nearly spent | **Adopted as a rule, not a flag.** Bit 30 goes to eccentric power and bit 31 stays reserved. Control capabilities and later ones are declarations (section 4.4). A "more bits elsewhere" flag would add a mechanism the declarations already provide |
| C2. Exercise codes outside FIT | **Adopted** (ruling 15) |
| C3. Control Point and RACP indicated; snapshot by read; a service per domain | **Adopted** (sections 6.1, 1.3) |
| D1. Composable resistance | Ruling 18 |
| D2. A pre-tension or ramping load state | **Adopted**: *ramping*, counted as engaged (section 7.3) |
| D3. Rounding drift of a pound dial | **Adopted**: `ADJUST_RESISTANCE` counts steps of the display unit (section 7.3) |
| Scope: isometric gauges, pneumatic machines, elastic machines | **Adopted** (ruling 15): class 7, class 6 widened, resistance sources. The research found the Tindeq Progressor's force samples and Keiser's per-rep power, velocity and ROM, all of which the existing fields carry |
| Scope: angular measures (torque, joint angle) for rehab dynamometers | **Not adopted.** The dynamometers researched have analog outputs only, and no Bluetooth device was found that reports torque or angle per rep (section 10.6). New record ids are additive when one appears |
| Scope: impulse and rate of force development | **Not adopted.** Force-plate makers report them in several windows (0-50, 0-100, 0-200 ms and more) on net or gross force, with no one definition, and they are test metrics of a force plate's own software. Peak and mean force cover a hold. Additive later as a page of their own |
| Keiser's eccentric ROM | **Not adopted.** ROM here is the concentric displacement. One maker reports both |

Still open, for the bench: whether 8 Hz holds its guarantees on air, and
how much detail is received live at one rep a second.

---

## 10. Research basis (Sonnet web research, 2026-12-14)

Marks: **confirmed** (the source was read), **third-party** (a faithful
secondary source, not the official document), **unconfirmed**.

### 10.1 Standards and record formats

- **FIT `set` message**, global number 225: `duration` (ms, scale 1000),
  `repetitions`, `weight` (uint16, scale 16, kg), `set_type` (rest 0,
  active 1), `start_time`, `category` (`exercise_category`),
  `category_subtype` (per-category `<category>_exercise_name`),
  `weight_display_unit` (other, kg, lb), `message_index`, `wkt_step_index`.
  No per-rep velocity or power. Third-party: the generated Rust binding of
  the official profile,
  https://docs.rs/crate/rustyfit/0.4.1/source/src/profile/mesgdef/set.rs
  and https://docs.rs/crate/rustyfit/0.4.1/source/src/profile/typedef/exercise_category.rs.
  **Re-check against Garmin's Profile.xlsx before freezing.**
- Connect IQ cannot write `set` messages from a watch app, only laps,
  sessions and records. Third-party (Garmin developer forum):
  https://forums.garmin.com/developer/connect-iq/f/discussion/441539/has-anyone-been-able-to-map-strength-exercises-to-garmin-connect
- FIT developer fields can extend any message. Confirmed:
  https://developer.garmin.com/fit/articles/cookbook/developer_data.html.
  No community convention for VBT developer fields was found.
- **Health Connect `ExerciseSegment`**: start and end time, segment type,
  `repetitions`, `weight`, `setIndex`, `rateOfPerceivedExertion` (0-10).
  No velocity or power. Confirmed:
  https://developer.android.com/reference/androidx/health/connect/client/records/ExerciseSegment
- **HealthKit** has strength workout activity types but no sample type for
  sets, reps or weight. Unconfirmed (Apple's pages returned no content).
- **Bluetooth SIG**: no adopted strength or rep-counting service. FTMS
  1.0.1 defines treadmill, cross trainer, step climber, stair climber,
  rower and indoor bike data only. Confirmed for FTMS:
  https://www.bluetooth.com/specifications/specs/fitness-machine-service-1-0/.
  Newer work items: section 10.5.
- **ANT+**: no strength or rep profile found in the device profile list.
  Unconfirmed (the profile pages could not be fetched). FE-C has no
  strength equipment type.
- **App set formats**: Hevy set types are normal, warm-up, drop set and
  failure, with weight, reps, duration and RPE (6-10 in 0.5 steps).
  Third-party:
  https://jackecuyer.github.io/hevy-sdk/interfaces/WorkoutSet.html.
  Strava records sets, reps and weight per exercise:
  https://support.strava.com/en-us/articles/15401547-strength-training

### 10.2 Velocity-based training metrics

- **MPV** is the mean velocity over the part of the concentric phase where
  acceleration is greater than -9.81 m/s² (Sánchez-Medina, Pérez and
  González-Badillo, Int J Sports Med 2010;31:123-9,
  https://thieme-connect.de/products/all/doi/10.1055/s-0029-1242815;
  definition wording from https://pmc.ncbi.nlm.nih.gov/articles/PMC4596801/).
- **Velocity loss** is most often referenced to the fastest rep in the set
  (23 studies) rather than the first (14):
  https://pmc.ncbi.nlm.nih.gov/articles/PMC9807551
- **Minimum velocity thresholds** are exercise-specific and vary between
  individuals (for example 0.22 m/s bench press, 0.36 m/s squat in one
  study): https://peerj.com/articles/8760. This is why estimated 1RM stays
  in apps.
- **Accuracy**: Vmaxpro against 3D motion capture, -0.021 m/s systematic
  and 0.053 m/s random error (Olaya-Cuartero 2022,
  https://rua.ua.es/dspace/bitstream/10045/130113/1/Olaya-Cuartero_etal_2022_JPES.pdf),
  with validity falling at low velocities
  (https://eprints.chi.ac.uk/7713/1/applsci-14-07397.pdf). GymAware measures
  cable displacement and corrects for horizontal drift with an angle sensor
  (https://mdpi.com/2075-4663/6/4/170/html).
- Definitions of time to peak velocity and phase durations are not
  standardised. Section 3.2 gives this profile's own.

### 10.3 Equipment and the external overview

The external overview that prompted this draft was checked claim by
claim.

**Corrected or unconfirmed claims in the overview**

| Overview claim | Finding |
|---|---|
| Vitruvian entered voluntary administration in September 2025 | **Unconfirmed.** No ASIC notice or company statement found. Documented: the founder and much of the staff left, an engineer called it a restructuring, and the domain lapsed once and locked users out (https://connectthewatts.com/2025/08/08/vitruvian-trainer-resurfaces-with-update-after-a-year-of-silence/) |
| The community built open-source apps, Cable-4-Vitruvian and ProjectPhoenix | **Partly.** Cable-4-Vitruvian is MIT licensed (https://github.com/NielsNotsmurf/Cable-4-Vitruvian). Project Phoenix publishes its source but is proprietary, all rights reserved (https://github.com/9thLevelSoftware/Project-Phoenix-MP) |
| Users turn off Tonal Smart Flex and dislike form feedback | **Unconfirmed.** The features exist; the complaints could not be found (Reddit not retrievable). One review found Smart Flex "unnatural at first" |
| Speediance and Voltra keep core modes without a subscription | **Partly.** Both are reported usable without one (Garage Gym Reviews). Speediance sells a paid AI tier; whether Voltra's custom curves are paid is unconfirmed |
| Voltra "Direct Load" and "Sport Mode" | **Unconfirmed.** "Sports" is a user-mode load ceiling (230 lb), not a mode |
| Speediance ring turns the weight on and off | **Partly.** A Bluetooth ring with a dial that activates, pauses and adjusts weight (reviews); no primary wording found |
| EGYM methods regular, adaptive, negative, explonic, isokinetic | **Partly.** Current names: Classic, Eccentric, Adaptive, Isokinetic (not in the US), Explosive, Max Out (https://knowledge.egym.com/en/smart-strength/workout-settings/training-methods) |
| EGYM and Biostrength set up the machine on an RFID tap | **Partly.** Biostrength sets weight, seat position and ROM at login (https://www.technogym.com/en-CH/biostrength-2026-update/); EGYM states automatic machine setting and NFC access |

**Confirmed facts this draft uses**

- **Vitruvian BLE protocol**, read from the Project Phoenix source: the
  Nordic UART service for commands, a 26-byte monitor record per poll with
  per-cable position (int16, mm), velocity (int16, mm/s) and load (uint16,
  0.01 kg), and status flags. Polled as fast as the link answers (about
  10-20 ms by the code's comment, unmeasured). A rep characteristic carries
  up and down counters, ROM top and bottom, and warm-up and working rep
  counts. A 96-byte programme frame sets the mode, per-cable target
  weight, a force ceiling and a rep count; Echo has its own frame with an
  eccentric percentage of 0-150. There is no stop opcode; a reset is
  accepted as a recovery stop. Limits: 110 kg per cable on the Trainer+
  (https://9thlevelsoftware.github.io/Project-Phoenix-MP). A community
  ESP32 dial remote exists (https://github.com/herovello/VT-Imp-Dial).
- **Tonal**: Spotter and Burnout are *assistance modes*; Smart Flex, Chains
  and Eccentric are *weight modes*
  (https://knowledge.tonal.com/s/article/Intelligence-Dynamic-Weight-Modes).
  Without the membership, Dynamic Weight Modes, Strength Score and weight
  suggestions are lost
  (https://knowledge.tonal.com/s/article/Membership-Subscription).
- **Speediance** modes: Standard, Chain (heavier at the bottom), Eccentric
  (120-150 %) and Constant, also called isokinetic
  (https://www.speediance.com/blogs/fitness/variable-resistance-training).
- **Beyond Power Voltra I** modes: Weight Training, Resistance Band,
  Damper, Isokinetic (0.1-1.0 m/s), Isometric (to 400 lb, 1779 N), Custom
  Curves, Rowing; eccentric, chains and assist as features
  (https://help.beyond-power.com/en/articles/14167613-core-modes_voltra-i).
  No public API or protocol found.
- **OxeFit XS1**: a force plate, with split peak force, ROM and concentric
  duration in its analytics
  (https://support.oxefit.com/hc/en-us/articles/41130200711191-OxeLead-Analytics-Metrics-Reporting-Guide).
- **Exxentric kMeter**: concentric and eccentric power, ROM, force and
  eccentric overload (https://exxentric.com/kmeter-ii). No BLE
  specification published.
- **Kabata**: a motor-driven camshaft selects 5-60 lb, and the handles sense
  motion (https://whipsaw.com/work/smart-weights).
- **GymAware Cloud API** (REST, not BLE): per set mean and peak velocity,
  mean and peak power, power per kg, height, dip, rep count and bar weight
  (https://gymaware.com/gymaware-cloud-api-integration-guide/). These are
  the quantities of pages 2, 4, 5 and 11.
- **OpenBarbell**: open firmware for a BLE string encoder, about 2.6 mm per
  tick (https://github.com/squatsandsciencelabs/OpenBarbellFirmware). Its
  characteristic layout was not extracted.
- **Safety standards**: ISO 20957-1:2024 applies to motor-driven equipment
  and references ISO 12100 and IEC 60335-1
  (https://www.iso.org/standard/81908.html). ISO 20957-2:2024 covers
  strength equipment, electrical resistance included. EN 957 is
  superseded. UL 1647 covers motor-operated exercise machines.
  Clause-level content on emergency stops or remote control is
  **unconfirmed** (the texts are paywalled).

### 10.4 Research for the review fold-in (Sonnet web research, 2026-12-14)

- **No convention for a logged weight.** FIT's `weight` comment is only
  "Amount of weight applied for the set" (confirmed, Garmin's FIT Python
  SDK profile 21.223.0,
  https://raw.githubusercontent.com/garmin/fit-python-sdk/main/garmin_fit_sdk/profile.py).
  Health Connect says nothing. Garmin users report entering the pair
  (third-party, Garmin forum). StrengthLog logs one side and doubles the
  volume (confirmed, https://help.strengthlog.com/?p=1085). RP Strength
  and Caliber log one dumbbell (third-party). The aggregator Terra states
  that "Sources do not agree on whether to double it" and does not
  normalise (confirmed, https://docs.tryterra.co/unified-api/strength-training).
  Vitruvian labels its setting "Force per cable", and Tonal and Speediance
  state limits per arm (third-party).
- **FIT `set`**, the same profile source, confirmed: `timestamp`,
  `duration` (scale 1000), `repetitions`, `weight` (scale 16), `set_type`
  (0 rest, 1 active), `start_time`, `category`, `category_subtype`,
  `weight_display_unit`, `message_index`, `wkt_step_index`. This replaces
  the third-party source of section 10.1 for these fields. In one decoded
  device file (third-party, Garmin forum), a rest is a separate `set`
  message of type rest written after each active set, and an active set's
  `timestamp` is not its end.
- **Health Connect `ExerciseSegment`**, confirmed: `startTime`, `endTime`
  and `segmentType` are required. `setIndex` starts at 0 and restarts per
  exercise. A rest is a segment of type rest. Segments should lie within
  the session and not overlap
  (https://developer.android.com/reference/androidx/health/connect/client/records/ExerciseSegment).
- **Record Access Control Point**, confirmed from the GATT Specification
  Supplement and the Glucose Service 1.0.1: opcodes 1 report, 2 delete,
  3 abort, 4 report number, 5 number response, 6 response code; operators
  all, less or equal, greater or equal, within range, first, last;
  response codes including *No records found* (6) and *Procedure not
  completed* (8). The Glucose sequence number is a uint16 that is "not
  permitted to roll over", the precedent for IDs that never repeat
  (https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/GLS_v1.0.1/out/en/index-en.html).
- **Splitting a record.** FTMS 1.0.1 section 4.19, confirmed: More Data is
  1 on every notification of a split record except the last. FTMS has no
  index, so a lost middle notification cannot be detected, and a
  notification carries at most ATT_MTU - 3 bytes (20 at the default 23;
  Bluetooth Core, ATT section 3.4.7.1,
  https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/Core-61/out/en/host/attribute-protocol--att-.html).
  The Physical Activity Monitor Service adds first and last flags and a
  rolling counter
  (https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/PAMS_v1.0/out/en/index-en.html).
  Section 6.2 keeps the guideline's More Data bit and adds an index.
- **Velocity loss.** The fastest rep is the recommended reference
  (García-Ramos 2021, third-party abstract). Perch uses the first rep
  (confirmed, https://www.catapult.com/blog/velocity-drop-and-vbt). No
  vendor publishes how ties, failed or missing reps are treated, and none
  was found to flag power computed from an entered mass. Sections 3.6 and
  4.5 are therefore this profile's own.
- **Rep rate.** Kettlebell swings at 40 per minute (confirmed,
  https://www.mdpi.com/2075-4663/3/3/202). Repetition durations down to
  0.5 s appear in the literature (third-party,
  https://pubmed.ncbi.nlm.nih.gov/25601394/). No source was found for a
  sustained rate faster than that. The floor of 120 attempts per minute
  in declaration 23 rests on it.
- **Clockless time.** The CGM Service has the client write its time and
  the server keep a session start, with no stated uncertainty (confirmed).
  Section 3.8's age needs no write at all.
- **Shared equipment.** No BLE fitness specification clears a previous
  user's data on handoff. The User Data Service ends consent with the
  connection (confirmed). EGYM ties data to an RFID login (confirmed,
  https://knowledge.egym.com/en/manuals-and-compliance-documentation/smart-strength-series-3-owner-s-manual/overview-of-egym-machines).

### 10.5 FTMS as an alternative (2026-12-15)

Read from the text of FTMS 1.0.1, in a third-party copy
(https://www.fitmonster.club/SDK/FTMS_v101.pdf). **Re-check against the
SIG's own document before relying on a detail.**

- **Machine types**: bits 0-5 are treadmill, cross trainer, step climber,
  stair climber, rower and indoor bike. Bits 6-15 are Reserved for Future
  Use (table 3.3).
- **Features**: bits 17-31 of both the Fitness Machine Features and the
  Target Setting Features are Reserved for Future Use (tables 4.3 and 4.4).
  No assigned bit concerns reps, sets or a load.
- **Training Status**: `0x10`-`0xFF` are Reserved for Future Use (table
  4.13).
- **Set Target Resistance Level** (opcode `0x04`): uint8, unitless,
  resolution 0.1.
- **Newer work**: no later version was found, and the SIG's "Features in
  development" page names nothing about fitness
  (https://www.bluetooth.com/specifications/specifications-in-development/).
  That page shows only part of more than 50 projects, so a strength or FTMS
  work item remains **unconfirmed** either way.

### 10.6 Adjacent equipment, for the engineering review (Sonnet web research, 2026-12-17)

Marks as above. The research could not open PDFs or PubMed, so no paper
was read.

- **Keiser pneumatic machines**, confirmed: the A400 and A420 report per
  rep mean and peak power, mean and peak velocity, concentric and eccentric
  ROM and left and right data, with a drop-off threshold (80 % of peak
  power as the example), and per exercise the resistance
  (https://www.keiser.com/lp/a420-performance-testing,
  https://www.keiser.com/lp/a420-mpp). The A400 captures "force, velocity,
  power, and range of motion" over 40-662 lb (18-300 kg) in 1 lb or 1 kg
  steps, and exports CSV through the Keiser Manager app
  (https://www.keiser.com/fitness-equipment/strength-training/a400-squat).
  No units or Bluetooth protocol are published for the strength machines.
  Keiser's published BLE protocol covers only its M Series bikes
  (https://dev.keiser.com/mseries/direct).
- **Tindeq Progressor**, confirmed: a BLE service with a Control Point and
  a Data Point, TLV encoded, little-endian (https://tindeq.com/progressor_api/).
  Tindeq's sample client gives the commands (tare, start and stop weight,
  peak rate of force development, battery) and the weight sample: float32
  kg and a uint32 timestamp in µs
  (https://github.com/blims/Tindeq-Progressor-API). No per-hold summary is
  documented. The sample rate (80 Hz) is third-party.
- **Hawkin Dynamics**, confirmed: IMTP metrics are peak force, net peak
  force, and RFD and impulse over 0-50, 0-100 and 0-200 ms
  (https://www.hawkindynamics.com/hawkin-metric-database). The TruStrength
  dynamometer adds mean force, total and net impulse, time to peak force
  and net force at 50 to 250 ms
  (https://www.hawkindynamics.com/hawkin-metric-database-trustrength).
- **VALD ForceDecks**, confirmed: default isometric metrics are peak force,
  peak force per body mass, RFD at 100 ms, force at 100 ms and time to 80 %
  of net peak force
  (https://valdhealth.com/news/smarter-defaults-for-aligned-decision-making-in-forcedecks).
  Peak force is "often a practitioner's typical 'first-tier' metric", and an
  IMTP trial lasts 3-5 s
  (https://valdperformance.com/news/imtp-vs-iso-squat).
- **Isokinetic dynamometers**, confirmed: Biodex and HUMAC NORM give
  torque, velocity and position as analog voltages for external recorders,
  torque in ft-lb (https://www.noraxon.com/article/biodex-integration-guide/,
  https://www.noraxon.com/article/humac-norm-guide/). No digital or wireless
  output is described. Their per-rep reports (peak torque, angle of peak
  torque, work) are **unconfirmed**. No Bluetooth device reporting torque or
  joint angle per rep was found.
- **EGYM** has a partner REST API for strength workouts, confirmed
  (https://developer.egym.com/equipment/partner-api). Its fields were not read.
- **Smart Pilates reformers and bands**: the Reform RX reports power,
  calories and heart rate, with resistance set at 10-65 kg (third-party,
  https://www.healthclubmanagement.co.uk/health-club-management-products/Meet-the-RX-a-smart-Pilates-reformer-with-biometric-feedback/350932).
  No protocol or per-rep record was found for any reformer or band.
- **Combined modes**, unconfirmed: Voltra lists Eccentric, Chains and
  Inverse Chains as modifiers in one menu of its weight-training mode
  (https://help.beyond-power.com/en/articles/14247276-weight-training-mode),
  but does not say whether two can be on together. Tonal says "by combining
  these modes" but gives no rule
  (https://knowledge.tonal.com/s/article/Intelligence-Dynamic-Weight-Modes).
  A device test or the vendor would settle it.

---

## 11. Phase 1 freeze decisions (2026-12-18)

The freeze settled every byte the draft left open. Owner ruling of
2026-12-18, for the record: section 7 (resistance control) **stays out of
v1**. Opcodes `0x30`-`0x3F` and page 14 stay reserved. Rulings 1-18 of
section 9 are unchanged. Where the draft was open, the freeze chose the
simpler option, and the one closer to ANT+ practice:

1. **Channel.** Period 4096 frozen for v1, RF channel 57, transmission type
   `0x05`, as the other RadiANT-defined types. Bench block B6 checks the
   guarantees of section 4.6 on air.
2. **Filler.** Reserved and unused bytes are `0xFF`, reserved bits 0. An ID
   field has no sentinel; where it is not meaningful it is sent as `0xFF`
   (page 1 bytes 2-3, page 13 byte 6) and a flag or another field says so.
3. **Page 1.** Byte 5 bit 1 (*load engaged*) is kept as a report of a motor
   that holds a load, 0 on any other device; it is not a control. Byte 6 is
   *not available* (`0xFE`) before the set's first eligible attempt and
   with no set. Byte 4 is 0 before the first set.
4. **Page 2.** MCV is *not available* for a hold or an attempt not measured;
   side value 3 is *unknown*, and a one-sided device with no notion of left
   and right sends 3.
5. **Detail pages.** Every value is a saturating magnitude with
   `0xFFFE`/`0xFFFD`. A hold's concentric and eccentric durations are *not
   available*. The eccentric total load equals the concentric one without
   eccentric overload. Balance is uint8 % with `0xFE`/`0xFD`. Page 7 byte 7
   is reserved.
6. **Set pages.** Page 9's first attempt ID is ignored for an empty set;
   its end reason uses `0xFF` for *unknown*. The set duration saturates at
   `0xFFFFFC` (4.66 h). The set index saturates at `0xFC`. Page 12's load
   is `0xFFFD` without bit 24, and page 12 is sent by any device that was
   told the exercise. Page 13 byte 6 is `0xFF` when there is no eligible
   attempt.
7. **Page 14** is reserved and never sent in v1.
8. **Quantity ids 18-25** keep the draft's types, with the guideline's
   sentinels and rule-2 saturation. Id 24 is a magnitude.
9. **Declarations 16-23**: one record each, bytes as section 4.5. New
   detail: sample rate `0xFFFF` unknown (17); `0xFFFD` for a limit the
   device has not (18); `0xFD` for a device that never marks a partial
   attempt (21); a rate of 120-252 a minute (23). Requirement levels follow
   the conformance table of section 5.
10. **Opcodes** `0x10`-`0x15` are numbered in this kind's own range
    `0x10`-`0x1F`, as drafted, with `0x20`-`0x22` for the parameter
    commands and `0x30`-`0x3F` reserved. Start Set takes 0 for *no target*
    (a target of 0 reps means nothing, so no flag is needed) and returns
    the new set ID. End Set with no set in progress is *Completed*,
    *already there*, so a repeat is harmless. Set Exercise with `0xFFFF` in
    both clears the exercise. Record External Load must name an attempt ID
    at or after the next one to be allocated; one told load waits at a
    time. Set Set Type with no set in progress applies to the next set.
    Start Set and Tare are *blocked: busy* while a set is in progress, with
    strength reason 64 *set in progress*. A parameter id is one
    byte.
11. **Parameters 16-20**: rest timeout (0 = never; 30 s recommended),
    partial-ROM threshold, velocity-loss stop threshold (0 = off, the
    default), concentric start threshold, pause criterion.
12. **Events 16-17**: set closed, tare done. A calibration's result is
    the common event 9 and faults the common fault events.
13. **History request.** Page 70 reuses RACP's filter types (`0x10`
    attempt ID, `0x11` set ID) and RadiANT's operators, over the current
    session.
14. **Strength Data** is 10 bytes with the IDs in full, so a phone joins it
    to the records without the low-byte rule. Flags bit 0 is More Data,
    always 0; bit 1 is kept for section 7.
15. **Record header bits 6-13 name the groups in that notification**, not
    in the whole record. The Session group always goes in notification 0.
    Groups are packed greedily in flag-bit order. The extension block is at
    most 14 bytes with its length byte, and goes in the last notification.
    The Velocity group carries the fastest attempt's ID in full.
16. **Strength Live Data** is gated by feature bit 22, with a 0.1 ms sample
    interval, the right side after the left in each sample, and a total
    force on a one-sided device.
17. **RACP.** All six operators are accepted on BLE (the draft listed
    them). Filter type `0x10` returns attempt records only; `0x11` returns
    sets after their attempts, and so do *all*, *first* and *last* when
    their filter-type byte is `0x11`. *Report number* counts attempt and
    set records alike. An unknown filter type is *Operand Not Supported*.

**Reconciled with the common model** ([radiant-actuator.md](radiant-actuator.md)
Part 3) at the Phase 1 merge: Request Control is the common `0x00` and the
parameter commands `0x20`-`0x22`; kind opcodes `0x10`-`0x1F` are
kind-local; pages 32-34, 48-57 and 70 and the Control Point response are
the common layouts (section 15.3: on *Success* only, the reason in
Status); parameter ids and event codes from 16 are the kind's; the
descriptor format is section 19; RACP filter types `0x10` and `0x11` are
the kind's streams (section 23.6); and *set in progress*, for a blocked
Start Set or Tare, is strength reason 64, refining the common *blocked:
busy* (section 15.5).
