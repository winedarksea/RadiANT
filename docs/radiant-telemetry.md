# The RadiANT telemetry envelope

Checked by: `scripts/check_profile_registry.py`, which cross-checks the page
map below against `docs/profile-registry.md`, the common-page cadence against
`tools/ant_pages.py`, and pins the reservations and security rules this
document states. The byte layouts are checked by `tools/test_ant_pages.py`
and the C suites `radiant/tests/src/test_profiles.c`, `test_schedule.c`,
`test_command.c` and `test_handoff.c` (the packer, schedule-frame,
descriptor-authentication and handoff vectors are shared byte for byte), and
by `tools/test_ant_sim.py`, which drives a simulated node through
`tools/ant_verify.py`.

RadiANT is an open-source, clean-room implementation compatible with the ANT+
specifications. This document specifies **one new device type**, `0x60`, and
the pages inside it. It changes nothing about the ANT+ compatibility profiles.

**What is built.** The C code in `radiant/src/profiles/` and its Python mirror
in `tools/ant_pages.py` implement every page this document defines: the
descriptor (with the schedule frame at index 2 and the descriptor
authentication frame), the data pages, the reliable-command and acknowledge
pages, the sync handoff `0x12` and the frequency move `0x13`. The C side also
has the section 9 idempotency rule, its response slots, and the guard widening
that sections 6 and 12 describe. `X_CONF` and `X_AUTH` on the data pages are
`radiant/src/radiant_sec.c`, behind `CONFIG_RADIANT_SEC` (default n). Section
10 lists the files. Section 11 lists what is not in v1 or not shipped; built
features that are opt-in, and reserved ones, are marked where they occur. No
shipped application transmits device type `0x60` yet.

---

## 1. What this is, and the MQTT parallel

This is not a sensor definition. It is an **envelope**: a way for an arbitrary
node to publish typed values over ANT at a period far below 4 Hz, on a coin
cell that should last a decade, to a receiver that has never heard of it
before.

The design is easiest to hold in your head as MQTT with the broker deleted:

| MQTT | RadiANT telemetry | Why the analogy holds |
|---|---|---|
| topic | **field   ID** (a byte in the descriptor) | a stable name for one stream of values, chosen by the publisher |
| retained message | **the descriptor page, interleaved on a timer** | a late subscriber learns the schema without asking; MQTT stores it in the broker, we re-publish it every 121 messages |
| QoS 0, fire and forget | **ANT broadcast** | no delivery guarantee, no retransmission, no back-channel |
| broker | *(none)* | this is the whole point: there is no server to hold state, so the state is re-broadcast instead |

The one place the analogy breaks is worth stating because it is the design's
best property: an MQTT subscriber that misses a message has lost that value
forever, whereas a RadiANT accumulating field recovers a lost packet from the
*next* packet. See section 5.

### Why this exists at all

The motivating case is **a heart-rate strap driving a smart home** — elevated
BPM turns on the AC, resting HR dims the lights. The bridge can run on a host
(dongle -> daemon -> Matter) or on a combo node that runs `radiant` and Thread
on one chip through the MPSL backend; `apps/dongle_thread` is that combo node.

**The bridge has a document and a decision of its own**, because about half of
it is architecture that is not this envelope's:
[`radiant-bridge.md`](radiant-bridge.md) and
[`decisions.md#adr-0010`](decisions.md#adr-0010).
Three of its rules belong to this envelope and are stated here: rule 3 of
section 2, the data-plane answer to section 7's honest gap, and section 8's
rule that a **sparse node cannot be bridged by a combo device**.

The envelope exists so that the *second* such node, and the fiftieth, cost a
descriptor edit rather than a new profile document, a new device type
allocation, and a new decoder on every receiver.

### The rate ceiling that forces sparse mode

The ANT channel period field is 16 bits in units of 1/32768 s, so the slowest
strictly-periodic ANT master is **2.0 s (0.5 Hz)**, and 4 Hz sensors sit at
8182 counts. There is no such thing as a 0.05 Hz ANT master. Anything slower
than 0.5 Hz is therefore **sparse mode by necessity, not by preference** — the
node keeps a channel period configured and simply declines to transmit in most
of its slots. That constraint, not a power estimate, is why the sparse flag is
in the descriptor from v1.

---

## 2. Structural constraint: this cannot break Garmin or Zwift

**Normative, and the reason the envelope is safe to ship.**

1. The envelope governs **only RadiANT device types and the pages inside
   them**. A receiver that does not recognise device type `0x60` never opens a
   channel for it and never sees one of these pages.
2. The ANT+ compatibility profiles — `0x0B` bicycle power, `0x78` heart rate,
   `0x79`/`0x7A`/`0x7B` bike speed and cadence, `0x11` fitness equipment — stay
   **byte-exact implementations of Garmin's specifications**. The envelope in
   this document — the descriptor, the field area, the data pages, the sync
   handoff — does not apply to them. Adding a page and changing a page are
   separate questions, and
   `docs/decisions.md#adr-0008` decides
   them separately:

   - **Additive pages on ANT+ device types are permitted.** A new page number,
     never before allocated in that profile, carrying RadiANT content, is legal
     on an ANT+ compatibility profile. This is extension axis 1 of
     `docs/decisions.md#adr-0005` — a receiver skips a page
     number it does not know — and the RadiANT compat security layer
     (`docs/radiant-security-compat.md` section 11) is the first user of it.
   - **No existing ANT+ page layout may be modified.** Not one byte, not one
     reserved bit, not one field's units, on any page any ANT+ profile document
     defines. This is the prohibition the clause exists for.
   - **Device type `0x79` can never carry an additional page.** Combined bike
     speed and cadence has no page-number byte at all — byte 0 is the low half
     of the cadence event time — so an inserted page decodes as data and steps
     four accumulators. The exclusion is permanent and structural rather than a
     scheduling decision. `0x7A` and `0x7B` are checked individually before any
     page is added to either.
3. **A Matter or Zigbee attribute never appears in an ANT frame.** A RadiANT
   field ID does, and something translates
   (`docs/decisions.md#adr-0010`):

   - **Never over the air.** A Matter cluster ID, an attribute ID, a ZCL
     identifier or an MQTT topic string is never on the air. This is what
     protects a Garmin head unit, and it is absolute.
   - **Where the translation runs is not part of the rule.** A combo node
     running `radiant` and a Thread stack on one die translates at exactly the
     same place in the *logical* stack — above the profile decoder, below the
     network — as a host does, and being the same piece of silicon changes
     nothing about what is on the air.

   So the bridge may run on the node, on a dongle, on a host or on a gateway.
   What it may not do is put a byte of any of those protocols into an ANT
   frame. See [`radiant-bridge.md`](radiant-bridge.md) section 2.

**Prohibited: encoding Matter or Zigbee semantics into an existing ANT+ page.**
Not "discouraged" — prohibited. Adding a Matter cluster id, an attribute id, or
a RadiANT field descriptor to page `0x10` of device type `0x0B`, or to any
other page of any ANT+-allocated device type, is the single change that would
break a Garmin head unit or Zwift, and it is the only one. If a mapping needs a
value that an ANT+ page does not carry, the node publishes it on a RadiANT
device type alongside, on its own channel.

Clause 2's additive-page permission does not touch that prohibition and is not a
route around it: an added page number is a **new** page, and the moment RadiANT
content lands in a page some ANT+ profile document already defines, this
paragraph applies again in full.

---

## 3. Channel parameters

| Parameter | Value | Note |
|---|---|---|
| Network | ANT+ public, `A6 C5` | Extensions live inside the ANT+ network by decision; see `docs/decisions.md#adr-0005` |
| RF channel | 57 (2457 MHz) by default | A node may announce another in descriptor frame 0 (section 6) and move with page `0x13` |
| Device type | `0x60` | Claimed in `docs/profile-registry.md` |
| Transmission type | `0x05` | Independent channel, global data pages. Fixed: a searching receiver matches on it |
| Device number | 1..65535 | Random at first provisioning and stable thereafter (identity Tier 0); re-rolled only on explicit user action or, opt-in, at power-up. It never changes while a channel is open. See `docs/radiant-security.md` section 4 |
| Channel period | node's choice, 1..65535 counts of 1/32768 s | Announced in the descriptor |
| Payload | 8 bytes | Longer payloads are **not** used by this envelope (section 11); a longer frame costs every merged RX window |

---

## 4. Page map

<!-- radiant-registry: pagemap -->

| Page | Name | Summary |
|---|---|---|
| `0x00` | Descriptor | The self-describing schema, sent as a set of consecutive frames |
| `0x01-0x0F` | Data | Packed field values against the announced schema |
| `0x10` | Reliable command | Command + sequence + inline tag, receiver -> node |
| `0x11` | Command acknowledge | Result + sequence + inline tag, node -> receiver |
| `0x12` | Sync handoff | One receiver tells another where and when a node it already tracks transmits |
| `0x13` | Frequency move | One-frame set; target RF index and a countdown in units of eight transmitted messages. See `docs/decisions.md#adr-0012` |
| `0x14-0x1F` | Reserved | Unassigned; a receiver ignores these |
| `0x20-0x2F` | Reserved for the security envelope | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x30-0x4F` | Reserved | Unassigned |
| `0x50` | Common page 80 | Manufacturer information, byte-exact ANT+ |
| `0x51` | Common page 81 | Product information, byte-exact ANT+ |
| `0x52` | Common page 82 | Battery status, byte-exact ANT+ |
| `0x53-0xEF` | Reserved | Other ANT+ common pages and future RadiANT pages |
| `0xF0-0xFF` | Vendor-private | Never registered, never bridged, never assumed to mean anything |

Every one of the 256 page numbers is accounted for on purpose, and
`scripts/check_profile_registry.py` enforces that for any RadiANT device type.
"Unassigned" should be a decision, not an oversight, because a page number that
nobody claimed is exactly the one that gets used twice.

### The two positional invariants

These are the format decisions that cannot be retrofitted, and they hold for
**every** RadiANT page:

- **Byte `[1]` is a counter.** An event counter on a data page, a sequence
  number on a command page. Never a field.
- **The trailing byte(s) are tag space.** No RadiANT page may place an
  authentication tag anywhere but at the end, and no page may place a field in
  a byte the descriptor has declared to be tag space.

Everything the security switches need follows from those two, which is why
they hold on every page whether or not a switch is on.

**Two documented exceptions to the counter invariant, and there are no others:**

- **The descriptor's byte `[1]` is a frame index**, `(index << 4) | (count - 1)`.
  It is not a counter.
- **The ANT+ common pages `0x50`/`0x51`/`0x52` are byte-exact ANT+ layouts** and
  carry no counter at all. Changing that would break every ANT+ receiver, which
  is the one thing this envelope must not do.

Neither exception is inside the secured page range, neither is ever encrypted,
and neither carries a spread tag — which is exactly why
`docs/radiant-security.md` bounds the secured page range to `0x01..0x1F` rather
than trusting a host to remember. The counter invariant holds where the security
switches rely on it, and the two places it does not hold are the two places
nothing relies on it.

---

## 5. Field kinds, and why accumulating is the default

ANT+ profiles survive packet loss because their values are **cumulative sums**,
not instantaneous readings. Page `0x10` of bicycle power carries
`acc_power` alongside `inst_power`: lose a packet and the next one still tells
you the total energy that went through the cranks, because the accumulator
absorbed the missing sample. This is the single most valuable thing to copy
from ANT+'s design, and it is the reason `tools/ant_verify.py` checks
accumulator continuity at all.

Two field kinds:

- **Accumulating** (`accumulate` bit set). The transmitted value is a running
  total in the field's declared width, and it is *meant* to wrap. A receiver
  differences two readings **in the field's own width**, exactly as
  `ant_pages.delta_u8()` / `delta_u16()` do. A receiver that widens to `int`
  before subtracting is correct for hours and then reports one absurd sample
  per wrap, which is easy to dismiss as radio noise.
- **Instantaneous**. The value at the moment of transmission. A lost packet is
  lost.

**Rule: anything integrable is published as an accumulating field.** Concretely,
if the field's quantity has an integral in the accumulating block of the type
vocabulary (section 7) — power -> energy, speed -> distance, flow -> volume,
current -> charge, revolutions per minute -> revolutions — the node publishes
the accumulating partner, and may publish the instantaneous form alongside as a
convenience. The accumulator is authoritative. That is precisely the shape of
ANT+ page `0x10`.

**Choosing a width.** Pick the width so that a full wrap takes at least ten
times the worst outage the deployment tolerates, and never less than 60 s.
Two readings separated by more than one wrap are indistinguishable from two
readings separated by less, and no receiver can detect the difference — so the
width is the only thing standing between a plausible number and a wrong one.

---

## 6. The descriptor, page `0x00`

The descriptor is a **set of consecutive frames**, all bearing page number
`0x00`, all 8 bytes. It is the retained message: a receiver joining mid-stream
learns the schema from it with no request, no back-channel, and no registry
lookup.

```
[0] 0x00                       page number
[1] (index << 4) | (count - 1) frame index, and how many frames in the set
[2..7]                         6 bytes of frame body
```

Up to 16 frames, in this order: two fixed header frames, the **schedule frame**
if the node sends one, then one frame per field, then the **descriptor
authentication frame** if any transform bit is set. The authentication frame
always occupies the last slot in the set; the schedule frame always occupies
index 2, which is why the two never contend for a position. The field frames are
whatever is left — 14 of them on a node that announces neither, 12 on one that
announces both. **With any transform bit set the field count is therefore at
most 13, or 12 with a schedule frame**; an encoder refuses a fourteenth.

**The shape of the set is derived, not announced.** `2 + field count` is a set
with no schedule frame; one more frame than that is a set with one, and the
transform bits say whether the extra is the authentication frame instead. No
presence bit is spent on either, because a bit that could disagree with the
arithmetic would be a way for a node to describe a set it did not send.

### Frame 0 — identity and timing

```
[2] envelope version (bits 7..4) | field count (bits 3..0)
[3] schema id (u8)
[4..5] channel period, counts of 1/32768 s (LE u16); 0x0000 = asynchronous
[6] RF channel index, 0..124 meaning 2400 + N MHz; 57 is the ANT+ default
[7] flags (below)
```

- **envelope version** is 1, and a node writes 1. A receiver accepts **1 to 7**
  as layout-compatible and decodes them by the v1 layout, ignoring anything it
  does not know (the extension rule, below). It **rejects 8 to 15 and 0**
  rather than guess, because those change the frame layout itself.
- **schema id** is a node-chosen byte that changes whenever any field
  descriptor changes. It is what lets a receiver cache a schema and notice a
  change after reading a single frame instead of the whole set. It is not a
  checksum and carries no integrity claim.
- **field count** 0..14. 15 is reserved for an extended descriptor.

### Frame 0 flags, byte `[7]`

```
bit 7  TRANSFORM  X_CONF        data pages are AES-128-CTR ciphertext
bit 6  TRANSFORM  X_AUTH        the trailing byte of each data page is a spread-MAC tag
bit 5  TRANSFORM  reserved, must be 0 in v1 (descriptor set encryption; refused,
                  because the descriptor has no counter and therefore no nonce)
bit 4  TRANSFORM  reserved, must be 0 in v1 (v2: TESLA delayed key disclosure)
bit 3  INFO       reserved, must be 0
bit 2  INFO       sparse mode
bit 1  INFO       the node is not on RF 57; byte [6] is authoritative
bit 0  INFO       long-range PHY in use
```

**Bit 3 is reserved-must-be-zero, and not free for reuse.** It is where
`X_PRIV`, "the device number rotates per epoch", would sit; continuous rotation
is withdrawn, and `docs/radiant-security.md` section 3.7 gives the reasons,
which are worth reading before proposing it again. The bit stays *reserved*
for two reasons: announcing a privacy posture in the clear is itself a leak,
and keeping the bit free makes revisiting rotation a format-compatible change
rather than a break. The same applies to frame 1's epoch field.

**The forward-compatibility rule, and it is the most important line in this
document:**

- Bits 7..4 are **transform** flags: they change how the bytes must be
  interpreted. A receiver that sees a transform bit it does not implement
  **must not decode the node's data pages**. Fail closed.
- Bits 3..0 are **informational**: they describe the node, not the byte layout.
  An unknown informational bit is ignored. Fail open.

Bit 4 exists so that the v2 tier can be added without a v1 receiver silently
decoding transformed bytes as plaintext. `radiant_profile_desc_may_decode_data()`
refuses data from a node that sets bit 5 or 4, and the descriptor still decodes,
so the receiver keeps the node's identity.

**The extension rule.** Byte
`[7]` here is full, and frame 1 byte `[3]` is full too (W, the repeat count and
the clock-accuracy nibble), so the room for later informational flags is:

- **Schedule-frame bits 42..47** (six bits), present only when the node sends a
  schedule frame. A v1 receiver ignores them; they must not be refused, because a
  node that sets one announces version 2 to 7 and a v1 receiver accepts it.
- **The version nibble.** 2 to 7 mean "same layout, something informational
  added": a v1 receiver decodes the node as v1. A change that a v1 receiver
  cannot safely ignore (a different frame layout, a new frame set) takes 8 or
  above, and v1 receivers reject the node. Field count 15 stays reserved for an
  extended descriptor.
- A change that alters how data bytes must be read is a **transform** bit above,
  never an informational one: fail closed.

The envelope is at version 1, and every node writes 1. This rule defines what
a v1 receiver accepts; it is not a new version.

### Frame 1 — mode and reserved security space

```
[2] sparse heartbeat interval in seconds (u8); 0 when the node is not sparse
[3] transmit control:
      bits 7..6  MAC window W: 0 = reserved (W=1, not in v1), 1 = W=2,
                 2 = W=4, 3 = W=8
      bits 5..4  sparse repeat count: 0 = 1x, 1 = 2x, 2 = 3x, 3 = 5x
      bit 3      clock accuracy stated: the three bits below are a ladder code
      bits 2..0  clock-accuracy ladder code, when bit 3 is set; zero otherwise
[4..7] epoch (u32 LE). With a transform bit set: the epoch ONLY when it is
       coarse real time (the 0xF3 flag bit 0), zero otherwise - the
       authentication frame's MAC binds the real epoch either way. With no
       transform: zero, unless the node sends the reliable-command page
```

- **Why the epoch is withheld unless it is real time.** On a hostless node the
  epoch is the boot counter (ADR 0009), and
  a slowly incrementing number in the clear defeats identity Tier 2 — the
  reason the compat beacon and the handoff page carry no epoch
  ([ADR 0008](decisions.md#adr-0008)).
  A coarse real-time epoch says nothing a clock does not, so it may go on the
  air. Otherwise frame 1 carries zero and a keyed receiver recovers the
  epoch by trial-verifying the authentication frame forward from the last epoch
  it knew (`RADIANT_PROFILE_TLM_AUTH_EPOCH_SPAN` = 16 epochs). The 48-bit tag is the
  epoch check, so no separate hint field is spent on it.
- **A command-only node** — the reliable-command page, no transform — has no
  authentication frame to recover an epoch from, so **it keeps broadcasting a
  non-zero epoch**. That is the boot-counter fingerprint this rule removes from
  sealed nodes, left open on this one and recorded in
  `docs/radiant-security.md` 7.1.

**With no transform, the epoch is zero only when the command page is not in
use either.** The command page's inline tag covers the epoch, and that coverage
is the only thing that stops a command captured yesterday from being adopted as
a fresh sequence after a reboot (section 9). The ordinary telemetry node uses
neither, and writes zero. A sealed node's zero means "not real time, recover it
from the tag", per the rule above.

**The epoch is four bytes wide in every node, including one with no security
switch on.** A receiver with no real-time clock has to get the epoch from
somewhere, and the only place it can come from is a page that a node already
sends. Adding the field later would be a format break for every deployed node.

**`W in {2, 4, 8}` in v1**; encoding 0 (W=1, an inline 16-bit tag) is reserved
for the reliable-command page of section 9 and is refused on a data page. The
window set is not arbitrary: the spread MAC derives its window boundary and its
tag-byte index from the counter, `window = [c - (c mod W), +W)` and
`tag byte = tag[c mod W]`, and that is self-synchronising across packet loss
**only because W divides both 256 and 65536** — so a byte-counter wrap and a
16-bit counter wrap both land on a window boundary. A future W of 3, 5 or 6
would break resynchronisation silently, one lost packet at a time.

**The epoch is not a wall-clock bucket.** Nothing rotates continuously, so the
epoch is a key-rotation clock that advances on reboot, on host command, and
on a counter wrap. `docs/radiant-security.md` section 3.5 is normative for it;
the parts that constrain this format are that **a counter wrap advances the
epoch by 1** on both sides, and that no transform enables until the epoch has
been advanced after a reset.

### The clock-accuracy nibble, and the schedule frame

Together these are **the schedule block**: the descriptor states where, when and
how well the node transmits. A node already broadcasts a retained descriptor, so
the descriptor is a standing pointer and extending it costs no transmission.

**The clock-accuracy ladder is section 12's** — the same eight codes the
sync-handoff page carries, and there is exactly one such ladder in this
project. What the nibble adds is bit 3. A handoff is only ever sent by a receiver
that already knows something, so *its* code 0 can mean "worst case, 500 ppm"; a
descriptor is sent by every node, including every node that states nothing, and
those transmit these bits as zeros. So:

| bit 3 | bits 2..0 | meaning |
|---|---|---|
| 0 | 0 | nothing announced. The receiver uses its own compiled-in bound |
| 1 | 0..7 | the ladder of section 12; code 0 is an RC oscillator's honest 500 ppm |

A receiver **must round outward** from the code, and **an announcement may only
widen a receive window, never narrow one** — a claim is not a measurement, and
only a receiver's own residual estimator may narrow anything. On the C side
`radiant_profile_sched_apply_clock()` hands the announced ceiling to
`radiant_channel_clock_accuracy_set()`, the same call a handoff uses
(section 12).

**Why the clock lives in frame 1 and the rest lives in a frame of its own.**
Frame 1 is a header every node already sends, so a sparse asset tag on an RC
oscillator announces its clock without adding a single frame to its descriptor
set — and that tag is the node the field was written for. The other three fields
need 42 bits, which frame 1 does not have.

```
The schedule frame - page 0x00, index 2, bytes [2..7], MSB-first:

bits  0..2   downlink dwell code: 0 = 250 us, 1 = 500 us, 2 = 1 ms, 3 = 2 ms,
             4 = 4 ms, 5 = 8 ms, 6 = 16 ms, 7 = 32 ms
bits  3..14  downlink interval, units of 1/32 s; 0 = the node opens no
             downlink window, and then the phase and dwell are zero too
bits 15..30  downlink phase, counts of 1/32768 s from the t_sync of the frame
             that carries it; must be less than the interval
bits 31..33  coding rate: 0 = uncoded (1 M), 1 = LE Coded S=8, 2 = LE Coded
             S=2 (defined, not implemented), 3..7 reserved
bits 34..41  announced TX power, dBm EIRP biased by 100 (60..120 for
             -40..+20 dBm); 0 means not stated
bits 42..47  reserved for informational flags; written as 0, ignored on receipt
```

**The downlink window is announced here and opened by section 9's response
slots.** Without it a command reaches a node only near the node's own transmit
slot, so actuator latency is bounded by the heartbeat — up to 60 s for the
air-conditioning case of section 1. 500 µs of listening every 2 s is 0.025 %
duty and fixes it.

**The phase is relative to the carrying frame**, exactly as section 12's slot
phase is, and for the same reason: two clocks share no time base. It is in
1/32768 s counts rather than a fraction of the interval, because a fraction of a
2 s interval quantises at 244 µs — half the 500 µs dwell it points at, and a
pointer whose error is comparable to the thing it points at is not a pointer.
**A node must therefore recompute the phase for each transmission of the
frame.** The descriptor set is still encoded once: a node that registers a
downlink hook with `radiant_profile_sched_set_downlink()` has the schedule
frame's phase field rewritten in place on its way out
(`radiant_profile_sched_rephase()`). A node without the hook must announce
interval 0.

**The dwell and the clock accuracy constrain each other**, and an encoder
refuses a block where they do not: a 500 ppm node pointing 1.83 s ahead has
drifted a millisecond by the time its window opens, so the commanding receiver —
aiming at the middle, early or late by the same amount — needs a dwell of at
least twice the drift. 500 µs every 2 s is a duty only a crystal-referenced
node can offer.

**The coding rate is named although only uncoded and S=8 are accepted**
(`radiant_profile_sched_coding_implemented()`; S=2 is refused), because "long
range: yes" does not let a consumer budget a window — at eight bytes an S=8
frame is ~1.23 ms against ~150 µs at 1 M — and because a second rate arriving
later must be a value in this vocabulary rather than a format break. It agrees
with frame 0's long-range bit or the block is refused, in both directions. A
receiver that meets a rate it does not implement **decodes the node and declines
the channel**: the rate describes the node, not the layout of these bytes, so
this is the fail-open half of the forward-compatibility rule.

**The announced TX power** distinguishes a distant node from a desensed one and
is the target a future power-control loop would servo against. It is biased on
the wire so that the byte 0 can mean "not stated" — 0 dBm is a real power and
cannot double as silence, and without the bias an all-defaulted block would
announce one. It is also, incidentally, iBeacon's "measured power": announced
power minus reported RSSI is path loss, which is room-level presence done
entirely in host arithmetic. Nothing here promises metres.

**A node that announces neither half sends exactly the frames it would send if
the block did not exist** — same frames, same count, frame 1's nibble zero.
That identity is the block's whole compatibility claim, and it is asserted
directly in `radiant/tests/src/test_schedule.c` and
`tools/test_ant_pages.py`.

### Frames 2..N — one per field

```
[2] field id (u8)
[3] field type (u8) -- the vocabulary in section 7
[4] encoding:
      bit 7     accumulate (1) / instantaneous (0)
      bit 6     signed
      bits 5..2 width code
      bits 1..0 reserved, must be 0
[5] scale exponent, int8: value = raw * 10^exp, in the type's canonical unit
[6] data page number, 0x01..0x0F
[7] bit offset of the field within that page's field area, 0..47
```

Width codes:

| Code | Bits | Code | Bits |
|---|---|---|---|
| 0 | 1 | 8 | 20 |
| 1 | 2 | 9 | 24 |
| 2 | 4 | 10 | 32 |
| 3 | 6 | 11 | 40 |
| 4 | 8 | 12 | 48 |
| 5 | 10 | 13..15 | reserved |
| 6 | 12 | | |
| 7 | 16 | | |

### The last frame — the descriptor authentication frame

Mandatory whenever any transform bit in frame 0 byte `[7]` is set; absent
otherwise, and its slot is a field frame instead.

```
[0]    0x00                        page number, like every descriptor frame
[1]    (index << 4) | (count - 1)  frame index, like every descriptor frame
[2..7] the first 6 bytes of CMAC(K_auth, msg), where

       K_auth = KDF(K_root, "auth", epoch, base_devnum)   (the spread MAC's key)
       msg    = nonce_block(epoch, devnum, counter = schema_id, dom = 0x03)
                || bodies
       bodies = bytes [2..7] of frames 0 .. n-2 of this set, in frame order,
                exactly as transmitted
```

Pinned, because "CMAC(K_auth, epoch ‖ devnum ‖ schema_id ‖ bodies), domain 0x03"
could be read two ways; this is the reading that matches the other MACs, with the
domain byte in the first block (`docs/radiant-security.md` 3.3's nonce block):

- **`epoch` is the real epoch**, even when frame 1 shows zero. That is what lets
  a keyed receiver recover it by trial verification.
- **`devnum` is the on-air device number** (as in every nonce) and
  **`base_devnum` the provisioned one** (as in every KDF) — the split
  `radiant_sec.c` already uses.
- **Domain 0x03** separates this MAC from the spread MAC, which uses the same
  K_auth.
- **The bodies fix the shape of the set** — the field count, the transform
  bits, whether a schedule frame is present — so adding, dropping or reordering
  a frame breaks the tag. Byte `[1]` is not covered; it is implied by position.

**Without it, the MAC on the data pages protects the wrong thing.** The
descriptor carries the epoch, the window W, the transform flags, and every
field's offset and scale — so an attacker who forges one descriptor frame gets
**wrong readings out of correctly authenticated packets**. The tag verifies and
the numbers are still a lie.

It costs **one slot in 121** and **zero data-page bytes**, which is why it is
mandatory rather than a further opt-in. **It is implemented**:
`radiant_profile_desc_encode_auth()` and the `radiant_profile_desc_auth_*()`
receiver half in `radiant/src/profiles/radiant_profile_telemetry.c`,
`radiant_profile_sched_init_auth()` and `radiant_profile_sched_reseal()` for a
node, mirrored in `tools/ant_pages.py`, with
shared vectors in `radiant/tests/src/test_profiles.c` and
`tools/test_ant_pages.py`. The plain encoder refuses every transform bit,
so a standard device never links the sealed path. Two rules belong to the node
application: **reseal on every epoch change** (until it does, the descriptor
fails verification — the safe failure), and run both under the same lock as
every other `radiant_sec` call. What the frame does and does not stop is in
`docs/radiant-security.md` 7.6.

**Two consequences for the rest of this section.** The encoder refuses
`X_AUTH` together with the sparse flag (section 8: a sparse burst never carries
its own spread tag), and a sealed node's schedule frame is covered by the MAC,
so the per-transmission downlink re-phase is refused on one: a sealed node
announces its downlink phase as encoded.

### Data pages `0x01..0x0F`

```
[0]    page number, 0x01..0x0F
[1]    event counter (u8): the slot index within the epoch, low 8 bits
[2..7] field area, 48 bits, bit offset 0 = MSB of byte [2]
```

- The **event counter is the slot index**: it advances on **every slot**,
  whether or not that slot is transmitted and whatever it carries — data,
  descriptor, common page, a client's page, an idle slot, or a slot the radio
  never got (an MPSL denial, a missed arm). It is what a receiver counts holes
  with, and it is the low half of the `X_CONF` nonce counter. It is mandatory in
  v1 whether or not any security switch is ever enabled, because adding it later
  would renumber every field offset in every deployed schema.
  **Caveat: this holds only where the counter is derived from the slot's time.**
  On a secured channel `radiant_sec` derives it from `t_sync`, so a denied or
  missed slot still advances it. On an **unsecured `radiant_profile_sched` node** it
  advances only when the caller calls `radiant_profile_sched_next_at()`, and the apps call
  that once per `EVENT_TX`: a slot the radio never got is not counted, and the
  counter then understates the holes. No shipped application transmits `0x60`;
  the first one must either have the radio glue call `next_at()` for denied and
  missed slots or accept the caveat.
- **Slots, not data pages, because the secured receiver counts time.** Its
  expected counter is elapsed time over the channel period
  (`docs/radiant-security.md` 3.1), one count per slot. A counter that skipped
  the descriptor and common slots would fall 5 to 12 counts behind that clock
  every 121-message cycle, faster than a receiver allowed to re-anchor only on
  verified windows can follow, and within minutes nothing on the channel would
  verify again.
- **Not application writes either.** A master retransmits its current body every
  slot whether or not the application supplied a new one, so a counter that
  advanced per write would repeat across retransmissions — and a repeated
  counter under one `(epoch, device number)` is keystream reuse. On a secured
  channel the transform layer owns this byte outright and derives it from the
  slot's own time; a slot posted twice resends the bytes it was first given.
- **It resets to zero when the epoch advances.** A loss detector built on it has
  to handle that reset; the receiver is told the epoch, so this is cheap. The
  16-bit nonce counter's high byte is reconstructed from time rather than from
  arrival history, and a wrap of it advances the epoch by 1 on both sides.
- **Loss detection.** Between two data pages heard, the counter delta is the
  slots that passed. Lost slots are that delta, minus 1, minus the packets
  heard in between (descriptor frames, common pages and any other clear page):
  `lost = (c_now - c_prev) mod 256 - 1 - heard_between`. A pair that heard
  more packets than the delta allows is a node whose counter is not a slot
  index, and a receiver withholds the figure rather than report it negative.
  `tools/ant_verify.py` reports this as `loss (exact)` with scope `slot`. A gap
  of 256 slots or more aliases, as any 8-bit counter does.
- **With `X_AUTH` on**, byte `[7]` is the spread-MAC tag byte and the field
  area is bits 0..39. The descriptor's explicit bit offsets are what make this
  a schema change rather than a format break: the node re-publishes a
  descriptor with a new schema id and every receiver picks it up within one
  interleave cycle.

  The byte carries `tag_of_previous_window[counter mod W]`: **the tag lags one
  window**, because encrypt-then-MAC means a sender cannot know a window's tag
  until it has built the window's last packet. `docs/radiant-security.md`
  section 3.2 states the consequences - detection latency is W to 2W-1 periods
  (and so is delivery latency under the drop policy), the first window of an
  epoch is verified by the next window's tag while its own tag bytes are zeros,
  and the last window before a node goes quiet is never verified.

  **A window that holds a clear slot is not verified**, and neither is the
  window before it, whose tag bytes the clear slot displaces. Windows are cut
  from the slot index, so the descriptor-and-common run of every cycle costs
  the windows at each edge of it: 2 to 14 % of a 0x60 node's secured data
  pages arrive unverified, from W = 2 to W = 8 (section 3.2 of
  `docs/radiant-security.md` has the measured table). Nothing is wrongly
  verified: the cost is fail-safe.
- **With `X_CONF` on**, bytes `[2..7]` (or `[2..6]` when `X_AUTH` is also on)
  are ciphertext. Bytes `[0]` and `[1]` stay in the clear, because a receiver
  needs the page number to tell a data page from a descriptor and needs the
  counter to build the nonce. This is what makes `X_CONF` cost zero payload
  bytes.
- **With both on the order is encrypt-then-MAC**, and the tag covers bytes
  `[0..6]` of every packet in the window — including the page number, so that
  flipping it cannot reinterpret authenticated bits against a different schema.

**Bit packing is MSB-first**, and the value itself is stored MSB-first within
its width. This is the opposite of the little-endian byte order every ANT+ page
in `tools/ant_pages.py` uses, and the difference is deliberate: those fields
are byte-aligned, where little-endian is unambiguous; these are not, where
little-endian bit order is a reliable source of two implementations that each
work alone. `radiant/src/profiles/` and `tools/ant_pages.py` share one
pack/unpack helper each (`radiant_profile_bits.c`, and `pack_bits()` /
`unpack_bits()`), tested against the same vectors, for exactly that reason.

### Interleave cadence: every 121 messages

The descriptor set and the ANT+ common pages ride the cadence a real certified
sensor uses, not the one the generic guidance suggests. `tools/ant_pages.py`
documents the trap at `COMMON_PAGE_INTERVAL`: the interval is 120 data pages,
not 64, because sdk-ant's certified bicycle power profile interleaves page 80
at 119 and page 81 at 120, with the comment "Minimum: Interleave every 121
messages".

So the numbers are **119 / 120, cycle length 121** — not the 65 the generic
ANT+ guidance claims. A simulator or a node that sends common pages twice as
often as the profile requires is not simulating anything, and it spends radio
energy to do it.

The node keeps a message counter `m` over a 121-message cycle:

| `m` | Page |
|---|---|
| 0 .. D | Descriptor frames 0..D, consecutive |
| 119 | Common page 80 (manufacturer) |
| 120 | Common page 81 (product) |
| everything else | Data pages, in the node's own rotation |

The descriptor set is sent **consecutively**, not one frame per cycle. A node
with 8 fields has D = 9; spreading those frames one per cycle would make a
receiver wait 10 x 121 messages — over eight minutes at 2 Hz, over an hour at
0.25 Hz — before it could decode anything. Consecutive costs 10 slots out of
121 and makes a mid-stream join take one cycle.

Common page 82 (battery) is optional and the node places it in any data slot at
whatever cadence it likes. It is not announced in the descriptor; it is a page
every ANT+ receiver already understands.

**In sparse mode the cadence rule changes**: see section 8.

### The common pages leak more than the device number ever did

Normative, and **independent of every security switch and every identity
tier** — it applies to a node with all transforms off, and it is the single
highest-value privacy rule in this envelope because it is also the cheapest:

> A node with a privacy posture emits page 81 with **`serial = 0xFFFFFFFF`**,
> the sentinel `tools/ant_pages.py` already documents as "not supplied";
> **page 82 is suppressed**, or emitted with `operating_time` zeroed; and page
> 80 reports a **generic** manufacturer, model and hardware revision.

The reasoning is arithmetic rather than judgement. Page 81 broadcasts a **32-bit
globally unique serial number in the clear** every 30 seconds or so — strictly
more identifying than the 16-bit device number, unaffected by any device-number
re-roll, and therefore capable of defeating the identity tiers of
`docs/radiant-security.md` section 4 outright. Page 82's operating-time counter
is monotone: it survives an identity change *and* fingerprints a battery swap.

A node that re-rolls its device number and keeps broadcasting its serial number
has not changed identity. It has added a field.

---

## 7. The field-type vocabulary

This is the part that makes the Matter and Zigbee mapping **mechanical rather
than bespoke**, and it is the reason the vocabulary is one table for the
envelope instead of one per profile. A descriptor already carries a typed value
with a unit and a scale factor, which is exactly a Matter attribute model.
What turns that from a resemblance into a bridge is fixing the *quantity*
namespace so the host has a table lookup rather than a per-node adapter.

The mapping rule, in full:

```
value_SI      = raw * 10^exp                 in the type's canonical unit
matter_value  = f_type(value_SI)             one fixed function per type
```

`f_type` is a per-quantity unit conversion and nothing else — no per-node code,
no per-vendor code. Adding a field to a node adds zero lines to the bridge.

Canonical units are SI wherever an SI unit exists. There are exactly two
exceptions, both noted in the table, both because every other system in the
chain (ANT+, BLE, Matter) already uses the non-SI unit and converting twice
would only create rounding: `0x26` heart rate (bpm) and `0x29` cadence (1/min).

**SI is the contract; Matter is an alignment.** A field type owes the vocabulary
a canonical unit and a scale — that is what makes it a field type. Where a
quantity also has an obvious Matter cluster and attribute the table names it, and
`f_type` is the conversion between them; where it does not the column reads `—`,
the type is a first-class member of the vocabulary regardless, and a bridge drops
the field rather than inventing a mapping. Matter has no heart-rate quantity, and
the motivating case in section 1 is a heart-rate strap: a vocabulary admitting
only bridgeable quantities would have excluded its own headline example. What a
bridge does with the types Matter cannot express is settled in the honest-gap
subsection at the end of this section; where the bridge *runs* is free —
section 2, rule 3.

### The vocabulary's second producer: the ANT+ compatibility profiles

On the air, only RadiANT device types carry a descriptor that names a type and
a scale. **The ANT+ compatibility profiles decode into this same vocabulary**
through the bridge's adapters (`radiant/src/bridge/`, mirrored as
`RADIANT_FIELD_*` in `radiant/include/radiant/radiant_bridge.h`), which is what
extends the claim to the profiles people
actually own and is what makes a bridge cost one adapter per profile rather than
one per profile per output protocol. An ANT+ heart rate page 0 is three records
in this vocabulary, not one: `0x26` computed heart rate, `0x36` beat count
(accumulating, u8, wraps), `0x37` beat event time (accumulating, u16).

That third one exposes a trap this document should own, because it is a
property of *this* vocabulary rather than of any bridge: **the scale here is
decimal and ANT+ event times are in 1/1024 s**, and no integer `exp` expresses
1/1024. An adapter must therefore difference in the field's own width first —
section 5's rule, and what `ant_pages.delta_u16()` already does — accumulate
exactly, and convert only at the moment of publication. Converting each reading
and then differencing truncates once per event and drifts without bound;
converting a bounded accumulator at publication has a total error of one
millisecond, forever. `radiant-bridge.md` section 3.2 states the construction.

**`0x27` time interval is the instantaneous duration.** RR interval — the
per-beat spacing HRV is computed from — is an *instantaneous* duration, which
`0x37` cannot carry: `0x37` is in the accumulating class, where section 5
requires the accumulate bit. A CGM's reading-age field is the same quantity
(`docs/device-profiles.md` section 4). `0x28` substance concentration is
allocated for the same reason: two unrelated users.

**`0x29` cadence is events per minute.** Running dynamics reports strides/min in
1/32 steps (exact at raw × 3125, exp −5), and the bicycle power and speed/cadence
profiles report crank rpm. Those are two unrelated users of one quantity, so it
is a type. Hz would be the SI unit, but no profile in the chain states cadence
that way, so this is the second stated exception.

**The allocation rule: in every copy of the table at once, or not at all.**
The table is mirrored in `tools/ant_pages.py` (`TLM_TYPES`), and a type that
exists in one copy and not the other is exactly the drift the mirror exists to
prevent. One user is an argument for a field; two unrelated users are the
evidence that it is a *type*.

### Class 0x00-0x0F — boolean and state

| Type | Quantity | Canonical unit | Matter cluster / attribute | ZCL |
|---|---|---|---|---|
| `0x01` | boolean state | 0/1 | Boolean State / StateValue | Binary Input |
| `0x02` | occupancy | 0/1 | Occupancy Sensing / Occupancy | Occupancy Sensing |
| `0x03` | contact (open/closed) | 0/1 | Boolean State / StateValue | IAS Zone |
| `0x04` | on/off actuator state | 0/1 | On/Off / OnOff | On/Off |
| `0x05` | lock state | enum 0..3 | Door Lock / LockState | Door Lock |

### Class 0x10-0x2F — instantaneous scalars

| Type | Quantity | Canonical unit | Matter cluster / attribute | Integral partner |
|---|---|---|---|---|
| `0x10` | temperature | K | Temperature Measurement / MeasuredValue (0.01 degC) | — |
| `0x11` | relative humidity | % | Relative Humidity Measurement / MeasuredValue | — |
| `0x12` | pressure | Pa | Pressure Measurement / MeasuredValue | — |
| `0x13` | illuminance | lx | Illuminance Measurement / MeasuredValue | — |
| `0x14` | length | m | — | — |
| `0x15` | mass | kg | — | `0x33` |
| `0x16` | speed | m/s | — | `0x34` |
| `0x17` | acceleration | m/s^2 | — | — |
| `0x18` | angle | rad | — | — |
| `0x19` | angular rate | rad/s | — | `0x35` |
| `0x1A` | force | N | — | — |
| `0x1B` | torque | N.m | — | `0x30` |
| `0x1C` | active power | W | Electrical Power Measurement / ActivePower (mW) | `0x30` |
| `0x1D` | voltage | V | Electrical Power Measurement / Voltage (mV) | — |
| `0x1E` | current | A | Electrical Power Measurement / ActiveCurrent (mA) | `0x31` |
| `0x1F` | frequency | Hz | — | `0x36` |
| `0x20` | volumetric flow | m^3/s | — | `0x32` |
| `0x21` | gas concentration | ppm | Concentration Measurement (CO2 etc.) / MeasuredValue | — |
| `0x22` | mass concentration | ug/m^3 | Concentration Measurement (PM2.5 etc.) | — |
| `0x23` | sound pressure level | dB SPL | — | — |
| `0x24` | percentage | % | Level Control / CurrentLevel (0..254) | — |
| `0x25` | battery state of charge | % | Power Source / BatPercentRemaining (0.5%) | — |
| `0x26` | heart rate | **bpm** (non-SI, exception) | *(no cluster; see below)* | — |
| `0x27` | time interval | s | — | — |
| `0x28` | substance concentration | mol/m^3 | — | — |
| `0x29` | cadence | **1/min** (non-SI, exception) | — | — |

**Diagnostic use of `0x10`, beyond a sensor node.** `radiant_radio_nrf.c` samples
RSSI raw - nRF52840 errata 153 says the reading has a temperature-dependent
error, which `radiant_radio_nrf.c` corrects on nRF52840/nRF52833 (errata 153
and 225) using Nordic's own open-source 802.15.4 driver rather than an invented
curve. The nRF54L15 has no equivalent correction in Nordic's tree, so the
confound is live there. `radiant_radio_nrf_die_temp_c()`
(`radiant/include/radiant/radiant_radio_nrf_diag.h`) exists so a
bench capture can publish die temperature as an ordinary `0x10` field
alongside the RSSI it is already recording, deconfounding sensitivity
baselines and A/B gates ([`testing.md`](testing.md)) on whichever part is under
test. This is a diagnostic use of the vocabulary, not
a new device type: the envelope already says what `0x10` means, and a bench
rig is exactly the "arbitrary node" section 1 describes.

### Class 0x30-0x3F — accumulating quantities

Everything in this class **must** carry the `accumulate` bit. That is what the
class is for, and a descriptor that clears the bit on one of these types is
malformed.

| Type | Quantity | Canonical unit | Matter cluster / attribute |
|---|---|---|---|
| `0x30` | energy | J | Electrical Energy Measurement / CumulativeEnergyImported (mWh) |
| `0x31` | charge | C | — |
| `0x32` | volume | m^3 | — |
| `0x33` | mass, cumulative | kg | — |
| `0x34` | distance | m | — |
| `0x35` | revolutions | count | — |
| `0x36` | event count | count | — |
| `0x37` | duration | s | — |

### Class 0x40-0x4F — enumerations

| Type | Quantity | Matter cluster / attribute |
|---|---|---|
| `0x40` | generic enum, code space declared out of band | — |
| `0x41` | HVAC system mode | Thermostat / SystemMode |
| `0x42` | fan mode | Fan Control / FanMode |

### Class 0x50-0x5F — opaque, and 0xF0-0xFF — vendor-private

`0x50` is raw bytes: no unit, no scale, no Matter mapping, and the bridge is
required to drop it rather than invent one. `0xF0..0xFF` are vendor-private
types that are never registered and never bridged.

### Worked examples

| Field | Type | Width / exp | Raw | SI | Matter |
|---|---|---|---|---|---|
| Room temperature | `0x10` | 16 bits, exp -2 | 29315 | 293.15 K | `round((293.15 - 273.15) * 100)` = 2000 |
| Trainer power | `0x1C` | 12 bits, exp 0 | 250 | 250 W | `250 * 1000` = 250000 mW |
| Cumulative energy | `0x30` | 32 bits, exp 0, accumulate | 3600000 | 3.6 MJ | `3600000 / 3600` = 1000 mWh |
| Door contact | `0x03` | 1 bit, exp 0 | 1 | open | StateValue = true |

### Honest gap: not every type maps, and what the bridge does about it

Heart rate is the motivating case for this whole envelope and Matter has **no
heart-rate cluster** — no wearable device type, no vitals cluster, no attribute
whose units are bpm. The vocabulary says so in the table rather than inventing a
mapping. `0x26` is therefore a *rule input*: the thing an automation triggers
on, while the Matter side of the smart-home case is the actuator — On/Off for
the AC, Level Control for the lights. That asymmetry is the real shape of the
feature.

**The resolution, decided in
[`decisions.md#adr-0010`](decisions.md#adr-0010):**
the number does not travel Matter at all in the normative path.

- The **values** travel MQTT over Thread, where the vocabulary maps cleanly and
  completely — canonical unit to `unit_of_measurement`, the `accumulate` bit to
  `state_class: total_increasing`, the sparse heartbeat to `expire_after`. A
  self-describing envelope becomes a self-describing device, and the consuming
  home automation platform needs no code written for it. This is the same
  observation section 1 makes as an analogy, used as an implementation.
- The **derived semantics** travel Matter as `0x02` occupancy — *heart rate
  monitor worn*, *bike in use*, *at rest*, *training zone 2 or above* — because
  those *are* expressible, and they are what an automation actually binds to.
  Two of the four ask only whether an accumulating field is advancing, which
  makes them correct without knowing anything about the person; section 5's
  "the accumulator is authoritative" is what buys that.
- A manufacturer-extension cluster carrying raw bpm exists for the no-broker
  case and is explicitly second: it reaches a controller only once that
  controller's code learns it.

**Which of those a user meets first is the opposite of the order above.** The
Matter booleans need one QR scan and nothing installed, and the smart-home case
of section 1 already works inside them; the MQTT values need a broker and a
provisioning step. So the *fidelity* ranking here and the *friction* ranking a
user experiences point in opposite directions, and both are correct. This
document owns the first. `radiant-bridge.md` section 1 owns the second, and it
is also where the reason lives: **Thread carries no device model at all**, so a
bridge is invisible to a home automation platform until Matter gives it one.

So the `—` in this table's Matter column is not a dead end. It means "this
quantity leaves by the data plane": it has no Matter mapping, and on the data
plane it travels like any other field. The types that are dropped are `0x50`
opaque and `0xF0..0xFF` vendor-private: **those** are
dropped rather than mapped, on every plane, because they have no declared unit
for any consumer to trust.

---

## 8. Sparse (event-driven) mode

A descriptor flag (frame 0 bit 2) declaring that the node transmits **on
meaningful change plus a slow heartbeat**, rather than in every slot.

For a door sensor or a thermostat this cuts radio energy another 10-100x below
what any legal channel period reaches. That is the difference between a battery
lasting years and one lasting a decade, and it is unreachable by tuning the
period because of the 0.5 Hz floor in section 1.

### The rule, stated explicitly

> **A sparse node requires a scanning receiver.**

An ANT master must normally be periodic because a *tracking* receiver opens a
narrow RX window predicted from the master's slot phase, and drops the channel
when the search timeout expires with nothing in it. A node that skips most of
its slots will be dropped, re-acquired, and dropped again, and the receiver
will report it as terrible link quality rather than as a configuration
mismatch.

A **scan-mode** receiver does not care: it listens continuously and takes
whatever arrives. The 32-channel RadiANT dongle has background scan on, which
is what makes sparse mode practical rather than theoretical.

Therefore:

- A receiver that reads the sparse flag and **cannot** scan must refuse the
  node and say so, rather than track it and report intermittent loss.
- A receiver that can scan must not apply a search timeout to a sparse node.
- The flag is in the descriptor precisely so this is a decision the receiver
  makes from data rather than from configuration.

### The consequence for a combo device, and it is a radio fact

**A receiver that also runs a second radio protocol on the same chip cannot
scan, and therefore cannot bridge a sparse node.** This is not a scheduling
preference and no amount of tuning removes it: continuous scan is ~100 % radio
duty, and a Thread or BLE stack sharing that radio through MPSL timeslots gets
what is left, which is nothing.

The same arithmetic is what makes the *non*-sparse case workable. A tracked ANT
channel at the ~4 Hz these profiles run is a window of roughly a millisecond —
two guards of `RADIANT_CHANNEL_GUARD_MAX_US`, an 8-byte airtime and a ramp-up —
so eight tracked sensors are about 3 % duty. The distinction that decides
whether a combo device is possible is **scanning versus tracking**, not ANT
versus anything else.

**"Workable" and not "comfortable", because duty is only half the number.** Each
of those windows is a *blackout* at a phase the other protocol cannot predict,
and an 802.15.4 frame is long enough to be clipped by one: ~4 % duty costs ~18 %
of full-size Thread frames. That is why a combo device may rebroadcast but may
never route — its own losses are absorbed by retries, whereas a router's losses
land on devices that have never heard of ANT.
[`radiant-bridge.md`](radiant-bridge.md) section 7 does the arithmetic, states
the acceptance gate, and
[`decisions.md#adr-0011`](decisions.md#adr-0011)
makes the role restriction normative. Nothing in it changes anything in this
envelope; it constrains what a receiver may also be.

The escape is the **sync handoff page `0x12`** of section 12: a second,
ANT-only receiver hands over every parameter, so the combo device never sweeps.
That turns sparse-plus-Thread from impossible into a two-box deployment. The
page codec and both halves — building it from a tracked channel and applying
it to a new one — are in `radiant/src/profiles/radiant_profile_handoff.c`; no
shipped application broadcasts it yet.

### Two sub-modes

| Channel period field | Behaviour | Cost |
|---|---|---|
| non-zero | **Slot-aligned sparse.** The node keeps its period configured, so the transmissions it does make land on a predictable phase. | Keeps a timer running; a scan receiver's dwell can be aligned |
| `0x0000` | **Asynchronous.** No slot discipline at all; the node wakes, transmits, sleeps. | Lowest energy possible; requires a *continuous* scan receiver |

### Heartbeat and repetition

- The heartbeat interval is frame 1 byte `[2]`, in seconds. Recommended 30-60.
  **Zero is invalid** for a sparse node: without a heartbeat a receiver cannot
  distinguish a quiet node from a dead one, and "no data" is the one reading a
  telemetry system must never produce silently.
- Because there is no retransmission and a scanning receiver may be mid-dwell
  elsewhere, a sparse node sends each event **k times** (frame 1 byte `[3]`
  bits 5..4; recommended 3x, code 2) spaced by roughly one channel period. The
  event
  counter in byte `[1]` is the slot index (section 6), so the repeats carry
  **consecutive counters and identical body bytes**, and that pair is what tells
  a receiver they are repeats of one event rather than three readings. It is the
  same counter that detects loss in periodic mode — one mechanism, two jobs.
- **A secured sparse node may use `X_CONF` only.** `X_AUTH`'s tag lags one
  window (`docs/radiant-security.md` 3.2), so a burst never carries its own tag
  and never verifies; sparse plus `X_AUTH` is refused in v1. `X_CONF` alone
  works on a slot-aligned sparse node, because the counter follows time across
  the silences. An asynchronous sparse node (period `0x0000`) has no slot clock
  and cannot be secured at all: `0xF3` refuses a zero period.

### Descriptor cadence in sparse mode

The 121-message interleave is useless to a node that sends 40 messages a day.
So in sparse mode:

- The node emits the **whole descriptor set with every heartbeat**, and
  immediately after any schema change.
- The node emits the descriptor set on receipt of command `0x06` (section 9),
  which is how a receiver that just joined gets a schema without waiting for
  the next heartbeat.

---

## 9. The reliable-command page

ANT's acknowledged data tells the sender that *a* packet arrived. It carries no
sequence number and is single-shot, so on failure the sender cannot distinguish
"not delivered" from "delivered, and the acknowledgement was lost". Retry the
second case and a "toggle the AC" command runs twice. This page is the missing
half of the smart-home case.

Commands travel **receiver -> node as ANT acknowledged data** on the node's own
channel; the acknowledgement travels back as a broadcast page `0x11`, repeated
k times.

### Page `0x10` — reliable command

```
[0]    0x10
[1]    sequence number (u8), wraps at 256          <- the counter invariant
[2]    command id
[3]    target field id; 0xFF = the node as a whole
[4..5] argument (u16 LE), scaled by the target field's exponent
[6..7] inline tag (u16) = trunc16(MAC(K_cmd, epoch || ext || cmd || target || arg))
```

`ext` is the **extended sequence**: a 16-bit counter the sender keeps per epoch,
starting at 0, whose low byte is `[1]`. Only the low byte travels; the node
infers the rest (rule 3 below). For the first 256 commands of an epoch `ext`
equals `seq` and the tag is the one an eight-bit sequence produced.

### Page `0x11` — command acknowledge

```
[0]    0x11
[1]    sequence number being acknowledged
[2]    result code
[3]    command id, echoed
[4..5] resulting value of the target field (u16, target field's scaling)
[6..7] inline tag (u16) over (epoch || ext || result || cmd || value)
```

The acknowledgement is tagged under the command's `ext`, so an acknowledgement
captured on an earlier lap cannot answer a later command with the same low byte.

Result codes:

| Code | Meaning |
|---|---|
| `0x00` | accepted and executed |
| `0x01` | accepted; already executed (idempotent repeat) |
| `0x02` | rejected: sequence outside the accept window |
| `0x03` | rejected: bad tag |
| `0x04` | rejected: unknown command |
| `0x05` | rejected: unsupported argument |
| `0x06` | rejected: busy |

### Command vocabulary

| Id | Command | Matter counterpart |
|---|---|---|
| `0x00` | no-op / ping | — |
| `0x01` | set boolean | On/Off Off, On |
| `0x02` | set level | Level Control MoveToLevel |
| `0x03` | set setpoint | Thermostat setpoint |
| `0x04` | set mode / enum | Thermostat SystemMode, Fan Control FanMode |
| `0x05` | identify | Identify |
| `0x06` | send the descriptor set now | — |
| `0x07` | report schema id | — |
| `0x08-0x7F` | reserved | |
| `0x80-0xFF` | vendor-private | |

**The "Matter counterpart" column is the bridge's reverse path, and it is the
only one.** A Matter `On/Off` write, an MQTT command topic and a host API call
all land here, as page `0x10` with the idempotency rule below intact. A bridge
does not get a command vocabulary of its own — the third column of this table
*is* the mapping, in the same sense that section 7's Matter column is the
mapping for values, and a second vocabulary would be a second thing to keep in
agreement with this one. The consequence is worth stating positively: **the
inbound half of the bridge is specified here, not in the bridge**, and adding
a protocol to it adds rows to no table at all.

### Idempotency, stated as a rule

The node keeps `last_ext`, the extended sequence of the last command it
answered (its low byte is the wire's `last_seq`), and the `result` it produced.
Before rule 1 it extends the received `seq`, from `d = delta_u8(seq, last_seq)`,
split symmetrically: `d` in 1..127 is **ahead**, `ext = last_ext + d`; `d = 0`
is a **duplicate**, `ext = last_ext`; `d` in 128..255 is **behind** by `256 - d`
(1..128), `ext = last_ext - (256 - d)` — unless that would go below zero, which
can only happen on the first lap, where `ext = last_ext + d` is `seq` itself.
Before adoption `ext = seq`. This uses only public state, so it tells an
observer nothing the order below protects.

1. Verify the tag first, under that `ext`. A bad tag is rejected with `0x03` and
   **changes no state**, including `last_ext`.
2. If `ext == last_ext`, **re-send the stored acknowledgement and do not
   execute again.** Same sequence, same effect. This is what makes a retried
   "AC on" safe.
3. Otherwise accept if `ext - last_ext` is in 1..127 — as far ahead as eight
   bits can say unambiguously, so a sender that lost a long run of
   acknowledgements is still accepted. The window does not have to stop a
   replay: the tag does, because it covers `ext`. So, case by case:
   - **ahead 1..127**: accepted and executed;
   - **0**: a duplicate, rule 2;
   - **behind 1..128**: verifies only if that command really was sent at that
     `ext`, and is rejected with an authenticated `0x02`, so the sender learns
     it is stale;
   - **anything else** — a command from an earlier lap whose low byte is back
     in range, or a sender 128 or more ahead — is extended to the wrong `ext`
     and fails rule 1: `0x03`, or silence under backoff. A sender must
     therefore never run more than 127 ahead of the last acknowledgement it
     received. One that did is locked out while it keeps counting forward,
     and the remedy is an epoch advance.
4. On power-up `last_ext` is unknown, and the node adopts the sequence of the
   first command that passes the tag check **in the current epoch**, as
   `ext = seq`. That is correct because a sender starts every epoch at `ext = 0`,
   and a node reboot advances the epoch (ADR 0009), so adoption only happens at
   an epoch's start. Setting the current epoch again keeps `last_ext` and the
   stored acknowledgement; an older epoch is refused. **A node that misses the
   whole first lap** (no command with `ext` below 256 reaches it) can never
   adopt: every later command fails the tag under `ext = seq`. The remedy is an
   epoch advance, after which the sender starts again at 0.
5. **The extended sequence never wraps.** A command whose `ext` would be above
   65408 (`0xFFFF - 127`, within one window of 65536) is rejected with `0x02`
   and counted, and executes nothing. Accepting 65408 leaves `last_ext + 127 =
   0xFFFF`, so the inference never reaches a counter value twice. That is 65409
   sequences per epoch (`ext` 0..65408); a sender that reaches the end must
   advance the epoch.

Step 4 is where the epoch earns its four bytes even on a node with no
confidentiality and no privacy: the tag covers the epoch, so a command captured
yesterday and replayed after a reboot fails verification instead of being
adopted as a fresh sequence. A command-only node still needs the epoch. Inside
one epoch the extended sequence does the same job: with the tag over the
eight-bit `seq` alone, a command would become valid again once the stream had
moved 192 past it.

This rule is `radiant_profile_cmd_on_command()` in
`radiant/src/profiles/radiant_profile_command.c`, which applies it in that
order — tag, duplicate, window, execute — and `radiant/tests/src/test_command.c`
exercises each rule. The Python mirror has the page layouts only.

### The honest limit on a 16-bit inline tag

Two bytes is what fits. A forgery attempt succeeds with probability 2^-16, and
the attacker must guess a tag for a sequence number inside the accept window,
which the idempotency rule caps. The node must therefore **rate-limit *failed*
tag verifications, with exponential backoff**, and log rejections — at which
point a forging attacker is a detectable flood rather than a quiet success.
`radiant_profile_command.c` keeps that backoff: a failed tag moves only the
backoff counter, and an accepted command clears it.

Rate-limiting *accepted* commands does nothing: an attacker brute-forcing a
16-bit tag produces 65535 rejections for
every acceptance, so 99.998% of the traffic being throttled is the traffic the
accepted-command limiter never sees. Throttle the failures.

The backoff has a price: while it runs the node drops every command unchecked,
the owner's too. The block starts at 100 ms and doubles with each failure. With
a 16-bit tag it grows to 819.2 s, so a stranger who sends one forged frame as
each block ends can keep the owner out for as long as they stay. That is the
trade: a shorter block would let the tag be guessed. With a 64-bit tag guessing
is hopeless anyway, so the block stops at 800 ms and is over within a second of
the last forged frame. That is shorter, not a cure: one forged frame every 0.8 s
still keeps the node deaf. Where a long lock-out matters, use a long-range
control channel.

On a node that listens in response windows, a forged frame also wastes the
window it lands in. An accepted command leaves two windows open, so after two
forged frames the node is closed, block or no block, until it calls
`radiant_profile_cmd_expect()` again.

A node that needs a full-strength inline tag would need payloads longer than 8
bytes, and **on the 1 M PHY there is no mechanism for those**: byte 3 of an ANT
frame is a control byte, not a length — see
`docs/decisions.md#adr-0005` and section 11 below. Two
bytes is therefore not a trade-off a 1 M node can decline; **it is the limit**,
until some measured way of putting a longer frame on the air exists. Rate
limiting and logged rejections are the whole mitigation there, and a deployment
that cannot accept 2^-16 per attempt has no answer on 1 M inside this envelope.

**The long-range PHY has a length field.** RadiANT defines its own length field
for `RADIANT_FRAME_CFG_LR` (ADR [0007](decisions.md#adr-0007)),
permitted there and only there because no stock receiver can hear that PHY at
all. That argument does not carry over to the 1 M format. So:

**On an LR control channel the inline tag is 64 bits; everywhere else it stays
16.** The covered bytes are the same six either way — page number, sequence,
command, target, argument — so the tag grows off the end and no field in front
of it moves. Page `0x10` is 8 bytes on 1 M and 14 bytes on LR, and the same for
page `0x11`.

Three things about that are worth stating so they are not re-argued:

- **The width is the channel's, never the node's.** A 64-bit tag does not fit in
  an eight-byte ANT frame, and a node that could choose 16 bits on a channel that
  fits 64 would be choosing to be forgeable for no saving. It is a function of
  the frame configuration and there is nothing to negotiate.
- **It changes what the rate limit is for.** At 2^-16 the backoff below is
  load-bearing and is the whole mitigation; at 2^-64 it is belt and braces. This
  is the difference between a defensible actuator path and a rate-limit-mitigated
  one, and it is the reason a real actuator should be on a control channel.
- **The paragraph above governs the 1 M case**, which is most nodes. Two bytes
  is the limit there.

`radiant_profile_cmd_tag_bytes()` returns the width for a frame configuration:
`RADIANT_PROFILE_TLM_CMD_TAG_LR` (8 bytes) on `RADIANT_FRAME_CFG_LR`,
`RADIANT_PROFILE_TLM_CMD_TAG_STD` (2 bytes) everywhere else.

The command page is also why a spread MAC is not enough on its own: a spread
MAC lets an attacker inject up to one window of forged data before detection,
which is acceptable for telemetry and wrong for anything that actuates. See
`docs/radiant-security.md`.

### Response slots — when the node is listening, which is the whole of the latency

The page above says nothing about *when* a command can arrive, and without that
the idempotency rule solves only the cheaper half of the problem. A command
reaches a node only while the node's receiver is on. For a periodic node that is
near its own transmit slot, so actuator latency is bounded by the channel period;
for the sparse air-conditioning node of section 1 it is bounded by the heartbeat,
which is up to 60 s.

**The fix is not a shorter period.** Running a control channel faster multiplies
duty across the 99 % of slots in which nothing is commanded, and it does so on
the merged RF 57 window every other channel shares — which is this link layer's
load-bearing property and the last thing to spend on an idle actuator.

Instead the node keeps its period and opens a **downlink sub-slot at a fixed
offset inside it**. Section 6's schedule block announces that window's
interval, phase and dwell; this section is what opens it.

- **The interval is not the period**, and that separation is the point. A node
  at a 2 s heartbeat may announce a 1 s downlink interval without changing
  anything it transmits. Latency and duty become two knobs instead of one.
- **The phase is recomputed for every transmission of the schedule frame.** A
  node that encodes its descriptor set once still announces a live window: the
  cost is rewriting one 16-bit field on the way out rather than re-encoding the
  set (section 6).
- **The node listens only when it expects a command.** An always-open window at
  the announced cadence is the receive duty this design exists to avoid, so
  arming is explicit and consumable (`radiant_profile_cmd_expect()`). An
  accepted command keeps at least two further windows open
  (`RADIANT_PROFILE_CMD_RETRY_WINDOWS`), which is what makes a retry free in
  the sense the idempotency rule means: a receiver whose acknowledgement was
  lost retries into a window that is still open. A repeat (or a stale command
  answered `0x02`) opens them again, but only twice per accepted command
  (`RADIANT_PROFILE_CMD_RETRY_TOP_UPS`). Otherwise a stranger replaying one
  recorded command could keep a coin-cell node listening and answering forever.
- **The cost is node receive current and nothing else.** No extra transmission,
  no extra airtime, and no change to any other channel's window. 500 µs of
  listening every 2 s is 0.025 % duty.

**A control channel is coded S=8 on the long-range PHY.** That is a
configuration convention rather than radio work: at eight bytes an S=8 frame is
~1.23 ms against a period measured in hundreds of milliseconds, so airtime is
not the latency problem here and never was — slot placement is. What S=8 buys is
the link budget an actuator at range needs and, through the length field, the
64-bit tag above. The two arrive together or neither does.

**What this is worth, stated honestly.** The worst case is one downlink interval
and the mean is half of one, against a worst case of one channel period or one
heartbeat without it. A missed slot costs exactly one further interval — not one
period — which is the number a rider or an occupant would actually feel.
**None of it is available to an ANT+ compatibility profile.** FE-C cannot change,
so a Zwift resistance command still waits for the next FE-C slot; everything here
is available only to RadiANT-native control device types.

The mechanism lives in `radiant/src/profiles/radiant_profile_command.c`, the
announcement in `radiant/src/profiles/radiant_profile_schedule.c`, and the slot
placement is an ordinary bounded
receive window through `radiant_sched_request_rx()` — **no new scheduler slot
kind**, because a response slot has a format, a filter, an rf index, an open and
a close, which is precisely what an RX window is. Posting it as one also lets
several nodes' response windows merge into a single armed window, which a
dedicated kind could not do.

---

## 10. Where the code lives

Encode and decode live in `radiant/src/profiles/` and are mirrored in
`tools/ant_pages.py`. That is the same split the ANT+ pages use, and it is what
makes the envelope **host-testable with no board**: the Python encoders and
decoders check each other in `tools/test_ant_pages.py`, and the same vectors
feed the C tests in `radiant/tests/src/`. `native_sim` runs only on Linux, and
a DK run is a heavier loop, so the Python mirror is the fastest layer a
developer can iterate against.

| File | What it is |
|---|---|
| `radiant_profile_bits.c` | The MSB-first packer, and nothing else. Its own file because its vectors are the shared contract |
| `radiant_profile_telemetry.c` | The descriptor codec (plain and sealed), the descriptor authentication frame, receiver-side frame assembly, the data pages, the command-page layouts |
| `radiant_profile_sched.c` | Which page goes in the next message slot: the 119/120/121 interleave, the consecutive descriptor set, the sparse cadence, the client seam, and the downlink re-phase hook |
| `radiant_profile_schedule.c` | The schedule frame and the clock-accuracy nibble: validation, pack, unpack, re-phase, and handing the announced clock to the channel |
| `radiant_profile_command.c` | The section 9 state machine, the backoff, and the response slots |
| `radiant_profile_handoff.c` | Page `0x12`: codec, built from a tracked channel, applied to a new one |
| `radiant_profile_freq.c` | Page `0x13` and the frequency choice behind it (ADR 0012) |
| `tools/ant_pages.py` | Every page layout above, the descriptor authentication frame, the page scheduler, the handoff and frequency-move codecs, and the section 7 vocabulary as a table a host can look a quantity up in. It does not mirror the command state machine or the downlink re-phase |

All but the last are under `radiant/src/profiles/`, with headers in
`radiant/include/radiant/`. `docs/decisions.md#adr-0002` draws its
read-scope line at the profile code: the link layer is strict, the profiles
pragmatic. The profile code reaches the link layer only through its public API
(`radiant_channel.h`, `radiant_sched.h`), and nothing in this envelope was
written from a gated document — it is the project's own specification.

**The scheduler is shared, and this device type is not its only client.** The
ANT+ compatibility profiles (`0x78`, `0x0B` and the others) need the same
interleave with their own pages inserted into the rotation, and two
implementations of one cadence rule is one implementation and one drift. So a
client profile family registers a claim callback and gets first refusal on the
slots the rotation would have filled with a data page. It is never offered
message 119, message 120 or a descriptor frame — those three *are* the cadence
rule. A client with no descriptor of its own configures none and gets the
interleave with the descriptor slots simply absent.

`tools/ant_pages.py` is also shared with the sibling `zephyr_aerosense`
project.

---

## 11. Explicitly not in v1

- **A dedicated CdA profile for the aero sensor.** The generic envelope is how
  it ships first. A device type is worth claiming only once its fields have
  settled, and claiming one early is how a registry fills with entries nobody
  implements.
- **Payloads longer than 8 bytes on the 1 M PHY.** **There is no length
  byte**: Spike B part 2 measured byte 3 as a control byte whose low bits are
  not a length either (`0x0A` reads 10 there and `0xA2` reads 2, both carrying
  eight payload bytes), across 3,104 CRC-valid frames. See
  [`evidence/spike-b-results.md`](evidence/spike-b-results.md) and
  `docs/ant-radio-link.md`.

  So **how a longer payload would be expressed on air is unknown, and no
  measured mechanism achieves it.** No frame with a payload other than eight
  bytes has ever been on this bench's air
  ([record](evidence/spike-b-results.md#advanced-burst-again-and-why-it-still-proves-nothing-about-length))
  — advanced burst was enabled, the
  dongle accepted 24-byte blocks, and every one fragmented into three 8-byte
  packets. Bits 2:0 = `010` therefore has a *disproved* meaning rather than a
  measured one. Settling it needs a frame with a non-eight-byte payload
  actually on the air — two ends that both negotiate advanced burst, or a
  RadiANT transmitter emitting one deliberately and a receiver that can decode
  it — and until one exists, no replacement mechanism should be invented here.

  The envelope stays at 8 bytes for a reason that does not depend on the
  length reading: a longer frame lengthens the RX window for every channel
  merged into it, not just the node that asked for it. "Longer payloads later"
  is an **open question**, not a reserved capability the registry can hand
  out. The long-range PHY's own length field (section 9, ADR 0007) is the one
  exception, and it serves only the LR command tag.
- **Reserved transforms.** Frame 0 flag bits 5 (descriptor set encryption) and
  4 (v2 TESLA delayed key disclosure) are reserved, and so are the security
  pages `0x20-0x2F`. A receiver refuses the data of a node that sets bit 5 or 4.
  `X_CONF`, `X_AUTH` and the descriptor authentication frame are implemented,
  and opt-in: `CONFIG_RADIANT_SEC` defaults to n, and the plain encoder refuses
  every transform bit.
- **Any value in an unused reservation.** Every reservation in this document is
  populated with zeros in v1. That covers the transform bits and W on a node
  with no transform, frame 1's epoch on a node that neither seals nor takes
  commands,
  frame 0 flag bit 3, schedule-frame bits 42..47, and handoff frame 0 bit 31.
  `test_every_reserved_field_is_zero` in `radiant/tests/src/test_profiles.c`
  and `tools/test_ant_pages.py` asserts it for the descriptor.
- **An extended descriptor.** Field count 15 is reserved for one, and a
  receiver refuses a descriptor that announces it.
- **LE Coded S=2.** The schedule frame names coding rate 2, and the encoder
  refuses it; uncoded and S=8 are the only rates accepted.
- **A shipped `0x60` node or handoff sender.** The codecs, the scheduler and the
  command state machine are built and tested, but no application in `apps/`
  transmits device type `0x60` or broadcasts page `0x12`.

---

## 12. Sync handoff, page `0x12`

**This is the one page in this document that a node does not send.** Sections 1
to 11 describe a node's own envelope; page `0x12` is broadcast by a *receiver*,
about a node it is already tracking, for the benefit of a second receiver. It
is appended here rather than inserted at section 10 because it sits outside the
envelope, and because the code cites these section numbers.

### The problem it solves

A receiver that has never heard a node has to find it by searching, and a
search is a run of receive windows that must catch one of the node's
transmissions. With the wildcard short match (ADR 0022, the default on both
backends) one window matches every device number; the 24-bit address-set
build (`apps/dongle/long_match.conf`) walks 32 address sets on nRF, one dwell
each, and is only *certain* to have found every node in range after a full
sweep. Either way, discovery waits on windows and on the node's period.

`radiant/tests/src/test_handoff.c` runs both searches and a handoff against
the same mock radio and asserts that the handoff arms zero windows and lands
sooner than either; it prints the window counts and the virtual time to the
first slot ([figures](evidence/telemetry/history.md#section-12-guard-widening-and-the-sweep-figure)).
That is a mock-radio comparison, not a live two-receiver measurement.

None of that work is necessary if somebody already knows the answer. A receiver
that is tracking the node holds every parameter the second receiver needs, and
one page hands them over. The second receiver configures the channel, opens it,
and goes straight to tracking. **The sweep is skipped, not shortened** - zero
windows armed, and the first slot arrives within one channel period.

Persisted across a reboot, the same page is how a receiver re-acquires in one
channel period instead of one search.

### Layout - a two-frame set

Both frames carry page number `0x12`.

```
[0] 0x12                        page number
[1] handoff counter (u8)        the counter invariant of section 4
[2] (index << 4) | (count - 1)  frame index within the set; count is 2 in v1
[3..6] 32-bit field area, packed MSB-first exactly as section 6 packs a
       descriptor field area - bit offset 0 is the MSB of byte [3]
[7] tag space; zero when no transform is in use
```

**Frame 0 - who:**

```
bits  0..15  device number (u16)
bits 16..22  device type, 7 bits; the pairing bit is not handed over
bits 23..30  transmission type (u8)
bit      31  reserved, must be 0
```

**Frame 1 - when:**

```
bits  0..15  channel period, counts of 1/32768 s (u16); 0 is refused
bits 16..28  slot phase, 13 bits, in units of period/8192, measured from the
             t_sync of THIS frame
bits 29..31  clock accuracy code (below)
```

### Why two frames, stated as arithmetic

One 8-byte frame cannot hold it, and the margin is not close. Byte `[0]` is the
page number and byte `[1]` is the counter, both fixed by section 4, which
leaves six bytes - 48 bits. The parameters a receiver needs before it can open
a tracked channel are:

| Field | Bits |
|---|---|
| device number | 16 |
| device type | 7 |
| transmission type | 8 |
| channel period | 16 |
| slot phase | 13 |
| clock accuracy | 3 |
| **total** | **63** |

Identity and period alone are 47 bits, so a single frame has exactly one bit
spare and **no room for any phase field at all** - and phase is the entire point
of the page. Reserving byte `[7]` as tag space, which the second positional
invariant of section 4 requires of every RadiANT page, takes the usable area to
32 bits per frame, and 63 bits fit in 64 with one bit to spare.

So the page is a **set of consecutive frames** in exactly the sense section 6
already defines for the descriptor, for exactly the same reason, with the same
`(index << 4) | (count - 1)` encoding - moved to byte `[2]` so that byte `[1]`
can stay a counter and this page needs no third exception to the counter
invariant.

### Slot phase is relative, never absolute

**The phase is measured from the t_sync of THIS frame - frame 1 - and a
receiver that stores an absolute instant instead has written down a number from
somebody else's clock.** There is no shared time base between two receivers, so
an absolute slot time is not merely imprecise, it is uninterpretable.

Two consequences worth stating, because both are free and neither is obvious:

- The two frames need not be adjacent, and need not arrive in order. Frame 0 is
  timeless; frame 1 is self-dating. A receiver that loses frame 1 waits for the
  next one and loses nothing but the wait.
- The phase is a **fraction of the node's own period**, `period/8192` units,
  rather than a count of 1/32768 s. That is self-scaling: round-trip error is
  at most `period/16384` counts, which is 15 us at the 4 Hz ANT+ period and
  122 us at the longest period the field can express. Both are inside
  `RADIANT_CHANNEL_GUARD_MAX_US`, so the first window after a handoff is no
  wider than the first window after a sweep acquisition. A fixed-resolution
  count would have had to choose between covering a 2 s period and being useful
  at 4 Hz.

### Clock accuracy

Three bits, the same field and the same vocabulary the descriptor's schedule
block carries. It is the ceiling on the node's clock error, in ppm:

| Code | ppm | |
|---|---|---|
| 0 | 251..500 | **and the value to send when it is not known.** Worst case is the safe answer |
| 1 | 151..250 | |
| 2 | 101..150 | |
| 3 | 76..100 | |
| 4 | 51..75 | |
| 5 | 31..50 | |
| 6 | 21..30 | a 32 kHz crystal |
| 7 | 0..20 | |

The ladder is BLE's clock-accuracy encoding, adopted rather than invented: it
already spans exactly the range that matters here, from a coin-cell node
running its RC oscillator with no 32 kHz crystal at the top to a
crystal-referenced sensor at the bottom, and a second ladder that meant the
same thing differently would be a pure interoperability cost.

**The field widens the guard, and only widens it.**
`radiant_profile_handoff_apply()` opens the channel through the same
acquisition path a search uses, which resets the guard estimator, and then
hands the announced ceiling to `radiant_channel_clock_accuracy_set()` — the
same call the descriptor's clock nibble goes through (section 6), so a node is
treated the same however it was found. The ceiling can widen a receive window,
never narrow one: acting on somebody else's statement about a master costs
receive current at worst, never packets.

### The handoff page carries no epoch, and this is deliberate

**The handoff page carries no epoch.** It is the obvious field to add - a
receiver handing over everything else it knows would naturally include it, and
it would save a keyed recipient a search - and it must not be added.

For a hostless node the epoch **is** the boot counter. A slowly-incrementing
number visible on air fingerprints a device across sessions and defeats
per-boot device-number rotation (identity Tier 2, `docs/radiant-security.md`
section 4) on its own, which is why the compatibility beacon carries no epoch
either ([ADR 0008](decisions.md#adr-0008)).
This page is broadcast in the clear, so carrying the
epoch here would reintroduce exactly that leak through a different page.

A keyed recipient recovers the epoch by forward search against the key-group
hint - about 3 ms for a thousand boots - and an unkeyed recipient does not need
it at all. The cost of the rule is one field that would have saved 3 ms. The
sweep skip, which is the entire value of this page, is untouched.

The bit budget above is the enforcement: every one of the 64 bits is assigned,
so there is no space a four-byte epoch could quietly occupy, and adding one
would require a third frame and a visible format change rather than an edit.
`radiant_profile_handoff.c` states that as two `_Static_assert`s, which is where an
author who reaches for the space finds out it is not there.

---

## 13. Where the bridge is specified, and what it may not do

Like section 12, this section is outside the envelope and appended rather than
inserted, for the same reason: the section numbers above are cited from the
code.

**Everything a receiver does after decoding one of these pages is
[`radiant-bridge.md`](radiant-bridge.md)'s**, and the decision that shapes it is
[`decisions.md#adr-0010`](decisions.md#adr-0010).
That split exists because roughly half of a bridge — the sample bus, the sink
registry, the binding table, the radio coexistence budget, the flash budget — is
not about this envelope at all, and `docs/README.md` rule 1 says one fact lives
in one place.

What belongs *here* is the boundary, and it is three rules:

1. **Nothing above the profile decoder may put a byte on the air.** Section 2's
   rule 3. A bridge translates; it does not extend the format. If a
   mapping needs a value no page carries, the answer is a new RadiANT field on a
   RadiANT device type — a descriptor edit, which is what section 1 says this
   envelope exists to make cheap.
2. **The section 7 vocabulary is the bridge's input type, and its only one.**
   Every profile decoder — RadiANT `0x60` and the ANT+ compatibility profiles
   alike — produces `(type, value, exponent, kind)` records against that table.
   A sink that needs to know which profile a value came from has been handed the
   wrong interface.
3. **The section 9 command vocabulary is the bridge's reverse path, and its
   only one.** Every inbound protocol lands as page `0x10`, and the idempotency
   rule of section 9 is what makes "turn on the AC" safe to retry across a
   protocol translation that has no idea it is being retried.

The three bridge rules that constrain this envelope — section 2's rule 3, the
resolution of section 7's honest gap, and the sparse-versus-scan consequence
in section 8 — are stated at those places rather than collected here, because
that is where a reader hits them.
