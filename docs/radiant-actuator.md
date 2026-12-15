# Bicycle components: Dropper Seatpost V2 (`0x73`) and Suspension V2 (`0x74`)

**Status (2026-12-14): Phases 0A and 0C of the actuator work, with the
owner's rulings folded in (section 10.4).** Nothing here is built. Part 1 (sections 1-5) states the requirements,
the terms and the mandatory core. Part 2 (sections 6-10, Phase 0C) states
procedures, the command lifecycle, authority, failure behaviour and the
security of both radios. Byte layouts, GATT tables, opcodes and vectors
follow in Phase 1, after the transport experiment (Phase 0B) has chosen how a
command travels on RadiANT.

This document is the **normative specification** of both profiles on both
radios. It follows the design guideline
[radiant-dual-radio.md](radiant-dual-radio.md), and says where it departs
from it. The page tables will live in [device-profiles.md](device-profiles.md)
sections 3.22 and 3.23. The redefinition of these two ANT+ types is the
2026-12-14 amendment to [ADR 0008](decisions.md#adr-0008), and the
[registry](profile-registry.md#radiant-v2-redefinitions) gives the reason each
qualifies. There is **no compatibility** with the old ANT+ documents
(D00001638, D000001612). This project has no decoder for them and never will.

---

## Part 1: requirements

## 1. What a rider needs

| # | Use case | Who acts | Latency class |
|---|---|---|---|
| U1 | Drop the post before a descent; it stays down until told otherwise | Bar remote | A (20 ms) |
| U2 | Raise the post; it extends fully, or to a set height | Bar remote | A |
| U3 | Move the post to a set height (a "climb" or "trail" height) | Remote, head unit | B (50 ms) |
| U4 | Lock or firm the suspension for a climb, open it for a descent | Bar remote | B |
| U5 | Let the suspension decide by itself (automatic mode), and see why it changed | Head unit, the component itself | C (150 ms) to set, none to observe |
| U6 | One press sets fork, shock and post together ("Climb", "Descent") | Remote through a bike coordinator | B for the slowest member |
| U7 | Set up the component: sag, travel limits, release kind, pairing policy | Phone app | D (1 s) |
| U8 | Calibrate, read service counters and faults, set service mode | Shop service tool | D |
| U9 | The remote's battery dies mid-ride; the post and suspension stay safe and predictable | (none) | n/a |
| U10 | The bike is on a car rack: nothing moves however the buttons are pressed | Rider, at the component or from the app | D |
| U11 | Another rider's remote nearby never controls my bike (with windowed pairing; open pairing trades this away for motion commands, as the manufacturer declares) | (security) | n/a |
| U12 | After a ride, see what happened: releases, faults, automatic changes | Phone app, head unit, the dongle | D |
| U13 | The home dongle shows the state on MQTT, and may send a command | Bridge | D |

What follows from this:

- **Two kinds of controller.** A dedicated remote must reach class A. A phone
  reaches only class C or D (section 5.3 of the guideline). So the remote's
  link is chosen by measurement (Phase 0B), and the phone is never on the
  class A path.
- **Commands are absolute first.** A retried "drop" must not raise the post.
  `SET_POSITION(LOWERED)` is safe to repeat; `TOGGLE` is not. Relative
  commands (`STEP`, `TOGGLE`, `CYCLE`) exist as a secondary set, and each one
  carries the procedure identity that makes a retry harmless (section 6).
- **The state shown is the state reached.** Requested and actual are separate
  fields, so a head unit never shows "locked" for a fork that did not lock.
- **Silence has a defined meaning.** Every component declares what it does
  when its controllers go quiet (section 9).

## 2. Terms

| Term | Meaning |
|---|---|
| Component | One actuated part: a dropper post, a fork or a shock. One ANT device number, and on BLE one service instance |
| Controller | Anything that sends a command: a remote, a head unit, a phone app, a service tool, the dongle |
| Observer | Anything that only listens. Needs no slot, no key and no bond |
| Remote | A dedicated controller with buttons, on the bar. The only controller expected to reach class A |
| Coordinator | A controller that sends one command to several components (a preset). It lives in the dongle (RadiANT) and in the host tool (either radio) |
| Controller slot | One row of the component's controller table: {transport, identity, role}. Section 4.3 of the guideline |
| Role | What a slot may do: rider remote, bike coordinator, head unit, configuration app, service tool, observer. Section 8 |
| Authority | Which controller's intent the component follows at this moment. Section 8 |
| Session id | A random 32-bit value the component draws when it starts with no retained state: after power loss, a battery swap or a fault reset. It is kept through low-power sleep. It separates procedures of one session from the next |
| Procedure | One command and everything that happens to it, identified by (slot, session id, procedure counter). Section 6 |
| Result | The current state of a procedure: accepted, executing, completed, ... Section 7 |
| Latency class | A, B, C or D: the P95 from the controller's input to the actuator. Declared by the component |
| Communication-loss behaviour | What the component does when its controllers go quiet. Declared by the component |
| Release kind | How a dropper's release ends: latched, momentary, timed, targeted or conditional |
| Mode | The component's operating mode: riding, transport, inhibit, setup, service, storage, degraded |
| Event | A numbered entry in the component's ring of 16: a release, a fault, an automatic change |
| Open pairing | A manufacturer policy: any controller may join, with a declared default role |

Positions are in **percent** with 0 % fully lowered (or fully open for
suspension travel) and 100 % fully extended, and also in millimetres where
the component knows its travel.

## 3. The mandatory core

Every `0x73` and `0x74` component implements all of these, on every radio it
speaks:

1. **Discovery and versioning.** Feature bits, declarations, profile version,
   session id, and configuration and state revision counters. Unknown
   opcodes, pages and ids are skipped (guideline section 3).
2. **Authenticated control.** Every command that changes physical state is
   authenticated: a bond on BLE, a tag on RadiANT. There are no exceptions,
   open pairing included (section 10). Under open pairing the credential is
   free to take, so what protects the rider there is the role limit and the
   reserved slots of section 10.2, not secrecy.
3. **Command lifecycle and results.** Every command gets a result, and every
   change of that result is reported (section 7).
4. **Actual state.** Mode, position (or setting) reached, and whether it is
   moving.
5. **Battery.** Battery Service on BLE, page 82 on RadiANT.
6. **Fault and degraded reporting.** A fault field on the state page and in
   Data, and a fault event.
7. **Controller pairing and removal.** The controller table, physical-action
   pairing, per-slot removal (section 8).
8. **Declared latency class**, per radio.
9. **Declared communication-loss behaviour** (section 9).
10. **Any link, none required** (owner ruling 2026-12-15). On RadiANT it
    accepts a command from a paired remote that sleeps between presses and
    answers one beacon (`ri`), as well as from one that keeps the channel
    open. It never requires `ri`, and BLE controllers get the same functions
    where it speaks BLE. Guideline
    [section 5.4](radiant-dual-radio.md#54-mixing-controllers-and-components)
    has the rules.

## 4. Optional groups

Each has a feature bit. A controller reads the bits before it uses a group.
Bit numbers are provisional until Phase 1.

| Bit | Group | Notes |
|---|---|---|
| 0 | Position sensing | Height or travel measured, not inferred |
| 1 | Automatic mode | The component changes its own setting; each change carries a decision reason |
| 2 | Adjustable parameters | Parameter descriptors, get and set |
| 3 | Powered movement | Can move to a target by itself (a powered post or an electronic damper), not only release |
| 4 | Presets | Stored named settings, `APPLY_PRESET`, `RESTORE_PREVIOUS` |
| 5 | Group coordination | Member of a bike-wide group with a group id |
| 6 | Event history | RACP on BLE, page 70 on RadiANT, ring of 16 |
| 7 | Statistics | Layout only in this plan; nothing aggregates |
| 8 | Recording sessions | Reserved |
| 9-15 | Reserved | |
| 16-23 | Dropper only | Release kinds supported (latched, momentary, timed, targeted, conditional) |
| 24-31 | Suspension only | Semantic positions supported (Open, Support, Firm, Lock, Custom) |

## 5. One service family

**One *Equipment Component Service*, one instance per component** (owner
rulings 2026-12-14). The alternative was two services, a Seatpost Service
and a Suspension Service.

The name does not say "bicycle" on purpose. The same model may serve other
sports and motor sports, so the service and its shared characteristics
(`Equipment Component Feature`, `Control Point`, `Status`) are neutral, and
each kind keeps its own specific name. The roles of section 8 keep their
cycling names (rider remote, head unit): a role is a code, and a driver's
remote takes the same code as a rider's.

- **What is shared is most of it.** Feature, Control Point, Status, RACP and
  Event are the same for every component kind. Only the Data characteristic
  and the range characteristics differ (`Seatpost Data`, `Suspension Data`).
  FTMS is the precedent: one service, a Data characteristic per machine type.
- **A future kind adds a characteristic, not a service.** An electronic
  derailleur clutch, a height-adjustable stem: a new Data characteristic, one
  more registry row, and the same control code. The first future kinds, a
  reporting disc brake, an active aero element and a tire pressure
  actuator, are drafted in
  [radiant-future-components.md](radiant-future-components.md) as a design
  check of this model.
- **A box that drives several components** (one controller unit for fork and
  shock) exposes one service instance per component. GATT allows more than one
  instance of a service. On RadiANT each component keeps its own device number,
  the plan's rule, so the two radios match one for one.
- **What two services would buy:** a phone scanning for "a seatpost" by
  service UUID. The Feature characteristic's kind field and the advertised
  Appearance give that too.

**Provisional RadiANT page map** (old page numbers kept, new content):

| Page | Family | Content | BLE counterpart |
|---|---|---|---|
| 1 (dropper), 16 (suspension) | State | Main field group | Data, first flag group |
| 2-3, 17-20 | State | Further field groups (motion, pressure, travel window, counters, decision inputs) | Data, further flag groups |
| 32 | Control | Opcode, parameters, RadiANT authentication trailer (carriage chosen in Phase 0B) | Control Point write |
| 33 | Results | Response, procedure state | Control Point response, Status |
| 34 | Events | Numbered event | Event characteristic |
| 48, 49 | Discovery | Feature bits, declarations, session id, configuration and state revisions; command set | Feature characteristic |
| 50, 51 | Parameters | Descriptor, value | Range characteristics, Control Point parameter opcodes |
| 52 | Sessions | Controller table summary, current authority, last change source | Status, Control Point query |
| 53, 54 | Diagnostics | Faults; usage, service, calibration | Status, Control Point query |
| 55 | Coordination | Group and presets | Control Point query |
| 56 | Statistics | Layout only | Reserved characteristic |
| 70, 80-82, 84 | Common | Request (with RACP operators), manufacturer, product, battery | RACP, DIS, BAS |
| `0xF0`-`0xFF` | Extensions | Manufacturer pages; high opcode, parameter and event ranges | The same ranges |

---

## Part 2: procedures, lifecycle, authority, failure, security (Phase 0C)

## 6. Procedures

A **procedure** is one command and everything that happens to it. It is
identified by **(controller slot, session id, procedure counter)**.

- **Session id.** The component draws a random 32-bit value and shows it in
  its discovery data (page 48, the Feature characteristic). A command names
  the session id it was sent for. A command for any other session is
  answered *rejected: stale session*, and the controller reads the new id
  and resends. So a component restart can never re-execute a command from
  before the restart, and the component keeps no per-controller counter in
  flash. A random id rather than a boot counter: a boot counter on the air
  is a fingerprint (the reason [ADR 0008](decisions.md#adr-0008) gives for not
  broadcasting the epoch).
- **A session outlives sleep** (owner ruling 2026-12-14). A café stop must
  not look like a new session. The component keeps the session id through
  low-power sleep, in retained RAM, **together with** the last counter it
  accepted from each slot. It draws a new id only when that retained state
  is gone: after power loss, a battery swap or a fault reset. The two are
  kept or lost as one block, with a check value. If the block does not
  verify on wake, the component draws a new session id, so a lost counter
  can never reopen a session to replays. A component that cannot retain RAM
  in sleep draws a new id at every wake.
- **A waking remote learns the session id before its first press.** The
  session id is in the discovery data, which a component sends at least
  every 64th message and at once after waking. A remote keeps the last id
  it saw and uses it for its first command. If the id has changed, the
  answer *rejected: stale session* carries the new one, and the resend costs
  one more exchange. Phase 0B measures that cold-start case.
- **Procedure counter, RadiANT.** The controller numbers its commands with
  a 32-bit counter, per slot and session id. It is also the authentication
  counter (section 10.1). The component accepts a counter only above the last
  one it accepted from that slot in this session. The **controller** persists
  its counter, so a remote whose battery is swapped never reuses one: it
  reserves counters in blocks of 64 and writes the block's end to flash before
  using the first, the advance-before-use rule of `radiant_node_ident`. After
  a restart it starts at the reserved end.
- **Procedure counter, BLE.** The component assigns a 16-bit procedure id
  and returns it in the Control Point response. The link already gives order
  and replay protection. A relative command (`STEP`, `TOGGLE`, `CYCLE`)
  carries an 8-bit request sequence chosen by the controller, so a resend
  after a lost response is recognised.
- **A repeat is answered, never re-executed.** If the component sees a
  procedure identity it already knows (on RadiANT a counter among the last 4
  it accepted from that slot, on BLE the same request sequence), it answers
  with that procedure's current result. It keeps the results of the last 4
  procedures per slot. An older RadiANT counter is dropped silently, as a
  replay.
- **Validity.** Every command carries a maximum age (in 10 ms units, 0 = the
  component's default). On RadiANT a retransmission also carries the command's
  age so far, covered by the tag (section 10.1), so it cannot be rewritten. A command older than its maximum age when the component could
  act on it is answered *expired* and not executed. A dropper release that
  arrives 400 ms late, after the rider has already started the climb, is a
  wrong release, not a slow one.
- **One motion at a time per component.** A new motion command supersedes the
  one in progress: the old procedure ends *superseded*, and the new one runs.
  A kind may say that relative steps add to its target instead, each with
  its own result. The gear changer does, so that two quick taps give two
  shifts ([radiant-shifting.md](radiant-shifting.md) section 3.9).

## 7. Command lifecycle and results

| Code | State | Terminal | Meaning |
|---|---|---|---|
| 0 | Accepted | no | Authenticated, permitted, valid; queued |
| 1 | Pending | no | Waiting for a condition (a targeted or conditional release, a group member) |
| 2 | Executing | no | The actuator is moving |
| 3 | Completed | yes | Done, and the actual state matches the request |
| 4 | Cancelled | yes | Ended by `CANCEL` or `STOP` |
| 5 | Superseded | yes | A newer motion command replaced it |
| 6 | Expired | yes | Older than its maximum age when it could have run |
| 7 | Blocked | yes | Valid, but the mode or authority forbids it now (inhibit, transport, rider override) |
| 8 | Rejected | yes | Never accepted: bad parameter, stale session, unknown opcode, not permitted |
| 9 | Failed | yes | Started and did not reach the target (jammed, battery, fault) |
| 10 | Partially completed | yes | A group or multi-step command where some parts succeeded |

Each terminal state except Completed carries a **reason** byte (provisional
list: stale session, not permitted, out of range, mode, overridden, battery,
fault, timeout, member missing, restart).

**On BLE.** The Control Point response is the acceptance decision, with the
guideline's result codes:

| Lifecycle | Control Point result |
|---|---|
| Accepted (or already Completed for an instant command) | `0x01` Success, then the procedure id |
| Rejected: unknown opcode | `0x02` Op Code Not Supported |
| Rejected: bad parameter, out of range | `0x03` Invalid Parameter |
| Rejected: stale session, Blocked, Expired | `0x04` Operation Failed, then a profile code with the reason |
| Rejected: not permitted by role or authority | `0x05` Control Not Permitted |

Every later state is an `Equipment Component Status` notification carrying the
procedure id, the state and the reason (the FTMS Fitness Machine Status
pattern).

**On RadiANT.** Page 33 carries the same response and is sent at every change
of state, repeated as the transport experiment decides. The state page carries
the last procedure's identity and state, so an observer that missed page 33
still sees the outcome.

## 8. Roles and authority

A controller's **role** is fixed in its slot. The **command classes** are:

| Class | Examples |
|---|---|
| Motion | `RELEASE`, `HOLD`, `EXTEND_FULL`, `RETRACT_FULL`, `MOVE_TO`, `MOVE_BY`, `SET_POSITION`, `STOP`, `CANCEL` |
| Mode | `SET_MODE` (riding, automatic, transport, inhibit), `APPLY_PRESET`, `RESTORE_PREVIOUS` |
| Configuration | `SET_PARAMETER`, preset editing, pairing policy, communication-loss behaviour |
| Service | Calibration, service and storage modes, counters reset |
| Controllers | Add, change or remove slots; open the pairing window |
| Query | Public: feature, descriptors, parameter values, state. Private: history and the controller table, which need a slot |

| Role | Motion | Mode | Configuration | Service | Controllers | Query |
|---|---|---|---|---|---|---|
| Rider remote | yes | yes | no | no | no | yes |
| Bike coordinator | yes | yes | no | no | no | yes |
| Head unit | yes | yes | not while riding | no | no | yes |
| Configuration app | not while riding | yes | not while riding | no | yes | yes |
| Service tool | in service mode | yes | yes | yes | yes | yes |
| Observer | no | no | no | no | no | public only |

**A seventh class, *Input*, joins at Phase 1** (owner ruling 2026-12-14,
[radiant-shifting.md](radiant-shifting.md) sections 3.3-3.5 and 12). A
controller reports a function *pressed*, *held* or *released*, and the
component turns it into an action by its input map. It is a class of every
kind, so one button pod drives a gear changer, a dropper or a lockout
without knowing which it is paired with. A role that may send Motion may
send Input, and an input ranks as its sender does in the precedence rules
below. An input names a control id, its suggested function and a press id,
and the rules for lost, late and repeated messages are part of the class
(that document, section 3.4). The kind-specific commands stay: `RELEASE` and an input mapped to a
release are two ways to the same procedure.

"While riding" means the component is in riding mode and has seen motion
(suspension travel or post movement) in the last 60 s; a component with no
motion sensing treats riding mode as riding.

**Authority.** `Request Control` (opcode `0x00`, as in FTMS) starts a control
session for a slot, on either radio, and is the first command after every new
session id. Several slots may hold a session at once, because a rider uses a
remote and a head unit together. Conflicts are settled by precedence:

1. **The rider remote wins.** A motion or mode command from a rider remote
   always overrides automation, a coordinator or a head unit.
2. **An override lasts** until the rider sends the next command, or until
   the override timeout (a parameter, default 0 = until told otherwise), or
   until a preset is applied by the rider. Then automation resumes only if
   it was on before the override and the profile declares *resume after
   override*.
3. **Between equal ranks, the newest command wins**, and the older procedure
   ends *superseded*.
4. **A lower rank arriving during a rider override** is *blocked: overridden*.
5. **Configuration is exclusive.** One configuration session at a time. A
   second is *blocked* until the first ends or goes quiet for 30 s.

The state page and Status show the current authority (slot and role) and the
source of the last change, so a head unit can show "locked by remote".

**A controller that disappears** loses nothing by disappearing: its slot
stays, and its session ends after the communication-loss timeout. If it held a
momentary release, section 9 applies.

## 9. Failure behaviour

**Communication loss.** Each component declares one behaviour, readable in
its discovery data:

| Behaviour | Meaning |
|---|---|
| Hold (default) | Stay as it is. A latched release stays released |
| Safe position after T | After T seconds without a valid command or keep-alive from any rider-class controller, go to the declared safe state (a post extends; suspension opens). T is declared |
| End momentary | Only a momentary release ends. Everything else holds |

**Dropper releases.**

- *Latched* (default): released until `HOLD` or another release ends it.
  There is no automatic relock by default. A manufacturer may declare a
  **maximum release time** (0 = none). When it expires, the procedure ends
  *completed* with reason *timeout*.
- *Momentary*: released while the controller keeps sending keep-alives at the
  declared interval. A missing keep-alive ends the release exactly as a button
  release does, after 3 intervals. A BLE link loss ends it at once.
- *Timed*, *targeted*, *conditional*: as declared; Phase 1 gives the
  parameters.

**Component restart with a procedure outstanding.** The new session id makes
every old procedure unknown. A controller that sees the session id change
treats its outstanding procedures as *failed: restart* and reads the actual
state before acting again.

**Battery.** Below the declared low threshold a component refuses powered
movement (*blocked: battery*) but still obeys a release to the safe state. A
component that cannot reach its target ends *failed: battery*.

**Faults.** A fault puts the component in *degraded* mode. The fault field and
a fault event say what failed. Degraded mode refuses motion commands it
cannot complete safely, and says so per command.

**A passive post** (one that only releases, with the rider's weight doing the
work) cannot promise a height. `MOVE_TO` on such a post is a *targeted
release*: it releases and relocks when the measured height crosses the target
if position sensing is present, and is *not supported* otherwise.

## 10. Security

This section makes the guideline's default security model
([radiant-dual-radio.md](radiant-dual-radio.md) section 4) **binding for
`0x73` and `0x74`** (owner rulings of 2026-12-14, section 10.4). Telemetry (state pages,
Data, Status, Event, Feature) stays readable by anyone on both radios. Every
command of the classes Motion, Mode, Configuration, Service and Controllers is
authenticated. Query commands are authenticated when they reveal the
controller table or history.

### 10.1 RadiANT: the command tag

The existing reliable-command page of Generic Telemetry
([radiant-telemetry.md](radiant-telemetry.md) section 9) is not reused as it
stands. Its tag is 16 bits on a 1M frame, its key is the channel's group key,
and a bad tag starts a node-wide backoff (100 ms doubling to about 819 s).
All three are wrong for an actuator: 16 bits can be forged by trial, a group
key cannot revoke one remote, and the backoff lets one forger deafen the
component to its own rider.

**Keys.**

- *Slot key* `K_slot` (128 bits), one per controller slot, stored by both
  sides in NVM (`radiant_node_nvm`). It comes from an X25519 exchange inside
  the physical-action window: the same window and frame transport as
  over-air enrolment (`radiant_profile_enrol`), but the agreed secret becomes
  the slot key, instead of wrapping the group root. `K_slot =
  CMAC_PRK("RADIANT-act-slot\0" || PK_lo || PK_hi)`, the PRK construction
  enrolment already uses. Like enrolment, the exchange is unauthenticated
  apart from physical presence and the one-sided fingerprint
  ([radiant-security.md](radiant-security.md) section 7.4).
- *Open-pairing key*: with an open-pairing policy, a controller may take a
  slot without a window, and its `K_slot` is the published constant
  `K_open = trunc128(CMAC(0^128, "RADIANT-act-open"))`. Anyone can compute
  it. That is what open pairing means: the tag then proves only freshness and
  well-formedness, and the role is the manufacturer's declared default.
- *Session key* `K_sess = radiant_sec_kdf(K_slot, "act", session_id,
  devnum)`, using the existing KDF with a new 3-character label. A new
  session id changes every key, so no counter needs to persist in flash.
  Within a session the last accepted counters live in retained RAM beside
  the session id (section 6).

**Tag.** `tag = trunc64(CMAC(K_sess, B0 || body))`, where `B0` is one
16-byte block:

| Bytes | Field |
|---|---|
| 0 | Domain `0x08` (`RADIANT_SEC_DOM_ACT`, the next free domain byte) |
| 1 | Direction: `0x00` controller to component, `0x01` component to controller |
| 2 | Device type (`0x73` or `0x74`) |
| 3-4 | Component device number, LE |
| 5-8 | Session id, LE |
| 9 | Controller slot |
| 10-13 | Procedure counter, LE (section 6) |
| 14-15 | Age so far, 10 ms units, LE (section 6). The controller recomputes the tag for each retransmission |

The body is the opcode and parameters, exactly as the Control Point carries
them. Phase 1 pins the bytes with vectors. Two things keep other MACs from
verifying as an actuator tag: the key (`K_sess`, derived with its own label
from a key no other protocol uses) and the domain byte. The existing domains
put their byte at offset 8 of `radiant_sec_nonce_block`, and this block puts it
at offset 0. The domain byte goes into the `RADIANT_SEC_DOM_*` list in
`radiant_sec.h` when the code is written (Phase 3), so nobody reuses it.

**Size and carriage.** Body plus the trailer (slot 1 byte, counter 4 bytes,
tag 8 bytes) does not fit one 8-byte page. It goes in a 2-3 packet burst, a
long 1M frame or an LR frame (36-byte payload). Phase 0B measures which.

**Rider inputs have a one-frame form with a 32-bit tag** (owner ruling
2026-12-15). A remote that answers one beacon (`ri`, guideline section 5.4)
has one 8-byte frame, and the trailer above does not fit it. Proposed bytes,
frozen in Phase 1:

| Byte | Field |
|---|---|
| 0 | Page number: rider input |
| 1 | Bits 0-3 control id, bits 4-5 action (pressed, held, released), bits 6-7 the low bits of the press id |
| 2-3 | Bits 0-11 the low bits of the procedure counter, bits 12-15 age in coarse steps |
| 4-7 | Tag, 32 bits |

- **What is not sent.** The suggested function comes from the control
  description the remote gave when it paired. The slot is found by trying
  the key of each paired RadiANT remote, at most 8.
- **The tag covers the full values**: the whole counter, the slot and the
  session id, as in `B0` above. The component works out the full counter from
  its low bits and the last one it accepted. A remote that has sent 4096
  inputs unheard must start again with `Request Control`.
- **How strong it is.** At 200 frames a second, a forged input gets through
  after about 124 days of nonstop sending on average with one remote paired,
  or 16 days with eight. It is one button press, and the next one takes as
  long again. The owner accepts that.
- **Every other command keeps the 64-bit tag**: configuration, service and
  controller changes.

**Responses.** Page 33, when sent to one controller, carries a tag in the
component-to-controller direction. A controller believes only a tagged
response to its own procedure, so a forged "completed" cannot mislead it. The
tag length is fixed with the carriage in Phase 1. Page 33 broadcast for
observers, and the state page, stay untagged: they are telemetry, and an
observer gets no more assurance than any telemetry gives.

**Bad tags: counted, dropped, no lockout.** A frame whose tag fails is dropped
and counted (per slot named, and in total; both on page 53). Verification has
a rate cap of 200 per second per component. That is above the most commands a
RadiANT channel can deliver (the period floor is about 120 Hz), so the cap
bounds energy and never drops a real command in practice. There is no
backoff: a forger gains nothing from bad tags that jamming would not give
them anyway, and jamming costs more.

**Replay.** A tag covers the session id and the counter. The component
accepts a counter only above the last accepted one for that slot in this
session (section 6). A command recorded in an earlier session fails its tag,
because the session key changed.

### 10.2 BLE: security levels and bonds

- **LE Secure Connections only.** A legacy pairing is refused. This is not
  done with `CONFIG_BT_SMP_SC_ONLY`, which also demands level 4 and so refuses
  Just Works. Instead, the pairing layer checks the SC flag when pairing
  completes and unpairs a legacy bond at once. No code in the repo enables
  LESC policy yet.
- **Levels.** Control Point and RACP writes, and their CCCDs, need security
  mode 1 level 2 (`BT_GATT_PERM_WRITE_ENCRYPT`, as FTMS uses today). A
  component that can pair with numeric comparison, passkey or out-of-band
  data requires level 4, and the Feature characteristic declares it. Level 4
  is checked in the write handler (`bt_conn_get_security() >=
  BT_SECURITY_L4`). Zephyr's `BT_GATT_PERM_WRITE_LESC` is not enough on its
  own: it only checks that the bond is an SC bond, so a Just Works SC bond
  passes it (`subsys/bluetooth/host/gatt.c`, the `BT_GATT_PERM_LESC_MASK`
  check).
- **The steps, signals and messages** of a pairing are the same for every
  kind: guideline
  [section 5.5](radiant-dual-radio.md#55-pairing-a-controller-with-a-component).
- **Pairing window.** New bonds only inside the physical-action window of
  `radiant_ble_pairing`, unless the component's policy is open pairing.
- **Bond to slot.** When a pairing completes bonded, the component creates a
  controller slot keyed by the peer's identity address (with the IRK, so a
  phone's rotating address maps to the same slot). Its role is
  - the role the window was opened for (a remote window or an app window,
    guideline section 5.5), or
  - the declared default role under open pairing.

  **Possession is the authority** (owner ruling 2026-12-14, with the
  shifting rulings; it replaces the earlier *the first controller paired
  in a window owns the component*). A configuration app paired in a window
  opened for configuration gets the *configuration app* role, whether or
  not another slot already holds that role. A remote paired in a
  rider-remote window gets the *rider remote* role and nothing more, also
  when it is the first controller the component has seen. No slot keeps a
  person who has the component in their hands from configuring it: the
  next owner of a bike needs no help from the last one. The old rule gave a
  remote that was paired first the configuration role, which may not move
  anything while riding. Configuration stays exclusive in time (section 8,
  rule 5), and the table still refuses when it is full.

  **Open pairing: the manufacturer declares the role** (owner ruling
  2026-12-14). The specification does not fence the open-pairing role to
  motion and mode. The Feature characteristic and page 48 show the pairing
  policy and the declared role, so a head unit can tell the rider what any
  nearby controller may do. Two floors hold whatever the manufacturer
  declares:
  - A component with open pairing always keeps **2 slots reserved for
    windowed pairing**.
  - Open-pairing slots are evicted among themselves, least recently used,
    when they fill the rest of the table. They protect nothing worth
    keeping, and a stranger filling them must not lock the rider out.

  The same rule holds for every component kind (owner ruling 2026-12-14;
  [radiant-future-components.md](radiant-future-components.md) section
  2.10). A maker choosing its policy should know that every comparable
  product ships with windowed pairing only (that document, section 11).
- **No silent eviction of a windowed slot.** `radiant_ble_pairing` evicts the least recently used
  bond to keep a spare key slot. For an actuator that would silently revoke a
  rider's remote because a phone paired. So the component refuses a new
  windowed pairing when the windowed slots are full, with *Controllers full* on the
  Control Point and an event. Removing a slot is always an explicit command
  (or a factory reset at the component).
- **Revocation.** Removing a BLE slot deletes its bond (`bt_unpair`). A
  removed controller that reconnects has no keys: its link is unencrypted,
  its Control Point write fails with *Insufficient Encryption*, and it cannot
  pair again outside the window.
- **No application-layer tag on BLE.** The encrypted link gives integrity and
  replay protection. End-to-end signed commands are reserved (opcodes
  `0xE0`-`0xEF`) and not built.

### 10.3 One controller table

| Field | RadiANT slot | BLE slot |
|---|---|---|
| Transport | RadiANT | BLE |
| Identity | Slot key id: `trunc32(CMAC(K_slot, "id"))` | Identity address and IRK |
| Credential | `K_slot` in NVM | The bond (LTK) in the Bluetooth settings |
| Role | One of section 8 | One of section 8 |
| Session state | Last counter, last 4 results (RAM) | Last 4 results, request sequences (RAM) |

The table holds 8 slots by default; a profile declares its size, and on a
BLE-capable component the size must be at most `CONFIG_BT_MAX_PAIRED - 1`.
Roles, authority and the permission table (section 8) are the same for both
transports. A bridge (the dongle relaying MQTT, or a host tool relaying for a
phone) holds its own slot, and the component records it as the source.

**The group-key invariant.** [radiant-security.md](radiant-security.md)
section 8 keeps zero per-receiver state on a sensor and says that a proposal
needing such state "is a different protocol". This is that different
protocol: the **actuator command protocol**, beside `X_AUTH` and `X_CONF`,
not a change to them. The component keeps state per *controller*, never per
listener. Its broadcast stays one-to-many: an observer needs no slot, and
`X_AUTH`/`X_CONF` on the state pages, if enabled, keep the group key.

### 10.4 Owner rulings (2026-12-14)

The nine questions of the first draft, as the owner answered them. The text
above already says each.

| # | Question | Ruling |
|---|---|---|
| 1 | One service, or two (section 5) | **One service**, with a kind field, named *Equipment Component Service*. Future kinds kept in view: brakes, controlled shifting, active aero |
| 2 | Who owns a new component | First ruled: the first controller paired in a window gets the configuration app role. **Replaced the same day**, with the shifting rulings ([radiant-shifting.md](radiant-shifting.md) section 13): the role follows the window, and a configuration window always grants the configuration role. Possession is the authority (10.2) |
| 3 | Controller table full | **Refuse** with *Controllers full* and an event. A windowed slot is never evicted (10.2) |
| 4 | Bad tags | **No lockout.** Dropped and counted, under a 200/s verification cap (10.1) |
| 5 | Responses on RadiANT | Page 33 to one controller is **tagged**, component to controller (10.1) |
| 6 | Constants | Domain byte `0x08`, KDF label `"act"` (10.1) |
| 7 | Session id | Random 32-bit, **kept through low-power sleep** in retained RAM; new only after power loss, a battery swap or a fault reset (section 6) |
| 8 | Open pairing | **The manufacturer declares the open-pairing role.** Not fenced to motion and mode. Floors: 2 slots always reserved for windowed pairing, and open slots evict among themselves (10.2) |
| 9 | Command protocol | Accepted as the separate per-controller protocol of radiant-security.md section 8. Telemetry keeps zero per-listener state (10.3) |
