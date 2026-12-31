# Dual-radio profiles: a design guideline

**Scope, first.** This guideline covers only the profiles **RadiANT defines
itself** that also need a Bluetooth LE twin: Dropper Seatpost V2 (`0x73`) and
Suspension V2 (`0x74`) now; an aerodynamics sensor later; the future
component kinds Brake, Active Aero and Tire Pressure Actuator
([radiant-future-components.md](radiant-future-components.md));
the Strength kind, which grew out of a planned rep counter
([radiant-strength.md](radiant-strength.md)); and the Gear Changer
kind, for controlled shifting ([radiant-shifting.md](radiant-shifting.md)). The ANT+ Shifting profile `0x22` is a report for displays and is
not in scope: it stays as published, beside that kind.
It does **not** cover profiles that already have an established, separately
designed ANT+ and BLE specification:

| ANT+ profile | BLE service |
|---|---|
| Heart Rate `0x78` | Heart Rate Service |
| Bicycle Power `0x0B` | Cycling Power Service |
| Speed and Cadence `0x79`-`0x7B` | Cycling Speed and Cadence Service |
| Fitness Equipment (FE-C) `0x11` | Fitness Machine Service |
| Stride-based Speed and Distance `0x7C` | Running Speed and Cadence Service |
| Weight Scale `0x77` | Weight Scale Service |
| Tire Pressure `0x30` | TPMS Service `0x1860` |

Each of those follows its own documents: the ANT+ specification by default,
and on BLE the practice of deployed devices where it differs from the
specification text. They are never realigned to this guideline, and their
ANT+ and BLE designs are right to differ.

**An established profile comes first.** A machine or sensor that one of these
profiles defines uses that profile. A RadiANT-defined profile is only for what
none of them can carry. For fitness equipment that means FTMS and FE-C for
treadmills, cross trainers, climbers, rowers and indoor bikes, and the
Strength kind for reps, sets and resistance loads, which FTMS cannot express
([radiant-strength.md](radiant-strength.md) section 1.1). A device that does
both uses both.

This is a **guideline, not an ADR**. It is the pattern our own dual-radio
profiles follow. Each profile's own specification is the normative document
(for `0x73`/`0x74`: [radiant-actuator.md](radiant-actuator.md), and the
page tables in [device-profiles.md](device-profiles.md) sections
3.22 and 3.23). A profile in
scope follows this guideline in full. Where it departs from it, its
specification says where and why.

**Status (2026-12-14).** Part 1 (sections 1-5) is phase 0A of the actuator
work. The security model in section 4 is a default. It is binding for
`0x73`/`0x74` through the actuator specification, whose section 10.4 records
the owner's rulings of 2026-12-14. The complete characteristic patterns, once
planned here as a Part 2, are in
[radiant-actuator.md](radiant-actuator.md) Part 3.

---

## 1. Why two radios

Manufacturers need BLE because phones only speak BLE. RadiANT gives a bike
what BLE does not: many sensors heard by many receivers at once, without
connections, on coin cells. A profile in scope is defined on both, and a
product ships with either or both. A controller uses whichever radio it has,
and in a product with both, one state machine serves them. That is the
pattern the existing dual products already use (one `radiant_sensor_power`
report feeds the `0x0B` master and the CPS snapshot).

**The usual split** (owner, 2026-12-15): **BLE for connections and commands,
RadiANT for sending data out.** A command goes between two parts that know
each other, and a BLE connection does that fastest and for the least radio
time. Data is for whoever is listening, and a RadiANT broadcast costs the
sender the same for one receiver or twenty. This is where a design starts,
not a limit: a part with one radio does both jobs on it, so a RadiANT
component still takes commands (section 5.4), and a BLE one still notifies.

### 1.1 Cost: RadiANT only is the cheaper build

RadiANT has no membership, listing or per-product fee. A product with BLE
needs Bluetooth SIG membership (the basic tier is free) and a qualification
under the seller's own account, which costs
[12,000 USD at the basic tier](https://www.bluetooth.com/fee-schedule/)
(December 2026). Later products of the same company on the same unmodified
design are not charged again. A pre-qualified chip or module saves testing,
not the seller's own qualification.

So where the lowest cost matters most, build the part with RadiANT only and
let a head unit or bridge provide BLE to phones. Radio approvals (FCC, CE)
apply either way. Pre-certified modules can reduce the approvals needed.

**What to expect on a bike** (owner, 2026-12-16). BLE will mostly be in parts
that a rider sets up or reads from a phone, such as a derailleur. Many parts
that no phone needs to reach, such as a lever, will have RadiANT only. So
expect plenty of pairs with BLE at one end only. Those link over RadiANT, which
makes the RadiANT command link an everyday path and not a fallback.

**A note for small makers.** "Bluetooth" and its logo are licensed
trademarks. Keep them out of product names, listings and packaging unless
the product is qualified; "wireless" describes it well enough. The wording
does not change whether a product with BLE needs
[qualification](https://www.bluetooth.com/develop-with-bluetooth/qualify/).

This is a summary, not legal advice.

## 2. Three layers

Every profile in scope is specified in three layers.

1. **Field dictionary (shared).** Each quantity is defined once: name, type,
   unit, resolution, range and three sentinels (*unknown*, *not available*,
   *not supported*). Types and units follow the GATT Specification Supplement
   where it has one, otherwise the Telemetry vocabulary
   ([radiant-telemetry.md](radiant-telemetry.md) section 7). The C and Python
   codecs of both radios call the same field-level encode and decode
   functions.
2. **BLE binding.** One primary GATT service, written the way the Bluetooth
   SIG writes services (section 3).
3. **RadiANT binding.** ANT pages, laid out to match the BLE binding: one
   page per GATT field group, and the control page carries the GATT opcodes
   and result codes.

So a record is **not byte-identical** across the two radios. Each field is
encoded the same way, and the packing differs. Reference vectors exist per
binding. A parity test decodes the page vector and the GATT vector of one
case and requires the same field record from both.

### 2.1 Sentinels

On BLE a field that a device does not support is absent: its flag bit is
clear. A field that is supported but currently has no value carries the
*unknown* sentinel. On RadiANT a page has fixed fields, so all three
sentinels can appear. The dictionary gives one value for each, per type:

| Type | Unknown | Not available | Not supported |
|---|---|---|---|
| uint8 | `0xFF` | `0xFE` | `0xFD` |
| uint16 | `0xFFFF` | `0xFFFE` | `0xFFFD` |
| sint16 | `0x8000` | `0x8001` | `0x8002` |
| uint24 | `0xFFFFFF` | `0xFFFFFE` | `0xFFFFFD` |

*Not available* means the device supports the field but cannot measure it now
(a sensor fault, or still calibrating). Such a field keeps its flag bit set on
BLE, so the flag set never changes with the device's condition.

### 2.2 Byte order and reserved values

Little-endian on both radios, as in GATT and ANT+. A reserved bit is sent as
0 and ignored on receipt. A reserved enumeration value is treated as
*unknown*. An RFU byte is sent as `0xFF` on RadiANT pages (ANT+ convention)
and is absent on BLE.

## 3. The conventions table

| Concern | BLE (the SIG pattern followed) | RadiANT |
|---|---|---|
| Identity, version | Device Information Service | Pages 80, 81 |
| Battery | Battery Service (Battery Level, Battery Level Status) | Page 82 |
| Capabilities | `<Profile> Feature` characteristic (read): feature bits and declarations (latency class, communication-loss behaviour, pairing policy) | Discovery pages (48-49 in the actuator profile), with the same bit layout |
| Live data | `<Component> Data` characteristic (notify): a flags field, then the optional fields it announces. A record too long for one notification is split with a "More Data" bit, as in FTMS | One state page per flag group. The feature bits announce which pages are sent |
| Control | `<Profile> Control Point` (write, indicate): opcode and parameters. The response is opcode `0x80`, the request opcode, a result code and response parameters. Result codes `0x01`-`0x05` are the SIG's base set (below), then profile codes. `Request Control` comes first, as in FTMS | The control page carries the same opcode and parameters, plus a RadiANT authentication trailer. A results page carries the same response |
| Command lifecycle | The Control Point response means *accepted*. Later states (executing, completed, superseded, ...) are `<Profile> Status` notifications, the FTMS Machine Status pattern, carrying the procedure id from the response | The results page is sent at every change. The state page shows the last procedure |
| Allowed ranges | Range characteristics for the main settings (the FTMS "Supported ... Range" pattern). Full descriptors through Control Point opcodes `Get Parameter Descriptor`, `Get Parameter`, `Set Parameter` (the CGM Specific Ops pattern) | Parameter pages, with the same descriptor bytes, split into sub-pages where needed |
| History | Record Access Control Point (RACP, as in Glucose and CGM: report, count, delete, abort; operators all, at least id, range, first, last) and a `<Profile> Event` characteristic | An event page, and a request page (page 70) carrying the same RACP operators |
| Broadcast without a connection | Optional service data in advertising, carrying the component's kind, state flags and position ([radiant-actuator.md](radiant-actuator.md) section 23.8). It carries no measurement, sequence number or MAC | The normal broadcast pages |
| Versioning | An unknown opcode answers *Op Code Not Supported*. Reserved flag bits and RFU fields are ignored | Unknown pages, opcodes and ids are skipped |

**Base result codes** (as in FTMS and CPS):

| Code | Meaning |
|---|---|
| `0x01` | Success |
| `0x02` | Op Code Not Supported |
| `0x03` | Invalid Parameter |
| `0x04` | Operation Failed |
| `0x05` | Control Not Permitted |
| `0x06`-`0x7F` | Profile result codes |
| `0x80`-`0xFF` | Reserved for future use; `0xF0`-`0xFF` manufacturer |

The base codes are the ones apps already handle. A profile result code always
refines one of them, and the specification names which. A controller that
does not know a profile code treats it as *Operation Failed*.

**Attribute security on BLE** (SIG practice, as in CPS and FTMS): Feature,
Data, Status, Event and the range characteristics are readable and
notifiable without encryption. Control Point and RACP writes, and the CCCDs of
Control Point and RACP, need an encrypted link (section 4.1). A profile may
ask for more, never for less.

## 4. Security model (default)

Each radio uses the mechanism its own ecosystem expects, and **one controller
table** governs both. Telemetry stays readable by anyone, on both radios.

### 4.1 BLE: what the SIG would require

- **LE Secure Connections bonding.** Legacy pairing is refused.
- Control Point, parameter writes and RACP need an encrypted link: security
  mode 1 level 2 at least, and level 4 where the device can pair with
  numeric comparison, passkey or out-of-band data.
- Pairing happens only inside the physical-action window that the existing
  `radiant_ble_pairing` layer opens (a button press or the power-up window).
  With an **open-pairing** device, Just Works is accepted at any time, and
  the new controller gets the role the manufacturer declared as the default.
- The bond is the controller's credential. Link encryption gives integrity
  and replay protection, so BLE carries **no application-layer tag**.

### 4.2 RadiANT: a tag on every command

RadiANT has no link security, so each command carries a 64-bit AES-CMAC tag.
It is computed over a domain label, the device type and number, the device
session id, the controller slot, a counter, the direction and the body. The
key comes from an X25519 exchange inside the same physical-action window.
For open pairing it comes from the published key, so "authentication"
there proves only that the command is fresh and well formed, which is what
open pairing means. A bad tag is counted and dropped under a
verification-rate cap. There is **no lockout**: the node-wide backoff of
`radiant_profile_command.c` is not used, because it would let one forger
deafen a component to its own rider. The exact construction is specified in
Phase 0C.

### 4.3 One controller table

The device keeps slots of {transport, identity, role}. The identity is the BLE
identity address (with the IRK) or the RadiANT key id. There is one role and
permission table, one authority model, and `Request Control` on both radios.
Removing a slot from either radio's configuration role revokes that controller
only. Removing a BLE slot also deletes its bond.

**The group-key invariant.** RadiANT security keeps zero per-receiver state
on a sensor: "no design step may quietly regress this to pairwise. If a
proposal needs per-receiver state on the sensor, it is a different protocol"
([radiant-security.md](radiant-security.md) section 8). The controller table
is per-controller state, so it takes that clause openly rather than quietly.
The broadcast is untouched: anyone may hear
a component's state pages, any keyholder may decrypt them if `X_CONF` is on,
and an observer needs no slot. The controller table is about the **command**
direction, which was never one-to-many. A component that obeys "drop the post"
must know *who* is allowed to say it, and must be able to revoke one remote
without re-keying the rest. FE-C ownership and the Bike Lights controller id
already keep this kind of per-controller state. The table is bounded (a
profile declares its size, 8 by default) and holds controllers, never
listeners. In the words of section 8 it is "a different protocol", and the
actuator specification names it so: the actuator command protocol, beside
`X_AUTH`/`X_CONF`, not a change to them.

### 4.4 Relays

A bridge that relays a command (for example the dongle passing an MQTT
request onto RadiANT) is a controller with its own slot. Authentication is
hop by hop, and the device records the bridge as the source. End-to-end
signed commands over BLE are reserved (an opcode range) and not built.

### 4.5 Broadcast integrity

Optional. On RadiANT it is built: page 1 can carry a tag over the component's
broadcasts ([radiant-actuator.md](radiant-actuator.md) section 28.2). On BLE the
SIG TPMS sequence-number-plus-MAC scheme for advertising is not built.

## 5. Identifiers

### 5.1 UUIDs

All profiles in scope share one **RadiANT base UUID**:

    CCA4xxxx-D02F-4955-9D18-249D5C55801B

Each service and characteristic gets a 16-bit alias `xxxx` in that base. The
place of the alias matches the SIG's own base
(`0000xxxx-0000-1000-8000-00805F9B34FB`), so code that already handles 16-bit
UUIDs can do the same here. Aliases are allocated in
[profile-registry.md](profile-registry.md), next to the device type: one
registry row gives the device type, the service alias and the characteristic
aliases. `scripts/check_profile_registry.py` checks that table (from Phase 1).
Alias `0x0000` is reserved and `0xF000`-`0xFFFF` is for manufacturers.

The base is not used for the provenance service, which keeps its own UUID.
A SIG-assigned 16-bit UUID (needed for compact advertising) is a later
owner question, not a dependency.

### 5.2 Device types

A profile in scope keeps an ANT device type. An ANT+ type may be redefined
as a RadiANT V2 only under the note on ADR 0008 in
[decisions.md](decisions.md): it was never really used in real products, and
its design proved unsuitable. [profile-registry.md](profile-registry.md)
names the reason for each V2 type.

### 5.3 Latency classes

Classes are the same on both radios, measured from the controller's input
to the component's actuator interface:

| Class | P95 | Typical use |
|---|---|---|
| A | 20 ms | Dropper release from a bar remote |
| B | 50 ms | Suspension lockout from a bar remote |
| C | 150 ms | Mode change from a head unit |
| D | 1 s | Configuration from a phone |

A phone connection (iOS minimum interval 15 ms, plus the phone's own
scheduling) is expected to reach only class C or D. Class A needs a dedicated
remote on whichever link the Phase 0B transport experiment selects. A
dual device must hold its declared class with the other radio busy.
The 1 s connection-interval floor that dual products apply
(`RADIANT_BLE_CONN_MIN_INTERVAL_UNITS`) does not apply to a class A or B link.
The interval is set **per kind, by its latency class** (owner ruling
2026-12-19):

| Kinds | Interval the component asks for (PPCP) | Peripheral latency it asks for | Floor |
|---|---|---|---|
| Gear changer, dropper, suspension (class A or B, 120 Hz RadiANT master) | 15 ms | 3 with RadiANT on the MPSL gate (owner ruling 2026-12-20), else 0 | None: the central's choice, down to 7.5 ms; a BLE remote keeps the peripheral latency it asks for |
| Aero element (class A or B) | 15 ms | 0 | As above |
| Tire, fan, strength, brake summary | 1 s | 0 | 1 s: a central's request below it, with peripheral latency or with a short timeout is rewritten to 1 s, latency 0 (`RADIANT_BLE_CONN_POLICY`) |

`apps/equipment` takes both from the kind
(`CONFIG_EQUIPMENT_BLE_CONN_INTERVAL_UNITS`, its default from
`EQUIPMENT_BLE_FAST_LINK`); a maker may raise the short interval to save
battery.
On the MPSL gate the example overlays (`apps/equipment/dual.conf`,
`apps/dongle_thread/ecomp.conf`) turn on grant extension for multi-packet
bursts (`CONFIG_RADIANT_GATE_MPSL_EXTEND`), and the standby-grid kinds
(gear changer, dropper, suspension: 273 counts, about 8.3 ms awake) the
adaptive transmit lead (`CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD`). Both are
on pending bench B0 (owner ruling 21, 2026-12-19) and come back out if B0
finds issues; the library defaults stay off. The same kinds also request each
slot for its frame alone and grow into the reply window at the grant's start
(`CONFIG_RADIANT_GATE_MPSL_TX_GROW`, implied by `EQUIPMENT_MPSL_FAST_MASTER`):
B0 found the advertiser refusing one 120 Hz slot in nine against the whole
6 ms request.
A connection costs more than the advertiser. Its events are booked an interval
ahead at the same priority as the master's transmit, which is placed about 5 ms
ahead, so each event refuses every transmit whose request (1.4 ms) meets the
time the controller set aside for it. That reservation holds a packet pair at
the link's data length, so the same builds cap the controller at 27-byte PDUs
(`CONFIG_BT_CTLR_DATA_LENGTH_MAX`; the host otherwise raises every link to 69):
at a 15 ms interval, latency 0, a gear changer sends about 97 of its 120 slots
a second instead of 91 (bench 2026-12-20,
[record](evidence/bench/2026-12-20-mpsl-120hz-connected.md)). The rest is the
interval itself: a 30 ms interval, or peripheral latency 1 at 15 ms, gave about
108 a second, and latency 3 about 114 (93 % of the direct image's frames, as
good as an idle link). So the dual-radio builds of those kinds ask for
**peripheral latency 3** at 15 ms (`CONFIG_BT_PERIPHERAL_PREF_LATENCY`, owner
ruling 2026-12-20): the component skips the events it has nothing to send in,
and a skipped event is not booked. Its own notifications and indications still
go at the next event; a central's write waits up to 60 ms (four intervals)
when the component has nothing to send. The aero element, which runs no
120 Hz master, and the single-radio builds keep latency 0.
The latency is in PPCP from the start, and the host asks the central for it
5 s after connecting (`BT_GAP_AUTO_UPDATE_CONN_PARAMS`), not only after
encryption as section 5.4 advises a BLE remote. That advice is for a remote's
long effective interval (seconds): here a skipped stretch is at most 60 ms,
far inside the 4 s supervision timeout and SMP's 30 s, and the link layer
resends anything the component slept through. A central that asks for other
parameters gets them; nothing rewrites them on these kinds.
A class A or B link may also use Bluetooth 6.2 Shorter Connection Intervals
when both ends support them. The declared class must hold without them
([radiant-shifting.md](radiant-shifting.md) section 8).

### 5.4 Mixing controllers and components

**The goal** (owner ruling 2026-12-15): a rider can pair any maker's
controller with any maker's component, and get a fast response and a long
battery life, without having to know how the two are linked.

**The rule: a component accepts every link its radios allow, and requires
none.** A controller picks the one that suits its battery.

**Expect both kinds of controller** (owner, 2026-12-16, revising the earlier
view that BLE would be the common case). BLE is a good link and many makers
will use it. Many others will leave it out to save its fees (section 1.1). So a
component needs a good `ri` link as much as a good BLE one, and neither may
spoil the other: `ri` support may not slow a component's BLE response, shorten
its battery life when no RadiANT remote is paired, or add a mode or a setting.

| Controller's link | How it works | Suits |
|---|---|---|
| RadiANT, receiver-initiated (`ri`) | Closed between presses. On a press it opens, hears one beacon and answers in that beacon's reply slot | A coin-cell remote |
| RadiANT, channel kept open | Tracks the component's beacons and sends in a reply slot | A head unit, or a controller that also shows state |
| BLE connection | A bonded link and the Control Point | A BLE remote, or a phone |

**The BLE remote** writes the same Control Point as a phone, on a connection
it keeps while the bike is in use. With peripheral latency it sleeps through
most connection events and can still send at the next one after a press. Only
the Bluetooth *peripheral* can do that, so the remote is the peripheral and
the component the central, the reverse of a phone link. The bench ran it
that way ([record](evidence/bench/2026-12-15-act-link.md)): P95 10 ms, and
about 24 ms beside a busy phone link
([estimate](evidence/bench/2026-12-16-act-forward.md#connection-event-length)). Phase 1 fixes the roles and how
the two find each other, because two makers must agree on them. A simple
example of this remote is part of the plan (Phase 4).

What the bench adds for such a link:

- **Keep it while the component is in standby**, at a slow interval (250 ms)
  or with connection subrating. A first press is then as fast as over `ri`,
  for far less radio time than scanning for a remote that has disconnected.
- **End it after a period without use, not after each press** (owner ruling
  2026-12-15). A ride has no defined end: riders stop and resume, and nobody
  tells the parts that they are done. The maker sets the time, for example
  20 minutes without an input. Either side may end the link, and neither
  treats that as a fault. Held day and night it would use an estimated tenth
  of the remote's coin cell a year. Any other way to notice that the bike is
  put away, such as a motion sensor, is the maker's own.
- **The next press makes the link again.** The component scans for its
  remotes while the link is closed, and how often it scans sets both its
  sleeping battery use and the wait for that press. On the
  [bench](evidence/bench/2026-12-16-act-forward.md#scanning-more-slowly-for-a-closed-link)
  P95 was 0.5 s with a scan every 0.5 s, and 2 s with one every 2 s, which costs
  about as much as a 4 Hz RadiANT beacon.
- **The scan window is longer than the longest time between two of the remote's
  advertisements, and better than twice as long.** Else a window can pass between them, or with
  one lost packet, and the press waits for the next one. This project's lever sends directed
  advertising at high duty, one at least every 3.75 ms, and its gear changer listens for
  7.5 ms in every 500. The controller ends such advertising after 1.28 s, longer than an input
  lives. Then the lever advertises undirected every 20 ms, which a component finds later:
  most of its 7.5 ms windows pass between two.
- **Scan sparsely beside a fast RadiANT beacon.** A scan takes slots from the
  component's own RadiANT channel. How often it scans in a pairing window is in
  section 5.5.
- **Reserve a short connection event** (2.5 ms) in a component that holds more
  than one link, or a link beside a fast RadiANT beacon. A controller that
  reserves the whole interval makes its links collide for minutes at a time.
- **Connect at peripheral latency 0 and raise it after encryption.** A remote
  that sleeps through events while the link is being encrypted can miss a
  packet and then sleep for seconds. (A component that asks for a few events
  of latency, as the fast kinds do in section 5.3, need not wait.)
- **Listen at every connection event while an answer is awaited.** A remote that
  sleeps on after its write hears the answer up to (latency + 1) x interval later,
  which can be longer than it waits for one. If its controller cannot suspend the latency, keep
  that product well below the wait.

**A component that speaks RadiANT:**

- **must** accept a command in the reply slot of any beacon it sends, from a
  paired controller it has not heard since the last command. That is all `ri`
  asks. On the air the frame is the same as one from a controller that
  tracks the channel, so there is one receive path and no `ri` mode;
- **must not** need `ri`, or any exchange before each press. A controller
  that keeps the channel open, or uses BLE where the component has it, gets
  the same functions, results and role;
- takes a rider input in **one 8-byte frame**, because a reply slot holds
  one. Longer commands, such as parameters, may use more frames, from a
  controller that keeps the channel open;
- declares its latency class for an `ri` press while awake, and its standby
  beacon interval, which sets how long a first press waits;
- beacons at its fast rate only while it is awake and something paired needs
  it: a RadiANT remote, or a group member that takes forwarded inputs over
  RadiANT ([radiant-shifting.md](radiant-shifting.md) section 3.6). With only
  BLE controllers paired it beacons no faster than its telemetry needs, so
  nobody pays for a link they do not use.

**A controller:**

- sends each press on **one** link. Press counters belong to a controller
  slot, so a relative command sent on both radios would act twice;
- that has both radios needs no choice from the rider: with a component that
  also has both it pairs over BLE, the standard default link (section 5.5),
  and it uses the link it paired on.

**What the rider sees.** A part with both radios works with everything, and
that is the recommended build for a part that has BLE at all. A part with one
radio says which on the product. The only pair that cannot work is a
RadiANT-only part with a BLE-only part. With many RadiANT-only parts about, a
component that ships BLE only shuts out many remotes. `ri` is never a
compatibility mark or a setting: every RadiANT component accepts it, so there
is nothing to check.

### 5.5 Pairing a controller with a component

One procedure for every kind, so a rider learns it once and two makers' parts
always meet. An app is never needed for it, and section 5.6 gives a second
route that uses one. The RadiANT message bytes and timers are in
[radiant-actuator.md](radiant-actuator.md) section 28.1 (owner ruling
2026-12-18); the BLE bytes are in its section 23.8.

**What the rider does:**

1. **Hold the component's button for 3 s**, until it shows *pairing open*.
   The window lasts 60 s.
2. **Use the remote's pairing action.** Both show *joined*.
3. For another remote, do both steps again.

| At the component | Effect |
|---|---|
| Hold 3 s | Opens the window for a **remote** |
| Short press while that window is open | Changes it to a window for an **app**, a head unit or a coordinator. In a gear changer that groups by buttons it starts the grouping of the front and the rear instead ([shifting](radiant-shifting.md) section 3.6.1). Another short press closes it |
| Short press while *joined* still shows (10 s) | **Undoes** that pairing: the wrong remote joined |
| Hold 15 s | Removes **every** controller. It shows its own signal from 7 s, and letting go before 15 s cancels |

**The first hold is for a remote, in every kind** (owner ruling 118, 2026-12-23):
levers are paired more often than two gear changers are grouped. A short press is
one of 40 ms to 1 s. It does nothing when no window is open. The reference firmware
builds the hold and both short presses that follow it; it does not build the undo
while *joined* shows.

**The 15 s hold** (owner ruling 114, 2026-12-23; 10 s until ruling 129, 2026-12-24). A component with a button
**should** offer it: without it a rider whose table is full needs an app.

- What the hold started at 3 s ends when the warning starts, at about 7 s.
  Letting go from there on changes nothing. The button wins: what it starts at 3 s
  replaces an open window of the other type. A window of the same type that was open
  before the hold goes on.
- It counts one press from its start. A button that is already down at power-on,
  or that sticks, does nothing until it has been up.
- It is refused, and shows *failed*, where a pairing window is refused: a source
  says that the bike is ridden, or the component moves.
- It removes the slots on both radios, the bonds, and what the component keeps
  about a partner (a gear changer's group). The settings, the calibration, the lock
  and the device number stay, and so do the counters that must never go back
  ([radiant-actuator.md](radiant-actuator.md) section 28.2.5).
- The component then stays as it is. No loss of a controller moves it until one
  is paired and heard again, also after a power cycle (owner ruling 115,
  2026-12-23; [radiant-actuator.md](radiant-actuator.md) section 9). A new
  component, and one whose last controller was removed, do the same (owner
  ruling 121, 2026-12-23). Only a fan still stops after its last one is removed.
- It is all or nothing. When the power goes in the middle, the next start does
  the rest before the component is on the air. When its store refuses then too, the
  component starts with no controller and opens no pairing window until a reset or a
  start has finished it.

A component with no button, or one that is hard to reach, offers another
deliberate physical action and says so in its manual. Being switched on or
getting a new battery is never that action: it would open a window to
whoever is near at every battery change.

**Every remote has a pairing action, and the maker chooses it** (owner ruling
2026-12-15). The manual says what it is:

- **Best: a pairing button, or two buttons held together.** A pairing button sends no
  input. Two buttons send theirs as always, both at once (owner ruling 123,
  2026-12-23). While both are held on, the remote sends *released* for them early, so
  that nothing repeats.
- **Workable on a remote with one button: a long hold of about 15 s**, well
  past any hold a rider uses. The press at its start still acts on whatever
  the remote drives, and the manual says so. The remote sends *released*
  after 3 s at the latest, so a hold that repeats shifts does not run on.

The remote then stays ready for 30 s, and stops.

**The buttons of the reference levers** (owner rulings 119, 123 and 124, 2026-12-23):

| Held | Two or more buttons: two together | One button |
|---|---|---|
| 3 s | Ready to pair | Ready to pair, when it has no pairing. Otherwise only *released* |
| 12 s | That ends, and the light warns. Letting go from here forgets nothing | |
| 15 s | | Ready to pair, when it has a pairing |
| 20 s | Forgets its pairing | |

- **The new pairing replaces the old one, and only once it is complete.** When
  nothing pairs within the 30 s, or it fails, or the lever cannot store the new one,
  the old pairing stays and works. A
  lever with room for several gives the new one an empty place first, and when it is
  full replaces the pairing made longest ago (owner ruling 120).
- **The old component is asked to free its slot after that**, as when the remote is
  told to forget (below).
- One button of several, held alone, never pairs.
- **The 20 s** were 15 s until ruling 124: 3 s of warning were too short to react to.
- **Both presses go at once** (ruling 123), so pairing gives one shift of each button
  first, or a front shift when the two are a chord
  ([shifting](radiant-shifting.md) section 3.5; accepted by owner ruling 122). What the
  gear changer makes of two presses at once is its own (the same section).
- **At most one shift each.** Each button's *released* goes 0.4 s after its press,
  though the rider holds on. A gear changer begins to repeat after 0.5 s
  (its *hold delay*, as it is made), and the 0.1 s between is for the radio. A gear
  changer set to a hold delay of 0.4 s or less may repeat before that.
- Two buttons are held together when they went down less than 1 s apart. When the
  second comes more than 0.4 s after the first, the first is *released* 0.4 s after the
  second, and may have repeated before.
- A button that has been down for 1 s or longer is not part of this: another press
  does not end its hold. Neither does a short tap of another button.

**What the rider sees.** Every component, and every remote with a light,
shows these states apart. With one light of one colour they **should** be:

| State | Light |
|---|---|
| Pairing open, remote | Slow blink, 1 a second |
| Pairing open, app | Double blink, once a second |
| Joined | On for 10 s, the undo period |
| Joined, but no control has a job yet | On for 10 s, then three blinks |
| Failed | Fast blink for 3 s |
| Table full | Four blinks, twice |
| Held for 7 s: let go, or every controller goes | On, with a short gap twice a second |
| Every controller removed | Two long flashes |

A remote with no light relies on the component's. The reference lever shows *pairing
open, remote* while it is ready, then *joined* or *failed* (a full table too), the
warning, and *every controller removed* when it forgot.

**How the parts find each other:**

| | BLE | RadiANT |
|---|---|---|
| Who calls | The remote advertises: connectable, *LE Limited Discoverable*, with service data under one RadiANT UUID | The component shows its window **on its own operating channel**: page 60 joins its rotation while the window is open. There is no separate pairing channel, and the ANT pairing bit stays 0 |
| Who answers | The component scans while its window is open, connects, and starts the pairing. It is the Bluetooth central and the GATT **server** | The remote searches with a wildcard device number and proximity search, skips a component with no window, and answers on page 61 with acknowledged data. The X25519 exchange follows |
| What the call carries | *Ready to pair*, and *also has RadiANT* | *Window open*, for a remote or an app, and *also has BLE* |
| After the pairing | The remote reads the component's service and keeps its handles | Nothing is handed over: the remote keeps the channel ID it found. The result frame names its slot, and its `Request Control` confirms the key |

- **A component with both radios scans for the BLE call 30 ms in every
  300 ms** until it hears one (owner ruling 97, 2026-12-22), then 30 ms in every
  60 ms while it collects calls and connects. A RadiANT remote may be pairing
  in the same window and needs the component's slots. By estimate a 120 Hz
  master keeps 86-89 % of them, and a BLE remote is heard after about 0.7 s on
  average and 2.3 s at worst. With 30 ms in every 60 ms for the whole window,
  the bench master sent only about 32 of its 120 slots a second. The new scan
  has not been measured on the bench yet.
- On RadiANT each window is on its own component's channel, and a remote
  near several open windows meets the nearest first (proximity search). Two
  remotes answering one window fail it, as below.
- **An app window** is an ordinary phone connection: the component
  advertises, and the phone connects and pairs.
- **The role comes from the window, never from what the call says**, because
  anyone can send a call.
- **The remote shows *joined* only when the component has given it a slot**
  and answered its `Request Control`. A link alone proves nothing: a
  stranger's device could have connected.

**One link when both parts have both radios.** Each side sees from the call
that the other has both, and both use the **standard default link, which is
BLE** (owner ruling 2026-12-15). It is one answer for every maker, or each
part could wait on a different radio. On the
[bench](evidence/bench/2026-12-15-act-link.md) BLE was faster and cost the
component about an eighth of the radio time. For the remote the two are
close, as long as the link closes when the bike is not in use (section 5.4).
If either part has only one radio, they pair on the one they share.

**The same rule holds between two components**, such as a rear and a front gear
changer (owner ruling 2026-12-16): BLE when both have it, otherwise RadiANT. It
is applied to each pair by itself. A RadiANT-only lever and a BLE link between
the two gear changers it drives can be on one bike.

**Which remote joins.** One per window, and then the window closes. The
component collects calls for 1 s. If it finds two remotes, it shows *failed*
and takes neither, and the rider tries again. It does not pick the stronger
signal: antennas differ between makers and a hand changes the level, so the
stronger one is often the wrong one. Both sides **should** lower their
transmit power while pairing, so that only parts within a few metres meet.

**Keeping and losing a pairing:**

- **Reconnecting is not pairing.** A bonded remote advertises without *ready
  to pair*, and the component connects only to remotes it knows. A remote
  **should** accept only its component then, and end a link that does not get
  encrypted within a few seconds: a stranger could else hold its only link, and no
  press would arrive.
- **A full component refuses.** It never drops a controller to make room.
- **A full lever replaces its oldest pairing** (owner ruling 120, 2026-12-23; levers
  only). Until then it refused too.
- **Pairing the same remote again.** On BLE the bond's identity address
  shows it is the same remote, and the new pairing replaces its slot. On
  RadiANT the remote's fixed identity is only declared, so it replaces
  nothing: the remote removes its old slot itself, with `Remove Controller`
  sent on that slot under the old key (every role may remove its own
  slot), or an app or the 15 s hold removes it
  ([radiant-actuator.md](radiant-actuator.md) section 28.1.6). It does so after
  the new slot is confirmed, so for a moment it has two. A table with no free slot
  refuses it, and the old pairing goes on.
- **A remote told to forget** a component **should** first ask it to free the
  slot, for 2 to 3 s, and forget it in every case (owner ruling 114,
  2026-12-23). It says which of the two happened when it can. Else each time it
  forgets and pairs again takes one more slot, until the table is full.
- **On BLE, when both still have the old bond**, the remote's call asks for a new
  one. The remote ends a link that the old bond encrypted, at once (within 1 s of the encryption) and with the
  reason *remote user terminated* (`0x13`). Only then, and inside its open remote
  window, does the component delete the old bond, keep the slot, and pair at the
  next call. A component that only went on using the old key would be turned away
  until the call ends. A link that is lost, or that the component ends, deletes nothing here, and
  a stranger with a copied address cannot encrypt one. If the new pairing then does not come, the old one is gone at the component:
  the slot goes too when the window closes, and the rider pairs again.
- **One side lost its key** (a reset, or a replaced part): the remote shows
  *failed*, and the rider pairs again. On BLE the component removes the old
  key when, inside its open window, a remote that calls with that address says that it has
  no key. A stranger with a copied address can say so too: it gains nothing by it, but
  the rider then has to pair the true remote again. So a window opens only by the rider's
  hand, and for a short time. On RadiANT the old
  slot stays until it is removed in an app or by the 15 s hold, since the
  remote can no longer remove it itself. Outside a window
  no component removes a key because a connection reported a missing one: anyone
  could fake that to unpair a rider.
- **A lost or stolen remote** is removed in an app, or with everything else
  by the 15 s hold.

### 5.6 A second route: adding a remote with an app

A maker **may** offer this beside the steps of section 5.5, or instead of
them (owner ruling 2026-12-15). It suits a component whose button is hard to
reach or that has none, and it is safer than the button steps, because the
two parts get their keys over links that are already secure.

**What the rider does:** opens an app that may already configure the
component, picks the remote (from a list, or by scanning the code printed on
it), and confirms.

**What happens:**

1. The app holds a *configuration app* slot on the component. It got that in
   an app window, or by scanning a code supplied with the component, which
   stands for having the component in hand.
2. The app connects to the remote over BLE. The remote's pairing action, or
   its printed code, allows that.
3. The app gives each part what it needs to know the other:
   - **BLE**: the other's address and its LE Secure Connections out-of-band
     data. The two then bond with each other by that data.
   - **RadiANT**: one new random slot key for both, and the component's
     channel ID for the remote. How the app gives the remote these is its
     maker's own (`Add Controller`, transport 0, in
     [radiant-actuator.md](radiant-actuator.md) section 15.1).
4. The app adds the slot with the ordinary *Controllers* command and the
   *rider remote* role. **The component opens no window**, and nothing is
   pressed on it.

After that the slot is like any other: the same role, limits, removal and
*Controllers full*.

**Limits.**

- Both parts must support the route, and the remote needs BLE to be reached
  by an app. A RadiANT-only remote uses section 5.5.
- A component's pairing policy declares which routes it has. **Offering both
  is the recommended build.** A component with the app route only cannot pair
  a remote that knows only the button steps, so its maker says so on the
  product.
- A printed code is a key. It goes where a passer-by cannot read it: inside
  the battery door, or on a card in the box.
- **No standard app command reaches a remote in v1** (owner ruling
  2026-12-18, [radiant-actuator.md](radiant-actuator.md) section 28.3).
  Every standard setting of a remote (its input map, its role, its removal,
  teaching) is held by the component, so an app configures a remote through
  the component. A maker's app may reach its own remote by its own means,
  and the format of a printed code is the maker's.
