# The RadiANT bridge: ANT to Thread, Matter and BLE

Checked by: nothing — treat as narrative. Every byte layout this document
mentions is owned by [`radiant-telemetry.md`](radiant-telemetry.md) and checked
there; what is *here* is architecture. The one claim in it a machine can settle
is the coexistence gate of section 7.4. It passes on the bench at one tracked
sensor beside an attached, transmitting OpenThread node. Matter beside ANT+ has
numbers for an attached idle node (no cost) and a live subscription (about
+0.5 pp). Commissioning and a subscription carrying changing measurements are
not measured yet. Section 7.4 has the figures and their limits; the dated
records are under [`evidence/bridge/`](evidence/bridge/).

The normative decision this document implements is
[`decisions.md#adr-0010`](decisions.md#adr-0010).
Where the two disagree, the ADR wins.

---

## 1. What this is, and the one decision it turns on

[`radiant-telemetry.md`](radiant-telemetry.md) section 1 names the motivating
case: **a heart-rate strap driving a smart home** — elevated BPM turns on the
AC, resting HR dims the lights. That document specifies how the number gets on
the air. This one specifies what happens after it comes off.

The commercial extension of the same shape is workers or event attendants
wearing ordinary ANT+ straps, with a building responding to the population
rather than to a person. That is section 10, and it is deferred rather than
dropped, because two of its constraints have to be in the design from v1 or they
cannot be added later.

### The decision everything else follows from

Section 7 of the envelope states the gap honestly: **Matter has no heart-rate
cluster.** There is no wearable device type, no vitals cluster, and no
attribute whose units are bpm. That is not a gap in our mapping table; it is a
gap in the Matter Device Library, and it is not ours to close.

The tempting move is to close it anyway with a manufacturer-extension cluster
and declare the problem solved. That is wrong as a *primary* path, because a
custom cluster is invisible to every controller until that controller's code
learns it — which for Home Assistant means a change to `python-matter-server`
or a custom component. "Your heart rate is in Matter, you just cannot see it"
is not a feature.

So the bridge is **two planes over one Thread network**:

| Plane | Carries | Transport | Consumer |
|---|---|---|---|
| **Data** | the numbers: bpm, beat accumulator, RR interval, RSSI, battery | MQTT over Thread | Home Assistant via MQTT Discovery — no custom code |
| **Control** | the *derived* semantics: elevated, worn, cohort state — plus the actuator commands | Matter | HA / Apple / Google, or a direct device binding with no hub in the path |

**The split is about what Matter can express, not about numbers versus
booleans.** Where Matter *does* have the cluster — temperature and humidity,
`0x10` and `0x11` — the number takes the Matter plane too, at tier 1, correctly
labelled. That is not an exception to the rule above so much as the rule stated
precisely: heart rate travels MQTT because Matter has nowhere to put it, and the
moment a quantity has somewhere to go, it goes there. Section 8.1a is the
mechanism and section 8.1 is the table.

This is not a workaround. Matter is a **device** model: it wants to be told
"this endpoint is a thermostat". Heart rate is not a device, it is a
measurement stream, and MQTT is the model that fits a measurement stream. The
envelope's own opening analogy — *MQTT with the broker deleted* — makes the
bridge the exact place where the broker gets put back:

| Envelope | MQTT |
|---|---|
| field ID | topic suffix |
| descriptor page, re-broadcast every 121 messages | retained discovery message |
| accumulating field | a monotone counter with `state_class: total_increasing` |
| `0x60` node, self-describing | a discovered device, self-describing |

The descriptor **is** the discovery message. Section 9 is mostly a transcription.

### Thread has no device model, and this is the most load-bearing fact here

**Thread is IPv6 over 802.15.4 plus mesh routing. That is the whole of it.** It
is the peer of Wi-Fi and Ethernet, not of Zigbee. Joining a Thread network
yields an IPv6 address and a route — no device identity, no capability
description, no registry, nothing that could "appear" in a controller.

| Layer | Thread | Matter |
|---|---|---|
| What it is | network: IPv6, mesh routing, 802.15.4 | application: device types, clusters, attributes, commissioning |
| What joining gets you | an address | an entry in the controller's device registry |
| Does Home Assistant list it? | **no** — HA's Thread panel shows border routers and datasets, not nodes | **yes**, and this is the only thing that does |

Two consequences that between them decide the whole product shape:

1. **A Thread node is invisible without Matter.** Home Assistant surfaces only
   discoveries it has an integration manifest for, so a device advertising a
   service HA does not recognise is not an "unknown device" a user could choose
   to ignore — there is no inbox. It is simply absent.
2. **You cannot join a Thread network unaddressed.** Thread is
   cryptographically closed: a node needs the operational dataset — network key,
   channel, PAN ID — before it may transmit at all. There is no "permit join"
   that admits an unknown node. Thread is closer to Wi-Fi than to Zigbee.

**SRP is the part that genuinely is automatic, and it is findability rather than
identity.** A Thread 1.2+ node registers its services with the border router's
SRP server, which republishes them as DNS-SD on the LAN. That is how a Matter
device announces itself to a commissioner. It makes a node *findable*; only
Matter makes it *meaningful*.

### So Matter commissioning is mandatory, not an optimisation

Of the three ways onto a Thread network — Matter commissioning, Thread's native
joiner flow, and out-of-band provisioning — only the first is something a
household will complete, and Home Assistant exposes no UI for commissioning
non-Matter devices at all. **A build whose data plane is entirely MQTT still
needs the Matter stack, because Matter commissioning is how it reaches the
network its MQTT runs over.**

This is not an argument for keeping Matter; it is the reason Matter is
load-bearing rather than additive.

**One escape exists and it is deliberate.** Out-of-band provisioning — the
WebSerial page of section 9.0a writing the Thread operational dataset directly,
which Home Assistant will export from its Thread panel — produces a **Matterless
MQTT build**. That build is not household-friendly: it trades a QR scan for a
technical setup step, and it forfeits tier 1 entirely, since without Matter
there is nothing for Home Assistant to list. What it buys is a very large amount
of flash, which is what makes it the nRF52840's escape hatch in section 11.
Named here so that "Matter is mandatory" is understood as a statement about
product experience rather than about physics.

### The two tiers, and the first one is the default

The plane split above is about *fidelity*. The tier split is about *friction*,
and it is what a user actually experiences:

| Tier | User does | What appears | Needs |
|---|---|---|---|
| **1 — Matter** | scan the QR code | the derived `binary_sensor`s: *heart rate monitor worn*, *bike in use*, *at rest*, *training zone 2 or above*, *zone 3 or above*, and *equipment in use* for FE-C (§8.1) — plus a correctly-labelled temperature, humidity or pressure `sensor` for any bound source that reports one (§8.1a) | **nothing further.** Ships with HA |
| **2 — MQTT values** | tier 1, then install the Mosquitto add-on and provision credentials | `sensor`, bpm, correct units, device registry, history | one first-party add-on |

**Tier 1 is the out-of-box experience and the headline feature works entirely
inside it.** One QR scan and those booleans are in Home Assistant with nothing
installed — enough to drive the fan or the AC, which is the whole motivating
case of `radiant-telemetry.md` section 1. Tier 2 is the opt-in "I want the
number in bpm" step — **bpm specifically, not numbers in general**, because the
numbers Matter can carry are already in tier 1.

The activity outputs are **correct by construction** — they ask only whether an
accumulator is advancing, so they need no calibration and cannot be wrong about
a stranger — and *equipment in use* is the machine's own report. The zone
outputs use a standard-human prior that personalises itself if storage
allows. Section 6 is the whole of it, and section 8.1 is the endpoint model.

[`decisions.md#adr-0010`](decisions.md#adr-0010) makes MQTT normative **for
values** and Matter normative **for first run**. "Normative for values" is a
statement about fidelity, not about which plane a user meets first, so the two
are not in tension. Survivability points the same way: the derived booleans
reach an automation with the broker down, and with the hub down entirely once
client binding (section 8.4, not built) is in use.

**Matter alone is rejected** because raw heart rate would be unreachable from
Home Assistant, on a timeline that is not ours (§8.3). **MQTT alone is
rejected** for a reason that is not about data: commissioning. A build without
Matter has to supply its own way onto the Thread network its data plane runs
over. That is the Matterless build's out-of-band step above, and not something
to ask a household to drive.

---

## 2. The structural rule: translation never reaches the air

[`radiant-telemetry.md`](radiant-telemetry.md) section 2 rule 3 is the rule this
document sits under:

- **Never over the air.** A Matter cluster ID, an attribute ID, a ZCL
  identifier or an MQTT topic string never appears in an ANT frame. A RadiANT
  field ID does, and something translates. This is what protects a Garmin head
  unit, and it is absolute.
- **Where the translation runs is not part of the rule.** A host, a gateway, or
  a combo node running `radiant` and OpenThread on one chip all translate in the
  same place in the *logical* stack: above the profile decoder, below the
  network. Being the same die changes nothing on the air.

Everything in this document sits strictly above the profile decoder, and nothing
in it may add a byte to an ANT frame. The decision is
[`decisions.md#adr-0010`](decisions.md#adr-0010); how the rule's wording got here
is in [`evidence/bridge/history.md`](evidence/bridge/history.md).

---

## 3. The sample bus

**Every radio input decodes into the section 7 vocabulary before anything else
sees it.** This is the keystone, and it is what makes each new sink cost one
file instead of one file per profile per sink.

```
ANT+ 0x78 heart rate ──┐                              ┌── USB / ANT serial
ANT+ 0x0B, 0x11, ...  ─┤                              ├── MQTT over Thread
RadiANT 0x60          ─┼──► sample bus ──► rules ──►  ├── Matter
  (descriptor-driven)  │                     │        ├── BLE
derived / rule output ─┘◄────────────────────┘        └── local GPIO
```

The record is what the envelope already defines, made concrete:

```c
struct radiant_sample {
	uint32_t source;      /* binding index — NOT a device number; see §5 */
	uint8_t  field_id;    /* stable within source */
	uint8_t  field_type;  /* the §7 vocabulary: 0x26 heart rate, 0x36 count */
	uint8_t  flags;       /* ACCUMULATING | DERIVED | STALE */
	int8_t   exp;         /* value_SI = raw * 10^exp, in the type's unit */
	int64_t  raw;
	uint64_t t_us;        /* the t_sync that produced it, not the queue time */
};
```

Three properties are load-bearing.

### 3.1 ANT+ profiles are vocabulary producers too

Section 7's claim that the Matter mapping is "mechanical rather than bespoke"
currently holds only for RadiANT device types, because only those carry a
descriptor. Routing the ANT+ compatibility profiles through the same vocabulary
is the single change that extends the claim to the profiles people actually
own, and it costs one adapter per profile — not one per profile per sink.

**Environmental fields ride the same mechanism and are the shortest adapters in
the set.** An ANT+ Environment `0x19` page 1 is one `0x10` temperature record
plus a `0x36` event count (`radiant_env_adapter.c`); common page 84 — legal in
any profile, which is what makes it the interesting one — is up to two records
per message, drawn from `0x10` temperature, `0x11` humidity, `0x12` pressure,
`0x16` speed, `0x18` angle and `0x36` event count
(`radiant_common_adapter.c`). Both are implemented and both are derived from
their primary documents; `device-profiles.md` §3.7 and §3.4 carry the layouts
and the one limitation that remains, which is that no environmental sensor is on
the bench and both are vector-tested rather than hardware-verified. Section 8.1a
is where that status is set against what the Matter side does with the types.

An ANT+ heart rate page 0 becomes three bus records, not one:

| ANT+ field | Vocabulary type | Kind |
|---|---|---|
| computed heart rate (byte 7) | `0x26` heart rate, bpm | instantaneous |
| heart beat count (byte 6) | `0x36` event count | **accumulating**, u8, wraps |
| heart beat event time (bytes 4–5) | `0x37` duration, s | **accumulating**, u16, 1/1024 s |

That third row is the interesting one, and it exposes a real trap.

An ANT+ Bike Speed and Cadence page (`0x79`, `0x7A` or `0x7B`) becomes up to
seven bus records. Each value comes from the calculator in
`radiant_profile_bsc.h`; the field ids are in `radiant_bsc_adapter.h`.

| ANT+ field | Vocabulary type | Kind |
|---|---|---|
| cadence, 0.01 rpm posted as mHz (90 rpm = 1500 mHz), field `0x00` | `0x1F` frequency, mHz | instantaneous |
| cumulative crank revolutions, field `0x01` | `0x35` revolutions | **accumulating** |
| speed, mm/s, field `0x03` | `0x16` speed, mm/s, exp -3 | instantaneous |
| cumulative wheel revolutions, field `0x04` | `0x35` revolutions | **accumulating** |
| wheel revolutions x wheel circumference, field `0x05` | `0x34` distance, mm, exp -3 | **accumulating** |
| speed event time, field `0x06` | `0x37` duration, ms, exp -3 | **accumulating**, 1/1024 s on the wire |
| cadence event time, field `0x07` | `0x37` duration, ms, exp -3 | **accumulating**, 1/1024 s on the wire |

Field id `0x02` is unused. The naming table keys suffixes on (type, id), and
(`0x37`, `0x02`) is already "Beat Time" for heart rate, so a second duration
on id 2 would be named wrong.

Cadence uses the existing FREQUENCY type in mHz rather than a new rpm unit.
This is an owner decision (2026-12-09), older than the `0x29` cadence type.

An ANT+ Bicycle Power page `0x10` and a Fitness Equipment page `0x19` become up
to four bus records each (`radiant_power_adapter.h`):

| ANT+ field | Vocabulary type | Kind |
|---|---|---|
| instantaneous power, field `0x00` | `0x1C` active power, W | instantaneous |
| update event count, field `0x01` | `0x36` event count | **accumulating**, u8 on the wire |
| power integrated over time, field `0x02` | `0x30` energy, J, exp -6 | **accumulating** |
| instantaneous cadence, field `0x03` | `0x29` cadence, 1/min (crank rpm) | instantaneous; not posted when the sensor sends `0xFF` |

A Bluetooth power meter goes the same way, with the cadence worked out from its
crank revolution data.

The accumulators grow only by intervals the calculator accepted. A rejected or
re-baselined interval adds nothing, so a counter reset or a gap past the 64 s
event-time wrap costs one interval, not a wrapped jump in the distance.

A wheel that stops reads 0 from 3 s after its last revolution, on every frame.
A sensor that stops transmitting goes stale instead, as any other.

Matter has no row for any of these types and drops them silently, and the
rules derive no *active* output from them (§6.1), so they are on MQTT only.
The dongle has a search row for the speed sensor `0x7B` alone, with
`CONFIG_ANT_DONGLE_BIKE_SPEED` (default n; needs
`CONFIG_ANT_DONGLE_PROFILES_EXTRA`): each row costs a search timeout per
sweep, so `0x79` and `0x7A` have none.
`CONFIG_ANT_DONGLE_BIKE_SPEED_WHEEL_MM` (default 2105) is the circumference.
The common-page guard in `apps/dongle_thread/src/rx_tap.c` dispatches on
device type before it reads byte 0 (see
[device-profiles.md](device-profiles.md) §3.3).

### 3.2 The 1/1024 s trap, stated because it will otherwise be found twice

The vocabulary's scale is **decimal** — `value_SI = raw * 10^exp` — and ANT+
event times are in **1/1024 s**. There is no integer `exp` that expresses
1/1024. So an adapter cannot simply relabel the ANT+ accumulator and hand it
over; it has to convert, and converting an accumulator is where the mistake
lives.

The wrong construction is to convert each reading and then difference:
`(raw_t * 1000 / 1024) - (raw_prev * 1000 / 1024)` accumulates a truncation
error per event and drifts without bound.

The right one is to difference in the field's own width first — exactly as
section 5 of the envelope requires and `ant_pages.delta_u16()` already does —
accumulate exactly, and convert only at publication:

```
acc_1024 += delta_u16(t, t_prev);            /* exact, u64, never converted */
sample.raw = (acc_1024 * 1000) / 1024;       /* computed fresh each time */
sample.exp = -3;                             /* milliseconds */
```

The error is then bounded at one millisecond *total*, forever, instead of one
truncation *per beat*. Any adapter converting a non-decimal ANT+ unit into the
vocabulary follows this shape, and the ones that need it today are event time
(1/1024 s), and the 1/2048 s variants some profiles use.

**RR interval needs an instantaneous time-interval type.** RR interval — the
per-beat spacing that HRV is computed from — is an instantaneous duration, and
`0x37` cannot carry it: `0x37` is in the accumulating class and section 7
requires the accumulate bit there. `0x27` time interval, canonical unit s, is
that type. It is allocated in all three copies of the vocabulary
(`radiant-telemetry.md`, `tools/ant_pages.py` and
`radiant/include/radiant/radiant_bridge.h`). Its first poster is the running
dynamics adapter (ground contact time); no adapter posts RR interval yet.

### 3.3 The bus is a queue, and it drops rather than blocks

**No sink ever runs in the radio callback.** A Thread retransmission, a TLS
handshake or a flash write that delays an ANT receive window turns into packet
loss on a link whose real floor is around 0.4 % — a number this bench has
characterised precisely enough that a regression would be visible and
misattributed.

So the decoder writes into a ring buffer and returns. A bridge work queue
drains it. The buffer **drops oldest and counts the drops**, and the drop
counter is itself published as a `0x36` event count on a reserved
diagnostics binding. A sink that cannot keep up must be visible as a number,
not as a gap.

`t_us` is captured at `t_sync`, not at dequeue, so a sink can still report when
a sample was *heard* however long it waited.

---

## 4. Sinks

A sink is a registration, not a case in a switch:

```c
struct radiant_sink {
	const char *name;
	bool (*want)(const struct radiant_sample *s);
	void (*publish)(const struct radiant_sample *s);
	void (*binding_changed)(uint32_t source, const struct radiant_binding *b);
};

RADIANT_SINK_DEFINE(mqtt_sink, ...);   /* STRUCT_SECTION_ITERABLE under the hood */
```

This is the same shape `radiant_profile_sched.c` already uses for its client seam — a
registered callback getting first refusal — and the consistency is deliberate:
one plugin idiom in the tree, not two.

Consequences worth naming:

- **Adding the BLE sink touches zero lines of ANT code.** That is the test of
  whether the seam is in the right place.
- **A build without Thread does not link the MQTT sink.** Kconfig selects the
  sink set per image, and an image that selects no sink but USB is exactly
  today's dongle firmware with a bus in the middle — which is why phase 1 of
  section 12 is a pure refactor with no radio risk.
- **`binding_changed` exists so a sink can be declarative.** The MQTT sink
  re-arms its retained discovery message from it; the Matter sink adds or
  removes an endpoint. Neither polls.
- **`binding_changed` runs on the caller's thread — the self-channel poll,
  1536 B of stack (2048 B with the binding store of section 5) — so it must
  not block.** No network I/O, and no lock that
  network I/O is done under. The MQTT sink only records what it owes (a
  re-arm, and the released sensor's `"offline"` status) under a spinlock and
  publishes it from its keepalive thread and its publish path; the Matter sink
  only marks its shadow and lets the CHIP thread act. Publishing from here
  under a lock held across network I/O would turn a wedged broker into seconds
  per send on the thread that polls every self channel.

---

## 5. Binding and identity

**Nothing downstream may key on an ANT device number.** It is 16 bits, it is
re-rollable by design (identity Tier 0, `docs/radiant-security.md` section 4),
and an MQTT topic or a Matter endpoint has to survive a battery change and a
re-pair. Worse, a device number collision across two straps in the same room is
a one-in-65535 event that will happen at a trade show.

The binding table is the pivot, and **it is persisted, by the application**.
The table itself (`radiant/src/bridge/radiant_binding.c`) stays RAM only and
storage-free, like the rest of `radiant/`; `apps/dongle_thread` keeps one
record per paired channel ID and puts it back with `radiant_binding_restore()`
(`src/binding_store.h`, `CONFIG_ANT_DONGLE_BINDING_STORE`, on wherever the
settings subsystem is, which is every image layered on `thread.conf`):

- **Record v1**, 35 bytes under the settings key `radiant/bind/<n>`: version,
  device number, device type, transmission type, `uuid`, label, channel
  period and a bind sequence. The sequence decides which records get the self
  channels at boot when there are more records than channels (the newest),
  and the order a long press walks back through after a reboot.
- **At boot** the newest records, one per self channel, are restored and their
  channels come up **pinned, with no button press**. Every sink is told, as
  for a fresh bind, so MQTT topics and Matter endpoints carry on under the
  same identity.
- **A re-pair of a channel ID that still has a record reuses its `uuid`.**
- **A user eviction deletes the record**: the short press that frees the
  longest-absent channel, and the long press. This is the per-binding reset,
  and it calls `binding_store_on_evict(uuid)` so per-`uuid` data (section
  6.5's histogram) can be erased with it. Pairing the same sensor after an
  eviction mints a new `uuid`.
- **A host taking a self channel keeps the record dormant**: the binding is
  released, and the next boot pins the sensor again.
- **Writes happen only on a bind and an eviction**, both behind the button.
  Nothing a sensor transmits can cause a flash write.

```
binding[i] = {
	devnum, devtype, trans_type,   /* what to track */
	label,                         /* what a human calls it */
	uuid,                          /* stable across a re-roll and a re-pair */
	policy,                        /* thresholds, publish intervals, consent */
}
```

- `i` is what the bus carries as `source`. Every topic, endpoint and rule hangs
  off it, and none of them ever see a device number.
- `uuid` is generated at first bind and **survives a reboot and a re-pair of
  the same channel ID** (the record above). A strap whose device number
  re-rolls (a CR2032 change on some straps) is a new channel ID; matching it
  back to its old `uuid` is a user action, not an inference — the bridge would
  offer the last binding with the same label and let a human confirm. No such
  UI exists yet, so today that re-pair is a new `uuid`.
- Table capacity sizes the Matter endpoint count, the ANT tracked-channel count
  and the coexistence budget of section 7 **together**. Eight for the household
  SKU. Raising it is a radio decision before it is a memory decision.

### Binding is explicit and opt-in, always

A bridge never ingests a sensor it was not told to. This is stated here as an
architecture rule rather than a privacy footnote because it is also what makes
the radio budget hold: promiscuous ingest means continuous scan, and section 7
shows continuous scan is the one mode that cannot coexist with Thread.

The privacy rule and the radio rule are the same rule, which is a good sign.

---

## 6. The rule evaluator

Ship the raw number *and* a derived boolean, and evaluate the boolean **on the
dongle**. Three reasons:

1. Matter has no other way to carry the signal at all (section 1).
2. The automation keeps working when the hub reboots, the broker restarts, or
   Wi-Fi drops. "The AC did not come on because Home Assistant was updating" is
   the failure this design is supposed to make impossible.
3. The commercial case needs aggregation to happen *before* the data leaves the
   device, which means the aggregating step cannot live in the hub.

**Derived outputs re-enter the bus** as ordinary `struct radiant_sample`
records with `DERIVED` set, so they reach every sink through the same path and
no sink needs to know a rule engine exists. All six outputs below are type
`0x02` occupancy.

Each output can be left out at build time with
`CONFIG_RADIANT_BRIDGE_RULES_OUT_{WORN,ACTIVE,AT_REST,ZONE2,ZONE3,IN_USE}`
(default `y`); an output set to `n` is never derived, so it reaches neither
Matter nor MQTT (`docs/matter-bringup.md` §7.1). A retained MQTT discovery
message published before the change stays on the broker until cleared.

### 6.1 Activity: is an accumulator advancing?

The two activity outputs are one rule applied twice, not two rules:

> **A sensor is *active* when its accumulating field is advancing.**

| Output | Accumulator | Active means |
|---|---|---|
| heart-rate monitor worn | `0x36` beat count | beats are arriving — worn, and reading a pulse |
| bike in use | `0x30` energy | work is being done — pedalling |

Cadence (`0x35`) and speed (`0x34`) fall out of the same rule for free and are
**not** enabled in v1 (a bound `0x79`, `0x7A` or `0x7B` sensor derives nothing): power and heart rate are the deployment, and an output
nobody consumes is an endpoint to maintain.

**Use the accumulator, never the instantaneous value.** "Instantaneous power
> 0" seems equivalent and is not: instantaneous power is zero every time the
rider coasts, so that boolean drops out at every descent and every traffic
light. `delta(acc_energy) > 0` over a window does not. This is
`radiant-telemetry.md` section 5's "the accumulator is authoritative" earning
itself a third time.

**The dwell is asymmetric**: ~2 s to assert, ~20 s to clear. Many power meters
and trainers keep transmitting zeros for some time after the rider stops, and a
symmetric dwell either chatters on the leading edge or lags badly on the
trailing one.

These two are **correct by construction**. They need no calibration, no prior
and no knowledge of the person, which is why they are what tier 1 ships
(section 1) and why they are the defaults rather than any intensity threshold.

Liveness follows the envelope's own rule: a heartbeat interval exists precisely
so that "no data" is never silent (`radiant-telemetry.md` section 8). A sink
publishes `STALE` after `8 x` the expected interval (§9.3b), which clears the activity
output and — because 6.2's zone outputs are gated on it — clears those too.

### 6.2 Zones: a standard-human prior, optionally personalised

The two zone outputs answer "is this person working hard, or clearly resting?"

| Output | Occupied when |
|---|---|
| at rest | monitor worn **and** HR below the rest threshold |
| training, zone 2 or above | monitor worn **and** HR at or above the Z2 threshold |
| training, zone 3 or above | monitor worn **and** HR at or above the Z3 threshold |

**Both require the monitor to be worn.** A strap on a table reads no pulse, and
a bridge that reported "at rest" for it would switch the air conditioning off in
the middle of a workout. That is the single most likely real-world failure of
the headline feature and it costs one `&&`.

Thresholds come from Karvonen (heart-rate reserve) rather than percent-of-max,
because the estimator produces both endpoints anyway and HRR is the less
sensitive of the two models to differences in resting heart rate:

```
HRR       = HR_max - HR_rest
rest      < HR_rest + 0.15 x HRR
zone 2+   >= HR_rest + 0.60 x HRR
zone 3+   >= HR_rest + 0.70 x HRR
```

With the population prior for an adult of unknown age and fitness —
`HR_max ~ N(180, 15^2)`, `HR_rest ~ N(65, 10^2)` — that is **HRR = 115, rest
below 82 bpm, zone 2 and above at 134 bpm, zone 3 and above at 146 bpm**
(rest is rounded down, the zones up). Those numbers are what a
never-personalised bridge ships with, and they are good enough to separate a
hard workout from clear rest, which is the whole use case. Nothing here claims
to be a training tool.

**The prior is Kconfig** (`CONFIG_RADIANT_BRIDGE_HR_MAX_PRIOR`, default 180,
and `CONFIG_RADIANT_BRIDGE_HR_REST_PRIOR`, default 65). A single-user home
sets them to the rider's own numbers and sets
`CONFIG_RADIANT_BRIDGE_HR_PROFILES=0`; a shared gym keeps the population prior
and lets 6.3 personalise each strap, because one fixed pair of numbers cannot
be right for every member. Zone 3 exists because "zone 2 or above" alone
cannot drive a second fan speed; it is field id 5, after the equipment output,
because ids are stable.

`hysteresis` and `dwell_s` still apply and are not polish: a 4 Hz stream
crossing a bare threshold produces a boolean that chatters several times a
second, and a Matter report or an MQTT publish per chatter is how a bridge
becomes the noisiest device on the network.

**There is no confidence gate.** Withholding the personalised thresholds until
an observation count clears a floor is not worth the state or the branch: the
prior alone already separates heavy work from rest, so a half-converged posterior is never worse than the thing it replaces,
and the failure mode a gate would prevent — a wrong threshold flipping a
boolean — is already handled by hysteresis and dwell.

### 6.3 The optional personalisation, and why it is 76 bytes

**Implemented** in `radiant/src/bridge/radiant_hr_profile.c`. The notes below
are the design; the paragraph at the end of this section gives the integer form
the code uses.

A per-binding histogram of observed non-zero heart rates, from which the two
endpoints are estimated:

| Property | Value |
|---|---|
| Range | 30–220 bpm |
| Bin width | 5 bpm → **38 bins** |
| Counter | `uint16`, saturating |
| **Cost** | **76 bytes per personalised binding** |

```
HR_max estimate  = p99(histogram)
HR_rest estimate = p01(histogram)
```

each folded into the prior by a conjugate normal update — two scalars per
parameter, no matrix, no floating point required:

```
posterior = (prior/prior_var + obs/obs_var) / (1/prior_var + 1/obs_var)
```

Quantile interpolation within a bin gives sub-5-bpm threshold resolution, so the
coarse bins do not quantise the answer.

**Forgetting is free.** When any bin reaches its ceiling, halve every bin. That
is exponential decay with no extra state and one pass over 76 bytes. At ~1 Hz
decimated sampling a `uint16` saturates after ~18 hours in a single bin, which
puts the forgetting timescale at weeks-to-months of sessions — about right for
tracking real fitness change, and slow enough that a single bad session does not
move anything.

**A histogram rather than a running min/max, and the reason is artifacts.**
Chest straps produce spurious readings routinely: dry electrodes at the start of
a session, EMI, and cadence-lock where the reading latches onto pedalling rate.
One 240 bpm artifact destroys a running maximum permanently; a p99 does not
notice it. This is a failure that would otherwise be found months after
shipping.

**Prior-only is `n = 0` of this same path, not a second implementation.** That
is the whole reason the estimator is shaped this way. It means the output
semantics never change, no Matter endpoint moves when personalisation is
enabled, cold start needs no special case, and — see below — running out of
storage is a graceful degradation rather than an error.

**As implemented.** The conjugate update is written as a sample-count blend,
`est = (prior x N0 + obs x N) / (N0 + N)`, where `N` is the histogram total in
1 Hz samples and `N0 = CONFIG_RADIANT_BRIDGE_HR_PRIOR_WEIGHT_S` (default 1800:
half an hour of wear weighs as much as the population prior). That is the
formula above with the variance ratio expressed as a count, in integer
arithmetic. Two additions beyond the design: the blended estimates are
clamped to HR_max 140–220 and HR_rest 35–100, which alone guarantees HRR ≥ 40,
so a strap that misreads for days cannot invert or collapse the zones; and
readings outside 30–219 bpm are dropped rather than clamped into an end bin.
The histogram is fed from the zone rule only while the strap is worn and
reading, decimated to 1 Hz. **Thresholds are recomputed only when a binding
first reports and at session end** (worn clears, or the source goes STALE),
never mid-session, so a boolean never moves under a running automation because
the estimate drifted.

### 6.4 The histogram store is capped, and eviction is not a failure

**A gym may see thousands of heart-rate monitors.** The binding table is capped
and opt-in (section 5), so thousands of *bound* sensors is not the concern; the
concern is that any deployment which raises that cap would otherwise raise the
histogram store with it, at 76 bytes a time, with no ceiling stated anywhere.

So the store is capped independently:

- `CONFIG_RADIANT_BRIDGE_HR_PROFILES` slots, default **8** — 608 bytes.
- Allocation is **least-recently-active eviction**. A binding that has not been
  active longest gives up its slot.
- A binding with no slot uses the prior. It does not fail, does not error and
  does not change any endpoint's meaning.
- **Zero slots is a legal configuration**, and it is what an aggregate-only
  build (section 10, not built yet) sets, because there the bridge is
  deliberately not modelling individuals at all.

Implemented as written. "Recently active" is a monotonic session sequence
number stamped at attach and at each session end; there is no RTC. An evicted
slot gets one gated save on its way out.

That graceful path exists only because 6.3 made prior-only the `n = 0` case. A
design with two implementations would have had to choose between a hard cap and
an allocation failure.

### 6.5 Persistence, and what it is keyed to

The histogram is worthless if it does not survive a reboot, so it reaches NVM —
but **written on session end**, when the activity output of 6.1 clears, not
continuously. That is a few writes a day rather than thousands, which is what
keeps it kind to the part.

It keys on `binding_uuid` (section 5) and **never** on the ANT device number, or
a coin-cell change discards months of convergence. Two people sharing one strap
corrupt each other's estimate; the answer is a per-binding reset, not an
inference.

**As implemented.** The library stays storage-free:
`radiant_hr_profile_set_store()` takes load, save and erase callbacks, and
`apps/dongle_thread` implements them with Zephyr settings under
`radiant/hrp/<uuid hex>` (record v1: version byte, reserved byte, 38 bins).
Writes are gated three ways: only at session end; only after at least 5 min
of new worn samples since the last save; and at most 16 saves per slot per
boot, so a spoofed strap that toggles worn cannot drive flash wear. The
per-binding reset is user eviction (the button), which erases the profile with
the binding record. The uuid is stable because bindings are persisted and a
re-pair of a known channel ID keeps its uuid (section 5).

### 6.6 One honest bias, recorded rather than corrected

**A chest strap is worn during exercise, not all day.** The observed
distribution is therefore truncated, and `p01` is not resting heart rate — it is
the lowest heart rate seen during a warm-up. It will read high, plausibly by
10–20 bpm.

This is accepted rather than corrected. Sampling the low quantile only from the
first 60 s of a session would reduce it and would add session-boundary state to
do so. What the biased estimate actually produces is "calm, for this person,
during a session", which is what an automation wants from a boolean called *at
rest* anyway. The bias is one-directional and known, which makes it a
documented property rather than an error.

### Publish pacing

Never at the rate the strap transmits: that is the rule, and the Matter sink
keeps it. The MQTT sink does not yet, and publishes every sample it is given. A
sink should obey a change-or-heartbeat contract — `publish if (changed by more than deadband) or
(max_interval elapsed)`, floored by `min_interval`. ~4 Hz into MQTT is 345,000
messages a day per strap, and Matter's attribute reporting has its own
minimum-interval negotiation that a 4 Hz writer simply violates.


**The rule outputs announce themselves once.** Every derived boolean is posted
as its current value (normally `false`) on the first sample that feeds it for
a bound source, and afterwards only on change. Change-only posting would leave
an idle trainer, or a strap that is never worn, with no record, so neither
Matter nor MQTT discovery would learn the output exists until first use. A
Matter attribute holds its
value, so the one announcement is enough and no heartbeat is needed for these.
A bind or unbind resets the source's rule and liveness state (through
`binding_changed`, applied on the pump thread), so a sensor that reuses a slot
announces afresh instead of inheriting its predecessor's outputs.

---

## 7. Radio coexistence — the constraint that decides whether this exists

This section is the go/no-go, and it is independent of everything above it.

### 7.1 The MPSL backend is a hard prerequisite

On nRF, OpenThread's `nrf_802154` driver and `radiant_radio_nrf.c` both want
RADIO exclusively. That is the same collision [`backends.md`](backends.md)
describes for Bluetooth, and 802.15.4 is not different in kind. **There is no
shortcut**: a Thread-capable bridge builds the MPSL gate
(`CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL`, `radiant_radio_nrf_gate_mpsl.c`).

`radiant_radio_nrf.c` refuses `CONFIG_NET_L2_OPENTHREAD` without that gate at
compile time, with a `BUILD_ASSERT` beside the one for `CONFIG_BT`: two stacks
each believing they own RADIO do not announce themselves, they just lose
packets.

### 7.2 The insight that makes single-chip survivable

The instinct is that an always-on ANT receiver plus an always-on Thread device
cannot share one radio. The arithmetic says otherwise, and the distinction is
not between ANT and Thread — it is between **scanning** and **tracking**.

A tracked ANT slot is a narrow window:

```
window = 2 x guard  +  frame airtime  +  ramp-up
       = 2 x 400 us +  ~150 us        +  ~40 us    ~=  1.0 ms
```

`RADIANT_CHANNEL_GUARD_MAX_US` is 400 µs (`radiant_channel.h`), and that is the
*widest* the guard gets at these rates, except in the one window after two misses
in a row (up to 800 µs) — the residual estimator narrows it on a well-behaved
link. (A period above 8192 counts gets more, but only after lost slots.) ~150 µs
is the 8-byte airtime at 1 M that
`radiant-telemetry.md` section 6 already uses to budget a coding rate. So, at
the ~4 Hz ANT+ profiles run (8182 counts, ~250 ms, the one period this project
records because it is the one it has implemented):

| Mode | Radio duty | Coexists with Thread? |
|---|---|---|
| Wildcard **scan**, the search sweep | ~100 % | **No.** This is the one that kills it |
| **Tracking** 8 sensors at ~4 Hz | 8 x 1.0 ms / 250 ms ≈ **3.2 %** | Comfortably |
| Tracking 16 sensors | ≈ 6.4 % | Comfortably |

The arithmetic above is derived from compiled-in constants, **not measured**.
Section 7.4 is the measurement.

**Read that table with section 7.3 next to it.** Aggregate duty is the wrong
metric on its own, and taken alone it makes coexistence look far more
comfortable than it is.

So the architectural rule for the hostless bridge is:

> **Scanning is a bounded pairing state, not a running state.** Once a sensor is
> bound the bridge tracks it, and gives ~95 % of the radio back to Thread.

Enforced, not merely intended: an unpaired self channel does not search outside
the user-opened pairing window, which has a hard timeout (§10.1b). That is the
same rule as "binding is opt-in" from section 5, arrived at from the other
direction. **One running search remains:** a paired sensor that is absent keeps
its pinned channel searching until it returns or is evicted (§10.1b). Under
MPSL the sweep yields to Thread, so that costs radio-on time, not Thread slots.

**The combined USB + Thread build inverts the elastic side**
([ADR 0013](decisions.md#adr-0013)). Zwift keeps a background-scan channel open
for the whole session (networks 0/1/2, torn down and rebuilt every 4–5 s,
USBPcap-captured), so there scanning is a running state the host puts there,
and refusing to scan while Thread runs would leave Matter dead for the whole
ride. What that means for the bridge:

- **A tracked slot is inviolate.** Tracked RX, master TX and any
  acknowledged-data reply are reserved as a unit and never displaced.
- **The second stack's slice comes out of the sweep**, which yields wherever
  MPSL's extension grant says to rather than at a configured point.
- **The combined build is not the default.** If the arbiter's own cost exceeds
  +1.5 pp of `loss (exact)` with no second stack, the combined build is
  abandoned for the two-box handoff of §7.3.

### 7.3 Two consequences that have to be said out loud

**Sparse RadiANT nodes cannot be bridged by a combo device.**
`radiant-telemetry.md` section 8 is explicit that a sparse node *requires* a
scanning receiver, and section 7.2 above is that a continuous scanner has no
radio left for Thread. These are both true, so a sparse node and Thread cannot
share one chip today. A bridge that reads the sparse flag must refuse the node
and say so — which is section 8's existing rule, reached for a new reason.

The escape is specified, and its codec and the function that applies it are built
(`radiant_profile_handoff.c`), but no application sends or receives it yet: the **sync handoff
page `0x12`** lets a second, ANT-only receiver hand over every parameter, so the
bridge never sweeps at all. That turns sparse-plus-Thread from impossible into
a two-box deployment, and it is the strongest argument yet for building the
handoff sender.

### 7.3a Duty cycle is the wrong metric: blackout rate against frame duration

An 802.15.4 frame is slow. Max PSDU is 127 bytes at 250 kbps — **~4.25 ms on
air** with preamble and SFD. An ANT blackout is the ~1.0 ms window of section
7.2 plus a PHY switch on each edge: ANT is 1 Mbps GFSK and 802.15.4 is 250 kbps
O-QPSK DSSS, so every slot is a disable, a MODE change and a re-ramp on both
sides. Call it **~1.3 ms**, which is `phy_switch_us` in the HAL capability
table earning its place.

A frame of duration `F` is clipped if any blackout of duration `B` begins within
`F + B` of its start. With `N` blackouts per period `P`:

```
P(clipped) = N x (F + B) / P
```

| Tracked sensors | Aggregate duty | Max-size 15.4 frame clipped | ~40-byte frame clipped |
|---|---|---|---|
| 8 | ~4 % | **18 %** | 9 % |
| 16 | ~8 % | **36 %** | 18 % |
| 32 | ~17 % | **71 %** | 36 % |

Derived, not measured — same status as section 7.2, and section 7.4 is still
the measurement that settles it.

**4 % duty produces 18 % frame loss**, because the blackouts are frequent and
short while the frames are long. Worse than uniform suggests, too: the blackout
phases come from N independent masters' clocks, so clustering is guaranteed
rather than avoidable.

> **The PHY switch is 8–20× larger than the 20 µs assumed here.** Nordic
> publishes measured multiprotocol switching tables
> (`nrf_802154/doc/multiprotocol_switching_tables.rst`): **164–303 µs mean,
> 414 µs worst case**. The real blackout is nearer **1.6–1.9 ms**, and every
> figure in the table above scales roughly with it.
>
> **The blackout table is not the only cost.** The arbitrated backend
> reserves air for the acknowledged-data reply a tracked frame may turn into
> (`struct radiant_rx_req::follow_on_us`), because MPSL cannot be asked for
> more air from inside a granted timeslot without closing it, and there is no
> ANT retry. That takes the tracked **reservation** at eight sensors from
> 32 × 0.94 ms ≈ 3.2 % to 32 × 2.9 ms ≈ **9.3 %**, putting a max-size 802.15.4
> frame at ~**24 %** rather than 18 %. The reserve costs Thread's
> **scheduler** — deferral, latency, refused extensions — and not Thread's
> **air**, provided the backend returns the grant the moment an empty window
> closes, which it does by design:
>
> | | Air blackout | Scheduler reservation |
> |---|---|---|
> | 8 sensors, tracked | ~1.6–1.9 ms per slot, ~4–6 % | ~9.3 % |
>
> §7.4 has what is measured: the air column at eight masters (21.8 % of
> full-size frames, inside this bracket) and the scheduler column at one
> tracked sensor, where it is close to free. The scheduler column at 8, 16
> or 32 sensors is not measured.

One asymmetry matters. MPSL knows the ANT schedule ahead of time, so a
well-behaved 802.15.4 driver **defers its own transmissions** that would not
finish before the next slot — our TX is protected, at the cost of latency. But
**RX cannot be deferred**: an inbound frame arrives when it arrives. The
degradation therefore presents as *other devices cannot reach us*, which is the
worst way for infrastructure to fail, because every symptom points elsewhere.

### 7.3b The rule that decides a role: blast radius, not duty

A Thread MED and a Thread Router both keep the receiver nominally on, and both
lose the same fraction of frames to the table above. What separates them is not
radio time. It is:

> **Does anyone else's radio schedule depend on mine, and who finds out when I
> miss?**

A leaf's misses are absorbed by MAC retries and by TCP, cost some latency, and
are invisible outside the device. A router's misses orphan other people's
children, churn routes and fail SRP registrations for devices that have no idea
this one exists. Same packet loss, two unrelated blast radii.

| Role | Who picks our RX phases | Who notices a miss | Verdict |
|---|---|---|---|
| BLE broadcaster, advertisements only | us — TX only, no listening obligation | nobody | **Safest available** |
| Thread SSED / CSL child | us — we publish the phase | us only | Safe |
| Thread SED, fast poll | us | us only | Safe |
| Thread MED | nobody; always-on by default | us only, MAC retries cover most | Acceptable |
| BLE peripheral in a connection | the central picked the anchor | our link only | Acceptable |
| BLE central, connection-only, bounded scan (`radiant_ble_central`) | us — we pick the anchor and a ~1 s interval; scanning only inside a pairing window, and the controller's accept-list reconnect scan only while a bonded sensor is missing | our sensors' links only | Acceptable |
| BLE mesh relay / observer, or any continuous scan | continuous scan | others' traffic | **Refuse** |
| Thread Router / Leader / Border Router | everyone | children, routes, SRP, the partition | **Refuse** |

The BLE central row is the receiver's (a watch or head unit collecting BLE
sensors beside ANT+, `radiant/samples/dual_receiver`). It is acceptable for the
same reason the peripheral row is, with the anchor on our side: a missed
connection event costs our own sensor link one 1 s notification. What keeps it
out of the Refuse row is that it never scans continuously: a new sensor is found
by a bounded scan inside a pairing window, and a bonded one by
`bt_conn_le_create_auto()` at a ~2 % reconnect duty
(`CONFIG_RADIANT_BLE_CENTRAL_RECONNECT_*`) that stops once every bond is
connected. Its coexistence cost against ANT+ has not been measured yet.

**Preference order for the bridge: CSL child, then fast-poll SED, then MED.** A
sleepy role is *better* for coexistence, not worse, because it hands us our own
receive phases — which turns "we lose 18 % of frames at random" into "we own the
schedule and interleave it with the ANT slots deliberately". Thread 1.2 CSL is
built for exactly this: the child publishes a synchronised receive window and
the parent transmits into it, so downlink latency is one CSL period at a duty we
choose. CSL needs a Thread 1.2+ parent, which a household cannot be assumed to
have, hence the fallbacks.

Rebroadcast is *contained*, not free. A leaf still loses inbound frames during
ANT blackouts; it just shows up as retries and tail latency rather than as
someone else's outage. Outbound publishes are nearly unaffected, because we
choose when to transmit and MPSL defers around ANT slots.

**The blast-radius argument above is unaffected by measurement.** Both roles
pass the coexistence gate (§7.4: 0.09 % loss in MED, 0.30 % in SED). SED is
marginally the busier of the two on the arbiter — 1.6 % of requests blocked
against 0.4 % — matching the direction a sleepy child's self-scheduled
receive windows would predict, but the magnitude is negligible. Neither role
is a worst case at one tracked sensor; the preference order here rests on who
else suffers when we miss, which measurement does not touch.

### 7.4 The coexistence gate

Mirrors the BLE gate [`backends.md`](backends.md) already defines, because the
question is the same and a second acceptance metric would be a second thing to
argue about:

> A build with `CONFIG_NET_L2_OPENTHREAD=y`, attached in the role section 7.3b
> selects and carrying continuous traffic, with `tools/ant_verify.py` showing
> `loss (exact)` no worse than **+0.5 pp** against the same board running ANT
> alone.

Run it in the **MED** role as well as the intended one, even though MED is the
last preference. MED is the always-on case, so it is the worst case, and a gate
measured only in the role that schedules its own windows would be measuring the
mitigation rather than the problem. Record both numbers.

Read it against the characterised floor rather than against zero — this bench's
real ANT loss floor is ~0.4 %, and a figure read without the right method can
be half instrument. [`testing.md`](testing.md) is normative for how to read the number; the
trap it documents is the one this gate would otherwise walk into.

The gate is a Tier 2 A/B and it is cheap. Re-run it on any image that changes
what shares the radio.

#### Where the gate stands

| Measurement | Rig | Result |
|---|---|---|
| ANT+ loss beside an attached, transmitting OpenThread **MED** (`thread.conf`) | nRF54L15 DK, one tracked sensor, 240 s per arm | 0.09 % against a 0.30 % control: **PASS**, −0.21 pp ([baseline](../archive/benchmarks/2026-08-13-radiant-coex-thread-med-fixed.json)) |
| The same, **SED** (`thread_sed.conf`) | the same | 0.30 % against 0.30 %: **PASS**, 0.00 pp ([baseline](../archive/benchmarks/2026-08-13-radiant-coex-thread-sed-fixed.json)) |
| What those arms cost Thread | the same arms' consoles | ≥ 99.3 % of sends inside 128 µs (MED 99.9 %, SED 99.3 %), worst 431 µs, no CCA failures, aborts or busy returns; 4 of 970 (MED) and 16 of 986 (SED) gate requests blocked |
| **Matter attached, idle** | nRF54L15 DK, bench Matter image, one tracked 4 Hz master, 2 × 150 s per leg, ANT-only / Matter / ANT-only | the same as the ANT-only image (7/1197 against 17/2398); no scheduler denials |
| **Matter attached, live subscription** | the same | about +0.46 pp loss (14/1198), not significant on loss alone (z = 1.4, p = 0.16), through about 20 denied slots per leg against 0–2; jitter and RSSI unchanged ([record](../archive/benchmarks/2026-12-05-matter-coex/README.md)) |
| 802.15.4 frame loss caused by ANT (the reverse direction, `apps/coex154`) | nRF54L15 DK beside an nRF5340 DK generator, 8 masters, offsets spread | 21.8 % of 127-byte frames and 10.5 % of 40-byte ones; 16.9 pp and 8.6 pp above an arbiter with no ANT channels |

The first three rows and the last are recorded in full, with the failing first
sitting and the five defects behind it, in
[`evidence/bridge/coexistence.md`](evidence/bridge/coexistence.md) (old sections
7.3c and 7.4.1 to 7.4.3).

What bounds them:

- **The Thread arms ran on images that are no longer built.** They predate the
  pinned self channels of §10.1b and the present `bridge.conf`. Re-measure on
  the current images before concluding anything new from them.
- **Their transmitter is one `baseline.schema.json` refuses**:
  `tools/ant_sim.py` driving a dongle. `loss (exact)` is absent, so the arm-to-arm
  deltas stand and the absolutes cannot be read against the floor. Re-taking the
  arms with `apps/sim` firmware as the master is open, and blocked by the
  bench: three A-leg repeats spread 3.07 pp against the 0.35 pp
  `repeat_a_max_delta_pp` that voids a sitting (`tools/ab_gates.toml` header).
- **One tracked sensor.** Neither role is a worst case at that load, and the
  scheduler column of §7.3a is not measured at 8, 16 or 32 sensors.
- **The Thread arms ran on a TCP-free image.** The MQTT bridge image
  (`bridge.conf`: TCP, a broker connection, a keepalive thread) is a different
  image and has no gate numbers of its own.
- **Matter: commissioning, and a subscription carrying changing measurements,
  are not measured.** The subscription leg carried reachability, keep-alives
  and an OnOff attribute, nothing changing.
- **The reverse-direction figures are live readings.** No raw consoles exist
  for them, and they predate the fixed-class end margin (750 µs,
  `END_MARGIN_FIXED_US` in `radiant_radio_nrf_gate_mpsl.c`), which makes every
  tracked and transmit reservation smaller. Re-take them before quoting them anywhere
  load-bearing. The bunched-offsets arm was confounded, so §7.3a's "clustering
  is guaranteed" is untested.
- **Long sweep and ED windows can lose their routing** to the 802.15.4 driver's
  in-grant `nrf_radio_reset()`, because their grants are long enough to contain
  the MPSL work queue being scheduled. That costs discovery speed beside a
  second stack, not tracked packets, and its rate is unmeasured.

### 7.5 The bridge is never a border router

Normative, and decided in
[`decisions.md#adr-0011`](decisions.md#adr-0011).
The "2-in-1 dongle" — an ANT receiver that is also the household's Thread border
router — is the obvious product and it must not be built on one radio.

Two reasons settle it, and a third supports them:

1. **The role is not tunable.** A border router's Thread interface is a Router
   and usually the Leader: `rx-on-when-idle` always, because it parents sleepy
   children, answers their data polls within milliseconds, relays for other
   routers and runs the SRP server Matter devices register against.
2. **Section 7.3b puts it in the Refuse row**, and section 7.3a says why the
   loss is not small: ~18 % of full-size frames at eight tracked sensors, landing
   on traffic that belongs to devices which have never heard of ANT.
3. **The purpose collision, which supports the rule but does not carry it.** A
   border router is not just a radio — it is routing, discovery proxy, SRP and
   NAT64, which in a USB-dongle form factor means the dongle is an **RCP** and
   the border router proper is a daemon on a capable host. But *if a capable
   host is present, the ANT data should go to it over USB* — faster, lossless,
   already built, and needing no Thread at all. The Thread data plane of this
   document exists for the **hostless** case. So the two are mutually exclusive
   by purpose, not merely by radio: in every deployment where the 2-in-1 could
   work, half of it is unnecessary.

   It is weaker than it looks. "Send it over USB" is right about transport and
   wrong about friction: USB into Home Assistant needs an integration somebody
   writes and maintains, while the Thread path uses protocols HA already
   speaks. Under a no-custom-code constraint the network path is the
   low-friction one even with a host present. The collision is still real — a
   border router needs a capable host, and that host changes the best data
   path — but reasons 1 and 2 are sufficient on their own
   ([ADR 0011](decisions.md#adr-0011)).

There is a product-shape argument in the same direction. A USB dongle is mobile
— that is the point of it — and a border router must be fixed. "I moved the
dongle to my laptop and the house lost its Thread route" is a support burden
designed in rather than encountered.

#### The configurations, and which combinations are refused

| Config | Thread role | ANT role | Host | ANT data path |
|---|---|---|---|---|
| **A. Dongle** (today) | none | full: scan and track | yes | USB |
| **B. Bridge** (this document) | CSL child / SED / MED | track only; scan is a bounded pairing state | **no** | MQTT over Thread, plus Matter |
| **A+B. Combined dongle** | CSL child / SED | full: scan and track, both permanent | yes | **USB only.** Matter carries the control plane; **no MQTT** |
| **C. Border router RCP** | Router / Leader, via a host daemon | none on this radio | yes | USB, if ANT at all |

**A+C and B+C are refused at compile time**, in the `BUILD_ASSERT` shape
[`backends.md`](backends.md) already uses for `CONFIG_BT` on the direct gate.

**A+B is not mutually exclusive.** It is the combined
USB + Thread dongle: a rider's heart rate drives a fan over Matter while Zwift
is served over USB. Three things make it a different configuration rather than a
merge of the two above, and all three are decisions rather than consequences:

- **No MQTT plane.** A host is present, so values go over USB and Matter carries
  the control plane only. MQTT stays in the hostless bridge build, where it is
  the *normative* path for values — see ADR 0010, which this does not overturn.
- **The scanner is permanent**, put there by the host rather than by a user.
  That is why section 7.2's combined-build rules exist, and why the combined
  build depends on ADR 0013 in a way the hostless bridge does not.
- **Never all three at once.** BLE + RadiANT + Thread is out of scope by
  decision, not by arithmetic.

The Thread-free dongle build (A) is the safe Zwift default. A+B is built beside
it, not instead of it.

#### If the 2-in-1 is wanted anyway, it is a BOM decision

Not two roles on one radio — **a second 802.15.4 part on the same board**. One
design note belongs here rather than being found on a bench: **ANT's RF 57 is
2457 MHz, which sits between 802.15.4 channels 21 (2455) and 22 (2460)**. Two
radios that close on one board desense each other whatever the time-sharing
does. Pin Thread to channel 15 (2425) or 25/26 (2475/2480) and budget antenna
isolation.

The cheaper answer is two USB devices — a border-router-only dongle and an
ANT-only dongle, neither compromised — and the sync handoff page `0x12` already
exists to let two ANT receivers cooperate.

---

## 8. The Matter plane

### 8.1 Endpoint model — one table, keyed on the vocabulary type

**An endpoint is instantiated per announced field, not per binding kind.** The
Matter sink holds one table keyed on the section 7 field type;
`binding_changed` (section 4) walks the binding's fields and instantiates an
endpoint for every type that has a row. A type with no row is not an error — it
is a field the Matter plane declines and the MQTT plane carries.

```c
struct radiant_matter_attr_conv {
	uint32_t attribute;
	int32_t  mul;                 /* 0 = CONSTANT: write `offset` once, at creation */
	int32_t  div, offset;
};

struct radiant_matter_type_map {
	uint8_t  field_type;          /* the §7 vocabulary */
	uint16_t device_type;         /* Matter Device Library, 0 = cluster only */
	uint32_t cluster, attribute;
	int32_t  mul, div, offset;    /* SI -> the cluster's unit */

	uint8_t  n_extra;             /* further attributes in the same cluster */
	struct radiant_matter_attr_conv extra[RADIANT_MATTER_MAX_EXTRA];
};
```

**A row is a list of attributes, not one attribute**, and §8.1a is where the two
things that forced that are set out.

| Field type | Matter device type | Cluster / attribute | SI -> cluster unit |
|---|---|---|---|
| `0x02` occupancy | Occupancy Sensor `0x0107` | Occupancy Sensing `0x0406` / `Occupancy` | boolean |
| `0x10` temperature | Temperature Sensor `0x0302` | Temperature Measurement `0x0402` / `MeasuredValue` | int16, 0.01 °C: `K x 100 - 27315` |
| `0x11` relative humidity | Humidity Sensor `0x0307` | Relative Humidity Measurement `0x0405` / `MeasuredValue` | u16, 0.01 %: `% x 100` |
| `0x12` barometric pressure | Pressure Sensor `0x0305` | Pressure Measurement `0x0403` / `MeasuredValue`, **plus `ScaledValue` and `Scale`** | int16, 0.1 kPa: `Pa / 100`; scaled (in Pa x 10^Scale, Matter 1.5.1 §2.4.5.5): `Pa / 10` at `Scale = -1`, plus constant `Min`/`MaxScaledValue` (§8.1a) |
| `0x25` battery state of charge | — cluster only, on the source's **existing primary** endpoint | Power Source `0x002F` / `BatPercentRemaining` | 0.5 %: `% x 2` |
| `0x16` speed, `0x18` angle | **none, and it is section 1's rule for the second time** | — | MQTT plane only (§8.1a). Wind is what forced the decision; `0x16` also carries FE-C's trainer speed, and it has no cluster either |
| `0x26` heart rate | **none, and section 1 is the whole reason** | — | — |

The derived booleans of section 6 are all type `0x02`, so they are instances of
the first row rather than cases in a switch:

| Name | Occupied when | From |
|---|---|---|
| **Heart rate monitor worn** | the beat accumulator is advancing | §6.1 |
| **Bike in use** | the energy accumulator is advancing | §6.1 |
| **At rest** | worn, and HR below `HR_rest + 0.15 x HRR` | §6.2 |
| **Training, zone 2 or above** | worn, and HR at or above `HR_rest + 0.60 x HRR` | §6.2 |
| **Training, zone 3 or above** | worn, and HR at or above `HR_rest + 0.70 x HRR` | §6.2 |
| **Equipment in use** | FE-C page 16 byte 7 reports `IN_USE` | below |

**Equipment in use is the only one that is not an inference, and it is worth the
sentence.** §8.2 below admits the others stretch the Occupancy Sensor
definition. Fitness equipment is where the stretch disappears: FE-C page 16
carries an explicit FE state — `READY` (2), `IN_USE` (3), `FINISHED` (4) —
which is the machine's own report rather than an answer to §6.1's "is an
accumulator advancing?" heuristic.

It also covers machines §6.1 cannot see. **"Bike in use" is driven by the
`0x30` energy accumulator, which the FE-C adapter posts only from page 25
(Specific Trainer Data).** A treadmill sends page 19 instead, which nothing in
this tree decodes, so without this rule a bound treadmill would publish a speed
and a state enum and assert no activity at all.

**No vocabulary addition was needed**, which matters because §13 forbids adding
a `RADIANT_FIELD_*` until it is allocated in `docs/radiant-telemetry.md` and
`tools/ant_pages.py` in the same change: occupancy `0x02` was already in all
three copies, and this is its own `field_id` (4) among the rule outputs.

**The dwell is asymmetric the other way from §6.1's.** There is no assert dwell
— waiting two seconds to believe a direct report only adds latency to a fact
already established — and there is a clear dwell,
`CONFIG_RADIANT_BRIDGE_RULES_EQUIPMENT_CLEAR_S` (default **30 s**), so that a
runner stepping off for a drink does not flicker a gym display, and a trainer,
which reports READY whenever cadence is zero, does not clear In Use at every
traffic light and interval rest. `STALE` still overrides both, immediately,
which is what stops an unplugged machine reading "in use" forever.

**Do not casually also enable the FE-C adapter's reserved distance and
elapsed-time field ids.** They are reserved deliberately
(`radiant_power_adapter.h`): §6.1's ACTIVE slot is *single-occupancy*, and a
source posting `0x30`, `0x37` and `0x34` would have all three fight over one
`prev_raw` and one dwell. Per-machine utilisation needs a per-field-type slot
map first — a real change, not a free one.

Two additions carry raw bpm and neither is part of tier 1:

| Cluster | Attribute | Carries |
|---|---|---|
| `0x0404` Flow Measurement | `MeasuredValue` | raw bpm, the default-off passenger cluster of §8.3b |
| `0xFFF1_xxxx` (MEI) | `HeartRateMeasurement` | raw bpm, standards-clean, §8.3 |

So a power meter binding instantiates one derived endpoint (*bike in use*), a
heart-rate binding four (*worn*, *at rest*, *zone 2*, *zone 3*), and an FE-C
trainer two (*bike in use*, *equipment in use*), each output switchable at build
time (section 6). The count is what a per-binding-kind table would give; the
table changes the mechanism, not the outcome.

**A measured field gets its endpoint on its second sighting, not its first.**
Common page 84 is decoded on every bound channel, so one stray or spoofed
page-84 frame on a heart-rate strap's ID would otherwise add Temperature,
Humidity and Pressure endpoints that persist in every controller and take
slots in the 16-endpoint table. `radiant_matter.c` therefore creates a measured
endpoint only once the same (source, field id, field type) has been heard
twice, the second time no more than 600 s after the first (a longer gap starts
the count again). ANT+ requires a common page at least once every 121
messages, about 30 s on a 4 Hz channel and 240 s on a 0.5 Hz one, so a real
page-84 sensor appears on its second page 84, and a main-page field such as a
temperature field on its second message. A stale sample never creates
or counts. Derived occupancy outputs are exempt: `radiant_rules.c` announces
each one exactly once, and the rules engine filters its own inputs. **The
limit:** this stops a one-off frame — noise, a stray from a sensor sharing the
ID, a single injected frame. A transmitter that keeps sending page 84 on a
bound ID is indistinguishable from a sensor and gets its endpoints.
`radiant_matter_set_create_after(1)` restores first-sight creation.

**A bridge carries no device provenance in Milestone 1.** A power meter or
trainer with provenance (`docs/radiant-provenance-spec.md` section 12) is bridged
like any other: the bridge is a receiver, it neither verifies nor forwards the
`0xF5`/`0xF6` provenance pages, and nothing on the Matter or MQTT plane
(an occupancy endpoint, the energy accumulator behind "Bike in use", a
published power reading) is verified power. Verification needs the race
server's session through a relay (section 12.4), which a bridge is not.

**The endpoint set is not hardcoded per binding kind** ("a heart-rate binding
instantiates 1, 3 and 4; a power meter instantiates 2", with endpoint numbers as
fixed identities). That is a switch statement per sink per profile, which is
the exact cost section 3's sample bus exists to abolish, one layer up from
where the bus already solved it. The tell is that adding temperature to it
would need a design discussion rather than a table row.

### 8.1a The environmental quantities are the clean case, and it is worth saying out loud

Every other quantity in this document reaches Matter by a compromise: occupancy
is a stretch (§8.2), the MEI cluster is invisible until someone else's code
learns it (§8.3), the passenger cluster is deliberately mislabelled (§8.3b).
**Temperature, humidity and pressure are the case where none of that applies.**
Matter has a device type, a cluster and an attribute for each, with the right
units and the right semantics, and `radiant-telemetry.md` section 7 already
allocated `0x10`, `0x11` and `0x12` against them. Nothing is stretched, nothing
is hidden, and nothing is mislabelled.

They are therefore **tier 1**: they appear on the QR scan with nothing
installed, correctly named, in every controller — the same tier as the derived
booleans and by a much shorter argument.

Two quantities page 84 also carries do **not** get that treatment, and the two
refusals are different in kind: **wind** has no Matter cluster at all and takes
the MQTT plane, while **pressure** has one whose mandatory attribute is coarser
than the sensor (`MeasuredValue` is 0.1 kPa, Matter 1.5.1 §2.4.5.1, against
page 84's 0.01 kPa), so the row also serves the EXT feature's `ScaledValue`,
whose unit is **pascals** x 10^`Scale` (§2.4.5.5) and not kPa. Whole kPa at
`Scale = 2` is the trap: a conformant controller reads that as 1/10 and 1/1000
of the true pressure. Both are below.

**The one trap is that temperature is the only row with an offset.** The
vocabulary's canonical unit is kelvin and Matter wants 0.01 °C, so the
conversion is `K x 100 - 27315` — a scale *and* a shift. Every other type in the
vocabulary is a pure decimal scale, which is why `exp` alone is sufficient
everywhere else, and why a map struct with `mul`/`div` but no `offset`
would look complete and ship a 273.15 K error on exactly one row.
`radiant-telemetry.md` section 7's worked example already states the arithmetic;
the map has to be able to express it.

**Where the values come from:**

| Source | Status |
|---|---|
| A RadiANT `0x60` node whose descriptor announces `0x10`, `0x11` or `0x12` | **Free by construction.** The descriptor names the type, the bus carries it, the table maps it. No adapter, no per-profile code |
| ANT+ Environment `0x19` | **Implemented** — `radiant_profile_env.c` + `radiant_env_adapter.c`, temperature; `device-profiles.md` §3.7 |
| ANT+ common page 84 | **Implemented** — `radiant_profile_common_decode_84()` + `radiant_common_adapter.c`. `device-profiles.md` §3.4. This is the "any device type" path, and the *widest* of the three |
| ANT+ Bike Speed and Cadence `0x79`, `0x7A`, `0x7B` | **Implemented** — `radiant_profile_bsc.c` + `radiant_bsc_adapter.c`, cadence, speed and distance; `device-profiles.md` §3.3. Dongle search row for `0x7B` only, `CONFIG_ANT_DONGLE_BIKE_SPEED`, default n (§3.1) |

The first three are derived from primary documents, and the Bike Speed and
Cadence layouts from the reference design, which is a fact source under
[ADR 0002](decisions.md#adr-0002). **What they differ in is bench
exposure.** No ANT+ environmental sensor is on this bench, so the Environment
and common-page rows are verified against the spec vector, `tools/ant_sim.py`
and ztest, and not against a real sensor. That is a conformance question rather
than an architecture one, and "vector-tested" is not "verified". The Bike Speed
and Cadence row is verified against ztest, the Python mirror and
`tools/ant_sim.py` only; no real sensor has been on air with it.

#### The battery row lands on the source's primary endpoint

`device_type = 0` means "cluster only, on the binding's own endpoint". A battery
field given its **own** endpoint would be, in Matter, a bridged node with no
device type and a single Power Source cluster — a phantom entity in every
controller, sitting beside the real sensor and reporting its battery as though
it were a separate thing in the house.

So a `device_type == 0` row resolves to the source's **existing primary
endpoint** — the first one instantiated for that source that carries a device
type of its own. If there is no primary yet, the row is **deferred, not
dropped**, and at `LOG_DBG` rather than `LOG_WRN`: a battery page arriving
before any measurement is ordinary for a sensor whose common page 82 leads its
first data page, and the next battery sample after the primary exists lands on
it.

**Endpoint budget.** Section 5 sizes the binding table against the Matter
endpoint count and the coexistence budget together, and the environmental rows
are what push on it. They push gently: an environment binding is one or two
endpoints, against four for a heart-rate binding, so the worst case per binding
does not move. Battery costs no endpoint at all. **The worst case
still does not close**, and that is accepted rather than unnoticed:
`RADIANT_BINDING_MAX` is 8 and one heart-rate binding alone announces four
derived booleans, against `RADIANT_MATTER_MAX_ENDPOINTS` 16 — a number that is
not this table's to pick unilaterally, since it must equal the CHIP side's
`BRIDGE_MAX_DYNAMIC_ENDPOINTS_NUMBER` and
`CHIP_DEVICE_CONFIG_DYNAMIC_ENDPOINT_COUNT`. Overrunning it logs a warning and
the field does not appear; it is never a silent drop.

### 8.2 Occupancy is a stretch, not a lie, and that is why it was chosen

**This section is scoped to the derived booleans, and §8.1a is why that scope
needs stating.** Where a vocabulary type has a real Matter device type — `0x10`
temperature, `0x11` humidity — the bridge uses it and no stretch is involved.
Occupancy is what the `0x02` row does, and the argument below is about that row
alone. A reader who takes it for the bridge's general posture will conclude the
design is more compromised than it is.

Matter requires each endpoint to declare a device type from the Device Library,
and there is no wearable, vitals or heart-rate type. **Occupancy Sensor is the
closest honest fit, and it is closer than it first looks** — read each endpoint
as "something is occupying a space":

- *Heart rate monitor worn* — a body is occupying the strap.
- *Bike in use* — a rider is occupying the trainer.
- *At rest* / *Training, zone 2 or above* — the person is occupying a
  heart-rate zone.

That last one is the stretch, and it is a stretch rather than a fabrication: a
zone genuinely is a region, and being in it genuinely is occupancy. **Contact
Sensor (`0x0015`) carrying Boolean State is rejected**: it is not a stretch of
anything. A heart rate is not a door.

Three practical reasons the choice is also the cheap one:

1. **One device type across every derived output.** All six are type `0x02`,
   so they are six instances of one row in §8.1's map rather than six rows.
   No per-boolean decision, and a reader of the code never has to ask why the
   *at rest* endpoint differs in kind from the *worn* one.
2. **Home Assistant renders it as `binary_sensor` with `device_class:
   occupancy`**, which is a sensible label for all of them, where `contact` would
   have read as a door or window on every card.
3. **Apple Home and Google both render occupancy today.** Tier 1 works outside
   Home Assistant with no extra work.

If the Device Library ever grows a vitals type, moving to it is a
recommissioning rather than a format break.

### 8.2a The name is the only thing telling those endpoints apart

§8.2's own argument creates a problem it does not answer. **All six derived
booleans are Matter device type `0x0107` Occupancy Sensor** — *worn*, *active*,
*at rest*, *zone 2*, *zone 3* and FE-C's *in use* — so a controller shows one
sensor as several entities whose type, clusters and attributes are identical.
The **NodeLabel is the entire difference between them**: `MatterBridgedDevice`
serves only Reachable, UniqueID, NodeLabel, ClusterRevision and FeatureMap
(VendorName and ProductName are not in its attribute list, and it is vendored).
A bridge that left the label empty would fall back to the UniqueID
(`3f2a91c40e77b21205`), and its MQTT plane to `RadiANT 4`.

`radiant/src/bridge/radiant_naming.c` composes **`<base> <devnum> <suffix>`** —
`Treadmill 51234 In Use`, `Heart Rate 8842 Zone 2` — and both sinks call it, so
the two planes cannot name one endpoint two different things. Four properties
are worth stating because each is a decision rather than a detail:

1. **It is a pure function over scalars**, not a lookup on a `source`. It is
   called from the CHIP thread and from the bridge pump thread; taking
   `(devtype, devnum, subtype, label, field_type, field_id)` leaves it with no
   state, no lock discipline and a ztest suite that needs no binding table.
2. **The equipment subtype travels on the sample bus, not in the binding.**
   FE-C page 16 byte 1 (treadmill / elliptical / rower / climber / ski erg /
   indoor bike) is *learned from traffic*, which is precisely the distinction
   `radiant_binding.h` draws for `set_period`, so it is posted as
   `RADIANT_POWER_FIELD_FEC_TYPE` (`0x0D`) and each sink caches the one byte.
   It is posted **before** the state and speed in the same page, so an endpoint
   created on the first page 16 is named correctly the first time.
3. **A name may improve after the endpoint exists.** The Matter bridge carries
   a `labelDirty` flag beside `reachableDirty` and pushes NodeLabel through the
   same batched path Reachable uses, then re-persists — which also repairs an
   endpoint *adopted* with a stored name that differs from the composed one (a
   rename over the budget below, a failed write, or a hex-UniqueID label), the
   case that would otherwise keep the stored name forever. The flash cost is
   bounded per boot, and the bound is enforced rather than argued, because a
   transmitter spoofing a bound trainer's channel ID and alternating page 16's
   equipment type would otherwise drive one write per endpoint per second:
   - **Debounce.** `radiant_power_adapter.c` posts the first page 16 after a
     bind at once and accepts a *change* of equipment type only after
     `RADIANT_POWER_FEC_TYPE_CONFIRM` (4) consecutive identical page 16s;
     until then it keeps posting the accepted type. Both sinks see it.
   - **Compare.** Each row keeps an FNV-1a hash of the NodeLabel its stored
     record holds (seeded at creation, and at adoption from the restored
     record), and a rename to that same name writes nothing. Adopting a
     current-scheme endpoint therefore costs no write at boot.
   - **Cap.** At most `LabelPersist::kMaxPersistedRenamesPerSource` (4)
     renames per source per boot reach flash, one charge per rename however
     many rows the source has (`bridge_storage_codec.h`). Past it the live
     NodeLabel still changes and the next boot restores the stored name. A
     re-bind does not refill it. Every rename trigger shares this budget, not
     only page 16: a binding-label or device-number change, the subtype
     dropping to generic on a re-bind, and adopted rows repaired in separate
     flush passes all charge it. A source with more than four rows of stale
     names, or a user renaming a binding more than four times in one boot,
     therefore gets the excess live-only until the next boot, which compares
     and persists again.
   So a source costs at most 4 × its row count settings writes per boot from
   renames. The MQTT sink applies the same cap to retained-discovery re-arms
   on a subtype change.
4. **`struct radiant_binding::label` keeps its meaning** — "what a human calls
   it". A non-empty label replaces the base name and the device number; the
   suffix still goes on, because a labelled strap is still five endpoints. A
   derived name is never written back into it.

The suffix is the half that disambiguates and `snprintf` truncates from the
end, so the worst case (`Fitness Equip 65535 Vert Ratio`, 30 bytes against
`kNodeLabelSize` 32) is a `BUILD_ASSERT` rather than a hope. The label path has
a second `BUILD_ASSERT` of its own — a 15-character label plus the longest
suffix.

**Every series gets a suffix, not only the occupancy outputs.** The type does
not disambiguate: a strap posts a beat count and a beat time beside its bpm, and
without suffixes all three compose to the bare base name. Run against a real
strap and a real FE-C trainer, occupancy-only suffixes gave four collisions
([`evidence/bridge/history.md`](evidence/bridge/history.md)). Unique but ugly
names (`RadiANT 1`) beat readable duplicates. Common pages `0x27` and `0x28`
(minimum and maximum operating temperature) are decoded but never posted
(`radiant_common_adapter.h`); their `suffix_names[]` rows stay, because the ids
are reserved rather than retired.

So `suffix_names[]` carries a row for **every series a source can carry**,
one row per `(field_type, field_id)` shared across all producers of it, with
field id `0` left unsuffixed as the profile's primary reading. And because a
table is only correct until the next adapter, an unmatched non-zero id falls
back to `#<id>` (`Heart Rate 8265 #10`) — deliberately ugly, so it reads as a
legible name *and* a visible request to add a row, and it cannot collide with
the primary. `test_naming.c` asserts the pairwise property over every profile's
real field set rather than checking names one at a time, which is the only shape
in which a duplicate is visible at all.

**One rule-engine consequence.** The equipment type is a second
`RADIANT_FIELD_ENUM_GENERIC` series on the same source as the FE state, so
`radiant_rules.c` discriminates on `field_id` as well as `field_type`. Routed
into the occupancy rule, equipment code 19 would read as "not IN_USE" and clear
the output under a runner still on the belt, four times a second. It is the same
class of defect the `ACTIVITY_SLOT_WORN`/`ACTIVE` split exists to prevent: two
producers, one slot, no discriminator.

Base names are generic equipment nouns with no vendor word and no `ANT+`
prefix, per [ADR 0003](decisions.md#adr-0003).

### 8.3 The MEI cluster carries the number, and is honestly second

A manufacturer-extension cluster under our own MEI carries raw bpm. It is
standards-clean and it costs almost nothing to define. It is **not** the
primary path to Home Assistant, and the doc should not imply it is: a custom
cluster reaches HA only once `python-matter-server`'s custom-cluster table or a
custom component learns it, and that is a change in someone else's repository
on someone else's schedule.

Its actual jobs are the no-broker deployment, and being the thing that already
exists if a controller ever does add support. Ship it; do not lead with it.

### 8.3b The numeric passenger cluster — off by default, and here is the cost

Tier 1 of section 1 gets a user booleans with zero installation. Some users will
want the *number* with zero installation too, and there is exactly one way to
give it to them: publish bpm on a standard numeric cluster that Home Assistant
already renders, and accept that the label is wrong.

**Flow Measurement (`0x0404`) is the least harmful carrier.** Almost nobody has
a flow sensor, so the namespace is empty, and — unlike the alternatives — it
pollutes nothing the user cares about. Temperature would land in climate
dashboards; Electrical Power would land in the energy dashboard and corrupt
statistics that HA computes long-term sums from. Illuminance is log-encoded in
Matter and would need un-mangling. A wrong number in the energy dashboard is a
support ticket; a wrong number in a flow sensor nobody has is a renamed entity.

**§8.1a strengthens this, and it is the one place the two sections interact.**
With `0x10` temperature a real row in §8.1's map, a bpm-as-temperature
passenger would not merely be mislabelled — it would sit in the same controller,
under the same bridge, alongside genuine temperature endpoints, at a plausible
value and with no way for a user to tell which reading is the real one. That
turns a renamed entity into a wrong one, so Flow Measurement is the choice by a
wide margin.

**It is off by default**, and the reason is worth stating rather than assumed:
shipping deliberately mislabelled entities as a default is how a product feels
untrustworthy, and a user who never enables it is never lied to. A user who
enables it has opted into a known trade with a documented reason.

Three tiers of honesty, then, and they should be presented to the user in this
order: booleans (correct and free), MQTT (correct and one add-on), passenger
cluster (free and mislabelled).

**Implemented, off by default.** `radiant_matter.c` has no Kconfig, so the
switch is a runtime call, `radiant_matter_set_hr_passenger(bool)`; nothing calls
it unless an image opts in, and `apps/dongle_thread` does so only with
`CONFIG_ANT_DONGLE_MATTER_HR_PASSENGER=y` (default `n`). On, `0x26` heart rate
gets a row: a Flow Sensor (`0x0306`) endpoint with a 2 bpm deadband and a 60 s
heartbeat. Home Assistant displays exactly the bpm figure (unit shown: m³/h):
72 bpm shows as 72.0. Flow Measurement `MeasuredValue` holds bpm × 10 because
the cluster's unit is 0.1 m³/h and HA divides by 10 (`FlowSensor` in Home
Assistant's `components/matter/sensor.py` sets `device_to_ha = x / 10`). The
× 10 is the cluster's encoding; the user converts nothing. Heart
rate streams, so that heartbeat really does fire, unlike the change-only
occupancy row's. The endpoint is one more per strap out of the 16 of §8.1.
`radiant_matter_reset()` does not turn the switch off.

### 8.3c A bike light as an On/Off Light — experimental, and off

An ANT+ bike light (`0x23`) is the one bound device the bridge can also
command, so it is the one with an obvious Matter shape: an **On/Off Light
(`0x0100`)** whose OnOff is the light being on. It is behind
`CONFIG_RADIANT_MATTER_BIKE_LIGHT` (radiant/Kconfig, **default n, and it stays
n**: no image ships it). `apps/dongle_thread/matter_bike_light.conf` turns it
on with the light decoder and `CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL`.

**Off, a light never reaches the Matter plane.** One guard,
`radiant_matter_devtype_admitted()`, is false for `0x23`; the glue sink asks it
at each bind and treats a refused binding as the index unbound: rows dropped,
the source forgotten by `radiant_matter.c`, its samples not passed on. The
On/Off Light row, its device type and the command path are not compiled. (A
light's booleans have no row anyway, and its common-page battery maps only to
Power Source, which the glue declines; the guard makes that a rule rather than
an accident.) The release row asserts the symbol is not set.

**On, one endpoint per light.** The row is keyed on the source, not on the
field type, because booleans are common (a radar's Available, the light's own
Available and Connected): the glue marks a light's source
(`radiant_matter_set_light_source()`) and only its ON field
(`mode != 0`, `radiant_light_adapter.c`) gets a row, change-only like
occupancy. Its other fields, the common-page battery included, get none.

**The attribute is the light, not the command.** On/Off/Toggle reach CHIP's
on-off-server, already in the image for the ANT+ Discovery switch on endpoint 2, whose
write to the external attribute lands in the device's `HandleWrite()`. That
queues a request for the light (`light_ctrl.c`: On resumes the last mode the
light was seen in, mode 1 if none; Off is mode off) and returns without
storing anything. The attribute changes when the light's page 1 does, about a
second later. It shows the light's last report, never a commanded state, so a
refused or lost command needs no revert.

**A light no longer heard reads off.** The adapter's Available = 0 (2 s
without a light page) or a STALE re-post of ON writes OnOff 0, the occupancy
rule ("not known to be on"); Reachable still means bound. Without it a light
out of range would read "on" for ever, and the on-off-server, which writes
nothing when OnOff already reads the command's value, would swallow every On.
In the ~1 s before the light reports a command, a second Toggle reads the old
value too, so two quick Toggles give On, On. A request that cannot be queued (no bound light behind
the endpoint, the queue full) fails the command; a queued one succeeds at once,
because the CHIP thread never waits for the radio. Each request carries the
binding's uuid and is answered `no_light` if the index was rebound before its
turn. Results are logged; a Matter image has no MQTT.

**Not certifiable, and not meant to be.** Feature map 0 (no Lighting feature),
so no Groups, Scenes, OnTime or StartUpOnOff. With Lighting, the server's init
would write OnOff from StartUpOnOff at every endpoint creation, which here
would be a radio command nobody asked for. No ZAP change: the on-off-server and
its three commands are already compiled, and a dynamic endpoint lists them
itself.

**Known gaps.** A stored On/Off Light endpoint restored by an image without
the option is a type that image does not serve; it keeps its slot until the
orphan collector takes it, like any other unknown type. Mode and network
control stay on MQTT.

### 8.4 The dongle as a Matter client — the latency floor

For "elevated HR → fan on", the dongle does not need to represent heart rate in
Matter at all. It needs the **Binding cluster** and client-side `On/Off` and
`Level Control`, so a commissioner binds it to the fan once and the rule
thereafter runs entirely on the nRF with no hub in the path. This is the Matter
light-switch pattern, and it is the lowest-latency and most robust form of the
headline feature.

Caveat, stated because it decides whether this can be the only path:
controller-side support for *configuring* bindings is thin in practice. So ship
8.1 as well and let a hub route when binding is unavailable. Client binding is
the good path, not the only path.

### 8.4a Two fans, and they are not alternatives

This document and the fan kind of the Equipment Component Service
(`radiant-future-components.md` §12, page map in `device-profiles.md` §3.27)
both describe turning a fan on from
a heart rate, and a reader can easily take them for two competing designs with
one of them redundant. They are not. **They are the same rule evaluator driving
two different fans, and which one applies is decided by the fan, not by us.**

| The fan speaks | Where RadiANT firmware runs | Last hop | Specified in |
|---|---|---|---|
| **RadiANT** — device type `0x62`, component kind 8 | **on the fan itself.** The fan is an Equipment Component: a RadiANT master with state pages, and the same service on BLE | An authenticated command: on RadiANT a page 32 burst (`SET_SPEED` = `MOVE_TO`, `0x28`, the speed in %; `STOP`, `0x05`), on BLE the same body on the Control Point. The bridge holds a controller slot with the *head unit* role. Sink: `radiant_fan_sink.c` (`CONFIG_RADIANT_BRIDGE_FAN_SINK`), below | `radiant-future-components.md` §12, `radiant-actuator.md` §14-15 |
| **Matter, but not RadiANT** — an ordinary smart fan | **on the bridge only.** The fan has no ANT radio and never hears of RadiANT | Matter `On/Off` and `Level Control`, client-side, over Thread (§8.4, unchanged) | this section |

Two consequences worth stating, because each is easy to get backwards:

- **The `0x62` path does not need this document at all.** A head unit with an
  ANT radio commands a `0x62` fan directly — no Thread, no Matter, no bridge, no
  hub. That kind exists so a fan *vendor* can ship an ANT product, and the
  rule that the head unit runs the control loop (the fan holds no thresholds
  and hears no heart rate; `radiant-future-components.md` §12.2) is what keeps
  it implementable by a vendor with no ANT receiver in the product. When the
  bridge drives one, it is an ordinary controller in a *head unit* slot: its
  commands are tagged with that slot's key, and the fan's own controls
  override it until the fan's override timeout (10 minutes by default)
  ends.
- **The Matter path cannot use `0x62`, and no amount of profile work changes
  that.** The fan has no ANT radio. The only thing the bridge can send it is
  Matter, which is precisely why §8.4's client binding is the mechanism rather
  than a convenience.

The two share everything above the last hop: the same sample bus (§3), the same
binding table (§5), and the same rule evaluator (§6) producing the same derived
booleans. Only the final carrier differs, which is what the sink registry of
section 4 is for — a `0x62` fan and a Matter fan are two sinks, not two
architectures.

**The RadiANT fan sink** (`radiant/src/bridge/radiant_fan_sink.c`,
`<radiant/radiant_fan_sink.h>`, `CONFIG_RADIANT_BRIDGE_FAN_SINK`, default
off). Implemented 2026-12-19. It reads only the rule evaluator's own outputs
— the DERIVED occupancy samples *Worn*, *At Rest*, *Zone 2* and *Zone 3*
(§6.1-6.2) — and drives the fan through `radiant_act_controller`, exactly as
a head unit would:

| The highest level over every worn strap | Speed (Kconfig default) |
|---|---|
| no strap worn | nothing sent; `STOP` after *T* (below) |
| worn, at rest | `_SPEED_REST`, 0 % |
| worn, below zone 2 | `_SPEED_EASY`, 30 % |
| zone 2 | `_SPEED_ZONE2`, 60 % |
| zone 3 | `_SPEED_ZONE3`, 100 % |

- **Commands.** `Request Control` first in every session of the fan
  (description revision `0xFF`, battery `0xFD`: the bridge has none), then
  `SET_SPEED` with the command reason `0x25` (class 2 *external automation*,
  detail 5 *physiology*; `radiant-actuator.md` §12.7). The fan rounds a
  stepped or floored target up (future-components §12.3); the sink sends the
  percentage and never treats the rounded value it reads back as a mismatch.
- **Only on a change, rate limited.** A speed goes out when the rule's target
  differs from the one the fan last took, never per sample (§12.2), and no two
  speed or stop commands are closer than `_MIN_INTERVAL_S` (10 s): a target that moves inside
  the interval is sent once, as its newest value, when the interval ends. One
  command is in flight at a time, retransmitted every second (four fan
  periods) until a tagged page 33 answers it or the controller gives it up at
  2.52 s, and every command carries a maximum age of 2.56 s (code 9) so that
  the copy at 2 s can still run: with the fan's default (1 s) a copy arrived
  *expired*, and a command whose first burst broke never ran (bench
  2026-12-21, B5 b5_s1d, 44 % of the bridge's bursts broken); and no burst of the sink's goes out within a second of one whose
  answer has not come. The fan sends its tagged answer once, in its next
  message, and a burst of ours in that window breaks both: copies one period
  apart (the first design) met each answer, so none was ever heard (bench
  2026-12-21, B5: Request Control ran six times at the fan, 64 bursts broken,
  no speed sent).
- **Override.** The fan's own controls rank as the rider remote and override
  the bridge for the fan's override timeout (10 min by default, §12.3). The
  sink stops on either sign — page 1 byte 4 bit 4 (*operator override*), or a
  `SET_SPEED` answered *blocked: overridden* — and sends nothing until page 1
  shows the override ended; then it sends the target it holds now, once.
  Refused with no page 1 showing the override, it tries once more 630 s
  after the refusal. An override learned from a refusal ends only on a page 1
  newer than the refusal (its SEQ moved on): a page 1 still in flight from
  before would end it at once, and the next speed be refused again every
  minimum interval. (The fan core renews an override on each press at the
  fan, so it ends at the timeout or a mode change, not at the rider's next
  press.) Any other
  refusal of a speed (battery, fault, mode) is not repeated for the same
  target. A refused `STOP` is no refused target: a later 0 % still goes.
- **Answers that are not refusals.** *Superseded* means a newer command
  (the fan's own controls, another controller) took the fan: the target is
  asserted again, rate limited as any change. *Expired* means it came too
  late to run and ran nothing: it goes again at once, the minimum interval
  counted from the command before it (a second *expired* in a row waits the
  interval); a `Request Control` answered *expired* is no refusal and goes
  again too (b5_s1d: taken as a refusal, it held control back 30 s twice,
  and the fan stopped by rule in zone 3). *Rejected: stale session* and
  *failed: restart* mean the fan restarted: control is taken again and the
  target goes once.
- **A `STOP` is owed until the fan answers it.** One lost to a restart, a
  new session, a stale-session refusal, an override refusal or an
  unanswered burst goes again when the hold ends; only a `STOP` the fan
  answered (or refused for good: mode, not permitted) is settled.
- **Keep-alive** (owner ruling 2026-12-19). A fan that declares *safe
  position after T* (page 49 subpage 1) stops by rule when no controller
  whose role may command motion has sent anything for T; the sink sends
  only on a change. So while a strap is worn and the sink holds control,
  it sends a Query of page 49 subpage 1 whenever nothing else has gone out
  for T/6 (at least one fan period, 250 ms), during the hold after a
  given-up command too: the hold holds back commands, not the fan's timer.
  At T/3 six lost bursts in a row (two keep-alives and their copies) let T
  pass, and on a link that breaks 44 % of the bursts in runs that happened
  in a 20-minute ride (b5_s1d); at T/6 fifteen must. The query moves nothing and is recorded nowhere;
  its tagged answer is the policy itself. The rotation carries subpage 1
  only every few minutes, so until it has been heard the query asks for it
  every 5 s. A fan that holds is sent no keep-alive; with no strap worn
  none is sent, and *T* runs out as it should. A keep-alive whose tagged
  answer is not heard is copied under its counter, as a command is, until
  2.52 s. And when the fan answers a keep-alive first sent *T* or more after
  the last command it is known to have taken, it may have stopped by rule
  unseen - that keep-alive cleared *at fallback* before any page 1 showed
  it - so the sink sends its target again (bench 2026-12-21, B5: keep-alives
  sent once, two lost in a row, the fan at 0 % while the sink held
  "sent 100").
- **A new session of the fan** (page 48 shows another id). The command in
  flight belongs to the old session and is dropped (a `STOP` stays owed);
  the sink takes control again and sends its target as a new command. The
  controller's resend of a command refused *stale session* waits for a
  tagged answer under the new id (`radiant-actuator.md` §6); the sink drops
  its own resends, since it sends the target afresh, and passes on the
  application's.
- **Stop after *T*.** §12.6: a head unit that drives a fan sends `STOP` when
  its activity ends. Once no strap has been worn for `_STOP_AFTER_S` (60 s) —
  taken off, or off the air, which liveness and the rule evaluator turn into
  *Worn* false at once — the sink sends `STOP` (reason `0x20`), once. Only
  after it drove the fan for a rider, so a bridge booting with nobody there
  leaves alone a fan switched on by hand. `STOP` is obeyed during an
  override (§12.5), which is the point: the rider has gone.
- **The fan's link.** A fan unheard for 5 s is lost: nothing is sent to it.
  Heard again — or restarted with a new session id, or showing page 1's
  *at fallback* bit after its own *safe position after T* — it gets
  `Request Control` if needed and the current target, once. A command left
  unanswered makes the next one wait the minimum interval, doubling to 5 min
  while nothing answers, so a fan the bridge hears but cannot reach is not
  sent a burst train. A `STOP` given up that way is still owed and goes
  again when the hold ends.
- **The application's part.** The sink owns no radio and no keys. The
  application pairs the fan with the head-unit role, keeps its
  `struct radiant_act_ctl`, opens the fan's channel, and calls
  `radiant_fan_sink_attach_ctl()`, `radiant_fan_sink_heard()` with every page
  of the fan (in place of `radiant_act_ctl_hear()`), and `radiant_fan_sink_run()`
  once a fan period; it sends each burst the sink hands it. Resetting the
  sink keeps the application's I/O: an attached sink is detached first. In
  `apps/dongle_thread` that is the Equipment Component controller of
  `act_ctrl.c` for its kind-8 component.

The withdrawn smart fan profile (device-profiles.md §5.2: the `0x60` envelope
with page `0x10` *set level* commands) had no implementation, so nothing was
removed with it: this sink is the first code on that path.

**Neither is the generic case, and v1 does not attempt one.** An ANT+ device
sending a generic command that the bridge relays to an arbitrary Matter actuator
— a remote button mapped to whatever the user likes — is a third thing, and it
is out of scope here: it would need ANT+ Controls `0x10`, which
`device-profiles.md` §9 records as unimplemented on community and open-source
evidence, and it raises a mapping-registration question neither path above has
to answer. Section 13.

### 8.5 Commissioning is what pays for the Matter stack

Commissioning provisions the Thread operational dataset over BLE. That is how
the device joins the network the MQTT plane runs over, and it is why a build
whose data plane is entirely MQTT still wants a Matter stack. Section 1 states
the argument; it is repeated here only because it is the thing most likely to
be optimised away by someone counting flash.

### 8.6 What the bridge stores, and what boot does with an unreadable store

The Matter image keeps its bridged endpoints in Zephyr settings under `br/`, so
a controller's entities, history and automations survive a reboot. The
bridge's other records are the binding records of §5 (`radiant/bind/<n>`) and
the heart-rate profiles of §6.5 (`radiant/hrp/<uuid>`). The `br/` names, the
UniqueID derivation and the format number are frozen at the first published
Matter image ([ADR 0028](decisions.md#adr-0028)) and pinned by golden vectors in
`apps/dongle_thread/tests/matter_storage`; `BridgeStorageManager` takes them
from `StorageLayout` in `apps/dongle_thread/src/matter/bridge_storage_codec.h`.

| Key | Holds |
|---|---|
| `br/ver` | the record format, **2**, in one byte |
| `br/brd_cnt`, `br/brd_ids` | the count and the list of stored record indexes |
| `br/brd/<index>` | one bridged endpoint (`BridgedDeviceV2`) |
| `br/brd_ep_hw`, `br/brd_ep_mk` | the endpoint high-water mark, and its marker (**1**) |

**The UniqueID** starts from `UniqueId::StableKey(devnum, devtype, trans_type)`,
FNV-1a 64 over (device number low byte, high byte, device type, transmission
type). A derived output's UniqueID is the key as `%016x` plus the field id as
`%02x`, 18 characters; a measured field's adds `t` and the field type as
`%02x`, 21 characters (§9.1). Lowercase, zero-padded. A re-rolled device number
therefore makes new entities, which is accepted.

**Boot classifies the store before anything is restored**
(`RadiantMatter::StoreStartup::Classify`, called from
`BridgeStorageManager::CheckStoreVersion()`):

| `br/ver` | Other keys under `br/` | Boot |
|---|---|---|
| 2 | any | restores the stored endpoints |
| any other value | any | refuses the store |
| unreadable, or not one byte long | any | refuses the store |
| absent | none | an empty store: writes `br/ver` = 2 and starts |
| absent | some | refuses the store: the version was lost, or the store is not this bridge's |

A refused store is logged and left untouched: boot writes nothing, and the
bridged endpoints stay off. Nothing a converter or a recovery could still read
is overwritten. The way out for a user is the full wipe, holding `sw0` for 20 s
([`apps/dongle_thread/README.md`](../apps/dongle_thread/README.md#starting-over--factory-reset)).
A format change ships as a deliberate edit to `Classify` plus a boot-time
converter; a failing golden vector means "write the migration", never "update
the vector".

---

## 9. The MQTT plane

### 9.0 Plain MQTT over TCP. Not MQTT-SN, and here is why

**MQTT-SN is rejected.** It is a UDP protocol that requires an **MQTT-SN
gateway** to translate into real MQTT before any broker will see it, and nothing
in a Thread network, a border router or Home Assistant performs that
translation. Adopting it would mean shipping a gateway daemon — which is
precisely the class of thing section 1's tier table exists to avoid.

The constraint MQTT-SN was designed for does not apply here. It targets networks
with no TCP — Zigbee, raw 802.15.4. **Thread is IPv6 with a real TCP stack**;
in Zephyr, OpenThread is an L2 beneath the native IP stack, so `CONFIG_NET_TCP`
plus `CONFIG_MQTT_LIB` is an ordinary configuration. Plain MQTT to Mosquitto, no
gateway, no translation layer, nothing to maintain.

Two routing facts make this less fragile than it sounds, and both are worth
knowing before someone proposes a workaround for a problem that is not there:

- **OTBR provisions its own ULA prefix** and advertises it on the LAN, so a
  Thread node reaches the Home Assistant host over IPv6 **even where the user's
  ISP and router have no IPv6 at all**. No NAT64 required. This is the same
  mechanism that already makes Matter-over-Thread work for everyone.
- **On the common HA hardware the border router and the broker are the same
  box.** The path is Thread → border router → localhost. There is very little
  routing left to go wrong.

### 9.0a Provisioning: address is solvable, credentials are not

Section 1 tier 2 costs a provisioning step. It splits into two halves with
different answers, and conflating them makes the problem look worse than it is:

- **Address — solvable in principle.** Once on the network the bridge can
  resolve `homeassistant.local` through OTBR's DNS-SD Discovery Proxy and assume
  a broker on that host at 1883, which is true of very nearly every HA install.
  **Two things to verify on real hardware before depending on it:** whether HA's
  OTBR add-on enables the Discovery Proxy, and the expectation that the
  Mosquitto add-on does *not* advertise `_mqtt._tcp` — so a clean DNS-SD browse
  for a broker finds nothing and the `homeassistant.local` heuristic is doing
  the work.
- **Credentials — irreducible.** The Mosquitto add-on requires a username and
  password unless anonymous access is deliberately enabled. No discovery
  mechanism produces a password. Something must carry it to the device.

So provisioning shrinks to credentials rather than disappearing. The intended
vehicle is a **browser-based setup page over WebSerial** — the pattern ESPHome
users already recognise, supported by Chrome and Edge on every desktop platform,
and installing nothing. The dongle already carries MS OS 2.0 descriptors for
WinUSB binding, so either WebSerial over a CDC interface or WebUSB against the
existing vendor interface is reachable.

**It is an optional step for tier 2, not a first-run flow.** Matter
commissioning already handles the network join (section 1), so a tier 1 user
never sees this page at all.

### 9.1 Topics

```
radiant/<bridge_id>/status                         retained, LWT
radiant/<bridge_id>/<binding_uuid>/status          retained, per-sensor liveness
radiant/<bridge_id>/<binding_uuid>/<field_key>     the value
radiant/<bridge_id>/<binding_uuid>/cmd/<field_id>  inbound; becomes page 0x10
radiant/<bridge_id>/<binding_uuid>/light/set       inbound; a bike light command
radiant/<bridge_id>/<binding_uuid>/light/result    the command's outcome
radiant/<bridge_id>/pairing/set                    inbound; open or close the pairing window
radiant/<bridge_id>/pairing/result                 the command's outcome
```

The `pairing/` pair exists only with `CONFIG_ANT_DONGLE_MQTT_PAIRING`
(default n; the topic tree is unauthenticated, §10.1c, so it gives anyone who
can publish to the broker the reach a press of sw0 has). `pairing/set` takes
`open` (the window over every discovery row, as a press of sw0), `open
<profile>` (the window for one profile, §10.1b) or `close`. `<profile>` is a
row key of `apps/dongle_thread/src/self_rows.h` - `heart_rate`, `power`,
`fitness_equipment`, `environment`, `running_dynamics`, `radar`,
`bike_light`, `bike_speed`, or with the controller an Equipment Component kind (`fan`,
`brake`, `aero`, `tire`, `strength`, `dropper`, `suspension`,
`gear_changer`) - or the device type as a number (`0x78` or `120`).
`pairing/result` answers each with `open ok`, `open <profile> ok` (the key),
`close ok`, `open <profile> unknown_profile` (a well-formed name this build
has no discovery row for) or `refused` (not a command). A retained command
is dropped.

The `cmd/` topic is reserved for the reverse path of §12's phase 7. The sink
does not subscribe to it yet.

The `light/` pair exists only with `CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL`
(default n). `light/set` takes `connect`, `mode <1-63>`, `off` or
`disconnect` for a bound `0x23` light, and for a network: `join <uuid>` (this
light joins the network of the main light with that binding uuid, 16
lower-case hex digits), and `mode <1-63> all` and `off all` on the main
light's topic (every light). `sync off` and `sync on` turn a RadiANT light's
group sync across riders off or on (page `0xFA`); on the main light's topic
they apply to its whole network. `light/result` answers each, on the topic of the uuid the command was
sent to (even if that index is another light's by then), with
`<command> ok`, `failed` (never confirmed by the light's page 1; also a light
that does not know `sync`), `lost` (the
light went away), `busy` (the queue of 4 was full, or 4 connected lights
already hold every controller), `no_light` (that uuid is not a bound light on
a self channel, or no longer the binding at that index when the command's
turn came), `no_network` (join: that main light is not one this dongle
connected) or `refused`. One command runs at a time. While connected, the
dongle keeps each main light with a page 18 every 20 s. See
`docs/device-profiles.md` §3.21 and `apps/dongle_thread/src/light_ctrl.h`. A
field key is a number, with an optional `d`, so `light` cannot collide with
one.

`binding_uuid`, not a device number — section 5.

**`<field_key>` is the field id, prefixed with `d` when the sample is derived**,
and that prefix is load-bearing rather than decorative. A field id is unique per
source only *within one producer*: §3 gives `0x00`–`0x1F` to the profile adapter
and `0x20`–`0x3F` to the common-page adapter, but `radiant_rules.c` posts its
derived booleans **onto the same source starting at id 0**, straight over the
profile block. Keyed on the bare id, a strap's computed bpm and its *worn*
boolean (both id 0) would share one state topic, one `unique_id` and one bit of
`announced`. The derived samples are the ones that do not own the id space, so
they are the ones that move; every other topic keys on the bare id.

**The Matter plane keys on the field type too.** An Environment sensor's
temperature is profile-block id 0, the id *worn* is posted on. So the Matter
plane keys endpoints and deadbands on `(source, field_id, field_type)`, the
*worn* rule skips a source bound as Environment (device type 0x19), and a
measured endpoint's UniqueID carries its field type (§8.6). A restored endpoint
nothing claims stays until the bridge runs out of device slots; then the oldest
unclaimed restored endpoint is removed first (`ant_bridge.cpp`,
`CollectOrphanIfFull()`).

### 9.2 Discovery is the descriptor, transcribed

The retained discovery message is generated from `binding_changed`, and every
field in it comes from somewhere the envelope already defines:

| Discovery key | Source |
|---|---|
| `unit_of_measurement` | the vocabulary's canonical unit, converted by `f_type` |
| `state_class` | `total_increasing` if the `accumulate` bit is set, else `measurement` |
| `device_class` | the vocabulary type, where one maps; omitted where none does |
| `suggested_display_precision` | derived from the field's `exp` and width |
| `expire_after` | the channel period x 8, in whole seconds (§9.3b); omitted on derived and rotated fields (§9.3a) |
| `availability_topic` | the per-binding status topic |
| `unique_id` | `binding_uuid` + field id |
| `name` | `radiant_naming_format()`, the same composer the Matter plane uses — §8.2a. **`unique_id` keys on `binding_uuid`, not on the name**: the name carries a device number because a human reads it off the sensor, while the topic and the id are what automations and history are keyed on |

**A discovery message is sent once per `(source, field_id)`.** `announced[]`
is a `uint64_t` with a `BUILD_ASSERT` tying its width to
`RADIANT_FIELD_ID_COMMON_MAX`, so the common-page block (`0x20`–`0x3F`) is
covered. A bitmap narrower than its index has to be a build error, because the
failure is silent: values go to topics Home Assistant was never told about, no
entity appears, and nothing logs.

`expire_after` is the one to get right. It is the MQTT expression of the
envelope's rule that **"no data" must never be produced silently**
(`radiant-telemetry.md` section 8), and without it a strap that walks out of
range leaves its last reading on screen indefinitely — which for a
heart-rate-driven AC is not a stale number, it is a wrong actuator.

**This is the one contract in the bridge that we do not own.** Home Assistant
versions its discovery schema, and it will move. Keep the generator in one
place, keep it table-driven off the vocabulary, and treat a schema change as a
table edit.

### 9.3 Availability, three levels

Bridge (LWT), sensor (per-binding status), and value (`expire_after`). All
three are needed and none substitutes for another: the bridge can be up while a
strap is gone, and a strap can be present while one field has stopped
advancing.

### 9.3a `expire_after` belongs to the PAGE, not to the channel

Not every field repeats on every message, so a per-channel expiry would grey
out fields between their own pages:

| class | how it repeats | `expire_after` |
| --- | --- | --- |
| derived (`RADIANT_SAMPLE_DERIVED`) | on debounced state **change** — minutes, or never | omitted |
| rotated (`RADIANT_SAMPLE_ROTATED`) | once per **page rotation** — ~1 s on FE-C, one message in 121 for a common page | omitted |
| everything else | every message | channel period x 8 |

An FE-C trainer carries speed and FE state on page 16, power and event count on
25, energy on 26 and equipment type on 54, so a channel-period expiry would grey
out its entire entity set between its own pages, and the occupancy booleans
just after each change. Omitting the key is the honest answer rather than a
guessed longer one, because §9.3's *second* level already covers "this sensor
is gone" through the per-binding availability topic, which is driven by
`RADIANT_SAMPLE_STALE` and does not depend on any field's update rate.

`ROTATED` is set **by the decoder**, the only layer that knows which page a
value came off. It is a static property of the profile, not something learned
from arrivals — `radiant_liveness.h` explains at length why learning it is
refused.

### 9.3b The same assumption, one layer down: liveness

Liveness makes the same distinction one layer down. The quiet that matters
belongs to the **source**: nothing from it at all for 8× its period. A page
rotation is still traffic, so it cannot fake that. When a source does go quiet,
every tracked field of it is posted stale, so sinks still learn per field. A
per-field expiry would expire each rotated field between its own pages, and
because §9.3's per-binding availability topic is driven from STALE, a healthy
trainer would flap offline and back once a second.

**Why 8×, not 3×.** Liveness hears *samples*, not frames, so a page no adapter
decodes is silence. An FE-C treadmill rotates 16, 16, 19, 19, 17 and only page
16 posts, so its source is quiet for 4 periods (1.0 s) on every rotation, past
3× (0.75 s), and each STALE would force *equipment in use* false. 8× is the
count after which the ANT channel itself raises `RX_FAIL_GO_TO_SEARCH`
(`RADIANT_CHANNEL_RX_FAIL_TO_SEARCH`), so "gone" means the same thing above and
below the bus. A strap out of range is reported after 2.0 s at 4 Hz.

`RADIANT_LIVENESS_FIELDS_PER_SOURCE` is 8, above the seven fields
`radiant_power_adapter.c` publishes on one FE-C source, and `bridge_pump.c`
logs the `no_slot` counter beside `tracked` every sweep, so a field that is not
being watched shows up as a number. A refused sample still counts as heard for
its source: the field is not watched, the device is still there (owner ruling
69, 2026-12-21).

**Presence markers and the Equipment Component keepalive.** A sample flagged
`RADIANT_SAMPLE_PRESENCE` (`radiant_bridge.h`) is a boolean "this source is
heard" (1) or "it went silent" (0), not a reading. Liveness keeps no field slot
for it and never re-posts it stale; its 1 re-arms the source like any arrival,
its 0 does not. The Equipment Component adapter (`apps/dongle_thread/src/act_ctrl.c`)
posts pages 1 and 2 only when they change or every 10 s, so an idle fan at
4 Hz posted nothing for 10 s and its status flapped offline 2 s after every
post. It now posts its `available` (field `0x10`) as a presence marker: 1 on
the first page, again at most every `act_keepalive_ms()` while pages keep
coming — min(1 s, half the 8-period window), 1 s at 4 Hz, 500 ms at 8 Hz — and
0 after 3 s with no page (owner ruling 68). Only a page sends the keepalive, so
when the pages stop it stops and the source goes stale on the usual 8 periods.
The MQTT sink publishes a presence value only when it changes (per source, since
the last connect or rebind), so the keepalive adds no MQTT traffic; a repeat
still brings the status topic back `online` after a STALE, as any fresh sample
does.

The Bike Lights adapter (`radiant_light_adapter.c`) had the same gap: it posts
page 1's values on change and every 32 own page-1s (about 6 s at 8 Hz), and
liveness expires a light 8 periods (1 s at 4084 counts) after the last sample,
so an unchanging light read offline for about 5 s of every 6 (bench B2,
2026-12-21). Its `available` (`0x10`) is now a presence marker too, with a
keepalive every `RADIANT_LIGHT_KEEPALIVE_US` (400 ms) while pages come; its 0
after the 2 s timeout no longer re-arms liveness for a second STALE burst.

The status topic is published once per change of state (`mqtt_avail.h`):
a STALE burst re-posts every tracked field, one record each, and each used to
publish its own retained `offline` (seven at once for a light). A presence
marker's 0 now publishes `offline`; it used to count as a fresh sample and
publish `online` at the moment its producer reported the source gone.

### 9.4 An unreachable broker must not stall the bus

The lazy connect of §9.0 runs on the **shared drain thread**, and sinks are
drained serially — so anything slow in this sink is slow for *every* sink.

So the connect does not run there. `mqtt_connect()` blocks: it does the TCP
handshake synchronously, and against an unreachable broker it returns
`-ETIMEDOUT` only when the stack gives up (3.0 s on this bench). The connect
therefore runs on the MQTT keepalive thread, which **releases the sink's lock
while it blocks**. The sample path only requests a connect (the keepalive picks
it up within 500 ms) and declines rather than waits while one is in flight; the
sample that asked is not published. The CONNACK wait is bounded for the same
reason.

A failed attempt is spaced by a **doubling backoff, 5 s to 5 min**
(`mqtt_backoff.h`), so a broker that is not there yet — the normal state
throughout Thread attach — cannot hold the bus down. An unparseable broker
address goes straight to the cap, since it cannot start working.

The collateral of getting this wrong is not confined to MQTT: a sink that
blocks the drain thread starves `radiant_rules.c` of a coherent accumulating
series, so §6's rule engine posts nothing, and a Matter sink in the same build
starves with it. The worst publish time and the bus's `posted`/`dropped` are on
the sink's 60 s stats line (`max_pub_ms`); the bench A/B behind this design is
in [`evidence/bridge/history.md`](evidence/bridge/history.md).

---

## 10. Privacy, and the commercial cohort case

### 10.1 Normative from v1, even though the cohort sinks are not

Three rules, in the design from the first commit because none can be retrofitted
onto a bus that was not built for them:

1. **Binding is explicit opt-in.** No promiscuous ingest, ever. Section 5, and
   it is also the radio rule of section 7.2.
2. **Bounded, non-reconstructable per-person state only.** The bridge holds current value
   and rule state. It is not a logger. A device that keeps a history is a device
   that can be seized, subpoenaed or stolen with the history in it.

   **The test has three parts**, and section 6.3's heart-rate histogram passes
   all three:

   - **Bounded.** Fixed size, known at compile time — 76 bytes, and the store
     itself is capped at `CONFIG_RADIANT_BRIDGE_HR_PROFILES` slots (§6.4).
     Nothing grows with time or with session count.
   - **Non-reconstructable.** A marginal distribution over 38 bins carries no
     ordering and no timestamps. No workout, no session, no event and no
     sequence can be recovered from it. It is a shape, not a record.
   - **Forgetting.** The halve-on-saturation rule of §6.3 means old observations
     decay out rather than accumulating indefinitely.

   A raw sample log passes none of the three, which is the distinction the rule
   was written to draw in the first place. The residual risk is that ~76 bytes
   of coarse distribution is weakly identifying; it is small, it is stated, and
   rule 3 is what a deployment uses when small is not small enough.
3. **Aggregate-only is a build-time mode**, not a runtime setting. In that
   build the per-person sinks are not linked, so "it was configured wrongly" is
   not a possible incident. No aggregate-only build exists yet (§10.2). When one
   does, **it sets `CONFIG_RADIANT_BRIDGE_HR_PROFILES` to 0**: no histograms, no
   personalisation, prior-only thresholds everywhere, which §6.3 makes a
   supported configuration rather than a degraded one.

The honest framing for a product page, and it is defensible: ANT+ heart rate is
**unencrypted on air already**, so anyone in range has it whether this bridge
exists or not. This design does not widen that, and it declines several
opportunities to.

That said — continuously broadcast individual heart rate is biometric data, and
in some jurisdictions and some employment contexts it is a regulated category.
That is a legal question this document does not answer and should not pretend
to; what it does is make the aggregate-only build the one a deployment can
choose without asking us for a feature.

### 10.1a One device, one channel

Rule 1 governs what may **bind**. It says nothing about a device binding
*twice*, so a separate rule covers that: **a channel declines a device another
channel already receives, and the caller then rotates it away.** Declining alone
is not enough, because a declining channel is still `TRACKING` that master, and
a tracking channel never reaches the search timeout that drives rotation.

`radiant_binding_bind()` de-duplicates, so the binding table would stay correct
either way. The damage of a double bind is all above it:

- **a self channel is scarce** (`CONFIG_ANT_DONGLE_SELF_CHANNELS`), and one
  spent on a device already being received never searches again, so a second
  real master in range is never acquired;
- `ant_bridge_channel_bind()` **resets every adapter** for the source, by
  design, so a re-bind zeroes the trainer's energy integral and event-count
  accumulators mid-session;
- `radiant_bridge_binding_changed()` fires again, re-arming every sink's
  per-binding state.

### 10.1b Paired sensors are pinned (the Zwift model)

A self channel that kept its **wildcard** channel ID after binding would
re-search for any device of the type after a dropout, could reacquire a
stranger of the same type, and would need a pairing window to get its own
sensor back. Zwift has none of these problems, and the USB captures say why
(`captures/zwift-*.pcap` through `tools/decode_pcap.py`; ADR 0013 records the
scan half): one wildcard background-scan channel for
discovery, then one channel per paired sensor, **pinned to its device number**
with search timeout `0xFF` (infinite). After a dropout Zwift does nothing at
all — the pinned channel simply keeps searching for that one sensor.

The self channels work the same way. Every decision is a pure function in
`radiant/src/bridge/radiant_self_policy.c`, tested in
`radiant/tests/src/test_self_policy.c`; `apps/dongle_thread/src/self_channels.c`
keeps only the `radiant_ant_*` calls.

| State | Radio | Enters when | Leaves when |
|---|---|---|---|
| IDLE | assigned, closed | window closed, unbound | window opens → DISCOVER |
| DISCOVER | wildcard search, rotating the profile table on each search timeout. The channels take rows in turn from one cursor, which a window opening starts at the first row - the sensor rows, then the Equipment Component rows (with `CONFIG_ANT_DONGLE_ECOMP_CONTROL`; `apps/dongle_thread/src/self_rows.h`, and see *Search order* below) - unless the window opens within 60 s of the last one closing: then it carries on where that one stopped. A single-profile window searches that profile's rows alone | window open, unbound | acquired and bound → closed → PINNED; window closes → closed → IDLE |
| PINNED | channel ID = the binding's device number, type **and** transmission type; the binding's period; search timeout `0xFF` | bind | eviction |

- **Search order follows the role of the device that searches** (owner
  rulings 2026-12-21, which replace 2026-12-20's "components first"). A
  device searches first for what its job is, and not at all for what it has
  no use for: a gear changer's remote window looks for its controller and a
  shifting group's search for its members, and neither looks for a sensor
  (`apps/equipment/src/eq_ble_remote.c`); a heart rate sensor searches for
  no controller. This bridge is a hub whose job is collecting sensors, so a
  window searches the sensor rows first, in their own order (heart rate;
  with `CONFIG_ANT_DONGLE_PROFILES_EXTRA` power, fitness equipment,
  environment at 4 Hz and 0.5 Hz, running dynamics; radar; bike light; bike
  speed), then the Equipment Component rows. The table is built from groups of rows in
  the order of the build's role (`SELF_ROWS_BY_ROLE`), not from a fixed
  list: a group is empty in a build with no use for it, so a build without
  the controller searches sensors alone. **One window reaches only the
  first rows.** A row searches 25 s (45 s for Environment) when nothing of
  its type answers, so a 60 s window starts about three rows per searching
  channel (a channel tracking a paired sensor does not search). The MQTT
  bridge's four self channels (owner ruling 60, 2026-12-21; two before)
  reach about twelve: on the shipped controller image, heart rate and all
  eight component kinds, where two reached heart rate and five. A build
  with more rows (`CONFIG_ANT_DONGLE_PROFILES_EXTRA`, radar, bike lights,
  bike speed)
  or fewer free channels reaches a row past that by pressing again soon,
  below, or with a single-profile window.
- **A window opened soon after the last one carries on** (owner ruling 62,
  2026-12-21). When a window over every row opens within 60 s of the last
  one closing (`SELF_ROW_CARRY_MS`, inclusive), or while one is still open
  (a second press, the long press's restart), the rotation carries on from
  the row where it stopped: the rows the channels were still searching when
  it closed were cut short, so it steps back to the earliest of them and
  searches them again. Opened later than that, a window starts at the first
  row, the first sensor row (rulings 58/59). So a rider whose sensor was not
  found in time presses again and the bridge goes on to the rows it had not
  reached; a press much later, for a new sensor, searches in the role's
  order. A single-profile window does not disturb this: it takes its rows
  from a cursor of its own, and its close is not a stop, so an every-row
  window opened within 60 s of the last every-row window carries on from it
  as if the single-profile window had not happened. A single-profile window
  opened while an every-row window is open stops that one there. The poll
  forgets a stop once it is 60 s old, so the 32-bit uptime wrapping (every
  ~49.7 days) cannot make an old one look recent.
- **A window for one profile.** As a watch offers "search all" beside
  "search one sensor type", `open <profile>` on MQTT
  (`CONFIG_ANT_DONGLE_MQTT_PAIRING`, §9.1) opens the window for one device
  type: every unbound self channel searches only that type's rows for the
  whole window (Environment's two rates in turn), and a channel searching
  another row when it opens is closed and retuned at once. A press of sw0
  opens an all-rows window again. The rest of the window is unchanged:
  60 s, the same eviction of one absent sensor, and binding only what is
  acquired inside it.
- **A pinned channel is never unbound by a dropout, a timeout or a stranger.**
  Liveness already marks the source STALE and clears it when the sensor
  returns. A pinned channel found closed is reopened pinned; one tracking
  anything but its sensor (possible on sdk-ant, not on radiant) is closed and
  re-pinned. Reacquisition after the sensor starts transmitting again takes
  ~1–2 s, because radiant stays on a named device's set, or revisits it with
  backoff (`RADIANT_SEARCH_REVISIT_FIRST`) while another channel searches for
  any device, rather than steering it once.
- **Pin by closing.** On bind the channel is closed; the next 1 s poll sees it
  closed and bound and reopens it pinned. That works the same whether the
  backend's close is synchronous (radiant) or asynchronous (sdk-ant).
- **The transmission type is pinned too**, unlike Zwift (which leaves it
  wildcard 0). Its upper nibble extends the device number, and a wildcard
  there would let the identity check flap.
- **Eviction.** When the pairing window opens and every self channel is
  pinned, the pinned sensor that is *not* tracking and has gone longest since
  it last was is released: the tap's map entry, the binding row
  (`radiant_binding_unbind()`) and every sink (`binding_changed(source,
  NULL)`; the Matter plane removes its endpoints, and `radiant_matter.c`
  releases its endpoint slots so a reused source index starts clean). Its
  channel then discovers. At most one eviction per window opening, and **a
  tracking sensor is never evicted**.
- **Re-acquiring a sensor you already paired is not a new binding under rule
  1.** The pinned channel searches for exactly the identity the user opted
  in, so no pairing window is needed for it to come back. Rule 1 governs what
  may *bind*; a pinned channel cannot acquire anything that was not bound.
- **A host SYSTEM_RESET** (Zwift sends one at startup) wipes every channel and
  key. The self channels re-assign theirs, restore pinned channels from their
  bindings (which the reset does not touch), and re-apply the ANT+ key only if
  the host has written none since the reset — a host's own key is never
  overwritten, and a non-ANT+ one is reported once, since the self channels
  then hear nothing. A channel number the host takes after its reset is the
  host's: the binding on it is released and the channel is never touched.
- **The host is not offered the self channels.** They are the top
  `CONFIG_ANT_DONGLE_SELF_CHANNELS` of an 8-channel allocation, even on
  radiant, which offers 32 — 7 to 4 on the MQTT bridge (four since owner
  ruling 60, 2026-12-21), 7 and 6 with the RD link on 5 on the Matter image
  — and the serial bridge's CAPABILITIES reply caps max channels at the
  lowest channel the bridge drives (4 on the MQTT bridge, 5 on the Matter
  image), so a host that allocates from 0 below the max it is told (Zwift
  uses 0–3) never reaches them. Four is as many as the MQTT bridge can take
  without the RD link reaching channel 3, which is why the Matter image,
  which has the RD link, keeps two; `apps/dongle_thread/tests/self_rows`
  reads both fragments and checks that each leaves the host 0–3. Before
  ruling 60 the MQTT bridge's reply read 6 on the bench.
  The reset race itself is left as designed: the self channels take theirs
  back on the first 1 s poll after the reset (measured 1.4–2.0 s), and a
  host that ignores CAPABILITIES and assigns one of them in that gap wins it and the bridge releases
  the binding ("taken by the host after its reset"; or, if the host's assign
  lands between the poll's status read and its own assign, "the host assigned
  it first" and the release on the next poll), while one that assigns later
  is refused `CHANNEL_IN_WRONG_STATE`.

The cost, stated exactly. Outside the pairing window there is no discovery.
An **absent** pinned sensor, though, keeps its channel searching, and radiant's
search is one shared sweep, so while it is absent the sweep runs. With
`CONFIG_RADIANT_SEARCH_SHORT_MATCH` (default y on nRF,
[ADR 0022](decisions.md#adr-0022)) that sweep is one set that hears every
device number; with the 3-byte match it stays on the sensor's own set, and
covers all 32 only while some channel searches for any device. Under MPSL the sweep yields to the other stack
([ADR 0013](decisions.md#adr-0013)), so this is radio-on time rather than lost
Thread slots, but it is not the bounded pairing state §7.2 asks for.

### 10.1c What the bridge publishes is unauthenticated

Every value the bridge publishes comes from ANT+ broadcast, and ANT+ broadcast
is not authenticated (`radiant-security.md` §1, §6). That covers the Matter
occupancy, temperature, humidity and pressure endpoints, `Reachable`, and every
MQTT value and availability message. Anyone with an ANT radio in range can
transmit well-formed pages under a paired sensor's channel ID, and the bridge
will publish what they send.

The pinning above makes this easier, not harder. A pinned channel searches for
its sensor's device number, device type and transmission type with no timeout,
and needs no pairing window to reacquire it. While the real sensor is off, out
of range or asleep, the first transmitter that presents that channel ID is
acquired by itself. Nobody has to press a button, and nothing in the logs
distinguishes it from the real sensor coming back. The identity triple is
broadcast in the clear by the real sensor, so it is not a secret.

So **do not base locks, alarms, presence-based disarming or any other
security automation on these values.** They are fit for comfort and
convenience: a fan that follows heart rate, a light that notices a rider, a
temperature graph. An attacker who can only spoof them can then cause nothing
worse than a wrong reading. Authenticated sensor data needs `X_AUTH`
(`radiant-security.md` §3.2) on both ends, and the bridge does not have that in
v1 (§13).

### 10.2 Deferred to a later version

- **Cohort aggregate sinks** — `count_elevated`, `max_hr_band`, `any_critical`
  as a small fixed Matter endpoint set, so N people do not become N endpoints.
  Per-person commissioning, endpoint counts and hub entity explosion all bite
  well before the interesting deployment sizes.
- **The broker ACL model** for keeping individual streams separated.
- **Binding tables above ~8**, which is a radio budget question (section 7.2)
  before it is a memory one.

---

## 11. Silicon, because this is where the plan meets a wall

**The two columns are not "with and without a feature" — they are two different
products**, because Matter is what makes tier 1 exist at all (section 1). The
left column is the Matterless MQTT build reached by out-of-band provisioning;
it has no QR scan, no Home Assistant device entry, and no booleans.

| Target | Matterless MQTT (out-of-band provisioning) | Full build: Matter + MQTT |
|---|---|---|
| nRF52840 (1 MB flash / 256 KB RAM) | Fits | **Very tight, and it fits.** The Matter bridge image links on the nRF52840 DK, and RAM, not flash, is the wall: both parts have 256 KB. OTA and external flash are not in that image ([`matter-bringup.md`](matter-bringup.md) section 2) |
| nRF5340 | Comfortable | Comfortable on paper — the network core runs 802.15.4 and MPSL, the application core runs Matter. No Matter bridge image is built for it |
| nRF54L15 (1.5 MB NVM / 256 KB RAM) | Comfortable | Workable; the Matter bridge's bench target, also RAM-bound |

Recommendation: **the full build is the product and it targets nRF54L15 or
nRF5340; the Matterless build is the nRF52840's escape hatch, not the entry
SKU.** Shipping the escape hatch as the entry product would mean the cheapest
dongle is the one that needs the most technical setup and shows the least in
Home Assistant, which is exactly backwards.

Board configs exist for all three (`apps/dongle_thread/boards/`). The flash
and RAM figures are the linker's, from linked images, in
[`matter-bringup.md`](matter-bringup.md).

---

## 12. Phasing

Ordered so that the two risky things — the radio and the flash — are settled
before anything expensive is built on top of them. Matter comes before MQTT
because Matter commissioning is how the device reaches the Thread network MQTT
runs over (section 1), and because it front-loads the flash ceiling.

| Phase | What | Risk retired | Status |
|---|---|---|---|
| 1 | Sample bus + sink registry + the ANT+ `0x78` adapter. Sinks = USB only | None. A pure refactor, host-testable, mirrors into `tools/ant_pages.py`, no radio change | Implemented (`radiant/src/bridge/`) |
| 2 | Binding table + rule evaluator §6.1–6.2 (activity outputs, prior-only zones), still USB-only | Fully testable on the mock radio: hysteresis, the asymmetric dwell, and the worn-gates-resting rule | Implemented |
| 3 | **MPSL backend + the 802.15.4 coexistence gate (§7.4)** | The go/no-go. Independent of everything above and everything below | The gate passes at one tracked sensor; §7.4 lists what is still open |
| 4 | **Matter: commissioning and the §8.1 type map** — the occupancy endpoints, plus `0x10` temperature and `0x11` humidity for any `0x60` source that announces them | The flash ceiling of §11, and it delivers tier 1 — strap → QR scan → HA `binary_sensor`s, no host and nothing installed | Implemented: the Matter bridge image builds for the nRF54L15 and nRF52840 DKs ([`matter-bringup.md`](matter-bringup.md)) |
| 5 | MQTT-over-Thread sink + discovery generator + the WebSerial provisioning page | Tier 2. Adds the number in bpm | Sink and discovery implemented, in a source-only image (§9.0a, and the limits below); the WebSerial page is not built |
| 6 | Personalisation §6.3–6.5: histogram, conjugate update, capped store, NVM on session end | Pure addition. No endpoint moves, because prior-only was already `n = 0` of the same path | Implemented |
| 7 | Matter remainder: the MEI cluster, client binding, page `0x10` as the reverse path, and the §8.3b passenger cluster behind its default-off switch | — | The passenger cluster is implemented; the MEI cluster, client binding and the reverse path are not built |
| 8 | BLE sink | — | Not built |

**Temperature, humidity and pressure add no phase, and that is the test of
§8.1.** They are rows in the table phase 4 builds anyway. The ANT+ side of
§8.1a (the Environment `0x19` adapter and the common page 84 decoder) needed no
change to the type map beyond the pressure row.

**For the gym-occupancy use case the data model is already right**, which is
worth stating because it is the part that usually is not: `radiant_matter.c`
maps `RADIANT_FIELD_OCCUPANCY` to the Occupancy Sensor type, and endpoints are
allocated per `(source, field_id)`, so N treadmills naturally become N occupancy
endpoints — capped at `RADIANT_MATTER_MAX_ENDPOINTS` = **16**, which must stay
equal to `CHIP_DEVICE_CONFIG_DYNAMIC_ENDPOINT_COUNT` and
`CONFIG_BRIDGE_MAX_DYNAMIC_ENDPOINTS_NUMBER` (static-asserted). **For "a number
on the gym's website", though, MQTT is the path**: `mqtt_sink.c` works today,
emits HA MQTT Discovery, and implements §9.3's three availability levels —
the per-binding availability topic, driven by STALE, is what stops an
unplugged treadmill reading "in use" forever, and it is the single most
important correctness property there.
Its hard limits are real and none is a one-liner: no username, no password, no
TLS, and `CONFIG_ANT_DONGLE_MQTT_BROKER` must be a **numeric IPv6 literal**,
because there is no resolver and the code states that a hostname is "not a
supported input, not merely an unimplemented one".

**BLE is deliberately last.** Most heart-rate straps are already ANT+/BLE dual,
so re-broadcasting HR over BLE is the *least* valuable sink for the headline
case. Its real value is ANT-only sensors and range aggregation. Note also that
the BLE Heart Rate Service is connection-oriented and 1:1, so N sensors means N
advertising identities; broadcast-with-manufacturer-data is the better fit and
should be specified as such when its turn comes.

---

## 13. Explicitly not in v1

- **A vendor-specific Zigbee path.** Matter and MQTT over Thread cover the same
  network; a third application protocol on the same PHY earns nothing.
- **The bridge as a Thread Router, Leader or Border Router, or as a BLE mesh
  relay.** Not deferred — refused, on one radio, permanently. Section 7.5 and
  `decisions.md#adr-0011`. A second 802.15.4 part on the board
  is the only route to a 2-in-1, and it is a BOM decision rather than a firmware
  one.
- **Sparse-node bridging on a combo device.** Section 7.3, and it is a radio
  fact rather than a scheduling decision.
- **RR interval (`0x27` time interval) on the bus**, or any vocabulary type,
  until it is in all three copies of the table (`radiant-telemetry.md`,
  `tools/ant_pages.py`, `radiant_bridge.h`). Section 3.2.
- **Cohort aggregation.** Section 10.2.
- **A generic ANT-command-to-Matter-actuator relay**, and the two fan paths of
  §8.4a are not it. Relaying an arbitrary ANT+ command to an arbitrary Matter
  device needs ANT+ Controls `0x10` decoded — unimplemented, community and
  open-source evidence only (`device-profiles.md` §9) — and it needs an answer
  to "which command drives which actuator" that neither fan path has to give.
  Deferred rather than refused: if it is built, the bridge should describe
  itself as a switch and let the commissioner own the mapping, because a bridge
  that owns a command-mapping registry has acquired a configuration UI, and
  `radiant-telemetry.md`'s command vocabulary is explicit that the bridge gets
  no command vocabulary of its own.
- **Any security switch.** The bridge inherits the envelope's posture and adds
  nothing; a bridged deployment that needs `X_AUTH` waits for Phase 7 exactly
  like an unbridged one. Until then every published value is unauthenticated
  and a pinned channel acquires a spoofer by itself while the real sensor is
  off, so nothing security-relevant may be automated on it: §10.1c.
