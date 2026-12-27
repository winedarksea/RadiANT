# Controlled shifting (`0x67`, provisional): any lever with any gear changer

**Status (2026-12-18): v1 bytes frozen at Phase 1 of the Equipment
Component Service plan, for the owner's desk review. The device type is a
provisional claim in the registry.** Built: the gear changer on both radios,
with simulated rear, front and hub devices in `apps/equipment`
(`shifting_*.conf`), and levers in `apps/remote`. Not built: *undo* while
*joined* shows, and the *joined* light
([radiant-dual-radio.md](radiant-dual-radio.md) section 5.5). Pages 1-3,
declarations 16-19, the command bytes and the input-map timing defaults
have their final v1 layouts (sections 5.2-5.5 and 10), and section 15
lists every choice the freeze made where the draft was open. Reference
vectors are in `tests/vectors/ecomp/shifting.json`. The owner's rulings
are folded in (section 13), and so is an interoperability review.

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
built from RadiANT gear changers may also run the stock `0x22` leader, so
the head units that show gears today show them unchanged. Running it is the
maker's choice (owner ruling 2026-12-14). The library already has that
leader.

### 1.2 Device type, service and kind

- **One device type, `0x67`, provisional**, the next free type in the
  recommended claim range of [profile-registry.md](profile-registry.md)
  after the provisional `0x63`-`0x66`. Claimed once the fields settle.
- **Component kind 7, *gear changer*.** On BLE one instance of
  the *Equipment Component Service* per gear changer, with a `Gear Changer
  Data` characteristic. On RadiANT the common component pages: component command
  32, procedure status 33, component event 34, Input one frame 35,
  component discovery 48-49, parameter descriptor and value 50-51,
  sessions 52, declarations 57.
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
| Failure behaviour differs by maker: Shimano stops the front derailleur first and holds the last gear; SRAM can shift from a button on the derailleur; Campagnolo shipped with no way home on a flat battery | Communication loss and low battery hold the gear. A local control at the gear changer is the maker's choice, and is declared (section 6) |
| Crash protection: Shimano's motor disconnects after an impact and needs a button reset. Campagnolo's rear derailleur knocks off | The position basis becomes *unknown*, a fault is raised, and a `RECOVER` command, or a local control where one is fitted, restores it (section 6) |
| Wheeltop owners saw the gear display reversed on a head unit | Gear numbering has one definition (section 3.2) |
| Head units get gears over ANT+ Shifting from SRAM and Campagnolo. Shimano uses a private network instead, which each head unit maker supports as a special case | The stock `0x22` leader may run beside the new kind (section 9) |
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

It does not make the parts fit. Whether a derailleur suits the cassette, the
chain and the frame is a mechanical question that pairing cannot answer. And
a lever or derailleur with its maker's own protocol needs firmware that
speaks this one, or an adapter.

Setting the gear changer up (the number of sprockets, the per-gear index,
the limits) is done with **Configuration** commands, stationary, by a
configuration app. **Activity state** is the common one (actuator section
12.9): a gear changer declares its sources in common declaration 2 (its own
motion sensing, a bound speed sensor). With none, it is *unknown*, which
counts as active, except for the hold (common parameter 5, 60 s by
default) after the confirmation action at the gear changer or the action
that opens a pairing window, which confirms *stationary*. So a gear
changer with no source is configured right after a local action, never
while it might be ridden. The standard parameters are in section 5.5. The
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

**A display shows the gear plus one.** Riders count gears from 1 at the
easiest gear, on head units, in training software and on hub gears
(section 14). The value on the air starts at 0, as `0x22` does, and keeps
the top of the range for *unknown* and *not available* (owner ruling
2026-12-14).

**The gear count may be set below the current gear.** The gear changer stays
where it is and reports that gear. A step towards the range then runs as asked,
even if it ends still above the range; a step further away is refused as at the
limit. `TOGGLE` from a target above the range goes to gear 0, because such a gear
counts as the harder of the two. As always it is the target that decides, not the
gear passed on the way.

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
shift two gears. A missed press shows as a gap in the
press ids of its control (section 3.4). A gap in the counters proves
nothing, because a lever reserves them in blocks.

Inputs are a **new command class, *Input***, beside Motion, Mode and the
others (actuator section 8). The *rider remote* role may send it. **It is a
class of every kind** (owner ruling 2026-12-14), so one button pod also
drives a dropper or a lockout. Each kind with a rider action gets a small
default map at Phase 1.

### 3.4 Input functions and actions

An input names a **control** and its **function**.

- The **control id** is the number of one physical button on that lever. It
  is fixed by the lever's maker and never changes. It lets a gear changer
  tell two buttons apart even when both carry the same function, so any
  odd combination of hardware can still be assigned (section 3.5).
- The **function** is what the lever's maker suggests the button is for. A
  maker may let its own app change that. A button with no suggestion sends
  *unassigned*.

| Function | Id | Meaning |
|---|---|---|
| Unassigned | `0x00` | The maker suggests nothing. The input map decides (section 3.5) |
| Harder | `0x10` | A higher gear, on the gear changer this lever addresses |
| Easier | `0x11` | A lower gear |
| Front harder | `0x12` | The larger chainring |
| Front easier | `0x13` | The smaller chainring |
| Front toggle | `0x14` | The other chainring |
| Adjust | `0x15` | A modifier: while held, *harder* and *easier* trim (section 5.4) |
| Auxiliary 1-8 | `0x01`-`0x08` | A button with no shifting meaning of its own (a hood button, a sprint button). Relayed as an event (section 9) unless the input map gives it an action |
| | `0xF0`-`0xFC` | Manufacturer |

| Action | Meaning |
|---|---|
| 1 Pressed | Starts a procedure |
| 2 Held | A keep-alive for that procedure, at the declared interval |
| 0 Released | Ends it |

A lever sends *pressed* and *released* as they happen. It does not decide
what a long press or a double press means (owner ruling 2026-12-14). The
gear changer times them, so the behaviour is the same for every lever
paired with it, and a lever needs no settings of its own. Standards that
put the timing in the switch leave it to each maker (section 14).

**One press is one gesture, however its messages arrive.** Messages are
lost, repeated and delayed. None of that may produce a shift the rider did
not ask for, or lose one the rider did.

1. **A gesture is one press of one control.** Its identity is the slot,
   the session, the control id and a **press id**: a number the lever
   raises by one at every press of that control. *Held* and *released*
   carry the press id of the press they belong to. Each message is its own
   command with its own counter, and a retry keeps that counter. On BLE
   each carries a request sequence, as every relative command does.
2. **Only a fresh *pressed* starts a gesture.** A fresh *held* with the
   same press id renews it. A *released* ends that gesture and no other.
3. **A hold with no gesture is ignored**, and so are a late *released* and
   a repeat of any of them. They are answered and counted. They move
   nothing and renew nothing. So a lever sends no *held* until its
   *pressed* has been answered.
4. **A new press on a control ends any gesture still open on it.** A
   change of session ends every gesture. The new press may be known only
   from its *released* (rule 5): that ends the older gesture too
   (coordinator's correction 2026-12-26, actuator section 16.2).
5. **A press that was lost while its release arrived is still one tap.**
   The counter only goes up, so once a *released* is accepted, a late retry
   of its *pressed* is refused. So *released* also carries the age of its
   press. A *released* for a press never seen, with that age inside the
   maximum age, counts as one short press: one step, never a hold. A press
   id acts once only. This rule is tried against ordered delivery in the
   Phase 2 traces. The press id is 8 bits and wraps, and section 5.4 gives
   the window that says which ids are used, kept per slot and control
   until the session changes. The one-frame RadiANT form carries only 2 bits
   of the id. There, with no matching press open, a *released* with the
   newest press's bits is that press's own, late, and moves nothing. So a
   tap whose *pressed* was lost right after exactly 3 presses (or 7, 11,
   ...) not accepted either is lost, and so is, in one of four alignments,
   the first tap whose *pressed* was lost after a lever restarted within
   the session (coordinator's correction 2026-12-26, actuator section 14.4).
   The lever shows such a tap as unconfirmed (proposed, actuator section
   14.4.1).
   **A press that was seen but never ran is one tap as well**
   (coordinator's correction 2026-12-26): a control with a long press or
   double press entry waits, and if its keep-alives are lost for 3
   intervals its gesture ends with nothing run. Its *released* then counts
   as for a press never seen, once, in every form of the message; not after
   a stop, a lock, a fault, a change of mode, a rider override or a
   battery level that ends motion came in between (actuator section 16.2;
   the override that the press starts itself does not count). The one short
   press of this rule is the press entry's action, or the default action
   when the control has no press entry, as for a press that was heard
   (section 3.5; coordinator's correction 2026-12-26).
   **From the long press time on, such a *released* runs nothing** (owner
   decision 2026-12-26) when a long press entry applies to its control: the
   gear changer can no longer tell a long press from a short one. That holds
   for a press never seen and for one that was seen but never ran, when the
   age in the *released* is the long press time or more. The answer is
   *expired*, so the lever can show that the press failed, and the rider
   presses again. The press id is used: no later message of that press runs
   anything. With a younger age, or with no long press entry, it is the one
   short press as above. An entry whose action is *nothing* is a long press
   entry too. A short press that stops the motion is the exception: it runs,
   inside the maximum age. A press whose gesture is still open is timed by
   the gear changer (section 3.5). The one-frame RadiANT form rounds
   the age up to the next 100 ms, so with a long press time of 500 ms it
   runs nothing from just over 400 ms.
6. **Order.** Outside a chord, inputs from different controls are taken in
   the order they arrive. A tie goes to the lower slot, then the lower
   control id. Two *harder* presses from two controls are two taps. A new
   tap on a gear changer ends any hold-repeat running on it, and a late
   keep-alive cannot start it again.
7. **A restart is not a sleep.** A kept session does not make a sleeping
   radio hear a press. A gear changer declares whether a lever's
   transmission wakes it, whether the press that woke it is acted on, and
   how often it beacons in standby, which says how long a lever keeps a
   press alive (sections 5.3 and 8). **The first press made after a
   restart goes at once** (owner ruling 2026-12-19): a press made once the
   lever has heard the new session opens the control session, so it never
   waits for `Request Control`. **A press whose fate is unknown is not sent
   again** (owner ruling 23, 2026-12-19, replacing the resend of the same
   day). A *pressed* or *released* the lever's radio sent just before it
   heard the new id, never answered, may have run before the restart with
   its answer lost: it fails with *restart* like every procedure of the old
   session (actuator section 9), and the rider presses again. Its
   *released*, if the lever is let go after the new id, is not sent
   either, since in the new session it would count as a short press (rule
   5). A press known not to have run may still go within its age: one the
   radio never took is made again under the new id as a new press, and an
   `INPUT` command refused *stale session* under another id is resent as
   any such command is (actuator section 6). In the owner's words: losing
   the tap is fine, since pressing again is easy, and a double shift would
   be more annoying and surprising than a second tap.
   **So the first press after a cold restart the lever did not hear of is
   lost, and brings the new session** (2026-12-23): a RadiANT input carries
   no session byte, so the gear changer cannot say that it is of an old
   session. The lever has no answer after 400 ms, asks for page 48 with
   page 70 and keeps its link open until it comes (actuator section 14.4).
   In simulation that took 0.7 s from the press at an awake gear changer
   and 1.5 s at one in standby, at worst. A press made after that shifts,
   once; one made before it is lost as well.
   **The same holds for an answer lost on a BLE link** (owner ruling 28,
   2026-12-19). A BLE lever has one Control Point write outstanding, and
   the response names the opcode, not the write. An `INPUT` with no
   response within the lever's retry time (300 ms in `apps/remote`) is a
   miss: it is not written again, and the lever goes on with its next
   input at once. A *pressed* missed sends no *held* after it (rule 3);
   its *released* still goes on that link, where its press id ends that
   press, or makes the one tap if the *pressed* never arrived (rule 5).
   One miss is no reason to end the link, since a loss in crowded air is
   expected; **two misses in a row end it**, and the lever makes it again.
   Any response clears the count, and so does a new link. A late response
   comes in the order of the writes and is set aside, never taken for the
   next input's; while that next input is still unanswered a late answer
   leaves the count as it is, because it could be either one's. So a
   response lost outright, never sent, costs the link at the next write's
   miss. A link that ends drops the unanswered `INPUT` written on it and
   every *released* whose *pressed* was written on it.

### 3.5 The input map

The gear changer turns inputs into actions with its **input map**. The map
is a table of standard parameters, so any configuration app can change it
on any gear changer, and a lever with no app of its own is still fully
remappable (owner ruling 2026-12-14). One entry reads:

**(lever, control, pattern) → action**

| Part | Values |
|---|---|
| Lever | One controller slot, or *any* |
| Control | One control id of that lever, or every control that suggests a given function (section 3.4) |
| Pattern | *Press*; *long press*; *double press*; *chord* with a second control |
| Action | Shift by *n* gears, signed; go to gear *g*; front toggle; trim by *n* steps; change mode; nothing (an event only); manufacturer. Each on this gear changer or on a named member of its group (section 3.6) |

Rules of the map:

- **The most exact entry wins**: one lever's control id, then one lever's
  function, then a function from *any* lever. So two identical one-button
  pods can do opposite things, and two identical two-button levers can be
  set up with the left one on the front derailleur and the right one on
  the rear.
- **Assignments are kept.** A lever that joins, sleeps or leaves changes
  no other entry. A layout changes only by an explicit setup action.
- **Auxiliary controls keep their meaning** unless the rider gives one an
  action.
- **Toggle needs two positions.** A toggle is accepted only on a gear
  changer with two gears.
- **A press acts at once** when its function has no other pattern. A
  function that also has a long press, a double press or a chord entry
  cannot act until the pattern is decided: at the release, or when the
  *long press time*, the *double press window* or the *chord window* runs
  out. That wait is the price of the pattern, and the rider chooses it.
  The *long press time* runs from the *pressed*, which can come up to a
  standby beacon late. So a *released* that comes before its end still makes
  a long press if its press age is the *long press time* or more and the
  control was heard down just before it (actuator section 16.2).
- **Hold-repeat** (default rule 2) belongs to a *press* entry. A function
  with a *long press* entry has no hold-repeat.
- **No entry, no action.** The input is counted and becomes an event.
- **What is mandatory.** The table format is the same for every gear
  changer. A gear changer must implement the default map below. Taking
  more entries is optional: feature bit 23 says it does, and it declares
  how many entries it holds.

**The default map.** A gear changer and a lever that have only been
paired, with no app, behave by this map (owner ruling 2026-12-14). No
pattern that delays a press is on by default, except the chord under the
condition of rule 5.

1. **Harder and easier.** A press shifts one gear at once, on the gear
   changer the lever is paired with, front or rear. A control that sends
   *unassigned* takes its lever's declared side: left is *easier*, right is
   *harder*. With no side it has no assignment, and the gear changer shows
   that (section 4).
2. **Hold.** A control still held after the *hold delay* shifts again at
   the *repeat interval*, up to the *maximum shifts per hold*. **Each
   repeat needs a *held* message that arrived after the step before it
   began.** One message is never spent twice. So when a *released* is lost,
   **at most one further step** starts, on a *held* that arrived before the
   release and was not yet spent. A lost release cannot run the chain across
   the cassette. The gesture itself ends when *released* arrives or
   keep-alives stop for 3 intervals (the *momentary* rule of actuator
   section 9). A repeat is never stored while the gear changer is busy
   (section 3.9). The *adjust* modifier expires the same way.
3. **At the limit.** A press with no gear left in that direction moves
   nothing and is counted (*blocked: at limit*).
4. **Front functions.** A front gear changer treats them as its own. Any
   other gear changer passes them to the front gear changer of its group if
   it is a primary (section 3.6), and otherwise ignores and counts them.
5. **Both together** (owner rulings 2026-12-14). One *harder* control and
   one *easier* control held together mean *front toggle*. This is the
   two-lever layout of SRAM eTap.
   - **With no front gear changer in the group there is no chord, and no
     press ever waits.** A one-ring bike or a hub gear always gets the fast
     behaviour.
   - **It is decided once.** When the group first has a front gear changer
     that accepts routed shifts, one *harder* and one *easier* control, and
     no lever that offers a front function, the primary writes a chord
     entry into its map. The entry **names those two controls**. From then
     on it is an ordinary entry: another pod cannot complete the chord,
     and the layout does not change when a lever joins or leaves. Only a
     setup action changes or removes it.
   - **While the entry exists**, a press on either named control acts when
     the *chord window* ends or at its release, whichever comes first. That
     wait is the cost of the layout. A rider who wants every rear shift at
     once removes the entry, and a maker declares its latency class with
     the chord off.
   - **Both must be held at the same moment**, the second pressed inside
     the window of the first. Then both presses and their holds are used
     up until both are released: neither shifts the rear. If the first was
     released before the second arrived, they are two separate inputs.
   - The window is timed at the gear changer that holds the entry.
   - A lever sends every press at once, also one that overlaps another (owner
     ruling 123, 2026-12-23). So a chord a rider maps to any two buttons of one lever
     works. Until then a lever whose buttons also pair held the second press back.
   - Two buttons of such a lever held on together also pair it
     ([dual-radio](radiant-dual-radio.md) section 5.5). It sends *released* for both 0.4 s
     after the press, before the *hold delay* of rule 2 ends, so that hold gives at most
     one shift each. Holding two buttons of one lever on purpose never repeats.
   - **Two presses at the same moment that are no chord, rear and front, are two
     shifts.** Both at once is the default. Whether the two derailleurs move together or
     one after the other is partly the maker's decision (ruling 123): the battery, the
     chain and the frame decide it. The steps of one derailleur queue as in section 3.9.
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

**Which link the primary forwards on** (owner ruling 2026-12-16). **BLE when
both gear changers have it, otherwise RadiANT.** Expect both cases: a phone has
no part in this link, so a maker adds BLE to a gear changer for setup from a
phone, and many will leave it out (guideline
[section 1.1](radiant-dual-radio.md#11-cost-radiant-only-is-the-cheaper-build)).
The lever's link does not matter to the choice. On BLE the primary is to the
member what a BLE remote is to a component, and the link is held and ended in
the same way (guideline
[section 5.4](radiant-dual-radio.md#54-mixing-controllers-and-components)).

Rules of forwarding, so that a mixed pair behaves one way:

- **One route for each control.** A map entry names one target. A lever
  paired directly with the front gear changer sends its front controls
  there and nowhere else. Neither a lever nor a primary tries the other
  route because an answer was lost.
- **A group either routes or only trims.** Routing needs a primary that
  forwards and a member that declares it accepts routed shifts (section
  5.3). A group without both is for trim only (section 3.7), and a front
  command cannot reach the front through the rear. The gear changer shows
  which it is at setup.
- **A forwarded rider input keeps the rider's rank.** A *bike coordinator*
  ranks below a rider (actuator section 8), so a forwarded press would
  lose to the member's automation. A primary therefore marks what it
  forwards for a rider as *forwarded rider input*. A member gives that the
  rank of a rider remote only from the slot of its own primary, and only
  for shifts, toggles and trim.
- **The time budget travels.** The forwarded command carries what is left
  of the input's maximum age. A retry reuses the same downstream
  procedure, so the member answers it and never runs it twice.
  The maximum age on the air is a code, 640 or 1280 ms, and 1000 ms lies
  between them. The primary sends the code above and adds the difference to
  the age so far: 280 ms, and 160 ms more for the time between building the
  burst and its last packet. So a member refuses the command 840 ms after the
  primary took the press, and a shift begins no later than 1000 ms after it if the
  radio stack held the burst for no longer than was ever seen (133 ms; it sets no
  bound). A longer maximum age from a controller is cut to 1000 ms for the
  forwarded command. The age in a forwarded
  command is therefore not the press's true age. A member uses it for this
  limit only. (Until 2026-12-23 the code below was sent, and a press ended
  after 640 ms.)
- **The member's result is the result.** The lever's input ends with the
  member's terminal result. If the member's answer is lost, the primary
  asks again for the same procedure. If nothing comes back it reports
  *failed: timeout* and an unknown gear. It never reports a success it did
  not see.
- **A missing member means no front shift**, with *failed: member missing*.
  A rear shift is never done in its place.
- **The member decides a toggle.** *Front toggle* is forwarded as `TOGGLE`,
  not as a gear worked out from telemetry the primary heard.
- **The primary's own commands are bounded.** To forward, it needs control of
  the member (*Request Control*, and *Set Role* for an unconfirmed grouping).
  Each such burst takes a slot of its own channel, so one try is at most 60
  slots, two steps. The next try starts 1.5 s after the last one began, and
  the wait doubles while nothing answers: up to 6 s for a member that is
  heard, 30 s for a silent one. An answer or the member's page 48 starts again
  from 1.5 s, and a member heard after 3 s of silence is asked at once. While
  an unconfirmed grouping is being confirmed (section 3.6.1) with the member
  heard, the wait stays 1.5 s. Until 2026-12-22 an absent front took two slots
  in three for as long as it was away. The new limits are tested in
  simulation, not on the air yet. A forwarded press is not changed by this.
- **A repeat leaves the member a slot to answer in** (2026-12-22). The member
  answers in the reply slot of a *broadcast* of the primary, so a primary that
  repeats its command in every slot never hears the answer. A burst the member
  acknowledged is with the member: the primary sends broadcasts for 100 ms and
  only then repeats it. A burst nobody acknowledged goes again at once. From
  the third on (the twentieth after a standby, whose beacon slot it keeps free
  meanwhile) 4 broadcasts follow each, so that a member that searches can find
  the primary by a broadcast.
- **The member answers once for each change**, however often the command was
  repeated: a newer state of the same procedure takes the place of the one
  that waits. The answers for the primary's slot go on the primary's channel
  only, not in the member's own rotation too.
- **The member says its session again until it is asked** (2026-12-23). The
  primary can command only a member whose session id (page 48) it knows. The
  member sends page 48 when it finds the primary, and again after 2 s, 4 s and
  so on up to every 32 s until a command of the primary reaches it. The radio's
  acknowledgement does not show that the primary kept the page.
- **The primary keeps the session it grouped with.** The session id from the
  grouping, and the control it holds, pass to the forwarding link. The link
  does not wait for another page 48. On the bench a primary that dropped the
  page while it was still grouping had no session and sent nothing for the
  rest of the round.
- **The member acknowledges only commands to its own slot** (owner ruling 111,
  2026-12-23). The primary's channel is an independent ANT channel: every
  two-way slave that follows it acknowledges a burst, also one for another
  slave. The primary's tagged answers to a lever (actuator section 14.3) are
  bursts, so the member's radio and the lever's answered at the same instant,
  the two collided, and the primary heard neither. Bench: 7 of 20 presses of a
  lever got no answer with the front on (twice), 1 of 20 with it off. The
  presses were run. Now the member decides from the first packet: on the
  primary's channel it acknowledges a page 32 burst that names the slot this
  primary holds on it, and nothing else. It loses nothing by that. Of all that
  the primary sends as acknowledged data or a burst there, only those commands
  are for the member:

  | On the primary's channel | For the member | Acknowledged by it |
  |---|---|---|
  | Page 32 to its slot: a forwarded input, the link's *Request Control* and *Set Role*, every repeat of them | Yes | Yes |
  | Page 33 tagged, and any other tagged page (actuator section 14.3) | No: a lever's or an app's | No |
  | Page 32 to another slot | No | No |
  | The later packets of a burst it did not accept | No | No |

  Grouping (section 3.6.1), the pairing before it and the removal of an old
  slot run on the *member's* channel, where the primary is the slave: nothing
  changes there. What the member sends in its reply slots does not change
  either. A member that is not grouped acknowledges nothing on the channel it
  follows. The channel stays in step by a burst that it leaves alone.

A primary that runs the optional `0x22` leader runs it for the whole
drivetrain, and reports its levers there (section 9).

### 3.6.1 Grouping the rear and the front by buttons

**The rear pairs, as a controller does** (owner ruling 20, 2026-12-19). The
front opens a window and the rear is the pairer, with the pairing of
actuator section 28.1 unchanged: the window, page 60 and page 61, X25519,
the result frame and key confirmation. A rider or a shop groups the two
with buttons alone. The hand handover of a slot and its key over a wire or
a shell stays for factory pairing.

**The steps:**

1. **The front.** Hold its button for 3 s, let go, and press it once more briefly
   (owner ruling 118, 2026-12-23; until then the hold did it). The hold opens the
   window for a lever, as at every component, and the short press changes it. Or
   use its configuration app, which sends *Open Pairing Window* 2. The front opens its **configuration window**
   (page 60 byte 3 window 2) for 60 s and shows *pairing open, app*. The
   action confirms *stationary* at the front (actuator section 12.9).
2. **The rear.** The same: hold 3 s, let go, one short press. Another short press
   stops it. It confirms *stationary*, and refuses at
   once (*not stationary*) if its activity state is still not *stationary*
   (a source says *active*): grouping is configuration, never done while
   riding. Otherwise it runs a controller's pairing action (actuator
   section 28.1.2) for a gear changer's configuration window: device type
   `0x67`, any device number, proximity search, its transmit power
   lowered. It searches at the awake slot (273 counts), where it also has
   a reply slot every 8.3 ms and hears the tagged answers, which take one
   slot each. Page 60 itself is repeated over its step, so it is met at 8190
   counts too (actuator section 28.1.1). Grouping passes in simulation in any
   slot, also at 8190 counts, and with two of three frame 0s lost. On the
   air, 0 of 10 attempts passed on 2026-12-22 before the page 60 fix. After
   it the right front was still left out about every other time, on a gap
   between two frame 0s: that is the 2.5 s rule of 28.1.2 as it is now. The
   rate since then has not been measured.

   **The rear is quiet meanwhile.** From the button until the action ends,
   in any state, it beacons at the standby rate (4 Hz) although it is awake:
   its own slots at 120 Hz take the air its search channel needs. A lever
   paired with it is not worse off: an accepted input brings the fast rate
   back for 2 s and a shift until it ends (actuator section 13.1). Only the
   first press waits for a standby beacon, as it does in standby.
3. **The keys** go as for any controller (28.1.4-28.1.6). The rear gets a
   *configuration app* slot, pending.
4. **Request Control** on the slot confirms it (28.1.6). Both sides show
   *joined* once it is answered.
5. **Set Controller Role** of its own slot to *bike coordinator*. From
   then on it is the coordinator slot of the forwarding link (section 3.6,
   actuator section 12.10), and the configuration room is free again for
   an app. The rear stores the device number, the slot, `K_slot` and the
   end of its counter block, and shows *grouped*. The front's member follows
   the **newest** coordinator slot it holds, so the link starts at the next
   burst.
6. **Only now the old grouping goes**, if the rear had one (*Confirm the new
   one first*, below). The rear's old slot at **this front** answers Request
   Control under its own key and then removes itself, at once and on the
   front's own channel, where the front still answers (2026-12-23). A slot left by
   an earlier grouping goes the same way. The link starts right after, 0.1 s
   later in simulation, 3 s at most. What is left goes over the link. When the
   old grouping was with **another front**, the rear looks for that front once
   the link is ready, for up to 6 s, and removes its slot there. What it cannot
   reach it removes later.

**Confirm the new one first** (owner ruling 105, 2026-12-23: *"Let's do the
'confirm new first' but carefully. Users will be very frustrated if it seems
like the old device is 'stealing' the new pairing"*). Until 2026-12-23 the old
slot went before Set Role, and a grouping that failed after it left no group
at all. The rules now:

- **A failed grouping changes nothing.** The old slot is not removed before
  the front has answered Set Role, and is not touched at all but in a table with
  no other room, where it lends its place (*Room*, below). When the grouping fails, or the rider stops
  it, the rear goes back to the old group at once. Both sides say so: the rear
  *failed, old group kept*, the front *the window ended, no primary joined, old
  group kept*. They never show the old group as the result.
- **A grouping that went silent ends the front's window** (owner ruling 112,
  2026-12-23). While its window is open, the front sends its own beacon in every
  slot and may not hear the rear, so the old group does not shift. When a key
  exchange (page 61) began in the window and nothing new of it came for 10 s, the
  front closes the window, as at its end, and the old group works again. To try
  again the rider presses **both** buttons. A slow exchange is not ended: the
  front drops a part of a key set after 2 s, so one that succeeds has no gap that
  long. A controller that joined and went silent does not hold the front's slots
  for more than 10 s either. A window in which no exchange began keeps its 60 s,
  and so does a window for remotes. One limit: a rear that stopped before its
  first page 61 leaves the window open, and the old group can stay without shifts
  until it ends.
- **While it groups, the old partner is out.** The rear forwards nothing to
  the old front, and shows the member as *held*. The front's window takes keys
  only from page 61: an old slot or an old key cannot use it.
- **The front follows one rear, the newest.** It runs commands of that slot
  only. A slot of another rear may still be in its table. That rear's shifts,
  Set Role and Request Control are refused, *not permitted*, so two rears never
  command one front. The old slot can do one thing: remove itself. The one
  exception is the next case, until its first command.
- **A front with several slots and no record of the one it follows** (2026-12-23):
  one updated from a version before `eq/gfol`, whose table may hold slots of
  earlier groupings of the same rear. That version followed the lowest one after a
  restart. The rear, which holds another, was refused for good. Now the front takes the
  slot its lock on the rear names, else the lowest, as a guess: until a rear is
  heard, a command under any of its coordinator slots runs, and the first one verified
  decides which slot is followed. When two rears hold such slots, the one heard first
  has the front, and it need not be the one grouped last; the other shows *the front
  follows another rear: group again*. From the first command on the slot is stored,
  and every other one is refused. The old slots stay in the table until the rear, if it has their
  records, an app or the front's hold removes them.
- **The front does not go back by itself.** The front stores which slot it
  follows, which one it followed before, and whether the new rear was heard on
  its slot (`eq/gfol`). It goes back to the slot before only when the new slot
  is **removed** before the new rear was heard: that is a grouping that failed.
  After the new rear was heard once, no older slot is followed again, also not
  when the new slot goes and not after a restart. The front then has no rear
  until it is grouped again.
- **The front lets the old rear go.** The listening channel searches again. If
  it finds the old rear first, it skips it after 5 s (*A front that found
  another bike's rear*, below); until it is locked again it sends that rear
  only page 48, no gear and no trim.
- **The old rear learns it.** When the front answers it *rejected: not
  permitted*, it stops sending and shows *the front follows another rear: group
  again*. When the front is not heard at all, a press ends after 1 s as always,
  Request Control goes out every 30 s at most, and the rear shows how long the
  front was not heard. It never takes the front back by itself.
- **The rear with a new front** forwards to that one only. The old front may
  still listen to this rear and send its page 48, which carries no device
  number. The rear then asks for control under both session ids, keeps the one
  that answers under its key, and ignores the other. When it is not being
  ridden it then also removes its slot at the old front, so that front lets go.
- **Set Role with no answer** is the one unclear end. With the front of the old
  group it is *grouped, not confirmed* (below) and may go back. With any other
  front it is a failure: the new slot is removed and the old group kept.

**What can go wrong, and what each side does:**

| Case | Rear | Front |
|---|---|---|
| The rear is not stationary | Refuses at once, *not stationary*. Nothing goes on the air | Unchanged |
| No configuration window within 30 s (none opened, it ran out, or a remote window) | A gear changer acquired without a match is left out (2.5 s with no page 60 of a window, at once on a remote window) and the search goes on; after 30 s *failed: no window* | Unchanged |
| Two fronts with a window | Proximity search meets the nearest first; the rear takes the first window that matches and never compares signals (dual-radio guideline section 5.5) | The other keeps its window |
| Two rears answer one window | Both show *failed* | Takes neither (28.1.6) |
| The front's table is full | Frame 0 with room 0: the rear first removes its own leftover slots there (*Room*, below). Still room 0 ends the attempt with *table full* before any key is exchanged. *Set Controller Role* refused *controllers full*: the rear makes room with its own slots there (*Room*, below), or ends with *table full*. The old group is kept. After *table full* the rear removes its own leftover slots there, and the rider groups again | The slots the rear removes are free. A window that had no room for 10 s stays open, but no longer takes every slot, so the old group shifts |
| A step not answered (sent again after 0.5 s; given up 4 s after its first try) | Request Control: *failed, old group kept*. Set Role: *grouped, not confirmed* with the front of the old group, else *failed, old group kept* (below). A step after Set Role: the grouping is made, and the old slot is removed later | A pending slot is freed after 10 s. A confirmed slot stays until the rear removes it (below); the front never frees one itself |
| Grouping again with the same front | Replaces the old group once the new one is made; a failure keeps the old one | Follows the new slot. Goes back to the old one if the new slot is removed before its rear was heard |
| Grouping with another front | The same. The old front's slot is removed when that front is in range, else later | The new front follows the rear. The old front lets go when its slot is removed; until then it has no rear that shifts it |
| Another rear groups with this front | The old rear is refused, stops, and shows *the front follows another rear: group again*. Out of range it shows how long the front was not heard | Follows the new rear only, whether the old one is near, sends, or comes back later |
| A restart in the middle | The old group is stored until the new one is. A slot confirmed at the front is a record, and goes later | It follows the slot it followed, or a coordinator slot made just before the restart. The window is closed |
| Stopped, refused, no answer, a restart or a front that is gone, while the old slot lends its place (*Room*, below) | Shows *not grouped until the front answers*, gives the old slot its role back over the link, and then *old group kept*. When the front refuses both slots: *not grouped any more: group again* | Goes on listening to the old rear |

**A failed grouping cleans up** (owner ruling 100, 2026-12-22). Request
Control confirms the new slot at the front, and the front never frees a
confirmed slot. A grouping that fails later would leave a configuration app
slot, or a coordinator slot when Set Role ran and its answer was lost, and
after a few such failures the front would say *table full*. So the rear
removes its own slot:

- **Stored first.** Before its first Request Control the rear stores the
  front's device number, the slot, `K_slot` and the end of the counter
  block (`eq/gleft`). The record goes when the grouping is made and stored,
  or when the slot is gone. A power loss in the middle leaves the record.
  When this store fails, the grouping goes on without the record.
- **At once.** When the grouping fails, or the rider stops it, the rear
  shows that at once. The old grouping, if there is one, works again from
  the same moment. Then the rear sends *Remove Controller* of the new slot
  on that slot, under its own key (every role may remove its own slot,
  actuator section 15.1), and the same for older leftovers at that front,
  each after a Request Control. With the front there this took under 0.5 s
  in simulation; it has not been measured on the air. It ends after 5 s, or 2 s after the front was last heard,
  whatever is left, and the rear leaves the standby rate then. A new
  grouping does not wait for it.
- **At the next grouping.** What could not be removed stays stored. The
  next grouping with the same front removes it in step 6: Request
  Control on it under its own key, then *Remove Controller* of itself.
- **When a slot is gone.** The removal is answered *completed*; or
  *rejected: not permitted*, which means that the slot is still pending and
  the front frees it; or it is not answered although the front's radio
  acknowledged 3 of its tries. A front does not answer a slot it does not
  hold under that key: the removal ran and its answer was lost, or the front
  was wiped, or gave the slot to another controller, which is not touched. Over
  the link (below) only the answer counts: nobody acknowledges page 62, so a
  front that missed the removal would keep the slot for good. The record then
  stays for the next grouping with that front.
- **The bound.** The rear stores 3 records, for any fronts, the slot of the
  grouping under way included. A fourth drops the oldest, and that slot
  stays until an app or the hold removes it. While it groups, the rear holds
  the ones over the bound in RAM, so a record is lost only when more than 3
  are still left at the end of the grouping (or power is lost before it).
- **Counters.** A record's counters go on from the end of the last block
  reserved, and the next block's end is stored before the first of them is
  used. When that store fails, nothing is sent for the record.

**The slot a regrouping leaves behind** (owner ruling 102, 2026-12-22). From
the moment the new grouping is made, the old slot is a record of the same kind,
in the same list and under the same bound. Step 6 removes it. It stays a record
when it is not reached:

- Request Control or the removal was refused, or was not answered and the
  front's radio acknowledged fewer than 3 of its tries;
- the old front is **another front** and was not found within 6 s;
- the new grouping is *not confirmed* (below): the old slot may still be needed.

**When it goes.** At this front at once, on the front's own channel, before the link
starts: a step not answered goes again after 0.125 s, and the rear stops after 3 s, or
1 s after the front was last heard. (On 2026-12-23 the removal waited for the link.
A rider who groups again because the shifts do not start then left one slot more
each time, until the front said *table full*.) What is left goes 1 s after the link
is ready, over the link: on the rear's own channel, after any press that waits.
Not while riding; not answered, again after 60 s, 5 times at most, and once after
every start of the rear. At another
front it goes after that, on the search channel, or when that front is heard on
this rear's channel, or at the next grouping with it. After a *not confirmed*
grouping it goes when that is confirmed.

**A reset at one of the two** (the 15 s hold; owner ruling 114, 2026-12-23) removes
its half of the group, and the other one does not learn of it:

- *The rear was reset.* It has no key of the front any more. The front still follows
  the slot nobody uses until the rider groups again; then it follows the new one,
  the newest. The dead slot stays in the front's table, one for each reset of
  the rear, until the front is reset too or an app removes it: the front never
  removes a slot on its own account.
- *The front was reset.* It follows nobody. Nobody answers the rear, so each front
  shift ends *failed* after 2 s, until the rider groups again. The rear's record of
  the old slot then goes as below.

A front that was wiped does not answer the old slot. The removal then takes up
to 8 s, finds that the slot is gone and drops the record; over the link the record
stays. Step 6 ends 9 s after
it began at a front, or 2 s after that front was last heard. The rider does not
wait for it.

**A power loss** at any point loses neither slot. The rear first stores the
old slot beside the new one as records, then the new grouping (`eq/gfwd`),
then drops the new slot's record, and only then removes the old slot. A record that is also the stored grouping is
never removed as a leftover. The exception is a full list: the oldest of the
records over the bound is not stored in between.

*Grouped, not confirmed* (below) is not a failure, and its slot is not
cleaned up. The front never removes a slot on its own account.

**A lost answer to Set Role** (review finding 04, 2026-12-19). When Set Role
gets no answer at the front of the old group, the front may have run it and
follow the new slot, or not. The rear holds the keys of both. It keeps the new
record, stores that it is not confirmed and which slot was the old one, and
shows *grouped, not confirmed*. When the front is back on the forwarding link, the rear sends
Request Control and then Set Role on the new slot again, and forwards
nothing until one of them answers:

- *completed*: the slot was still a configuration app slot, and it is the
  coordinator now;
- *rejected: not permitted*: the slot has already left the configuration
  app role, so the grouping's own Set Role ran and the slot is the
  coordinator. (Another configuration app could have given the slot a role
  in between. The answer does not tell the two apart.);
- anything else except *busy* (below), or 8 tries while the front is heard
  but does not answer the slot's key: the new grouping failed. The rear goes
  back to the old slot by itself and shows *failed, old group kept*; the new
  slot is a leftover. With no old slot to go back to it reports that **the
  pairing must be repeated**, and the record is kept and confirmed again at the
  next boot.

A front out of range says nothing, so nothing above ends the wait. **The rear gives up** (owner
ruling 41, 2026-12-19) after 60 s of its own running time in which the
front showed no work, or after 5 minutes of it in all, whatever the
front shows. The time counts from when the grouping became *not
confirmed*, or from boot when the rear restores it: front and rear
normally start together. Only time the rear runs counts (a gap between
two of its slots counts at most 1 s). The front shows work, and its 60 s
start again, when it:

- answers Request Control or Set Role *busy* (reason 24). The rear asks
  again after 1.5 s, and the busy answer does not count as one of the 8
  tries (owner ruling 19, *retry, then busy*);
- relays a page 1 that is moving or has a request present: a trim, a
  reference run or a shift;
- relays a page 2 whose trim changed: its alignment trim.

A front that is only heard, idle, is not working. When the rear gives up
it goes back to the old slot, as above. With no old slot
it reports that **the pairing must be repeated** and clears the
record: the stored grouping (`eq/gfwd`), its *not confirmed* mark
(`eq/gver`) and the link to the front. The rear is then ungrouped, and the
next grouping by buttons is a first grouping, with no old slot to replace.
When the slot cannot be stored as a leftover, the record is kept instead, and
the next grouping replaces it.
After going back, the front may follow the new slot after all (Set Role ran,
and every answer was lost). It then refuses the old one *not permitted*, and the
rear tries its other slot once before it says *the front follows another rear*.
The front needs nothing. The attempt's slot is a leftover from then on (above): the
next grouping with that front removes it, makes a coordinator slot of its
own, and the member follows that one.

**A repeated Set Role** (2026-12-23). During the grouping, a second Set Role
procedure (a new counter) that is answered *rejected: not permitted* also
counts as done, for the reason above: an earlier one ran and its answer was
lost. The first procedure answered that way is still a failure, also when its
burst was sent more than once: every copy gets the same answer.

**The front's joining ends with the role** (2026-12-23). After a key exchange
the front sends every slot until 0.3 s after the primary's radio acknowledged the
answer to its Set Role, or 3 s after the role when that is not seen (section
5.1.1). A front that sends every slot does not hear the primary, whose first
Request Control is then lost: with 3 s in every grouping, the link was ready
3.1 s after *grouped*; now after 0.6 s (simulation, median). It learns that from its own table: no slot is left that waits for its
role. Before, it waited for a message of the primary on the listening channel.
A radio shared with Bluetooth that sends every own slot may not hear one, and
the front then went on for the whole 30 s (about 20 s late on the bench).

**Room.** Page 60 byte 6 counts the room for the window's role, the
configuration app. The slot becomes a coordinator, after which the front
needs a free slot again for the app room it keeps (section 4, *Room is
kept*). Frame 0 cannot say whether an app already holds a slot, so the
rear takes any room from 1 and leaves the check to the front: the
component checks the room kept on *Set Controller Role*
([radiant-actuator.md](radiant-actuator.md) section 12.20) and refuses
one that would take the app's room, *rejected: controllers full*.

The new slot needs one free place for a moment, beside the old one. When Set
Role is refused for that, only this rear's own slots may go, in this order:

1. its older leftovers at this front, then Set Role again;
2. still refused, and the old group is with this front: the old slot **lends its
   place**, after it answered its own key (2026-12-23; until then it was removed
   here, and a failure after that left no group). The new slot sets the old one's
   role to *configuration app*. The place the front keeps for an app is taken
   then, Set Role is sent a last time, and the old slot is removed after it like
   any other. It never leaves the table before the new grouping is made, so no
   other controller can take its place;
3. else *table full*, the new slot removed, the old group kept.

**While the old slot is lent** the rear cannot shift the front with it: 0.1 s in
simulation when all goes well. The rear stores that before it sends the command (the
third byte of `eq/gver`; when that fails: *table full*, nothing sent). The front goes
on listening to the rear of a slot that it followed and that now has the app's role
under the same key. Whatever ends the grouping, the link then sends Request
Control and Set Role on the old slot itself, which an app's slot may, and the old group
works again with nobody asked:

| In that time | What follows |
|---|---|
| Stopped by the rider, or the new slot refused | The new slot is removed and the old one gets its role back. While the new one is still there the front may have no room for that: asked again each 1.5 s, 8 times. When the new one was not reached then, it is removed over the link, 1 s after the end or when the front is back. So a grouping that the rider saw fail does not come about later, unless the front answers on the new slot only |
| Set Role not answered | *Grouped, not confirmed*, as below: the new slot is confirmed or gets the role on the link; refused, the old one does |
| The front is off or away | The old slot, or the new one, gets the role when the front is back. This wait has no end, and stores nothing |
| The front restarts | Its table is stored: the grouping goes on, or as above |
| The rear restarts | After a stop or a failure it has shown: the old one, as above. Else, from its record, the new slot first: it has the role when Set Role ran, else it gets it, and the grouping is made. Refused, or gone: the old one |

There are two ways left to have no group: another controller, or a wiped front, took
both slots or their roles away; or the front has been given another app in the same
seconds and has no place for a coordinator any more. The rear then shows *NOT grouped
any more: group again* (log: *the gear changers are NOT grouped any more: group them
again*), and tries once more at each start. While the front does not answer at all it
shows *not grouped until the front answers*. A front with firmware from before
2026-12-23 does not listen to a lent slot: there only a failure in this 0.1 s
needs a new grouping.

**Leftovers go before the keys when they are in the way** (2026-12-23): with room 0
in frame 0, or with the rear's list of leftovers full. The rear removes its own
leftover slots at that front first, each under its own key, and the same action goes
on in the same window. So grouping again and again with one front never ends in
*table full* because of this rear's own slots. The slot of the group shown is never
one of them, nor, after a grouping *not confirmed*, the slot the front may still
follow. With room 0 after that nothing is exchanged and the old group is kept, although
its slot might be the one in the way. Removing it before the keys
would leave no group when the exchange then fails. The rider removes a
controller, or an app does. No slot of another controller is ever removed.
(Decided 2026-12-19; before then the rear asked
for room 2 and refused a front with exactly one slot left that already had
its app; the order of the three is of 2026-12-23.)

**Feedback.** The rear shows *looking for the window*, *exchanging keys*,
*joining*, *grouped*, *failed*, *failed: no window*, *table full* and *not
stationary*, with *old group kept* after a failure that had one; the front
*pairing open, app*, *joined* when it follows a new slot (never for the old
one), *failed, old group kept* when it goes back, and *the window ended, no
primary joined*. The clean-up of step 6 changes none of them. With one light, the
patterns of the guideline (dual-radio section 5.5).

**Timers:** those of section 28.1.6; a step of the join sent again after
0.5 s, 8 tries, given up 4 s after its first try whether or not the front
still sends (its maximum age, 5 s, covers every try). A step that the front's radio
did not acknowledge goes again after 50 ms, and is not one of the 8 tries. A try later than
2.52 s is a new procedure and does not start the 4 s again. The whole action
has 135 s, more than all its waits together (30 s for a window, 20 s for the
keys, 5 s for the result, 9.5 s for the first answer, 4 s for each of the
eleven other steps when three leftovers and the old slot must make room:
108.5 s, and two steps, 8 s, for each of three leftovers that make room before the
keys: 132.5 s), so it only ends an action whose front went quiet
while page 61 was going. A step's burst that the rear's own radio refuses, because it still
acknowledges the answer before, goes at the next page and is no try. With no page 48 heard yet, the rear asks for it with page 70
once a second, from its sixth key frame on.

**The front listens to its own rear** (section 3.7). Until it is grouped
its listening channel takes the first rear it finds. Once grouped, the
first page 32 burst that the coordinator slot's key verifies on that
channel locks it to the device number of the master it tracks. Its own
rear sends Request Control as soon as the front's page 48 reaches it, and
again until it is answered (section 3.6), so that lock comes within a few
seconds. The front stores the lock beside its grouping. A regrouping or an
ungrouping lets it go, and so does factory grouping from the shell. After
that the channel searches for any rear again. A locked channel that loses
its rear searches only for that rear, so a nearby rear's page 1 is never
taken in its place.

**A front that found another bike's rear first skips it** (owner ruling
31, 2026-12-19). It never hears its own rear's verified bursts, so it would
never lock. When the front is grouped but still not locked 10 s after its
channel opened, found a rear, lost one, or after the grouping (5 s when it is
the rear it followed before the grouping), it reopens
the channel on the wildcard with the rear it was tracking on the channel's
exclusion list, and looks for the next one. Up to 4 rears are skipped. The
set is kept in RAM only, and the lock, a regrouping, an ungrouping or a
reboot empties it. Two rules make sure the front never locks itself out of
its own rear, which can be skipped too if it was off or out of reach while
it was tracked:

- a fifth rear to skip starts the set again;
- a search that finds nothing for 10 s while rears are skipped empties the
  set, so every rear can be found again.

The front still takes the page 1 of the rear it tracks while it is not
locked, as before, but for at most about 10 s for each rear it skips. A
channel opened on a fixed device number (a configured rear, or the lock)
never skips.

**Reference:** `apps/equipment/src/eq_gpair.c` (the rear's side and the
member's choice of slot), `apps/equipment/src/eq_fwd.c` (the lock,
`struct eq_fwd_lock`, and the skipping, `struct eq_fwd_skip`,
`EQ_FWD_SKIP_MS`), `CONFIG_EQUIPMENT_SHIFTING_BUTTON_PAIR`; tests
in `apps/equipment/tests/fwd` and `tools/test_shift_grouping.py`. What the
member acknowledges (section 3.6): `CONFIG_EQUIPMENT_SHIFTING_ANSWER_OWN`,
`eq_fwd_member_wants()`, and in the radio stack
`radiant_ant_answer_filter_set()`.

### 3.6.2 Forwarding while others listen

*(Adopted by the owner on 2026-12-23, ruling 110. The bench passed the same day,
with five parts and 16 refusals, see below. In the reference it is
`CONFIG_EQUIPMENT_SHIFTING_RELAY`, on in the link overlays of both gear
changers.)*

**The problem.** The primary's channel is an independent ANT channel. Every
two-way slave that follows it acknowledges a burst, not only the one the burst
is for. So the member and a lever that follows the same channel send their
acknowledgements at the same instant, and they collide at the primary. It
hears none, repeats the first packet and gives up, and the member never gets
the rest. On the bench (2026-12-23) 1 of 60 front presses was run with a
real lever, and 0 of 30 later the same day. Any third slave does the same: a
head unit too, on a stock ANT chip. One that is much stronger or weaker at the
primary than the member can go unnoticed.

**The rule.** The primary sends the 24 bytes of the command (actuator
section 14.1, unchanged: slot, session check, counter, age, tag) as five
broadcasts, page 62, and repeats them until the member answers. A broadcast is
not acknowledged, so any number may listen. The member's answer in the reply
slot is what it is with bursts.

| Byte | Page 62 |
|---|---|
| 0 | 62 |
| 1 | Bits 0-2: the part, 0-4. Bit 3: 0. A page with another value is ignored. Bits 4-7: the copy's number |
| 2-7 | Parts 0-3: bytes 6 x part to 6 x part + 5 of the command. Part 4: the exclusive or of parts 0-3 |

- **Any four parts give the command.** They may come from different passes, as
  long as they are of one copy.
- **A copy** is one building of the command, with its tag. Each command has its
  own copies. The primary makes the first one, with the next number, when its
  first pass begins, and a new one at each later pass that begins 250 ms or more
  after that command's last copy, or after the command was built again for a new
  session. The age in a copy is the one it will have at the end of those 250 ms. So
  the command is never older than it says, except for the 160 ms the primary
  allows for the way (section 3.6).
- **The member** collects two copies side by side, for two commands in
  flight. It drops the parts of a copy 450 ms after the first of them.
- **Slots.** Six passes of five parts go back to back. After that two slots of
  the channel's own pages follow each pass, but never in the slot that standby
  keeps (section 5.1): a member at 8190 counts may hear no other. Of two commands in
  flight the older goes alone until it is answered or ends, because its counter is
  the lower and the member refuses it after the newer one. Until 2026-12-23 they
  took turns after six passes. A member in standby needs longer than that to wake, and then often
  got the newer one first: in simulation (5 to 10 % loss) 7 to 23 % of
  double presses from standby lost their first press, now 0 to 1.3 %.
- **The end.** A press still ends after 1000 ms. Its parts stop 160 ms before
  that, always, as the member would refuse them. When no final answer has come
  after 1000 ms, the primary sends nothing more. It waits 1 s longer for a late
  answer, then reports *failed: timeout*.
- **Nothing changes in security.** The member checks the whole command as it
  checks one that came as a burst. A forged part can spoil a copy, not make one.

**Why five parts.** Beside Bluetooth either radio can lose three slots in four
for seconds (see below). With four parts in turn, a member that hears every
second or fourth slot meets the same parts again and again and never has the
whole command. Five parts, and seven slots from pass to pass later, have no
factor in common with either step.

**Bench, first version (four parts):** 23 of 25 presses, and 21 of 25 with an
ANT stick listening too. The median was 390 ms. At every miss the primary had
got only 7 passes out in the 1000 ms, where 120 slots a second have room for
30. Simulation gives the same picture when the primary's MPSL gate withdraws
its short lead (`CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD`), after Bluetooth has
refused four of its slots in a row: for two seconds it sends one slot in four.
What refused them on the bench is not measured.

**Bench, as adopted (2026-12-23, five parts, the short lead withdrawn after 16
refusals):** 200 of 200 forwarded front shifts arrived, with a third-party ANT
stick following the primary's channel and without it. The median was about
145 ms, the slowest 448 ms. With 4 refusals the median was 314 ms and the slowest
919 ms.

**Simulation (2026-12-23)** of both gear changers and a real lever's firmware,
with a 30 ms Bluetooth scan window twice a second at the primary, an advertiser
at the member and random loss. 312 presses each: front shifts run, and the median
time from the press to the front's shift.

| | 5 % loss | 10 % loss |
|---|---|---|
| Four parts, short lead withdrawn after 4 refusals | 67 %, 365 ms | 55 %, 481 ms |
| Five parts, after 4 refusals | 82 %, 295 ms | 67 %, 337 ms |
| Four parts, after 16 refusals | 100 %, 57 ms | 100 %, 65 ms |
| Five parts, after 16 refusals | 100 %, 54 ms | 100 %, 60 ms |

So the number of refusals (`CONFIG_RADIANT_GATE_MPSL_SHORT_LEAD_RUN`) decides
most of it, and the fifth part helps when slots are missing for another reason.
It is 16 in a front and a rear gear changer beside Bluetooth, and 4 in every other
device (owner ruling 113, 2026-12-23). The cost: where Bluetooth does go on
refusing, the gear changer notices after about 0.13 s instead of 0.03 s awake, and
after about 4 s instead of 1 s in standby.

**What a listener can do.** A device that only listens to a gear changer
SHOULD open a receive-only slave channel, which never acknowledges. A lever
cannot: it sends on the same channel.

**Grouping a second front.** The commands of the forwarding link itself
(Request Control, Set Role) go by page 62 too, and so does the removal of a slot
that is no longer used, which the primary sends on its own channel once the new
link works: the front grouped before may still follow that channel. The other
steps of a grouping go as bursts on the new front's own channel, which no other
member follows.

**The same fault the other way is not solved by this.** The primary's tagged
answers to a lever (actuator section 14.3) are bursts too, and the member
acknowledges them, at the same instant as the lever. The press is run, but the
lever can miss the result. The fault is real in simulation, and on air while the
primary sent at the reduced slot rate (one slot in four, see above): 7 of 20
presses of a lever got no answer with the front on, 1 of 20 with it off. At the
full slot rate (page 62, 16 refusals) nearly every press gets some answer either
way, but the lever hears only half of the answers while the front acknowledges
them, and pairing a lever takes longer. So the member acknowledges only the
commands to its own slot (owner ruling 111; section 3.6). Measured:
[2026-12-24](evidence/bench/2026-12-24-ecomp-buttons.md).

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

### 3.9 Quick taps: steps add to the target

A rider in gear 4 presses *harder* twice, 70 ms apart. The first shift is
still under way at the second press. The rider must end in gear 6.

| Time | Rider | Gear changer |
|---|---|---|
| 0 ms | First press | Target 5. Starts moving |
| 70 ms | Second press | Target 6. Still moving toward 5 |
| 150 ms | | Reaches 5. Starts toward 6 |
| 300 ms | | Reaches 6 and stays |

So a gear changer keeps a **target gear**, the *requested gear* of page 1,
and **a relative step is applied to the target, not to the gear reached**.
This is an exception to the rule of actuator section 6 that a new motion
command supersedes the one in progress. It holds for steps: mapped inputs
and `SHIFT(n)`.

- **Each tap keeps its own procedure and its own result.**
- **A bounded wait.** A gear changer declares how many steps may wait
  behind the one in progress (section 5.3; at least 1). A step beyond that
  is *blocked: busy*, with an event. The bench measures how often riders
  reach the bound before it is fixed.
- **Limits are checked against the target.** A step past the last gear is
  *blocked: at limit* at once: two taps one gear below the top give one
  shift and one refusal.
- **Checked again before it starts.** A waiting step is checked for age,
  authority and protection again when its move is about to begin.
- **A reverse tap cancels a waiting step.** The waiting step ends
  *cancelled: reversed*, and the reverse tap is *completed* with nothing
  to move. With no step waiting, the move in progress finishes at a gear,
  and the reverse step follows if it is still fresh.
- **Holds never pile up.** A hold-repeat is issued only when nothing is
  waiting.
- **What clears the wait.** `STOP`, a fault, a lost position or a failed
  move ends every waiting step with its own result.
- **Absolute commands keep the common rule.** `SET_GEAR` replaces the
  target, and what was waiting ends *superseded*.

---

## 4. The pairing session

Pairing is the actuator's **physical-action window** (actuator section
10): a press on the gear changer opens it, and the X25519 exchange inside
it gives the lever its slot key. The steps, the signals and how the parts
find each other are the same for every kind: guideline
[section 5.5](radiant-dual-radio.md#55-pairing-a-controller-with-a-component).
What follows is what shifting adds.

**Pairing a lever, with buttons only:**

1. Hold the gear changer's button until it shows *pairing open* (3 s).
2. Use the lever's pairing action until the gear changer shows *joined*. It
   only joins: it shifts nothing, here or on anything else the lever drives.
3. Do both again for each further lever, in any order. A window takes one.

The lever gets a *rider remote* slot and the default map applies. Nothing
else is needed to ride when the defaults give each control an assignment
(section 3.5). The gear changer says so: see *Feedback* below.

**Grouping two gear changers** (a front and a rear derailleur): hold the button of
one for 3 s, which opens the window for a lever, and press it once more briefly,
which changes that to the grouping (owner ruling 118, 2026-12-23). Then the same at
the other. A gear changer that can be either looks for another's open window for 2 s
first, and opens its own only if it finds none.
The one whose window was open becomes the member, and the other its
primary, if it has that function. If neither has it, the two are grouped
for trim only (section 3.7), and each needs its own lever pairing.
A rear with the primary function is the pairer and the front opens the
window (owner ruling 20): section 3.6.1.

**Rules, each from a lesson of section 2:**

- **Joining and leaving are per slot.** Pairing a new lever changes no
  other slot. Nothing is ever "re-paired as a system".
- **Removal is explicit**: a Controllers command from a configuration app
  removes one slot, and a hold of 15 s at the gear changer clears them all, the
  group with the other gear changer included (section 3.6.1); a lever that is told
  to forget frees its own slot first. A full table refuses a new lever with *Controllers full*.
  It never evicts one (owner ruling).
- **A lever's new pairing replaces its old one**, at a lever with room for several
  the oldest when it is full, once the new one is complete (owner rulings 119 and
  120, 2026-12-23; [dual-radio](radiant-dual-radio.md) section 5.5).
- **Pairings persist** through sleep, a flat battery and a battery swap, on
  both sides.
- **A lever may hold several pairings** (two at least: one for each gear
  changer of a classic layout).
- **No app, no serial number, no order.**
- **Feedback at every step.** A gear changer shows these states apart:
  *pairing open*; *joined and ready to shift*; *joined, with no usable
  assignment* (an app or the teach step is needed); *failed*; and *table
  full*. *Not configured* (no gear count yet) is a state of its own,
  apart from all of them. How it shows them is the maker's. A one-button
  lever gives one direction only, and a second one can supply the other, so
  the resolved assignments (section 5.6) say which directions are covered.
- **Teach by buttons** (optional, feature bit 24; owner ruling
  2026-12-14). A gear changer may let the rider assign a control with
  buttons alone: choose a direction at the gear changer, press the
  control, confirm at the gear changer. The result is a map entry for that
  lever's control id. No shift happens during it. A gear changer that
  offers it follows **one grammar**, the common model's
  ([radiant-actuator.md](radiant-actuator.md) section 16.6), so a rider learns it once. It is how two identical pods with no side get opposite jobs
  without an app.
- **Room is kept.** A gear changer always keeps room for two rider remotes
  and one configuration app. It refuses a coordinator, a head unit or an
  observer that would take the last of that room.
- **Possession is the authority** (owner ruling 2026-12-14, for every
  kind; it replaces *the first paired owns*). A controller gets the role
  its window was opened for. A lever gets the *rider remote* role, also
  when it is the first thing paired. A configuration app paired in a
  window opened for configuration gets the configuration role, also when
  another app already holds it. So a rider who paired a lever first can
  still configure the derailleur, and so can the next owner of the bike.
  Nobody is locked out by whoever paired before them (actuator section
  10.2).
- **Open pairing** stays the maker's declared choice, as for every kind
  (owner ruling). Every shipping wireless groupset pairs by a physical
  action.

A lever describes itself when it takes its slot: its controls, what each
is suggested for, and its battery (section 5.6). The gear changer answers
with what each control will do.

---

## 5. Pages, declarations, commands

### 5.1 Channel

A gear changer is the channel master, as every component is. A lever is
closed between presses and answers the first beacon it hears, so the beacon
rate is the press latency (section 8):

| State | Period | When |
|---|---|---|
| Awake | 273 counts (120 Hz) | For 5 minutes from power-on (owner decision 2026-12-26), and for the awake time, 30 minutes, after the last accepted input, command or other wake source |
| Standby | Every 30th slot of the same grid: 8190 counts (4 Hz) | After that, until the next accepted input or command. Also while it groups with another gear changer (section 3.6.1) |
| Awake, a RadiANT primary commands it | Every 30th slot too | While a slot of its table is a RadiANT bike coordinator, except for 3 s after a command on its own channel (1 s when it removed its own controller, 0.3 s once an answer to the primary was acknowledged), during a pairing window with room or a key exchange and until the primary has its role, at most 30 s after the exchange, and 10 s when it went silent (section 5.1.1; 2026-12-22, for the owner to confirm) |

- **The awake rate is for links that wait on a beacon**: a paired RadiANT
  lever, or a member that takes routed shifts over RadiANT. A gear changer
  with neither, such as one whose lever is on BLE, stays at the standby rate.
- **The channel stays open.** Standby leaves slots out. It is not a
  different period, which would need a close and a reopen and would lose
  every listener. The first accepted input brings every slot back, and its
  own acknowledgement goes out as usual.
- **Awake slots may go out 0 to 1 ms late**, by a pattern from the device number
  meant to keep two gear changers from colliding slot after slot
  (proposed until the bench passes: [actuator section
  13.1.1](radiant-actuator.md#1311-the-timing-offset-of-the-awake-grid)). The slot
  that standby keeps is never late.
- **Observers use 8190 counts**: displays, and a group member that only
  trims. That is every 30th slot awake and every slot in standby. An
  observer keeps the gear changer when it wakes. When it goes to standby,
  an observer that had locked on to a slot that is now left out loses it and
  searches once (2.3 s on the bench). Nothing is being shifted at that
  moment.
- **A member that takes routed shifts follows its primary** (section 3.6).
  It listens at 273 counts from the moment a routed shift reaches it or it
  sees the primary's gear or shift count change. *Added 2026-12-22, for the
  owner to confirm:* it also tries 273 counts as soon as it finds the primary,
  unless it is in standby itself, because the first press after a power-up is
  otherwise the slow one. If the primary is lost again within 2 s it was in
  standby, and the next try waits 5 s, then twice as long each time, up to
  80 s. When it loses the primary
  it goes back to 8190 counts. It need not know whether the loss was standby
  or a fade, because 8190 is right for both. Neither fixed period will do:
  at 8190 a front shift waits up to a quarter of a second in the middle of
  a ride, and at 273 the member searches almost all the time while the
  primary is in standby (section 8).
- **The link's own commands are no sign that the primary is awake.** Request
  Control and Set Controller Role also go out from standby, on the 4 Hz grid,
  so a member at 8190 counts stays there when one reaches it. A member that
  moved to 273 counts each time lost the primary within a slot or two and
  answered about one message a second; on the bench 5 groupings in 25 then
  stayed without a control session (2026-12-22). A burst that breaks off
  counts as a sign whatever it was (section 5.1.1, the known limit).
- **An answer to an earlier try counts.** At four reply slots a second the
  answer to one Request Control can come after the next was sent. The primary
  takes *completed* for any try of the same session, and for Set Controller
  Role also *rejected: not permitted*, which means that the slot has the role
  already. Any other refusal counts only for the newest try.
- **Power-on alone gives 5 minutes, not 30.** Until 2026-12-26 it had no end, so
  a gear changer that never got a command, in its box or on a parked bike,
  beaconed at 120 Hz for ever. An open pairing window or a key exchange still gets every slot,
  and gives the 30 minutes from its start. A lever paired before a restart is heard
  in standby too. The time is the maker's (`power_on_awake_ms`) and is not
  declared: declaration 17 has only the time after a wake source.
- **The awake time is longer than the longest input age** (section 8). A
  primary must not go back to standby while it is still forwarding a shift.
- **The page rotation moves on once every 30 slots**, and the slots between
  repeat the page. If it moved on at every slot, an observer at 4 Hz could
  meet the same page each time and never see the others. This holds for every
  one-frame page, also page 48, 33, 34 and 60 (actuator section 13.3). New
  state goes out in the next slot, and stays for 30. It waits only for a page
  60 frame, for the clear window of a *stale session* answer, and with
  `X_AUTH` for the next message period.
- **A lever listens at 273 counts for as long as its link is open** (owner
  ruling 95, 2026-12-22): it has a reply slot and a chance of the answer every
  8.3 ms. In simulation a press was answered after 34 ms on average, against
  592 ms at 8190 counts. Not measured on the air yet.
- **Only an accepted input or command counts.** A frame that fails its tag,
  a replay or a repeat does not wake a gear changer or keep it awake, so a
  stranger cannot drain its battery that way.

#### 5.1.1 A member that beacons and follows: its own slots

*(2026-12-22. The rule is for the owner to confirm. Direct radio: 40 of 40
forwarded presses on the bench, median 132 ms. The standby and MPSL parts are
simulation only.)*

An awake member would be a 120 Hz master and at the same time a 120 Hz slave
of its primary, on one radio and one RF channel. Both grids have the same
period, so the member's slot would stay where it happened to start for many
minutes, and at about half of the offsets the pair does not work. **So a member
with a RadiANT primary sends its own beacon in one slot of 30, awake too.** Its
observers listen at that rate anyway, and its commands come on the primary's
channel. A lever paired with the member itself finds a beacon within 250 ms, and
its first command brings every slot back for 3 s. A window or a key exchange
does so too, and for longer: the controller just paired still confirms its
slot and sets its role there, and each step is tried for 4 s. Every slot stays
until 0.3 s after the primary's radio acknowledged the answer to its Set Role (3 s
after the role when that is not seen), at most 30 s after the exchange, and at most
10 s after the last command of the one that joins. A window that has had no room
for 10 s does not bring every slot either: nobody can pair in it, and who asks still
meets its frame 0. A
member that thinned its slots in the middle of that would lose the primary,
which listens at 273 counts.

A controller is answered where it asks. The primary's answers go up in the
reply slots of its own channel, but in a regrouping it removes its old slot on
the member's channel, and is answered there.

The times on the air, in ms after the primary's frame (period 8.33 ms; a frame
is on the air from 0.05 before its time to 0.10 after it). All times in this
section are without the timing offset. With it the primary's frame is up to 1 ms
later against the member's kept slot, which is never late:

| Exchange | Command or answer packets | Acknowledgements |
|---|---|---|
| Primary's command, 3 packets | 0, 3.74, 6.85 | 2.19, 5.30, 8.41 |
| Member's tagged answer, 2 packets | 2.19, 5.30 | 3.75, 6.86 |
| Member's page 48, 1 or 2 (acknowledged) | 2.19 | 3.75 |
| A lever's command to the primary, 3 packets | 2.19, 5.30, 8.41 | 3.75, 6.86, 9.97 |

What a member that sends **every** slot meets, by the offset of its slot after
the primary's (nRF52840, arm lead 0.33 ms, radio not shared; simulation, and
the bench of 2026-12-20 where a value is given):

| Own slot | What fails |
|---|---|
| 0-0.5 | The primary is never heard: own frame, reply window (1.94-2.44 after it) and arm lead cover it. Bench: 0.35 |
| 0.5-1.6 | Works |
| 1.6-2.2 | The primary is heard, but the answer at 2.19 cannot be armed: *no session* for ever. Bench: 1.67, 1.9 |
| 2.2-3.4 | Works |
| 3.4-4.0 | The answer goes out, and the member's own frame covers the acknowledgement at 3.75. Bench: 3.63 |
| 4.0-5.5 | Works, except on the second packets at 5.30 |
| 5.5-8.25 | A search never hears the primary: it ends at each own slot and starts again after the reply window. Bench: 6.86, 7.20, 7.26, 7.98 |

**The lever's exchange with the primary** is on the same RF channel. A frame of
the member within about 0.15 ms of one of its packets or acknowledgements
destroys it: offsets **0-0.2, 1.64, 2.19, 3.75, 5.30 and 6.86**, and for a
packet that goes again 3.19, 4.75, 6.30 and 7.86, together about a fifth of the
period. With every slot sent the band is met again in every slot, so each retry
fails in the same way. The bench saw it on 2026-12-22: at one offset four presses
had 43-70 failed sends each and inputs expired; at five others six presses
had 7-18 together and none expired. At one slot in 30 the next try is clear.

**What cannot be avoided.** A gear changer that is not in the group, a
neighbour's for example, sends every slot while it is awake and follows nobody.
Its frames drift through those bands with the two clocks: at 10 ppm a band of
0.3 ms takes 30 s, at 40 ppm 7 s. In that time presses need many retries or
expire. The timing offset is meant to break up such a run (end of this section).

**A radio shared with Bluetooth (MPSL).** There the own frame is asked for
3.6 ms ahead and its reply window ends 2.4 ms after it, so one own slot takes
about 6 of the 8.33 ms, and no offset leaves room for an answer and its
acknowledgement. One slot in 30 is the only arrangement that works there.

**Two rules for the kept slot.**

- *It keeps its place.* A member that goes back from every slot to one in 30
  returns to the slots it kept before, so an observer at 8190 counts hears no
  gap when the member shifts.
- *It steps aside from the primary's.* In standby both send one slot in 30, and
  two that lie side by side stay there. A member that hears the primary's
  standby beacon within 16 ms of its own kept slot moves its own by 8 slots,
  and so does one whose search has found nothing for 2 s, once a search. Its
  observers then search once.

**Known limit: a primary found by a repeated packet.** A burst that is not
acknowledged sends its first packet again 3.74 ms later, and up to five times.
Nothing in the packet says that it is a repeat. A member that searches at that
moment takes the repeat for the primary's slot, and two things go wrong: it
answers 2.19 ms after it, where the primary listens only after a first attempt
(after a repeat, 1.56 ms); and it puts its listening slots a multiple of
3.74 ms off the primary's. It then hears first packets and nothing else, until
it changes the period or loses the primary and searches again. The press can
expire in that time (*failed: timeout*, 2 s). Since 2026-12-23 a member that
follows every slot searches again at once when it was found by the beginning of a
burst that broke off, and has heard neither a broadcast nor a whole burst since.
And the primary sends four broadcasts after each burst from the third
unanswered one on, so that a search finds a slot of its grid. The numbers that
follow are from before that. In simulation of a shared (MPSL)
radio at 5 % loss about 1 press in 400 was lost, at the member offsets 1.75,
4.5, 4.75, 5.75 and 8.25 ms of the 19 tried; on a direct radio none of 1122
awake presses, and about 1 in 200 that woke both gear changers. A full cure
needs the radio core, in two parts: the primary's longer window after a repeat,
and a member that treats the slot it learnt from a burst's first packet as
unconfirmed until a second frame fits it. The first part alone was tried and did
not help.

**The primary's own `0x22` beacon keeps clear of the kept slot** (2026-12-23,
for the owner to confirm). The primary sends the shifting beacon at 8192 counts
and its kept slots at 8190, so the two slide past each other about every 17
minutes. While they lie side by side on a shared (MPSL) radio, a press that
should wake the member can fail. So a primary with a member closes the `0x22`
channel when its slot comes within 20 ms before or 10 ms after the kept one, and
opens it again so that it lies 30 ms after it. From there it drifts away for
about 14 minutes. A head unit that follows the beacon searches once each time.
In simulation, without a Bluetooth connection, 30 of 173 presses that woke both
gear changers were lost before the change, and 2 of 192 after it.

**A press out of standby** (2026-12-26, for the owner to confirm; simulation only).
A member that searches finds the primary by the first beacon it hears. If that is a
page 62 or 33 it knows that the primary is awake, and listens at 273 counts. If it is any
other page, a member in standby stays at 8190 counts, at that beacon's place in the
grid. The primary's first slot after a wake is often the one just behind its own `0x22`
frame. The two then meet every 250 ms, the `0x22` frame has the radio, and the member
hears nothing for 2 s. So the primary does two things:

- *It wakes with the command.* The first slot after the press has a part of it
  (page 62), not the page prepared in standby. Only a kept slot due within one slot
  of the press may still have the old page.
- *It keeps the same slots in every standby*, as a member does, unless Bluetooth
  refuses them (next paragraph). A member that
  follows them need not search when a standby begins, and the `0x22` beacon seldom has
  to move. Until then each standby kept the slot that was due as it began.

In simulation with a Shifting beacon, no frame loss and new press times in each run,
the presses lost out of standby fell from 89 to 0 of 11394 beside Bluetooth, and from
31 to 0 without it (of 19321). With 5 % of the frames lost and Bluetooth, they fell
from 51 to 5 of 3452. Presses soon after standby begins are also faster: beside
Bluetooth 95 % arrive in 176 ms, not 655 ms. From 30 s into a standby the receivers
are on for the same time as before.

**Standby slots that Bluetooth refuses** (2026-12-26, for the owner to confirm;
simulation only). On a shared (MPSL) radio a slot beside a Bluetooth connection event is
refused, and the app is not told. 30 slots are 249.94 ms, 61 µs less than 250 ms. Beside
a connection interval that divides 250 ms (12.5, 25, 31.25, 50, 62.5 or 125 ms) a kept slot
that is refused once is therefore refused again and again, until the two have drifted
apart: over 30 s without a beacon. So a gear changer keeps its place only while it can
be heard there. When five kept slots in a row did not go out, the first slot that does
is the kept one from then on, and its observers search once. Fewer than five would move it
beside 22.5 ms too, where four in a row are refused and the fifth goes out: with three, more
presses were lost there. The way back to the kept slot
must not depend on a slot that goes out either. Both hold for the primary's standby beacon
and for the own beacon of a member.

Presses every 2.5 s, 138 per interval, connection events of 3 ms. For 20 intervals from 15
to 500 ms, before and after: the longest silence of the rear was 2.41 and 1.42 s, and 56
and 29 of 2760 presses were lost. With a press every 20 s the longest silence at the
intervals from 25 ms that divide 250 ms was 19.6 and 1.32 s. Not cured: at 7.5, 10, 11.25 and
12.5 ms the shared radio has little or no room for the beacon, awake as well. There the rear can be
silent for seconds, and at 7.5 and 10 ms nearly every press is lost. 22.5 ms loses about
15 % of the presses, before and after.

**A press with a Bluetooth connection on the primary.** On the bench
(2026-12-23, a lever on BLE) 300 of 300 presses reached the front with both gear
changers awake, median 216 ms, and 77 of 80 from standby, median 519 ms
([record](evidence/bench/2026-12-23-ecomp-forwarding.md)). Known limit: a few
first presses from standby are still lost. Before the changes below it was 34 of
40 awake and 31 of 40 from standby.

More was found in simulation and on the bench, and changed (2026-12-23):

- The burst for the kept slot is prepared when the slot before it has gone out.
  A slot that Bluetooth takes says nothing, so the burst missed the kept slot. It
  is now also prepared by time, 7 ms before.
- A press ended after 640 ms, not 1000 (section 3.6).
- After a slot that Bluetooth took, the radio stack may wait for its 50 ms tick
  before it tries again, several times over. A member that follows every slot
  loses the primary after 67 ms, also while both are awake. When no slot has gone
  by for 10 ms, the primary now writes its last payload again, which makes the
  stack try at once. Nothing is sent twice by that.
- Beside Bluetooth, a burst that ends a member's search comes too late to be
  acknowledged. The radio stack drops it and tells the app nothing, but follows
  its slot. When that was a repeated packet, a member at 8190 counts heard nothing
  for 2 s. It now asks for the channel's state every 20 ms while it searches, and
  searches at 273 counts when the channel tracks and no message came.
- A member that restarted warm took up its session again without the primary's
  control session, and refused every forwarded press as *stale session*. It now
  keeps the control session, and a primary that gets this answer sends *Request
  Control* again.

The third and the fourth of these are ways round the radio core. The core has an
option for each, off by default and in no image
([ADR 0021](decisions.md#adr-0021), decisions 17 and 18). The app keeps its own
ways with them on.

**A search and the own slot.** The RadiANT scheduler arms a transmit as soon as
the radio is idle and does not give it up for a search that starts later. A
member that starts to search therefore sends one own slot at once, which is at
most 8.3 ms away. Otherwise the search waits up to 250 ms, and a press that
wakes both gear changers took about 1.4 s in simulation instead of 0.36 s.

One finding of the transport experiment (Phase 0B) bears on the
channel itself: two fast gear changers sharing an RF channel collide. The
frequency is still not chosen per drivetrain: every drivetrain uses RF 57
([actuator section 11.1](radiant-actuator.md#111-owner-rulings-at-the-phase-1-checkpoint-2026-12-18),
ruling 2), and the timing offset of actuator section 13.1.1 is to keep the two
apart. If its bench fails, the fallback is a channel move that the component
announces.

### 5.2 State pages

**Rules for every page of this kind.** All multi-byte fields are
little-endian, with the guideline's sentinels (section 2.1; for a sint8,
`0x80` unknown, `0x81` not available, `0x82` not supported). Reserved bits
are sent as 0 and ignored; reserved and unused bytes are `0xFF`.

**Page 1, gear state (M).** Byte 7 is left free so that page 1 alone can be
an `X_AUTH` secured range (future-components section 2.4).

| Byte | Bits | Field | Unit, range | Invalid |
|---|---|---|---|---|
| 0 | | Page number | 1 | |
| 1 | 0-3 | SEQ | 0-15, wrapping | |
| 1 | 4-7 | Mode | 0 manual, 1 automatic, 2 transport, 3 service, 4 degraded, 5 setup, 6-13 reserved, 14 manufacturer | 15 unknown |
| 2 | | Current gear, from 0 at the easiest (section 3.2) | uint8, 0 to gear count - 1; more only after the count was set below the current gear | `0xFF` unknown, `0xFE` not available (between gears, or the position was lost) |
| 3 | | Requested gear: the target of section 3.9 | uint8. Meaningful only when byte 5 bit 5 is set; `0xFF` otherwise | |
| 4 | | Gear count | uint8, 1-252 | `0xFF` unknown: not configured (section 3.1) |
| 5 | 0-1 | Basis of the current gear | 0 measured, 1 estimated, 2 assumed | 3 unknown |
| 5 | 2 | Moving | | |
| 5 | 3 | Fault present | | |
| 5 | 4 | Rider override active | | |
| 5 | 5 | Request present: a move to the requested gear is outstanding | | |
| 5 | 6 | A hold is active (section 3.5, rule 2) | | |
| 5 | 7 | Reserved | | |
| 6 | 0-3 | Shift count, wrapping (no sentinels): +1 at each gear change completed. An observer that missed a page still sees that a shift happened | 0-15 | |
| 6 | 4-7 | Last procedure, state alone (future-components section 2.7) | Lifecycle state 0-10 | 15 none since boot |
| 7 | | `X_AUTH` tag byte, or `0xFF` | | |

**Page 2, counters and trim (M).**

| Byte | Bits | Field | Unit, range | Invalid |
|---|---|---|---|---|
| 0 | | Page number | 2 | |
| 1 | 0-3 | SEQ | 0-15, wrapping | |
| 1 | 4 | An automatic shift has happened in this session (byte 6 is meaningful) | | |
| 1 | 5-7 | Reserved | | |
| 2 | | Trim offset, in the declared trim steps (declaration 19) | sint8, ± the steps available | `0x82` not supported (no trim) |
| 3 | | Presses refused at the easier limit | uint8, wrapping | |
| 4 | | Presses refused at the harder limit | uint8, wrapping | |
| 5 | | Failed shifts: started and did not reach the gear | uint8, wrapping | |
| 6 | | Decision reason of the last automatic shift (section 3.8): 0 other, 1 sequential, 2 compensating, 3 cadence, 4 gradient, 5 speed, 6 protection, 7-239 reserved, `0xF0`-`0xFC` manufacturer | Meaningful only with byte 1 bit 4; `0xFF` otherwise | |
| 7 | 0-3 | Source of the current gear: 0 none, 1 lever input, 2 shift command, 3 primary, 4 own automation, 5 local control, 6 protection, 7-13 reserved, 14 manufacturer | | 15 unknown |
| 7 | 4-7 | Reserved | | |

The refused and failed counts are the ones the `0x22` page 1 carries, so
the leader copies them. The counters restart at 0 only with a new session
id (encoding rule 1).

**Page 3, measurement records (O, feature bit 18)**: the format of
future-components section 2.5, unchanged (SEQ in byte 7), for what the gear
changer hears and what its automation uses. This kind's quantity ids, after
the 18-25 of the strength profile:

| Id | Quantity | Type, unit | Invalid |
|---|---|---|---|
| 26 | Gear of another gear changer of the group, heard directly (section 3.7) | uint16: low byte the gear (page 1 byte 2 of that gear changer), high byte its gear count (its page 1 byte 4) | The uint16 sentinels. A heard *unknown* gear and count read as `0xFFFF`, *unknown* |
| 27 | Cadence | uint16, 0.1 rpm, 0-6553.2 rpm, saturating | `0xFFFF` unknown, `0xFFFE` not available |

A record of id 26 that is older than its timeout is *stale* (validity 2),
and section 3.7 forbids using it. With more than one other member in the
group, common declaration 3 lists one id 26 per member, in the order the
group was formed.

### 5.3 Declarations (page 57)

Every record is page 57 of future-components section 2.12: byte 0 is 57,
byte 1 the id, bytes 2-7 as below, with unused and reserved bytes `0xFF`
and reserved bits 0. In every enumeration, values not listed are reserved,
`0xF0`-`0xFC` are the manufacturer's and `0xFF` is *unknown*. Besides the
kind's ids below, a gear changer sends common declaration 4, power source
(M, actuator section 21), and common declaration 2, its activity-state
sources (section 3.1).

| Id | Declaration | Byte | Field |
|---|---|---|---|
| 16 | Gear changer (M), one record | 2 | Type: 0 other, 1 rear derailleur, 2 front derailleur, 3 internal gear hub, 4 gearbox, 5 two-speed hub or crank, 6 continuously variable |
| | | 3 | Bit 0 shifts while stationary; bit 1 shifts under full load; bit 2 has a local control; bit 3 primary function; bit 4 holds its gear with no power (0 = it may move); bit 5 accepts shifts routed by a primary; bits 6-7 reserved |
| | | 4 | The most gears the hardware supports, uint8, 1-252 |
| | | 5 | The most gears one command may change, uint8, 1-252 |
| | | 6-7 | Nominal time of a single shift, uint16, 1 ms (`0xFFFF` unknown) |
| 17 | Wake and hold (M), one record | 2 | Wake sources: bit 0 motion; bit 1 a lever's transmission; bit 2 its own button; bit 3 always awake; bit 4 the press that wakes it is acted on (0 = that press is lost); bits 5-7 reserved |
| | | 3 | Time awake after the last wake source, uint8, 10 s, rounded up, 1-252 (`0xFC` = 42 min or more). Recommended 180 (30 min) |
| | | 4 | Hold keep-alive interval, uint8, 10 ms, 1-100. Recommended 10 (100 ms) |
| | | 5 | The most steps that may wait behind the one in progress (section 3.9), uint8, 1-252. Recommended 2 |
| | | 6 | Time between standby beacons, uint8, 5 ms, rounded up, 1-100 (500 ms); 0 = no standby beacon, so only a wake source other than a lever wakes it; 101-255 reserved. Recommended 50 (250 ms, the 8190-count grid) |
| | | 7 | Reserved |
| 18 | Gear table entry (O, feature bit 16), one record per gear | 2 | Gear, uint8, from 0 |
| | | 3 | Number of entries (the gear count) |
| | | 4 | What the value is: 0 teeth, 1 ratio |
| | | 5-6 | Value, uint16: teeth, or the ratio in 0.001 (`0xFFFF` unknown) |
| | | 7 | Reserved |
| 19 | Trim (C, with feature bit 17), one record | 2 | Steps available each way, uint8, 1-127 |
| | | 3-4 | Size of a step, uint16, 0.01 mm of cage travel (`0xFFFD` if the maker states none) |
| | | 5-7 | Reserved |

The common position declaration (id 1) is scheme 0, unspecified: a gear
changer is told apart by its type.

Kind-specific feature bits: 16 gear table, 17 trim, 18 measurement records,
19 primary function, 20 local control, 21 recover after an impact release,
22 chord mapping, 23 takes input map entries beyond the default map
(section 3.5), 24 teach by buttons (section 4), 25-31 reserved.

### 5.4 Commands

| Command | Class | Level | Meaning |
|---|---|---|---|
| `INPUT(control, function, action, press id)` | Input | M | Section 3.4. *Released* also carries the age of its press |
| `SHIFT(n)` | Motion | M | Change by *n* gears, signed, applied to the target gear (section 3.9). Carries the request sequence of actuator section 6 |
| `SET_GEAR(g)` | Motion | M | Go to gear *g*. Safe to repeat |
| `TOGGLE` | Motion | C (two gears) | Go to the other gear. The gear changer decides which that is. Carries the request sequence |
| `STOP`, `CANCEL` | Motion | M | End a multi-gear shift at the next gear |
| `RECOVER` | Motion | C (bit 21) | Re-engage after an impact release, and find the position again. It clears the impact's own fault and no other: a fault raised for another reason, a sensor say, stays, and so does its motion gate (review 2026-12-19) |
| `TRIM(n)` | Mode | O (bit 17) | Move the trim offset by *n* steps. Allowed while riding, as every groupset allows it. With the *adjust* function held, *harder* and *easier* inputs do the same |
| `SET_MODE(MANUAL \| AUTO)` | Mode | O | The maker's automatic mode |
| `SET_PARAMETER` | Configuration | M | Gear count at least. Refused unless stationary |

**Bytes.** The body (opcode, then parameters, little-endian) is the same on
both radios: what the BLE Control Point carries and what the RadiANT
carriage wraps ([radiant-actuator.md](radiant-actuator.md), page 32). The
response is the common one (`0x80`, the request opcode, a result code),
with no response parameters for any command of this kind. The maximum age,
the command reason and the procedure identity travel as the common model
carries them. A **relative** command carries its request sequence in byte 1 of the
body, the byte after the opcode (parameter 0 in the numbering of actuator
section 15.1; actuator section 6): on BLE it is what tells a resend from a new command;
on RadiANT the procedure counter does that, and the byte is sent (the low
byte of the counter) but not used.

| Opcode | Command | Parameters, after the opcode | Rules |
|---|---|---|---|
| `0x08` (common) | `INPUT` | Request sequence, uint8; control id, uint8; function, uint8 (section 3.4); action, uint8 (0 released, 1 pressed, 2 held; 3-255 *Invalid Parameter*); press id, uint8; press age, uint8, 10 ms, saturating at `0xFC` (2.52 s or more) | Press age is the time since the press began, sent on *released* and 0 on *pressed* and *held*. The opcode is the common model's |
| `0x10` | `SHIFT(n)` | Request sequence, uint8; n, sint8 | n = 0, or \|n\| above declaration 16 byte 5: *Invalid Parameter* (*rejected: out of range*) |
| `0x11` | `SET_GEAR(g)` | g, uint8 | g at or above the gear count: *rejected: out of range*. Absolute, so it carries no request sequence |
| `0x12` | `TOGGLE` | Request sequence, uint8 | More than two gears: *Op Code Not Supported* |
| `0x13` | `RECOVER` | None | Without feature bit 21: *Op Code Not Supported* |
| `0x14` | `TRIM(n)` | Request sequence, uint8; n, sint8, in trim steps | n = 0, or a result beyond declaration 19 byte 2: *Invalid Parameter*. Without bit 17: *Op Code Not Supported* |
| Common | `STOP` `0x05`, `CANCEL` `0x06`, `SET_MODE` `0x07`, `SET_PARAMETER` `0x22` and the parameter queries `0x20`-`0x21`, `Request Control` `0x00` | As the common model | `SET_MODE` takes the page 1 mode values 0 manual and 1 automatic |
| `0x15`-`0x1F` | Reserved | | *Op Code Not Supported* |
| `0x28`-`0x2C` | The common motion verbs (`MOVE_TO`, `SET_POSITION`, `STEP`, `TOGGLE`, `HOLD`) | | Not used by a gear changer: *Op Code Not Supported*. `SHIFT`, `SET_GEAR` and the kind's `TOGGLE` (`0x12`) are its verbs (actuator decision 13) |

**The press id** is 8 bits, raised by one at every press of a control and
wrapping from 255 to 0. The gear changer keeps, per slot and control, the
newest press id it has accepted, P. A new session starts with no P, so the
first press of each control in a new session is new, whatever its id
(owner ruling 2026-12-19). After that a press id q is **new** when
(q - P) mod 256 is 1-127, and otherwise **used** (it was seen, or is
older). Rule 5 of section 3.4 then reads: a
*released* with a new press id and a press age inside the maximum age
counts as one short press, and makes q the newest; so does one with P's own
id when P ended undecided (rule 5). When a long press entry applies to the
control and the press age is the long press time or more, q becomes the newest
too, but nothing runs, except a stop, and the answer is *expired* (rule 5). A control cannot be
pressed 128 times inside one maximum age, so the window never wraps onto a
live press.

**Every case defined** (the order of checks is that of the tire actuator,
future-components section 5.6):

| Situation | Behaviour |
|---|---|
| `SET_GEAR` or `SHIFT` to a gear outside the range | *Rejected: out of range*. Never clamped |
| The current gear is above the range, because the gear count was set lower | A step towards the range runs, also when it ends still above it. A step away is refused as at the limit. `TOGGLE` goes to gear 0 if the target is above it too (section 3.2) |
| An input with no gear left that way | *Blocked: at limit*, counted on page 2 |
| More gears than one command may change | *Rejected: out of range* |
| Gear count not set | *Blocked: not configured* |
| Already in the gear asked for | *Completed*, basis *already there* |
| A step (an input or `SHIFT`) while a shift is running | It is added to the target and waits its turn (section 3.9). Each step has its own result |
| More steps waiting than the gear changer declares | *Blocked: busy*, with an event |
| `SET_GEAR` while a shift is running | The target is replaced. The move in progress finishes at a gear, what was waiting ends *superseded*, and the new move starts from there |
| `TOGGLE` on a gear changer with more than two gears | *Rejected: not supported* |
| An input older than its maximum age | *Expired*. Not executed |
| A *released* for a press never seen, or seen but never run, with a press age of the long press time or more, on a control with a long press entry | *Expired*. Nothing runs, and the press id is used. If its short press is a stop, that runs (rule 5 of section 3.4) |
| The mechanism refuses to protect itself (a combination the maker locks out, temperature) | *Blocked: protection*, with an event |
| Position lost (impact release, power loss on a mechanism that may move) | *Blocked: position unknown* for shifts; `RECOVER`, and a local control where one is fitted, are obeyed |
| A derailleur asked to shift while the chain is not moving | The cage moves and the procedure is *completed*, basis *assumed* or *estimated*: a derailleur does not know the chain has followed. A gear changer that does know reports *measured* |

**Events** (page 34 and the Event characteristic), in the kind's event
codes, in the common layout:

| Code | Event | Data |
|---|---|---|
| 16 | Input with no action: no map entry, or an auxiliary function (section 3.5) | Slot, uint8; control id, uint8; function, uint8; pattern, uint8 (as the input map's pattern codes) |
| 17 | Step refused: *blocked: busy* (section 3.9) | Slot, uint8; requested gear, uint8 |
| 18 | Shift refused: *blocked: protection* | Slot, uint8; requested gear, uint8 |

An automatic shift is the common event 2 *automatic change*: the decision
reason (page 2 byte 6), the gear before and the gear after. An impact
release, a lost position and a low battery are faults, and use the common
fault event.

### 5.5 Parameters

Standard parameters, in the kind's parameter ids. Each has a descriptor on
page 50 and a value on page 51, in the common formats. The input map
itself is the common input-map parameter 9 of
[radiant-actuator.md](radiant-actuator.md) (section 16.3), with the entries of section
3.5. Per-gear index positions and limit positions are manufacturer
parameters in v1, promoted once two makers have exposed them
(future-components section 2.1, rule 3).

| Id | Parameter | Type, unit | Range | Default |
|---|---|---|---|---|
| 16 | Gear count (M) | uint8 | 1 to declaration 16 byte 4 | Not set (`0xFF`): *not configured* |
| 17 | Gear table entry (O, bit 16): one value per gear, as declaration 18 bytes 2-6 | List | | The maker's |
| 18 | Trim offset (O, bit 17) | sint8, trim steps | ± declaration 19 byte 2 | 0 |
| 19 | Hold delay | uint8, 10 ms | 20-200 (0.2-2 s) | **50 (500 ms)** |
| 20 | Repeat interval | uint8, 10 ms | The keep-alive interval (declaration 17 byte 4) to 100 (1 s) | **20 (200 ms)** |
| 21 | Maximum shifts per hold, the press's own step included (1 = a hold never repeats) | uint8 | 1 to declaration 16 byte 4 | **3** |
| 22 | Chord window | uint8, 10 ms | 2-20 (20-200 ms) | **6 (60 ms)** |
| 23 | Automatic chord entry (section 3.5, rule 5): 0 off, 1 on | uint8 | 0-1 | **1** |
| 24 | Long press time | uint8, 10 ms | 20-200 (0.2-2 s) | **50 (500 ms)** |
| 25 | Double press window: from the first press's *released* to the second *pressed* | uint8, 10 ms | 10-100 (0.1-1 s) | **30 (300 ms)** |
| 26 | Low-battery threshold (section 6, rule 2): a warning below it; the critical threshold is half of it unless the maker set one | uint8, 1 % | 1-50 | The maker's |

**The trim survives a restart** (owner ruling 2026-12-26). Parameter 18, page
2 and the trim in use are always the same value; it is stored once no `TRIM`
came for a few seconds (5 s in this project's code), so if it restarts
before that, the trim stored earlier is back. A stored value beyond
declaration 19 byte 2 counts as 0. What a front gear changer works out from
the heard rear gear (section 3.7) is not part of it and is not stored.

Every timing is measured at the gear changer, on the arrival of the
messages. **The bold defaults are one common preset** (section 3.5), so two
makers' gear changers feel alike out of the box. With the keep-alive
interval of declaration 17 (recommended 100 ms), they are:

| Timing | Default | Where it comes from |
|---|---|---|
| Hold keep-alive interval | 100 ms | A *held* costs the lever one beacon wait (5 ms of receive awake, `2026-12-14-act-0b-transport.md`, lever radio time). 100 ms gives every repeat a fresh *held* (section 3.5, rule 2) at a tenth of a press's radio cost per second |
| End of a gesture with no *held* or *released* | 3 intervals: 300 ms | The momentary rule of actuator section 9 |
| Hold delay | 500 ms | Well beyond a tap: a tap's press and release arrive with the same link delay, whose spread was at most 11 ms awake (P50 7.4, max 18.3 ms) and 20-28 ms with the gear changer's BLE busy (P95 18-20 ms, `2026-12-14-act-0b-transport.md`; `2026-12-15-act-link.md`). So a radio cannot turn a tap into a hold. 500 ms is also the long press of most platforms |
| Repeat interval | 200 ms | Longer than a modelled 60 ms gear move plus an awake P99 of 15 ms, so each repeat starts on a settled gear and never queues (section 3.9: a repeat is never stored while busy). Two keep-alives arrive per repeat, so one lost *held* does not stall it |
| Maximum shifts per hold | 3 | SRAM's middle multi-shift setting (section 14). The cap also bounds a hold whose release is lost, beside the one-step rule of section 3.5, rule 2 |
| Long press time | 500 ms | The hold delay, so a long press and a hold feel the same |
| Double press window | 300 ms | The window of the implementations found (section 14, Matter). Off by default: it delays only a function that has a double-press entry |
| Chord window | 60 ms | The bench showed the window is the whole cost of a chord entry: P95 51.6 ms at 40 ms and 91.6 ms at 80 ms, about 12 ms above the window (`2026-12-14-act-0b-transport.md`, shifting figures). 60 ms gives an expected P95 near 72 ms, and leaves 30-40 ms for the rider's two thumbs after the link's own spread of up to 20-28 ms. Chord reliability itself was not run; bench block B8 records it |
| Maximum age of an input | The larger of 1 s and four standby intervals: 1 s with the recommended 250 ms | Section 8. The bench's worst first press out of 4 Hz standby was 644 ms (P95 243 ms), and 446 ms with BLE busy |
| Waiting steps | 2 recommended (at least 1, declaration 17 byte 5) | No step was blocked by the bound at one press every 150-450 ms; two keeps a burst of three fast taps whole |

### 5.6 What a lever says about itself, and what it is told

A lever is a controller, so it has no discovery pages. It describes itself
**once, when it pairs**, in a *control description*, and sends it again
only when its revision changes:

| Field | Meaning |
|---|---|
| Revision | Raised whenever the description changes |
| Side | Left, right, centre, not stated. A hint only |
| Maker and model | As pages 80 and 81 give them |
| Controls | Up to 16 records: the control id and its suggested function |

The gear changer keeps the description with the slot. A list of functions
alone could not tell two controls with the same suggestion apart, which is
why each control has its id. The record bytes and their bounds are the
common model's ([radiant-actuator.md](radiant-actuator.md) section
16.4).

`Request Control`, the first command of every session, then carries only
the description's revision and the lever's battery (a level in % and a
status: ok, low, critical). It runs in the background: the first press
made after a restart is not held up by it, nor by maker and model data
(owner ruling 2026-12-19).

**The gear changer answers with the resolved assignments**: for each
control, the action, the target gear changer and the patterns it listens
for, or *no assignment*. A lever or an app can read them again by query.

The gear changer shows each lever in its controller table (page 52) and,
for a primary that runs it, in the `0x22` leader's component pages. So a
head unit shows a lever's low battery before it stops, without the lever
running a channel for it. A coin cell gives little warning, so the status
matters more than the percentage.

---

## 6. Failure behaviour and guards

The gear changer enforces these itself, whoever commands it.

1. **Communication loss: hold the gear.** Nothing moves when levers go
   quiet. Only a hold in progress ends (section 3.5, rule 2).
2. **Low battery: a warning; critical battery: hold the gear** (owner
   rulings 44 and 45, 2026-12-19). Below the low threshold (parameter 26)
   the battery is a warning: the rider's shifts are taken, and only the
   automatic shifts (section 3.8) wait. Below the critical threshold new
   shifts are *blocked: battery*, and a shift in progress finishes (a
   derailleur stopped between sprockets drops the chain). The critical
   threshold is the maker's; unset, it is half of the low one (rounded
   down, at least 1 %) and follows parameter 26 when that changes. A
   critical threshold the maker set stays below the low one: at or above
   it, it is taken as low - 1. A maker may declare a last shift to a
   chosen gear before that point. The gear is never lost because power
   went.
3. **A local control is the maker's choice** (owner ruling 2026-12-14): a
   way to change gear at the gear changer with no lever, no app and no
   radio. It may be a button (SRAM's rear derailleur shifts harder on one
   press of its button and easier on two) or a mechanical release
   (Campagnolo's). Among the systems looked at, only SRAM's has a button
   that shifts (section 14). A gear changer
   **declares** whether it has one (declaration 16, feature bit 20), so a
   rider, a shop or a head unit can see it. Where fitted, it is what gets
   a rider home with a dead lever, a jammed band or a lost pairing. The
   grammar is the maker's.
4. **Impact release.** A gear changer that disengages its motor on impact
   raises a fault, reports the basis *unknown*, and refuses shifts until
   `RECOVER`, or a local control where one is fitted, re-engages it.
   Recovery clears that fault alone (the record *not working, mechanism,
   disconnected*, severity 2, part 5, failure 3, that the gear changer
   raises on impact: the motor let go of the linkage; owner ruling 22,
   2026-12-19).
   Any other present fault stays, and the shifts it blocks stay blocked
   until it clears.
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
- **Jamming** cannot be prevented by a protocol. The answer is rule 1 of
  section 6: the gear holds. A local control, where the maker fits one
  (rule 3), still works.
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
  Shifting has **no latency gate of its own** (owner ruling 2026-12-14):
  the only gate is the dropper's in Phase 0B. A maker declares its class
  with the chord off. No source gives a measured radio latency for a
  shipping groupset. The
  SRAM patent's scheme (the gear changer listens 5 ms in every 50 ms and
  the lever repeats for 100 ms) bounds its own link at about 50 ms. The
  mechanical shift that follows takes 100 ms or more. Class A is not
  needed.
- **Link choice and target** (owner ruling 2026-12-14, after the Phase 0B
  bench, `docs/evidence/bench/2026-12-14-act-0b-transport.md`). Shifting
  leans towards links that measured a **P95 of 50 ms or less**, and **aims
  for single-digit millisecond transmission latency**. On the bench that
  is a BLE connection (P95 17 ms, P50 7-10 ms) or a RadiANT channel held
  open at 64 Hz (P95 18-23 ms, P50 10-11 ms). An 8 Hz channel (P95
  117 ms), a channel opened per press (P95 70 ms) and an advertising burst
  (P95 42-60 ms) are outside it. No link yet reaches a single-digit P50
  with the other radio busy. It is a preference and a target, not a gate
  (ruling 14 stands).
- **The lever is a coin-cell device** with a life measured in years (one to
  four in the products found). It transmits only when pressed, in short
  frames, and stops at the input's maximum age.
- **The gear changer beacons and listens in every slot while it is awake.**
  That is its main radio cost, and it is why shipping derailleurs sleep. The
  wake sources and the awake time are declared (section 5.3).
- **Standby** (owner ruling 2026-12-15). The recommended gear changer needs
  no sensor: it stays awake for **30 minutes after the last accepted input**
  and then beacons at **4 Hz**. So nearly every shift of a ride is a fast
  one. The first shift, and one after half an hour without any, waits for a
  standby beacon. On an indoor trainer each shift restarts the time, as
  anywhere else. Both figures are defaults: a maker declares its own.
  **Whether a gear changer has a motion sensor is the maker's decision**,
  and not a matter for this protocol. One that has it may declare motion as
  a wake source too. A lever needs to know nothing about it.
- **A lever keeps a press alive for at least four standby beacons**, and
  never for less than 1 s: the input's maximum age is the larger of the two.
  Four, because a beacon can be missed and the acknowledgement can be lost.
  It reads the interval from the declaration when it pairs. For a gear
  changer that declares none it uses 1 s.
- **Two levers pressed together** (proposed, 2026-12-26). The first try goes at
  once. One that was not acknowledged goes again after a number of beacons
  that depends on the lever's slot, and one that was acknowledged never does. A
  press that was given up, refused or not confirmed is shown to the rider. The
  whole rule, with vectors, is in
  [actuator section 14.4.1](radiant-actuator.md#1441-what-a-lever-does-until-a-press-has-ended).
- **Many systems side by side.** A start line has a hundred drivetrains in
  radio range. The SRAM patent has the lever listen first and add jitter to
  its repeats. Phase 0B runs its remote test once with several pairs on
  the bench at once, and records the result. It is not a gate.
- **A primary's forwarding hop** adds to a front shift, which is the slow
  shift anyway. It is measured once and recorded, not tuned.
- **Which radio** (owner, 2026-12-15). **A lever and a gear changer that
  both have both radios pair over BLE** (guideline
  [section 5.5](radiant-dual-radio.md#55-pairing-a-controller-with-a-component)).
  The gear changer still broadcasts its state over RadiANT, for displays
  and for other components. **A product with both links pairs with
  everything**, and that is the recommended build: mixing freely is the
  least confusing for riders. A maker may ship one radio only. It must
  then say which on the product and declare it, because a rider cannot
  otherwise tell why two parts will not pair. No single link is mandatory.
  A gear changer that speaks RadiANT always accepts a lever that sleeps
  between presses (`ri`) and never requires one (guideline
  [section 5.4](radiant-dual-radio.md#54-mixing-controllers-and-components)).
- **Shorter BLE connection intervals, when both ends have them** (owner,
  2026-12-15). Bluetooth 6.2 allows intervals below 7.5 ms. A lever and a
  gear changer linked by BLE **should** use them when both support them and
  the gear changer's radio has the time. It is an optional speed-up:
  - The link starts at 7.5 ms or longer, as Bluetooth requires, and asks
    for the shorter interval afterwards. If the other end lacks the feature
    or refuses, the link stays as it was and shifting works the same.
  - The latency class is declared **without** it, so a rider's mix of parts
    never falls below what was declared.
  - The lever sleeps through events with peripheral latency and may still
    send at the next event after a press, so a press needs no change of
    interval. The gear changer has to listen at every event, which costs it
    power while awake.
  - A coin-cell lever **should not** hold a short interval while the bike is
    idle. Bluetooth lets a peripheral skip at most 499 events in a row, so
    it must wake at least every 0.6 s at 1.25 ms, against up to 3.75 s at
    7.5 ms. In standby the link goes to a slow interval (250 ms), or uses
    subrating. The link ends after a period without use that the maker
    sets, for example 20 minutes, and not after each shift: a press on a
    closed link makes it again, and the gear changer has to scan for it,
    which costs it far more than a held link.
  - A gear changer that also runs RadiANT picks an interval that leaves room
    for its RadiANT slots, or stays at 7.5 ms.
  - The gain is a few milliseconds. On the bench a press took P50 3.5 and
    P95 4.8 ms at 1.25 ms, against 6.3 and 9.8 ms at 7.5 ms. The gear
    changer's radio was on for 13.9 % of the time instead of 1.3 %, and the
    lever's idle radio time was five times as long
    ([record](evidence/bench/2026-12-15-act-link.md)). The controller
    refused 750 us.
- **What the bench records** (no gate; owner ruling 2026-12-14). With the
  latency definition of the guideline, from the physical input to the
  actuator interface: an awake direct tap; a rear tap with a chord entry
  present; a forwarded front shift; and the first press after sleep, each
  with every wait included. For each: P95 and P99, missed inputs, extra
  steps, wrong direction, time to a settled gear and radio energy, with
  busy radios and with pairs nearby. Missed presses are counted beside the
  percentiles, because a good percentile among the shifts that happened
  can hide the ones that did not. The figures set the chord window, the
  repeat timing, the maximum age and the number of waiting steps.
- **What the bench found** (2026-12-15, spike link `ri`: the lever is closed
  between presses and answers the first beacon of a 120 Hz gear changer;
  record `docs/evidence/bench/2026-12-14-act-0b-transport.md`). These are
  findings for the owner, not rulings:
  - An awake direct tap takes P50 7.4 ms and P95 11.4 ms (0 missed of
    200). With the gear changer's BLE busy it is P95 18-20 ms.
  - A chord entry costs exactly its window: P95 51.6 ms at 40 ms and
    91.6 ms at 80 ms.
  - A forwarded front shift takes P95 28.0 ms when the primary sends it on
    its own channel, which the front derailleur tracks for trim anyway. A
    second channel on the primary, searching for the member, did not sync
    beside a 120 Hz master.
  - That figure needs the member to listen to every slot. Listening at 8190
    counts it was P95 258 ms. A member that follows its primary (section
    5.1) kept the 28 ms, and in standby its receiver was on 0.11 % of the
    time, against 77 % for one that stays at 273 counts.
  - The first front shift out of standby waits twice, for the primary's
    beacon and then for the member's slot: P50 380 ms, P95 499 ms and at
    most 732 ms (0 missed of 100).
  - A press that finds the gear changer in standby waits for its beacon:
    P95 243 ms and at most 644 ms at 4 Hz (0 missed of 400), P95 121 ms at
    8 Hz (0 of 200). Awake, the gear changer's radio is on for 9.9 % of the time,
    and in 4 Hz standby for 0.33 %.
  - With the gear changer's BLE busy, about one standby beacon in nine gives
    way to it, and the press waits for the next: P95 363 ms and at most
    446 ms at 4 Hz (0 missed of 200). Four beacons of press life are enough.
  - **Two 120 Hz gear changers on the same RF channel collide** for tens of
    seconds at a time. P99 went from 15 ms to 0.6-0.8 s and 1 % of presses
    were lost. On separate RF channels they do not disturb each other.
    A second run with 72 random alignments lost the same 1 %
    ([record](evidence/bench/2026-12-16-two-pairs.md)). Every drivetrain
    still uses RF 57 by owner ruling, and the timing offset is to keep two
    of them apart ([actuator section 13.1.1](radiant-actuator.md), proposed
    until its bench passes).
  - The lever's radio time per awake press is about 5 ms of receive and
    one frame of transmit.
  - No missed press, extra step or wrong direction in any arm on its own
    RF channel.
- **`ri` beside a held BLE link** (2026-12-15,
  [record](evidence/bench/2026-12-15-act-link.md)). An awake press over BLE
  takes P50 6.3 and P95 9.8 ms, over `ri` in the same sitting 10.9 and 16.3 ms.
  The gear changer's radio is on for 1.3 % of the time over BLE and 9.8 % over
  `ri`. The lever's is on for 0.9 s an idle hour and 0.35 ms a press over BLE, and
  for nothing and 5.3 ms over `ri`. BLE is the default for parts that have
  both (ruling 17).
- **Forwarding over BLE or RadiANT** (2026-12-16,
  [record](evidence/bench/2026-12-16-act-forward.md)), with the lever on BLE.
  Beside a phone link a front shift takes P95 48-50 ms over BLE and 43-49 ms
  over RadiANT, and none were lost. The rear gear changer's radio is on for
  1.6 % of the time with BLE and 5.9 % with RadiANT, which needs its 120 Hz
  beacon. Two gear changers that both have BLE use it (ruling 18).
  **The saving needs the lever on BLE too.** A RadiANT-only lever keeps the
  rear gear changer's 120 Hz beacon running whatever the second link is.
  That mix has not been benched.

---

## 9. The stock Shifting profile beside it

A drivetrain's **primary**, or a lone gear changer, **may** run the `0x22`
leader of [device-profiles.md](device-profiles.md) section 3.20 on its own
device number, as a tire actuator may run the stock tire pressure profile.
It is the maker's choice (owner ruling 2026-12-14): it costs a second
channel, and it is what shows gears on the head units of today. When it
runs, it is filled this way:

| `0x22` | Filled from |
|---|---|
| Page 1 gears and totals | The gear state of each gear changer, converted to that profile's numbering |
| Page 1 invalid and failed counts | Page 2 of each gear changer |
| Page 2 events, function sets 1-8 | *Auxiliary 1-8* inputs, with the press type (single, double, long) as the gear changer timed it. This is how a hood button turns a head unit's page, as it does on today's groupsets |
| Page 4 trim | The trim offset |
| Pages 78, 79, 82 per component | Each gear changer, and each lever from its `Request Control` data |

On a primary with a RadiANT member the channel is closed and opened again when
its slot comes beside the primary's standby beacon (section 5.1.1), at most about
once in 14 minutes. A head unit searches once then.

The kind's own pages are authoritative. A head unit that knows only `0x22`
loses nothing it has today, on a drivetrain that runs the leader.

A member's gear state reaches the primary as its page 1 and page 2. The
member sends them when they change, and sends them again at least every
1 s while they do not. Each page keeps its own age at the primary, and a
page older than 3 s is not used: the leader then reports that gear
changer's gear as unknown. The refresh keeps a steady front gear known
for as long as the link works. The 3 s limit still applies when the
member is really lost (review 2026-12-19). This is the reference
forwarding link's behaviour (`apps/equipment`), not a wire change.

## 10. BLE binding

One *Equipment Component Service* instance per gear changer, kind 7.
`Gear Changer Data` (read, notify) carries page 1's fields always and the
others behind flags. All fields are little-endian, with the units, ranges
and sentinels of section 5.2; reserved bits are 0. There is no SEQ: one
notification is one snapshot.

| Bytes | Field |
|---|---|
| 0-1 | Flags, uint16. Bit 0 More Data, always 0 (the value is never split). Bit 1 counters group present. Bit 2 measurement records present. Bits 3-15 reserved |
| 2 | Bits 0-3 mode (page 1 byte 1 bits 4-7). Bits 4-7 reserved |
| 3 | Current gear (page 1 byte 2) |
| 4 | Requested gear (page 1 byte 3) |
| 5 | Gear count (page 1 byte 4) |
| 6 | State bits (page 1 byte 5) |
| 7 | Shift count and last procedure (page 1 byte 6) |
| Counters group, 7 bytes, flag bit 1 | Bit 0: an automatic shift has happened in this session (page 2 byte 1 bit 4), bits 1-7 reserved; trim offset, sint8; refused at the easier limit; refused at the harder limit; failed shifts; decision reason; source (page 2 bytes 2-7) |
| Records group, flag bit 2 (feature bit 18) | A count n, uint8, then n records of 6 bytes each (page 3 bytes 1-6: quantity id, value, validity, age) |

The fixed part and the counters are 15 bytes. At an ATT MTU of 23 a device
sends the records group in a notification of its own, beside the fixed
part. It notifies on a change of gear, target, mode or state bits, and a
client reads the value once after enabling notifications.

The Control Point carries the same opcodes, `INPUT` included, on a
bonded link, with no application tag (guideline section 4.1). A phone
reaches class C or D, so it configures and does not shift in anger. Which
radio a lever uses is the maker's choice, with both recommended (section
8).

## 11. What a first device must have, and the reference devices

| | Level | Gear changer |
|---|---|---|
| Live data | **M** | Pages 1 and 2 |
| | **O** | Measurement records; gear table |
| Control | **M** | `INPUT` with the default map and the gesture rules of section 3.4, `SHIFT`, `SET_GEAR`, `STOP`, steps added to the target (section 3.9), gear count |
| | **O** | `TRIM`, automatic mode, the chord, input map entries beyond the default map, a local control, teach by buttons, the `0x22` leader |
| | **C** | `RECOVER` (with an impact release); `TOGGLE` (with two gears); the primary function (to forward); accepting routed shifts (to be a member) |
| Declarations | **M** | Gear changer, wake and hold (16, 17), power source (common 4) |
| Guards | **M** | Section 6. Whether a local control is fitted is declared |
| Common | **M** | Fault, battery, discovery, authenticated control, the controller table |

A **lever** must: pair in a window; have at least one shift control that
can be assigned; give every control a fixed id; keep its counter across a
battery swap (actuator section 6); send *pressed*, *held* and *released*
with the press id, and no *held* before its *pressed* is answered; send
its control description when it pairs; and keep a press alive for at least
four of the gear changer's standby beacons (section 8), and no longer than
its maximum age. On page 35 it also waits between its tries, and shows the
rider a press that did not arrive or may not have, as actuator section 14.4.1
says (proposed).

The manual of a gear changer says: after a battery change, press until it shifts.

Simulated reference devices, each on both radios, with scenario traces as
in future-components section 6:

| # | Device | What it exercises |
|---|---|---|
| 1 | Two-button lever | Inputs, holds, a lost release, a retried press, a battery swap |
| 2 | One-button lever, left and right | The chord |
| 3 | Rear derailleur with the primary function | The default map, multi-shift, limits, forwarding, the `0x22` leader |
| 4 | Front derailleur from "another maker" | A member driven by standard commands; trim from a heard rear gear; a stale rear gear |
| 5 | Hub gear | Shifts while stationary, a ratio table, no group |

**Acceptance: what the rider gets, not that it pairs.** The lever and
gear changer models are written apart, from this document alone, and run
against the same traces. Makers are swapped at each end, and a third
maker's front derailleur is added. Each trial compares targets, the start
of each move, terminal results and reported gears. **Any duplicate shift
or shift in the wrong direction fails the trace.** The RadiANT and BLE
implementations must produce identical outcomes for every trace.

| Trial | What must be seen |
|---|---|
| Two identical one-button pods, paired in either order | With sides declared, opposite directions at once. With none, *no usable assignment* is shown, and teach or an app gives them opposite directions. Removing one leaves the other as it was |
| A four-button lever on a lone rear, then a front is added | The rear works at once. The front controls show as unassigned. Once routing is on, each tap gives one front move |
| Direct pairing to a front, a rear and a hub in turn | *Harder* raises the ratio on each. At the limit nothing moves, with one refusal for each tap |
| Two fast taps from gear 4; then again one gear below the top | Gear 6 in the first run. In the second, the top gear and one *at limit* refusal |
| The answer is lost and the press is repeated; the release is lost; an old *held* arrives | A short tap gives one step. A gesture that expired never starts again |
| A hold whose release is lost just before a repeat is due | At most one extra step (section 3.5, rule 2). The number seen is recorded |
| A 12-speed rear is swapped for a configured 11-speed rear, and the same lever is paired again | The same controls work, with nothing changed on the lever |
| The press is lost and its release arrives | One step, no hold. With a long press entry and an age of the long press time or more: no step, and the lever is answered *expired* |
| A chord just inside the window, and just outside; then a third pod | Inside: one front change and no rear shift. Outside: two separate inputs. The third pod cannot cause a front change |
| The member's answer is lost after the front moved | No second toggle. The recovered result, or *failed: timeout*, and never a success that was not seen |
| The lever's battery is swapped; the gear changer restarts; it wakes from sleep | No shift nobody asked for. The outcome and the delay of the first press are recorded for each case |
| The rear gear goes stale while the front is trimmed | Neutral trim and no front shift. Trim resumes only on a fresh value |

---

## 12. What the common model gains

1. **An *Input* command class**: a controller reports a function pressed,
   held or released, and the component maps it. **For every kind** (owner
   ruling 2026-12-14), so one pod serves a dropper (function *primary*:
   release), a lockout and a tire step. Generic function ids are allocated
   with the kinds' at Phase 1, and so is the input map of section 3.5 as a
   common parameter format.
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
7. **Possession is the authority** (section 4; owner ruling 2026-12-14):
   a controller gets the role its window was opened for, and a
   configuration window always grants the configuration role. This
   replaces *the first paired owns* in actuator section 10.2, for every
   kind.
8. **Control ids and gestures in the *Input* class** (section 3.4): a
   control id beside the function, a press id that ties *held* and
   *released* to their press, and the rules for lost, late and repeated
   messages. They belong to the class, so they hold for every kind.
9. **Relative steps that add to a target** (section 3.9), as a declared
   exception to "a new motion supersedes" in actuator section 6.
10. **A forwarded rider input** that keeps the rider's rank at a group
    member (section 3.6).
11. **Teach by buttons**, with one grammar (section 4), and room kept in
    the controller table by role.

**Folded in (Phase 1a, 2026-12-18).** Items 1-11 are normative in
[radiant-actuator.md](radiant-actuator.md): 1 in sections 8, 16.1 and 16.3;
2 in 16.4; 3 in 12.10; 4 in 12.3; 5 in 12.21 and 15.5; 6 in 12.14; 7 in
12.20; 8 in 16.1, 16.2 and 14.4; 9 in 6 and 12.14; 10 in 12.7 and 12.10;
11 in 16.6 (the grammar) and 12.20. Section 27 there maps them all.

## 13. Owner rulings (2026-12-14)

The ten questions of the first draft, and one the owner added, as the
owner answered them. The text above already says each.

| # | Question | Ruling |
|---|---|---|
| 1 | Shape | **Kind 7 *gear changer* on one type `0x67`.** The stock Shifting `0x22` is not extended. Running its leader beside the kind is **the maker's choice** (sections 1, 9) |
| 2 | What a lever sends | **Raw inputs**: a function, pressed, held or released. The gear changer times and maps them. A lever may still send shift commands (section 3.3) |
| 3 | The *Input* class | **For every kind**, written into the actuator specification at Phase 1 (its section 16) |
| 4 | One lever, two gear changers | **An optional primary that forwards, with direct pairing always allowed.** The shared frame is looked at only if the bench shows the hop to be a problem (section 3.6) |
| 5 | The default map | **As drafted.** A press shifts at once, a hold repeats up to a limit, and the chord is on by default only when the group has a front gear changer and no lever offers a front function (section 3.5) |
| 6 | Who may configure | **Possession always grants.** A controller gets the role its window was opened for; a configuration window grants the configuration role even when another app holds it; a lever gets the rider remote role, first or not. Replaces *the first paired owns*, for every kind (section 4; actuator section 10.2) |
| 7 | A local control | **The maker's choice**, declared (section 6) |
| 8 | Gear numbering | **From 0 at the easiest gear.** A display shows the gear plus one (section 3.2) |
| 9 | Latency | **Class B expected, no gate of its own**, and one recorded bench run with several pairs side by side (section 8). After Phase 0B: lean towards links with a P95 of 50 ms or less, and aim for single-digit millisecond transmission latency (section 8) |
| 10 | When | **A full phase of the actuator plan**: the specification at Phase 1, the five reference devices at Phase 2, firmware as its own phase after suspension, and the several-pairs run in Phase 0B |
| 11 | How much a rider can remap (the owner's question) | **The full pattern map**: (lever, control, pattern) → action, with press, long press, double press and chord. Patterns that delay a press are off by default. The format is standard; taking more than the default map is optional (section 3.5) |

**After the interoperability review** (2026-12-14). Four of its points
needed the owner:

| # | Question | Ruling |
|---|---|---|
| 12 | One mandatory lever link at both ends | **No single link is mandatory.** RadiANT is preferred, BLE is allowed, and a product with both is recommended because it pairs with everything. A maker may ship one radio and must then say so (section 8). The preference for RadiANT is replaced by ruling 17 |
| 13 | The chord: on by default, or only by an explicit setup step | **No front gear changer, no chord and no wait.** With one, the default stays (ruling 5), made stable: decided once, written as an entry that names its two controls, and changed only by a setup action. The owner called this acceptable, not preferred (section 3.5) |
| 14 | 50 ms as a pass criterion | **Recorded, not a gate** (ruling 9 stands). The bench records the review's full breakdown (section 8) |
| 15 | Assigning controls with buttons alone | **Optional, with one standard grammar** fixed at Phase 1 (section 4) |

**After the lever link was built** (2026-12-15):

| # | Question | Ruling |
|---|---|---|
| 16 | What wakes a gear changer | **A standby beacon, and fast after a shift**: 4 Hz in standby and 120 Hz for 30 minutes after the last input, as recommended defaults (sections 5.1, 8). A motion sensor is **the maker's decision**, not the protocol's |
| 17 | The default link when both parts have both radios | **BLE**, held while in use and ended after a period without use that the maker sets, for example 20 minutes. Every gear changer that speaks RadiANT still accepts an `ri` lever (section 8) |

**After the forwarding bench** (2026-12-16):

| # | Question | Ruling |
|---|---|---|
| 18 | The link between two gear changers | **BLE when both have it, otherwise RadiANT** (section 3.6). Plenty of parts are expected to have BLE at one end only or not at all, because RadiANT alone avoids the cost of BLE qualification, so the RadiANT path gets the same care |

Taken from the review without a ruling, because they are corrections or
make the behaviour definite: a control id for every button and a map keyed
by it (sections 3.4, 3.5, 5.6); press ids and the gesture rules, the lost
press included (section 3.4); a fresh *held* for every repeat (section
3.5); steps added to the target, where the first draft would have turned
two quick taps into one shift (section 3.9); one route for each control,
the rider's rank on a forwarded input, the member's result and the
member's toggle (section 3.6); a control description sent once, and
resolved assignments returned (section 5.6); the readiness states and the
room kept in the table (section 4); and outcome trials in place of "it
shifts" (section 11). A last pass on 2026-12-15 added the bound of one extra
step after a lost release (section 3.5), which the draft had put at none, the
press id's wrap as an open item (section 3.4), a joining press that shifts
nothing (section 4), and two trials (section 11). The review's point that the first lever must not
become the owner was already met by ruling 6.

Not taken: a chord that is never on until the rider selects it, a latency
gate, and one mandatory link (rulings 13, 14 and 12).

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
  Fact: the AXS rear derailleur's own button shifts it, one press to a
  harder gear and two quick presses to an easier one; the front
  derailleur's button moves it to the other ring.
  <https://www.sram.com/en/learn/axs-buttons-explained>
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

Second round, for the owner's rulings (2026-12-14):

- Fact: gear numbers in FIT gear-change events are "1 is innermost", for
  the front and the rear, and 0 is invalid; the FIT bike profile's tooth
  arrays say "0 is innermost" (the FIT profile as mirrored in the
  documentation of the Rust `fit` crate, version 0.2.0, on docs.rs, and
  Garmin's Python SDK for the second). SRAM's instructions for a Garmin
  head unit give gear 1 as the largest sprocket and the small ring (SRAM's
  page on pairing Garmin and Wahoo head units). A Rohloff hub's gear 1 is
  its lowest (Wikipedia, "Rohloff Speedhub"). Zwift's gear 1 is its lowest
  ratio (a Slowtwitch article on Zwift's virtual shifting).
- Fact: Garmin Edge 530 and 830 firmware once showed the front gear of a
  Campagnolo EPS system inverted over ANT+ Shifting, a numbering mismatch
  fixed in a later build (Garmin forum thread "bug with campagnolo eps").
- Not found: which sprocket the Shimano and SRAM apps call 1, and how
  Wahoo numbers gears.
- Fact: Matter's Switch cluster has the switch decide long and multiple
  presses and send them as events, and leaves the long-press time to the
  maker ("manufacturer-determined", the specification text carried in the
  matter.js type definitions). A single press is not final until the
  multi-press window closes, about 300 ms in the implementations found
  (search result). An open issue on the reference implementation records
  that the end of a multi-press can overlap the next press.
  <https://github.com/project-chip/connectedhomeip/issues/33328>. A Zigbee
  Green Power switch sends only press and release, and the receiver times
  them (Zigbee2MQTT's device page for the EnOcean PTM 215Z). Users of
  double-press switches report waiting out the window before a single
  press acts (search result).
- Not found: the ANT+ Controls profile's rules (member documents), and how
  Zwift's controllers report long presses.
- Fact: SRAM's two levers pressed together shift the front, and its app
  can change what that does.
  <https://www.dcrainmaker.com/2019/02/sram-red-etap-axs-hands-on-everything-to-know-about-the-smart-tech.html>.
  Wheeltop, L-Twoo and Campagnolo give each function its own button.
  <https://road.cc/content/review/l-twoo-erx-groupset-316791>
- Not found: whether an AXS derailleur shifts on the press or the release,
  and any measured wait for the second lever. Riders' reports of a slower
  shift on two-ring bikes, and one claim of 30 ms, are anecdotes (search
  results).
- Fact: hold-to-multishift is in all three big systems. SRAM: off, or 1, 2,
  3 or all gears per hold. <https://sram.com/en/life/stories/AXS_App_Top_Tips>.
  Shimano: a speed in five steps from very slow to very fast, and a limit
  on gears per hold.
  <https://road.cc/content/feature/things-didnt-know-your-electronic-groupset-could-do-307525>.
  Campagnolo: the number of sprockets per hold, in its app.
  <https://escapecollective.com/farewell-thumb-shifter-a-deep-dive-into-campagnolos-new-super-record-wireless/>
- Fact: the button on a Campagnolo Super Record Wireless rear derailleur
  shows the charge, starts an adjustment and erases the memory. It does not
  shift. On a low battery the derailleur shifts slowly, and its get-home
  means is a mechanical release by hand (Campagnolo's rear derailleur user
  manual, Rev 03, 11/2023). FSA's derailleur buttons are for power and
  pairing (Park Tool guide as above). Search result: the button of a
  Shimano 12-speed rear derailleur shows the battery, pairs, adjusts and
  changes the shift mode, and does not shift.
- Not found: a button shift on an L-Twoo, Wheeltop or Sensah derailleur.
- Fact: the SRAM app connects after a press of the component's button, and
  one phone is connected at a time (DC Rainmaker as above; SRAM's app tips
  as above). A second-hand buyer could not remove the previous owner's
  parts in the app, and fixed it by pairing again at the components.
  <https://www.trainerroad.com/forum/t/sram-axs-pairing-issue/83625>.
  Campagnolo's app needs the serial number printed on the part (its manual
  as above). The MakeShift paper notes that whoever connects to a Shimano
  derailleur can change its passkey and so keep the owner out until its
  power is cut.
- Not found: any rule for a change of owner in the SRAM or Shimano apps.

---

## 15. Phase 1 freeze decisions (2026-12-18)

The freeze settled every byte the draft left open. The rulings of section
13 are unchanged. Where the draft was open, the freeze chose the simpler
option, and the one closer to ANT+ practice:

1. **Page 1 leaves byte 7 free**, as every kind's page 1 must (owner ruling
   2026-12-17); the draft had the last procedure there. The last procedure
   is now its **state alone**, in byte 6 bits 4-7, as aero page 1 does
   (future-components section 2.7); page 33 keeps the slot. The **shift
   count is 4 bits** in byte 6 bits 0-3: page 1 reaches an observer at
   least every quarter second, and 16 gear changes do not fit in that. The
   draft's *not configured* bit (byte 5 bit 7) is dropped as a copy of
   *gear count unknown* (`0xFF`), and is reserved.
2. **Page 1 fields**: requested gear `0xFF` when no request is present;
   gear count 1-252; mode values 6-13 reserved.
3. **Page 2**: the draft's *none* (`0xFF`) for the decision reason becomes
   a flag, byte 1 bit 4 (encoding rule 4: absent is not unknown). Decision
   reasons numbered 0 other, 1 sequential, 2 compensating, 3 cadence, 4
   gradient, 5 speed, 6 protection. Source values 7-13 reserved.
4. **Page 3**: quantity 26 is the heard page 1 bytes 2 and 4, low byte
   first, so the uint16 *unknown* is a heard unknown. With several other
   members, declaration 3 lists one id 26 per member in group order.
   Quantity 27 is cadence in 0.1 rpm.
5. **Declarations 16-19**: one record each, gear table one per gear. Bounds
   added (1-252 gears and gears per command, `0xFFFF` unknown shift time
   and gear table value, trim 1-127 steps). Recommended values in
   declaration 17: awake 30 min (180), keep-alive 100 ms (10), 2 waiting
   steps, standby beacon 250 ms (50).
6. **Opcodes** `0x10` `SHIFT`, `0x11` `SET_GEAR`, `0x12` `TOGGLE`, `0x13`
   `RECOVER`, `0x14` `TRIM`, in the kind's own range `0x10`-`0x1F`.
   `INPUT`, `STOP`, `CANCEL`, `SET_MODE`, `SET_PARAMETER` and `Request
   Control` are the common model's. No command of this kind has response
   parameters.
7. **The request sequence is byte 1 of every relative command**, the byte
   after the opcode (actuator section 15.1 numbers it parameter 0) (`INPUT`,
   `SHIFT`, `TOGGLE`, `TRIM`) on both radios, so the body is the same; on
   RadiANT it is the low byte of the counter and is not used.
8. **`INPUT` body**: request sequence, control id, function, action (0
   released, 1 pressed, 2 held), press id, press age (10 ms, saturating;
   0 on *pressed* and *held*).
9. **Press id**: 8 bits, wrapping; *new* when 1-127 ahead of the newest
   accepted for that slot and control; forgotten at a change of session.
10. **`SHIFT(0)`, `TRIM(0)`** are *Invalid Parameter*.
11. **Parameters 16-26** with the input-map timing preset of section 5.5:
    keep-alive 100 ms, hold delay 500 ms, repeat 200 ms, three shifts per
    hold (the press's own step included), long press 500 ms, double press
    300 ms (from the first release), chord window 60 ms, automatic chord
    entry on, maximum input age 1 s. All timing parameters are in 10 ms.
12. **Events 16-18**: input with no action, *blocked: busy*, *blocked:
    protection*. An automatic shift is the common event 2 and faults the
    common fault events.
13. **Gear Changer Data**: 8 fixed bytes, a 7-byte counters group and a
    records group, with the records sent apart at MTU 23.

**Settled by the owner on 2026-12-18** (actuator section 11.1): every
drivetrain uses RF 57; two grids on it are separated by the 0-1 ms
per-slot timing offset, tested at bench block B8. **Not settled here.** The
chord window rests on two benched windows, not on riders: block B8 records
chord reliability. The teach-by-buttons grammar and the control
description bytes are the common model's
([radiant-actuator.md](radiant-actuator.md) sections 16.6 and 16.4).

**Reconciled with the common model** ([radiant-actuator.md](radiant-actuator.md)
Part 3) at the Phase 1 merge: `INPUT` is the common `0x08` and the `ri`
one-frame form is page 35 (section 14.4), whose 2 low press-id bits extend
to this 8-bit press id (for a *released* with no press open, the newest
press's bits mean that press: corrected 2026-12-26); `STOP`, `CANCEL`, `SET_MODE`, `SET_PARAMETER` and
`Request Control` are the common `0x05`, `0x06`, `0x07`, `0x22` and
`0x00`; kind opcodes `0x10`-`0x1F` are kind-local; the input-map format and
its pattern codes are common parameter 9 (section 16.3); parameter ids
and event codes from 16 are the kind's; pages 32-35, 48-57 and 70 are the
common layouts; and the reasons used by name (*at limit*, *busy*,
*protection*, *position unknown*, *not configured*, *reversed*) are common
reason codes (section 15.5), as *superseded* is a common lifecycle state
(section 15.4).
