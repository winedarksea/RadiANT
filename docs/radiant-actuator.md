# The Equipment Component Service: common model, Dropper Seatpost V2 (`0x73`) and Suspension V2 (`0x74`)

**Status (2026-12-18): Phase 1a, v1 bytes frozen for owner review.**
Nothing here is built. Part 1 (sections 1-5) states the requirements, the
terms and the mandatory core. Part 2 (sections 6-10, Phase 0C) states
procedures, the command lifecycle, authority, failure behaviour and the
security of both radios. **Part 3 (sections 11-27, Phase 1) freezes the v1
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
| Page 32, command: 3-packet burst, 13-byte trailer (slot, counter, 64-bit tag) | 24 | section 14.1 |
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
| Dropper (kind 1, `0x73`): pages 1-3, declaration 16, `RELEASE`, Seatpost Data | | section 24 |
| Suspension (kind 2, `0x74`): pages 1-3, declaration 16, Suspension Data | | section 25 |
| Brake (kind 3, `0x63`) | | [radiant-future-components.md](radiant-future-components.md) 3.6, 3.10, 3.12 |
| Aero element (kind 4, `0x64`) | | that document, 4.3, 4.8, 4.11 |
| Tire actuator (kind 5, `0x65`) | | that document, 5.5, 5.10, 5.14 |
| Fan (kind 8, `0x62`) | | that document, 12.4, 12.8 |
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
  session id is on page 48, which a component sends at least every 128th
  message, in its first message after waking, and in the message after
  every *rejected: stale session* (section 13.3). A remote keeps the last
  id it saw and uses it for its first command. A RadiANT command names the
  low byte of the session id it was made for (section 14.1). If that byte
  is not the current session's, the component answers *rejected: stale
  session* without checking the tag, and sends page 48 next, so the resend
  costs one more exchange. The `ri` frame has no room for the byte: there a
  stale command fails its tag like a forged one, and the remote reads page
  48 before it tries again (section 14.4). Phase 0B measured the cold-start
  case.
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
| 7 | Blocked | yes | Valid, but the mode or authority forbids it now (inhibit, transport, rider override) |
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
| Accepted (or already Completed for an instant command) | `0x01` Success, then the procedure id |
| Rejected: unknown opcode | `0x02` Op Code Not Supported |
| Rejected: bad parameter, out of range | `0x03` Invalid Parameter |
| Rejected: stale session, Blocked, Expired | `0x04` Operation Failed, then the state and the reason (section 15.3) |
| Rejected: not permitted by role or authority | `0x05` Control Not Permitted |

No profile result codes are defined: every refusal is a base code followed
by the lifecycle state and the reason byte (section 15.3).

Every later state is an `Equipment Component Status` notification carrying the
procedure id, the state and the reason (the FTMS Fitness Machine Status
pattern).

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
(slot 1 byte, counter 4 bytes, tag 8 bytes) does not fit one 8-byte page.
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
| 1 | A command is always a **3-packet burst** (24 bytes). A tagged response is a **2-packet burst**. A 2-packet command would leave 2 bytes beside the page byte and the 13-byte trailer, too few for any command | 14.1, 14.3 |
| 2 | A command body is **at most 8 bytes** (opcode and 7 parameter bytes) on both radios, so every opcode travels on both. The one exception is *Add Controller*, which carries a key and exists on BLE only | 15.1 |
| 3 | The maximum age is a **4-bit code** (10 ms x 2^(n-1), 0 = the component's default); the age so far is a uint8 in 10 ms. A controller does not retransmit a command whose age would pass 2.52 s. A BLE command always takes the default maximum age (common parameter 6) | 14.1 |
| 4 | A burst names the **low byte of the session id** it was made for. A mismatch is answered *rejected: stale session* in the broadcast form of page 33, untagged and without a tag check, and page 48 follows. An `ri` frame has no room for it, so there a stale command is a bad tag | 6, 14.1, 14.4 |
| 5 | Page 48 (which holds the session id) goes out **at least every 128 messages**, not 64. Discovery keeps one message in 64, the budget strength already plans with, and page 48 takes every second discovery slot | 13.3 |
| 6 | The `ri` tag is **32 bits**, as ruled on 2026-12-15 (actuator plan ruling 28) and as section 10.1 already said. The 2026-12-18 brief for this phase mentioned 40 bits; the owner should confirm 32 | 14.4 |
| 7 | The `ri` age is a **4-bit code in 100 ms steps**, rounded up, 15 = 1.5 s or more. For *pressed* and *held* it is the message's own age; for *released* it is the age of its press | 14.4 |
| 8 | The `ri` form is **page 35**. Any RadiANT controller whose role may send *Input* may send it, `ri` or not | 14.4 |
| 9 | A tagged response is **any 8-byte page followed by a tag packet**. The tag binds slot, session, the procedure's full counter and the page bytes. A controller ignores a non-terminal state that arrives after a terminal one for the same procedure, so a replayed earlier state cannot mislead it | 14.3 |
| 10 | **Every kind's primary state page is page 1**, the suspension's too (the first draft had 16). State pages are 1-15; 16-31 are reserved for every kind. No old ANT+ page number is kept | 13.2 |
| 11 | Page 84 (ANT+ subfield data) is not used | 13.2 |
| 12 | **Opcode ranges**: common `0x00`-`0x0F` and `0x20`-`0x2F`; **`0x10`-`0x1F` and `0x30`-`0x3F` are local to each kind**, so every kind numbers its own commands from `0x10` and the same number means different commands on different kinds (the kind byte of page 48 and Feature says which). `0x80` is the Control Point's response opcode and is never a command. No strength or gear changer opcode moved | 15.1 |
| 13 | **Motion verbs shared by several kinds are common opcodes**: `MOVE_TO(%)`, `SET_POSITION(id)`, `STEP(n)`, `TOGGLE`, `HOLD`, `STOP`, `CANCEL`. The dropper's `EXTEND_FULL` and `RETRACT_FULL` are `SET_POSITION(extended)` and `SET_POSITION(lowered)`; `MOVE_BY` is `STEP`; the fan's `SET_SPEED` is `MOVE_TO`. The gear changer keeps its own `SHIFT` and `TOGGLE` (kind opcodes `0x10`, `0x12`), as Phase 1b froze them | 15.1 |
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
| 24 | **The press id is 8 bits** on a burst and on BLE, wrapping; a press id is *new* when it is 1-127 ahead of the newest accepted for that slot and control ([radiant-shifting.md](radiant-shifting.md) section 5.4). An `ri` frame carries its low 2 bits, extended against that newest id (section 16.2) | 16.2 |
| 25 | **Parameter ids, declaration ids and event codes are common in 1-15 and the kind's from 16**, so two kinds use the same numbers for different things, as they do for opcodes `0x10`-`0x1F`. A parameter id is one byte. Reason codes are the exception: common 0-63, the kind's from 64, because the common table is already 32 long | 15.1, 15.5, 17, 19, 21 |
| 26 | A parameter value is **at most 5 bytes**. A list parameter takes an index. A descriptor's names are UTF-8 in 4-byte chunks, at most 16 bytes | 19 |
| 27 | **Channels.** Dropper and suspension use the gear changer's grid (273 counts awake, every 30th slot in standby, so observers open at 8190). Brake, aero and tire run at 4096 (8 Hz), the fan at 8192 (4 Hz). RF channel 57 (2457 MHz), transmission type `0x05` | 13.1 |
| 28 | Each kind's **BLE Data** characteristic carries its page fields without SEQ: the mandatory groups always, the optional ones behind flag bits in page order, and the characteristic grows only at its end | 23.2 |
| 29 | Common feature bits 9-15 stay reserved. The command set already says whether *Input* is accepted | 18.3 |
| 30 | The **command set** is three 16-bit bitmaps: `0x00`-`0x0F`, `0x10`-`0x1F` (the kind's) and `0x20`-`0x2F`. The kind's second range `0x30`-`0x3F` is reserved in v1 and has no bitmap yet | 18.2 |
| 31 | The communication-loss time T on page 49 is a uint16 in 1 s | 18.2 |
| 32 | A RadiANT controller's **fixed identity** (so that pairing it again replaces its slot) is a 32-bit value in record 7 of *Describe Controller*. A BLE controller's is its identity address | 16.4 |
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
| 45 | **Teach by buttons** has one grammar (section 16.6): open, choose, press, confirm, at most 30 s, no motion while it runs. Its result is an ordinary input map entry | 16.6 |
| 47 | **A scalar parameter has no index byte** in `Set Parameter` and `Get Parameter` (opcode, id, value), as Phase 1b's vectors write them; a list parameter puts its index after the id | 15.1, 19 |
| 46 | Strength's *set in progress* is strength's kind reason 64, a refinement of *blocked: busy* | 15.5 |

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
  Verifying the source is optional. The binding (which sensor, which key)
  is a manufacturer matter in v1.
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
   uint16 at `0xFFFC`, a sint16 at `0x8003` and `0x7FFF`, meaning "this
   value or more".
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
  `X_AUTH` the byte is `0xFF`.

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
unknown (7 in a 3-bit field). A kind lists the modes it uses.
`SET_MODE` takes the same values.

### 12.8 Last procedure, page 33 and the completion basis

- **Last procedure**, one byte on a primary page: bits 0-3 the lifecycle
  state (15 = none since boot), bits 4-7 the controller slot (15 = none). A
  page with no byte to spare carries the state alone in 4 bits.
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
  configured member ends *failed: member missing*.
- **A coordinator may be hosted in a component** (a primary gear changer):
  it holds a *bike coordinator* slot on each other member, exactly as the
  dongle's coordinator does, and forwards with the command reason
  *forwarded rider input* (section 12.7).

### 12.11 A kind with no command behind its report

A kind may report without being commanded (the brake): **best effort**,
with a declared refresh interval and a change age on its primary page, and
no latency target. Such a kind has **no Motion class**: its command set
holds Query, Configuration and Service only, and its latency class on page
49 is *no command class*.

### 12.12 The lock

The **lock is an inhibit independent of the mode**: a locked component
keeps its mode and resumes it when unlocked, and nothing moves it while
locked, except the one motion to its lock position. `LOCK` is a Mode
command; `UNLOCK` is a Configuration command, refused unless the activity
state is *stationary*. **The lock persists across power loss** (NVM) and
**beats the commanded fallback**: a locked component holds through
communication loss, a lost input and low battery. A kind declares whether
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
  take the last of that room.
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
| 1 Dropper | `0x73` | 273 awake; every 30th slot (8190) in standby | The gear changer's grid ([radiant-shifting.md](radiant-shifting.md) section 5.1): awake after an accepted input for the time in its declaration 17. Observers open at 8190 |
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
at the standby rate (guideline section 5.4).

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
| 36-47 | Reserved | | | |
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
| 60-69 | Reserved | | | |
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
  the rest.
- **Discovery takes one message in 64.** Every second discovery message is
  page 48. The others go round page 49 subpages 0, 1 and 2, then the
  page 57 records, then start again. So page 48 goes at least every 128
  messages.
- **Page 48 goes in the first message after waking**, after a new session
  id, and in the message after every *rejected: stale session*.
- **Page 33.** After a change of a procedure's state, the component sends
  the tagged form (section 14.3) to that procedure's controller in its next
  message, and the broadcast form in at least two of the four messages
  after it. A RadiANT controller's procedure gets both; a BLE controller's
  gets the broadcast form only.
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
     broadcast form of page 33 (the slot and the counter's low 16 bits) and
     sends page 48 in its next message. It does not check the tag, and it
     does not count the frame as a bad tag. A controller acts on an
     untagged stale-session answer only by reading page 48 and resending
     under the id it shows.
  4. The verification rate cap: at most 200 frames per second per
     component are verified. A frame over the cap is dropped and counted.
  5. The tag. A bad tag is dropped and counted, per slot and in total
     (section 10.1).
  6. The counter. A counter among the last 4 accepted from the slot is a
     **repeat**: the component answers with that procedure's current
     result, tagged, and runs nothing. A counter at or below the last
     accepted, and not among those 4, is dropped silently as a replay. A
     higher one starts a new procedure.
  7. The age. A command whose age so far already exceeds its maximum age
     ends *expired*.
- Then the lifecycle of section 7 applies, and the opcode's own checks.

### 14.2 The tag

Section 10.1 is normative for the keys and `B0`. The construction, with the
existing primitives of `radiant_sec` (AES-128 CMAC, and the SP 800-108
counter-mode KDF `radiant_sec_kdf()`):

| Item | Value |
|---|---|
| `K_slot` | 16 bytes per slot, in NVM on both sides. From the pairing exchange: `CMAC_PRK("RADIANT-act-slot\0" \|\| PK_lo \|\| PK_hi)`, PRK = `CMAC(0^128, DH)` as `radiant_sec_pair` already does; or from the app route (section 15.1, *Add Controller*) |
| `K_open` | `CMAC(0^128, "RADIANT-act-open")`, the 16 ASCII bytes, no terminator: `2d6e3cf0c5e8b7f02f0a03f3a0d0ce71` (vector `kdf-open-key`) |
| Key id | Bytes 0-3 of `CMAC(K_slot, "id")`, the 2 ASCII bytes, as a uint32 LE (page 52) |
| `K_sess` | `radiant_sec_kdf(K_slot, "act", session_id, devnum)`: the KDF block `0x01 \|\| "act" \|\| 0x00 \|\| session_id[4 LE] \|\| devnum[2 LE] \|\| 0x00 0x80` |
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

**Any page may be tagged the same way.** The answer to a Query, Get
Parameter or Get Parameter Descriptor command is the answered page
(50, 51, 52, 53, ...) followed by its tag packet, under the counter of the
command that asked for it.

### 14.4 Page 35: *Input*, one frame

The one-frame form of an *Input* command (section 16), for a remote that
answers one beacon (`ri`) and for any controller that prefers it. Any
RadiANT controller whose role may send *Input* may send it. On the air it
is one 8-byte frame in a beacon's reply slot.

| Byte | Field |
|---|---|
| 0 | 35 |
| 1 | Bits 0-3 control id (0-15). Bits 4-5 action: 0 released, 1 pressed, 2 held, 3 reserved. Bits 6-7 bits 0-1 of the press id |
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
  first id 1-4 ahead of P with those 2 bits; *held* and *released* take the
  press open on that control when its 2 bits match, and otherwise (a
  *released* whose press was lost) the first id 1-4 ahead of P. A remote
  using this form keeps at most 3 presses of one control unanswered; one
  that has more uses page 32.
- **The function** is the one the remote's control description gave for
  that control (section 16.4).
- **The maximum age** is the component's own for an input: the larger of
  1 s and four standby beacon intervals (the kind's declaration 17).
- **No session byte.** A frame made for an old session fails its tag and is
  dropped and counted like a forged one. A remote with no answer reads
  page 48 before it tries again.
- **The answer** is the tagged page 33 in the component's next message.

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
| `0x23` | Add Controller | Controllers. **BLE only** (it carries a key) | 0 role (section 15.6). 1 transport: 0 RadiANT, 1 BLE. RadiANT: 2-17 `K_slot`. BLE: 2 address type, 3-8 identity address, 9-24 LE Secure Connections OOB confirmation, 25-40 OOB random. Written with a GATT long write when longer than the ATT MTU allows. The response adds the slot, uint8 |
| `0x24` | Remove Controller | Controllers | 0 slot. A BLE slot's bond is deleted |
| `0x25` | Set Controller Role | Controllers | 0 slot. 1 role |
| `0x26` | Open Pairing Window | Controllers | 0 window: 0 remote, 1 app |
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
| `0x04` Operation Failed | Expired; Blocked (any reason); Rejected: 1 stale session (a write before `Request Control` in this session), 28 controllers full |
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
