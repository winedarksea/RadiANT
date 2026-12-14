# Strength Training (`0x66`, provisional): rep counters, velocity sensors and resistance machines (draft)

**Status (2026-12-14): first draft, for owner review. Nothing here is built,
and no device type is claimed.** The byte layouts are provisional, but every
page fits a RadiANT page, so a prototype can start from them. Section 9
holds the questions for the owner.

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
| Fitness Equipment (FE-C `0x11`) or FTMS | Neither has a strength equipment type (FTMS defines treadmill, cross trainer, step climber, stair climber, rower and indoor bike). Major ANT+ profiles stay strictly aligned with ANT+, and ADR 0008 rule 1 forbids modified page layouts, so strength cannot be added to them |
| A section of [radiant-future-components.md](radiant-future-components.md) | That document is about bicycle parts, and its shared rules assume a bike (riding state, race rules, a bike coordinator with Climb and Descent presets, the brake-light relay). Strength uses the same service model but needs none of those, so it has its own document. Kind 6 is noted in that document's kind table |
| Generic Telemetry (`0x60`) recipe | A recipe suits one or two fields. A rep and a set are structured records with their own lifecycle, history and a link to a set log. Also, the guideline already names the rep counter as a profile in its scope |

So this is a **RadiANT-defined dual-radio profile** with its own device type
and its own component kind. Neither radio has a strength profile today
(section 10), so there is nothing to align with byte for byte. The data
model instead follows the records that watches and apps already keep
(section 3.1).

### 1.2 Device classes

| # | Device class | What it measures | Knows the load? | Examples (section 10) |
|---|---|---|---|---|
| 1 | Rep counter | Reps and sets, from motion | No | Watch-style IMU counters, weight-stack add-ons, the OpenBarbell string encoder |
| 2 | Bar or body velocity sensor (IMU) | Velocity, range of motion, phase timing | No (told by the app) | Vmaxpro/Enode, PUSH, Output Sports |
| 3 | Linear position transducer | Displacement and velocity, directly | No (told by the app) | GymAware |
| 4 | Flywheel (isoinertial) sensor | Angular velocity, power, concentric and eccentric, force, ROM | Inertia, not a mass | Exxentric kMeter on kBox/kPulley |
| 5 | Motorised resistance machine | Force and cable position per side, so everything above | Yes: it produces the load | Vitruvian, Tonal, Speediance, Beyond Power Voltra, OxeFit (with force plates), Kabata (motor-selected dumbbells) |
| 6 | Instrumented or motor-set gym machine | Stack or lever position, the load | Yes, if motor-set | EGYM Smart Strength, Technogym Biostrength |

One profile serves all six. A device announces what it measures by feature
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
- **Report first, like the brake.** Every strength device reports and takes
  the configuration commands of section 4.7. Only a motorised machine
  announces the Motion class (feature bit 27), and its commands are those
  of section 7.

Why a kind and not a separate *Strength Training Service* (considered, owner
question 1): the configuration commands need the actuator command protocol
anyway, which brings the session id, the controller table and the common
discovery page. A separate service would duplicate all of that, or would put
two discovery layouts on one channel, both wanting page 48. A kind gets it
for free, and so does the control part later. What a separate service would
buy is a phone scanning by service UUID for "a strength sensor". The kind in
the Feature characteristic and the advertised Appearance give that too, as
the actuator specification says of its own kinds (section 5).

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

1. **No riding state.** It means nothing here. Its place in the control
   part is the **load state** (section 7.3).
2. **Two join keys besides SEQ.** A rep and a set are events, not samples.
   The pages of one rep carry its **rep sequence**, and the pages of one set
   its **set sequence**, as the brake's application summary pages carry the
   application number. They carry no SEQ.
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

- **The set record** maps one to one onto the FIT `set` message and onto a
  Health Connect `ExerciseSegment`, without losing a field that either
  carries (section 8.2). Weight is in FIT's unit, 1/16 kg. Exercise identity
  is FIT's `exercise_category` and `category_subtype`.
- **The rep record** carries what the set formats lack: per-rep velocity,
  range of motion, phase timing, force and power, as defined by the
  velocity-based training literature (section 3.2).

### 3.2 Terms and metric definitions

| Term | Definition |
|---|---|
| Rep | One movement cycle: an eccentric phase, a concentric phase, and the pauses between them, in the order the exercise uses (a squat starts eccentric, a deadlift concentric) |
| Concentric phase | The part of a rep where the load moves against its resistance (the lift). Starts when velocity in the lifting direction crosses the device's start threshold, and ends at zero velocity |
| Eccentric phase | The part where the load moves with its resistance (the lowering) |
| Isometric time | Time at near-zero velocity inside a rep (bottom and top pauses), summed |
| Set | A run of reps with no gap longer than the rest timeout (a parameter), or as started and ended by a controller |
| Load | The external resistance: the mass on the bar, the pinned stack, or the force a motor is commanded to produce, expressed as an equivalent mass (force / 9.80665 m/s²) |
| Mean concentric velocity (MCV) | Mean velocity over the whole concentric phase, in m/s. **The primary velocity metric** |
| Mean propulsive velocity (MPV) | Mean velocity over the propulsive part of the concentric phase only: the part where acceleration is greater than -9.81 m/s² (Sánchez-Medina 2010). Optional |
| Peak velocity (PV) | The highest instantaneous velocity in the concentric phase. Used for ballistic lifts |
| Range of motion (ROM) | Displacement from the start to the end of the concentric phase, in the direction of motion |
| Mean and peak concentric power | Force times velocity over the concentric phase, mean and highest instant. A device that does not measure force computes the force from the load as m (g + a) |
| Velocity loss (VL) | `(V_ref - V_last) / V_ref`, in percent, with V_ref the **fastest** rep's MCV in the set (the reference most studies use). A device may declare the first rep as its reference instead (declaration 20). Never below 0 |
| Rep flags | Partial (ROM below the device's threshold), assisted (the machine reduced the load during the rep), failed (the concentric phase stalled and did not finish), not counted (a calibration or warm-up rep the device does not count, the "pre-reps" of some machines), unilateral side (left or right) |

Estimated 1RM, the minimum velocity threshold and load-velocity profiles
are **not** defined here. They are computed by apps from MCV and load
(section 2, item 3).

### 3.3 Field dictionary entries

Proposed for the guideline's layer-1 dictionary at Phase 1. Sentinels as in
guideline section 2.1. Saturation as in future-components section 2.3.

| Field | Type, unit | Range | Note |
|---|---|---|---|
| Load | uint16, 1/16 kg | 0-4095.75 kg | FIT `weight` (scale 16). The stored unit is always kg. The user's display unit is a declaration, not a field |
| Velocity, mean or peak | uint16, 1 mm/s | 0-65.5 m/s | Concentric magnitudes |
| Velocity, live | sint16, 1 mm/s | ±32.7 m/s | Positive in the lifting direction |
| Displacement, ROM | uint16, 1 mm | 0-65.5 m | |
| Position, live | uint16, 1 mm | | From the device's zero (cable fully in, bar at the start) |
| Force | uint16, 1 N | 0-65.5 kN | Force plates reach several kN |
| Power | uint16, 1 W | | Concentric. Eccentric (absorbed) power is also a magnitude |
| Phase duration | uint16, 1 ms | 0-65.5 s | |
| Set duration | uint24, 1 ms | 0-4.6 h | FIT `duration` (scale 1000) |
| Rest before a set | uint16, 1 s | | |
| Rep sequence, set sequence | uint8, wrapping | | Rule 1 of 2.3: no sentinels. Restart only with a new session id |
| Reps in set | uint8, saturating | 0-252 | |
| Velocity loss, balance | uint8, 1 % | 0-100 | Balance is the left side's share of the total, 50 = even |
| Exercise category, subtype | uint16 each | | FIT `exercise_category` and `<category>_exercise_name` values. FIT's own *unknown* (65534) would read as *not available* here, so it is sent as the *unknown* sentinel `0xFFFF`. With no exercise set, page 9 is not sent (rule 4 of 2.3) |

### 3.4 Set types and set end reasons

**Set type** (bits, on page 8): bit 0 warm-up, bit 1 drop set, bit 2 to
failure, bit 3 assisted (a spotter intervened), bit 4 eccentric overload,
bits 5-7 reserved. No bit set means a normal working set. FIT's own
`set_type` (active or rest) is implied: every set record is *active*, and
the rest before it is a field (section 3.3).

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
| 8-239 | Reserved |
| `0xF0`-`0xFC` | Manufacturer |
| `0xFF` | Unknown |

---

## 4. RadiANT binding

### 4.1 Channel

Period **4096 (8 Hz), provisional**. A rep takes 1-3 s, and a rep's
summary should reach a display before the next rep ends. At 8 Hz a 1.5 s
rep leaves twelve messages, about half of them for rep pages after
page 1's share. At 4 Hz the same rep leaves six. A single period is chosen
on purpose: Environment `0x19`'s two legal periods make every receiver try
both. Owner question 2.

### 4.2 Page map

| Page | Category | Content | Level |
|---|---|---|---|
| 1 | Primary state | Phase, rep and set counters, set state, live velocity loss | M |
| 2 | Rep summary | Velocity and ROM | C: velocity |
| 3 | Rep summary | Phase timing and rep flags | M |
| 4 | Rep summary | Power and force | C: power or force |
| 5 | Rep summary | Load and side balance | C: load known or per-side |
| 6 | Rep summary | MPV, time to peak velocity, eccentric velocity | O |
| 7 | Extended state | Measurement record (live samples, flywheel quantities) | C: live samples |
| 8-11 | Set summary | The set record | M (8, 10), C (9, 11) |
| 12 | Primary state, machine | Engaged, programme mode, commanded load per side (section 7) | C: bit 27 |
| 13-15 | | Reserved for this kind | |
| 32, 33 | Control, results | Configuration commands (section 4.7); motion commands on a machine (section 7) | M |
| 34 | Events | Set ended, calibration, faults; a machine's guard interventions (section 7.5) | M |
| 48, 49 | Discovery | Common layout: kind 6, feature bits, session id, revisions, command set | M |
| 50, 51 | Parameters | Rest timeout, thresholds (section 4.7) | M |
| 52-56 | Sessions, diagnostics, coordination, statistics | As the actuator page map. Coordination (55) is not used | O |
| 57 | Declarations | Section 4.5 | M |
| 70 | Request | Rep and set history requests (section 4.6) | M |
| 80, 81, 82 | Common | Manufacturer, product, battery | M (82: C, battery powered) |
| `0xF0`-`0xFF` | Extensions | Manufacturer | X |

**Page 1, primary state.** Byte 7 is left free so that page 1 alone can be
an `X_AUTH` secured range, as the brake does.

| Byte | Field |
|---|---|
| 0 | 1 |
| 1 | Bits 0-3 SEQ. Bits 4-7 phase: 0 idle, 1 eccentric, 2 bottom pause, 3 concentric, 4 top pause, 5 resting between sets, 6-13 reserved, 14 manufacturer, 15 unknown |
| 2 | Rep sequence of the last completed rep |
| 3 | Reps counted in the current (or last) set |
| 4 | Set sequence of the current (or last) set |
| 5 | Bit 0 set in progress. Bit 1 load engaged (motorised, else 0). Bit 2 fault. Bit 3 calibrating. Bit 4 the last rep was not counted. Bits 5-7 reserved |
| 6 | Velocity loss so far in this set, uint8 % (*not supported* without velocity) |
| 7 | Reserved (`0xFF`), or the `X_AUTH` tag byte |

**Pages 2-6, rep summary.** Each carries the rep sequence in byte 1, and
pages with the same rep sequence belong to one rep.

| Page | Bytes 2-3 | Bytes 4-5 | Bytes 6-7 |
|---|---|---|---|
| 2 | MCV, mm/s | Peak velocity, mm/s | ROM, mm |
| 3 | Concentric duration, ms | Eccentric duration, ms | Byte 6 rep flags (bit 0 partial, bit 1 assisted, bit 2 failed, bit 3 not counted, bits 4-5 side: 0 both, 1 left, 2 right, 3 unknown, bits 6-7 reserved). Byte 7 isometric time, uint8, 10 ms, saturating |
| 4 | Mean concentric power, W | Peak concentric power, W | Peak force, N |
| 5 | Concentric load, 1/16 kg | Eccentric load, 1/16 kg (differs from concentric under eccentric overload) | Byte 6 balance, % left. Byte 7 reserved |
| 6 | MPV, mm/s | Time to peak velocity from the start of the concentric phase, ms | Mean eccentric velocity, mm/s |

**Pages 8-11, set summary.** Each carries the set sequence in byte 1.

| Page | Fields |
|---|---|
| 8 | 2 reps counted. 3 set end reason. 4-5 load, 1/16 kg (the set's working load, FIT `weight`). 6 set type bits. 7 velocity loss at the end, % |
| 9 | 2-3 exercise category. 4-5 exercise subtype. 6 the set's index in the exercise (FIT `message_index` order, Health Connect `setIndex`). 7 reserved. Sent when a controller has told the device the exercise, or the device recognises it itself |
| 10 | 2-4 set duration, ms. 5-6 rest before this set, s. 7 reserved |
| 11 | 2-3 fastest MCV in the set, mm/s. 4-5 mean MCV over the counted reps, mm/s. 6 the fastest rep's number in the set. 7 reserved |

### 4.3 Measurement record quantities

Page 7 uses the record format of future-components section 2.5 unchanged.
Proposed ids, to be added to the shared quantity dictionary:

| Id | Quantity | Type, unit |
|---|---|---|
| 18 | Position (bar or cable) | uint16, 1 mm |
| 19 | Velocity, live | sint16, 1 mm/s |
| 20 | Force, left | uint16, 1 N |
| 21 | Force, right | uint16, 1 N |
| 22 | Force, total | uint16, 1 N |
| 23 | Flywheel moment of inertia | uint16, 0.00001 kg·m² (0-0.655) |
| 24 | Flywheel angular velocity | uint16, 0.01 rad/s |
| 25 | Position, right side (the left uses id 18) | uint16, 1 mm |

The units match what a deployed machine already sends: the Vitruvian
monitor record carries each cable's position in mm, velocity in mm/s and
load in 0.01 kg (section 10.3).

**RadiANT does not carry force or position curves.** At 8 Hz a live
record arrives every few hundred milliseconds at best, which shows a cable
moving but cannot draw a rep's force curve. A curve is a BLE feature
(section 6.1, the optional Strength Live Data characteristic) or a history
retrieval.

### 4.4 Feature bits (page 48 and the Feature characteristic)

Bits 0-15 keep their meaning from the actuator specification (section 4).
Of those, a strength device uses bit 2 (adjustable parameters) and bit 6
(event history), and a machine also bit 3 (powered movement) and bit 4
(presets). Bits 16-31 are kind-specific (future-components section 1.3):

| Bit | Capability |
|---|---|
| 16 | Velocity (pages 2 and 11) |
| 17 | Range of motion |
| 18 | Force measured |
| 19 | Power (measured, or computed from a known load) |
| 20 | Two sides (balance, per-side records) |
| 21 | Extra velocity metrics (page 6) |
| 22 | Live samples (page 7) |
| 23 | Automatic set detection |
| 24 | Load known to the device (it produces, measures or was told it) |
| 25 | Exercise recognition by the device itself |
| 26 | Flywheel quantities (ids 23, 24) |
| 27 | Resistance control: the Motion class of section 7 |
| 28 | Stored set history beyond the last two sets (RACP on BLE, page 70) |
| 29-31 | Reserved |

A manufacturer capability is a manufacturer declaration (page 57,
`0xF0`-`0xFC`), not a bit.

### 4.5 Declarations (page 57)

Common ids 1-15 as in future-components section 2.12 (id 1, position on
the vehicle, is sent as *not set*). This profile's own:

| Id | Declaration | Bytes 2-7 |
|---|---|---|
| 16 | Measurement method | 2: 0 other, 1 IMU on the bar or implement, 2 IMU on the body, 3 linear position transducer, 4 motor encoder, 5 flywheel encoder, 6 weight-stack sensor, 7 force plate, 8 camera. 3: mount (0 not set, 1 bar, 2 handle, 3 stack, 4 wrist, 5 other body) |
| 17 | Velocity sampling | 2-3 sample rate, Hz. 4-5 stated velocity accuracy, mm/s (*unknown* if the maker states none) |
| 18 | Limits | 2-3 the highest load the device can produce or measure, 1/16 kg. 4-5 the highest force, N |
| 19 | Display unit | 2: 0 other, 1 kg, 2 lb (FIT `weight_display_unit`) |
| 20 | Velocity-loss reference | 2: 0 fastest rep, 1 first rep |

### 4.6 History and timing

- **Repetition.** A rep's pages are sent at least twice, within 16 messages
  of the rep's end, and then in rotation until the next rep ends. A set's
  pages are sent the same way after the set ends, interleaved with the next
  set's rep pages, until 32 messages have passed.
- **Loss is visible.** Page 1 carries the rep and set sequences, so a
  receiver that missed a rep knows which.
- **Recovery is public for recent data.** A receiver asks for a rep or set
  by its sequence with page 70. The device keeps at least the current and
  the previous set, reps included, and answers anyone, since the same pages
  were already broadcast in the clear. Older history (feature bit 28) needs
  a controller slot, as actuator history does.

### 4.7 Configuration commands

A sensor that does not know the load or the exercise is told them. These
are **configuration** commands only. They move nothing, but they change
what the device records, so they are authenticated as for every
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
| `0x12` | Set Exercise | category, subtype (FIT values) |
| `0x13` | Set Load | load, 1/16 kg. Applies to the next rep, and to the current set if no rep has been counted yet |
| `0x14` | Set Set Type | the bits of section 3.4 |
| `0x15` | Tare or zero position | |
| `0x20`-`0x22` | Get Parameter Descriptor, Get Parameter, Set Parameter | as the guideline. Parameters include the rest timeout, the partial-rep threshold and the velocity-loss stop threshold |

A command reason (future-components section 2.6) may be attached, so a set
ended by an app's velocity-loss rule records it.

---

## 5. What a first device must have

| Item | Rep counter (1) | Velocity sensor (2, 3) | Flywheel (4) | Machine (5) |
|---|---|---|---|---|
| Page 1, pages 3, 8, 10 | M | M | M | M |
| Page 2 (velocity, ROM) | not supported | M | M (velocity from the flywheel) | M |
| Page 4 (power, force) | | C (power when told the load) | M (power) | M |
| Page 5 (load, balance) | | C (when told the load) | | M |
| Page 7 records | | O | M (ids 23, 24) | O |
| Page 9 (exercise) | C (when told) | C | C | C |
| Configuration commands | O | M (Set Load at least) | O | M |
| Discovery 48, 49, 57 (ids 16-18) | M | M | M | M |
| Resistance control (section 7) | | | | v2 |

A flywheel has no load in kilograms. It sends Load as *not supported* and
declares its inertia as record 23.

---

## 6. BLE binding

### 6.1 One Equipment Component Service instance, kind 6

Shared with every kind, unchanged: Feature (kind 6, the bits of section
4.4, then the declaration records of section 4.5), Control Point (the
opcodes of section 4.7, and of section 7 on a machine), Status, RACP and
Event. The kind adds:

| Characteristic | Properties | Content |
|---|---|---|
| Strength Data | Notify | Page 1's fields, sent on a change of phase or set state |
| Strength Rep Data | Notify | One notification per rep: a flags field, then the rep sequence and the fields of pages 2-6 that the flags announce |
| Strength Set Data | Notify | One notification per set: flags, then the fields of pages 8-11 |
| Strength Live Data | Notify, optional | Flags, then position, velocity and force per side, at the device's declared rate. Several samples per notification, with a sample count and interval, so a whole force curve can reach a phone (section 4.3) |

Stored sets come through RACP, re-sent through Rep and Set Data with a
*stored* flag. Attribute security as the guideline's section 3: everything
is readable and notifiable without encryption except the Control Point and
RACP.

### 6.2 What the two radios share

The field dictionary, the feature bits and the declarations are the same.
A rep is one notification on BLE and up to five pages on RadiANT, and the
parity test of the guideline (section 2) applies to both: the page vectors
and the GATT vector of one rep decode to the same rep record.

---

## 7. Control of a motorised machine (second stage, sketch)

**Not in the first build.** It is sketched so that the first build does not
close it off, and so that the owner can rule on its shape (questions 5 and 7).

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
of Strength Data, and on RadiANT in state page 12.

**Load programme.** The machine holds one programme: a mode and its
parameters, per side where the machine has two.

| Mode | Parameters | Behaviour |
|---|---|---|
| Constant | Load | A weight stack |
| Eccentric-weighted | Concentric load, eccentric load (or a ratio) | Heavier on the way down |
| Position curve | Load at the start and at the end of the ROM (chains: heavier at the top; reverse chains: lighter at the top; band) | Linear in position. Further curve points are a manufacturer extension until two makers agree |
| Velocity-dependent (damper) | Coefficient, N per m/s | Force rises with speed |
| Speed-limited (isokinetic) | Speed limit, mm/s; force limit | The machine caps the speed and resists with whatever force the user applies, up to the limit |
| Effort-matched | Eccentric load as a percentage of the force the user produced in the concentric phase; a ceiling | The load follows the user's own effort, rep by rep |
| Isometric | Position, force limit | Holds the cable still |
| Per-rep progression | A load step per rep, up or down, and a floor and ceiling | Applied by the machine at each rep boundary, as programmed. A fixed programme, not a decision |
| Manufacturer | | `0xF0`-`0xFC` |

**Modes are defined by behaviour, never by a vendor's name.** The names
disagree: Speediance's *Chain* mode is heavier at the bottom and lighter at
lockout: the opposite of Tonal's Chains, and what other machines call
inverse or reverse chains. A
position curve therefore states its load at the start and at the end of the
range, and a display shows the shape. How the machines researched map
(section 10.3; a vendor name with no clear published behaviour is a
manufacturer mode):

| Profile mode | Vendor names |
|---|---|
| Constant | Speediance Standard; Voltra Weight Training; Vitruvian Old School; EGYM Classic |
| Eccentric-weighted | Tonal Eccentric; Speediance Eccentric (120-150 %); Voltra eccentric; Vitruvian Eccentric Only; EGYM Eccentric; Technogym eccentric overload |
| Position curve | Tonal Chains; Speediance Chain (reverse chains by this profile's definition); Voltra Resistance Band and Custom Curves; Technogym elastic |
| Velocity-dependent | Voltra Damper; Technogym viscous |
| Speed-limited | Speediance Constant or Fixed Speed; Voltra Isokinetic (0.1-1.0 m/s); EGYM Isokinetic |
| Effort-matched | Vitruvian Echo (eccentric 0-150 %) |
| Isometric | Voltra Isometric (to 1779 N) |
| Assistance guards (7.5), not modes | Tonal Spotter and Burnout; Voltra assist |
| Manufacturer | Vitruvian Pump, TUT, TUT Beast; Tonal Smart Flex; EGYM Adaptive, Explosive, Max Out |

### 7.3 Commands, states and the load state

| Class | Commands |
|---|---|
| Motion | `ENGAGE`, `DISENGAGE`, `SET_LOAD` (concentric, eccentric, per side), `ADJUST_LOAD` (a step up or down, with the request sequence of a relative command, for a dial) |
| Mode | `SET_PROGRAMME`, `SET_MODE` (training, inhibit, setup, service, storage), `APPLY_PRESET` |
| Configuration | Guard parameters, limits, communication-loss behaviour |
| Service, Controllers, Query | As the actuator specification |

**Load state** replaces the riding state: *engaged*, *disengaged* or
*unknown*, and **unknown counts as engaged**. Every rule that refuses
something "while riding" refuses it while engaged. So a programme or a
limit is never changed under a loaded cable.

### 7.4 Guards the machine always enforces

None of these depends on a radio, a controller or anyone's algorithm:

1. **Disengage always works.** It is accepted from any slot, whatever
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
4. **No surprise load changes.** A `SET_LOAD` or `ADJUST_LOAD` while engaged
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
- **No emulation of FE-C or FTMS.** Neither has a field for a rep.

### 8.2 Mapping

| This profile | FIT `set` (225) | Health Connect `ExerciseSegment` | App exports (Hevy, Strava) |
|---|---|---|---|
| Set duration | `duration` (ms) | `endTime - startTime` | `duration_seconds` |
| Reps counted | `repetitions` | `repetitions` | reps |
| Load | `weight` (1/16 kg) | `weight` (Mass) | `weight_kg` |
| Exercise category, subtype | `category`, `category_subtype` | `segmentType` (a mapping table, coarser) | exercise title |
| Set index in the exercise | `message_index` order | `setIndex` | `set_index` |
| Set type bits | (none; every set is `active`) | (none) | warm-up, drop set, failure |
| Rest before | a `set` with `set_type` rest | a segment of type rest | (implied) |
| Display unit (declaration 19) | `weight_display_unit` | | units setting |
| Rep records, velocity, power, ROM | (none; developer fields at most) | (none) | (none) |
| (not in the profile) RPE | | `rateOfPerceivedExertion` | `rpe` |

RPE is the user's rating, entered in an app. The device never has it.

---

## 9. Questions for the owner

| # | Question | Recommendation |
|---|---|---|
| 1 | Shape. Strength as kind 6 of the Equipment Component Service with one device type `0x66` (section 1.3), or a separate Strength Training Service, with control of a machine as a further kind on a second type | **Kind 6, one type.** The configuration commands need the actuator command protocol anyway. One discovery layout, one channel per device, and control later is a feature bit, not a second channel |
| 2 | Channel period | **8 Hz (4096)**, so a rep's summary arrives before the next rep ends. Measured on the bench before it freezes |
| 3 | Exercise identity | **FIT `exercise_category` and subtype**, because a set lands in a FIT file without translation. Health Connect's segment types get a mapping table |
| 4 | Load unit | **1/16 kg, as FIT.** GATT Weight uses 0.005 kg, but no SIG characteristic is being reused here, and sets end up in FIT |
| 5 | Control: in the first build, or later | **Later.** First the report part and the configuration commands. Resistance control is built once a maker, or a community app for an open machine protocol, wants it. The community apps for the Vitruvian machines, which already speak its BLE protocol, are the likeliest first user (section 10.3) |
| 6 | Can a passive bar sensor carry the actuator mandatory core (controller table, session id, communication-loss declaration)? | **Yes**, as the brake does. It is software in the shared library, and a sensor declares *hold* and no Motion class. If a maker finds it too heavy for a coin-cell sensor, the fallback is a sensor profile with no commands at all, told nothing, whose app computes power from its own load |
| 7 | Disengage from any slot, regardless of role or authority (section 7.4, rule 1) | **Yes.** It is the safe direction, and a user under load must never be refused |
| 8 | Recent history public on request (section 4.6) | **Yes**, for the current and previous set: those pages were already broadcast in the clear |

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
  Absence of a newer work item: unconfirmed.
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
