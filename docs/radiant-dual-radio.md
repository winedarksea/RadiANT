# Dual-radio profiles: a design guideline

**Scope, first.** This guideline covers only the profiles **RadiANT defines
itself** that also need a Bluetooth LE twin: Dropper Seatpost V2 (`0x73`) and
Suspension V2 (`0x74`) now; an aerodynamics sensor later; the future
component kinds Brake, Active Aero and Tire Pressure Actuator
([radiant-future-components.md](radiant-future-components.md), draft);
the Strength kind, which grew out of the planned rep counter
([radiant-strength.md](radiant-strength.md), draft); and the Gear Changer
kind, for controlled shifting ([radiant-shifting.md](radiant-shifting.md),
draft). The ANT+ Shifting profile `0x22` is a report for displays and is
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
(for `0x73`/`0x74`: [radiant-actuator.md](radiant-actuator.md), and from
Phase 1 the page tables in [device-profiles.md](device-profiles.md) sections
3.22 and 3.23). A profile in
scope follows this guideline in full. Where it departs from it, its
specification says where and why.

**Status (2026-12-14).** Part 1 (sections 1-5) is phase 0A of the actuator
work. The security model in section 4 is a default. It is binding for
`0x73`/`0x74` through the actuator specification, whose section 10.4 records
the owner's rulings of 2026-12-14. Part 2 (complete characteristic patterns
and the design-check appendix) follows in Phase 1.

---

## 1. Why two radios

Manufacturers need BLE because phones only speak BLE. RadiANT gives a bike
what BLE does not: many sensors heard by many receivers at once, without
connections, on coin cells. A component in scope speaks both. A controller
uses whichever radio it has, and one state machine on the device serves both
radios. That is the pattern the existing dual products already use (one
`radiant_sensor_power` report feeds the `0x0B` master and the CPS snapshot).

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
| Broadcast without a connection | Optional service data in advertising, modelled on the SIG TPMS Service (fields, sequence number, truncated MAC). Not built yet | The normal broadcast pages |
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

Optional, and not built yet: the SIG TPMS sequence-number-plus-MAC scheme for
advertising, and an equivalent signed page on RadiANT.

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
