# The bridge reference: how the text got here

Checked by: nothing — treat as narrative. This is a record of how
[`../../radiant-bridge.md`](../../radiant-bridge.md) changed. The reference
states the current design; this file keeps passages it no longer carries, moved
here unchanged (relative link paths adjusted), so the reasons are not argued
again. Each section names the reference section it came from, as of commit
a6f18c68, and is in the reference's section order. A passage cut from the
middle of a paragraph starts or ends mid-sentence; the reference now carries a
present-tense rewrite in its place.

---

## From section 1: "Matter earns its flash"

This used to be written as "Matter earns its flash", which was too weak. It is
not an argument for keeping Matter; it is the reason Matter is load-bearing
rather than additive.

## From section 1: "a change of emphasis, not of architecture"

That ordering is a change of emphasis, not of architecture.
[`decisions.md#adr-0010`](../../decisions.md#adr-0010)
makes MQTT normative **for values** and that is unchanged; what this adds is
that Matter is normative **for first run**, and the two were never in tension.
Survivability points the same way: the derived booleans reach an automation with
the broker down, and with the hub down entirely if client binding (section 8.4)
is in use.

## From section 2: the structural rule, and how it was amended

[`radiant-telemetry.md`](../../radiant-telemetry.md) section 2 rule 3 used to read
"the Matter/Zigbee bridge runs **on the host or the gateway**, never over the
air." That conflated two separate things, and this document is why the
distinction now matters:

- **"Never over the air" is the invariant, and it is unchanged.** A Matter
  cluster ID, an attribute ID, a ZCL identifier or an MQTT topic string never
  appears in an ANT frame. A RadiANT field ID does, and something translates.
  This is what protects a Garmin head unit, and it is absolute.
- **"On the host or the gateway" was never the invariant.** It was a statement
  about where the translation happened to run in v1. A combo node running
  `radiant` + OpenThread on one chip translates in exactly the same place
  in the *logical* stack — above the profile decoder, below the network — and
  the fact that it is the same die changes nothing on the air.

The amended rule 3 separates them. Everything in this document sits strictly
above the profile decoder, and nothing in it may add a byte to an ANT frame.

## From section 4: the binding_changed review finding

  only marks its shadow and lets the CHIP thread act. Review 2026-11-05 found
  the MQTT sink publishing from here under a `K_FOREVER` mutex, which a wedged
  broker turned into up to 10 s per send on the thread that polls every self
  channel.

## From section 5: binding persistence history box

> **History.** Until 2026-11-26 this section said the table "is specified to be
> persisted and is not yet" (corrected 2026-08-15 from an earlier "and it is
> persisted" that the code never matched). Every reboot lost every binding and
> each re-pair minted a new `uuid`, hence new MQTT topics, and a restored Matter
> endpoint stayed unreachable until someone pressed `sw0`.

## From section 6, publish pacing: change-only rule outputs

a bound source, and afterwards only on change. Before 2026-11-26 they were
posted on change only, so an idle trainer or a strap that was never worn
produced no record, and neither Matter nor MQTT discovery ever learned the
output existed: no endpoint until first use. A Matter attribute holds its

## From section 7.2: the ADR 0013 amendment and the 2026-11-03 enforcement notes

So the architectural rule was:

> **Scanning is a bounded pairing state, not a running state.** Once a sensor is
> bound the bridge tracks it, and gives ~95 % of the radio back to Thread.

Enforced, not merely intended: the sink layer refuses to arm a wildcard sweep
while a Thread session is up, except inside a user-initiated pairing window
with a hard timeout. That is the same rule as "binding is opt-in" from section
5, arrived at from the other direction.

> **Amended by [ADR 0013](../../decisions.md#adr-0013) for
> the combined USB + Thread build.** Zwift keeps a background-scan channel
> open for the whole session (networks 0/1/2, torn down and rebuilt every
> 4–5 s, USBPcap-captured), so the premise above — that scanning is a state
> only a *user* enters — is false for that build, and the rule as written
> would leave Matter dead for the whole ride. There, the elastic side
> inverts: **a tracked slot is inviolate** (tracked RX, master TX and any
> acknowledged-data reply are reserved as a unit and never displaced), and
> **the second stack's slice comes out of the sweep instead**, yielding
> wherever MPSL's extension grant says to rather than at a configured point.
> The rule as written still stands for the hostless bridge of this document,
> which has no host putting a scanner in it.

> **And the hostless bridge enforces it again, as of 2026-11-03** (§10.1b).
> For a while its self channels searched whenever they were not tracking —
> with no window open, after any dropout, after any search timeout — so
> "scanning" had quietly become a running state there too. Now an unpaired
> self channel does not search outside the pairing window at all. **One
> running search remains:** a paired sensor that is absent keeps its pinned
> channel searching, and radiant's search is one shared sweep, so that keeps
> the whole 32-set sweep running (plus the revisit dwells) until the sensor
> returns or is evicted. Under MPSL the sweep is the elastic consumer
> (ADR 0013), so it yields to Thread; it is still radio-on time. A named-only
> search has no reason to visit any set but its own, and restricting the
> round robin to those sets is the follow-up that would make this bounded.

## From section 8.1: the treadmill gap before the equipment rule

It also closes a gap that was invisible until a treadmill existed. **"Bike in
use" is driven by the `0x30` energy accumulator, which the FE-C adapter posts
only from page 25 (Specific Trainer Data).** A treadmill sends page 19 instead,
which nothing in this tree decodes — so before this rule a bound treadmill
published a speed and a state enum and asserted no activity at all. The state
enum had been on the sample bus since the FE-C decoder landed and
`rules_want()` accepted only `ACCUMULATING` samples and
`RADIANT_FIELD_HEART_RATE`, so nothing read it.

## From section 8.1: the equipment clear dwell's old 5 s default

`CONFIG_RADIANT_BRIDGE_RULES_EQUIPMENT_CLEAR_S` (default **30 s**; it was 5 s
until 2026-11-26), so that a runner stepping off for a drink does not flicker a
gym display. 5 s was too short for a trainer: FE-C trainers report READY
whenever cadence is zero, so In Use cleared at every traffic light and every
interval rest. `STALE` still
overrides both, immediately,

## From section 8.1a: the pressure row's old kPa encoding

whose unit is **pascals** x 10^`Scale` (§2.4.5.5) and not kPa — the row once
wrote whole kPa and `Scale = 2`, which a conformant controller reads as 1/10
and 1/1000 of the true pressure. Both are below.

## From section 8.1a: the battery row before it resolved to the primary endpoint

#### The battery row now does what it always said it did

`device_type = 0` means "cluster only, on the binding's own endpoint", and until
this change the endpoint allocator called through unconditionally, so a battery
field allocated its **own** endpoint with `device_type = 0`. In Matter that is a
bridged node with no device type and a single Power Source cluster — a phantom
entity in every controller, sitting beside the real sensor and reporting its
battery as though it were a separate thing in the house. Harmless in a table
nobody rendered; not harmless once a CHIP stack is behind the seam.

A `device_type == 0` row now resolves to the source's **existing primary
endpoint**

## From section 8.2a: the unnamed-endpoint defect

§8.2's own argument creates a problem it does not answer. **All five derived
booleans are Matter device type `0x0107` Occupancy Sensor** — *worn*, *active*,
*at rest*, *zone 2*, and FE-C's *in use* — so a controller shows one sensor as
four or five entities whose type, clusters and attributes are identical. The
**NodeLabel is the entire difference between them**, and it was
`3f2a91c40e77b21205`: `MatterBridgedDevice` serves only Reachable, UniqueID,
NodeLabel, ClusterRevision and FeatureMap (VendorName and ProductName are not in
its attribute list and it is vendored), the only production bind site passes
`NULL` for a label, and the bridge fell back to the UniqueID. The MQTT plane had
the same defect from the same cause, as `RadiANT 4`.

## From section 8.2a: the rename-budget review finding

   bounded per boot, and the bound is enforced rather than argued (security
   review 2026-11-22: the
   old text called it bounded while a transmitter spoofing a bound trainer's
   channel ID and alternating page 16's equipment type drove one write per
   endpoint per second):

## From section 8.2a: "Correction: suffixing only the occupancy five was wrong"

**Correction: suffixing only the occupancy five was wrong, and the bench
measured it.** The first version of this section argued that no other field
needed a suffix, because a temperature endpoint is already a Matter Temperature
Sensor and an HA entity with `device_class: temperature`, so a tail would only
repeat what the type says. Running the composer against a real heart-rate strap
(`#8265`) and a real FE-C trainer (`#52233`) produced **four collisions**:

| composed name | the two series that shared it |
|---|---|
| `Power 52233` | event count (`0x36`/`0x01`) and energy (`0x30`/`0x02`) |
| `Indoor Bike 52233` | equipment type (`0x40`/`0x0D`) and event count (`0x36`/`0x01`) |
| `Indoor Bike 52233` | equipment type (`0x40`/`0x0D`) and FE state (`0x40`/`0x08`) |
| `Heart Rate 8265` | beat count (`0x36`/`0x01`) and beat time (`0x37`/`0x02`) |

The argument fails twice. **The type often does not disambiguate** — a strap
posts a beat count and a beat time beside its bpm, and all three composed to the
bare base name. **And sometimes the type is the same type**: common pages
`0x21`, `0x27` and `0x28` were *all* `RADIANT_FIELD_TEMPERATURE` on one source,
so those three Matter endpoints shared a name *and* a device type — precisely
the case §8.2a exists to prevent. (Page 84 no longer produces that case: `0x27`
and `0x28` are minimum and maximum operating temperature, not the present
temperature, and are now decoded but never posted — `radiant_common_adapter.h`.
Their `suffix_names[]` rows stay, because the ids are reserved rather than
retired.) The names this replaced (`RadiANT 1`,
`RadiANT 2`) were ugly but **unique**, so shipping that version would have
traded a readability bug for a correctness one.

## From section 8.2a: the ENUM_GENERIC routing defect

**One rule-engine consequence, and it was a real defect in waiting.** The
equipment type is a second `RADIANT_FIELD_ENUM_GENERIC` series on the same
source as the FE state, and `radiant_rules.c` routed *every* `ENUM_GENERIC`
sample into the occupancy rule — where code 19 is "not IN_USE" and would clear
the output from under a runner still on the belt, four times a second. That
file now discriminates on `field_id` as well as `field_type`. It is the same

## From section 9.1: the field-id collisions, measured, and the Matter-plane fix

profile block. Measured on real hardware, nine collisions in one 210 s capture:

```
strap #8265   id 0x00 = computed bpm  AND "worn"
              id 0x01 = beat count    AND "active"
              id 0x02 = beat time     AND "at rest"
trainer #52233 id 0x00 = active power AND "worn"
```

Keyed on the bare id, each pair shared one state topic, one `unique_id` and one
bit of `announced` — so a strap published its heart rate and its worn boolean to
the same topic, alternating a bpm with a 0/1, and only whichever field arrived
first was ever announced to Home Assistant. The derived samples are the ones
that do not own the id space, so they are the ones that move; every other topic
is unchanged.

**The Matter plane had the same collision.** This section used to say it could
not, because `radiant_matter.c` maps only OCCUPANCY, TEMPERATURE, HUMIDITY,
PRESSURE and BATTERY_SOC. But an Environment sensor's temperature is
profile-block id 0, the id WORN is posted on, so WORN was written to the
temperature endpoint, or turned it into an occupancy sensor when it arrived
first. Since 2026-11-24 the Matter plane keys endpoints and deadbands on
`(source, field_id, field_type)`, the WORN rule skips a source bound as
Environment (device type 0x19), and a measured endpoint's persisted UniqueID
carries its field type (`<key><id>t<type>`, 21 characters). Derived endpoints
keep the 18-character `<key><id>` form, so the occupancy endpoints a controller
already knows are adopted unchanged. A measured endpoint stored by an older
build is not adopted. It stays as an orphan until the bridge runs out of device
slots, and then the oldest unclaimed restored endpoint is removed first
(`ant_bridge.cpp`, `CollectOrphanIfFull()`).

## From section 9.2: the announced[] width defect

**A discovery message is sent once per `(source, field_id)`, and the bookkeeping
for that was narrower than the thing it indexed.** `announced[]` was a
`uint32_t` guarded by `field_id < 32`, while §3's allocation runs to `0x3F` —
so **the entire common-page block (`0x20`–`0x3F`) was never announced at all**.
Page 84's temperature, humidity and pressure published their values to topics
Home Assistant had never been told about, no entity was ever created for them,
and the broker discarded the lot. Nothing failed and nothing logged: the guard
simply skipped. It is now a `uint64_t` with a `BUILD_ASSERT` tying its width to
`RADIANT_FIELD_ID_COMMON_MAX`, because a bitmap narrower than its index should
be a build error rather than merely correct on the day it was written.

## From section 9.3a: the expire_after measurement on the bench

Measured on a real Wahoo #52233 and a real strap #8265, by logging the composed
discovery JSON on the bench (there is no broker here, so until that log existed
this payload had never once been read on hardware):

```
{"name":"Indoor Bike 52233 Speed", ... "expire_after":1}
{"name":"Heart Rate 8265 At Rest", ... "expire_after":1}
```

Both are wrong, for the **same** reason in two disguises: `expire_after` was
computed from the channel period for *every* field, as if every field repeated
on every message. Two classes of field do not.

| class | how it actually repeats | what period × 3 gave it |
| --- | --- | --- |
| derived (`RADIANT_SAMPLE_DERIVED`) | on debounced state **change** — minutes, or never | 1 s |
| rotated (`RADIANT_SAMPLE_ROTATED`) | once per **page rotation** — ~1 s on FE-C, one message in 121 for a common page | 1 s |
| everything else | every message | 1 s, correctly |

A heart-rate strap's bpm is on every main page, so its expiry is right. An FE-C
trainer carries speed and FE state on page 16, power and event count on 25,
energy on 26 and equipment type on 54 — so Home Assistant would have greyed out
the trainer's **entire entity set between the trainer's own pages**, forever,
and the occupancy booleans one second after each change.

Both now omit the key. That is the honest answer rather than a guessed longer
one, because §9.3's *second* level already covers "this sensor is gone" through
the per-binding availability topic — which is driven by `RADIANT_SAMPLE_STALE`
and does not depend on any field's update rate.

## From section 9.3b: the liveness measurements

`radiant_liveness.c` made the identical mistake and it was louder. Its expiry
was **per field**, at 3× the channel period, so on a 4 Hz FE-C channel every
one of the trainer's fields expired between its own pages and was re-armed by
the next one. Measured: **165 STALE records in 150 s**, every one from the
trainer's two sources and *not one* from the strap on the same bench. Because
§9.3's per-binding availability topic is driven from STALE, a perfectly healthy
trainer flapped its whole device offline and back **once a second**.

The quiet that matters belongs to the **source**: nothing from it at all for 8×
its period. A page rotation is still traffic, so it cannot fake that, and the
out-of-range guarantee for a strap is unchanged. When a source does go quiet
every tracked field of it is posted stale, so sinks still learn per field.

**Why 8×, not 3×** (2026-11-26). Liveness hears *samples*, not frames, so a
page no adapter decodes is silence. An FE-C treadmill rotates 16, 16, 19, 19,
17 and only page 16 posts, so its source is quiet for 4 periods (1.0 s) on
every rotation, past 3× (0.75 s). On the nRF54L15 Matter image a sim treadmill
heard at 100 % went STALE every ~5 s. Each STALE forced In Use false, so the
30 s equipment clear delay collapsed to 2 s after the machine stopped. 8× is
the count after which the ANT channel itself raises `RX_FAIL_GO_TO_SEARCH`
(`RADIANT_CHANNEL_RX_FAIL_TO_SEARCH`), so "gone" means the same thing above and
below the bus. A strap out of range is now reported after 2.0 s instead of
0.75 s.

Two other things fell out of the same sitting:

- `RADIANT_LIVENESS_FIELDS_PER_SOURCE` was **4**, sized in its own comment on
  the HR adapter's three fields. `radiant_power_adapter.c` publishes **six** on
  one FE-C source. Measured `no_slot 64, tracked 7`: two of the trainer's six
  fields were not being watched at all and would not have been reported if it
  had been unplugged. Now 8.
- That `no_slot` counter existed but **nothing printed it**, which is why the
  gap survived. `bridge_pump.c` now logs it every sweep alongside `tracked`.

## From section 9.4: the broker-stall measurements and the A/B

The CONNACK wait was bounded for exactly that reason, and its comment says so.
The guard was in the wrong place: **`mqtt_connect()` itself blocks**, doing the
TCP handshake synchronously, and against an unreachable broker it returns
`-ETIMEDOUT` only when the stack gives up. Measured on this bench with no Thread
parent and the placeholder address: **one attempt per sample, 3.0 s each,
indefinitely**, against sensors producing roughly eight samples a second. The
bus drained at about a thirtieth of its input and the ring dropped the rest —
the precise outcome the bounded wait was written to prevent, reached one line
above it.

The collateral is the part worth remembering: in a 240 s capture with a real
strap on air, **not one derived occupancy boolean was ever posted**, because
`radiant_rules.c` never saw a coherent accumulating series. A defect in the MQTT
sink silently disabled §6's rule engine, and would equally have starved the
Matter sink in a build carrying both.

So a failed attempt is now spaced by a **doubling backoff, 5 s to 5 min**, and
costs one comparison per sample rather than a TCP timeout. A broker that is not
there yet — the normal state throughout Thread attach — cannot hold the bus
down. An unparseable broker address goes straight to the cap, since it cannot
start working.

The backoff bounded how *often* the drain thread stalled, not for how long:
each attempt still held the sink's lock for the whole 3 s, and the sample path
waited on that lock forever. So the connect has moved to the MQTT keepalive
thread, which **releases the lock while it blocks**. The sample path now only
requests a connect (the keepalive picks it up within 500 ms) and declines
rather than waiting while one is in flight. The cost is that the sample that
asked is not published, where the in-line connect published it once it
succeeded.

A/B on this bench, 2026-11-06: nRF54L15 DK as the bridge, no Thread parent
(so every attempt fails at the 3.0 s TCP timeout), two simulated HR straps at
~12 samples/s. Three 60 s windows each:

| | `max_pub_ms` | bus `dropped` (cumulative) | connects attempted |
|---|---|---|---|
| before | 3001 / 3001 / 2834 | 22 / 28 / 31 | 4 / 5 / 6 |
| after | 1 / 1 / 1 | 0 / 0 / 0 | 4 / 5 / 6 |

`max_pub_ms` is the worst wall time of one MQTT `publish()` per window,
including its wait on the lock. It is printed on the sink's 60 s stats line
alongside the bus's `posted`/`dropped`. Attempts kept the same backoff pace
after the change, so connects still happen, just on another thread. With the
straps switched off and one evicted, attempts still fired at that pace with
the bus silent, driven by the owed "offline" alone.

---

## From section 10.1 rule 2: the amendment from "zero per-person retention"

   **Amended for section 6.3.** This rule read "**zero** per-person retention",
   and the heart-rate histogram would have violated it silently — which is
   exactly the kind of quiet breach the rule exists to catch, so it is amended
   openly instead. The amended test has three parts, and the histogram passes
   all three:

## From section 10.1a: the double-bind bench observation and the fix's first version

Rule 1 governs what may **bind**. It says nothing about a device binding
*twice*, and until this was measured, nothing stopped it.

Observed on the bench with the real Wahoo #52233: it was acquired on channel 6,
and 47 s later a rotating channel 7 acquired **the same device** and bound it
again. `radiant_binding_bind()` de-duplicates — it returned the existing source
rather than a second row — so the binding table stayed correct and all of the
damage was above it:

- **a self channel is scarce** (`CONFIG_ANT_DONGLE_SELF_CHANNELS`), and one
  spent on a device already being received never searches again. Directly
  measured: a second real FE-C master, transmitting at 4 Hz throughout, was
  **never acquired** — the channel that would have found it was holding a
  duplicate of the trainer;
- `ant_bridge_channel_bind()` **resets every adapter** for the source, by
  design, so the re-bind silently zeroed the trainer's energy integral and
  event-count accumulators mid-session;
- `radiant_bridge_binding_changed()` fires again, re-arming every sink's
  per-binding state.

A channel now declines a device another channel already receives. **Declining
alone is not enough**, and the first version of the fix proved it: a channel
that declines is still `TRACKING` that master, and a tracking channel never
reaches the search timeout that drives rotation — so it sat on the duplicate
for the whole run, logging once a second and searching for nothing. The caller
therefore rotates it away explicitly.

After the fix, with the same two trainers on air: the second master **binds**,
and the declines fall from a continuous 1 Hz drip to four, each followed by a
rotation.

## From section 10.1b: the three defects of wildcard self channels

Until 2026-11-03 a self channel kept its **wildcard** channel ID after binding.
Three defects followed from that one choice:

- **a dropout re-searched for any device of the type**, and a search timeout
  *unbound* the channel and rotated it to another profile (review NEW-O6-1). A
  paired trainer that slept through lunch came back to a channel that had
  forgotten it, and only a new pairing window could rebind it;
- `af3031e`'s mismatch check unbound a channel that reacquired a **stranger**
  of the same type, and with the window closed the channel then stayed on the
  stranger, dropping its traffic, until something else happened;
- **binding rows were never freed** (`radiant_binding_unbind()` had no caller),
  so the ninth distinct pairing failed with "binding table full".

Zwift does not have any of these, and the USB captures say why

## From section 10.1b: the cost paragraph's 32-set figures

The cost, stated exactly. Outside the pairing window there is no discovery.
An **absent** pinned sensor, though, keeps its channel searching, and radiant's
search is one shared sweep: while it is absent the whole 32-set sweep runs, and
its own set is revisited on top (settling at one extra 260 ms dwell per 8.3 s
sweep). Under MPSL the sweep yields to the other stack (ADR 0013), so this is
radio-on time rather than lost Thread slots, but it is not the bounded pairing
state §7.2 asks for. See the note there for the follow-up.

## From section 11: the silicon table before the Matter images were linked

| nRF52840 (1 MB flash / 256 KB RAM) | Fits | **Very tight.** OpenThread plus a Matter stack already runs near the flash limit before `radiant`, MPSL and USB are added. Expect to trade away OTA, or need external flash the dongle form factor does not have |
| nRF5340 | Comfortable | Comfortable — the network core runs 802.15.4 and MPSL, the application core runs Matter |
| nRF54L15 (1.5 MB NVM / 256 KB RAM) | Comfortable | Workable, and it is the part already on this bench |

## From section 12: why Matter is phase 4, and what was outstanding

**Phases 4 and 5 used to be the other way round, and that was an ordering
bug rather than a preference.** MQTT runs over Thread, and Matter commissioning
is how the device gets onto Thread (section 1) — so the old phase 4 could not
have been demonstrated without the old phase 5 already existing. The only way to
have shipped MQTT first would have been to build the out-of-band provisioning
path first, which is the escape hatch and not the product.

Putting Matter first also front-loads the flash ceiling, which is the second of
the two risks this ordering exists to retire early, and it means the first
demo is the zero-install one.

**Temperature, humidity and pressure add no phase, and that is the test of
§8.1.** They are three rows in a table phase 4 has to build anyway, reachable
from any `0x60` node whose descriptor announces them, so the Matter half costs a
table edit. The prediction held: the ANT+ side of §8.1a — the Environment `0x19`
adapter and the common page 84 decoder — was built afterwards, from the primary
documents, and needed **no** change to the type map beyond adding the pressure
row. What did change the map was a Matter conformance detail (pressure's kPa
resolution) and a Matter storage detail (constants on external-storage
attributes), not anything about the ANT decode.

**What remains outstanding in the Matter plane is the CHIP integration itself.**
`apps/dongle_thread/matter.conf` exists and builds `CONFIG_CHIP=y` beside
RadiANT, which is where the flash, RAM, `CONFIG_BT` and timeslot risks get
retired as a build.

> **Corrected 2026-08-15.** This paragraph used to say there was "no Matter
> source in that image", and listed three things as not built. **Two of the
> three are now false**: `bridge.zap` and `bridge.matter` **are** vendored at
> `apps/dongle_thread/src/matter/default_zap/`, and `radiant_matter.c` **is**
> compiled under `CONFIG_ANT_DONGLE_MATTER_MAP`. What genuinely remains is
> `radiant_matter_attr_write()` still being a `__weak` no-op that has never
> written an attribute, plus packages E4 (an ANT `BridgedDeviceDataProvider`),
> E5 (an occupancy `MatterBridgedDevice` type) and E6 (the CHIP event-loop
> handoff).

Everything §8.1 and §8.1a describe is the data model behind that seam, driven
directly by ztest. The nRF5340 as a second target is separately outstanding —
see §11 and `docs/backends.md`.
