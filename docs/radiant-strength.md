# Strength Training (`0x66`, provisional): rep counters, velocity sensors and resistance machines (draft)

**Status (2026-12-17): draft with the owner's rulings folded in (section 9).
Nothing here is built, and no device type is claimed.** The byte layouts are
provisional, but every page fits a RadiANT page, so a prototype can start
from them. An interoperability review (2026-12-14) and an engineering
review (2026-12-17) are folded in: section 9 says what was taken from each
and what was not.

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
- **Component kind 6, *Strength*, provisional**, the next free kind after
  the bicycle kinds 1-5. On BLE a strength device exposes one instance of
  the *Equipment Component Service*. It shares Feature, Control Point,
  Status, RACP and Event with every kind, and adds the strength Data
  characteristics (section 6). On RadiANT it uses the common component
  pages: control 32, results 33, events 34, discovery 48-49, parameters
  50-51, declarations 57.
- **Report first, like the brake.** Every strength device reports on its
  own, with no controller. The configuration commands of section 4.7 are
  each optional and announced one by one (owner ruling 2026-12-14). Only a
  motorised machine announces the Motion class (feature bit 27), and its
  commands are those of section 7.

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
   state** (section 7.3).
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

Proposed for the guideline's layer-1 dictionary at Phase 1. Sentinels as in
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

**Set end reason** (uint8 enumeration):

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
  *blocked*.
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

Period **4096 (8 Hz), provisional** (owner ruling 2026-12-14), measured on
the bench before it freezes. A single period is chosen on purpose:
Environment `0x19`'s two legal periods make every receiver try both.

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
| 32, 33 | Control, results | Configuration commands (section 4.7); motion commands on a machine (section 7) | M |
| 34 | Events | Set ended, calibration, faults; a machine's guard interventions (section 7.5) | M |
| 48, 49 | Discovery | Common layout: kind 6, feature bits, session id, revisions, command set | M |
| 50, 51 | Parameters | Rest timeout, thresholds (section 4.7) | C: bit 2 |
| 52, 54-56 | Sessions, diagnostics, coordination, statistics | As the actuator page map. Coordination (55) is not used | O |
| 53 | Faults | The common fault record ([radiant-future-components.md](radiant-future-components.md) section 2.14) | C: it can set the fault bit |
| 57 | Declarations | Section 4.5 | M |
| 70 | Request | Common page requests; history for a paired controller (section 4.6) | M |
| 80, 81, 82 | Common | Manufacturer, product, battery | M (82: C, battery powered) |
| `0xF0`-`0xFF` | Extensions | Manufacturer | X |

**Page 1, primary state.** Byte 7 is left free so that page 1 alone can be
an `X_AUTH` secured range, as the brake does.

| Byte | Field |
|---|---|
| 0 | 1 |
| 1 | Bits 0-3 SEQ. Bits 4-7 phase: 0 idle, 1 eccentric, 2 bottom pause, 3 concentric, 4 top pause, 5 resting between sets, 6 holding (a hold in progress), 7-13 reserved, 14 manufacturer, 15 unknown |
| 2 | Attempt ID of the last finalized attempt, low byte |
| 3 | Set ID of the current (or last) set, low byte |
| 4 | Reps counted in the current (or last) set |
| 5 | Bit 0 set in progress. Bit 1 load engaged (motorised, else 0). Bit 2 fault. Bit 3 calibrating. Bit 4 the last attempt was not counted. Bit 5 an attempt has been finalized in this session. Bit 6 a set has been started in this session. Bit 7 reserved |
| 6 | Velocity loss so far in this set, uint8 % (*not supported* without velocity) |
| 7 | Reserved (`0xFF`), or the `X_AUTH` tag byte |

Bytes 2 and 3 are meaningful only when bits 5 and 6 are set. Page 1 shows
loss: a receiver that sees the attempt byte advance by more than its head
pages account for knows which attempts it missed.

**Page 2, attempt head.** The one page that makes an attempt a record. It
carries both IDs in full, as the brake's timing page carries the full
application number.

| Byte | Field |
|---|---|
| 0 | 2 |
| 1-2 | Attempt ID |
| 3-4 | Set ID |
| 5 | Attempt flags: bit 0 partial, bit 1 assisted, bit 2 failed, bit 3 not counted, bits 4-5 side (0 both, 1 left, 2 right, 3 unknown), bit 6 stored (sent in answer to a history request, not live), bit 7 hold (an isometric attempt) |
| 6-7 | MCV, mm/s (*not supported* without feature bit 16; *not available* for a hold) |

**Pages 3-7 and 15, attempt detail.** Each carries the low byte of the
attempt ID in byte 1 and belongs to the head page with that low byte
(section 3.5).

| Page | Bytes 2-3 | Bytes 4-5 | Bytes 6-7 |
|---|---|---|---|
| 3 | Peak velocity, mm/s | ROM, mm | MPV, mm/s (*not supported* without bit 21) |
| 4 | Concentric duration, ms | Eccentric duration, ms | Isometric time, 10 ms, saturating (0-655 s): a rep's pauses, or a hold's duration |
| 5 | Mean concentric power, W | Peak concentric power, W | Peak force, N |
| 6 | Total load, concentric, 1/16 kg | Left side's load, 1/16 kg (*not supported* on a one-sided device, *unknown* if the split is not known) | Total load, eccentric, 1/16 kg (differs from concentric under eccentric overload) |
| 7 | Time to peak velocity from the start of the concentric phase, ms | Mean eccentric velocity, mm/s | Byte 6 balance, % left. Byte 7 reserved |
| 15 | Mean eccentric power, W (*not supported* without bit 30) | Peak eccentric power, W (*not supported* without bit 30) | Mean force, N (*not supported* without bit 18) |

A hold sends the same pages as any other attempt, as its feature bits
decide. Its velocities and powers are *not available*, and its ROM is 0.
Its time is the isometric time on page 4, and its forces are on pages 5
and 15.

A device that measures ROM but not velocity (bit 17 without bit 16) sends
page 3 with the two velocities as *not supported*, and page 2 with MCV as
*not supported*.

**Pages 9-13, set summary.** Page 9 carries the set ID in full. Pages
10-13 carry its low byte in byte 1.

| Page | Fields |
|---|---|
| 9 | 1-2 set ID. 3-4 first attempt ID. 5 attempts in the set. 6 reps counted. 7 set end reason |
| 10 | 2-4 start age, 0.1 s (section 3.8). 5-7 set duration, ms |
| 11 | 2-3 rest before this set, s (*unknown* for the first set of a session). 4 set flags (section 3.4). 5 velocity loss at the end, %. 6 the set's index in the exercise, from 0 (Health Connect `setIndex`): the number of sets since the exercise last changed or the session began. 7 reserved |
| 12 | 2-3 exercise category. 4-5 exercise subtype. 6-7 the set's load, 1/16 kg (section 3.7) |
| 13 | 2-3 fastest MCV in the set, mm/s. 4-5 mean MCV, mm/s. 6 the fastest attempt's ID, low byte (unique within the set). 7 reserved |

### 4.3 Measurement record quantities

Page 8 uses the record format of future-components section 2.5 unchanged.
Proposed ids, to be added to the shared quantity dictionary:

| Id | Quantity | Type, unit |
|---|---|---|
| 18 | Position (bar or cable) | sint16, 1 mm |
| 19 | Velocity, live | sint16, 1 mm/s |
| 20 | Force, left | uint16, 1 N |
| 21 | Force, right | uint16, 1 N |
| 22 | Force, total | uint16, 1 N |
| 23 | Flywheel moment of inertia | uint16, 0.00001 kg·m² (0-0.655) |
| 24 | Flywheel angular velocity | uint16, 0.01 rad/s |
| 25 | Position, right side (the left uses id 18) | sint16, 1 mm |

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
(event history), and a machine also bit 3 (powered movement) and bit 4
(presets). Bits 16-31 are kind-specific (future-components section 1.3):

| Bit | Capability |
|---|---|
| 16 | Velocity (MCV on page 2, page 3, page 13) |
| 17 | Range of motion (page 3) |
| 18 | Force measured (peak force on page 5, mean force on page 15) |
| 19 | Power (measured, or computed from a known load; declaration 16 says which) |
| 20 | Two sides (left load, balance) |
| 21 | Extra velocity metrics (MPV, time to peak velocity, eccentric velocity) |
| 22 | Live samples (page 8) |
| 23 | Automatic set detection |
| 24 | Load capable: the device produces, measures or can be told the load (section 3.7) |
| 25 | Exercise recognition by the device itself |
| 26 | Flywheel quantities (ids 23, 24) |
| 27 | Resistance control: the Motion class of section 7 |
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
stations or cables). This profile's own:

| Id | Declaration | Bytes 2-7 |
|---|---|---|
| 16 | Measurement method | 2: 0 other, 1 IMU on the bar or implement, 2 IMU on the body, 3 linear position transducer, 4 motor encoder, 5 flywheel encoder, 6 weight-stack sensor, 7 force plate, 8 camera, 9 load cell in line with a strap, cable or hold. 3: mount (0 not set, 1 bar, 2 handle, 3 stack, 4 wrist, 5 other body, 6 anchor or strap). 4: movement axis (0 not set, 1 vertical, 2 along the cable or guide, 3 magnitude in three dimensions, 4 angular). 5: power basis (0 no power, 1 measured force, 2 a model from the told external load alone, m (g + a), 3 motor estimate, 4 a model from the system mass: the user's body mass plus the external load). Values 2 and 4 can differ several times over (a jump squat with a 20 kg bar and an 80 kg user: five times), so a receiver never compares them |
| 17 | Velocity sampling | 2-3 sample rate, Hz. 4-5 stated velocity accuracy, mm/s (*unknown* if the maker states none) |
| 18 | Limits | 2-3 the highest load the device can produce or measure, 1/16 kg. 4-5 the highest force, N |
| 19 | Display unit | 2: 0 other, 1 kg, 2 lb (FIT `weight_display_unit`) |
| 20 | Velocity-loss reference | 2: 0 fastest rep, 1 first rep |
| 21 | Detection thresholds | 2-3 concentric start threshold, mm/s. 4-5 pause criterion: the time below the threshold that ends a phase, ms. 6 partial-ROM threshold, % of the set's reference ROM. Where one of these is also a parameter, this shows its present value |
| 22 | Load basis | 2: 0 not known, 1 entered by the user or an app, 2 selected stack or plates, 3 equivalent mass of a commanded force, 4 measured resistance. 3: where it is taken (0 not set, 1 at the implement, 2 at the stack, 3 at the motor or cable). 4: resistance source (0 not set, 1 gravity: free weight, plates or a stack, 2 motor, 3 flywheel inertia, 4 pneumatic, 5 elastic or spring, 6 hydraulic, 7 magnetic or eddy-current brake, 8 body weight alone, `0xF0`-`0xFC` manufacturer) |
| 23 | Schedule and storage | 2 the fastest attempt rate at which the guarantees of section 4.6 hold, attempts per minute (at least 120). 3 reserved. 4-5 stored sets kept. 6-7 stored attempts kept (0 in both without feature bit 28) |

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
| Page 1 | Never more than two messages in a row without it |
| The attempt head (page 2), first copy | Within 2 messages of the attempt's end |
| The set pages 9, 10, 11, first copy | Within 16 messages of the set's close |
| Discovery (pages 48, 49, 57) | One message in 64, as the common model |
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
  BLE (RACP, section 6.2), as actuator history does.
- A reply re-sends the stored pages. Every head page in it has the
  *stored* bit set, carries its original IDs, and is followed by that
  attempt's detail pages. A set is re-sent as pages 9-13. The request
  names records by ID: one attempt, one set with its attempts, or
  everything from an ID onwards. Its page 70 layout is the common model's
  history request, fixed at Phase 1.
- **RadiANT history is of the current session.** Its pages carry no session
  id, so IDs can only mean this session. Records of earlier sessions (a
  sensor that rebooted, or logged in a bag with no phone) download over BLE
  only, through RACP (section 6.2), which fits the dual-radio split: BLE
  for connections, RadiANT for data out (owner ruling 2026-12-17). A page
  naming an earlier session is additive, if a RadiANT-only logger ever
  needs it.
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
kind's own opcode range. The opcodes are provisional, and Phase 1 allocates
the kind ranges for every kind at once:

| Opcode (provisional) | Command | Parameters |
|---|---|---|
| `0x00` | Request Control | as the guideline |
| `0x10` | Start Set | optional target reps |
| `0x11` | End Set | |
| `0x12` | Set Exercise | category, subtype (FIT values). Applies to the current set if it has no attempt yet, otherwise from the next set |
| `0x13` | **Record External Load** | total load, 1/16 kg; the left side's load (or *not supported*, *unknown*); the first attempt ID it applies to |
| `0x14` | Set Set Type | bits 0-4 of section 3.4, for the current set |
| `0x15` | Tare or zero position | |
| `0x20`-`0x22` | Get Parameter Descriptor, Get Parameter, Set Parameter | as the guideline (feature bit 2). Parameters include the rest timeout, the partial-rep threshold and the velocity-loss stop threshold |
| `0x30`-`0x3F` | Reserved for resistance control (section 7) | |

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
| Discovery 48, 49; declarations 16, 22, 23 | M | M | M | M | M | M |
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
opcodes of section 4.7, and of section 7 on a machine), Status, RACP and
Event. The kind adds:

| Characteristic | Properties | Content |
|---|---|---|
| Strength Data | Read, Notify | Page 1's fields. Notified on a change of phase or set state. **A client reads it once after enabling notifications**, so a phone that connects in the middle of a set has the state at once. The device may also notify once at subscription, but no client relies on that, as in the SIG's own services |
| Strength Attempt Data | Notify | One record per attempt |
| Strength Set Data | Notify | One record per set |
| Strength Live Data | Notify, optional | Flags; a sample sequence number (uint16, the index of the notification's first sample, a wrapping counter as rule 1 of 2.3); the low bytes of the current set ID and of the last finalized attempt ID, as on page 1; then position, velocity and force per side, at the device's declared rate. Several samples per notification, with a sample count and interval, so a whole force curve can reach a phone (section 4.3). A device drops samples from its own queue under congestion, and the sequence number shows the gap. The samples before the attempt byte changes belong to the attempt that was then in progress |

Attribute security as the guideline's section 3: everything is readable
and notifiable without encryption except the Control Point and RACP. Both
of those are written and **indicated**, as the guideline's Control Point and
the SIG's RACP are, never notified.

### 6.2 Record layouts

The first draft said "a flags field, then the fields". That is not enough
for two makers to agree, and a full attempt does not fit one notification
at the default ATT MTU of 23, which leaves 20 bytes of value (section
10.4). The layouts below are provisional, like the pages. All fields are
little-endian and encoded as on RadiANT.

**A record is a header and whole groups.** A group is the content of one
RadiANT page. A group is never split across notifications, and every
notification repeats the header. So each notification can be decoded on
its own, and a lost one loses exactly its groups and nothing else.

Header, 6 bytes for an attempt and 4 for a set:

| Bytes | Field |
|---|---|
| 0-1 | Flags, uint16. Bit 0 **More Data**: 1 if further notifications of this record follow, 0 on the last (the guideline's rule, section 3, as in FTMS). Bit 1 stored. Bits 2-5 the notification's index within the record, from 0 (up to 16 notifications). Bits 6-13 group present, in the order of the tables below. Bit 14 extension block present. Bit 15 reserved |
| 2-3 | Attempt ID (attempt record) or set ID (set record) |
| 4-5 | Set ID (attempt record only) |

Groups of an attempt record, in order:

| Flag bit | Group | Bytes | Fields |
|---|---|---:|---|
| 6 | Head (always, in notification 0) | 3 | Attempt flags, MCV |
| 7 | Motion | 6 | Peak velocity, ROM, MPV |
| 8 | Timing | 6 | Concentric duration, eccentric duration, isometric time |
| 9 | Power | 6 | Mean power, peak power, peak force |
| 10 | Eccentric | 6 | Mean eccentric power, peak eccentric power, mean force (page 15) |
| 11 | Load | 6 | Total load concentric, left load, total load eccentric |
| 12 | Extra | 5 | Time to peak velocity, mean eccentric velocity, balance |
| 13 | Session | 4 | Session id, only in a stored record from an earlier session |

Groups of a set record, in order:

| Flag bit | Group | Bytes | Fields |
|---|---|---:|---|
| 6 | Close (always, in notification 0) | 5 | First attempt ID, attempts, reps counted, end reason |
| 7 | Time | 6 | Start age, duration |
| 8 | Result | 5 | Rest before, set flags, velocity loss, set index |
| 9 | Exercise and load | 6 | Category, subtype, load |
| 10 | Velocity | 6 | Fastest MCV, mean MCV, the fastest attempt's ID in full (uint16) |
| 11, 12 | Reserved | | |
| 13 | Session | 4 | As above |

An **extension block** follows the groups when bit 14 is set: one length
byte, then that many bytes. A decoder that does not know it skips it by
its length. It obeys the rule for groups: it is never split, so it is **at
most 13 bytes**, which fits one notification beside an attempt's header at
MTU 23. More than that is a new group, under a reserved bit.

A full attempt is 38 bytes of groups: four notifications at MTU 23
(6 + 14 at most each), one at an MTU of 47 or more. A full set is 28
bytes: two notifications at MTU 23. A device packs as many whole groups as
fit, in order. The 4-bit index leaves room for twelve more notifications,
so growth does not hit the header.

**Reassembly.** A record is complete when the notification with More Data
0 has arrived and no index was skipped. Groups of a skipped notification
are *missing*, exactly as a lost page is, and are never guessed. A record
whose last notification has not arrived within 2 s, or before a
notification of another record, is closed as incomplete. The link layer
already retries, so the device does not: what is lost in a disconnection
is fetched through RACP by a bonded client.

**RACP** uses the opcodes, operators and response codes of the Bluetooth
Record Access Control Point (section 10.4): report, report number and
abort; operators all, less or equal, greater or equal, within range,
first, last. Delete is not supported. The filter type is 1 for attempt ID
and 2 for set ID, of the current session. Records come oldest first,
through Attempt Data and Set Data with the *stored* bit, a set after its
attempts. *All* also returns records of earlier sessions, each with its
Session group. That is BLE's alone: RadiANT history is of the current
session (section 4.6, owner ruling 2026-12-17). A request for records that have been overwritten is
answered *No records found*. If storage moves on during a transfer, the
transfer ends with *Procedure not completed*.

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
