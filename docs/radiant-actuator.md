# The Equipment Component Service: common model, Dropper Seatpost V2 (`0x73`) and Suspension V2 (`0x74`)

**Status (2026-12-18): Phase 1a, v1 bytes frozen for owner review.**
Built: the common model and both kinds, on both radios, with simulated
reference devices in `apps/equipment` (`dropper_*.conf`, `suspension_*.conf`).
Not built: end-to-end signed commands (opcodes `0xE0`-`0xEF`). The bench runs
are not finished. Part 1 (sections 1-5) states the requirements, the
terms and the mandatory core. Part 2 (sections 6-10, Phase 0C) states
procedures, the command lifecycle, authority, failure behaviour and the
security of both radios. **Part 3 (sections 11-28, Phases 1 and 2) freezes the v1
bytes** of the common model on both radios: every common page, the command
carriage, the opcodes, the GATT service, the dropper and suspension pages,
and the deltas the other kinds asked of the common model. Section 11 lists
each choice Phase 1 had to make where the earlier text left it open. Every
type is provisional and every structure is version 1 for the whole beta.

This document is the **normative specification** of the common model of the
*Equipment Component Service* for every kind, and of the dropper and
suspension kinds on both radios. It follows the design guideline
[radiant-dual-radio.md](radiant-dual-radio.md), and says where it departs
from it. The other kinds are specified in
[radiant-future-components.md](radiant-future-components.md) (brake, aero,
tire, fan), [radiant-strength.md](radiant-strength.md) and
[radiant-shifting.md](radiant-shifting.md). The page maps of every kind are
in [device-profiles.md](device-profiles.md) sections 3.22-3.29. The redefinition of `0x73` and `0x74` as V2 types is the
2026-12-14 amendment to [ADR 0008](decisions.md#adr-0008), and the
[registry](profile-registry.md#radiant-v2-redefinitions) gives the reason each
qualifies. There is **no compatibility** with the old ANT+ documents
(D00001638, D000001612). This project has no decoder for them and never will.

## Frozen bytes v1

Every structure below is version 1. All multi-byte fields are
little-endian, as in ANT+ and GATT. A RadiANT page is 8 bytes, page number
in byte 0. A byte marked *reserved* is sent as `0xFF` on RadiANT and is
absent on BLE; a reserved bit is sent as 0. Reference vectors for every
structure are in `tests/vectors/ecomp/` (section 26).

| Structure | Bytes | Defined in |
|---|---|---|
| Common page map, channel rules, rotation | | section 13 |
| Page 1 of every kind: byte 7 left free for the `X_AUTH` tag | 8 | section 12.5; each kind's page 1 |
| Page 32, command: 3-packet burst; slot and maximum age, session check, counter, age so far, 64-bit tag | 24 | section 14.1 |
| The command tag: `B0`, `K_sess`, `K_open`, key id | | section 14.2 (and 10.1) |
| Page 33, procedure status: broadcast form, and tagged form (2-packet burst, 64-bit tag) | 8 / 16 | section 14.3 |
| Page 35, *Input*, one-frame `ri` form, 32-bit tag | 8 | section 14.4 |
| Opcodes: common, and the kind's local `0x10`-`0x1F` | | section 15.1 |
| Control Point result codes, lifecycle states, reason codes | | sections 15.3-15.5 |
| Command reasons, decision reasons, modes, roles | | sections 12.7, 15.6 |
| *Input* class: function ids, gestures, press ids, input map entry | 5 | section 16 |
| Page 34, events, and the common event codes | 8 | section 17 |
| Page 48, discovery: kind, session id, revisions | 8 | section 18.1 |
| Page 49, discovery: feature bits, policy, latency, communication loss, command set | 8 x 3 | section 18.2 |
| Feature bits 0-15 (common); 16-31 per kind | 32 bits | sections 4, 18.3 |
| Pages 50 and 51, parameter descriptor and value; common parameter ids | 8 | section 19 |
| Page 52, sessions: summary and controller rows | 8 | section 20.1 |
| Page 53, faults (record type 0) and failed-tag counts (record type 1) | 8 | section 20.2 |
| Pages 54, 55, 56: usage and service, coordination and presets, statistics | 8 | sections 20.3-20.5 |
| Page 57, declarations; common ids 1-4 | 8 | section 21 |
| Page 70, requests: ANT+ request, entry selector, RACP form | 8 | section 22 |
| Measurement record and the quantity dictionary | 8 | section 12.6 |
| GATT: UUID aliases, characteristics, permissions | | section 23.1-23.2 |
| Control Point, Status, Event, RACP, Feature (Read Long) | | sections 23.3-23.7 |
| Advertising service data (kind, window, position) and the controller's pairing call | 4 / 1 | section 23.8 |
| Pages 60 and 61, pairing on RadiANT: the window frame, the two key sets, the result, the wrapped broadcast root | 8 | section 28.1 |
| Page 1 `X_AUTH` by message index: page 49 subpage 3, the declaration bit (subpage 1 byte 2 bit 7), the broadcast root set (G and W under its MAC, bound to the `Request Control` it answers), the key epoch, `K_p1` and the window tag | 8 | section 28.2 |
| Dropper (kind 1, `0x73`): pages 1-3, declarations 16-17, `RELEASE`, Seatpost Data | | section 24 |
| Suspension (kind 2, `0x74`): pages 1-3, declarations 16-18, Suspension Data | | section 25 |
| Brake (kind 3, `0x63`) | | [radiant-future-components.md](radiant-future-components.md) 3.6, 3.10, 3.12 |
| Aero element (kind 4, `0x64`) | | that document, 4.3, 4.8, 4.11 |
| Tire actuator (kind 5, `0x65`) | | that document, 5.5, 5.10, 5.14 |
| Fan (kind 8, `0x62`) | | that document, 12.4, 12.8, 12.15 |
| Strength (kind 6, `0x66`), gear changer (kind 7, `0x67`) | | Phase 1b: [radiant-strength.md](radiant-strength.md), [radiant-shifting.md](radiant-shifting.md) |
| Page maps of every kind, and their registry rows | | [device-profiles.md](device-profiles.md) 3.22-3.29; [profile-registry.md](profile-registry.md) |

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
  commands (`STEP`, `TOGGLE`) exist as a secondary set, and each one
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
| Mode | The component's operating mode (section 12.7): manual, automatic, transport, service, degraded, setup, storage. The lock is separate (section 12.12) |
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
5. **Battery**, on a component that has one: Battery Service on BLE, page
   82 on RadiANT. A mains-powered component declares that it has none
   (section 12.13).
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
The bits are frozen (v1). They travel in page 49 subpage 0 and in the
Feature characteristic (section 18).

| Bit | Group | Notes |
|---|---|---|
| 0 | Position sensing | Height or travel measured, not inferred |
| 1 | Automatic mode | The component changes its own setting; each change carries a decision reason |
| 2 | Adjustable parameters | Parameter descriptors, get and set |
| 3 | Powered movement | Can move to a target by itself (a powered post or an electronic damper), not only release |
| 4 | Presets | Stored named settings, `APPLY_PRESET`, `RESTORE_PREVIOUS` |
| 5 | Group coordination | Member of a bike-wide group with a group id |
| 6 | Event history | RACP on BLE, page 70 or the Query command on RadiANT, ring of 16 |
| 7 | Statistics | Layout only (page 56); nothing aggregates |
| 8 | Recording sessions | Reserved |
| 9-15 | Reserved | |
| 16-31 | Kind-specific | Each kind defines its own (section 12.1). Bit 31 of every kind stays reserved. Dropper: section 24.1. Suspension: section 25.1 |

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
  differs (`Seatpost Data`, `Suspension Data`); ranges are declarations
  (decision 18).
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

**The RadiANT page map** is frozen in section 13.2: state pages 1-15 for
every kind (the suspension's primary page is page 1, like every other
kind's), control and results 32-35, discovery and configuration 48-57,
request 70, and the ANT+ common pages 80-82. The BLE counterparts are in
section 23.

---

## Part 2: procedures, lifecycle, authority, failure, security (Phase 0C)

## 6. Procedures

A **procedure** is one command and everything that happens to it. It is
identified by **(controller slot, session id, procedure counter)**.

- **Session id.** The component draws a random 32-bit value and shows it in
  its discovery data (page 48, the Feature characteristic). A command names
  the session id it was sent for. A command for any other session is
  answered *rejected: stale session*, and the controller reads the new id
  and resends, once a tagged answer under that id has confirmed it (*a new
  session id is a candidate*, below). So a component restart can never re-execute a command from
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
  session id is on page 48, which a component sends at least every 128th
  message, in its first message after waking, and with every *rejected:
  stale session* (sections 13.3 and 14.1). A remote keeps the last
  id it saw and uses it for its first command. A RadiANT command names the
  low byte of the session id it was made for (section 14.1). If that byte
  is not the current session's, the component answers *rejected: stale
  session* without checking the tag, and sends page 48 with it in one
  clear window (section 14.1), so the resend costs one more exchange and
  waits at most 4W messages (4 s at 4 Hz with W = 4). The `ri` frame has no room for the byte: there a
  stale command fails its tag like a forged one, and the remote reads page
  48 before it tries again (section 14.4). Phase 0B measured the cold-start
  case.
- **A new session id is a candidate until a tagged answer confirms it**
  (owner ruling 2026-12-19). Page 48 and the stale-session refusal are
  untagged: anyone can send them. A controller that sees a new id on page
  48 uses it for its next commands at once, but a command refused *stale
  session* under another id is resent only after a page 33 answer, tagged
  under the new id's `K_sess`, has proven that the id is the component's
  own. Until then the command is **held**: not retransmitted, not
  resent. When the confirmed id is the one the held command was sent
  under (a forged page 48 that came and went, or a forged refusal), the
  command is asked again under **its own counter**, and the component
  answers it from its result (a repeat) instead of running it again; only
  a command sent under another id is resent under a new counter. A
  command the component has already answered (tagged) is never marked
  stale by an untagged refusal. `Request Control` itself is not held: it
  runs twice harmlessly, and its tagged answer is the confirmation.
- **Only a command known not to have run is resent** (owner ruling 23,
  2026-12-19). A refusal *stale session* under another id says the command
  did not run, so it goes again under a new counter, within its age. A
  command asked again under its own counter (its id was the confirmed one
  after all) may have run with its answer lost, since the refusal that
  held it was not the component's: it is never resent under a new
  counter. If it never reached the component, which has since accepted a
  higher counter from the slot, the component drops it as a replay and
  the controller ends it unanswered (*unknown*). A page 35 frame has no
  session byte and is never refused *stale*, so a press never answered
  when the id changes is never resent (section 9). A lost command, which
  the rider or the app sends again, is preferred to one run twice.
  **This adds no latency to any command.** The normal path (a command in
  the current session, its retransmissions, its answer) is unchanged:
  nothing waits for a confirmation there. And the gated path costs
  nothing either: a new session refuses every command but an `INPUT` from
  a slot before that slot's `Request Control` (section 8), so a resend
  sent before the `Request Control` answer would itself be refused *stale
  session*; the resend goes in the same message the answer is heard, the
  earliest moment the component could have taken it. A press is the
  exception that proves the rule (owner ruling 2026-12-19): a new press
  goes at once and opens the control session. A forged page 48 can still
  fail commands in flight (*failed: restart*, a denial of service, as
  jamming is); it can no longer make one run twice.
- **Procedure counter, RadiANT.** The controller numbers its commands with
  a 32-bit counter, per slot and session id. It is also the authentication
  counter (section 10.1). The component accepts a counter only above the last
  one it accepted from that slot in this session. The **controller** persists
  its counter, so a remote whose battery is swapped never reuses one: it
  reserves counters in blocks of 64 and writes the block's end to flash before
  using the first, the advance-before-use rule of `radiant_node_ident`. After
  a restart it starts at the reserved end.
- **Procedure counter, BLE.** The component assigns a 16-bit procedure id
  and sends it in the Status notification that follows the Control Point
  response (section 15.3). The link already gives order and replay
  protection. A relative command (`STEP`, `TOGGLE`, `INPUT`, and a kind's
  relative commands) carries an 8-bit request sequence chosen by the
  controller in its first parameter byte, so a resend after a lost response
  is recognised. On RadiANT the byte is sent too (the low byte of the
  counter), so the body is the same on both radios, and is not used.
- **A repeat is answered, never re-executed.** If the component sees a
  procedure identity it already knows (on RadiANT a counter among the last 4
  it accepted from that slot, on BLE the same request sequence), it answers
  with that procedure's current result. It keeps the results of the last 4
  procedures per slot. An older RadiANT counter is dropped silently, as a
  replay.
- **Validity.** Every RadiANT command carries a maximum age (a 4-bit code,
  0 = the component's default, section 14.1). A BLE command always takes
  the component's default (common parameter 6), measured from its arrival.
  On RadiANT a retransmission also carries the command's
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
| 7 | Blocked | yes | Valid, but the mode, the lock or authority forbids it now (transport, locked, rider override) |
| 8 | Rejected | yes | Never accepted: bad parameter, stale session, unknown opcode, not permitted |
| 9 | Failed | yes | Started and did not reach the target (jammed, battery, fault) |
| 10 | Partially completed | yes | A group or multi-step command where some parts succeeded |

Each terminal state except Completed carries a **reason** byte, and
Completed carries its **completion basis** in the same byte. The codes are
frozen in section 15.5.

**On BLE.** The Control Point response is the acceptance decision, with the
guideline's result codes:

| Lifecycle | Control Point result |
|---|---|
| Accepted (or already Completed for an instant command) | `0x01` Success, then the command's response parameters, if any |
| Rejected: unknown opcode | `0x02` Op Code Not Supported |
| Rejected: bad parameter, out of range | `0x03` Invalid Parameter |
| Rejected: stale session, Blocked, Expired | `0x04` Operation Failed |
| Rejected: not permitted by role or authority | `0x05` Control Not Permitted |

No profile result codes are defined. Every result, a refusal included, is
followed by an `Equipment Component Status` notification carrying the
procedure id, the state and the reason byte, and so is every later state
(the FTMS Fitness Machine Status pattern; section 15.3).

**On RadiANT.** Page 33 carries the same response and is sent at every change
of state, tagged towards the controller and repeated in the broadcast
rotation (sections 13.3 and 14.3). The state page carries
the last procedure's identity and state, so an observer that missed page 33
still sees the outcome.

## 8. Roles and authority

A controller's **role** is fixed in its slot. The **command classes** are:

| Class | Examples |
|---|---|
| Motion | `RELEASE`, `HOLD`, `EXTEND_FULL`, `RETRACT_FULL`, `MOVE_TO`, `MOVE_BY`, `SET_POSITION`, `STOP`, `CANCEL` |
| Mode | `SET_MODE` (the modes of section 12.7: manual, automatic, transport, ...), `APPLY_PRESET`, `RESTORE_PREVIOUS`, `LOCK` |
| Configuration | `SET_PARAMETER`, preset editing, pairing policy, communication-loss behaviour |
| Service | Calibration, service and storage modes, counters reset |
| Controllers | Add, change or remove slots; open the pairing window |
| Query | Public: feature, descriptors, parameter values, state. Private: history and the controller table, which need a slot |

| Role | Motion | Mode | Configuration | Service | Controllers | Query |
|---|---|---|---|---|---|---|
| Rider remote | yes | yes | no | no | own slot only | yes |
| Bike coordinator | yes | yes | no | no | own slot only | yes |
| Head unit | yes | yes | not while riding | no | own slot only | yes |
| Configuration app | not while riding | yes | not while riding | no | yes | yes |
| Service tool | in service mode | yes | yes | yes | yes | yes |
| Observer | no | no | no | no | own slot only | public only |

`STOP` and `CANCEL` are the exception: every role above that may command
motion may send them at any time, while riding, in any mode, in teach and
during a rider override (owner ruling 2026-12-27). So is a tire's `HOLD`,
which is its `CANCEL` (future-components 5.6). No other kind's `HOLD` is.

*Own slot only*: `Remove Controller` naming the slot the command is sent
on (sections 15.1 and 28.1.6).

**A seventh class, *Input*** (frozen in section 16; owner ruling 2026-12-14,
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

"While riding" means the component's **activity state** is *active* or
*unknown* (section 12.9). This replaces the first draft's rule (riding mode
plus motion in the last 60 s) for every kind.

**Authority.** `Request Control` (opcode `0x00`, as in FTMS) starts a control
session for a slot, on either radio, and is the first command after every new
session id. Several slots may hold a session at once, because a rider uses a
remote and a head unit together. Conflicts are settled by precedence:

1. **The rider remote wins.** A motion or mode command from a rider remote
   always overrides automation, a coordinator or a head unit. So does the
   rider's `STOP` or `CANCEL`, or a control mapped to stop, when it ended
   something: the automation may not start again what the rider stopped. One
   that ended nothing starts no override and sets no target. It renews an
   override that is active. A `STOP` or `CANCEL` of a coordinator or a head
   unit that ended nothing set no target either, so there is nothing of it to
   override. A tire's `HOLD` counts as its `CANCEL`, and its Maintain mode is
   no automation: it serves the rider's pressure and stays on
   (future-components 5.7). A `STOP` in teach (section 16.6) overrides the
   automation that would come back when teach ends. A press that still waits to be told from a long press, a double
   press or a chord starts its override when it comes, whatever it turns out
   to mean.
2. **An override lasts** until the rider sends the next command, or until
   the override timeout (a parameter, default 0 = until told otherwise), or
   until a preset is applied by the rider. Then automation resumes only if
   it was on before the override and the profile declares *resume after
   override*.
3. **Between equal ranks, the newest command wins**, and the older procedure
   ends *superseded*.
4. **A lower rank arriving during a rider override** is *blocked: overridden*,
   except its `STOP` or `CANCEL` (and a tire's `HOLD`).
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
| Safe position after T | After T seconds without a valid command or keep-alive from any controller whose role may command motion while riding (rider remote, bike coordinator, head unit; owner ruling 2026-12-19), go to the declared safe state (a post extends; suspension opens). T is declared |
| End momentary | Only a momentary release ends. Everything else holds |
| Not applicable (14) | Nothing moves: the brake (future-components sections 3.9 and 3.12) |

**Hold what the rider chose** (owner ruling 2026-12-19). A lost link is no
reason to change anything the rider can feel: communication loss holds the
current state whenever the component is fine in it for the long term, and
*safe position after T* is for a state that is not. So *Hold* is every
kind's default, and a released passive post **stays released** under *safe
position after T* too (stuck unreleased would annoy a rider; an unexpected
drop could hurt one): only a post that holds is released to extend.

| Kind | Default | May declare | Note |
|---|---|---|---|
| Dropper | Hold | Safe position after T (extended) | A released passive post stays released at T; a powered post moves up |
| Suspension | Hold | Safe position after T (the declared fallback setting) | |
| Aero | Hold | Safe position after T (the declared fallback position) | A locked element holds (future-components 4.5) |
| Fan | Hold | Safe position after T (stopped) | A head unit sends `STOP` when its activity ends (future-components 12.6) |
| Gear changer | Hold: the gear stays | No | Shifting section 6 |
| Tire | Hold: no new changes, an executing change finishes | No | Future-components 5.8 rule 4 |
| Strength | Its own three (strength section 7.4 rule 6) | | Nothing engages on a lost link |
| Brake | Not applicable (14) | | |

**A component that moves on is not at its fallback** (owner ruling 83,
2026-12-22). After a communication-loss fallback, a component whose own
automation then moves it away from the fallback no longer reports *at
fallback* on page 1 (aero, suspension, fan). A rider's move made at the
component does the same (owner ruling 88, 2026-12-22): the aero element's
button and its lock control, the fan's knob, and the control of any other
component that has one. So does a `STOP` or `CANCEL` that ends the fallback
part way (suspension and dropper; an aero element's fallback finishes). And
so does any other command that sends the component elsewhere or stops it
part way, also from a controller that may not command motion while riding:
an app's move or `HOLD`, or a `LOCK` (owner ruling 2026-12-27). A
move to the fallback position itself, a refused one and one that changes
nothing keep the report; with the fallback *hold* any change ends it. The communication-loss timer still does not fire again
until a controller whose role may command motion while riding is heard. A
critical battery keeps the report whatever moves the component (*Battery*
below).

**A fallback waits for teach** (owner ruling 2026-12-27). While teach is open
(section 16.6) neither a lost link, a low or critical battery nor a lost
input starts a fallback move. It starts when teach ends, if its reason still
holds then: no controller was heard meanwhile, the battery is still low, the
inputs are still missing.

**A fan's T runs only once such a controller has been heard since power-up**
(owner ruling 91, 2026-12-22), so a fan started at its own knob with none
around keeps running. Every other kind's T runs from power-up, while there is a
controller to lose.

**With no controller to lose, nothing moves** (owner rulings 115 and 121,
2026-12-23). A controller can be lost when it is paired, its role may command
motion while riding, and it has been heard since it was paired. Without one, T
does not run. A powered post, a shock or an aero element stays where it is, and
a passive post that holds is not released. This is so:

- on a new component, until its first remote is paired and heard;
- after the 15 s hold (section 10.2);
- after the last such controller is removed, by an app, by itself or with its
  bond. A configuration app or a service tool that stays paired does not count.

It also holds after a power cycle: the component stores with each slot whether
its controller was heard. A remote that is paired and silent can be lost, also
after a power cycle or a battery change: T runs from power-up, and the component
goes to its safe position. A slot stored by older firmware counts as heard.

The fan differs in one point: when its last controller is removed, T still runs.
Otherwise a fan that a remote started would run on with nothing to stop it.

**Dropper releases.**

- *Latched* (default): released until `HOLD` or another release ends it.
  There is no automatic relock by default. A manufacturer may declare a
  **maximum release time** (0 = none). When it expires, the procedure ends
  *completed* with its completion basis (section 12.8), and the dropper's
  release-ended event (16) names the cause.
- *Momentary*: released while the controller keeps sending keep-alives at the
  declared interval. A missing keep-alive ends the release exactly as a button
  release does, after 3 intervals. A BLE link loss ends it at once.
- *Timed*, *targeted*, *conditional*: as declared; Phase 1 gives the
  parameters.

**Who keeps communication loss away** (owner ruling 2026-12-19). Any
valid command from a slot whose role may command motion while riding
(section 8: rider, bike coordinator, head unit) restarts T, whatever the
command: a Query of page 1 is a keep-alive. A head unit that holds a fan at
its zone speed sends nothing on a change-only basis, so it sends such a
query whenever nothing else went out for T/6 (the bridge's fan sink does,
[radiant-bridge.md](radiant-bridge.md) section 8.4a; T/3 left too little
margin on a link that loses bursts in runs). OWNER-PENDING: a
configuration app (motion only when not riding) and a service tool (motion
only in service mode) do not keep it alive, so a bench session that goes
quiet still falls back; the alternative is any slot with motion permission
in some state.

**Motion in flight when a gate closes** (owner ruling 2026-12-19). The
lock, a fault that degrades the component, and a critical battery end a
motion in progress *failed* with the gate's reason, unless stopping would
do more harm than finishing: **whatever is least likely to cause damage**.
A low battery is a warning (owner ruling 44): the rider's motion in flight
goes on, and the gate closes for it only when the battery becomes critical;
a motion of the component's own (its automation's, a `STOP`'s return) still
meets the gate at low, and the kind's own low-battery rule (the aero
fallback, the tire's `HOLD`) runs then. That is
the kind's choice, and in the end the manufacturer's: the reference core
takes the kind's default from its `motion_survives` hook, and a product
overrides it with `radiant_act_motion_policy` (a weak function; the model's
`motion_policy`). New commands are refused by the gate either way.

| Kind | Default | Why |
|---|---|---|
| Shifting | **Finishes** the shift in progress | It lasts a few hundred ms, and a derailleur stopped between two sprockets drops or skips the chain under load |
| Tire | **Stops** | A change runs for seconds; a pressure held is safe where one driven on through a fault (a leak, a pump) is not. A battery becoming low, and again critical, stops it as HOLD does (the kind's own rule); a rider's change made after the low `HOLD` goes on until critical |
| Dropper | Stops, except a release (no powered motion) and a move to extended (the safe state) under a fault or a battery; a powered fallback under a critical battery goes on under the lock too; a rider's move goes on under a low battery and stops at critical | A post held where it is cannot hurt; a drive pushed on through a fault can |
| Suspension | Stops a commanded change (at critical, not at low); the element's own fallback to its safe setting goes on under a fault or a battery, and under the lock while the battery is critical | A damper between two settings is still rideable; a faulty valve drive pushed on is not |
| Aero | Stops a commanded move, an automatic move and a `STOP`'s return; the move to the lock position, the fallback move to the safe position, and a return or automatic move whose destination is the safe position, go on under a fault or a battery. A rider's move goes on under a low battery and stops at critical (ruling 47, 2026-12-20); the battery fallback then does not run for that crossing (the rider has overridden it, ruling 43). Whether a move is the fallback is recorded when it starts, never inferred from the slot that owns it (review d55671e7) | Where stopping would have to go anyway |
| Fan | A decrease goes on under a fault or a battery; the rider's increase goes on under a low battery and stops at critical; the automation's increase stops at low; anything under the lock stops | Slowing a faulty or starved motor is safe, speeding it up is not |
| Brake, strength | No motion procedure | Their commands start no motion that could be in flight |

**STOP and CANCEL never freeze a motion part way by default** (owner ruling
2026-12-19). `STOP` and `CANCEL` are always obeyed, and the procedure they
end is *cancelled*. What happens to the mechanism is one of four policies:
*keep* (stay where it got to), *return* (go back to where the motion began,
at once), *finish* (complete the motion), *finish then return*. Each kind
has a default, chosen so the rider is never left in a state nobody chose;
a manufacturer may choose another per kind or per motion: the reference
core takes the kind's default from its `stop_default` hook and a product
overrides it with `radiant_act_stop_policy` (a weak function; the model's
`stop_policy`), as `radiant_act_motion_policy` does for the table above. A
return is a motion of the component's own (slot *component*), reported on
page 1 and ended by a later command like any other; a `STOP` during it
lets it finish. A return is an ordinary move for the gate rule above: a
fault or a low battery ends it unless the kind lets a move to its
destination go on (aero: the safe position). Where a motion began is where
the rider's last settled choice was: a move that superseded another begins
where that one began, never at a point passed on the way. A return is not a
settling either: the return, a move that supersedes it, and a `STOP` of
that move all go back to the position that was last settled (review
d55671e7). A lock given up is never driven on to the lock position, so
*finish then return* on the lock motion is *return*. A fallback to the safe
position is never reversed by a `STOP` while its cause stands: it finishes
(aero; review d55671e7). A suspension's and a dropper's follow their rows
below: a `STOP` ends it part way, and with it *at fallback*.

**Under a critical battery nothing a controller sends ends the fallback part
way** (owner rulings 2026-12-27). *At fallback* stays set there (owner
ruling 43), so a suspension's and a powered dropper's move to the fallback
position finishes, also when a command, the rider's own included, has asked
for that position again meanwhile. A `STOP`, a `CANCEL` and a dropper's
`HOLD` are *completed* and the move goes on, unless the manufacturer's
policy for a `STOP` says otherwise. A `LOCK` is *completed* too: the
component is locked at once, finishes the move and stays locked there. A
`RELEASE` of a powered post is *blocked: battery* until the move has ended.
A passive post's release has no motor to finish with: a `STOP`, a `HOLD` or
a `LOCK` ends it where the post is. An aero element's `LOCK` moves it on to
its lock position, as always (future-components 4.5).

**In teach a `STOP` starts no motion** (section 16.6): *return* and *finish
then return* act as *keep*, and a return under way stops where it is. The
lock motion, an aero element's fallback, and any powered fallback under a
critical battery finish.

| Kind | Default | Why | What a manufacturer may choose |
|---|---|---|---|
| Aero | **Return** for a move; the lock motion **finishes** (the element locks); the fallback to the safe position (low battery, lost inputs, communication loss) **finishes** | Every position is ride-safe (4.3), but one left part way is none the rider chose. A lock left part way would hold the element still until a stationary unlock, a race nuisance. A fallback reversed by a `STOP` would leave a low-battery element away from its safe position while the battery is still low | All four. *Keep*, *return* or *finish then return* on the lock motion gives up the lock: the element is unlocked, never left *moving to lock position* with nothing moving. On the fallback, *return* and *finish then return* act as *finish*; *keep* stops it where it is |
| Suspension | **Return** (the setting it began from) | A damper between two settings is in none the rider chose; the reported setting changes only when a change completes | All four (*keep* acts as *return*) |
| Dropper, powered | **Keep**, where the post is (owner ruling 24, 2026-12-19) | Every height is rideable, and a post that moves again after a `STOP` would surprise the rider | All four |
| Dropper, a release | Ends where the post is, as letting go of a lever does | | Fixed |
| Tire | **Keep**: the pressure reached (5.6, the same as `HOLD`) | A pressure held is safe; a tire is not pumped back | Fixed |
| Fan | `STOP`: speed 0. `CANCEL`: the speed reached, but a fan on its way to 0 goes on | Future-components section 12. No `CANCEL` undoes a `STOP` | Fixed |
| Gear changer | **Finishes** at the next gear | A chain cannot rest between two sprockets (shifting section 5.4) | Fixed |
| Brake, strength | No motion procedure | | |

**Component restart with a procedure outstanding.** The new session id makes
every old procedure unknown. A controller that sees the session id change
treats its outstanding procedures as *failed: restart* and reads the actual
state before acting again. **A press is no exception** (owner ruling 23,
2026-12-19, replacing the resend of the same day): a *pressed* or
*released* the remote sent just before it heard the new id, and never saw
answered, may have run before the restart with its answer lost, so it is
not sent again, and the rider presses again. Nor is the *released* of such
a press sent under the new id: there it would count as a short press
(section 16.2). Only a press known not to have run goes again within its
age: one the remote's radio never took, made again under the new id as a
new press, or an `INPUT` command refused *stale session* (section 6). A
lost tap costs a second press; a double shift would surprise the rider.
**The first press made after a restart goes at once**: an `INPUT` (page 35
or 32) opens the slot's control session as `Request Control` would
(section 8), so it never waits behind it.

**Battery: low and critical** (owner rulings 43, 44 and 45, 2026-12-19). A
battery has two levels. Below the declared *low* threshold it is a warning.
Below the *critical* threshold it is so low that the action is likely to
fail (common page 82's *critical*; a critical battery is always low too).
A component acts on a level when the battery reaches it (low, then
critical), not at every reading, and acts again when a level it recovered
from is reached again: the motion in flight ends under the gate rule above,
and the kind's own low-battery rule runs.

**The critical threshold is the manufacturer's** (owner ruling 45,
`critical_battery`). Unset, it is half of the low threshold, rounded down
to a whole percent and at least 1 when low is at least 1: 5 % with the
default low of 10 %. It is worked out at each use, so it follows the low
threshold when that changes at run time (the gear changer's parameter 26).
A value the manufacturer sets stays below low: at or above low it is
clamped to low - 1 (to 1 when low is 1), rather than refused, because a
rider may lower low through parameter 26 after the product shipped, and
the maker's critical level must not then become a second low one. A
manufacturer may set 0: never critical.

- **Low: a warning** (owner ruling 44, every motor kind: shifting,
  dropper, suspension, fan, tire, aero). The rider's commands are taken,
  and a rider's motion in flight when the battery becomes low goes on. The
  maker's automation and the component's own moves (a tire's Maintain
  top-up, a fan's automatic increase, an automatic shift or suspension
  change, an aero automatic move) are refused while the battery is low. A
  kind with a **battery fallback** (aero, future-components 4.9) goes to
  its fallback, and the rider may override it: a rider's move is accepted
  and, as any command from a rider-rank controller does, ends *at
  fallback*. A rider's move already in flight when the battery becomes low
  finishes, and the fallback does not run for that crossing, then or when
  the move ends: the rider has overridden it (owner ruling 47,
  2026-12-20); with no rider's move in flight, the fallback runs. The tire rests where it is (its `HOLD`) once, when low is
  reached; a later rider command overrides it. The next reading of the
  same level does not overrule the rider.
- **Critical.** Every kind refuses ordinary powered movement (*blocked:
  battery*; a fan only its increases; a shift in progress finishes) and
  ends a rider's motion in flight (*failed: battery*) as the table above
  says. A move to the safe state always passes: a release (but not during a
  powered post's move to its fallback), a dropper's move to extended, a
  suspension's change to its fallback setting, an aero move to its fallback
  position, a fan's decrease, a tire's `HOLD` or `STOP`. An element with a battery fallback goes on to it, or stays
  at it. No command, `STOP`, `HOLD` and `LOCK` included, clears *at
  fallback* while the battery is critical, or ends the move there part way.
  `STOP` still ends a motion as its policy says (rulings 42 and 24): the
  fallback in progress finishes, unless the manufacturer's policy is *keep*, which stops it where it is. A rider's move made under a low
  battery ends *failed: battery* when the battery becomes critical, and the
  fallback follows.
- **Recovery.** A battery back above the critical threshold takes the
  rider's moves again under the low rules. *At fallback* stays until the
  component is moved away from its fallback, by the rider at the component
  or, once the battery is no longer low, by its automation, or until a
  rider command ends it (owner ruling 89, 2026-12-22, amending ruling 43).
  If T ran out meanwhile, the communication-loss rule does not run on that
  move: it waits for a controller, as after a fallback of its own.

A component that cannot reach its target ends *failed: battery*. A battery
whose reading is lost (its sensor failed) is neither low nor critical: the
component keeps working and refuses nothing for it, and reports a low
battery so a display prompts "check battery" (section 12.13).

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
  enrolment already uses: PRK = `CMAC(0^128, DH output)`, the label's 16
  ASCII bytes and its terminating zero, and PK_lo, PK_hi the two 32-byte
  X25519 public keys ordered by unsigned byte-wise comparison, lower first,
  exactly as over-air enrolment orders them (`enrol_order` in
  `radiant_sec_pair.c`). It has no nonces and no roles, as enrolment has
  none; `0xF5` pairing's `RADIANT-pair-root` construction (with Na, Nb) is
  not used here. Like enrolment, the exchange is unauthenticated
  apart from physical presence: one window, one set per collection and the
  key-id check (section 28.1.6). There is no fingerprint, because a remote
  has no screen ([radiant-security.md](radiant-security.md) section 7.4).
- *Open-pairing key*: with an open-pairing policy, a controller may take a
  slot without a window, and its `K_slot` is the published constant
  `K_open = trunc128(CMAC(0^128, "RADIANT-act-open"))`. Anyone can compute
  it. That is what open pairing means: the tag then proves only freshness and
  well-formedness, and the role is the manufacturer's declared default.
- *Session key* `K_sess = radiant_sec_kdf(K_slot, "act", session_id,
  base_devnum)`, using the existing KDF with a new 3-character label, and
  the component's base device number as the pinned KDF has it (a component
  never re-rolls it, so it is also its device number on the air). A new
  session id changes every key, so no counter needs to persist in flash.
  Within a session the last accepted counters live in retained RAM beside
  the session id (section 6).

**Tag.** `tag = trunc64(CMAC(K_sess, B0 || body))`, where `B0` is one
16-byte block:

| Bytes | Field |
|---|---|
| 0 | Domain `0x08` (`RADIANT_SEC_DOM_ACT`, the next free domain byte) |
| 1 | Direction: `0x00` controller to component, `0x01` component to controller |
| 2 | The component's device type (`0x62`-`0x67`, `0x73`, `0x74`) |
| 3-4 | Component device number, LE |
| 5-8 | Session id, LE |
| 9 | Controller slot |
| 10-13 | Procedure counter, LE (section 6) |
| 14-15 | Age field exactly as sent, zero-extended, LE: byte 7 of the burst (10 ms units) or the 4-bit code of page 35 (section 14). The controller recomputes the tag for each retransmission. 0 in the component-to-controller direction |

The covered message after `B0` is fixed per form in section 14: bytes 0-15
of the page 32 burst (which hold the opcode and parameters, exactly as the
Control Point carries them), bytes 0-3 of page 35, or the 8 page bytes of a
tagged response. Reference vectors pin the bytes (section 26). Two things keep other MACs from
verifying as an actuator tag: the key (`K_sess`, derived with its own label
from a key no other protocol uses) and the domain byte. The existing domains
put their byte at offset 8 of `radiant_sec_nonce_block`, and this block puts it
at offset 0. The domain byte goes into the `RADIANT_SEC_DOM_*` list in
`radiant_sec.h` when the code is written (Phase 3), so nobody reuses it.

**Size and carriage** (owner ruling 2026-12-18). Body plus the trailer
(the slot, in bits 0-3 of a byte it shares with the maximum-age code; a
session check byte; a 4-byte counter; an age byte; an 8-byte tag: 15 bytes)
does not fit one 8-byte page.
It travels as an **ANT burst**, in both directions, because a stock ANT
chip can send one: a command is a 3-packet burst (section 14.1), and a
tagged response a 2-packet burst (section 14.3).

**Rider inputs have a one-frame form with a 32-bit tag** (owner ruling
2026-12-15, ruling 28 of the actuator plan; kept on 2026-12-18). A remote
that answers one beacon (`ri`, guideline section 5.4) has one 8-byte frame,
and the trailer above does not fit it. The frozen bytes are page 35
(section 14.4):

| Byte | Field |
|---|---|
| 0 | Page number 35, *Input* |
| 1 | Bits 0-3 control id, bits 4-5 action (0 released, 1 pressed, 2 held), bits 6-7 the low bits of the press id |
| 2-3 | Bits 0-11 the low bits of the procedure counter, bits 12-15 age code (100 ms steps) |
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
tag is 64 bits, in the second packet of a 2-packet burst (section 14.3). Page 33 broadcast for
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

- **A link without encryption ends.** Outside a pairing window, the component
  disconnects a central that has not encrypted its link after 10 s. Such a
  link reads only Feature, and it would keep out the controllers when no
  link is left. A component with the open pairing policy keeps the link.
- **LE Secure Connections only.** A legacy pairing is refused. This is not
  done with `CONFIG_BT_SMP_SC_ONLY`, which also demands level 4 and so refuses
  Just Works. Instead, the pairing layer checks the SC flag when pairing
  completes and unpairs a legacy bond at once. No code in the repo enables
  LESC policy yet.
- **Levels, per operation** (owner ruling 2026-12-19). The likely setup is
  a component bonded at level 4 to the controller that commands it, and a
  head unit on a separate level-2 bond that only displays: it reads and
  subscribes, and never writes a command. So display needs level 2, and
  only what changes state or carries a key needs level 4. Feature alone is
  open, because discovery reads it before pairing:

  | Operation | Security mode 1 level needed |
  |---|---|
  | Read Feature | None (level 1). Feature is read before pairing, and the same values are public on RadiANT and in advertising |
  | Read a Data characteristic; subscribe to Status, Event, Data, the Control Point or RACP | 2, an encrypted link (`BT_GATT_PERM_READ_ENCRYPT`, `BT_GATT_PERM_WRITE_ENCRYPT` on the CCCD, section 23.3). Below it: *Insufficient Encryption* |
  | Write the Control Point or RACP | 2, LE Secure Connections; **4 when the component declares it** (page 49 subpage 1 byte 2 bit 4, Feature) |
  | *Add Controller* (`0x23`, it carries a key) | **4, always**, whether or not the component declares level 4. A component that cannot pair with numeric comparison, passkey or out-of-band data has no app route |

  A component that can pair with numeric comparison, passkey or
  out-of-band data declares level 4. A bond below level 4 on such a
  component is kept, with its slot and role, so a display-only head unit
  can bond at level 2; its writes are refused at the gate with
  *Insufficient Authentication*. Level 4 is checked in the write handler
  (`bt_conn_get_security() >= BT_SECURITY_L4`). Zephyr's
  `BT_GATT_PERM_WRITE_LESC` is not enough on its own: it only checks that
  the bond is an SC bond, so a Just Works SC bond passes it
  (`subsys/bluetooth/host/gatt.c`, the `BT_GATT_PERM_LESC_MASK` check).
- **Level 4 for everything, a manufacturer option**
  (`CONFIG_RADIANT_BLE_ECOMP_L4_ALL`, default off). A maker that wants no
  lower-level link at all builds with it: every read, subscription and
  write needs level 4 (*Insufficient Authentication* below it, Feature
  included), a bond below level 4 is refused when pairing completes and
  deleted, and the component must declare level 4. Nothing new goes on the
  air: a controller learns it from the refusal of its first read.
- **The steps, signals and messages** of a pairing are the same for every
  kind: guideline
  [section 5.5](radiant-dual-radio.md#55-pairing-a-controller-with-a-component).
- **Pairing window.** New bonds only inside the physical-action window of
  `radiant_ble_pairing`, unless the component's policy is open pairing.
- **Bond to slot.** When a pairing completes bonded, the component creates a
  controller slot keyed by the peer's identity address (with the IRK, so a
  phone's rotating address maps to the same slot). Its role is
  - the role the window was opened for (a remote window grants *rider
    remote*; an app window is the configuration window and grants
    *configuration app*; guideline section 5.5), or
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
- **A reset at the component.** A maker SHOULD offer a way to remove every
  controller at the component itself, without an app: the 15 s hold of guideline
  [section 5.5](radiant-dual-radio.md#55-pairing-a-controller-with-a-component)
  (owner ruling 114, 2026-12-23). Each slot goes as with *Remove Controller*
  (event 7, cause 1), its bond and its input map entries with it. The root is
  rotated once for all of them, and first (section 28.2.5). The parameters, the
  lock, G and the pairing counter (section 28.1.4) stay. Nothing moves for
  communication loss until a controller is paired and heard again (section 9,
  owner ruling 115). The same holds after *Remove Controller* on the last one
  (owner ruling 121, 2026-12-23), except for a fan, which stops.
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
`X_AUTH` on page 1, if enabled, uses a broadcast-only root shared by the
component's confirmed RadiANT controllers (section 28.2), not a slot key.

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

---

## Part 3: v1 bytes (Phase 1)

Owner rulings this part applies (2026-12-18, with every earlier ruling kept):
commands travel as an ANT burst in both directions, and the `ri` lever
keeps its one-frame *Input* form; the fan (kind 8) keeps `0x62`, rounds
stepped and floored targets up, is always *stationary*, and sets its own
override timeout (10 min by default); strength's resistance control stays
out, with its opcodes `0x30`-`0x3F` and its page 14 reserved. Everything is
version 1. Device types are provisional.

## 11. Phase 1 freeze decisions

Where the earlier text left a choice open, Phase 1 took the simpler option,
or the one closer to ANT+. Each is listed here for the owner's review.

| # | Decision | Section |
|---|---|---|
| 1 | A command is always a **3-packet burst** (24 bytes). A tagged response is a **2-packet burst**. A 2-packet command would leave no byte beside the page byte and the 15-byte trailer (section 14.1), too few for any command | 14.1, 14.3 |
| 2 | A command body is **at most 8 bytes** (opcode and 7 parameter bytes) on both radios, so every opcode travels on both. The one exception is *Add Controller*, which carries a key and exists on BLE only | 15.1 |
| 3 | The maximum age is a **4-bit code** (10 ms x 2^(n-1), 0 = the component's default); the age so far is a uint8 in 10 ms. A controller does not retransmit a command whose age would pass 2.52 s. A BLE command always takes the default maximum age (common parameter 6) | 14.1 |
| 4 | A burst names the **low byte of the session id** it was made for. A mismatch is answered *rejected: stale session* in the broadcast form of page 33, untagged and without a tag check, and page 48 follows. An `ri` frame has no room for it, so there a stale command is a bad tag | 6, 14.1, 14.4 |
| 5 | Page 48 (which holds the session id) goes out **at least every 128 messages**, not 64. Discovery keeps one message in 64, the budget strength already plans with, and page 48 takes every second discovery slot | 13.3 |
| 6 | The `ri` tag is **32 bits**, as ruled on 2026-12-15 (actuator plan ruling 28) and as section 10.1 already said. The 2026-12-18 brief for this phase mentioned 40 bits; the owner confirmed 32 on 2026-12-18 (section 11.1) | 14.4 |
| 7 | The `ri` age is a **4-bit code in 100 ms steps**, rounded up, 15 = 1.5 s or more. For *pressed* and *held* it is the message's own age; for *released* it is the age of its press | 14.4 |
| 8 | The `ri` form is **page 35**. Any RadiANT controller whose role may send *Input* may send it, `ri` or not | 14.4 |
| 9 | A tagged response is **any 8-byte page followed by a tag packet**. The tag binds slot, session, the procedure's full counter and the page bytes. A controller ignores a non-terminal state that arrives after a terminal one for the same procedure, so a replayed earlier state cannot mislead it | 14.3 |
| 10 | **Every kind's primary state page is page 1**, the suspension's too (the first draft had 16). State pages are 1-15; 16-31 are reserved for every kind. No old ANT+ page number is kept | 13.2 |
| 11 | Page 84 (ANT+ subfield data) is not used | 13.2 |
| 12 | **Opcode ranges**: common `0x00`-`0x0F` and `0x20`-`0x2F`; **`0x10`-`0x1F` and `0x30`-`0x3F` are local to each kind**, so every kind numbers its own commands from `0x10` and the same number means different commands on different kinds (the kind byte of page 48 and Feature says which). `0x80` is the Control Point's response opcode and is never a command. No strength or gear changer opcode moved | 15.1 |
| 13 | **Motion verbs shared by several kinds are common opcodes**: `MOVE_TO(%)`, `SET_POSITION(id)`, `STEP(n)`, `TOGGLE`, `HOLD`, `STOP`, `CANCEL`. The dropper's `EXTEND_FULL` and `RETRACT_FULL` are `SET_POSITION(extended)` and `SET_POSITION(lowered)`; `MOVE_BY` is `STEP`; the fan's `SET_SPEED` is `MOVE_TO`. The gear changer keeps its own `SHIFT` and `TOGGLE` (kind opcodes `0x10`, `0x12`), as Phase 1b froze them, and answers the common `0x28`-`0x2C` *Op Code Not Supported* | 15.1 |
| 14 | **No profile result codes.** The Control Point indication is `0x80`, opcode, base result code, and on *Success* the command's response parameters only (no procedure id). The lifecycle state and the one reason byte go in the Status notification that follows every result | 15.3 |
| 15 | **One reason table, one decision-reason table, one mode list** for every kind. Mode 5 is *setup* and 6 is *storage*, so the tire's *storage* moves from 5 to 6 and the gear changer keeps its 5. The decision-reason table starts with the gear changer's values as Phase 1b froze them (0 other, 1 sequential, 2 compensating, 3 cadence, 4 gradient, 5 speed, 6 protection) and continues from 7 | 12.7, 15.5, 15.6 |
| 16 | *Completed* carries only its basis. The dropper's maximum release time ends a release *Completed*, and the dropper's release-ended event (16) names the cause | 15.5, 24.4 |
| 17 | *Inhibit* is the lock (`LOCK`, `UNLOCK`), not a mode. `SET_MODE` has no inhibit value | 12.12 |
| 18 | **No range characteristics in v1.** Ranges are declarations (in Feature) and limit pages (in Data). This departs from the guideline's conventions row, which names the FTMS pattern: FTMS has no declarations, and this service has | 23.2 |
| 19 | **RACP is the SIG Record Access Control Point** (`0x2A52`) inside the service. Filter type `0x01` is the event number. A kind's own record streams take filter types from `0x10`: strength's attempt ID and set ID become `0x10` and `0x11` (they were 1 and 2 in its draft). An operator without an operand may carry one filter-type byte to name the stream; with none it means events | 23.6 |
| 20 | **Page 70 follows the ANT+ layout** for an ordinary request (command type 1), with the entry selector in its descriptor bytes. Record requests use a new command type, `0x40`, with the RACP opcode, the operator and a 16-bit operand. The *range* operator is BLE only. A private page is never sent for page 70: it is read with the **Query** command, whose parameters are bytes 1-7 of a page 70 | 22 |
| 21 | **Events carry no time stamp** in v1: a 16-bit wrapping event number orders them within a session, and the session id orders sessions | 17 |
| 22 | **One new common declaration**: 4, power source (the fan's battery question, for every kind). Wake and standby stays the kind's: every kind on the standby grid declares it as its declaration 17 in the gear changer's layout ([radiant-shifting.md](radiant-shifting.md) section 5.3), so the dropper and the suspension copy it | 21, 24, 25 |
| 23 | **Control ids are 0-15** everywhere: 4 bits fit the `ri` frame, and a control description holds 16 | 16.1 |
| 24 | **The press id is 8 bits** on a burst and on BLE, wrapping; a press id is *new* when it is 1-127 ahead of the newest accepted for that slot and control ([radiant-shifting.md](radiant-shifting.md) section 5.4). An `ri` frame carries its low 2 bits, extended against that newest id (section 14.4, corrected 2026-12-26) | 16.2 |
| 25 | **Parameter ids, declaration ids and event codes are common in 1-15 and the kind's from 16**, so two kinds use the same numbers for different things, as they do for opcodes `0x10`-`0x1F`. A parameter id is one byte. Reason codes are the exception: common 0-63, the kind's from 64, because the common table is already 32 long | 15.1, 15.5, 17, 19, 21 |
| 26 | A parameter value is **at most 5 bytes**. A list parameter takes an index. A descriptor's names are UTF-8 in 4-byte chunks, at most 16 bytes | 19 |
| 27 | **Channels.** Dropper and suspension use the gear changer's grid (273 counts awake, every 30th slot in standby, so observers open at 8190). Brake, aero and tire run at 4096 (8 Hz), the fan at 8192 (4 Hz). RF channel 57 (2457 MHz), transmission type `0x05` | 13.1 |
| 28 | Each kind's **BLE Data** characteristic carries its page fields without SEQ: the mandatory groups always, the optional ones behind flag bits in page order, and the characteristic grows only at its end | 23.2 |
| 29 | Common feature bits 9-15 stay reserved. The command set already says whether *Input* is accepted | 18.3 |
| 30 | The **command set** is three 16-bit bitmaps: `0x00`-`0x0F`, `0x10`-`0x1F` (the kind's) and `0x20`-`0x2F`. The kind's second range `0x30`-`0x3F` is reserved in v1 and has no bitmap yet | 18.2 |
| 31 | The communication-loss time T on page 49 is a uint16 in 1 s | 18.2 |
| 32 | A RadiANT controller's **fixed identity** (shown to an app, so it can tell that two slots are one controller; on RadiANT it replaces nothing, section 28.1.6) is a 32-bit value in record 7 of *Describe Controller*. A BLE controller's is its identity address | 16.4 |
| 33 | *Add Controller* (the app route of guideline section 5.6) is BLE only and may be written with a GATT long write | 15.1 |
| 34 | Page 56 is a layout only: a statistic id and a uint32. No statistic is defined | 20.5 |
| 35 | **The input timing parameters are the kind's**, not common: the gear changer's are its parameters 19-25 ([radiant-shifting.md](radiant-shifting.md) section 5.5), with the one common preset there. A kind that takes long, double or chord patterns later copies those meanings and defaults. Only the input map entry (common parameter 9) and the resolved assignment (common parameter 10) are common | 19.3 |
| 36 | The fan's power source moves from its declaration 16 to common declaration 4, and its decision reasons use the common table (the values change from the draft) | [radiant-future-components.md](radiant-future-components.md) 12.4, 12.8 |
| 37 | A forwarded rider input (shifting section 3.6) is marked by **command reason class 4**, not by a flag of its own | 12.7 |
| 38 | Strength's history request for a paired controller is the Query command carrying a page 70 record request, so its IDs get the 16-bit operand | 22 |
| 39 | The failed-tag counts are uint24 per slot and in total, with a separate count of frames the rate cap left unverified | 20.2 |
| 40 | UUID aliases: `0x0001`-`0x0007` common, `0x0100 + 16 x kind` onwards per kind. The spike's `0x0B00`-`0x0B04` are not reused | 23.1 |
| 41 | **`INPUT` is opcode `0x08`**, with the body Phase 1b froze: request sequence, control id, function, action, press id, press age. The common `0x00`-`0x0F` block is laid out around the two numbers 1b assumed (`Request Control` `0x00`, `INPUT` `0x08`) | 15.1 |
| 42 | **Every relative command carries its request sequence in parameter byte 0** (`INPUT`, `STEP`, `TOGGLE`, and a kind's relative commands), on both radios, so the body is the same; on RadiANT it is the low byte of the counter and is not used | 6, 15.1 |
| 43 | **Pages `0x20`-`0x23` are common component pages on every component type, and the security envelope keeps `0x24`-`0x2F`** there. A component does not run the telemetry envelope's descriptor: its commands are tagged by the keys of section 10, and its broadcast state takes `X_AUTH` in page 1 byte 7. The envelope's two named future uses (epoch announcement, TESLA key disclosure) fit in the 12 pages kept. The registry checker requires `0x24-0x2F` on a component type instead of `0x20-0x2F` | 13.2 |
| 44 | Device types of the Equipment Component Service have the registry status **`provisional`** | [profile-registry.md](profile-registry.md) |
| 45 | **Teach by buttons** has one grammar (section 16.6): open, choose, press, confirm, at most 30 s, no new motion while it runs (a `STOP` ends one where it is). Its result is an ordinary input map entry | 16.6 |
| 46 | Strength's *set in progress* is strength's kind reason 64, a refinement of *blocked: busy* | 15.5 |
| 47 | **A scalar parameter has no index byte** in `Set Parameter` and `Get Parameter` (opcode, id, value), as Phase 1b's vectors write them; a list parameter puts its index after the id | 15.1, 19 |
| 48 | Phase 2 clarification: a **second configuration session** while another holds configuration is *rejected* reason 30, Control Point `0x05` (section 15.3), not *blocked* | 12.13, 15.3 |
| 49 | Phase 2 clarification: an **override** starts with a rider-rank Motion or Mode command while automation is on or a lower rank set the target (not with a `STOP` or `CANCEL` that ended nothing, section 8); further rider commands renew it; it ends at its timeout (cause 0), a rider preset (2), or the rider's `SET_MODE` or Release Control (1) | 12.6 |
| 50 | Phase 2 clarification: *not while riding* is *blocked* reason 27; a service tool's motion outside service mode is *blocked* reason 4 (neither for `STOP`, `CANCEL` or a tire's `HOLD`, section 8); any command before `Request Control` in the session is *rejected* reason 1, on both radios, except an `INPUT`, which opens the slot's control session (owner ruling 2026-12-19: the first press made after a restart goes with no added latency) | 12.9, 15.5 |
| 51 | Phase 2 clarification: `Request Control` with description revision `0xFF` is a controller that has no description, and is accepted | 15.1, 16.4 |
| 52 | Phase 2 clarification: event 1 (procedure) is logged only for Motion and Mode procedures that executed | 20.3 |
| 53 | Phase 2 clarification: a repeated `ri` frame is recognised against the last 4 accepted counters of its slot: it is answered and not run again, and is not counted as a bad tag | 14.4 |
| 54 | Phase 2 clarification: suspension `STEP` saturates at the last setting, and is *blocked: at limit* only when no setting is left in that direction | Part 3 |
| 55 | Phase 2 clarification: the teach list's *adjust* item, and the adjust modifier, are input-map action 4 (trim) with value 0 | 16.6 |
| 56 | Phase 2 clarification: an *Input* that is *held*, *released* or ignored by rule 3 is answered *completed*, basis 3 | 16.2 |
| 57 | Phase 2 clarification: event 0 (end of a transfer) answers a Query or RACP request and is not kept in the event ring | 20.3 |
| 58 | Phase 2 clarification: a RadiANT RACP-style request is answered with the Query answer pages, tagged to the requester | 17, 20.3 |
| 59 | Phase 2 clarification: a **pending slot** (section 28.1.6) answers any command other than `Request Control` *rejected* reason 2 | 28.1.6 |
| 60 | Phase 2 clarification: the reference model sends its routine pages in one window in eight when `X_AUTH` is on (section 28.2.6 leaves the share to the maker). A discovery or cadence page that falls due outside a routine window waits for the next one. Strength keeps its own schedule (strength section 4.6), so its windows may have holes; in a pairing window its page 60 takes the even messages and the 4.6 schedule the odd ones | 28.2.6 |
| 61 | Phase 2 clarification: a stale-session answer beyond one in any 4W messages (section 28.2.6) is not sent at all; the controller's retransmission is answered in a later window | 28.2.6 |
| 62 | Phase 2 clarification: the answer to a controller's `Remove Controller` of its own slot (section 28.1.6) is still tagged, with the session key of the slot it removed. It is sent again as any other terminal answer (section 14.3), and to a repeat of that command under the same counter; the removed key answers nothing else, and not once the slot is taken again | 28.1.6 |
| 63 | Phase 2 clarification: a slot holder's Query for the tagged page 49 subpage 3 is a page 70 data request for page 49, descriptor 1 = 3; it is answered only as a private (tagged) answer, and only while page 1 carries `X_AUTH` | 28.2.3, 14.3 |
| 64 | Follow-up clarification: on BLE the Control Point response and Status of a `Remove Controller` of the writer's own slot still go to that link, before its bond is deleted (the indication is confirmed first) | 23.3, 28.1.6 |
| 65 | Follow-up clarification: a Data value longer than 20 bytes is notified only on a link whose ATT_MTU holds it (section 23.2) | 23.2 |

### 11.1 Owner rulings at the Phase 1 checkpoint (2026-12-18)

| # | Ruling |
|---|---|
| 1 | The `ri` one-frame tag stays **32 bits** (decision 6) |
| 2 | **One RF channel for every drivetrain** (RF 57 in v1). Two 120 Hz grids on one channel are separated by the 0-1 ms per-slot timing offset of the link review, tested at bench block B8; the announced-move plan is the fallback only if that fails. No channel is chosen at pairing. *2026-12-25:* the owner decided to adopt the offset. Its rule is section 13.1.1, in force since 2026-12-27 |
| 3 | **Strength page 1 is exempt** from the mode field and the last-procedure byte in v1 ([radiant-strength.md](radiant-strength.md)); resistance control (v2) adds both on page 14 |
| 4 | **RadiANT history replies are tagged, not encrypted**, in v1: anyone in range can read them, as with the live pages they repeat. Earlier-session history stays BLE only |
| 5 | Three gaps are settled in Phase 2 of the build plan, with research and bench tests as needed: the RadiANT pairing channel and beacon bytes, the `X_AUTH` counter scheme on a component's page 1, and how app-route commands reach a remote |
| 6 | **Pairing on RadiANT happens on the component's own channel** (2026-12-18): page 60 carries the window, its key set and the result; page 61 carries the controller's key set as acknowledged data. No pairing channel, no pairing bit, nothing handed over (section 28.1) |
| 7 | **Page 1 `X_AUTH` is the stock spread MAC counted by message index** (2026-12-18), anchored by page 49 subpage 3. Optional, declared by page 49 subpage 1 byte 2 bit 7, off by default (section 28.2) |
| 8 | **The page 1 key's root reaches a controller wrapped after a RadiANT pairing, or out of band** (2026-12-18). Not over BLE. Since ruling 12 it is wrapped under the confirmed slot's key (section 28.2.4) |
| 9 | **The recommended W is 4** (2026-12-18; section 28.2.6) |
| 10 | **No app command reaches a remote in v1** (2026-12-18). The app configures a remote's behaviour through the component; a RadiANT-only remote pairs by the window (section 28.3) |
| 11 | **The guideline follows**: [radiant-dual-radio.md](radiant-dual-radio.md) sections 5.5 and 5.6 match section 28 (2026-12-18) |
| 12 | **The page 1 key comes from a broadcast-only root** (2026-12-18), separate from every other key, deriving only the page 1 key. It is wrapped to each confirmed RadiANT slot, and a new one is drawn when any RadiANT slot not keyed by `K_open` is removed and at a factory reset, then sent to each remaining slot at its next `Request Control`. A removed remote loses verification at the rotation (sections 28.2.4, 28.2.5) |
| 13 | **Section 28 freezes after its round 5 review fixes, and the epoch cap is 4096** (2026-12-18): a listener with no slot takes a clear subpage 3 as a tentative anchor only when its key epoch is at most 4096 above its floor's (section 28.2.7, rules 5 and 6) |


## 12. Common rules

The other kinds' drafts asked for additions to this model:
[radiant-future-components.md](radiant-future-components.md) section 7
(items 1-33) and section 12.11 (items 1-3), and
[radiant-shifting.md](radiant-shifting.md) section 12 (items 1-11). They are
normative here from Phase 1, for every kind. Each subsection states the
rule; the drafts keep the reasoning. Section 27 maps each item to its
place.

### 12.1 Kinds, device types and feature bits

- **The component kind** is a byte in page 48 and in Feature, and in the
  advertising service data (sections 18.1, 23.8):

  | Kind | Component | Device type | Kind opcodes in v1 (section 15.1) |
  |---|---|---|---|
  | 1 | Seatpost (dropper) | `0x73` | `0x10` Release |
  | 2 | Suspension | `0x74` | none |
  | 3 | Brake | `0x63` | `0x10` Set ABS Mode |
  | 4 | Active aero element | `0x64` | none |
  | 5 | Tire pressure actuator | `0x65` | `0x10` Set Pressure |
  | 6 | Strength | `0x66` | `0x10`-`0x15`; `0x30`-`0x3F` reserved for resistance control |
  | 7 | Gear changer | `0x67` | `0x10`-`0x14` |
  | 8 | Fan | `0x62` | `0x10` Set Oscillation |
  | 9-239 | Reserved for future kinds | | |
  | 240-252 | Manufacturer | | |
  | 253-255 | Sentinels | | |

  One device type per kind. All are **provisional** claims in
  [profile-registry.md](profile-registry.md): a provisional claim reserves
  the number and publishes the v1 schema, may be withdrawn, and becomes
  final when the beta ends.
- **Feature bits 16-31 are kind-specific.** Bits 0-15 are common (section
  4). Bit 31 of every kind stays reserved. **Feature bits are for
  structure only**: a bit announces an optional page, field group or
  command group. Anything descriptive is a declaration (section 21). There
  is no "extended bits" flag; a kind that runs out grows by declarations.
- **The service name** is *Equipment Component Service*. Its shared
  characteristics are named for it (Feature, Control Point, Status, Event);
  each kind keeps its own Data name.
- **Kind-local numbers.** Opcodes `0x10`-`0x1F` and `0x30`-`0x3F`,
  parameter ids, declaration ids and event codes from 16, and reason codes
  from 64 belong to the kind: the same number means a different thing on
  another kind. A receiver reads them against the kind byte.
- **Page ranges**: a kind uses state pages 1-15 and kind declaration
  pages 58-59 (kept reserved in v1). Every other page number is common
  (section 13.2).

### 12.2 Requirement levels and how the profile grows

- Every field, page, command and declaration has a level: **M** mandatory,
  **C** conditional on a named capability, **O** optional (its own bit or
  declaration), **X** experimental (manufacturer range, no
  interoperability guarantee).
- **Growth is additive.** New fields take new flag bits, pages, ids or
  enumeration values. Reserved values read as *unknown*. The profile
  version stays 1 for the whole beta.
- **Retire and replace.** A wrong v1 item is retired: its bit, page or id
  is never reused, and the correction takes a new one. A wrong kind has its
  provisional device type withdrawn.
- **Not offered is one case** (owner ruling 2026-12-19). An optional item
  a component lacks and an item its maker leaves out because it is unsafe
  for that design are the same thing to a controller. The component
  declares what it offers with what it already sends, and adds nothing to
  say why:
  - an opcode, by the command set (page 49 subpage 2; Feature);
  - an optional page, field group or command group, by its feature bit;
  - a parameter, by its descriptor (none for a parameter it lacks;
    *writable* clear for one no command may set);
  - one value of a command that the kind singles out, by a kind feature
    bit (the brake's *ABS off by command*,
    [radiant-future-components.md](radiant-future-components.md) section
    3.1). A kind adds such a bit only for a value with a safety reason to
    be withheld.

  Every one is refused the same way: *rejected*, reason 11 *not supported*
  (on BLE, *Op Code Not Supported* for an opcode and *Invalid Parameter*
  for a value, section 15.3). A value outside a parameter's declared range
  is a different case and stays *out of range* (3). No feature bit,
  declaration or reason tells "optional" from "disabled for this design";
  a controller needs neither.
- **Experiments go to the manufacturer ranges first** (`0xF0`-`0xFC` for
  ids and enumerations, `0xF0`-`0xFF` for pages and opcodes), and are
  promoted to a standard id once settled, never in place.
- **A BLE Data characteristic grows only at its end**: a new flag bit's
  field goes after every existing field; a receiver parses the fields of
  the bits it knows, in order, and stops at the first set bit it does not
  know, keeping what it has; a list carries its count and fixed-size
  elements.

### 12.3 Decisions outside RadiANT, and direct listening

- **RadiANT carries data and commands; decisions are made elsewhere**: on a
  head unit, a watch, a phone, a rider's script, or in a maker's own
  firmware (the component's automatic mode). The profile standardises the
  data a decision needs, the commands that act on it, why something changed
  and the guards a component always enforces. **No command carries sensor
  data to a component.**
- **Direct listening.** A component that reacts to another sensor listens
  to it itself. What it hears is reported as measurement records (section
  12.6) with the source *another sensor or component*. An input older than
  its timeout (common parameter 7) is reported *stale* and never used.
  Verifying the source is optional. The binding (which sensor, which key
  if any) is a manufacturer matter in v1: a maker may let a rider pair the
  component to any ordinary ANT+ or BLE sensor, and the rules for pairing a
  controller do not apply to it (future-components section 2.13).
- **One binding is standard: a group's gear changers** listen to page 1 of
  the other gear changers of their group
  ([radiant-shifting.md](radiant-shifting.md) section 3.7). Joining a group
  makes that binding.

### 12.4 Encoding rules

The guideline's sentinels apply (the top three values of an unsigned type,
the bottom three of a signed one), with five rules:

1. **Wrapping counters use the whole range and have no sentinels.** A
   counter restarts at 0 only when the session id changes. A device that
   does not keep a counter says so by its feature bit or flag.
2. **Saturating fields stop below the sentinels**: a uint8 at `0xFC`, a
   uint16 at `0xFFFC`, meaning "this value or more"; a sint16 at `0x7FFF`
   ("this value or more") and at `0x8003` ("this value or less").
3. **Enumerations reserve `0xF0`-`0xFC` for manufacturers.** A 4-bit
   enumeration uses 15 as *unknown* and 14 as *manufacturer*. A 2- or 3-bit
   field defines its own top value.
4. **Absent is not unknown.** A field that can legitimately be empty has a
   separate *present* bit.
5. **Percent fields are uint8 in 1 % steps, 0-100.**

### 12.5 Page categories, SEQ, and page 1

| Category | Pages | Sent |
|---|---|---|
| Primary state | Page 1 of each kind | Most messages |
| Extended state | Pages 2-15 | Interleaved, or on request |
| Procedure status | Page 33 | At every change, repeated, and on request |
| Discovery | Pages 48, 49, 57 | One message in 64, and on request |

- **SEQ**, 4 bits: bits 0-3 of byte 1 on a fixed-layout state page, and
  bits 0-3 of byte 7 on a measurement record page and on page 33. It
  advances at most once per message, when a new set of values sampled
  together is published. An extended page is sent within 15 messages of
  its snapshot, or not at all. A repeated page 33 carries the SEQ current
  when it is sent. BLE needs no SEQ: one notification is one snapshot.
- **Byte 7 of every kind's page 1 is free** for the `X_AUTH` tag
  ([radiant-security.md](radiant-security.md) section 3.2). A component
  that turns `X_AUTH` on sets its secured range to page 1 alone. Without
  `X_AUTH` the byte is `0xFF`. Its counter is the message index (section 28.2).

### 12.6 Measurement records and the quantity dictionary

A quantity a kind has no fixed field for goes in a **measurement record**,
one per page, on the kind's record page, rotating through the quantities
declared in common declaration 3.

| Byte | Field |
|---|---|
| 0 | The kind's record page number |
| 1 | Quantity id (dictionary below; `0xF0`-`0xFC` manufacturer, level X) |
| 2-3 | Value: type, unit and sentinels from the dictionary |
| 4 | Bits 0-1 validity: 0 valid, 1 provisional, 2 stale, 3 invalid. Bits 2-3 source: 0 own sensor, 1 another sensor or component heard directly, 2 reserved, 3 model or estimate. Bits 4-5 calibration: 0 calibrated, 1 factory values, 2 needs calibration, 3 not applicable. Bit 6 used by the component's automation now. Bit 7 triggered the last automatic decision |
| 5-6 | Age, uint16, 1 ms, saturating at `0xFFFC` (65.5 s or more) |
| 7 | Bits 0-3 SEQ; bits 4-7 reserved (0) |

On BLE the same record, bytes 1-6, is an element of a list in a Data flag
group, after a uint8 count. **Age counts from the original measurement**,
across every hop: a component passing a value on adds the time it has
already spent on the way, and a quiet source's age keeps growing until it
is *stale*. A value is never repeated as if it were fresh.

**The quantity dictionary** (one list for every kind; ids allocated in
order):

| Id | Quantity | Type, unit |
|---|---|---|
| 1 | Wheel speed | uint16, 0.01 m/s |
| 2 | Brake applied (heard from a brake component) | uint16: 0 released, 1 applied |
| 3 | Lean angle | sint16, 0.1 ° |
| 4 | Apparent wind yaw | sint16, 0.001 rad |
| 5 | Apparent wind speed | uint16, 0.01 m/s |
| 6 | Gradient | sint16, 0.01 % |
| 7 | Air temperature | sint16, 0.01 °C |
| 8 | Lever position | uint16, 0.01 % of travel |
| 9 | Brake line pressure | uint16, 0.01 bar |
| 10 | Brake force | sint16, 1 N |
| 11 | Brake torque | sint16, 0.1 N·m |
| 12 | Deceleration | sint16, 0.01 m/s² |
| 13 | Rotor temperature | sint16, 0.1 °C |
| 14 | Pad remaining | uint16, 0.01 mm |
| 15 | Ambient pressure | uint16, 1 hPa, absolute |
| 16 | Actuator current | uint16, 1 mA |
| 17 | Actuator temperature | sint16, 0.01 °C |
| 18-25 | Strength quantities: [radiant-strength.md](radiant-strength.md) section 4.3 (Phase 1b) | |
| 26-27 | Gear changer quantities: [radiant-shifting.md](radiant-shifting.md) section 5.2 (Phase 1b) | |
| 28-239 | Reserved | |

### 12.7 Command reasons, decision reasons and modes

**Command reason**, one optional byte a controller appends to a Motion or
Mode command (its last parameter byte; `0xFF` or absent = none). The
component does not act on it; it records it with the procedure (page 33
byte 7, bits 4-7) and in the event.

| Bits 4-7: class | Bits 0-3: detail |
|---|---|
| 0 operator | 0 |
| 1 preset | 0 |
| 2 external automation | 0 other, 1 speed, 2 terrain, 3 route, 4 schedule, 5 physiology (heart rate, power) |
| 3 service | 0 |
| 4 forwarded rider input ([radiant-shifting.md](radiant-shifting.md) section 3.6). A member gives it a rider remote's rank only from its own primary's slot, and only for shifts, toggles and trim | 0 |
| 5-13 reserved; 14 manufacturer | |
| 15 none (the byte is `0xFF`) | 15 |

**Decision reason**, carried by every automatic change a component's own
firmware makes (a kind's state page, event 2). One table for every kind:

| Value | Reason | Value | Reason |
|---|---|---|---|
| 0 | Other | 11 | Operator |
| 1 | Sequential (shifting) | 12 | Input lost |
| 2 | Compensating (shifting) | 13 | Battery |
| 3 | Cadence | 14 | Fault |
| 4 | Gradient | 15 | Lock |
| 5 | Speed | 16 | Heart rate |
| 6 | Protection | 17 | Power |
| 7 | Braking | 18 | Schedule |
| 8 | Cornering | 19 | Terrain or impacts |
| 9 | Crosswind | 20 | Pedalling |
| 10 | Temperature | 21-239 | Reserved; `0xF0`-`0xFC` manufacturer; `0xFF` none since boot |

Values 0-6 are the gear changer's as [radiant-shifting.md](radiant-shifting.md)
section 5.2 froze them; a kind with a *present* flag for the reason (the
gear changer's page 2) uses the flag instead of `0xFF`.

**Mode**, a 4-bit field on every kind's page 1 (a 3-bit one on the tire's):
0 manual (the default: changes only on a command or at the component's own
controls), 1 automatic (the tire calls it *maintain*), 2 transport, 3
service, 4 degraded, 5 setup, 6 storage, 7-13 reserved, 14 manufacturer, 15
unknown (7 in a 3-bit field). A kind lists the modes it uses. Strength's
page 1 has no mode field: in v1 a strength device is always *manual* and
takes no `SET_MODE` ([radiant-strength.md](radiant-strength.md) section
4.2).
`SET_MODE` takes the same values.

### 12.8 Last procedure, page 33 and the completion basis

- **Last procedure**, one byte on a primary page: bits 0-3 the lifecycle
  state (15 = none since boot), bits 4-7 the controller slot (15 = none). A
  page with no byte to spare carries the state alone in 4 bits. Strength's
  page 1 has no room at all: its last procedure is on page 33 only
  ([radiant-strength.md](radiant-strength.md) section 4.2).
- **Page 33** carries the current SEQ, progress and time remaining
  (section 14.3).
- **Completion basis**, in the reason byte of *Completed*: 0 measured, 1
  estimated, 2 assumed (open loop: the declared motion time passed with no
  fault seen), 3 already there.
- **Too hot** is a common reason: *pending: too hot* before a change
  starts, *executing* with reason *too hot* during a pause. The pause counts
  towards an execution limit and towards the time remaining. Heat that stops
  the component doing its job is a fault, not a reason.

### 12.9 Activity state

Every component has an **activity state**: *stationary*, *active* or
*unknown*. Bicycle kinds call it the riding state; strength calls its
instance the load state. **Unknown counts as active** for every rule that
refuses something "while active" (including "while riding", section 8).

- The component declares its sources in common declaration 2.
- **Confirming *stationary* is not pairing.** A component with no source
  has a confirmation action at the component (a short local action) that
  holds *stationary* for common parameter 5 (60 s by default) or until a
  source says *active*. The action that opens a pairing window also
  confirms *stationary*.
- **A kind may have no activity gating** (the fan): its activity state is
  always *stationary*, and it declares no sources.
- The activity state is on page 52 and in Status.

### 12.10 Groups, coordinators and the primary

- **A group operation** has a group procedure in its coordinator and one
  procedure per member. While any member is non-terminal, the group shows
  the least advanced member state. When all are terminal it is *Completed*
  if all completed, *Partially completed* if at least one did, and
  otherwise the terminal state they share, or *Failed* if they differ.
- **The coordinator reports each member's outcome** (component, state,
  reason or basis).
- **The members are the configured ones**, not the ones heard: a silent
  configured member counts as *failed: member missing* for the group, which
  so never reads *Completed* over it; its own report should say *unknown*
  when its command was sent (future-components 2.11).
- **A coordinator may be hosted in a component** (a primary gear changer):
  it holds a *bike coordinator* slot on each other member, exactly as the
  dongle's coordinator does, and forwards with the command reason
  *forwarded rider input* (section 12.7).

### 12.11 A kind with no command behind its report

A kind may report without being commanded (the brake): **best effort**,
with a declared refresh interval and a change age on its primary page, and
no latency target. The declared interval is one the kind keeps on its
channel, whatever else its schedule holds (the brake: page 1 at least
every second message while applied, future-components 3.7). Such a kind
has **no Motion class**: its command set
holds Query, Configuration and Service only, and its latency class on page
49 is *no command class*.

### 12.12 The lock

The **lock is an inhibit independent of the mode**: a locked component
keeps its mode and resumes it when unlocked, and nothing moves it while
locked, except the one motion to its lock position and a fallback that
was already under way under a critical battery (section 9). `LOCK` is a Mode
command; `UNLOCK` is a Configuration command, refused unless the activity
state is *stationary*. **The lock persists across power loss** (NVM) and
**beats the commanded fallback**: a locked component holds through
communication loss, a lost input and low battery. A motion in flight when
the lock comes ends or finishes as the kind chooses (section 9, *motion in
flight when a gate closes*). A kind declares whether
it has a lock and what its states are. The lock is what the first draft
called *inhibit*; there is no inhibit mode.

### 12.13 Power loss, fallback and the battery

- **Mechanical power-loss behaviour is declared apart from the commanded
  fallback**: what the mechanism does unpowered (holds, returns home, goes
  to the far end, unknown) is a property of the hardware; where the
  component goes when commanded to fall back is a declaration with no
  default.
- **A consumable** other than the battery (a reservoir, a cartridge, pads)
  is reported by its kind, with the reason *reservoir empty* (or a fault
  record, part *consumable*).
- **The battery is conditional on a battery.** A mains-powered component of
  any kind sends neither page 82 nor the Battery Service, and declares its
  power source in common declaration 4, so a display shows no battery
  instead of an unknown one.
- **Low and critical** (owner rulings 43, 44 and 45, 2026-12-19): a low
  battery is a warning, and every motor kind takes the rider's commands; a
  critical one (likely to fail the action; `critical_battery`, the
  manufacturer's, half of low when unset) refuses ordinary moves but never
  a move to the safe state, keeps an element at its battery fallback and
  keeps *at fallback* through any command (section 9). The reasons are
  the existing ones (*blocked: battery*, *failed: battery*): no new wire
  value.
- **A battery whose reading is lost** (owner ruling 2026-12-19): the
  component keeps working, for as long as it runs, and refuses nothing for
  it. The low-battery rule of section 9 does not fire on a level nobody
  knows. It reports a **low** battery so a head unit prompts "check
  battery": page 82 with the level unknown (`0xFF`) and the battery status
  *low* (byte 7 bits 4-6 = 4), and a page 53 notice (severity 0 notice,
  part 1 battery or supply, failure 3 no signal) that says why. A notice
  sets no fault bit and degrades nothing. The next level read ends both
  (`radiant_act_battery_unavailable`, the model's `battery_unavailable`).

### 12.14 Targets: direction, limits, rounding and relative steps

- **Direction is a capability.** A component that moves only one way (a
  deflate-only vent, a passive post that only releases) refuses the other
  way with *rejected: direction not supported* (reason 12, refining `0x03`
  Invalid Parameter).
- **Limits are refused, never clamped**, for every absolute command. Where
  a kind has them, **limits are layered**: hardware (declared),
  installation and operating (parameters), and effective (their
  intersection, reported and enforced at the component).
- **Rounding up is the one exception** (owner ruling 2026-12-18). An
  absolute target on a kind whose range is continuous to the controller
  but stepped or floored at the component is **rounded up**, and the
  accepted value is reported: step = ceil(N x percent / 100) on a
  component with N steps, read back as floor(step x 100 / N) %, as Matter's
  Fan Control does; a target from 1 % to the lowest running value becomes
  that value. A nonzero request never turns a component off. The value
  accepted is the value reported, so a display never shows a value the
  component will not reach.
- **Relative commands first, where the controller cannot know the state**
  (a lever does not know the gear). A relative command is made safe by the
  procedure identity (section 6), and on BLE by its request sequence.
- **Relative steps may add to a target.** A kind may declare that a
  relative step is applied to its target instead of superseding the motion
  in progress, each step with its own result
  ([radiant-shifting.md](radiant-shifting.md) section 3.9). An absolute
  command still supersedes.

### 12.15 Validity and execution

A command's **maximum age** governs how long it may wait to start: a
pending command older than that is *expired*. A kind's **execution limit**
(a parameter) governs how long it may run once started. A wait on a
physical precondition (wheel speed, a group member, a condition of a
release) is *pending* with its reason, not *failed*.

### 12.16 Declarations, positions and caching

- **Declaration records** on page 57, one per page (section 21): ids 1-15
  common, 16-239 the kind's, `0xF0`-`0xFC` manufacturer. A list sends one
  record per entry, and page 70 can ask for one entry.
- **The position declaration** (common id 1) has a scheme: wheel or axle
  (the SIG TPMS position values), body, frame or station.
- **Measured quantities** are common declaration 3.
- **Caching.** A controller may keep a component's declarations, parameter
  descriptors and limits while the configuration revision (page 48,
  Feature) is unchanged. The component raises it whenever any of them
  changes, a calibration included.

### 12.17 Faults

Page 1 of every kind has a fault bit, and **page 53 says what is wrong**
(record type 0, section 20.2). It is mandatory for every component that
can set its fault bit, every kind included. Present faults only, the most
severe first; a *notice* does not set the fault bit; past faults are in the
event history. A fault event carries bytes 3-6 of the record.

### 12.18 BLE advertising and Data growth

A component advertising the service **must** send service data under the
service UUID: kind, flags (pairing window open, also has RadiANT) and
position (section 23.8). A BLE Data characteristic grows only at its end
(section 12.2).

### 12.19 Shared terms

The shared rules use domain-neutral terms: the **operator** is the person
using the equipment, and the **activity state** says whether it is in use.
The bicycle kinds keep saying *rider* and *riding state*.

### 12.20 Controllers: description, possession, room and teaching

- **A controller describes itself** when it takes its slot (*Describe
  Controller*, section 16.4): side, maker and model, a fixed identity, and
  its controls with their suggested functions. `Request Control` carries
  only the description's revision and the controller's battery. The
  component shows each controller in its table (page 52), battery
  included.
- **Possession is the authority**: a controller gets the role its window
  was opened for, and a configuration window always grants the
  configuration role (section 10.2).
- **Room is kept by role.** A component keeps room in its table for the
  controllers it cannot work without (two rider remotes and one
  configuration app on a gear changer) and refuses a lower role that would
  take the last of that room. The same check holds on *Set Controller
  Role* (`0x25`): a slot whose new role would leave less free than the
  other roles keep is refused, *rejected: controllers full* (reason 28),
  and keeps its role (2026-12-19).
- **Teach by buttons** is optional, with one grammar for every kind
  (section 16.6). The result is an ordinary input map entry.

### 12.21 Local control and refusals

A component may have a **local control** (a button or a mechanical release
at the component), declared by its kind. Three reasons join the common
table: *blocked: at limit*, *blocked: protection*, *blocked: position
unknown* (section 15.5).

## 13. RadiANT binding: channel, page map, rotation

### 13.1 Channel

A component is the channel master. It runs on the ANT+ network, RF channel
57 (2457 MHz), transmission type `0x05`, with its own device number (the
provisioning rule of [profile-registry.md](profile-registry.md)).

| Kind | Device type | Period, counts | Notes |
|---|---|---|---|
| 1 Dropper | `0x73` | 273 awake; every 30th slot (8190) in standby | The gear changer's grid ([radiant-shifting.md](radiant-shifting.md) section 5.1): awake for 5 minutes from power-on, and after an accepted input for the time in its declaration 17. Observers open at 8190 |
| 2 Suspension | `0x74` | 273 / 8190, as the dropper | |
| 3 Brake | `0x63` | 4096 (8 Hz) | An edge waits at most one period (125 ms) |
| 4 Aero element | `0x64` | 4096 (8 Hz) | Class C needs 8 Hz |
| 5 Tire actuator | `0x65` | 4096 (8 Hz) | |
| 6 Strength | `0x66` | 4096 (8 Hz) | [radiant-strength.md](radiant-strength.md) section 4.1 |
| 7 Gear changer | `0x67` | 273 / 8190 | [radiant-shifting.md](radiant-shifting.md) section 5.1 |
| 8 Fan | `0x62` | 8192 (4 Hz) | Class D; one period is 250 ms |

A component on the standby grid beacons at its fast rate only while it is
awake **and** something paired needs it (a RadiANT remote, or a member that
takes routed shifts over RadiANT). With only BLE controllers paired it stays
at the standby rate (guideline section 5.4). An open pairing window counts
as such a need (section 28.1.1).

**A component that needs its own radio for a search may go quiet:** it
beacons at the standby rate although it is awake. A gear changer does so
while it groups with another one (shifting section 3.6.1): its own slots at
120 Hz take the air its search channel listens on. It still gives the fast
rate to an open window of its own, to a root set, to a motion until it ends,
and for 2 s after each accepted command or input, so a held control and an
answer asked for again are served as before. The time awake runs on
meanwhile, and the normal rate is back at once when the search ends.

**A controller chooses its own period on the standby grid.** At 273 counts it
hears every slot and has a reply slot every 8.3 ms. At 8190 counts it hears
one slot in 30, always the same one. Both work (section 13.3). A remote
SHOULD listen at 273 counts for as long as its link is open (owner ruling 95,
2026-12-22), since it opens the link only for a press, a join or a pairing.
In simulation a press was answered after 34 ms on average at 273 counts and
592 ms at 8190. This has not been measured on the air yet.

#### 13.1.1 The timing offset of the awake grid

*(Owner ruling 2026-12-27: it stays on.
[The bench with real gear changers and a lever](evidence/bench/2026-12-26-timing-offset-runbook.md#9-the-counted-run-evening-of-2026-12-26)
lost 0 of 448 presses beside another gear changer, against 37 without the offset. It
**failed** its limit on the delay of the slowest 5 % of presses. The times of that
run cannot say how much later a shift begins, and no second run is planned.)*

Two awake components on one RF channel can start side by side and then collide
slot after slot. So a component on the standby grid may send each awake slot 0
to 1 ms late, by a pattern that differs from one component to the next.

**Level** (owner decision, 2026-12-27). Only on a channel of 273
counts. No page announces the offset, so a slave cannot know beforehand:

- a slave that listens at 273 counts for longer than its first reply MUST follow
  the pattern, and MUST also track a master that delays nothing;
- a master SHOULD delay its slots, and if it does it MUST use this pattern.

**The pattern.** It has 30 slots, numbered 0 to 29. The delay `d(k)` of slot `k`
is in whole microseconds, 0 to 1000. `d(0)` is 0. For `k` from 1 to 29:

```
x = device number + 65536 * (transmission type >> 4) + 16777216 * k
x = x XOR (x >> 16);  x = x * 0x85EBCA6B mod 2^32
x = x XOR (x >> 13);  x = x * 0xC2B2AE35 mod 2^32
x = x XOR (x >> 16)
d(k) = x mod 1001
```

The device number (16 bits) and the transmission type are those of the master's
channel ID. The type's low four bits and the device type are not used.

| Device number, transmission type | d(0) | d(1) | d(2) | d(3) | d(4) | d(5) | d(6) | d(7) | d(8) | d(9) |
|---|---|---|---|---|---|---|---|---|---|---|
| 30001, `0x05` | 0 | 872 | 190 | 557 | 267 | 596 | 219 | 501 | 344 | 982 |
| 30002, `0x05` | 0 | 122 | 105 | 290 | 475 | 491 | 408 | 166 | 647 | 92 |
| 65535, `0xF5` | 0 | 725 | 437 | 319 | 379 | 119 | 336 | 305 | 91 | 842 |

All 30 slots of these and more are in
[`fast_offset_vectors.h`](../radiant/tests/api/src/fast_offset_vectors.h).
[`tools/test_fast_offset_text.py`](../tools/test_fast_offset_text.py) is written
from this section alone and checks the table and that file.

**The master.**

- It keeps an exact grid of one slot every 273 counts. Slot `k` goes out `d(k)`
  after its place on the grid. The next place counts from the grid, never from
  the delayed frame, so delays do not add up.
- A frame should leave within 25 us of its time: the slave below allows 50 us for
  the two frames of a gap.
- The reference counts 273 counts as 8331 us, which is 36 ppm short. A slave that
  goes on without frames has to allow for that beside the clocks' own error.
- Everything that belongs to a frame moves with it: its reply slot, and the
  later packets of a burst.
- The first slot after the channel opens is slot 0. Each place on the grid
  counts one, also when nothing was sent there or a burst ran over it. After 29
  comes 0.
- **While it leaves slots out** (standby, or awake at the standby rate) it
  delays nothing. Each slot it keeps, every 30th, is slot 0. If it starts to
  keep another slot than before, that one is slot 0 from then on.
- **When it sends every slot again** it counts on from the last slot it kept:
  the next place on the grid is slot 1. One frame that was already prepared at
  either change may still go out with its old delay.

**The slave.** No frame carries the slot number. A lever that answers the first
beacon it hears does not need it: the reply is timed from the frame. A slave
that listens at 273 counts for longer finds the number from the gaps:

1. It computes `d` from the channel ID it *received*, not from a wildcard it
   searched with. Every `k` is possible at first.
2. Until it knows its place, it expects each frame a whole number of periods
   after the last one it heard, and listens 1 ms longer on both sides.
3. When it hears a frame `n` places after the last one (`n` under 30), it takes
   the gap less `n` periods. It keeps each `k` for which this is
   `d(k) - d(k - n)`, with `k - n` counted modulo 30 and within what clocks and
   timestamps can be wrong by (reference: 50 us and 2 us for each place). For
   30001, slot 2 comes 682 us early after slot 1. At each further place on the
   grid the possible `k` move on by one. If none is left, or `n` is 30 or more,
   it starts again from this frame.
4. **Proof.** It has its place when one `k` is left **and** at least one of the
   gaps used was not a whole number of periods, within the same tolerance. The
   second condition is needed because some delays are nearly alike: a master
   that delays nothing can also leave one `k`.
5. From then on the grid is the frame's time less `d(k)`. It expects each frame
   at the grid plus its `d`, in its normal window.
6. **It can be wrong later**, because a master that was in standby for a moment
   began again at slot 0. A frame further from its expected time than drift
   explains (reference: 100 us, and 25 us for each place without a frame since
   the last one)
   means that the place is wrong: it starts again from that frame. To hear such
   a frame at all, the reference listens 1 ms longer on both sides once, after
   two misses in a row. A slave that lost its master and searches again knows
   nothing.

**A master that delays nothing** gives no proof, as long as its timing keeps
within the tolerance of step 3. The slave then stays at
step 2: it hears the master, and pays with the longer window.

**A receiver without the pattern**, such as a stock ANT receiver:

- at 8190 counts it hears the same slot each time, so the period is exact. On a
  slot that standby keeps, that also holds through standby and back;
- at 273 counts each frame comes up to 1 ms earlier or later than one period
  after the last. It loses the frames that fall outside its window.

### 13.2 Page map

The same for every kind. A kind fills pages 1-15 and declares its own ids
on page 57.

| Page | Name | Direction | Level | Section |
|---|---|---|---|---|
| 0 | Reserved | | | |
| 1 | Primary state (the kind's) | component | M | the kind |
| 2-15 | Extended state (the kind's) | component | per kind | the kind |
| 16-31 | Reserved | | | |
| 32 | Command (3-packet burst) | controller | M | 14.1 |
| 33 | Procedure status (broadcast, or tagged 2-packet burst) | component | M | 14.3 |
| 34 | Event | component | M | 17 |
| 35 | *Input*, one-frame form | controller | M (a kind that accepts *Input*) | 14.4 |
| 36-47 | Reserved for the security envelope ([radiant-security.md](radiant-security.md) section 3.8; decision 43) | | | |
| 48 | Discovery: kind, session id, revisions | component | M | 18.1 |
| 49 | Discovery: feature bits, policy, latency, communication loss, command set (subpages 0-2) | component | M | 18.2 |
| 50 | Parameter descriptor | component | C (bit 2) | 19.1 |
| 51 | Parameter value | component | C (bit 2) | 19.2 |
| 52 | Sessions: summary, controller rows | component | M | 20.1 |
| 53 | Faults and failed-tag counts | component | M (C for faults: a component that can set its fault bit) | 20.2 |
| 54 | Usage, service, calibration | component | O | 20.3 |
| 55 | Coordination and presets | component | C (bit 4 or 5) | 20.4 |
| 56 | Statistics (layout only) | component | O (bit 7) | 20.5 |
| 57 | Declaration record | component | M | 21 |
| 58-59 | Kind declarations, reserved | | | |
| 60 | Pairing: window, key set, result, wrapped root | component | M (speaks RadiANT) | 28.1 |
| 61 | Pairing answer: the controller's key set | controller | M (speaks RadiANT) | 28.1 |
| 62 | Adopted 2026-12-23 (owner ruling 110, bench passed): a part of a forwarded command, [shifting document](radiant-shifting.md) section 3.6.2 | component | | |
| 63-69 | Reserved | | | |
| 70 | Request | controller | M | 22 |
| 71-79 | Reserved | | | |
| 80 | Manufacturer's information (ANT+ common page) | component | M | ANT+ |
| 81 | Product information (ANT+ common page) | component | M | ANT+ |
| 82 | Battery status (ANT+ common page) | component | C (a battery) | ANT+ |
| 83-239 | Reserved | | | |
| 240-255 | Manufacturer | either | X | |

A receiver ignores a page it does not know.

### 13.3 Rotation and repetition

- **Page 1 most messages.** Each kind says how its extended pages share
  the rest. A kind that holds page 1 in a message to keep its refresh
  interval (the brake while applied) delays the discovery and cadence
  pages that message makes due. It does not drop them.
- **Discovery takes one message in 64.** Every second discovery message is
  page 48. The others go round page 49 subpages 0, 1 and 2, then the
  page 57 records, then start again. So page 48 goes at least every 128
  messages. When page 1 carries `X_AUTH`, every fourth discovery message
  is page 49 subpage 3 (one message in 256, section 28.2.3). A discovery or
  common page whose message is taken by a page 33, 34, a requested page or a
  tagged answer goes in the first free message after it, with at most two of
  each common page waiting. (Until 2026-12-22 the reference dropped it.)
- **Page 48 goes in the first message after waking**, after a new session
  id, and with every *rejected: stale session*, in the same clear window
  (section 14.1).
- **Page 33.** After a change of a procedure's state, the component sends
  the tagged form (section 14.3) to that procedure's controller in its next
  message, and the broadcast form in at least two of the four messages
  after it. A RadiANT controller's procedure gets both; a BLE controller's
  gets the broadcast form only. A terminal tagged answer whose burst failed
  goes once more, and a controller that missed one asks again (section
  14.3, *A lost terminal answer*). A group member that follows its primary's
  channel sends the tagged answers for the primary's slot there, in its reply
  slots, and not on its own channel (shifting section 3.6).
- **Page 34.** A new event goes out twice within the 8 messages after it
  is logged.
- **Page 53** goes in the slow rotation while the fault list is not empty,
  and when it changes.
- **Common pages 80, 81, 82** follow the ANT+ cadence: two of each in a
  121-message cycle.
- **On a request** (page 70, or the Query command), the answered pages take
  the next messages, as many times as asked.
- On a component that repeats each page over several slots (the standby
  grid), a *message* here is one step of the rotation.

**The steps of the standby grid.** A step is 30 slots, and a listener at 8190
counts hears only one of them. So:

- **Every one-frame page goes out in all 30 slots of its step**: page 1 and
  the kind's pages, and also pages 33, 34, 48, 49, 60 and the other pages from
  32 up. Until 2026-12-22 the pages from 32 up, except page 60's window
  frames, went in one slot, and a listener at 8190 counts missed most of them.
- **A page from 32 up repeats the same frame.** A page below 32 shows the
  state of each slot.
- **New state cuts a step short.** When page 1 changes while a page from 32 up
  is being repeated, page 1 goes in the next slot and starts a step of its
  own. There are three exceptions: page 60, because a key set needs each of
  its frames; the clear window of a *stale session* answer; and, with
  `X_AUTH`, a period that already sent its page 1 (section 28.2.2).
- **A page below 32 gives way** to a page 33, 34 or requested page that is
  waiting. The page 48 of a wake or a new session ends any step.
- **A tagged answer takes one slot** out of the step, and the page goes on
  after it. A listener at 8190 counts can miss it (section 14.3).

## 14. Commands on RadiANT

### 14.1 Page 32: the command burst

A command is **one ANT burst of 3 packets, 24 bytes**, sent by the
controller in the reply slot of one of the component's beacons. Bytes 0-7
are packet 0, 8-15 packet 1, 16-23 packet 2.

| Byte | Field |
|---|---|
| 0 | 32 |
| 1 | Bits 0-3 controller slot, 0-14 (15 reserved). Bits 4-7 maximum age code: 0 the component's default (common parameter 6); 1-15 mean 10 ms x 2^(code-1), so 1 = 10 ms, 7 = 640 ms, 10 = 5.12 s, 15 = 163.84 s |
| 2 | Session check: bits 0-7 of the session id the command was made for |
| 3-6 | Procedure counter, uint32 (section 6) |
| 7 | Age so far, uint8, 10 ms, rounded up, saturating at `0xFC`. 0 on the first transmission |
| 8 | Opcode (section 15.1) |
| 9-15 | Parameters, as the Control Point carries them; unused bytes `0xFF` |
| 16-23 | Tag: bytes 0-7 of `CMAC(K_sess, B0 || bytes 0-15)` (section 14.2) |

- **A retransmission** keeps the counter, raises the age so far and
  recomputes the tag. A controller does not retransmit a command whose age
  would pass `0xFC` (2.52 s).
- **The order of checks** at the component, each failing check ending the
  frame's handling:
  1. All three packets arrived and byte 0 is 32.
  2. The slot is a RadiANT slot of the table. Otherwise the frame is
     dropped and counted in the total of section 20.2.
  3. The session check byte equals the current session id's low byte.
     Otherwise the component answers *rejected: stale session* with the
     broadcast form of page 33 (the slot and the counter's low 16 bits),
     and sends it with page 48 in **one whole clear window**: W messages
     at a window boundary when page 1 carries `X_AUTH` (section 28.2.6),
     any 4 consecutive messages without it, holding only those two pages.
     Every component sends at most one such window in any 4W messages
     (W = 4 without `X_AUTH`), so keyless frames with a wrong session byte
     cannot crowd page 1 out, and a press made under a stale id is
     answered within 4W messages (4 s at 4 Hz with W = 4). It does not
     check the tag, and it
     does not count the frame as a bad tag. A controller acts on an
     untagged stale-session answer only by reading page 48 and resending
     under the id it shows, after a tagged answer under that id has
     confirmed it (section 6: the new id is a candidate until then).
  4. The verification rate cap: at most 200 frames per second per
     component are verified. A frame over the cap is dropped and counted.
  5. The tag. A bad tag is dropped and counted, per slot and in total
     (section 10.1).
  6. The counter. A counter among the last 4 accepted from the slot is a
     **repeat**: the component answers with that procedure's current
     result, tagged, and runs nothing. A counter at or below the last
     accepted, and not among those 4, is dropped silently as a replay. A
     higher one starts a new procedure.
  7. The age. A command's age is its age so far at arrival plus the time
     it has since waited at the component. A command whose age exceeds its
     maximum age at arrival, or at any moment before it starts (a
     *pending* wait included, section 12.15), ends *expired*. An age so far
     of `0xFC` counts as 2.52 s: a controller never retransmits past it,
     so a maximum age above 2.52 s (codes 9-15) is spent only by that
     wait.
- Then the lifecycle of section 7 applies, and the opcode's own checks.

### 14.2 The tag

Section 10.1 is normative for the keys and `B0`. The construction, with the
existing primitives of `radiant_sec` (AES-128 CMAC, and the SP 800-108
counter-mode KDF `radiant_sec_kdf()`):

| Item | Value |
|---|---|
| `K_slot` | 16 bytes per slot, in NVM on both sides. From the pairing exchange: `CMAC_PRK("RADIANT-act-slot\0" \|\| PK_lo \|\| PK_hi)`, PRK = `CMAC(0^128, DH)` as `radiant_sec_pair` already does, the public keys ordered as section 10.1 says; or from the app route (section 15.1, *Add Controller*) |
| `K_open` | `CMAC(0^128, "RADIANT-act-open")`, the 16 ASCII bytes, no terminator: `f1b78d9eb0ab46c26cfb62cf767c501f` (vector *K_open, the open-pairing slot key* in `common.json`) |
| Key id | Bytes 0-3 of `CMAC(K_slot, "id")`, the 2 ASCII bytes, as a uint32 LE (page 52) |
| `K_sess` | `radiant_sec_kdf(K_slot, "act", session_id, base_devnum)`: the KDF block `0x01 \|\| "act" \|\| 0x00 \|\| session_id[4 LE] \|\| base_devnum[2 LE] \|\| 0x00 0x80`. A component's base device number is its device number (section 10.1) |
| `B0` | 16 bytes, section 10.1. Byte 0 `0x08`, byte 1 the direction, byte 2 the device type, bytes 3-4 the device number, 5-8 the session id, 9 the slot, 10-13 the full counter, 14-15 the age field as sent |
| Command tag (page 32) | Bytes 0-7 of `CMAC(K_sess, B0 \|\| burst bytes 0-15)`, direction 0 |
| Response tag (section 14.3) | Bytes 0-7 of `CMAC(K_sess, B0 \|\| the 8 page bytes)`, direction 1, the procedure's full counter, age 0 |
| `ri` tag (page 35) | Bytes 0-3 of `CMAC(K_sess, B0 \|\| page bytes 0-3)`, direction 0, the full counter recovered from its 12 bits, age = the 4-bit code |

The `K_open` value above is filled in by the reference vector; the vector
is the authority if the two ever disagree.

### 14.3 Page 33: procedure status

**Broadcast form** (8 bytes, untagged; in the rotation and for observers):

| Byte | Field |
|---|---|
| 0 | 33 |
| 1 | Bits 0-3 lifecycle state (section 7; 15 none). Bits 4-7 controller slot (15 none) |
| 2-3 | Procedure number, uint16: the low 16 bits of the RadiANT counter, or the BLE procedure id |
| 4 | For *Completed*, the completion basis (section 12.8). For every other state, the reason (section 15.5; 0 none) |
| 5 | Progress, %, 0-100 (`0xFF` unknown, `0xFD` not supported) |
| 6 | Estimated time remaining, uint8, 1 s, saturating at `0xFC` (`0xFF` unknown, `0xFD` not supported) |
| 7 | Bits 0-3 SEQ current when sent (section 12.5). Bits 4-7 the class of the procedure's command reason (section 12.7; 15 none) |

**Tagged form** (towards one RadiANT controller): a **2-packet burst**,
packet 0 the 8 bytes above, packet 1 the 64-bit tag of section 14.2. An
observer decodes packet 0 as an ordinary page 33. A controller believes
only a tagged answer to its own procedure, and ignores a non-terminal state
that arrives after a terminal one for the same procedure.

**The tag is never repeated as a broadcast** (owner ruling 75,
2026-12-21). After a transfer an ANT master repeats the last packet it
sent until its host writes a new broadcast (ANT Message Protocol Rev 5.1
p.109). An Equipment Component does not: the slot after a tagged answer
carries the page its host writes, or, if the host has not written yet, the
last page it wrote before the burst. A listener SHOULD still ignore a
broadcast that equals the last packet of a burst it just heard from the
same component, past the burst's first packet, since a stock ANT
component sends that repeat (the dongle drops it).

**A controller takes pages from broadcasts only** (2026-12-26). On its own
channel a component sends its pages as broadcasts and its tagged answers as
bursts. *Acknowledged data* there comes from somebody else: another
controller, or a group member that answers its primary, with its own page 48
among others (shifting section 3.6). A radio may also report a tag packet that way,
when it missed the burst's first packet. One tag in 256 begins with `0x30` and would read as page 48
with a wrong session.

**A lost terminal answer** (owner rulings 65 and 66, 2026-12-21). The
component sends the tagged form once per change (section 13.3), so a
*completed* lost on the air would leave its command at *executing*. Two
rules recover it:

- **The component SHOULD send a terminal answer again, once, when its
  burst failed** (the radio reported the transfer failed, with no
  transfer-complete event). It sends the procedure's kept result under the
  same counter in a later message, as it answers a repeat (section 14.1,
  check 6). At most once per result, so a resend that fails is not sent
  again. A non-terminal state is not resent (the terminal one follows), nor
  an answer superseded since: the slot gone, a higher counter accepted from
  it, the result no longer among the 4 kept, or an answer to that slot
  already waiting. The resend takes a message like any tagged answer.
  **On the standby grid** the resend waits for the slot the controller
  listens to. A failed burst there usually means a controller at 8190 counts,
  which hears one slot in 30: the ones a whole number of steps after the
  beacon it answered. The component sends the answer in the next such slot,
  within 1 s, also when another answer to that slot is waiting. When the
  controller repeats a command whose answer had to be sent again, that answer
  goes in such a slot too. In standby every slot sent is one of them.
  **A burst that never went on the air has not failed in this sense**
  (2026-12-27): the radio can be refused the slot, beside Bluetooth or a second
  channel of the component's own. Nobody missed anything, so the component sends
  the message in a later slot, soon, any tagged page and any state, unless it was
  superseded. That does not count as the one resend. Two limits. On the standby grid,
  an answer that was already on its one resend waits for the next slot the controller
  listens to, for up to 1 s, and is then dropped. And when the component's queue of
  answers is full, the refused one is dropped.
- **The controller SHOULD ask again.** When a broadcast page 33 names the
  controller's slot and an outstanding command's procedure number in a
  terminal state, and no terminal tagged answer to that command has
  arrived, the controller SHOULD send the command again under the same
  counter, at most 3 times per command, at least 1 s apart, and only in the
  session it was sent under. The component answers it from its stored
  result (section 14.1, check 6) and runs nothing. An ask carries the true
  age so far, saturating at `0xFC`, so unlike a retransmission it may go
  past 2.52 s. The broadcast form is untagged: it only says when to ask and
  is never a result, and a forged one costs at most those 3 asks.
- **A step of a join is repeated** (2026-12-24). A controller that joins
  waits for each answer before it goes on. When the radio delivered its command
  and no answer came in time, it SHOULD send the same command again: the same
  counter and the same bytes, with the true age so far and the tag over it. The
  component answers from its stored result (section 14.1, check 6) and runs
  nothing, and the controller learns nothing that the first answer did not
  say. The reference lever waits 400 ms from the delivery, or two
  message periods and 100 ms where that is longer. On the standby grid the answer's second time is
  250 ms after the first, so a repeat sent sooner would move it away. After 2.52 s
  the step is a new command, under a new counter. A step answered *expired* did
  not run, and is made again too. In simulation an answer lost
  both times costs a lever 0.65 s instead of 2.6 s.

**A device acknowledges only what is for it** (2026-12-23). Every two-way
slave on the component's channel acknowledges a burst, and two
acknowledgements at the same instant collide: the component hears neither and
gives the answer up. So a device that follows a component's channel for another
reason than its own commands SHOULD leave the tagged answers of others
unacknowledged. The first packet of page 33 names the slot (byte 1, bits 4-7),
and that of a command does (page 32, byte 1, bits 0-3). The other tagged pages
do not name it. A front gear changer that follows its rear does this
([shifting document](radiant-shifting.md) section 3.6). A stock ANT chip
cannot choose: there, a device that only listens opens a receive-only channel.

**Any page may be tagged the same way.** The answer to a Query, Get
Parameter or Get Parameter Descriptor command is the answered page
(50, 51, 52, 53, ...) followed by its tag packet, under the counter of the
command that asked for it. **It is not sent again when its burst failed**
(owner ruling 96, 2026-12-22): the resend above is for terminal page 33
answers only. A controller that missed such an answer asks again. One at 8190
counts on the standby grid can miss it often; at 273 counts it hears every
slot.

### 14.4 Page 35: *Input*, one frame

The one-frame form of an *Input* command (section 16), for a remote that
answers one beacon (`ri`) and for any controller that prefers it. Any
RadiANT controller whose role may send *Input* may send it. On the air it
is one 8-byte frame in a beacon's reply slot.

| Byte | Field |
|---|---|
| 0 | 35 |
| 1 | Bits 0-3 control id (0-15). Bits 4-5 action: 0 released, 1 pressed, 2 held, 3 reserved (a frame with 3 is answered *rejected: invalid parameter*, as `INPUT` is). Bits 6-7 bits 0-1 of the press id |
| 2-3 | uint16. Bits 0-11: bits 0-11 of the procedure counter. Bits 12-15: age code, 100 ms steps rounded up, 15 = 1.5 s or more. For *pressed* and *held*, the age of this message; for *released*, the age of its press |
| 4-7 | Tag: bytes 0-3 of `CMAC(K_sess, B0 \|\| bytes 0-3)` |

- **The slot is found by its key.** The component tries the session key of
  each paired RadiANT slot whose role may send *Input* (at most 8). The
  rate cap counts frames, not keys tried.
- **The full counter** is the smallest value above the last one accepted
  from that slot whose low 12 bits match: it lies 1 to 4096 above. A remote
  that has sent 4096 inputs unheard starts again with `Request Control` on
  page 32.
- **The press id** is extended to 8 bits against P, the newest press id
  accepted for that slot and control (section 16.2): *pressed* takes the
  first id 1-4 ahead of P with those 2 bits. *Held* and *released* take the
  press open on that control when its 2 bits match; otherwise **P itself**
  when P's 2 bits match, and otherwise (a *released* whose press was lost)
  the id 1-3 ahead of P. With no P (a new session) the id is the 2 bits
  themselves. A remote using this form keeps at most 3 presses of one
  control unanswered; one that has more uses page 32. (`apps/remote` does not
  count them. It shows a press it can no longer be sure of, section 14.4.1.)
- **Why P itself** (correction, 2026-12-26, following owner
  ruling 23: a lost tap over a double shift). A gesture can end before its
  *released* comes: its keep-alives stopped for 3 intervals, or it was the
  second press of a double. Until this correction that *released* was read
  as 4 ahead of P, so as a press never seen, and one press shifted twice.
  Read as P it is a used id: answered, counted, moves nothing, unless P
  ended without having acted (next point). The price: a
  tap whose *pressed* was lost is lost too when exactly 3 presses (or 7, 11,
  ...) of that control before it were not accepted either: nothing of them
  was heard, or only messages past their maximum age. The lever is answered
  *already there*: section 14.4.1 says when that confirms nothing. That count
  holds while the lever counts on. A lever that restarts within the same
  session (a battery change) starts its ids anew, and they no longer line up
  with P: the first tap of a control after that, if its *pressed* was lost, is lost in one of
  the four alignments of its 2 bits with P's. In a simulation of 59,879 presses at 0-20 % loss
  the old reading ran 758 of them twice, this one none, and 9 *released*
  frames met the price. *Held* moves nothing in either reading, since
  it only renews an open press; it takes P so that its procedure names the
  press it belongs to.
- **A press heard is not yet a press run** (correction,
  2026-12-26). A control with a long press or double press entry waits
  before it acts (shifting section 3.5). If its keep-alives are lost for 3
  intervals meanwhile, its gesture ends and nothing has run. The component
  remembers that of P (section 16.2), and P's *released* then makes the one
  short press, or none when it is too late to tell it from a long one. The
  age code is rounded up, so with a long press time of 500 ms that is from
  just over 400 ms.
- **The age code stands for two burst fields.** On *pressed* and *held*
  it is the message's age, the burst's age so far (byte 7 of page 32), and
  the press age of `INPUT` parameter 5 is then 0, as on page 32. On
  *released* it is the press age, and the message's own age counts as 0.
- **The function** is the one the remote's control description gave for
  that control (section 16.4).
- **The maximum age** is the component's own for an input: the larger of
  1 s and four standby beacon intervals (the kind's declaration 17).
- **No session byte.** A frame made for an old session fails its tag and is
  dropped and counted like a forged one. A remote with no answer reads
  page 48 before it tries again. Page 48 is rare in the routine schedule
  and a remote's link is short, so the remote **asks** for it (2026-12-23):
  an input its radio delivered, with no verified answer within 400 ms (two
  messages and 100 ms where the messages are further apart), makes it send
  page 70 for page 48 and keep its link open for the answer. At most 3 such
  asks, 1 s apart, then the next input starts again. An answered input costs
  nothing. The unanswered input is not sent again (section 6, ruling 23).
  On the bench a lever without this stayed dead after a battery change:
  more than 10 presses acknowledged by the radio, none run.
- **The answer** is the tagged page 33 in the component's next message.

#### 14.4.1 What a lever does until a press has ended

*(Owner ruling 2026-12-27; `apps/remote` does this. Every figure here is simulated.
[The bench with two real levers](evidence/bench/2026-12-26-two-levers.md) broke no
limit and every lost press was shown, but it did not show that fewer are lost.)*

Two levers of one gear changer may answer the same beacon. Then it hears
neither, or only the stronger one, and its acknowledgement does not say whose
frame it was: both levers take it for theirs. So a lever needs a rule for when
to send again, and another for when a press has arrived.

**When a frame goes again.** For every page 35 frame of a paired lever, *held*
and *released* too:

1. The lever sends its frames in the order they were made, one at a time. **The
   first try never waits**: it goes in the reply slot of the next beacon. (One
   exception: rule 5.)
2. A frame that the radio reports **acknowledged is never sent again**,
   whatever is answered or not (owner decision 2026-12-25, after ruling 23).
3. After try `n` was not acknowledged, the lever lets `W` beacons pass and
   tries on the one after them. A beacon here is a one-frame message that the
   lever *heard*. A tagged answer is not one: it has no reply slot. A try is
   the same frame under the same counter, with its age so far in the age code
   and the tag made again.
   **A frame that never went is not a try.** The radio sends one only behind a
   beacon. So when it gives a frame back and the lever has heard no beacon since
   it handed the frame over, nothing was sent: the lever hands it over again at
   once, for the same beacon. In standby that is the normal case. The radio
   gives up a component it has not heard for 8 slots (70 ms), returns what it
   holds, and takes it again while it searches.
4. `W` is the lever's controller slot number. **While beacons are slow**, after
   the first three tries, it comes from this table instead (slots 8-14 use the
   row of the slot less 8):

   | Slot | W after try 1 | W after try 2 | W after try 3 |
   |---|---|---|---|
   | 0 | 0 | 0 | 0 |
   | 1 | 1 | 1 | 1 |
   | 2 | 2 | 2 | 2 |
   | 3 | 1 | 0 | 3 |
   | 4 | 0 | 1 | 3 |
   | 5 | 0 | 2 | 3 |
   | 6 | 0 | 0 | 1 |
   | 7 | 3 | 3 | 3 |

   Beacons are slow when the last two messages the lever heard, of any kind,
   were 60 ms or more apart. The pause before the first beacon of a newly
   opened channel counts, so that beacon is a slow one also when the gear
   changer is awake. The lever looks `W` up when the try fails, and again at
   each beacon it lets pass, with that beacon's gap: it goes on the next beacon
   as soon as `W` is 0 when the try fails, or no more than the beacons passed.
5. When a *pressed* got through while beacons were slow, on the standby grid,
   and not at its first try, the input already queued behind it, whatever it is
   (usually its *released*), lets one beacon pass before its first try. The
   other lever's press is due there.
6. **The maximum age** ends it: a frame is not handed to the radio 1 s or more
   after it was made. Where four standby beacons take longer than 1 s (standby
   slower than 4 Hz, declaration 17), that time is the limit in its place, as it
   is at the component. **`apps/remote` always uses 1 s**, which is right for a
   component at 4 Hz or faster only. At a slower one its *released* of a press
   given up would still be young enough to run as the tap, so a lever for such a
   component has to read the interval. A try is handed over when the beacon before its own is heard,
   and again each time it comes back unsent (rule 3), always inside the maximum age. A
   *released* counts from its own making here. Its age code
   still gives the age of its press.

**`Request Control`** of a paired lever, and every other page 32 command and
page 70 question (page 48) it sends, waits by rules 1 and 3 too, with `W` always the slot
number. After a restart of the gear changer all its levers ask at the same
beacon. Each try of a command is a retransmission (section 14.1) and ends after
2.52 s. A command is a burst, which the radio also sends into slots without a
beacon, so each of its failures is a try, and none reaches a gear changer in
standby: after a restart it gets through once a press has woken that one. An
input does not wait behind such a frame once that came back: the lever drops that
one and makes it again after the input. The frames of a first pairing and its
join, and of leaving, do not wait.

**Vectors.** The input is made 1 ms before beacon 1 and never acknowledged. The
numbers are the beacons it is tried on, at most the first five. The first
column has the beacons of standby at 4 Hz, the last a lever that opens its
channel at an awake gear changer.

| Slot | 250 ms apart | 60 ms apart | 8 ms apart | 8 ms apart, 250 ms before beacon 1 |
|---|---|---|---|---|
| 0 | 1 2 3 4 5 | 1 2 3 4 5 | 1 2 3 4 5 | 1 2 3 4 5 |
| 1 | 1 3 5 | 1 3 5 7 9 | 1 3 5 7 9 | 1 3 5 7 9 |
| 2 | 1 4 | 1 4 7 10 13 | 1 4 7 10 13 | 1 4 7 10 13 |
| 3 | 1 3 4 | 1 3 4 8 12 | 1 5 9 13 17 | 1 5 9 13 17 |
| 4 | 1 2 4 | 1 2 4 8 13 | 1 6 11 16 21 | 1 2 7 12 17 |
| 5 | 1 2 5 | 1 2 5 9 15 | 1 7 13 19 25 | 1 2 8 14 20 |
| 6 | 1 2 3 5 | 1 2 3 5 12 | 1 8 15 22 29 | 1 2 9 16 23 |
| 7 | 1 5 | 1 5 9 13 | 1 9 17 25 33 | 1 9 17 25 33 |
| 9 | 1 3 5 | 1 3 5 7 17 | 1 11 21 31 41 | 1 11 21 31 41 |

At 4 Hz, of every two of the slots 0-7 one has beacon 2, 3 or 4 to itself, and
the other still has a try after that. Beacon 5 is not certain: when the press was
made more than 180 ms before beacon 1, that try comes back unsent after its
second, and the press is given up and shown (slots 1 and 3, no other loss: 4 of
800 presses). This counts the levers alone. The front gear changer sends to the
same beacons: its answer to the first lever's press can meet every try of the
second lever. In simulation with all three equally strong the lever in slot 1 lost
139 of 400 presses, all shown; in the 36 of these that were traced it met the front's
frame at every try but one.

**The price for a lever that presses alone.** It cannot know that it is alone. In
slot 0 it tries at every beacon, as without this rule. In any other slot a frame
lost on the air costs it the beacons it lets pass, and in standby fewer tries fit
into the second. With 10 % of all frames lost, 0 of 400 presses out of standby
were lost in slot 0, 5 in slot 1 and 9 in slot 2, all of them shown. In a second
simulation, with the whole radio code, slot 1 lost 7 of 800, and a lever that
tries at every beacon none; the slowest 5 % took 0.71 s and more, against 0.51 s.
With no frame lost there is no difference.
[`tools/test_lever_retry_text.py`](../tools/test_lever_retry_text.py) works the
vectors out from this section alone, and `apps/remote/tests/link` checks them
against the code.

**How a lever knows its own answer.** Only by the tag: a tagged page 33 that
verifies under the lever's session key and the counter of a frame it sent
(section 14.2) answers that frame. Not the acknowledgement, and not an answer
to another counter.

**How a press ends.** In exactly one of four ways, and **the last three are
shown to the rider**, who looks at the gear and presses again if it did not
change. The first end stands, but for one case: a press that was taken and
then waited for a long press can still end with nothing run, and its *released*
is answered *expired* (section 16.2). Else a button still held 400 ms after an unanswered
*pressed* has ended unconfirmed, whatever its *released* is answered later. A
lever that has no room for one more open press ends the oldest as unconfirmed.

| End | When |
|---|---|
| Confirmed | Its *pressed* or its *released* was answered, and the answer is none of the cases below. *Blocked: at limit* is one of these: nothing is wrong. A later cancel does not change it |
| Refused | One of the two was answered *rejected*, *failed*, *cancelled* or *blocked* for another reason than *at limit*, or the *pressed* was answered *expired*, or the *released* of a confirmed press was |
| Unconfirmed | A frame of it was acknowledged, and no answer that counts came within 400 ms (or two messages and 100 ms, where that is longer) of the last acknowledged one of the two, with no *released* of it still waiting to go. Also when the session changes first. It may have run |
| Given up | Its *pressed* was not acknowledged within the maximum age, or could not be sent at all: no session, no room in the queue. Also when it was tried, not acknowledged, and the session changed |

- **An answer to a *released* counts** only if its age code was at most the
  maximum age, because only then has the gear changer taken it for the tap when
  the press was lost. *Expired* never confirms a press. For a dropper seatpost no
  answer to a *released* counts (section 16.1).
- **Answered *already there*.** With 2 bits of the press id, a *released* can
  be taken for another press's (P itself, above). *Completed: already there* to
  a *released* counts only if its press is at most 3 ahead, modulo 256, of the
  newest press of that control known to be accepted. If it is not, or none is
  known, the press ends unconfirmed. Any other answer counts as it stands. A
  press is known to be accepted when it ends confirmed by an answer. After the
  lever itself has started, none is known. When it hears a new session, the
  first press it makes or makes again under that session counts as known, since
  the gear changer has no P then. A session is new only when its id differs from
  the one the lever last had with this component, kept through a restart of the
  lever. A lever that did not keep it cannot tell, and counts none as known. A lever forgets a known press before its own
  ids are 128 ahead.
  - *Example.* Press 7 was confirmed; 8, 9 and 10 were lost. Press 11 has the
    bits of 7. Its *pressed* is lost and its *released* is answered *already
    there*: 11 - 7 is 4, so it is shown. After only 8 and 9 it would be press
    10, 3 ahead, and the same answer confirms it.
  - In a simulation of 59,879 presses at 0-20 % loss, 7 were lost with no sign
    without this rule and none with it. Its price: 63 more presses that ran
    were shown as unconfirmed (11,015 in place of 10,952).
- **A refused press can pass for a confirmed one.** When the refusal was lost,
  its *released* is answered *already there*, as after a press that ran.
- **The *released* of a press that was given up never runs as the tap** (with the
  maximum age of rule 6). If the
  *pressed* was never handed to the radio, nothing of the press is sent. If it
  was, the gear changer may hold it: the *released* goes, but with an age code
  past the maximum age, which only ends the gesture (section 16.2). When the
  session changed after the *pressed* went, no *released* goes.

**A lever acknowledges the tagged answers to other controllers too** (owner
decision, 2026-12-27). Section 14.3 lets a front gear changer that only follows
leave them unacknowledged; that does not extend to levers.

## 15. Opcodes, results and reasons

### 15.1 Opcodes

The body of every command is the opcode and at most 7 parameter bytes, on
both radios. On RadiANT it is bytes 8-15 of page 32, on BLE the Control
Point write. Optional trailing parameters are absent on BLE and `0xFF` on
RadiANT. *[reason]* is the optional command reason of section 12.7.
Parameters are numbered from 0, the byte after the opcode.

**Common opcodes:**

| Opcode | Command | Class | Parameters |
|---|---|---|---|
| `0x00` | Request Control | Session (any slot) | 0 control description revision, uint8. 1 battery level, % (`0xFF` unknown, `0xFD` no battery). 2 battery status: 0 ok, 1 low, 2 critical, `0xFF` unknown |
| `0x01` | Release Control | Session (any slot) | none. Ends the slot's control session |
| `0x02` | Describe Controller | Session (any slot) | One record of the control description (section 16.4), 7 bytes |
| `0x03` | Query | Query | Bytes 1-7 of a page 70 (section 22). Answered by the requested pages, tagged |
| `0x04` | Keep Alive | Motion | 0-1 the procedure number (uint16) of the momentary procedure it keeps alive |
| `0x05` | Stop | Motion | 0 [reason]. Ends motion at once; always obeyed after authentication and role |
| `0x06` | Cancel | Motion | 0 [reason]. Ends the current procedure; the kind says what state remains |
| `0x07` | Set Mode | Mode | 0 mode (section 12.7; the kind lists the values it takes). 1 [reason] |
| `0x08` | Input | Input | 0 request sequence, uint8. 1 control id, 0-15. 2 function id (section 16.1). 3 action: 0 released, 1 pressed, 2 held (3-255 *Invalid Parameter*). 4 press id, uint8, wrapping. 5 press age, uint8, 10 ms, saturating at `0xFC`: the time since the press began on *released*, 0 on *pressed* and *held* |
| `0x09` | Apply Preset | Mode | 0 preset index, 0-14 (page 55). 1 [reason] |
| `0x0A` | Restore Previous | Mode | 0 [reason]. Back to the setting before the last preset |
| `0x0B` | Lock | Mode | 0 [reason] (section 12.12) |
| `0x0C` | Unlock | Configuration | none. Refused unless *stationary* |
| `0x0D` | Clear Fault | Service | none |
| `0x0E` | Calibrate | Service | 0 routine: 0 the kind's default (a reference run), others per kind |
| `0x0F` | Reset Counters | Service | 0 counter group: `0xFF` all, others per kind |
| `0x10`-`0x1F` | The kind's | | Below, and the kind's document |
| `0x20` | Get Parameter Descriptor | Query | 0 parameter id. 1 subpage (absent or `0xFF`: all). 2 entry, for a name subpage (absent or `0xFF`: the parameter itself) |
| `0x21` | Get Parameter | Query | 0 parameter id. 1 index, for a list parameter only |
| `0x22` | Set Parameter | Configuration, or the class the descriptor names | 0 parameter id. Then, for a list parameter only, the index, uint8. Then the value, 1-5 bytes, little-endian, its length fixed by the parameter's type (section 19) |
| `0x23` | Add Controller | Controllers. **Written over BLE only** (it carries a key); it may create a slot for either radio | 0 role (section 15.6). 1 transport of the new slot: 0 RadiANT (the app hands the controller the same `K_slot` by its own means), 1 BLE. RadiANT: 2-17 `K_slot`. BLE: 2 address type, 3-8 identity address, 9-24 LE Secure Connections OOB confirmation, 25-40 OOB random. Written with a GATT long write when longer than the ATT MTU allows. The response adds the slot, uint8. A `K_slot` or an address the component already has names the slot that has it, never a second one. For a `K_slot` that slot takes the role and keeps everything else, its counters too |
| `0x24` | Remove Controller | Controllers; **any role for its own slot** (a slot named by the command it is sent on) | 0 slot. A BLE slot's bond is deleted. A removal the component cannot write ends *failed*, reason 7, and the slot stays (section 28.2.5) |
| `0x25` | Set Controller Role | Controllers | 0 slot. 1 role |
| `0x26` | Open Pairing Window | Controllers | 0 window: 1 remote (grants *rider remote*), 2 app (the configuration window: grants *configuration app*), as page 52 byte 6 numbers them; others *Invalid Parameter* |
| `0x27` | Teach | Configuration | 0 step: 0 open, 1 choose, 2 confirm, 3 abandon. 1 for *choose*, the entry's action byte (section 16.3, byte 3). 2 for *choose*, its value (section 16.6) |
| `0x28` | Move To | Motion | 0 target, % (0-100), the kind's main percentage. 1 [reason] |
| `0x29` | Set Position | Motion | 0 semantic id (the kind's table). 1 [reason] |
| `0x2A` | Step | Motion | 0 request sequence, uint8. 1 steps, sint8, not 0 (positive: up, more, firmer, harder). 2 [reason] |
| `0x2B` | Toggle | Motion | 0 request sequence. 1 [reason]. The component decides the other state |
| `0x2C` | Hold | Motion | 0 [reason]. Stop where it is, and make that the target |
| `0x2D`-`0x2F` | Reserved | | |
| `0x30`-`0x3F` | The kind's, second range | | Reserved for every kind in v1 (strength keeps it for resistance control) |
| `0x40`-`0x7F` | Reserved | | |
| `0x80` | Control Point response | | Never a command |
| `0x81`-`0xDF` | Reserved | | |
| `0xE0`-`0xEF` | Reserved | | End-to-end signed commands (section 10.2) |
| `0xF0`-`0xFF` | Manufacturer | | Level X |

**The kinds' opcodes** (`0x10`-`0x1F`, local to each kind):

| Kind | Opcodes in v1 | Where |
|---|---|---|
| 1 Dropper | `0x10` Release | Section 24.3 |
| 2 Suspension | none | Section 25 |
| 3 Brake | `0x10` Set ABS Mode | [radiant-future-components.md](radiant-future-components.md) 3.12 |
| 4 Aero element | none | That document, 4.11 |
| 5 Tire actuator | `0x10` Set Pressure | That document, 5.14 |
| 6 Strength | `0x10` Start Set, `0x11` End Set, `0x12` Set Exercise, `0x13` Record External Load, `0x14` Set Set Type, `0x15` Tare or Zero Position | [radiant-strength.md](radiant-strength.md) 4.7 (Phase 1b) |
| 7 Gear changer | `0x10` `SHIFT(n)`, `0x11` `SET_GEAR(g)`, `0x12` `TOGGLE`, `0x13` `RECOVER`, `0x14` `TRIM(n)` | [radiant-shifting.md](radiant-shifting.md) 5.4 (Phase 1b) |
| 8 Fan | `0x10` Set Oscillation | [radiant-future-components.md](radiant-future-components.md) 12.5 |

No strength or gear changer opcode moved from what Phase 1b froze.

An opcode outside the component's command set (section 18.2) is answered
*rejected: not supported* (`0x02`).

### 15.2 Classes

The permission table of section 8 decides by class. *Session* commands
(`0x00`-`0x02`) are open to every slot for its own session. *Query* is
public except for the private pages (the controller rows of page 52, the
failed-tag counts of page 53, and every stored record), which need a slot.
The class of `Set Parameter` is the one the parameter's descriptor names.

### 15.3 Control Point responses (BLE) and result codes

The indication is `0x80`, the request opcode and the result code. On
*Success* the command's own response parameters follow, if it has any
(the kind's tables; for `0x20` and `0x21` bytes 1-7 of the answered page,
for `0x03` bytes 0-7 of each page answered, one indication per page; for
`0x23` the slot). Nothing follows any other result.

| Result | When |
|---|---|
| `0x01` Success | Accepted, or a state reached at once |
| `0x02` Op Code Not Supported | Rejected, reason 11, for an opcode |
| `0x03` Invalid Parameter | Rejected: 3 out of range, 11 not supported (a value), 12 direction not supported, 29 invalid parameter |
| `0x04` Operation Failed | Expired; Blocked (any reason); Rejected: 1 stale session (a write before `Request Control` in this session), 13 not configured (a control description the component does not hold, section 16.4), 28 controllers full |
| `0x05` Control Not Permitted | Rejected: 2 not permitted (role), 30 configuration held by another controller |

**The reason travels in Status.** Every result, refusals included, is
followed by a Status notification of the procedure (section 23.4) with its
lifecycle state and reason byte, and every later state is another one. A
BLE controller has one command outstanding at a time, so it matches the
Status record by its own slot and the request opcode. No profile result
codes are defined.

### 15.4 Lifecycle states

As section 7: 0 accepted, 1 pending, 2 executing, 3 completed, 4 cancelled,
5 superseded, 6 expired, 7 blocked, 8 rejected, 9 failed, 10 partially
completed, 11-14 reserved, 15 none (in a 4-bit field).

### 15.5 Reason codes

One table for every kind, in page 33 byte 4, the Control Point response,
Status and events. A kind adds its own from 64 (strength: 64 *set in
progress*, refining *blocked: busy*).

| Code | Reason | Code | Reason |
|---|---|---|---|
| 0 | None | 16 | Leak |
| 1 | Stale session | 17 | Sensor |
| 2 | Not permitted (role) | 18 | Too hot |
| 3 | Out of range | 19 | Waiting for wheel speed |
| 4 | Mode (transport, service, setup, storage, degraded) | 20 | Waiting for a group member |
| 5 | Overridden | 21 | At limit |
| 6 | Battery | 22 | Protection |
| 7 | Fault | 23 | Position unknown |
| 8 | Timeout | 24 | Busy |
| 9 | Member missing | 25 | Reversed |
| 10 | Restart | 26 | Locked |
| 11 | Not supported | 27 | Not stationary |
| 12 | Direction not supported | 28 | Controllers full |
| 13 | Not configured | 29 | Invalid parameter |
| 14 | Measurement stale | 30 | Configuration held by another controller |
| 15 | Reservoir empty | 31 | Waiting for a condition |

32-63 reserved (common), 64-239 the kind's, `0xF0`-`0xFC` manufacturer,
`0xFF` unknown. A receiver shows an unknown code as the base result it
refines.

### 15.6 Roles

| Code | Role |
|---|---|
| 0 | Rider remote |
| 1 | Bike coordinator |
| 2 | Head unit |
| 3 | Configuration app |
| 4 | Service tool |
| 5 | Observer |
| 6-13 | Reserved |
| 14 | Manufacturer |
| 15 | None (a 4-bit field); `0xFF` in a byte |

## 16. The *Input* class

A controller reports a button pressed, held or released, and the component
turns it into an action by its input map (section 8). The rules of a
gesture are [radiant-shifting.md](radiant-shifting.md) section 3.4,
normative for every kind; this section fixes the numbers. `INPUT` is opcode
`0x08` (section 15.1); `ri` remotes may use page 35 (section 14.4).

### 16.1 Controls and functions

A **control id** (0-15) names one physical button of one controller. It is
fixed by the controller's maker and never changes. A **function id** is
what the maker suggests the button is for. One table for every kind, so a
button pod's description means the same to every component it pairs with:

| Function | Id | Default action (section 16.3) |
|---|---|---|
| Unassigned | `0x00` | None: the input map decides |
| Auxiliary 1-8 | `0x01`-`0x08` | None. The input is counted and becomes an event (the kind's) |
| Primary | `0x09` | The kind's main action: dropper *release, momentary*; suspension and fan *toggle* |
| Increase | `0x0A` | `STEP(+1)`: firmer, faster, more |
| Decrease | `0x0B` | `STEP(-1)` |
| Mode | `0x0C` | None in v1 |
| Reserved | `0x0D`-`0x0F` | |
| Gear changer: harder, easier, front harder, front easier, front toggle, adjust | `0x10`-`0x15` | [radiant-shifting.md](radiant-shifting.md) section 3.4 |
| Reserved | `0x16`-`0xEF` | Allocated in order, for every kind |
| Manufacturer | `0xF0`-`0xFC` | Level X |
| Reserved | `0xFD`-`0xFF` | |

Function ids are **not** kind-local: a lever paired with a gear changer and
a dropper describes itself once.

### 16.2 Gestures and press ids

- **Actions**: 0 released, 1 pressed, 2 held. Each message is its own
  command with its own counter (or request sequence on BLE).
- **The press id** is 8 bits, raised by one at every press of a control and
  wrapping. The component keeps, per slot and control, the newest press id
  it has accepted, P. A new session starts with no P, so **the first press
  of each control in a new session is new**, whatever its id (owner ruling
  2026-12-19: the first press made after a restart goes at once). After
  that a press id q is **new** when (q - P) mod 256 is 1-127, and otherwise
  **used** ([radiant-shifting.md](radiant-shifting.md) section 5.4).
- **The press age** (`INPUT` parameter 5) is the time since the press began,
  sent on *released* and 0 on *pressed* and *held*. A *released* with a new
  press id and a press age inside the maximum age counts as one short press
  (rule 5 of shifting section 3.4).
- **Too late to tell a long press from a short one** (owner decision,
  2026-12-26). When a long press entry applies to the control and that press
  age is the long press time or more (parameter 24 of a gear changer, 500 ms
  on every other kind), the *released* runs nothing. It is answered *expired*
  (state 6, reason 0; *Operation Failed* on BLE) and its press id is used, so
  nothing of that press runs later. The same goes for the *released* of a
  press that ended undecided (next point). **A stop is the exception:** when
  the short press would run `STOP`, it runs, inside the maximum age. A late
  stop does less harm than none.
- **A hold that began in standby.** The age of a *pressed* is its age when the
  remote hands it to its radio. The frame may then wait for the next beacon,
  250 ms on the standby grid, so the component sees the press too late and a
  hold too short. So while a press is open and still waits for its long press,
  its *released* makes it the long press if both hold: its press age is at
  least the long press time (page 35: the age code less one, times 100 ms,
  since the code is rounded up), and the newest message of the press was a
  *held* of age 0, accepted at most one and a half keep-alive intervals
  before. The age alone is not enough, since the *released* of a tap can come
  late too. In a simulation of 20,000 holds of 500-900 ms out of standby with
  no loss, 6,150 ran as a tap without this rule and 34 with it. Of 20,000 taps of
  80-250 ms none ran as a long press either way.
  This is evidence and not proof: the press age counts any time the *released*
  waited for a resend, so with loss a short tap can still run as a long press. In
  a simulation of 150,000 taps, 24 of its 30 runs with 10 to 30 % loss, 1,792 did, and 1,766 without this rule: nearly all because the
  *released* came after the *long press time*.
- **A press that ended undecided** (correction, 2026-12-26).
  When P's gesture ended for want of keep-alives while it still waited for a
  long or a double press, nothing ran. P's *released* is then treated once
  as if P were new: one short press if its age allows (previous point), on
  page 32, page 35 and BLE. A P that acted, was refused, expired or was used
  in a chord is used, as before. **Nothing runs** either if, between the
  press and that *released*, the component took a `STOP`, a `CANCEL` (or a
  tire's `HOLD`) or a mapped stop, was locked, raised a fault, changed its mode, started or ended a rider
  override, or reached a battery level that ends motion; or if the
  controller released its control. The one exception is the override that
  the press starts itself (in automatic mode): it does not count against
  its own press. A newer press of that control, a new session and an
  unpairing forget it. In a simulation of the same 59,879 presses at 0-20 %
  loss, with a long press entry on every control, 616 taps ran this way and
  none ran twice (397 with a double press entry). That was measured before
  the limit of the previous point, which stops the older of the 616. It does
  not help when no *released* arrives: that tap is lost, and the
  lever may count it done.
- **A *released* can be the first news of a newer press**
  (correction, 2026-12-26). When a *released* carries a new press id while an
  older press of that control is still open, the older press is over, as
  when a new *pressed* comes (rule 4 of shifting section 3.4), even if the
  *released* is too old to run. Its long press no longer acts. If it was
  already released and only waited for a double press, it was a whole tap:
  it acts first, then the newer one. Until this correction the older
  gesture stayed open: its long press could act after the newer tap, and
  when it ended undecided the newer tap could run a second time. In random
  play of 60,000 presses with a long press entry, 0-59 % of the frames lost
  and a lever that does not wait for its answers, the old rule ran 120
  presses twice and this one none (100 and none with a double press entry).
  With the lever of `apps/remote`, which waits, the old rule ran none twice
  either.
- **A press that was lost takes the same action as one that was heard**
  (correction, 2026-12-26): the press entry's, or the default
  action when the control has only a long press, double press or chord entry
  (shifting section 3.5). Until then such a tap did nothing on a control
  with a long or double press entry and no press entry. An entry that says
  *nothing* still means nothing.
- **On page 35** the press id travels as its low 2 bits and is extended as
  section 14.4 says: a *released* that finds no matching press open, with
  P's bits, is P's own, and moves nothing unless P ended undecided. The age
  code of a *released* is the press age.
- **Keep-alives.** A held control sends *held* at the component's declared
  keep-alive interval (the kind's declaration 17). A gesture with no *held*
  or *released* for 3 intervals ends, as a momentary release does (section
  9). A controller MAY take a control held for 60 s or longer as stuck (owner
  ruling 2026-12-26): it stops its *held* messages, sends no *released*, and
  ignores that control until it is let go.

### 16.3 The input map entry (common parameter 9)

The input map is a list parameter: one entry per index, **5 bytes**, as
`Set Parameter` (`0x22`, id 9, index, 5 value bytes) writes it and page 51
reads it. An entry whose byte 0 is `0xFF` is empty; writing all five bytes
`0xFF` deletes an entry. The list length in the descriptor is the number of
entries the component holds (the gear changer's feature bit 23 says it
takes more than its default map).

| Byte | Field |
|---|---|
| 0 | Bits 0-3 controller slot (15 = any controller). Bits 4-5 selector: 0 byte 1 is a control id, 1 byte 1 is a function id, 2 reserved, 3 only in an empty entry (byte 0 `0xFF`). Bits 6-7 pattern: 0 press, 1 long press, 2 double press, 3 chord |
| 1 | The control id (0-15) or the function id (section 16.1) |
| 2 | For a chord: bits 0-3 the second control id, bits 4-7 its slot (15 = the same slot). `0xFF` for any other pattern |
| 3 | Bits 0-3 action: 0 nothing (an event only), 1 step by *n*, 2 go to *g* (`SET_POSITION` or the kind's absolute command), 3 toggle, 4 trim by *n*, 5 set mode *m*, 6 apply preset *p*, 7 stop, 8 the kind's momentary action (dropper: release while held), 9 front toggle (gear changer), 10-13 reserved, 14 manufacturer, 15 reserved. Bits 4-7 target: 0 this component, 1-14 the member with that index in its group (page 55), 15 reserved |
| 4 | Value: *n* as sint8, *g*, *m* or *p* as uint8; `0xFF` when the action takes none |

The pattern codes (0 press, 1 long, 2 double, 3 chord) are also the ones
the gear changer's event 16 carries. **The most exact entry wins**: a slot's
control id, then a slot's function, then a function from any controller
(shifting section 3.5). The timing of long, double and chord patterns is the
kind's (the gear changer's parameters 19-25).

### 16.4 The control description (`Describe Controller`, `0x02`)

A controller describes itself once, when it pairs, and again only when its
revision changes. Each `Describe Controller` command carries one 7-byte
record; byte 0 is the record number.

| Record | Bytes 1-6 |
|---|---|
| 0, header | 1 revision, uint8, raised whenever the description changes. 2 bits 0-1 side (0 not stated, 1 left, 2 right, 3 centre; a hint only), bits 2-6 the number of controls, 0-16, bit 7 reserved. 3-4 manufacturer id, uint16 (page 80's). 5-6 model number, uint16 (page 80's) |
| 1-6, controls | Three pairs (control id, function id): bytes 1-2, 3-4, 5-6, in the order of the controls. Record *r* holds controls 3(*r*-1) to 3(*r*-1)+2 of the list. An unused pair is `0xFF 0xFF` |
| 7, identity | 1-4 fixed identity, uint32: the controller's own serial or a random value drawn once at manufacture, so an app can see that two slots are one controller (section 28.1.6). 5-6 reserved |

- A controller sends record 0, then as many control records as it needs,
  then record 7. The component keeps the description with the slot.
- `Request Control` names the revision. A component that does not hold that
  revision for the slot answers it *rejected: not configured* (reason 13);
  the controller sends its records and asks again. A pairing always ends
  with a full description.
- On BLE the identity is the bond's identity address, before and after record 7:
  the same address pairs into its own slot. Record 7 is then
  optional. When a controller sends it, the component removes another BLE slot
  with the same fixed identity and the **same role**: that controller has bonded
  anew under another address. The value is only declared, so it never removes a
  slot of another role.

### 16.5 The resolved assignment (common parameter 10)

After a description, and whenever its map changes, a component tells each
controller what its controls do. Common parameter 10 is a read-only list
indexed by slot × 16 + control id. Each value is 4 bytes:

| Byte | Field |
|---|---|
| 0 | Byte 3 of the entry that applies to a press (action and target), or `0xFF` for *no assignment* |
| 1 | That entry's value (byte 4), or `0xFF` |
| 2 | The patterns the component listens for on this control: bit 0 press, bit 1 long press, bit 2 double press, bit 3 chord; bits 4-7 reserved |
| 3 | Source: 0 the kind's default map, 1 an entry of the input map, 2 none |

A component sends the rows of a slot's controls to that controller,
tagged, as page 51 answers, after it accepts a description. A controller or
an app reads them again with `Get Parameter`.

### 16.6 Teach by buttons

Optional (the kind's feature bit; the gear changer's is 24). One grammar for
every kind, so a rider learns it once:

1. **Open.** A teach action at the component, which the maker documents and
   which is never the pairing action. The component enters mode 5 *setup*
   and shows *teach open*. Nothing starts to move until teach ends: no
   fallback (section 9), no automation, also when the mode has changed
   meanwhile, and no change that was waiting. A motion under way goes on. A
   `STOP` or `CANCEL` is obeyed: it ends a motion where it is and starts no
   return (section 9), and the component rests there after teach too, until
   the next command, a fallback or its automation moves it. Inputs from other
   slots are answered *blocked: mode*, and so is a `LOCK` that would move an
   aero element to its lock position. The lock control at the element itself
   still moves it there, because the person at the part uses it.
2. **Choose.** Each short action at the component steps through the kind's
   teach list, and the component shows which is chosen. The list is the
   kind's: gear changer harder, easier, front toggle, adjust, none; dropper
   release; suspension firmer, softer, toggle; fan faster, slower, toggle.
3. **Press.** The rider presses the controller's control once. The component
   shows that it heard it. A second control pressed replaces the first.
4. **Confirm.** A long action at the component writes one input map entry:
   that slot and control id, pattern *press*, the chosen action. It replaces
   any entry for the same slot, control and pattern. The component sends
   event 14 *input map changed* and leaves *setup*.
5. **Abandon.** 30 s with no step, or a change of session, ends teach with
   nothing written. While a fallback waits for teach to end, only a step made
   at the component starts the 30 s again. One sent by a controller, or a
   press of the rider's control, does not, so no controller can hold a
   fallback off.

Teach writes nothing an app could not write with `Set Parameter`; it exists
so that two identical pods with no side can get opposite jobs without an
app.

## 17. Page 34: events

| Byte | Field |
|---|---|
| 0 | 34 |
| 1-2 | Event number, uint16, wrapping, per session (encoding rule 1). The session id orders sessions |
| 3 | Event code: common 0-15, the kind's 16-239, `0xF0`-`0xFC` manufacturer |
| 4-7 | Data, by code; unused bytes `0xFF` |

The component keeps a ring of the last 16 events (feature bit 6), read by
RACP on BLE and by a page 70 record request on RadiANT. A new event goes
out twice in the 8 messages after it (section 13.3). On BLE the Event
characteristic carries bytes 1-7.

| Code | Event | Data (bytes 4-7) |
|---|---|---|
| 0 | End of a record transfer (RadiANT answer to an RACP request) | RACP opcode; response code (the SIG values); number of records sent, uint16 |
| 1 | Procedure ended | Slot; lifecycle state; reason or completion basis; request opcode |
| 2 | Automatic change | Decision reason (section 12.7); value before; value after (the kind's main value: position, setting, speed); `0xFF` |
| 3 | Fault raised | Page 53 bytes 3-6 |
| 4 | Fault cleared | Page 53 bytes 3-6 |
| 5 | Mode changed | Mode before; mode after; slot that changed it (`0xFE` the component's own controls, `0xFF` the component); command reason class |
| 6 | Controller added | Slot; role; transport (0 RadiANT, 1 BLE); route (0 window, 1 open pairing, 2 app) |
| 7 | Controller removed | Slot; role; cause (0 command, 1 reset at the component, 2 replaced by the same identity, and for record 7 the same role, BLE only); `0xFF` |
| 8 | Pairing refused | Role asked; reason (28 controllers full, 2 not permitted); transport; `0xFF` |
| 9 | Calibration changed | Routine; result (0 done, 1 failed); `0xFF`; `0xFF` |
| 10 | Lock changed | Lock state after (the kind's); slot (`0xFE` local); `0xFF`; `0xFF` |
| 11 | Fallback entered | Cause: 0 communication loss, 1 an input lost, 2 battery, 3 fault; behaviour (as page 49); `0xFF`; `0xFF` |
| 12 | Override started | Slot (`0xFE` the component's own controls); timeout, uint16, 1 s (0 none); `0xFF` |
| 13 | Override ended | Cause: 0 timeout, 1 the overriding controller's next command, 2 a preset; `0xFF` x3 |
| 14 | Input map changed | Entry index; source (0 `Set Parameter`, 1 teach, 2 the kind's automatic chord entry); slot of the change (`0xFE` local); `0xFF` |
| 15 | Session started | Cause: 0 power loss, 1 battery swap, 2 fault reset, 3 wake without retained state; `0xFF` x3 |

## 18. Discovery: pages 48 and 49

### 18.1 Page 48

| Byte | Field |
|---|---|
| 0 | 48 |
| 1 | Component kind (section 12.1) |
| 2-5 | Session id, uint32 (section 6) |
| 6 | Configuration revision, uint8, wrapping: raised when a declaration, a descriptor, a limit or a calibration changes (section 12.16) |
| 7 | State revision, uint8, wrapping: raised when the controller table, the input map or a preset changes |

### 18.2 Page 49

Byte 1 is the subpage. A controller asks for one with page 70, descriptor
byte 1.

| Subpage | Bytes 2-7 |
|---|---|
| 0, features | 2-5 feature bits, uint32 (section 4; 16-31 the kind's). 6 profile version, 1. 7 controller table size (slots, 1-15) |
| 1, policy | 2 policy: bits 0-1 pairing policy (0 windowed, 1 open, 2 app route only, 3 reserved); bit 2 a remote window by the component's button; bit 3 the app route (*Add Controller*); bit 4 BLE needs security level 4; bit 5 speaks BLE; bit 6 speaks RadiANT; bit 7 page 1 carries `X_AUTH` (section 28.2). 3 the role open pairing grants (section 15.6; `0xFF` none). 4 latency class: bits 0-3 RadiANT, bits 4-7 BLE; each 0 A, 1 B, 2 C, 3 D, 14 no command class, 15 the radio is absent. 5 communication-loss behaviour: 0 hold, 1 safe after T, 2 end momentary, 14 not applicable. 6-7 T, uint16, 1 s (`0xFFFF` none) |
| 2, command set | 2-3 bitmap of opcodes `0x00`-`0x0F` (bit *n* = opcode *n*). 4-5 bitmap of the kind's `0x10`-`0x1F`. 6-7 bitmap of `0x20`-`0x2F` |
| 3, `X_AUTH` anchor | Section 28.2.3; sent only when page 1 carries `X_AUTH` |
| 4-255 | Reserved |

### 18.3 Feature bits

Section 4 lists bits 0-15. Bits 16-31 are the kind's, and bit 31 of every
kind stays reserved. A component that accepts *Input* says so in its
command set (opcode `0x08`), not by a feature bit.

## 19. Parameters: pages 50 and 51

### 19.1 Page 50, the descriptor

| Byte | Field |
|---|---|
| 0 | 50 |
| 1 | Parameter id: 1-15 common, 16-239 the kind's, `0xF0`-`0xFC` manufacturer |
| 2 | Subpage |
| 3-7 | By subpage |

| Subpage | Bytes 3-7 |
|---|---|
| 0, form | 3 type: 0 uint8, 1 sint8, 2 uint16, 3 sint16, 4 uint24, 5 uint32, 6 enumeration (uint8, names on the name subpages), 7 boolean (uint8 0-1), 8 bytes (a record of fixed length). 4 flags: bit 0 writable, bit 1 a list, bit 2 set only while *stationary*, bit 3 persists across power loss, bits 4-6 the class of `Set Parameter` (0 Configuration, 1 Mode, 2 Service, 3 Motion), bit 7 reserved. 5 unit (below). 6 list length (0 for a scalar). 7 value length in bytes, 1-5 |
| 1, minimum | 3-7 the value, in the parameter's type, little-endian, `0xFF` padding |
| 2, maximum | The same |
| 3, step | The same |
| 4, default | The same (`0xFF` fill: no default, the maker's) |
| `0x10`-`0x13`, name | 3 entry: `0xFF` the parameter's own name, or an enumeration value. 4-7 bytes 4*n* to 4*n*+3 of the UTF-8 name (*n* = subpage - `0x10`), `0x00` padding. At most 16 bytes |

Units: 0 none, 1 %, 2 s, 3 0.1 s, 4 10 ms, 5 ms, 6 mm, 7 0.1 mm, 8 0.01 mm,
9 hPa, 10 0.1 hPa/s, 11 0.1 °C, 12 0.01 °C, 13 N, 14 m/s x 0.01, 15
degree, 16 count, 17-239 reserved, `0xFF` see the name.

`Get Parameter Descriptor` with subpage `0xFF` is answered with subpages 0-4
and every name subpage that has text.

### 19.2 Page 51, the value

| Byte | Field |
|---|---|
| 0 | 51 |
| 1 | Parameter id |
| 2 | Index, for a list; `0xFF` for a scalar |
| 3-7 | Value, little-endian, its length from the descriptor; unused bytes `0xFF` |

`Set Parameter` and `Get Parameter` carry no index byte for a scalar
(section 15.1).

### 19.3 Common parameters

| Id | Parameter | Type, unit | Default |
|---|---|---|---|
| 1 | Override timeout (section 8, rule 2) | uint16, 1 s; 0 = until told otherwise | 0; a fan 600 (10 min) |
| 2 | Communication-loss time T (section 9) | uint16, 1 s | The maker's |
| 3 | Communication-loss behaviour | Enumeration, page 49 subpage 1 byte 5 | The maker's |
| 4 | Pairing policy | Enumeration, page 49 subpage 1 byte 2 bits 0-1 | The maker's |
| 5 | Stationary hold after a confirmation at the component (section 12.9) | uint16, 1 s | 60 |
| 6 | Default maximum age of a command (section 6) | uint16, 10 ms | The maker's |
| 7 | Timeout of an input heard by direct listening (section 12.3) | uint16, 10 ms | The maker's |
| 8 | Group id (page 55) | uint8; `0xFF` none | `0xFF` |
| 9 | Input map entry | List; 5 bytes (section 16.3) | The kind's default map |
| 10 | Resolved assignment | List, read only; 4 bytes (section 16.5) | |
| 11-15 | Reserved | | |

A parameter a kind needs and this table lacks is the kind's own, from 16.
The input timing parameters are the gear changer's (decision 35).

## 20. Sessions, faults, usage, presets, statistics: pages 52-56

### 20.1 Page 52, sessions

Byte 1 selects the row: `0xFF` the summary (public), 0-14 a slot's row
(private: answered only to a slot, tagged).

| Row | Bytes 2-7 |
|---|---|
| Summary (`0xFF`) | 2 activity state: 0 stationary, 1 active, 2 unknown. 3 slots in use. 4 slots in total. 5 the slot that holds authority now (`0xFF` none). 6 pairing window: 0 closed, 1 remote, 2 app. 7 reserved |
| Slot *n* | 2 bits 0-3 role, bit 4 transport (0 RadiANT, 1 BLE), bit 5 control session active, bit 6 control description held, bit 7 reserved. 3-4 bytes 0-1 of the key id (RadiANT) or of the identity address (BLE). 5 battery level, % (`0xFF` unknown, `0xFD` no battery). 6 battery status: 0 ok, 1 low, 2 critical, `0xFF` unknown. 7 control description revision (`0xFF` none) |

On BLE the summary is Status record `0x03`; the rows are read with `Query`.

### 20.2 Page 53, faults and failed tags

Record type 0, faults, is the layout of
[radiant-future-components.md](radiant-future-components.md) section 2.14,
unchanged. Record type 1 holds the failed-tag counts of section 10.1:

| Byte | Field |
|---|---|
| 0 | 53 |
| 1 | Bits 0-3 reserved (0). Bits 4-7 record type 1 |
| 2 | Slot, 0-14, or `0xFF` for the total |
| 3-5 | Frames that failed their tag, uint24, saturating at `0xFFFFFC`, since the session began |
| 6 | Frames the rate cap left unverified, uint8, saturating at `0xFC`. The total row only; `0xFF` in a slot row |
| 7 | Reserved |

The total row is public, the slot rows private. A frame dropped at check 2
of section 14.1 (no such slot) counts in the total only.

### 20.3 Page 54, usage and service (O)

| Byte 1, record | Bytes 2-7 |
|---|---|
| Byte 1 = 0, usage | 2-3 operating time, uint16, 1 h, saturating. 4-6 motions completed, uint24, wrapping. 7 reserved |
| Byte 1 = 1, service | 2-3 days since the last service, uint16. 4-5 service interval, days (`0xFFFF` none). 6-7 days since the last calibration (`0xFFFF` never) |

### 20.4 Page 55, coordination and presets (C, bits 4 and 5)

| Byte 1 | Bytes 2-7 |
|---|---|
| 0, group | 2 group id (`0xFF` none). 3 this component's index in the group, 1-14. 4 members configured. 5 bit 0 this component is the group's primary or coordinator; bits 1-7 reserved. 6-7 reserved |
| 1, preset | 2 preset index, 0-14. 3 bit 0 active now, bit 1 defined; bits 2-7 reserved. 4-7 the preset's value in the kind's main unit (position %, setting id, pressure hPa as uint16, speed %), `0xFF` padding |

Preset names are the names of the kind's preset parameter, when it has one.

### 20.5 Page 56, statistics (O, bit 7)

| Byte | Field |
|---|---|
| 0 | 56 |
| 1 | Statistic id: none defined in v1; `0xF0`-`0xFC` manufacturer |
| 2 | Index, for a statistic with several values; `0xFF` otherwise |
| 3-6 | Value, uint32 |
| 7 | Reserved |

## 21. Page 57: declarations

The layout is [radiant-future-components.md](radiant-future-components.md)
section 2.12: byte 1 the id (1-15 common, 16-239 the kind's, `0xF0`-`0xFC`
manufacturer), bytes 2-7 the value. Common ids 1 position, 2
activity-state sources and 3 measured quantities are as defined there. One
is added:

| Id | Declaration | Bytes 2-7 |
|---|---|---|
| 4 | Power source (M) | 2 source: 0 replaceable battery, 1 rechargeable battery, 2 mains, 3 the vehicle's battery or bus, 4 harvested, `0xFF` unknown. 3 bit 0 page 82 and the Battery Service are sent; bits 1-7 reserved. 4-7 reserved |

A kind on the standby grid (dropper, suspension, gear changer) declares its
wake sources, awake time, keep-alive interval and standby beacon interval as
its declaration 17, in the gear changer's layout
([radiant-shifting.md](radiant-shifting.md) section 5.3). Byte 5 (steps that
may wait) is `0xFF` on a kind without steps.

## 22. Page 70: requests

**An ordinary request** is the ANT+ request page, command type 1, with the
entry selector in its descriptor bytes:

| Byte | Field |
|---|---|
| 0 | 70 |
| 1-2 | Slave serial number (`0xFFFF`: none) |
| 3 | Descriptor byte 1: the id (a declaration, parameter, record type, subpage or slot); `0xFF` none |
| 4 | Descriptor byte 2: the entry (a list index, a name subpage); `0xFF` all |
| 5 | Requested transmission response: bits 0-6 times to send, bit 7 acknowledged |
| 6 | Requested page number |
| 7 | Command type: 1 request data page |

| Page asked | Byte 3 | Byte 4 |
|---|---|---|
| 49 | Subpage | `0xFF` |
| 50 | Parameter id | Subpage (`0xFF` all) |
| 51 | Parameter id | Index (`0xFF` a scalar or all) |
| 52 | Slot (`0xFF` the summary) | `0xFF` |
| 53 | Record type | Record index (`0xFF` all) |
| 57 | Declaration id (`0xFF` all) | Entry (`0xFF` all) |
| The kind's | As the kind says; `0xFF` | `0xFF` |

**A record request** (command type `0x40`) carries an RACP operation:

| Byte | Field |
|---|---|
| 0 | 70 |
| 1-2 | Operand, uint16 (an event number, or the kind's record id) |
| 3 | RACP opcode (SIG): 1 report stored records, 3 abort, 4 report number of stored records |
| 4 | Operator (SIG): 1 all, 3 greater than or equal to the operand, 5 first, 6 last. *Less than or equal* and *within range* are BLE only |
| 5 | Requested transmission response, as above |
| 6 | Filter type: `0x01` event number; the kind's streams from `0x10`. Always present on page 70; a BLE request without the byte means `0x01` (section 23.6) |
| 7 | `0x40` |

The answer is the records (page 34 for events, the kind's pages for its
streams), then event 0 *end of a record transfer*. A record request needs a
slot, so it is sent only inside the `Query` command (`0x03`, parameters =
bytes 1-7), and every page of its answer is in the tagged form of section
14.3; a bare page 70 with command type `0x40` is ignored. A controller
sends page 70 by itself only for public pages; through `Query` the answer
is tagged and private pages are allowed. A tag authenticates the answer to
the controller; it does not hide it, and RadiANT pages are readable on the
air.

## 23. The GATT service

### 23.1 UUIDs

Every UUID is the RadiANT base `CCA4xxxx-D02F-4955-9D18-249D5C55801B` with
the alias below ([radiant-dual-radio.md](radiant-dual-radio.md) section
5.1). The registry holds the same table
([profile-registry.md](profile-registry.md#gatt-uuid-aliases)).

| Alias | Name | Properties | Level |
|---|---|---|---|
| `0x0001` | Equipment Component Service | Primary service | M |
| `0x0002` | Equipment Component Feature | Read (Read Long) | M |
| `0x0003` | Equipment Component Control Point | Write, Indicate | M |
| `0x0004` | Equipment Component Status | Notify | M |
| `0x0005` | Equipment Component Event | Notify | M |
| `0x0006` | Reserved | | |
| `0x0007` | Equipment Controller Call (advertising service data of a controller asking to pair) | | O |
| SIG `0x2A52` | Record Access Control Point | Write, Indicate | C (bit 6) |
| `0x0110` | Seatpost Data | Read, Notify | kind 1 |
| `0x0120` | Suspension Data | Read, Notify | kind 2 |
| `0x0130` | Brake Data | Read, Notify | kind 3 |
| `0x0140` | Aero Element Data | Read, Notify | kind 4 |
| `0x0150` | Tire Data | Read, Notify | kind 5 |
| `0x0160` | Strength Data | Read, Notify | kind 6 |
| `0x0161` | Strength Attempt Data | Notify | kind 6 |
| `0x0162` | Strength Set Data | Notify | kind 6 |
| `0x0163` | Strength Live Data | Notify | kind 6, C (strength feature bit 22) |
| `0x0170` | Gear Changer Data | Read, Notify | kind 7 |
| `0x0180` | Fan Data | Read, Notify | kind 8 |

A kind's aliases are `0x0100 + 16 x kind` to `+ 15`. The Battery Service
(`0x180F`) and Device Information (`0x180A`) are the SIG's.

### 23.2 Data characteristics

Each kind's Data carries the fields of its primary page (and of its
mandatory pages) without SEQ, in page order, after a uint16 of flags. A
field that shares its page byte with SEQ (page byte 1, bits 4-7) is carried
in a byte of its own, moved down so that it starts at bit 0, with the freed
bits 4-7 sent as 0: the brake's demand and engagement are bits 0-1 and 2-3
of that byte. Each
optional group follows when its flag bit is set, in flag-bit order, and a
characteristic grows only at its end (section 12.2). One notification is one
snapshot. The layouts are the kind's: dropper 24.5, suspension 25.5, the
other kinds in their documents.

A value never splits across notifications. One longer than 20 bytes (the
tire's 21-byte Tire Data) is notified only on a link whose ATT_MTU is at
least its length + 3 (24 for the tire); a client still at the default
ATT_MTU of 23 reads the characteristic instead. The check is the link's
ATT_MTU at the time of sending, link by link; no value is longer than 24
bytes.

### 23.3 Control Point

A write is one command body: the opcode and its parameters, exactly as
bytes 8-15 of page 32 carry them, without the `0xFF` padding. The
indication is section 15.3's. The CCCD and the write need security mode 1
level 2 (the write level 4 where page 49 says so, and *Add Controller*
level 4 always; section 10.2, which gives the level of every operation).

### 23.4 Status

Each notification is one record: a code byte, then its fields.

| Code | Record | Fields |
|---|---|---|
| `0x01` | Procedure | Slot; procedure id, uint16; request opcode; lifecycle state; reason or completion basis; progress, %; time remaining, uint8, 1 s (as page 33) |
| `0x02` | Faults changed | Page 53 bytes 2-6 of the most severe present fault (count 0 and `0xFF` x4 when none) |
| `0x03` | Sessions | Page 52 summary bytes 2-6 |
| `0x04` | Mode or lock | Mode; lock state (the kind's, `0xFF` none); slot that changed it |
| `0x05` | Revisions | Session id, uint32; configuration revision; state revision |
| `0x06`-`0xEF` | Reserved | |

### 23.5 Event

Page 34 bytes 1-7: event number, code, data.

### 23.6 RACP

The SIG Record Access Control Point, with the operators of section 22 and
the filter types `0x01` event number and `0x10` onwards the kind's streams.
An operator without an operand may carry one filter-type byte to name the
stream; with none it means events. An operator the opcode does not take is
answered *Invalid Operator* (`0x03`, the SIG code): *Null* or an RFU value
on a report, anything but *Null* on *Abort*. A valid operator the store
cannot select by is answered *Operator Not Supported* (`0x04`): on the
event store that is *within range* (2026-12-19; it was answered *no
records*). The records go out as Event
notifications (events) or the kind's Data with its *stored* flag (streams).
A write needs a slot. **Stored records go to the requester only**: they are
notified only on the connection whose RACP write asked for them, and only
while that link is bonded and encrypted; no other subscriber receives
them. They are sent as the link takes them, in turns with live values (what
is queued, then one record), so a reply can be longer than the device's
queue; the response code follows the last one (strength section 6.2 has the
rules of a kind's stream). A component whose idle connection interval is
longer than 50 ms asks the central for 30 to 50 ms while a report is sent,
and for its idle parameters again 5 s after the response is confirmed. It
makes a request the central did not grant again after 30 s, and the report
goes on at the interval the link has.

### 23.7 Feature

Read Long, static until the configuration revision changes.

| Bytes | Field |
|---|---|
| 0 | Component kind |
| 1 | Profile version, 1 |
| 2-5 | Feature bits, uint32 |
| 6-9 | Session id, uint32 |
| 10 | Configuration revision |
| 11 | State revision |
| 12 | Policy (page 49 subpage 1 byte 2) |
| 13 | Role open pairing grants |
| 14 | Latency classes |
| 15 | Communication-loss behaviour |
| 16-17 | T, uint16, 1 s |
| 18-23 | Command set: three uint16 bitmaps (`0x00`-`0x0F`, `0x10`-`0x1F`, `0x20`-`0x2F`) |
| 24 | Controller table size |
| 25 onwards | Declaration records, 7 bytes each (page 57 bytes 1-7) |

### 23.8 Advertising

A component advertising the service puts **service data** under the
service UUID: byte 0 the kind; byte 1 flags: bit 0 a remote pairing window
is open, bit 1 also speaks RadiANT, bit 2 an app window is open, bits 3-7
reserved; bytes 2-3 the position (declaration 1 bytes 2-3). A controller
asking to pair (the guideline's pairing call) advertises service data under
alias `0x0007`: one byte, the role it asks for.

## 24. Dropper seatpost (kind 1, `0x73`)

### 24.1 Feature bits and declarations

Kind feature bits: 16 latched release, 17 momentary release, 18 timed
release, 19 targeted release, 20 conditional release, 21 measurement
records (page 3), 22-31 reserved. Position sensing is common bit 0; a
powered post sets common bit 3.

| Id | Declaration | Bytes 2-7 |
|---|---|---|
| 16 | Post (M) | 2 type: 0 other, 1 hydraulic with an electric valve (release only), 2 mechanical (release only), 3 powered both ways, `0xF0`-`0xFC` manufacturer. 3 default release kind (as `RELEASE` byte 0). 4-5 travel, uint16, 0.1 mm (`0xFFFF` unknown). 6-7 maximum release time, uint16, 0.1 s (0 none) |
| 17 | Wake and hold (M) | The gear changer's layout (section 21) |

### 24.2 Pages

**Page 1, post state (M).**

| Byte | Field |
|---|---|
| 0 | 1 |
| 1 | Bits 0-3 SEQ. Bits 4-7 mode (section 12.7: 0 manual, 1 automatic, 2 transport, 3 service, 4 degraded, 5 setup) |
| 2 | Position, %, 0 lowered to 100 extended (`0xFF` unknown, `0xFE` not available) |
| 3 | Requested position, %. Meaningful only when *request present* is 1 |
| 4 | Bits 0-2 release: 0 holding, 1 released (latched), 2 released (momentary), 3 released (timed), 4 released (targeted), 5 released (conditional), 6 pending, 7 unknown. Bit 3 moving. Bit 4 fault present. Bit 5 rider override active. Bit 6 request present. Bit 7 locked |
| 5 | Last procedure (section 12.8): bits 0-3 state, bits 4-7 slot |
| 6 | Bits 0-1 position basis: 0 measured, 1 estimated, 2 assumed, 3 unknown. Bit 2 at fallback by rule. Bits 3-7 reserved |
| 7 | `X_AUTH` tag byte, or `0xFF` |

**Page 2, height and counts (M).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ. Bits 4-7 reserved |
| 2-3 | Height above lowered, uint16, 0.1 mm (`0xFFFF` unknown, `0xFFFD` not supported) |
| 4-5 | Travel, uint16, 0.1 mm (`0xFFFF` unknown) |
| 6 | Release count, uint8, wrapping |
| 7 | Decision reason of the last automatic change (section 12.7; `0xFF` none since boot) |

**Page 3, measurement records (O, bit 21)**: section 12.6.

### 24.3 Commands

| Opcode | Command | Parameters |
|---|---|---|
| `0x10` | `RELEASE` | 0 release kind: 0 latched, 1 momentary, 2 timed, 3 targeted, 4 conditional, `0xFF` the declared default. 1-2 argument: timed, the duration, uint16, 0.1 s; targeted, the target % in byte 1 (byte 2 `0xFF`); conditional, the condition in byte 1 (0 the post has settled, 1 fully extended, 2 fully lowered, `0xF0`-`0xFC` manufacturer); otherwise `0xFF`. 3 [reason] |
| Common | `HOLD` (`0x2C`) | Ends a release where the post is |
| Common | `SET_POSITION` (`0x29`) | Semantic id: 0 lowered, 1 extended, 16-31 custom 1-16 (preset heights) |
| Common | `MOVE_TO` (`0x28`) | A powered post moves; a passive post with position sensing does a targeted release; otherwise *rejected: not supported* |
| Common | `KEEP_ALIVE` (`0x04`), `STOP`, `CANCEL`, `SET_MODE`, `LOCK`, `UNLOCK`, `INPUT` | As the common model |

A momentary release is kept alive by `KEEP_ALIVE` or by *held* inputs, and
ends as section 9 says. An input on the *primary* function with no map entry
is a momentary release.

### 24.4 Parameters and events

| Id | Parameter | Type, unit | Default |
|---|---|---|---|
| 16 | Default release kind | Enumeration (as `RELEASE` byte 0) | Declaration 16 byte 3 |
| 17 | Timed release duration | uint16, 0.1 s | The maker's |
| 18 | Maximum release time | uint16, 0.1 s; 0 none | Declaration 16 bytes 6-7 |
| 19 | Settle time of a conditional release | uint8, 10 ms | The maker's |

| Code | Event | Data |
|---|---|---|
| 16 | Release ended | Slot; cause: 0 a command, 1 *released* input, 2 keep-alives lost, 3 the timer, 4 target reached, 5 condition met, 6 maximum release time, 7 link lost; duration, uint16, 0.1 s |

### 24.5 Seatpost Data (BLE)

Flags, uint16. Then always: mode (uint8), position, requested position,
page 1 byte 4, last procedure, page 1 byte 6, height (uint16), travel
(uint16), release count, decision reason. Bit 0: measurement records (a
count, then 6-byte records). Bits 1-15 reserved.

## 25. Suspension (kind 2, `0x74`)

### 25.1 Feature bits and declarations

Kind feature bits: 16 travel page (page 2), 17 measurement records (page 3),
18-31 reserved.

| Id | Declaration | Bytes 2-7 |
|---|---|---|
| 16 | Element (M) | 2 type: 0 other, 1 fork, 2 rear shock, 3 seatpost suspension, 4 stem, `0xF0`-`0xFC` manufacturer. 3 number of settings, 1-16. 4 bits 0-1 power-loss behaviour: 0 holds, 1 opens, 2 firms, 3 unknown; bit 2 the fallback is *hold*; bits 3-7 reserved. 5 fallback setting (semantic id, when bit 2 is 0). 6-7 total travel, uint16, 0.1 mm (`0xFFFF` unknown) |
| 17 | Wake and hold (M) | The gear changer's layout (section 21) |
| 18 | Setting list entry (M), one per setting | 2 entry index. 3 number of entries. 4 semantic id: 0 open, 1 support (pedal), 2 firm, 3 lock, 16-31 custom 1-16, `0xF0`-`0xFC` manufacturer; ids 0-3 at most once. 5 firmness rank, 0 softest. 6-7 reserved |

### 25.2 Pages

**Page 1, suspension state (M).**

| Byte | Field |
|---|---|
| 0 | 1 |
| 1 | Bits 0-3 SEQ. Bits 4-7 mode (section 12.7) |
| 2 | Setting, semantic id (`0xFF` unknown) |
| 3 | Requested setting. Meaningful only when *request present* is 1 |
| 4 | Bits 0-1 basis: 0 measured, 1 estimated, 2 assumed, 3 unknown. Bit 2 changing. Bit 3 fault present. Bit 4 rider override active. Bit 5 at fallback by rule (cleared when the component's own automation, or the rider at the component, moves it away, or a command does, section 9). Bit 6 request present. Bit 7 locked |
| 5 | Last procedure: bits 0-3 state, bits 4-7 slot |
| 6 | Decision reason of the last automatic change (`0xFF` none since boot) |
| 7 | `X_AUTH` tag byte, or `0xFF` |

**Page 2, travel (C, bit 16).**

| Byte | Field |
|---|---|
| 1 | Bits 0-3 SEQ. Bits 4-7 reserved |
| 2 | Travel in use, % of total (sag, or the live position), `0xFF` unknown |
| 3-4 | Travel in use, uint16, 0.1 mm |
| 5-6 | Total travel, uint16, 0.1 mm |
| 7 | Reserved |

**Page 3, measurement records (O, bit 17)**: section 12.6.

### 25.3 Commands

`SET_POSITION(semantic id)` is the primary command. `STEP(n)` moves *n*
settings by firmness rank (positive firmer), saturating at the ends with
*blocked: at limit*. `TOGGLE` goes between *open* and the toggle setting
(parameter 16). `STOP`, `CANCEL`, `SET_MODE`, `LOCK`, `UNLOCK`, `INPUT` as the
common model. No kind opcodes in v1.

### 25.4 Parameters and events

| Id | Parameter | Type | Default |
|---|---|---|---|
| 16 | Toggle setting: the setting `TOGGLE` goes to from *open* | Semantic id | 2 firm, or the firmest below lock |

No kind events in v1: changes are common events 1 and 2.

### 25.5 Suspension Data (BLE)

Flags, uint16. Then always: mode, setting, requested setting, page 1 byte 4,
last procedure, decision reason. Bit 0: travel (travel %, travel uint16,
total uint16). Bit 1: measurement records. Bits 2-15 reserved.

## 26. Reference vectors

`tests/vectors/ecomp/` holds one JSON file per kind and `common.json`. The
schema is in that directory's `README.md`; `tools/check_ecomp_vectors.py`
re-encodes every vector it can and recomputes every tag. Each vector names
the section it pins. The crypto vectors use the fixed test key of the
README, never a real key.

## 27. Where each requested addition went

| Source item | Here |
|---|---|
| future-components 7.1 kind | 12.1, 18.1, 23.7 |
| 7.2 kind feature bits | 12.1, 18.3 |
| 7.3 requirement levels | 12.2 |
| 7.4 retire and replace | 12.2 |
| 7.5 decisions outside RadiANT | 12.3 |
| 7.6 encoding rules | 12.4 |
| 7.7 page categories and SEQ | 12.5 |
| 7.8 measurement records | 12.6 |
| 7.9 command reasons | 12.7 |
| 7.10 last procedure, page 33 | 12.8, 14.3 |
| 7.11 completion basis | 12.8 |
| 7.12 activity state | 12.9 |
| 7.13 group outcomes | 12.10 |
| 7.14 report without command; no Motion class | 12.11 |
| 7.15 lock | 12.12 |
| 7.16 power-loss behaviour | 12.13 |
| 7.17 direction as a capability | 12.14, 15.5 |
| 7.18 validity and execution | 12.15 |
| 7.19 consumable | 12.13, 15.5 |
| 7.20 limits refused, layered | 12.14 |
| 7.21 declaration records, page ranges | 12.1, 12.16, 21 |
| 7.22 position declaration | 12.16, 21 |
| 7.23 direct listening | 12.3 |
| 7.24 service name | 12.1, 23.1 |
| 7.25 domain-neutral terms | 12.19 |
| 7.26 kind, position, window in service data | 12.18, 23.8 |
| 7.27 feature bits for structure; Data growth | 12.1, 12.2 |
| 7.28 page 1 byte 7; SEQ on page 33 | 12.5, 14.3 |
| 7.29 measured quantities; page 70 entry | 21, 22 |
| 7.30 fault record; failed-tag counts | 12.17, 20.2 |
| 7.31 age from the original measurement | 12.6 |
| 7.32 *too hot* | 12.8, 15.5 |
| 7.33 caching; configured members | 12.10, 12.16 |
| future-components 12.11.1 battery conditional | 3 item 5, 12.13, 21 (declaration 4) |
| 12.11.2 rounding up | 12.14 |
| 12.11.3 no activity gating | 12.9 |
| shifting 12.1 *Input* class, generic functions, input map format | 8, 16.1, 16.3 |
| 12.2 control description | 16.4 (and `Request Control`, 15.1) |
| 12.3 coordinator hosted in a component | 12.10 |
| 12.4 standard group binding | 12.3 |
| 12.5 local control; *at limit*, *protection*, *position unknown* | 12.21, 15.5 |
| 12.6 relative main command | 12.14 |
| 12.7 possession is the authority | 12.20 |
| 12.8 control ids, gestures, press ids | 16.1, 16.2, 14.4 |
| 12.9 relative steps that add to a target | 6, 12.14 |
| 12.10 forwarded rider input | 12.7 (command reason class 4), 12.10 |
| 12.11 teach by buttons; room kept by role | 16.6, 12.20 |

## 28. Pairing on RadiANT, page 1 `X_AUTH`, and a remote's settings

**Status (2026-12-18): frozen v1, after five security-review rounds (rulings 12 and 13).** Ruling 5 of section 11.1 left three
gaps for Phase 2: the RadiANT pairing channel and beacon bytes, the
`X_AUTH` counter on a component's page 1, and how app-route commands reach
a remote. The owner ruled on all three on 2026-12-18 (rulings 6-11 of
section 11.1). The bytes have reference vectors in
`tests/vectors/ecomp/common.json` (the vectors whose section is `§28.x`),
checked by `tools/check_ecomp_vectors.py`.

Four findings shaped the design:

- **Bike Lights has no `X_AUTH` scheme to copy.** No light code uses
  `radiant_sec`, and [radiant-eu-review.md](radiant-eu-review.md) says
  authenticated light networks are not planned. The scheme to reuse is
  `X_AUTH` itself ([radiant-security.md](radiant-security.md) section 3.2).
- **Stock `X_AUTH` owns byte 1.** `radiant_sec_tx_transform()` writes the
  slot counter into byte 1 of every secured page (`pay[1] = counter` in
  `radiant_sec.c`), and every kind's page 1 holds SEQ and its mode or status
  in byte 1. Stock `X_AUTH` also refuses a sparse channel and takes its time
  anchor from a host (`0xF3`), which a listening component does not have.
- **The device type is in the RadiANT tracking address.**
  `radiant_frame_addr()` puts the device type byte, pairing bit included,
  into the fifth address byte of a tracking frame. A master that sets the
  ANT pairing bit changes the address every tracker listens for. A search
  address carries no device type, so a searching receiver is not affected.
- **Research** (Sonnet, 2026-12-18, public sources). ANT-FS moves a client
  from a link beacon to another frequency with a `LINK` command, and the
  beacon has a *pairing enabled* bit (ANT-FS Technical Specification Rev 2.2,
  sections 11-12). The ANT pairing bit is bit 7 of the device type: a slave
  with it set and a wildcard in its ID finds only masters that set it. The
  Message Protocol advises keeping it 0 when any slave of a type may pair
  with any master of that type (Rev 5.1, section 5.2.3.2). SRAM AXS and
  Shimano Di2 pair by a button at the derailleur. Shimano's wireless
  shifters have no Bluetooth: the E-TUBE app customises their buttons
  through the rear derailleur, and their firmware is updated by wire. A
  Garmin Edge Remote's keys are assigned on the Edge. No source showed an
  authenticated gear broadcast to head units.

### 28.1 Pairing on RadiANT

A component shows its pairing window **on its own operating channel**, with
page 60 in its rotation, and a controller answers on page 61 with
acknowledged data (ruling 6). The pairing bit stays 0, as the Message
Protocol advises when any remote of a kind may pair with any component of
it. The frames are those of `radiant_profile_enrol`, as section 10.1 asks.

**Not taken:**

- *A separate standard pairing channel with a handover* (the ANT-FS
  pattern): a second master channel during the window, for a handover with
  nothing to say, since the RF channel is fixed (ruling 2) and the device
  number and type are on the air anyway.
- *The ANT pairing bit on the operating channel*: the device type is in the
  RadiANT tracking address, so every tracker would lose the component for
  the whole window.

#### 28.1.1 The channel during a window

- The component's own channel: RF 57, its device type with the pairing bit
  0, its device number, transmission type `0x05`, its period (section 13.1).
  Nothing is closed, reopened or retuned.
- **An open window counts as something that needs the fast rate** (section
  13.1). A component on the standby grid beacons at its awake rate while a
  window is open, also before anything is paired, so the controller's
  page 61 frames and its first commands have a reply slot in every 273
  counts.
- **Both sides lower their transmit power** while pairing (guideline
  section 5.5): the component for the window, the controller during its
  pairing action. That is how far apart two parts can be and still meet.
- **Page 60 takes every second message** while the window is open, and
  page 1 the others. A *message* is one step of the rotation (section 13.3):
  on the standby grid one 8190-count step (4 Hz, awake or not, because a
  page is repeated over the 30 slots of a step), and one frame on every
  other kind. Every page 60 frame is repeated over its step: the
  window's frames, the result frame and the root set. So a controller at 8190
  counts meets each of them, whichever slot of the step it listens to (the
  result and the root set only since 2026-12-22). Page 60's frames go in the
  order 0, 1, 2, 3, 0, 4, 5, 6 and then again: frame 0 every eighth message.
- **A page 60 frame stops when what it says is over**, also in the middle of
  its step: when the window closes, when the result replaces the key set, when
  the pending slot is confirmed or freed, and when a removal replaces the root.

  | Message rate | Kinds | Frame 0 every | Whole key set every |
  |---|---|---|---|
  | 4 Hz | Standby-grid kinds (dropper, suspension, gear changer), fan | 2 s | 4 s |
  | 8 Hz | Brake, aero element, tire actuator, strength | 1 s | 2 s |

- **Precedence in a window.** Page 60 keeps the even messages. Page 48 goes
  in the first message of the window, and then in the odd message after
  every 32nd message. When page 1 carries `X_AUTH`, page 49 subpage 3
  keeps its one message in 256 (section 28.2.3), in an odd message, as
  page 48 does. Pages 33 and 34 go when they must (section 13.3), in the
  next odd message. The routine pages (extended state, the rest of
  discovery, pages 52-57 and 80-82) pause until page 60 stops.

#### 28.1.2 How a controller finds a window

The controller's pairing action (guideline section 5.5) starts it. It may
be a remote, a head unit for an app window, or a gear changer joining
another's group (shifting section 4).

1. It opens a RadiANT slave search on RF 57: device number 0 (any), device
   type the kind it pairs with (or 0 for any kind), transmission type 0
   (any), with **proximity search** (ANT `0x71`; threshold bin 1 to start,
   the maker's choice) and its transmit power lowered. On the standby grid it
   searches at 273 or at 8190 counts: it meets every page 60 frame either
   way. 273 is better, because it also hears the tagged answers of the join.
   In simulation, from the window to the end of the join took 5.2 s on
   average at 273 counts and about 9.8 s at 8190. *Where the time goes*
   (section 28.1.6) has the figures for a room that loses frames.
2. On acquiring a master, it waits for page 60 frame 0. A frame 0 whose
   window (byte 3) is the one it wants and whose room (byte 6) is not 0 is a
   match. It leaves the master:
   - **at once** on a frame 0 with another window, or with another kind than
     the one it wants;
   - after **2.5 s** in which no page 60 frame of a window came. A key frame
     (index 1-6) shows that there is a window, so each one starts the 2.5 s
     again. Frame 0 is one page 60 frame in four, every 2 s at 4 Hz, and one
     lost makes a gap of 4 s (4.1 s seen on the bench, 2026-12-22). A result
     or root frame does not count: that window is over;
   - after **10 s** without a frame 0, whatever else it sent. That is four
     frame 0s missed in a row, and two such masters still leave time for a
     third in the 30 s.
   Key frames that come before frame 0 count (since 2026-12-24), so the set need
   not come round again. The exchange still waits for a frame 0 that matches. Its
   time left (byte 7) says when the window opened: key frames from before that
   are dropped, since each window has a key of its own.
3. When it leaves a master, it adds that device number to its **exclusion
   list** (ANT `0x59`/`0x5A`), closes the channel and opens the search
   again. The list has to reach the radio: a channel left open goes on
   tracking the master that was left.
4. A frame 0 with room 0 ends the attempt with *table full*: the rider sees
   it at once, and no key is exchanged.
5. With no match **30 s** after its pairing action, it stops and shows
   *failed*.

The device number, device type and transmission type it acquired are the
operating channel ID it keeps. That is the whole handover.

#### 28.1.3 Page 60 frame 0: the window

| Byte | Field |
|---|---|
| 0 | 60 |
| 1 | `0x06`: frame 0 of a 7-frame set, `(index << 4) \| (count - 1)` |
| 2 | Component kind (section 12.1) |
| 3 | Bits 0-1 window: 1 remote (grants *rider remote*), 2 app (the configuration window), 0 and 3 reserved. Bit 2 also speaks BLE. Bit 3 page 1 carries `X_AUTH` (section 28.2). Bits 4-7 reserved |
| 4-5 | Position: bytes 2-3 of declaration 1, as in the BLE service data (section 23.8) |
| 6 | Room: slots still free for the role this window grants, after the room kept by role (section 12.20). 0 the table is full for it |
| 7 | Time left in the window, uint8, 1 s |

Byte 3 carries the same facts as the flags byte of the BLE service data
(section 23.8), in its own layout: there, bit 0 is a remote window, bit 1
speaks RadiANT and bit 2 an app window. The role comes from the window,
never from anything a controller sends (guideline section 5.5).

#### 28.1.4 Page 60 frames 1-6: the component's public key

| Byte | Field |
|---|---|
| 0 | 60 |
| 1 | `(index << 4) \| 6`, index 1-6: `0x16`, `0x26`, ... `0x66` |
| 2-7 | Bytes 6 x (index - 1) to 6 x (index - 1) + 5 of the 36-byte set: the 32-byte X25519 public key, then bytes 0-3 of `CMAC(0^128, public key)` |

This is the enrolment set of `radiant_profile_enrol` byte for byte: the
same 36 bytes, the same set check, the same framing byte, and a fresh key
pair per window under its scalar rule (the counter advances and is written
before the key goes on the air). Only the page number is new, because
`radiant_profile_compat` owns byte 0 there and the component owns it here.
The component makes its key pair when the window opens, so the exchange
waits for one scalar multiplication, not two.

**The set check is integrity only.** Its key is all zeros, so anyone who
rewrites a key rewrites its check too. It catches a set spliced from two
windows, nothing more. What binds the two parts is the window, the
collection rule (section 28.1.6) and key confirmation.

A controller that has not held all six frames **20 s** after its matching
frame 0 shows *failed*. The set goes round every 4 s at 4 Hz, so that is
five rounds. On the bench it took 7 to 10 s (2026-12-22; the wait was 10 s
until then).

#### 28.1.5 Page 61: the controller's public key

The controller sends its own 36-byte set as **six acknowledged-data
messages**, each in the reply slot of a beacon, as an enrolling receiver
does (`radiant_profile_enrol_rx_frame()`):

| Byte | Field |
|---|---|
| 0 | 61 |
| 1 | `(index << 4) \| 5`, index 0-5: `0x05`, `0x15`, ... `0x55` |
| 2-7 | Bytes 6 x index to 6 x index + 5 of the controller's 36-byte set |

- **One key pair per window.** A controller makes one key pair for a
  window and uses it for every try and every resend in that window, so its
  frames never change.
- **First write wins.** The component holds the first frame it accepts at
  each index. A later frame at that index with the **same bytes** is a
  repeat and changes nothing, so a controller resends a frame whose
  acknowledgement was lost, up to 8 tries. A later frame with **different
  bytes** means a second sender, and ends the window *failed* (section
  28.1.6). So does a complete set whose check fails.
- **A partial set is dropped**, not failed, when no new frame of it has
  arrived for **2 s**: a stray frame does not hold the window.
- **Denying a pairing is cheap**: one differing frame ends the window. That
  is accepted. The rider sees *failed* and opens another window; ignoring
  the frame instead would let whoever sent first win silently.
- A controller whose 8 tries of one frame all fail shows *failed*. The
  rider may try again while the window is open. (4 tries until 2026-12-24: they
  can all fall into one silence of 60 ms. On the bench 5 of 160 pairings
  ended that way.)
- There is no role and no name in page 61. A component with no window
  taking sets ignores page 61 and counts it (below). Page 61 is never
  broadcast.
- **A replay of an old set** can at most become a *pending* slot (section
  28.1.6), which no one can confirm without the private key, and which is
  freed after 10 s. It cannot fill the table.

#### 28.1.6 Completion, the result frame and key confirmation

**The collection.** It starts with the first page 61 frame the component
accepts in a window and ends **1 s after the set is complete** (all six
frames held, and the set check verifies). Within it, any page 61 frame
that differs from the one held at its index ends the window *failed*. A
second set that arrives after the collection ended is refused: its sender
sees a result that is not its own and shows *failed*. Two controllers that
answer within the collection both fail, and the component takes neither
(guideline section 5.5).

**The pending slot.** After a clean collection both sides compute `K_slot =
CMAC_PRK("RADIANT-act-slot\0" || PK_lo || PK_hi)` (section 10.1). A DH
output of all zeros (a small-order public key) is refused, as
`radiant_sec_pair` refuses it, and the window ends *failed*. Otherwise the
component gives it a slot with the window's role, **pending**: the slot
takes `Request Control` and nothing else, and is freed if it is not
confirmed within **10 s** of the result. The component then shows
*failed*. A slot taken for a new controller starts with no last counter
and no results, whatever it held before.

**The result frame** replaces the key set, in the even messages:

| Byte | Field |
|---|---|
| 0 | 60 |
| 1 | `0x00`: a 1-frame set |
| 2 | Status: 0 accepted, the slot is pending key confirmation; 1 failed (two senders, a bad set check, or a refused key); 2 table full; 3 window ended with a set incomplete; 4-255 reserved |
| 3 | Slot, 0-14 (`0xFF` none) |
| 4-7 | Key id of the new `K_slot`: bytes 0-3 of `CMAC(K_slot, "id")` (section 14.2), `0xFFFFFFFF` with no slot |

**Key confirmation.** The controller compares the key id with the one it
computed. A different id means another controller's set was taken, or a
man in the middle: it shows *failed*. A match: it reads the session id from
page 48 (when it has none, it SHOULD ask with page 70 once its sixth frame is
acknowledged, so that page 48 comes during the collection) and sends `Request Control` on page 32 with that slot. **The slot
is confirmed by the first `Request Control` on it whose tag and counter
verify, whatever its result** (a slot with no control description yet is
answered *rejected: not configured*, section 16.4, and is confirmed all the
same). The tagged page 33 answer proves to the controller that both hold
the same `K_slot`. Only then:

- the slot stops being pending and takes the window's role;
- the component shows *joined* (guideline section 5.5), and the
  controller does too;
- the controller sends its `Describe Controller` records;
- if page 1 carries `X_AUTH`, the component sends that slot the wrapped
  broadcast root (section 28.2.4).

No root is ever sent on *failed*, on *table full*, on status 3, to a
pending slot, or to a slot whose key is `K_open` (section 28.2.4).

**Re-pairing the same controller** gives it a new slot and replaces
nothing. Its fixed identity (record 7 of *Describe Controller*, decision
32) is self-declared, so on RadiANT it is only shown: an app uses it to
see that two slots are one controller. The old slot goes by one of:

- the controller itself: `Remove Controller` naming its old slot, sent on
  that slot under the old `K_slot`. Every role may remove its own slot
  (section 15.1). A controller SHOULD do so when it is told to forget the
  component, after a `Request Control`, and give up after 2 to 3 s;
- an app;
- the 15 s hold.

Each is a removal, and rotates the broadcast root (section 28.2.5). A full
table refuses a new pairing, so re-pairing into a full table needs one free
slot, or the self-removal first.

A controller that removes its own old slot confirms and stores the new one
first, and removes the old one before *Set Controller Role*, so a failure at
any step leaves it one working slot; a pairing that fails goes back to the
old one. It then sends `Request Control` on the new slot again, for the root
the removal drew. It removes the old slot first only when frame 0 shows room
0, where a pairing that then fails leaves it none, and not on a gear changer,
whose room kept by role (section 12.20) may leave room 0 all the same. A rear
gear changer that groups with a front removes its old slot later still, after
*Set Controller Role* is answered (owner ruling 105), also in a table with no room to
spare, where the new slot first sets the old one's role to *configuration app*, the
role whose place is short (shifting section 3.6.1). Its old slot works until
the front follows the new one. A gear
changer whose grouping fails also removes the slot it had just been given,
at once or at the next grouping (shifting section 3.6.1).

**One rule for the window's end.** The window takes page 61 frames until
its 60 s run out or the collection ends, whichever is first. After that
page 60 carries only:

1. the result frame: until the pending slot is confirmed or freed (at most
   10 s); for status 1, 2 or 3, for 3 s;
2. then, if a slot was confirmed and page 1 carries `X_AUTH`, the root
   set: 3 passes of its 5 frames;
3. then nothing: page 60 stops, the standby grid may slow down, and the
   routine pages resume.

**The controller's waits.** It shows *failed* if no result frame arrives
within **5 s after its sixth frame was acknowledged**, or if its `Request
Control` is not answered within **9.5 s** of the result: the component
keeps the pending slot for 10 s from the moment it made it, so a join that
ends later than that cannot succeed, and one that ends sooner must not be
given up (5 s until 2026-12-22).

**Timers, in one place:**

| Timer | Value |
|---|---|
| Window | 60 s (guideline section 5.5) |
| Controller ready after its pairing action | 30 s, then *failed* |
| A candidate that sends no page 60 frame of a window | Left after 2.5 s |
| A candidate whose frame 0 shows another window or kind | Left at once |
| A candidate that sends key frames and never a frame 0 | Left after 10 s |
| Controller's wait for the six key frames after frame 0 | 20 s |
| Tries of one page 61 frame | 8 |
| Collection after the set is complete | 1 s |
| Controller's wait for the result | 5 s after its sixth frame was acknowledged |
| A partial page 61 set with no new frame | Dropped after 2 s |
| Controller's wait for the answer to its `Request Control` | 9.5 s after the result |
| Pending slot, unconfirmed | Freed 10 s after the result |
| Result frame on the air | Until confirmed or freed; 3 s for status 1-3 |
| Root set | 3 passes of its 5 frames (30 messages) |

**Where the time goes** (simulation, 2026-12-24, `apps/equipment/tests/lossy`: a
gear changer beside Bluetooth and a lever at 273 counts, 300 runs each, every frame
and every acknowledgement lost with the probability given, each way). The time
starts when the lever's search has found the component:

| Frames lost | Keys, collection and result: median | The join: median, 90 % | Together: median, 90 % |
|---|---|---|---|
| 0 % | 4.9 s | 0.25 s, 0.25 s | 5.1 s, 5.4 s |
| 10 % | 5.0 s | 0.7 s, 1.6 s | 5.7 s, 6.6 s |
| 20 % | 5.1 s | 1.9 s, 3.8 s | 7.0 s, 8.8 s |
| 30 % | 5.2 s | 4.2 s, 7.2 s | 9.2 s, 12.4 s |

Until the result, loss hardly matters, because each page 60 frame is repeated over
its step. The time is the page's own: about 3.5 s for the seven frames of the set at
one in 0.5 s, 1 s for the collection, and up to 0.5 s until the result frame. In the
join, each lost answer costs time. The runs that failed (1 % at 10 %, 7 % at 20 %,
32 % at 30 %) all failed before the lever had its slot, most of them on the 4 tries of
one page 61 frame that were allowed then (8 now, section 28.1.5).

**Counted:** windows opened, completed, failed by two senders, pending
slots freed unconfirmed, page 61 frames ignored. They go on page 53 as a
record type in Phase 3, if the owner wants them on the air at all.

The guideline's sections 5.5 and 5.6
([radiant-dual-radio.md](radiant-dual-radio.md)) say the same (ruling 11).

### 28.2 `X_AUTH` on page 1

A component may authenticate its page 1 with the **stock spread MAC,
counted by its message index** (ruling 7). The tag, window, lag, verdicts
and judgement budget are those of `X_AUTH`. The counter is not on the air:
a receiver counts it from time, anchored by page 49 subpage 3. Its key
comes from a **broadcast-only root** that is rotated when a controller is
removed (ruling 12). It is optional, declared, and off by default.

**Not taken:**

- *Stock `X_AUTH` unchanged*: its counter would overwrite byte 1 of every
  kind's page 1 (SEQ and the mode or status nibble), it refuses the sparse
  standby grid, and it needs a host for its anchor.
- *No broadcast authentication in v1*: a keyed direct listener, such as a
  fairing hearing a brake, could then never verify the state it acts on.

#### 28.2.1 Optional, and declared

- **Declared** in page 49 subpage 1, byte 2 bit 7: *page 1 carries
  `X_AUTH`*. Page 60 frame 0 byte 3 bit 3 shows the same. With it, the
  component sends page 49 subpage 3.
- **Off** (the default): byte 7 of page 1 is `0xFF`.
- **BLE does not use it.** A bonded BLE link is encrypted, so a BLE client
  already has authentic state. The Feature characteristic's copy of the
  policy byte shows the bit for a client that also listens on RadiANT.

#### 28.2.2 The counter: the message index

- **The message index counts time, not frames.** It is the number of
  message periods since the current key epoch began (section 28.2.4): a
  uint24. The message period is the observer period of section 13.1: 8190
  counts on the standby grid, 4096 for brake, aero, tire and strength, 8192
  for the fan. Every frame sent within one period carries the same index.
- **On the standby grid** a period is one 30-slot step of the 273-count
  grid, and it starts at the slot that standby keeps (the rotation moves on
  only there, section 13.3). Awake, the 30 frames of a step share an index;
  in standby the step's one frame has it.
- **Page 1 is frozen within a period.** Every copy of page 1 sent in one
  message period carries the same 8 bytes, byte 7 included. New state goes
  out in the next period.
- **A new key epoch whenever the index would restart**: when it would pass
  2^24 - 1, after a sleep that stopped the component's clock, and after
  anything else that loses the index. The index never restarts under one
  key epoch.

How a receiver computes the index is in section 28.2.7.

#### 28.2.3 Page 49 subpage 3: the `X_AUTH` anchor

| Byte | Field |
|---|---|
| 0 | 49 |
| 1 | 3 |
| 2 | Generation of the broadcast root: its low 8 bits (section 28.2.5) |
| 3-4 | Key epoch, uint16 (section 28.2.4) |
| 5-7 | Message index of this message, uint24 |

Sent only when page 1 carries `X_AUTH`: every fourth discovery message
(one message in 256, section 13.3), the first message after waking, and
the first message of a new key epoch or a new generation. In the rotation
it is clear and not authenticated. A slot holder may ask for it with Query,
and then gets it tagged (section 14.3); it takes a tagged one only within
4 message periods of sending the Query. Section 28.2.7 says what a
receiver may do with each. W is not in it: W is pinned with the root
(section 28.2.4).

#### 28.2.4 The keys

- **The broadcast root `K_bcast`**, 16 random bytes, separate from every
  other key the component holds (ruling 12). It derives **only the page 1
  key**: never a command key, an encryption key or an identity key. It is
  not a `K_root` of [radiant-security.md](radiant-security.md) section
  3.4, and its labels are its own. **W is fixed for the life of a root**
  and delivered with it.
- **The key epoch** `E`, uint16, per root. The component keeps it in flash
  and advances it **before first use**, the rule of `radiant_node_ident`:
  at each new session id and at each new key epoch section 28.2.2 calls
  for. So under one root an `E` is never used twice, and (`E`, index)
  never repeats. When `E` would wrap, the component draws a new root
  (section 28.2.5).
- **Fail closed.** If a flash write of `E` or of a rotation fails, the
  component sends page 1 with byte 7 `0xFF` and no subpage 3 until a write
  succeeds. Its receivers see page 1 unverified.
- **The page 1 key** `K_p1 = radiant_sec_kdf(K_bcast, "pg1", E,
  base_devnum)`: the existing KDF with its own label, `E` in the epoch
  field, and the component's base device number as the pinned KDF has it
  ([radiant-security.md](radiant-security.md) section 3.3). A component
  never re-rolls its device number, so it is also the number on the air.
- **Who gets the root.** A confirmed RadiANT slot (section 28.1.6), and a
  slot added by the app route (`Add Controller`, transport 0, section
  15.1), whose `K_slot` came over a secured link, once its first `Request
  Control` verifies. **Never a slot whose key is `K_open`**: anyone can
  compute that key, so a root wrapped under it would be public. A
  component with an open pairing policy may still carry `X_AUTH`; its open
  slots never get the root.
- **The root set**, 30 bytes, wrapped under that slot's key with the
  enrolment wrap construction plus authenticated fields:
  `K_wrap = radiant_sec_kdf(K_slot, "bkw", G, base_devnum)`, `K_wmac =
  radiant_sec_kdf(K_slot, "bkm", G, base_devnum)`, where G is the root's
  full 32-bit generation; nonce `n = nonce_block(0, base_devnum, 0, 0x06)`;
  `ct = AES-CTR(K_wrap, n, K_bcast)`; `mac = trunc64(CMAC(K_wmac, n || ct
  || G[4 LE] || W || session_id[4 LE] || counter[4 LE] || slot))`; and the
  set is `ct || mac || G[4 LE] || W || 0xFF`. The session id, the counter
  and the slot are those of the `Request Control` the set answers, and are
  not on the air. G is in the wrap keys and under the MAC, and W under the
  MAC, so neither can be changed on the air; and a set of the controller's
  own G proves that G was current when that `Request Control` was
  accepted, so a recorded set cannot be replayed as fresh.
- **On the air** the set goes as 5 frames on page 60, byte 1 `(index << 4)
  | 4` (`0x04`, `0x14`, ... `0x44`), bytes 2-7 the bytes 6 x index to 6 x
  index + 5, in the even messages, 3 passes (30 messages: 7.5 s at 4 Hz,
  3.75 s at 8 Hz). It goes right after the tagged page 33 that answers the
  slot's `Request Control`, **after every accepted `Request Control`** while
  page 1 carries `X_AUTH`, one slot's delivery at a time. The frames name
  no slot: the controller that was just answered takes them, and the tag
  tells it whether they are its own.
- **The controller keeps the highest G** it has unwrapped for that
  pairing (that `K_slot`), in flash, and refuses a set whose G is below it.
  The same G is the root it already holds. A new pairing starts with none.
- **A controller that missed the set** has unwrapped nothing within 40
  messages of its answer. It sends `Request Control` again, at most three
  times, and otherwise uses page 1 unverified.
- **Out of band**, for a listener that is not a controller: a direct
  listener's binding is the maker's business in v1 (section 12.3). It gets
  the root, G and W together ([radiant-security.md](radiant-security.md)
  section 8).
- **Not over BLE** in v1: a BLE client does not need it (section 28.2.1).

#### 28.2.5 Rotation

- **When.** The component draws a new `K_bcast` when it removes **any
  RadiANT slot whose key is not `K_open`** (`Remove Controller`, the undo
  press, the 15 s hold), whether or not that slot was sent the root, and
  at a factory reset. It keeps no record of who was sent it. A full
  rotation also follows a wrap of `E`. A pending slot freed unconfirmed
  (section 28.1.6) is not a removal: it was never sent the root, and the
  root is not rotated.
- **One flash record.** The slot's removal, G + 1, the new root and `E` =
  0 are written as one record, so no restart can leave a removed slot with
  the current root, two roots under one G, or an old `E` under a new root.
  **G survives a factory reset**, so a generation is never reused for a
  component, and one (`K_slot`, G) never wraps two roots.
- **A failed write changes nothing.** The slot stays, `Remove Controller`
  ends *failed* (reason 7), and the undo press and the 15 s hold show
  *failed* (guideline section 5.5). Page 1 fails closed (section 28.2.4).
- **Who gets the new root.** Each remaining slot that may hold it, at its
  next accepted `Request Control` (section 28.2.4). A controller that hears
  subpage 3's generation differ from its own root's sends `Request Control`
  at its next exchange, and for that cause at most once per 256 message
  periods.
- **A removed controller** holds the old root, and is never sent the new
  one. From the rotation on it can neither verify nor forge for a receiver
  that holds the new root, or that obeys rule 3 of section 28.2.7.
- **What a stale holder sees**: subpage 3's generation is not its own,
  every 256 messages. By rule 3 of section 28.2.7 it gives no verified
  verdict until it is re-keyed, and reports page 1 unverified. A slot holder asks for the new
  root; an out-of-band holder waits for its maker's app.

#### 28.2.6 The tag and the rotation of pages

- A **window** is W consecutive message indices, starting at a multiple of
  W. Only page 1 is absorbed: a message of another page is a hole, and
  costs that window and the one before it, as a clear slot does under stock
  `X_AUTH`.
- `tag = trunc_8W(CMAC(K_p1, nonce_block || p_0[0..6] || ... || p_W-1[0..6]))`,
  where `nonce_block` is the stock block of
  [radiant-security.md](radiant-security.md) section 3.3 with the window's
  first index in it: epoch field the index's bits 16-23, counter field its
  low 16 bits, the on-air device number, domain `0x02`. Below 2^16 it is
  exactly the stock spread tag with epoch 0. The key carries the root and
  `E`.
- **Byte 7 of page 1** in message *m* is byte *m* mod W of the previous
  window's tag, and `0x00` in the first window of a key epoch, as stock.
- **Whole windows for routine pages.** A component sends its routine pages
  (extended state, discovery, pages 52-57, 80-82) in whole windows: W
  consecutive messages of other pages, starting at a window boundary. A
  page that must go out at once (page 33 after a change, page 34, page 60)
  may break a window.
- **Stale-session answers take a whole clear window.** The answer and
  page 48 fill one window together, at most one window in any 4W messages
  (section 14.1). A stranger sending keyless page 32 frames with a wrong
  session byte cannot crowd page 1 out.
- **W** is fixed with the root and **4 is the recommended value** (ruling
  9): a 32-bit tag, for a listener that acts on what it hears. W = 2 gives
  about 9 hours per expected forged window at 4 Hz
  ([radiant-security.md](radiant-security.md) section 7.5), enough for a
  display. W = 8 is allowed.

#### 28.2.7 The receiver

A keyed receiver keeps, per component: the root, its full G and its W; a
**floor**, the highest (`E`, index) it has raised under that root (rule 7);
an **anchor** (an `E`, an index and the time of a message with it), or
none; up to 4 tentative anchors; and the time of the last generation
mismatch it heard. It keeps the floor's `E` in flash where it can.

1. **The index of a message** is the anchor's index plus the message
   periods between the two, rounded to the nearest. On the standby grid,
   a receiver at 8190 counts hears one frame a period; one at 273 counts
   counts 30 slots a period, starting at a slot where the rotation moved
   on.
2. **One copy per period.** The receiver absorbs the first copy of page 1
   it hears in a period. The window's verdict covers only copies equal to
   it. Two different copies of page 1 in one period make that window
   unverified.
3. **The generation.** Once the receiver hears any subpage 3 whose
   generation is not the low 8 bits of its root's G, it gives **no
   verified verdict** until the suspension ends. A **slot holder** (a slot
   that may be sent the root, so not one keyed by `K_open`) ends it only
   with a root set of its own G that answers a `Request Control` sent
   after the mismatch (section 28.2.4); it has no timeout, since the holder
   can always ask. Any other receiver, a **listener with no slot**
   included, ends it 1024 message periods
   after the last such subpage 3 it heard, or by being re-keyed. After a
   real rotation the component shows the new generation every 256
   messages, a pairing window included (section 28.1.1), so a listener
   that keeps hearing it stays suspended until it is re-keyed.
4. **Never below the floor.** A window whose `E` is below the floor's, or
   whose start index is at or below the floor's under the same `E`, is
   never judged verified.
5. **With no anchor.** A slot holder takes its anchor only from a tagged
   subpage 3 that answers a Query it sent within the last 4 message
   periods. A listener with no slot keeps up to **4 tentative anchors**,
   each from a clear subpage 3 above the floor whose `E` is at most 4096
   above the floor's (any `E` with no floor yet; ruling 13). A fifth replaces the
   oldest, and each is dropped 16W messages after it was heard unless a
   window verifies under it. The first one a window verifies under becomes
   the anchor, and the others are dropped. Data stays unverified until
   then.
6. **With an anchor.** A clear subpage 3 under the same `E` either agrees
   with the estimate within 2 message periods, and changes nothing, or is
   ignored. A clear subpage 3 with a higher `E`, at most 4096 above the
   floor's, becomes a tentative anchor (rule 5) for a listener with no
   slot; the anchor moves to it when a window verifies under it. A slot
   holder moves to a higher `E` only from a tagged subpage 3 (rule 5).
   A listener with no slot that missed more than 4096 key epochs is
   re-keyed by its maker's app.
7. **Slew and the floor.** A verified window moves the anchor by at most a
   sixteenth of a period (the stock rule,
   [radiant-security.md](radiant-security.md) section 3.1). The floor is
   raised, to the later window, only when the next window judged under
   the same anchor also verifies: two in a row, so one lucky forgery under
   a forged anchor cannot lift it.
8. **Judging.** A window is judged first under the anchor, if there is
   one; a verified judgement there is not charged to the judgement budget
   (section 28.2), a failed one is. Then, if the budget allows, it is
   judged under one tentative anchor, the candidates taken in turn from
   window to window. Every failed judgement is charged as stock: one per W
   periods after one spare. So a forger still gets about one charged guess
   per window, one chance in 2^8W (2^-32 at W = 4) of a verified forged
   window, whatever the number of candidates; it needs one such window to
   have a forged anchor adopted, and two in a row under it to raise the
   floor. Once the anchor's judgement has failed in a window, the anchor
   takes its turn with the candidates from then on, still one charged
   judgement per window, so a stale anchor (after the component's power
   cycle starts a new key epoch) cannot starve the new epoch's candidate.
9. **Anchor life.** After **1200 message periods** without a verified
   window (300 s at 4 Hz, 150 s at 8 Hz) the anchor is dropped, and rule 5
   applies again; the floor stays. Two clocks within 100 ppm each drift at
   most 200 ppm apart: 0.24 of a period in 1200, under the half period
   that rounding allows.
10. **The declaration.** A keyed receiver that reads the declaration bit
   off, or hears no subpage 3, gives no verdict: page 1 is unverified.
11. **A receiver without the key** reads page 1 as the telemetry it is and
    ignores byte 7. Every receiver ignores page 1 byte 7 unless it holds
    the key.
12. **Delivery** is stock: data at once, marked unverified, and the verdict
    W to 2W-1 messages later. A direct listener that verifies uses only
    verified values (section 12.3).

#### 28.2.8 Threat model and accepted limits

What it protects against:

- **A forged page 1** from anyone without the current `K_bcast`: at W = 4
  one chance in 2^32 per window, with the stock judgement budget.
- **A replayed page 1**, from this key epoch or an earlier one, to a
  receiver that has verified a later window (the floor).
- **A removed controller**, from the rotation on, against every holder of
  the new root and every holder that obeys rule 3 (but see limit 3).
- **A forged subpage 3**: it can suspend verdicts, of a listener with no
  slot for 1024 periods after the last one, of a slot holder until its
  next root set (rule 3), and offer tentative anchors. It cannot move a
  verifying anchor or lower the floor. A forged anchor is adopted only
  under a forged window, and raises the floor only under two forged
  windows in a row (one chance in 2^64 at W = 4, rule 8), and then by at
  most 4096 epochs.
- **A downgrade of W or a rollback of G**: both come with the root, under
  its MAC, bound to the `Request Control` it answers; a controller refuses
  a G below its own for that pairing.

Accepted limits:

1. **Any holder of the current `K_bcast` can forge page 1.** It is a group
   key: every confirmed RadiANT controller and every out-of-band holder
   has it. Such a holder can also walk a victim's flash-kept floor up, by
   up to 4096 epochs at a time, past the genuine stream, which then stays
   unverified for that victim until the next rotation.
2. **A listener with no slot can be time-shifted.** With no anchor (just
   keyed, restarted, or 1200 periods without a verified window) it accepts
   any recording above its floor as current, however old. A listener that
   cannot keep its floor in flash loses even that across a restart. A slot
   holder can be shifted by at most 4 message periods: it anchors only on
   a tagged subpage 3 it asked for within the last 4, so an attacker can
   only delay the genuine answer. A listener with no slot that missed more
   than 4096 key epochs cannot re-anchor until its maker's app re-keys it.
3. **An out-of-band holder that has not been re-keyed stays forgeable by a
   removed controller** if it ignores rule 3, and stays unverified if it
   obeys it, until its maker's app gives it the new root. Its suspension
   lapses after 1024 periods without a subpage 3 heard, by absence (out of
   hearing for 256 s at 4 Hz), by loss of those frames, or by a removed
   controller jamming them; it then verifies under the old root again, and
   the removed controller can forge to it.
4. **The generation on the air is 8 bits.** A holder that misses 256
   rotations in a row sees its own generation again, and is open to a
   controller removed 256 rotations earlier.
5. **Data is delivered before its verdict.** A listener that acts on page 1
   waits W to 2W-1 messages for it.
6. **Denial is cheap.** Jamming, injected frames and a forged subpage 3 can
   keep windows from verifying (one forged generation mismatch: 1024
   periods, 256 s at 4 Hz, for a listener with no slot; until its next
   root set for a slot holder), and one differing page 61 frame ends a pairing
   window. None of them can make a forged window verify.
7. **Pairing is unauthenticated** apart from physical presence: one window,
   one set per collection, the key-id check, proximity and lowered power.
   A man in the middle inside the window, close enough to win, gets a slot
   and the root. There is no fingerprint, because a remote has no screen.
8. **No confidentiality.** Page 1 stays public, as all telemetry is.
9. **Holders between a rotation and their next `Request Control`** see
   page 1 unverified, unless they have not yet heard the new generation:
   up to 256 message periods after a rotation they missed, while their
   anchor is still alive, a removed controller's forgery verifies.

### 28.3 A remote's settings

**What an app configures about a remote** is held by the component, not by
the remote: the input map (common parameter 9), the resolved assignments
(parameter 10), the role (`Set Controller Role`), removal (`Remove
Controller`) and teaching (`Teach`). The remote sends its control
description itself (section 16.4). What remains on the remote (its light,
its sleep, which action pairs it, its firmware) is the maker's. Shimano's
wireless shifters work the same way: the app customises them through the
derailleur, and the shifter has no Bluetooth.

**No app command reaches a remote in v1** (ruling 10). The app configures
a remote's behaviour on the component, over the app's own link. A
RadiANT-only remote pairs by the window (section 28.1). `Add Controller`
with transport 0 stays as section 15.1 has it: the app hands the remote
`K_slot` "by its own means", which is a maker's own app reaching its own
remote. A remote that also has BLE can still be added by the app route
when its maker provides one.

**Not taken:**

- *A BLE service on the remote*: a new controller-side service and code
  format, and it cannot reach a RadiANT-only lever.
- *A relay through the component*: a new common mechanism and state per
  slot, to relay settings the component already holds.

### 28.4 Bench blocks

Two on-air checks belong to block B1 of the unified bench sitting. The
images are built in Phase 3, when the pages exist.

**BT-1: finding a window on a busy RF 57** (section 28.1).

- **Boards.** Feather: the component, a gear changer image with the page 60
  rotation, on MPSL with BLE advertising. Pro Micro: the lever, searching as
  in section 28.1.2, with proximity bin 3. L15 and the TI LaunchXL with
  `act_master.py`: six other `0x67` masters with no window, three at 120 Hz
  and three at 4 Hz. One 4 Hz heart-rate simulator as a neighbour. A second
  pair (L15 component, nRF5340 DK lever) for the two-windows arm.
- **Runner.** A new `tools/ec_pair_bench.py`, modelled on
  `archive/spikes/act_latency/tools/act_pairs.py`: it opens the window,
  triggers the pairing action by GPIO, and reads both boards' logs.
- **Arms.** (a) 100 pairings, the lever 0.5 m from the component, the other
  masters 1-3 m away. (b) The same, with a second window open 3 m away at
  the same time. (c) While the window is open, a lever already paired keeps
  pressing (200 presses), and an observer tracks the component.
- **Measure.** Time from the pairing action to the result frame and to
  *joined*. Candidates skipped. Wrong joins. Failures. In (c), presses lost
  and their latency, and observer search events.
- **Pass.** P95 to *joined* ≤ 10 s. 0 wrong joins. ≥ 98 % succeed in (a)
  and (b). In (c), 0 presses lost, latency within the room's spread of the
  same image with no window, and no observer search event.

**BT-3: how much of page 1 verifies** (section 28.2).

- **Boards.** Feather: the component with page 1 `X_AUTH`, W = 2 and W = 4,
  awake and in standby, on MPSL with a busy BLE link. L15: an observer at
  8190 counts that logs every raw frame with its time. Pro Micro: an
  injector that sends forged page 1 frames on the same channel ID.
- **Runner.** A new `tools/ec_xauth_bench.py` that verifies the logged
  frames offline with `tools/radiant_crypto.py`, by the receiver rules of
  section 28.2.7. No dongle firmware is needed.
- **Measure.** The share of page 1 messages in verified windows. Forged
  frames judged verified. Detection latency. Resynchronisation after a 30
  minute sleep.
- **Pass.** ≥ 90 % verified at W = 4 awake and in standby, with BLE busy.
  0 forged frames verified. Locked again within one subpage 3 interval of
  waking.
