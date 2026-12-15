# Controlled shifting (`0x67`, provisional): any lever with any gear changer (draft)

**Status (2026-12-14): first draft, for owner review. Nothing here is built,
and no device type is claimed.** The byte layouts are provisional, but every
page fits a RadiANT page. Section 13 holds the questions for the owner.

The aim: a rider pairs **any shift lever with any front or rear
derailleur**, from different makers, and they work together. Today every
wireless groupset is closed. A lever from one maker shifts only that maker's
derailleurs, and the one cross-brand product found in the research works
through a licence between two companies (section 14).

Controlled shifting is proposed as a **component kind of the *Equipment
Component Service*** of [radiant-actuator.md](radiant-actuator.md): kind 7,
*gear changer*. The draft follows the design guideline
([radiant-dual-radio.md](radiant-dual-radio.md)) in full. It reuses by
reference the actuator model (procedures, lifecycle, roles, controller
table, pairing, security) and the shared rules of
[radiant-future-components.md](radiant-future-components.md) section 2
(requirement levels, how a profile grows, encoding rules, page categories,
SEQ, measurement records, declaration records, decisions outside RadiANT).
Where this document says nothing, those apply as they stand. Facts from the
web research are listed with sources in section 14. Everything else is
design.

---

## 1. Where it fits

### 1.1 The existing Shifting profile reports, and cannot command

The ANT+ Shifting profile (`0x22`,
[device-profiles.md](device-profiles.md) section 3.20) is a **report**. The
shifting system is the channel master and only broadcasts: gears, counts,
button events, battery. A display may send it one thing, a page request.
Nothing in it asks for a gear change. So it cannot carry a lever's shift,
and this project will not add private pages to an ANT+ type to make it do
so.

It stays what it is, **beside** the new kind (section 9): a drivetrain
built from RadiANT gear changers also runs the stock `0x22` leader, so the
head units that show gears today show them unchanged. The library already
has that leader.

### 1.2 Device type, service and kind

- **One device type, `0x67`, provisional**, the next free type in the
  recommended claim range of [profile-registry.md](profile-registry.md)
  after the provisional `0x63`-`0x66`. Claimed once the fields settle.
- **Component kind 7, *gear changer*, provisional.** On BLE one instance of
  the *Equipment Component Service* per gear changer, with a `Gear Changer
  Data` characteristic. On RadiANT the common component pages: control 32,
  results 33, events 34, discovery 48-49, parameters 50-51, sessions 52,
  declarations 57.
- A **lever is a controller**, not a component. It holds a slot in the gear
  changer's controller table, in the *rider remote* role, exactly as a
  dropper remote does. It has no channel of its own.

### 1.3 The parts

| Part | What it is | In the actuator model |
|---|---|---|
| Gear changer | Anything that changes the gear: a rear derailleur, a front derailleur, an internal gear hub, a gearbox, a two-speed hub | A component. One device number, one service instance |
| Lever | Anything with buttons the rider shifts with: a brake-shift lever, a bar pod, a sprint or satellite button, a bar-end shifter | A controller, role *rider remote* |
| Primary | A gear changer that also coordinates the others of its bike (section 3.6). Optional | A component that hosts a *bike coordinator* |
| Display | A head unit or watch that shows gears, and may command a shift | An observer, or a controller with the *head unit* role |

A bike with one gear changer (a 1x drivetrain, a hub gear) needs no
primary. Neither does a bike where each lever drives one gear changer.

---

## 2. What shipping systems do, and what this draft takes from it

Every claim here has its source in section 14.

| What the research found | What this draft does |
|---|---|
| In every system looked at, the **lever sends button events and the derailleur decides**. Shimano's levers send *pressed* and *released* packets; the SRAM patent has the lever send shift signals and the gear changer decide whether to act; Zwift's controllers send button events and the game decides the gear | A lever sends **inputs** (a function, pressed or released). The gear changer maps them to shifts (section 3.3). A lever holds no gear table, no map and no state worth losing |
| The **derailleur owns the gears**: count, per-gear positions, limits, trim. Wheeltop and Archer set them per gear in an app; nobody puts them in the lever | The gear changer owns the gear table. Nothing a lever sends depends on cog spacing or speed count (section 3.1) |
| One component is the **hub**: SRAM's "primary" (usually the rear derailleur), Shimano's rear derailleur, FSA's front derailleur | An optional primary (section 3.6). Direct pairing of a lever with each gear changer also works, so the hub is not a single point of failure by design |
| SRAM's top pairing complaint: adding, removing or missing one part means **re-pairing the whole system**. It has no documented "forget" | Pairing is per slot. A lever joins or leaves alone, and removal is an explicit command (section 4) |
| Wheeltop pairs only through its app, in a strict order. Campagnolo needs a serial number from a sticker. Shimano and SRAM pair with buttons alone | Buttons alone are enough to pair and to get a working default map. An app is for changing the map |
| The one published attack (MakeShift, on Shimano Di2) **replayed recorded shifts** from 10 m, two months later. The payload was encrypted. What was missing was a counter the receiver enforced | Already answered by the actuator command protocol: a tag over a session id and a strictly increasing counter (actuator section 10.1). Nothing new is needed |
| The same paper: the unpaired default BLE passkey let a stranger pair a phone | No default credential. Bonds only inside the physical-action window (actuator section 10.2) |
| Shimano's lever, when unanswered, sends 748 packets over 1.5 s | An input has a **maximum age** (actuator section 6). A lever stops retrying when it passes, and a gear changer does not execute a stale shift |
| SRAM derailleurs sleep after about 30 s without movement and wake on motion, not on a lever press. Archer's remote cannot wake its shifter | The wake sources are declared, and the session id survives sleep (owner ruling), so the first press after a stop costs no extra exchange |
| Failure behaviour differs by maker: Shimano stops the front derailleur first and holds the last gear; SRAM can shift from a button on the derailleur; Campagnolo shipped with no way home on a flat battery | Communication loss and low battery hold the gear. A local control at the gear changer is part of the first-version set (section 6) |
| Crash protection: Shimano's motor disconnects after an impact and needs a button reset. Campagnolo's rear derailleur knocks off | The position basis becomes *unknown*, a fault is raised, and a `RECOVER` command and the local control restore it (section 6) |
| Wheeltop owners saw the gear display reversed on a head unit | Gear numbering has one definition (section 3.2) |
| Head units get gears over ANT+ Shifting from SRAM and Campagnolo. Shimano uses a private network instead, which each head unit maker supports as a special case | The stock `0x22` leader beside the new kind (section 9) |
| Front derailleurs trim by the rear gear. SRAM's patent has the rear report its position to the front | A grouped gear changer listens to the other's state page (section 3.7). No command carries it |
| Sequential, compensating and synchronised modes exist in every big system, each with its own rules and app | The algorithm stays the maker's, or a head unit's. The profile carries the shifts, the reason for each, and the guards (section 3.8) |

---

## 3. The model

### 3.1 The gear changer owns the gears

A gear changer knows how many gears it has, where each one is, where its
limits are and how far it is trimmed. A controller asks for a gear, or for
a step, or reports a button. It never sends a position, a cable pull or a
motor angle. That is what makes a lever independent of the derailleur: an
11-speed and a 13-speed derailleur take the same messages.

Setting the gear changer up (the number of sprockets, the per-gear index,
the limits) is done with **Configuration** commands, stationary, by a
configuration app. The standard parameters are in section 5.5. The
mechanical calibration procedure itself is the maker's.

Until the gear count is set, every shift is *blocked: not configured*, as
for a tire actuator without its installation limits.

### 3.2 Gear numbering

**Gears are numbered from 0, the easiest gear** (the lowest ratio), upwards.
*Harder* means +1 and *easier* means -1, on every gear changer:

| Gear changer | Gear 0 |
|---|---|
| Rear derailleur | The largest sprocket |
| Front derailleur | The smallest chainring |
| Hub gear, gearbox | Its lowest gear |

For both derailleurs, *easier* is also *inboard*. The `0x22` leader converts
to that profile's own numbering (section 9).

A gear changer may publish its **gear table**: tooth counts for a
derailleur, ratios for a hub. A head unit can then show a ratio or a
development and not only "gear 7".

### 3.3 Two ways to ask for a shift

| | **Input** | **Shift command** |
|---|---|---|
| Sent by | A lever (rider remote) | A head unit, a coordinator, a primary, a host tool. A lever that wants to may also use it |
| Says | "The *harder* control was pressed" / "released" | `SHIFT(+2)`, `SET_GEAR(7)` |
| Who decides what happens | The gear changer, by its **input map** | The sender |
| Why | A lever stays simple and the same lever works with any gear changer. Holds, multi-shift and two-lever combinations behave the same whatever the lever's brand | A decision maker says exactly what it wants |

Both are commands of the actuator command protocol: authenticated, numbered
and answered. A repeat of an input is recognised by its procedure counter
and never executed twice (actuator section 6), so a retried press cannot
shift two gears. A gap in the counters shows a missed press.

Inputs are a **new command class, *Input***, beside Motion, Mode and the
others (actuator section 8). The *rider remote* role may send it. Section
12 proposes it for every kind, so one button pod could also drive a dropper
or a lockout.

### 3.4 Input functions and actions

An input names a **function**, not a physical button. The lever's maker
decides which of its buttons is which function, and may let its own app
change that. The gear changer never needs to know how many buttons a lever
has.

| Function | Id | Meaning |
|---|---|---|
| Harder | `0x10` | A higher gear, on the gear changer this lever addresses |
| Easier | `0x11` | A lower gear |
| Front harder | `0x12` | The larger chainring |
| Front easier | `0x13` | The smaller chainring |
| Front toggle | `0x14` | The other chainring |
| Adjust | `0x15` | A modifier: while held, *harder* and *easier* trim (section 5.4) |
| Auxiliary 1-8 | `0x01`-`0x08` | A button with no shifting meaning (a hood button, a sprint button used for something else). Relayed as an event (section 9) |
| | `0xF0`-`0xFC` | Manufacturer |

| Action | Meaning |
|---|---|
| 1 Pressed | Starts a procedure |
| 2 Held | A keep-alive for that procedure, at the declared interval |
| 0 Released | Ends it |

A lever sends *pressed* and *released* as they happen. It does not decide
what a long press or a double press means. The gear changer times them, so
the behaviour is the same for every lever paired with it.

### 3.5 The default input map

A gear changer and a lever that have only been paired, with no app, behave
by this map. Every entry is a parameter, and a configuration app may change
it.

1. **Harder and easier.** A press shifts one gear at once.
2. **Hold.** A control still held after the *hold delay* shifts again at
   the *repeat interval*, up to the *maximum shifts per hold*, until
   *released* arrives or keep-alives stop for 3 intervals (the *momentary*
   rule of actuator section 9). A lost *released* therefore cannot run the
   chain across the cassette.
3. **At the limit.** A press with no gear left in that direction moves
   nothing and is counted (*blocked: at limit*).
4. **Front functions.** A front gear changer treats them as its own. Any
   other gear changer passes them to the front gear changer of its group if
   it is a primary (section 3.6), and otherwise ignores and counts them.
5. **Both together.** *Harder* and *easier* held together, from any slots,
   within the *chord window*, mean *front toggle*. This is the two-lever
   layout of SRAM eTap. It is **on by default only when** the group has a
   front gear changer and no paired lever offers a front function. While it
   is on, a single press waits for the chord window, or for its release,
   before it shifts. That wait is the cost of the layout, and a maker
   declares its latency class with the chord off.
6. **Auxiliary functions** change nothing. They become events.

### 3.6 The primary: one lever, two gear changers

A lever is paired with a gear changer. Some layouts need one lever's inputs
to reach two: the chord of rule 5, a single lever with four buttons, or a
sequential mode. Three ways exist. The draft takes the first and allows the
second:

1. **A primary forwards (recommended).** One gear changer, usually the rear
   derailleur, announces the *primary* function. It holds a *bike
   coordinator* slot on the other gear changers of its group. When its
   input map gives an input to another member, it sends that member an
   ordinary shift command. This is the architecture of SRAM, Shimano and
   FSA, and it needs nothing the actuator model does not already have. A
   primary from one maker drives a front derailleur from another, because
   the commands between them are the standard ones.
2. **Direct pairing (always allowed).** A lever may hold a slot on each
   gear changer it drives. A classic layout, right lever for the rear and
   left lever for the front, needs no primary at all. It also means a dead
   primary does not take the front derailleur with it.
3. **One frame heard by several gear changers** (not in this draft). The
   SRAM patent works this way: each gear changer hears the lever and
   decides for itself. Here it would need a lever-owned key and counter
   shared by a group, which is a change to the command protocol. It is
   worth a look only if the transport experiment shows the forwarding hop
   to be a problem.

The primary also runs the `0x22` leader for the whole drivetrain, and
reports its levers (section 9).

### 3.7 Front trim: hearing the other gear changer

A front derailleur's cage position depends on the rear gear, and a
sequential mode needs both gears. **A grouped gear changer listens to the
state page of the other members of its group**, the *direct listening* of
[radiant-future-components.md](radiant-future-components.md) section 2.13.
What it hears is reported as a measurement record with its age, and a stale
value is not used: a front derailleur that has lost the rear gear takes a
neutral trim. No command carries a gear from one changer to another.

Unlike the general case, **this binding is standard**, because two makers
must agree on it for a mixed drivetrain to trim: joining a group binds a
gear changer to the page 1 of the group's other gear changers.

### 3.8 Automatic shifting stays outside

Sequential, compensating and synchronised modes, and shifting by cadence or
gradient, are **not part of the profile** (owner ruling 2026-12-14,
decisions outside RadiANT). They run in a maker's firmware (the gear
changer's automatic mode, or a primary's) or on a head unit that sends
shift commands. The profile standardises what they need and what they
leave behind:

- the gears, the gear table and the group's state, with ages;
- a **decision reason** on every automatic shift (sequential, compensating,
  cadence, gradient, speed, protection, other, manufacturer), and a
  **command reason** a controller may attach to its own;
- the guards of section 6, which hold whoever decides. The rider wins: an
  input from a lever overrides any automation.

---

## 4. The pairing session

Pairing is the actuator's **physical-action window** (actuator section
10): a press on the gear changer opens it, and the X25519 exchange inside
it gives the lever its slot key. What follows is the part a rider sees.
The button grammar is fixed in Phase 1 with the other kinds.

**Pairing a lever, with buttons only:**

1. Hold the gear changer's button until it shows *pairing open*. The window
   is the bounded one the pairing layer already has (60 s by default).
2. Hold any control on the lever until the gear changer shows *joined*.
   Repeat for each lever, in any order.
3. Press the gear changer's button to close the window, or let it time out.

The lever gets a *rider remote* slot and the default map applies. Nothing
else is needed to ride.

**Grouping two gear changers** (a front and a rear derailleur): open the
window on one, then hold the button of the other until it shows *joined*.
The one whose window was open becomes the member, and the other its
primary, if it has that function. If neither has it, the two are grouped
for trim only (section 3.7), and each needs its own lever pairing.

**Rules, each from a lesson of section 2:**

- **Joining and leaving are per slot.** Pairing a new lever changes no
  other slot. Nothing is ever "re-paired as a system".
- **Removal is explicit**: a Controllers command from a configuration app
  removes one slot, and a long hold at the gear changer clears them all (a
  factory reset). A full table refuses a new lever with *Controllers full*.
  It never evicts one (owner ruling).
- **Pairings persist** through sleep, a flat battery and a battery swap, on
  both sides.
- **A lever may hold several pairings** (two at least: one for each gear
  changer of a classic layout).
- **No app, no serial number, no order.**
- **Feedback at every step.** A gear changer shows four states apart:
  *pairing open*, *joined*, *failed*, and *table full*. How it shows them is
  the maker's.
- **The first controller paired in a window owns the component** (owner
  ruling). For a gear changer that will often be a lever, which cannot
  configure anything. So a later windowed pairing of a configuration app
  is always accepted into the configuration role when no slot holds it.
  This is a small addition to the ownership rule and is owner question 6.
- **Open pairing** stays the maker's declared choice, as for every kind
  (owner ruling). Every shipping wireless groupset pairs by a physical
  action.

A lever describes itself when it takes its slot: which functions it
offers, and its battery (section 5.6).

---

## 5. Pages, declarations, commands

### 5.1 Channel

A gear changer is the channel master, as every component is. The period,
and how a lever's input reaches it within the latency class, follow the
actuator plan's transport experiment (Phase 0B). Section 8 states what
shifting asks of it.

### 5.2 State pages

**Page 1, gear state (M).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ. Bits 4-7 mode: 0 manual, 1 automatic, 2 transport, 3 service, 4 degraded, 5 setup, 14 manufacturer, 15 unknown |
| 2 | Current gear, uint8, from 0 (section 3.2). `0xFF` unknown, `0xFE` not available (between gears, or the position was lost) |
| 3 | Requested gear, uint8. Meaningful only when *request present* is 1 |
| 4 | Gear count, uint8 (`0xFF` unknown: not configured) |
| 5 | Bits 0-1 basis of the current gear: 0 measured, 1 estimated, 2 assumed, 3 unknown. Bit 2 moving. Bit 3 fault present. Bit 4 rider override active. Bit 5 request present. Bit 6 a hold is active. Bit 7 not configured |
| 6 | Shift count, uint8, wrapping (no sentinels): +1 at each gear change completed. An observer that missed a page still sees that a shift happened |
| 7 | Last procedure (future-components section 2.7) |

**Page 2, counters and trim (M).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ; bits 4-7 reserved |
| 2 | Trim offset, sint8, in the declared trim steps (`0x82` not supported) |
| 3 | Presses refused at the easier limit, uint8, wrapping |
| 4 | Presses refused at the harder limit, uint8, wrapping |
| 5 | Failed shifts, uint8, wrapping: started and did not reach the gear |
| 6 | Decision reason of the last automatic shift (section 3.8; `0xFF` none) |
| 7 | Source of the current gear: 0 none, 1 lever input, 2 shift command, 3 primary, 4 own automation, 5 local control, 6 protection, 14 manufacturer, 15 unknown (low nibble); high nibble reserved |

The refused and failed counts are the ones the `0x22` page 1 carries, so
the leader copies them.

**Page 3, measurement records (O)**: the format of future-components
section 2.5, for what the gear changer hears and what its automation uses.
New quantity ids, after the 18-25 the strength draft proposes:

| Id | Quantity | Type, unit |
|---|---|---|
| 26 | Gear of another gear changer of the group, heard directly | uint16: low byte the gear, high byte the gear count |
| 27 | Cadence | uint16, 0.1 rpm |

### 5.3 Declarations (page 57)

| Id | Declaration | Bytes 2-7 |
|---|---|---|
| 16 | Gear changer (M) | 2 type: 0 other, 1 rear derailleur, 2 front derailleur, 3 internal gear hub, 4 gearbox, 5 two-speed hub or crank, 6 continuously variable, `0xF0`-`0xFC` manufacturer. 3 bit 0 shifts while stationary; bit 1 shifts under full load; bit 2 has a local control; bit 3 primary function; bit 4 holds its gear with no power (0 = it may move); bits 5-7 reserved. 4 the most gears the hardware supports. 5 the most gears one command may change. 6-7 nominal time of a single shift, uint16, 1 ms |
| 17 | Wake and hold (M) | 2 wake sources: bit 0 motion, bit 1 a lever's transmission, bit 2 its own button, bit 3 always awake. 3 time awake after the last wake source, uint8, 1 s. 4 hold keep-alive interval, uint8, 10 ms. 5-7 reserved |
| 18 | Gear table entry (O) | 2 gear. 3 number of entries. 4 what the value is: 0 teeth, 1 ratio. 5-6 value: uint16, teeth, or ratio in 0.001. 7 reserved. One record per gear |
| 19 | Trim (C, with trim) | 2 steps available each way. 3-4 size of a step, uint16, 0.01 mm of cage travel (`0xFFFD` if the maker states none). 5-7 reserved |

The common position declaration (id 1) is 0: a gear changer is told apart
by its type.

Kind-specific feature bits: 16 gear table, 17 trim, 18 measurement records,
19 primary function, 20 local control, 21 recover after an impact release,
22 chord mapping, 23-31 reserved.

### 5.4 Commands

| Command | Class | Level | Meaning |
|---|---|---|---|
| `INPUT(function, action)` | Input | M | Section 3.4 |
| `SHIFT(n)` | Motion | M | Change by *n* gears, signed. Carries the request sequence of actuator section 6 |
| `SET_GEAR(g)` | Motion | M | Go to gear *g*. Safe to repeat |
| `STOP`, `CANCEL` | Motion | M | End a multi-gear shift at the next gear |
| `RECOVER` | Motion | C (bit 21) | Re-engage after an impact release, and find the position again |
| `TRIM(n)` | Mode | O (bit 17) | Move the trim offset by *n* steps. Allowed while riding, as every groupset allows it. With the *adjust* function held, *harder* and *easier* inputs do the same |
| `SET_MODE(MANUAL \| AUTO)` | Mode | O | The maker's automatic mode |
| `SET_PARAMETER` | Configuration | M | Gear count at least. Refused unless stationary |

**Every case defined** (the order of checks is that of the tire actuator,
future-components section 5.6):

| Situation | Behaviour |
|---|---|
| `SET_GEAR` or `SHIFT` to a gear outside the range | *Rejected: out of range*. Never clamped |
| An input with no gear left that way | *Blocked: at limit*, counted on page 2 |
| More gears than one command may change | *Rejected: out of range* |
| Gear count not set | *Blocked: not configured* |
| Already in the gear asked for | *Completed*, basis *already there* |
| A new shift while one is running | The old procedure ends *superseded* at the gear it has reached, and the new one starts from there |
| An input older than its maximum age | *Expired*. Not executed |
| The mechanism refuses to protect itself (a combination the maker locks out, temperature) | *Blocked: protection*, with an event |
| Position lost (impact release, power loss on a mechanism that may move) | *Blocked: position unknown* for shifts; `RECOVER` and the local control are obeyed |
| A derailleur asked to shift while the chain is not moving | The cage moves and the procedure is *completed*, basis *assumed* or *estimated*: a derailleur does not know the chain has followed. A gear changer that does know reports *measured* |

### 5.5 Parameters

Standard ids from Phase 1: gear count; teeth or ratio per gear; trim
offset; hold delay; repeat interval; maximum shifts per hold; chord window
and chord enable; the input map (one entry per function: what it does, and
on which member of the group); low-battery threshold. Per-gear index
positions and limit positions are manufacturer parameters in v1, promoted
once two makers have exposed them (future-components section 2.1, rule 3).

### 5.6 What a lever says about itself

A lever is a controller, so it has no discovery pages. It describes itself
in the parameters of `Request Control`, the first command of every
session:

| Field | Meaning |
|---|---|
| Functions offered | A bitmask over the functions of section 3.4 |
| Side | Left, right, centre, not stated |
| Battery | Level in % and a status (ok, low, critical), as page 82 gives them |
| Maker and model | As pages 80 and 81 give them |

The gear changer keeps this per slot and shows it in its controller table
(page 52) and, for a primary, in the `0x22` leader's component pages. So a
head unit shows a lever's low battery before it stops, without the lever
running a channel for it. A coin cell gives little warning, so the status
matters more than the percentage.

---

## 6. Failure behaviour and guards

The gear changer enforces these itself, whoever commands it.

1. **Communication loss: hold the gear.** Nothing moves when levers go
   quiet. Only a hold in progress ends (section 3.5, rule 2).
2. **Low battery: hold the gear.** Below the threshold new shifts are
   *blocked: battery*. A maker may declare a last shift to a chosen gear
   before that point. The gear is never lost because power went.
3. **A local control** (first-version set): a button on the gear changer
   shifts it with no lever, no app and no radio. SRAM's rear derailleur
   is reported to do this from its pairing button. The grammar is the
   maker's. It is what
   gets a rider home with a dead lever, a jammed band or a lost pairing.
4. **Impact release.** A gear changer that disengages its motor on impact
   raises a fault, reports the basis *unknown*, and refuses shifts until
   `RECOVER` or the local control re-engages it.
5. **Every shift is bounded**: by the most gears one command may change,
   and by the hold rule. There is no "keep shifting until told to stop".
6. **The rider wins.** A lever's input overrides automation, a coordinator
   and a head unit (actuator section 8).
7. **A stale group gear is not used** for trim or automation (section 3.7).
8. **Protection is reported, never silent.** A refused shift has a result
   and an event, so a head unit can say why nothing happened.

---

## 7. Security

Nothing here is new. The actuator command protocol applies as it stands:

- **Replay** is what broke the one system that was attacked. A tag over the
  session id and a strictly increasing counter rejects a recorded shift,
  including one recorded in an earlier session (actuator section 10.1).
- **Another rider's lever** has no slot, so its inputs fail the tag. In a
  bunch of riders this is the property that matters most.
- **Jamming** cannot be prevented by a protocol. The answer is rule 1 and
  rule 3 of section 6: the gear holds, and the local control works.
- **Gear state is public**, as all telemetry is. The paper notes that a
  readable gear helps an attacker time a replay. With replays rejected,
  that leaves nothing to time.
- **A front derailleur acts on a rear gear it has not verified** (section
  3.7). Verifying it is optional (owner ruling). A forged rear gear costs a
  wrong trim, not a shift.

---

## 8. Latency, power and the transport

Shifting adds no new transport. It is one more user of the remote link that
Phase 0B of the actuator plan chooses for the dropper.

- **Latency class B (50 ms) is the expected declaration**, with C allowed.
  No source gives a measured radio latency for a shipping groupset. The
  SRAM patent's scheme (the gear changer listens 5 ms in every 50 ms and
  the lever repeats for 100 ms) bounds its own link at about 50 ms. The
  mechanical shift that follows takes 100 ms or more. Class A is not
  needed.
- **The lever is a coin-cell device** with a life measured in years (one to
  four in the products found). It transmits only when pressed, in short
  frames, and stops at the input's maximum age.
- **The gear changer listens all the time it is awake.** That is its main
  radio cost, and it is why shipping derailleurs sleep. The wake sources
  and the awake time are declared (section 5.3).
- **Many systems side by side.** A start line has a hundred drivetrains in
  radio range. The SRAM patent has the lever listen first and add jitter to
  its repeats. Phase 0B should run its remote test with several pairs on
  the bench at once, and record the result.
- **A primary's forwarding hop** adds to a front shift, which is the slow
  shift anyway. It is measured once and recorded, not tuned.

---

## 9. The stock Shifting profile beside it

A drivetrain's **primary**, or a lone gear changer, runs the `0x22` leader
of [device-profiles.md](device-profiles.md) section 3.20 on its own device
number, as a tire actuator may run the stock tire pressure profile:

| `0x22` | Filled from |
|---|---|
| Page 1 gears and totals | The gear state of each gear changer, converted to that profile's numbering |
| Page 1 invalid and failed counts | Page 2 of each gear changer |
| Page 2 events, function sets 1-8 | *Auxiliary 1-8* inputs. This is how a hood button turns a head unit's page, as it does on today's groupsets |
| Page 4 trim | The trim offset |
| Pages 78, 79, 82 per component | Each gear changer, and each lever from its `Request Control` data |

The kind's own pages are authoritative. A head unit that knows only `0x22`
loses nothing it has today.

## 10. BLE binding

One *Equipment Component Service* instance per gear changer, kind 7.
`Gear Changer Data` carries page 1's fields always and the others behind
flags. The Control Point carries the same opcodes, `INPUT` included, on a
bonded link, with no application tag (guideline section 4.1). A phone
reaches class C or D, so it configures and does not shift in anger. Whether
a lever uses BLE at all is the Phase 0B decision on which links a remote
supports.

## 11. What a first device must have, and the reference devices

| | Level | Gear changer |
|---|---|---|
| Live data | **M** | Pages 1 and 2 |
| | **O** | Measurement records; gear table |
| Control | **M** | `INPUT` with the default map, `SHIFT`, `SET_GEAR`, `STOP`, gear count |
| | **O** | `TRIM`, automatic mode, the input map as parameters, the chord |
| | **C** | `RECOVER` (with an impact release); the primary function (to forward) |
| Declarations | **M** | Gear changer, wake and hold |
| Guards | **M** | Section 6, with a local control on a battery-powered gear changer |
| Common | **M** | Fault, battery, discovery, authenticated control, the controller table |

A **lever** must: pair in a window, keep its counter across a battery swap
(actuator section 6), send *pressed*, *held* and *released* for the
functions it offers, describe itself in `Request Control`, and stop
retrying at the maximum age.

Simulated reference devices, each on both radios, with scenario traces as
in future-components section 6:

| # | Device | What it exercises |
|---|---|---|
| 1 | Two-button lever | Inputs, holds, a lost release, a retried press, a battery swap |
| 2 | One-button lever, left and right | The chord |
| 3 | Rear derailleur with the primary function | The default map, multi-shift, limits, forwarding, the `0x22` leader |
| 4 | Front derailleur from "another maker" | A member driven by standard commands; trim from a heard rear gear; a stale rear gear |
| 5 | Hub gear | Shifts while stationary, a ratio table, no group |

**Acceptance criterion:** any lever of 1-2 paired with any gear changer of
3-5, by the button procedure of section 4 alone, shifts it; and the RadiANT
and BLE implementations produce identical outcomes for every trace.

---

## 12. What the common model gains

1. **An *Input* command class**: a controller reports a function pressed,
   held or released, and the component maps it. Proposed for every kind, so
   one pod serves a dropper (function *primary*: release), a lockout and a
   tire step. Generic function ids would be allocated with the kinds'.
2. **A controller describes itself** in `Request Control` (functions, side,
   battery, maker), and the component shows it in its controller table.
3. **A coordinator hosted in a component** (the primary), holding slots on
   other components. Until now the coordinator lived in the dongle and the
   host tool only.
4. **A standard group binding for direct listening** (section 3.7), where
   the general rule leaves the binding to the maker.
5. **A local control** as a declared capability, and *blocked: at limit*,
   *blocked: protection* and *blocked: position unknown* as reasons.
6. **Kinds whose main command is relative.** The actuator specification
   says commands are absolute first. A lever does not know the gear, so
   here the relative input comes first, made safe by the procedure counter.
7. **An owner without the configuration role** (section 4): a later
   windowed configuration app takes the empty configuration role.

## 13. Questions for the owner

| # | Question | Recommendation |
|---|---|---|
| 1 | Shape: controlled shifting as kind 7 *gear changer* on one type `0x67`, with the stock Shifting `0x22` kept beside it for display | **Yes.** `0x22` cannot carry a command, and the actuator model already has the pairing, the replay protection and the roles |
| 2 | What a lever sends: inputs (function, pressed or released) mapped by the gear changer, with shift commands for head units and coordinators | **Inputs for levers.** It is what every shipping system does, and it keeps the lever free of state |
| 3 | The *Input* class for every kind, so one button pod works with a dropper or a lockout too | **Yes**, added to the actuator specification at Phase 1 |
| 4 | One lever, two gear changers: an optional primary that forwards, with direct pairing always allowed (section 3.6) | **As drafted.** The shared frame is looked at only if the bench shows the hop to be a problem |
| 5 | The default map, the chord included (section 3.5) | **As drafted**, the chord on only when no lever offers a front function |
| 6 | A lever is often the first thing paired, and the first paired owns the component. May a later windowed configuration app take the configuration role when no slot holds it? | **Yes.** Otherwise a rider who paired a lever first could never configure the derailleur |
| 7 | A local control on the gear changer: mandatory, or the maker's choice | **Mandatory on a battery-powered gear changer.** It is the only answer to jamming, a dead lever and a lost pairing |
| 8 | Gear numbering from 0 at the easiest gear | **Yes** |
| 9 | Latency: class B expected, no gate beyond the dropper's, and one bench run with several pairs side by side | **Yes**, in the spirit of "not overengineered" |
| 10 | When: a phase of the actuator plan after Phase 0B, built as the five simulated devices, or a plan of its own | **A phase of the actuator plan.** It shares the transport, the command protocol and the remote |

---

## 14. Research basis (Sonnet web research, 2026-12-14)

**Fact** means a source was read. **Search result** marks a fact seen only
in a search summary, because the page refused the fetch (most of Shimano's
and SRAM's own support pages did). **Not found** is listed, so nobody
searches again. Nothing here comes from any product's firmware. The radio
facts are from a patent and a published academic paper.

Who decides, and who owns the gears:

- Fact: the SRAM wireless patent has the lever's control unit send shift
  signals (upshift from the right lever, downshift from the left, a front
  shift when both are pressed, trim with a modifier), and the gear
  changer's control unit decide whether to act. It ignores a shift at its
  travel limit and uses count values to catch a missed press. The rear gear
  changer may report its position to the front one for trim.
  <https://patents.google.com/patent/US8909424>
- Fact: the MakeShift paper observed that a Shimano lever sends at least
  three packets a press, two *pressed* and one *released*, each acknowledged
  by the rear derailleur. The rear derailleur is the hub and also speaks
  BLE to the app and ANT to the head unit. The front derailleur is wired to
  it. <https://www.usenix.org/system/files/woot24-motallebighomi.pdf>
- Fact: FSA K-Force WE links its levers by ANT to the front derailleur,
  which is the "brain", wired to the rear.
  <https://cyclingweekly.com/news/product-news/fsa-k-force-we-drivechain-183743>,
  <https://www.bikeradar.com/news/fsa-introduces-complete-electronic-drivetrain-with-the-k-force-we>
- Fact: Wheeltop EDS sets its rear derailleur to 7-14 speeds in an app,
  with per-gear indexing.
  <https://road.cc/content/review/wheeltop-eds-tx-wireless-shiftersderailleurs-309591>.
  The Archer D1x pulls the cable of any mechanical derailleur and stores
  the gear count and per-gear positions set in its app.
  <https://bikerumor.com/2020/03/24/review-archer-d1x-the-electronic-shifting-you-didnt-know-you-needed-but-honestly-might/>
- Fact: SRAM AXS offers sequential and compensating modes, a multishift
  limited to 1, 2, 3 or the full range, and button remapping, all in its
  app. <https://sram.com/en/life/stories/10_Things_You_Might_Not_Know_About_eTap_AXS>;
  mode details from <https://support.sram.com/hc/en-us/articles/6030729480347>
  (search result). Shimano offers manual, semi-synchronised and
  synchronised modes with an editable map.
  <https://bike.shimano.com/en-NA/technologies/details/shimano-synchronized-shift.html>
- Fact: public descriptions of Zwift's controllers show button press and
  release events sent to the game, which changes the trainer's gear.
  <https://github.com/jat255/zwift_click_handling>
- Not found: where SRAM or Shimano store the modes and the map (the lever
  holding none is an inference), and any measured radio latency.
- Inference: the gear changer owns the gear table; the lever sends inputs.

Pairing:

- Fact: SRAM AXS has one primary component, usually the rear derailleur.
  Hold its button until a slow green blink, hold each other component's
  button until a fast blink, then press the primary's button or wait 30 s.
  When a component is added, removed or left out, the whole procedure is
  repeated for all components.
  <https://www.sram.com/en/learn/mountain/how-to-guides/axs-pairing-guide>,
  <https://www.sram.com/en/learn/axs-digital-troubleshooting>
- Fact: the earlier SRAM patent pairs each lever with each gear changer
  (four pairings for two of each), and a new pairing of the same device
  type overwrites the old one. <https://patents.google.com/patent/US8909424>
- Fact: Shimano 12-speed pairs by scanning a QR code on the lever in its
  app, with the app connected to the rear derailleur, or with no app.
  Paper as above. Third-party recipe for the button method, with up to four
  levers and a window of about 30 s:
  <https://bettershifting.com/installation-guide/pair-12-speed-wireless-di2-shifters/>
- Fact: FSA binds one lever at a time: a 3 s hold on the derailleur, the
  lever's recessed switch, then a 6 s hold to bind.
  <https://www.parktool.com/en-us/blog/repair-help/fsa-k-force-we-shifter-pairing>
- Fact: a reviewer re-pairing Campagnolo Super Record Wireless needed the
  groupset serial number from a sticker on the rear derailleur.
  <https://www.cyclingnews.com/reviews/campagnolo-super-record-wr-review-testing-the-worlds-most-expensive-groupset>
- Search result: Wheeltop pairs through its app in a strict order with a
  10 s timeout (an FCC user-manual snippet).
- Fact: Pinion Smart.Shift pairs by a 3 s trigger hold with a 2 min window.
  <https://service.pinion.eu/en/support/solutions/articles/36000505964-pinion-smart-shift-app>
- Not found: a documented way to remove one paired part from an AXS system
  (users describe battery-pull resets), and the most levers an AXS
  derailleur accepts.

Radio, power and latency:

- Fact: the SRAM patent describes gear changers that sleep until a
  vibration sensor wakes them and sleep again after about 30 s without
  motion; while awake they listen about 5 ms in every 50 ms; the lever
  repeats short bursts for about 100 ms so one lands in a listening window;
  and the lever listens first and lengthens and jitters its repeats on a
  busy band. <https://patents.google.com/patent/US8909424>
- Fact: SRAM says AXS parts sleep after about 30 s without movement and
  wake when the bike moves. Derailleur batteries last 20-60 ride hours and
  lever coin cells one to two years.
  <https://www.sram.com/en/learn/axs-digital-troubleshooting>
- Fact: the MakeShift paper measured Shimano's shifting link as a
  proprietary 2 Mbps protocol on one fixed frequency with no hopping,
  packets of about 112 µs, and a burst of 748 packets over 1.5 s when a
  press is not acknowledged. Paper as above.
- Fact: Shimano levers use CR1632 cells with a stated life of years.
  <https://bike.shimano.com/en-EU/product/component/shimano105-r7100-di2/ST-R7170-R.html>.
  Users report little warning before they stop:
  <https://www.trainerroad.com/forum/t/di2-12-speed-shifter-batteries/101654>
- Fact: the Archer remote cannot wake its shifter unit (reviews as above).
  A user reports minute-long wake delays on a wireless Di2 group:
  <https://singletrackworld.com/forum/bike-forum/grx-xt-di2-issue/>
- Fact: a full sweep of the cassette is reported at 3.6 s on Campagnolo
  Super Record Wireless, against 1.9 s claimed for its successor.
  <https://www.bikeradar.com/features/opinion/oscar-huckle-campagnolo-super-record-wireless-necessary>
- Not found: any measured lever-to-derailleur radio latency. Figures such
  as "under 2 ms" appear on retail pages with no method.

Security:

- Fact: MakeShift (USENIX WOOT 2024) recorded one upshift and one downshift
  and replayed them at up to 10 m, two months later and after 400 real
  shifts. The payload looked encrypted and could not be forged; no counter
  or timestamp was enforced. A tone at the link's frequency within about
  1 m disabled shifting. The gear was readable from the ANT side. The
  dealer-default BLE passkey let anyone with access pair a phone. The
  authors recommend rolling codes. Shimano shipped a firmware update in
  August 2024. <https://www.usenix.org/conference/woot24/presentation/motallebighomi>,
  <https://www.cyclingweekly.com/news/your-shimano-gears-can-be-hacked-but-theres-a-fix-coming>
- Fact: SRAM states that a new encryption code is generated at each
  pairing. <https://cyclingweekly.com/news/product-news/is-sram-rival-about-to-go-wireless-489596>
- Not found: any published analysis of the SRAM link, any report of one
  rider's lever shifting another's bike, or any other attack.

Failure behaviour:

- Search result: on low battery Shimano stops the front derailleur first,
  then the rear, and a drained system stays in its last gear. Its rear
  derailleur motor disconnects after an impact and is restored by a button
  hold. Its wireless levers cannot be updated over the air.
  <https://si.shimano.com/en/pdfs/um/3GK0A/UM-3GK0A-004-ENG.pdf>,
  <https://bike.shimano.com/en-US/e-tube/project/formobile/faq.html>
- Fact: SRAM's derailleur LED shows green above 25 %, red below, flashing
  red below 10 %. A shift refused to protect the derailleur (temperature,
  a locked-out combination) blinks red and green. A "Recovery Required"
  procedure exists for a failed update.
  <https://www.sram.com/en/learn/axs-digital-troubleshooting>
- Fact: all AXS parts share one battery type, so a rider can move one from
  the dropper to the derailleur.
  <https://www.bikeradar.com/features/tech/what-to-do-if-you-lose-battery-power-to-your-electronic-components>.
  Search result: the AXS rear derailleur's own button shifts it.
- Fact: Campagnolo Super Record Wireless stays in its gear on a flat
  battery, with a "ride home" function only promised at launch. Its two
  derailleur batteries are not interchangeable.
  <https://www.bikeradar.com/news/campagnolo-super-record-wireless-groupset>
- Fact: Wheeltop owners reported the gear display reversed on a head unit,
  and repeated recalibration (road.cc review as above).

Cross-brand and open standards:

- Fact: no third-party device was found that shifts an AXS or a Di2
  derailleur. SRAM's first-generation 11-speed derailleurs accept newer
  AXS levers; its 12-speed derailleurs do not accept 11-speed parts.
  <https://velo.outsideonline.com/road/road-racing/sram-introduces-backward-compatibility-for-11-speed-etap-users/>
- Fact: the one cross-brand link is licensed. Classified's hub takes shift
  commands from Shimano Di2 levers as a Shimano partner, after a firmware
  update and app steps on both sides, without synchronised shifting.
  Classified says SRAM levers cannot connect.
  <https://www.bikeradar.com/news/classified-announces-shimano-di2-integration>,
  <https://support.classified-cycling.cc/hc/en-us/articles/14361163331997-Is-it-possible-to-connect-the-Classified-Powershift-system-with-my-original-shifters>
- Fact: the ANT+ Shifting profile is a status profile for displays. This
  project's reading of Rev 2 is [device-profiles.md](device-profiles.md)
  section 3.20: the leader only broadcasts. SRAM and Campagnolo are
  reported to use it (search results). <https://thisisant.developer.garmin.com/pages/developer/resources/tech-bulletin/ant-shifting-2-profile-now-available-to-ant-members/index.html>.
  Shimano sends gears on a private ANT network instead, which head units
  support as a special case, and assigns its spare lever buttons to head
  unit actions.
  <https://www.cyclingweekly.com/cycling-weekly/new-dura-ace-lets-wirelessly-control-garmin-shifters-307634>
- Fact: the Bluetooth SIG lists no shifting service
  ([radiant-future-components.md](radiant-future-components.md) section
  11). CiA 454 covers energy and display on light electric vehicles, not
  shifting. <https://www.can-cia.org/can-knowledge/cia-454-series-canopen-application-profile-for-energy-management-systems>
- Fact: do-it-yourself servo derailleurs find each gear's angle by hand and
  store it per sprocket, keep the servo powered to hold position, and need
  a reset when the position is lost.
  <https://spectrum.ieee.org/diy-electronic-bicycle-derailleur>
- Not found: any UCI rule on wireless or electronic shifting as such.
- Inference: an open lever-to-derailleur protocol does not exist today.
  Cross-brand shifting has only ever been done by licence.
