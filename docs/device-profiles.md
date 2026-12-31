# RadiANT device profiles

Checked by: `scripts/check_profile_registry.py`, run with the NCS toolchain's
Python interpreter (there is no system Python in this project). It cross-checks the device type and period tables below against
`tools/ant_pages.py` and `docs/profile-registry.md`, and the page maps of the
RadiANT device types against the registry's page rows. The ANT+ layout tables
are pinned by `tools/test_ant_pages.py`, which round-trips every encoder through
its decoder:

```
python -m unittest discover -s tools -p "test_*.py"
```

This document absorbs the former `docs/ant-plus-profiles.md`. It is the one
place to look up **what a device profile is on this project**, whether that
profile is Garmin's, this project's, or a schema published on the generic
telemetry envelope. `docs/profile-registry.md` still owns *allocation* — who
claimed which number and when — and `docs/radiant-telemetry.md` still owns the
`0x60` envelope itself.

Facts and tables only. Every ANT+ layout here is derived from the encoders and
decoders in `tools/ant_pages.py` and the cases in `tools/test_ant_pages.py`,
which are the implementations this project actually ships, except where a
section says otherwise and names its source. No prose is taken from any ANT+
device profile document.

---

## 1. The three vehicles, and how a profile earns one

A new kind of sensor can reach a receiver three ways on this project. They are
not equivalent, they cost wildly different amounts, and picking the expensive
one by default is the mistake this section exists to prevent.

| Vehicle | What it costs | When it is right |
|---|---|---|
| **A `0x60` schema recipe** | A section in this document. No allocation, no new codec, no receiver change | The default. Anything whose fields are not yet settled, and anything a receiver does not need to recognise before decoding |
| **An additive page on an ANT+ device type** | A page number that must be free in that profile, plus the ADR 0008 rules | The sensor is already an ANT+ device type and needs to say something that type has no field for |
| **A RadiANT device type** | A registry claim, a full 256-page map, the `0x20-0x2F` security reservation, a page-map table here, and a change to `check_pagemap()` | A receiver must be able to **recognise and name the node without decoding it** |

### What a RadiANT device type actually is, and it is not a byte layout

**A RadiANT profile device type is the `0x60` telemetry envelope with a pinned
mandatory schema.** Same descriptor, same data pages, same counter in byte `[1]`,
same trailing tag space, same field vocabulary. The only things a profile adds
are a device type number and a *required field set*.

That is the whole design, and it is worth stating plainly because the obvious
alternative — invent an 8-byte layout per profile, the way every ANT+ profile
does — was drafted first and is worse in four ways:

- **Zero new codec.** `radiant/src/profiles/radiant_profile_telemetry.c` and its mirror in
  `tools/ant_pages.py` already encode and decode every page a profile needs. A
  new profile adds a table, not a parser.
- **The security layer applies for free.** `X_CONF` and `X_AUTH` need byte `[1]`
  to be a counter and the trailing byte to be tag space. A bespoke layout that
  put data in either — and every draft layout did — is permanently unprotectable.
- **A receiver that has never heard of the profile still decodes it**, because
  the descriptor is self-describing. It gets typed, scaled, unit-bearing values
  and can bridge them, without a line of profile-specific code.
- **The profile can grow without a format break**, because field offsets are
  announced rather than fixed.

So the device type is a **discovery label**: it is what lets a head unit put
"Glucose monitor" in a pairing list without opening a channel and waiting a full
descriptor cycle. That is the entire test for whether a profile deserves one.

It buys one thing more, and it is the half that is easy to miss. **A profile can
pin the two schedule opt-ins that a bare `0x60` node leaves per-node**, so the
registry's `LR PHY` and `Adaptive freq` columns read `no` instead of `per-node`.
Both profiles below do. That matters because those columns are exactly what a
consumer has to know *before* it opens a channel — a long-range or
frequency-hopping node splits the receiver's merged RF 57 window the way a
separate network would — and `per-node` means "read the descriptor to find out".
A profile type is therefore cheaper to budget for than the generic type it is
built from, which is the same argument as the pairing list made about radio
scheduling instead of names.

### The rules every RadiANT profile obeys

These are `docs/radiant-telemetry.md`'s, restated because every draft profile in
this project's history has broken at least one of them:

1. **Byte `[1]` is the event counter.** Never a field.
2. **The trailing byte is tag space** whenever `X_AUTH` is on. A schema places
   no field there.
3. **Anything integrable is published as an accumulating field**, and the
   accumulator is authoritative. The instantaneous value is a convenience.
4. **A period is a number, not a rate.** "4 Hz" is not a channel period; 8192
   counts of 1/32768 s is. A receiver whose period does not match cannot open
   the channel at all, and nothing reports the period as the reason.
5. **Every field declares its invalid value**, and it is the sentinel for the
   field's width — `0xFF`, `0xFFFF`, `0xFFFFFFFF` — unless the section says
   otherwise and says why.
6. **A value a receiver can compute is not a field.** Trend arrows, composite
   indices and derived densities are the receiver's job; the node publishes what
   it measured.

---

## 2. Where each candidate profile landed

Each candidate goes to the cheapest vehicle that serves it (section 1), inside
the ANT+ network ([ADR 0005](decisions.md#adr-0005)), and an addition to an
ANT+ type is an additive page under [ADR 0008](decisions.md#adr-0008). The
rejected candidates stay listed, with their reasons in section 7, because a
registry that records only its successes invites the same proposal again.

- **E-bike / smart commuter: no profile of its own.** ANT+ LEV `0x14` already
  carries battery SoC, assist level, remaining range, motor and battery
  temperature, lights, errors, gears and a command page (section 7.1). One
  optional page on `0x14` covers the rest (section 3.6, provisional).
- **Electronic key / immobilizer: a `0x60` recipe.** The lock state is one
  vocabulary field and the command page already exists. Auto-lock on signal
  loss is refused.
- **Physiological temperature: a `0x60` recipe.** ANT+ Environment `0x19`
  cannot host it, for a structural reason.
- **Air quality: a `0x60` recipe.** Every field is already in the vocabulary;
  the composite AQI and VOC index are dropped.
- **Wind / anemometer: a `0x60` recipe**, because its fields are still
  unsettled.
- **Water sports / paddling: not pursued.** Shipping products already solve it
  on `0x0B` and `0x7A` (section 7.2).
- **Fan: device type `0x62`, the fan kind of the Equipment Component
  Service** (section 3.27). A head unit must discover and name an actuator
  before commanding it, and command it with authentication on both radios.
- **CGM: RadiANT device type `0x61`.** The same discovery argument, plus a
  receiver may need to gate on the profile before displaying a reading.

---

## 3. ANT+ profiles this project implements or decodes

<!-- radiant-registry: ant-plus-types -->

| Type | Name | Period | Implemented in `tools/ant_pages.py` |
|---|---|---|---|
| `0x0B` | Bicycle Power | 8182 | pages `0x10`, `0x11`, `0x12`, `0x20` |
| `0x10` | Controls | 8192 | pages `0x10`, `0x49` (command surface only) |
| `0x11` | Fitness Equipment (FE-C) | 8192 | pages `0x10`, `0x11`, `0x12`, `0x13`, `0x30`–`0x33`, `0x36`, `0x37`, `0x46`, `0x47` |
| `0x14` | Light Electric Vehicle (LEV) | 8192 | pages `0x01`-`0x05`, `0x10`, `0x22`, and RadiANT's provisional `0xFB` (C `radiant_profile_lev.c`, §3.6) |
| `0x19` | Environment | 65535 | no — decoded in C only, `radiant/src/profiles/radiant_profile_env.c` |
| `0x1E` | Running Dynamics | 4096 | pages `0x00`, `0x01`, `0x10`, `0x20`, `0x4A` |
| `0x22` | Shifting | 8192 | pages `0x01`-`0x05`, `0x46`, `0x4E`, `0x4F` (§3.20) |
| `0x23` | Bike Lights | 4084 | pages `0x01`-`0x06`, `0x10`-`0x13`, `0x20`-`0x23`, `0x46`; `0x24` shared layout (§3.21) |
| `0x28` | Bike Radar | 4084 | pages `0x01`, `0x02`, `0x30`, `0x31`, `0x46`, `0x57` (§3.18) |
| `0x29` | Tracker (Asset Tracker) | 2048 | pages `0x01`, `0x02`, `0x03`, `0x10`, `0x11`, `0x20` |
| `0x78` | Heart Rate | 8070 | pages `0x00`-`0x04`, `0x06`, `0x07`, `0x09` |
| `0x79` | Bike Speed and Cadence, combined | 8086 | the single page, which has no page number; C decoder `radiant/src/profiles/radiant_profile_bsc.c` |
| `0x7A` | Bike Cadence | 8102 | pages `0x00`-`0x03` (C `radiant_profile_bsc.c`, Python `tools/ant_pages.py`) |
| `0x7B` | Bike Speed | 8118 | pages `0x00`-`0x03` (C `radiant_profile_bsc.c`, Python `tools/ant_pages.py`) |
| `0x7C` | Stride-Based Speed and Distance | 8134 | pages `0x01`, `0x02`, `0x03`, `0x10`, `0x16` |
| `0x7F` | Core Temperature | — | no |

Period is in counts of 1/32768 s: 8182 is ~4.0049 Hz, 8086 is ~4.05 Hz, 8070 is
~4.06 Hz. A `—` means this project has not implemented the type and does not
record a number it has not verified against its own code.

**`0x7F` carries `—` even though its period is known**, and that is the rule
working rather than an oversight. The number comes from a document, not from
this project's code — Core Temperature's is 8192 — and it is stated in section
3.8 with its source. The column means "verified here", and widening it to mean
"read somewhere" would make every other cell in it worth less. `0x14`'s
period is verified: it is `RADIANT_PROFILE_LEV_PERIOD` in
`radiant/include/radiant/radiant_profile_lev.h`.

**`0x11` and `0x19` carry verified periods.** Both are
transcribed from their primary documents into named constants in
`radiant/src/profiles/` (`RADIANT_PROFILE_FEC_PERIOD`, `RADIANT_PROFILE_ENV_PERIOD_4_HZ`,
`RADIANT_PROFILE_ENV_PERIOD_0P5_HZ`) and both reach the acquisition table in
`apps/dongle_thread/src/self_channels.c`, so the numbers are this project's own
rather than something read somewhere.

**`0x11`'s last column changed with `apps/treadmill` and `0x19`'s has not.**
FE-C now has an encoder (`radiant/src/profiles/radiant_profile_fec_tx.c`) *and* a Python mirror,
so `tools/ant_pages.py` is a genuine second opinion about those bytes and the
three-copy vocabulary rule applies to `0x11` from here on. Environment `0x19`
is still C-only and still has one copy. **`0x19`'s period cell is its default
and not its whole story** — see the permitted-periods table immediately below,
and §3.7.

**`0x7C` is new and was not implemented anywhere in this tree before
`apps/treadmill`.** Its period, 8134, is close enough to `0x78`'s 8070 and
`0x11`'s 8192 to read as a typo in a diff, and a receiver told the wrong one
never opens the channel with nothing anywhere naming the period as the cause.
See §3.17.

### Permitted channel periods

The table above records each type's **default**. Three of them permit more than
one rate. The heart-rate and bicycle-power sets live in `tools/ant_pages.py` as
`HRM_PERIODS` and `BPWR_PERIODS`, cross-checked against
`docs/profile-registry.md` by `scripts/check_profile_registry.py`; Environment's
pair lives in `radiant/include/radiant/radiant_profile_env.h` and has no Python mirror to be
checked against.

| Type | Rate | Period | Approx. |
|---|---|---|---|
| `0x78` | standard (default) | 8070 | ~4.06 Hz |
| `0x78` | half | 16140 | ~2.03 Hz |
| `0x78` | quarter | 32280 | ~1.02 Hz |
| `0x0B` | standard (default) | 8182 | ~4.005 Hz |
| `0x19` | low power (profile default) | 65535 | ~0.5 Hz |
| `0x19` | full rate | 8192 | 4 Hz |

A heart-rate **receiver** may use the half or quarter rate against a strap that
sends at the standard one. What that costs is in the
[heart-rate transmitter sample](../radiant/samples/hr_transmitter/README.md#low-power).

**`0x19` is the only type here where the two rates are not a display's choice**,
and it is the one that forced `apps/dongle_thread/src/self_channels.c` to search
a *table* of `{device type, period}` rows instead of one hard-wired pair. Both
rates are legal for a master, page 0's transmission-info field is where a sensor
declares which it uses — and page 0 arrives on the channel, which does not exist
until the period already matches. A slave fixed at 8192 never hears a 0.5 Hz
sensor say it is one, so the only way to acquire an unknown-rate Environment
sensor is to try both. Both `0x19` rows also carry §5.1's recommended **45 s**
search timeout rather than ANT's default 25 s, because at one transmission every
two seconds a 25 s window is a thin sample of a slow master.

**The period is not like the other settings.** A receiver skips a page number it
does not know; a receiver whose period does not match the sensor's cannot open
the channel at all, and nothing on either side reports the period as the reason.
That asymmetry is why the permitted sets are enumerated and checked rather than
left as a number in a constant somewhere. No reduced-rate variant is recorded for
`0x0B`: this project has not verified one against its own code, and the rule here
is that a number that has not been verified does not get written down.

RF channel for all of them is `0x39` = 57 = 2457 MHz, network 0, ANT+ public
network key.

### Two device-type numbers worth not confusing

- **`0x11` is the Fitness Equipment device type and also the Wheel Torque page
  number under device type `0x0B`.** Device types and page numbers are separate
  namespaces that happen to overlap numerically, and a decoder that dispatches
  on the wrong one produces a valid-looking result.
- **`0x79`, `0x7A` and `0x7B` are three different sensors**, not three pages of
  one. The combined sensor is the only one that reports cadence and speed
  together.

---

### 3.1 Bicycle Power, device type `0x0B`

#### Page `0x10` — Standard Power Only

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x10` |
| 1 | update event count | u8 accumulator, +1 per power event, wraps at 256 |
| 2 | pedal power balance | u8, `0xFF` = not reported |
| 3 | instantaneous cadence | u8 rpm, `0xFF` = not reported |
| 4..5 | accumulated power | u16 LE accumulator, watts, wraps at 65536 |
| 6..7 | instantaneous power | u16 LE, watts |

The accumulated/instantaneous pairing on one page is the canonical example of
ANT+'s loss tolerance: the instantaneous value is a convenience, the
accumulator is what survives a lost packet.

**Page `0x10` is now decoded in C as well as encoded**. The decoder lives
in `radiant/src/profiles/radiant_profile_power_decode.c` and **not** in `radiant_profile_power.c`, which
is a link-dependency decision rather than a filing one: `radiant_profile_power.c` is the
master — page rotation, the ANT+ compatibility layer and RadiANT beacon
insertion — so it reaches `radiant_profile_sched.c`, `radiant_profile_compat.c` and through it
`radiant_sec`. Linking that into a receive-only dongle to get one decoder would
put a power-meter *transmitter* into an image whose whole job is to listen, by a
linker decision nobody reviewed. The header is shared; only `.c` files create
link dependencies. Written from the primary independently of the encoder next
door, so that `test_power_adapter.c`'s round-trip case is a check rather than a
tautology.

**Accumulated power is watt-samples, not joules**, and that distinction is what
`radiant/src/bridge/radiant_power_adapter.c` exists to handle honestly: it
integrates instantaneous watts against the bridge's own `t_us` to produce
`0x30` energy, rather than relabelling a running sum of watt samples as joules.

#### Pages `0x11` and `0x12` — Wheel Torque and Crank Torque

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x11` (wheel) or `0x12` (crank) |
| 1 | update event count | u8 accumulator, +1 per revolution |
| 2 | wheel or crank ticks | u8 accumulator, wraps at 256 |
| 3 | instantaneous cadence | u8 rpm, `0xFF` = not reported |
| 4..5 | accumulated period | u16 LE accumulator, 1/2048 s, wraps at 65536 |
| 6..7 | accumulated torque | u16 LE accumulator, 1/32 N.m, wraps at 65536 |

Four accumulators, all wrapping independently.

Average power between two samples:

```
avg_torque_Nm  = delta_torque / 32 / delta_event
avg_omega_rads = 2*pi * delta_event * 2048 / delta_period
power_W        = avg_torque_Nm * avg_omega_rads
               = delta_torque * 2*pi * 64 / delta_period
```

`delta_event` cancels. It is still needed, but only to tell "no new event" from
"a new event with zero torque"; both otherwise present as
`delta_period == 0`. `ant_pages.power_from_torque()` raises rather than
returning zero for that case.

**Pages `0x11` and `0x12` are independent accumulator series that share a
channel.** A sensor emitting both advances two unrelated sets. Differencing one
against the other produces a plausible number rather than an error, which is
why `tools/ant_verify.py` keeps one baseline per page number rather than one
per channel.

#### Page `0x20` — Crank Torque Frequency

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x20` |
| 1 | update event count | u8 accumulator |
| 2..3 | slope | u16 **BE**, 1/10 N.m/Hz |
| 4..5 | time stamp | u16 **BE** accumulator, 1/2000 s, wraps at 65536 |
| 6..7 | torque ticks stamp | u16 **BE** accumulator, wraps at 65536 |

**This page is big-endian. Every other multi-byte field in every other page
here is little-endian.** That is trap one of three.

```
elapsed_s = delta_time / 2000
torque_Hz = delta_ticks / elapsed_s - offset_Hz
torque_Nm = torque_Hz / (slope / 10)
omega     = 2*pi * delta_event / elapsed_s
power_W   = torque_Nm * omega
```

Unlike the torque pages, `delta_event` does **not** cancel here: torque comes
from a tick frequency and angular velocity from the event count, so both are
needed.

#### Page `0x01` — Calibration (general request and response)

A display sends calibration requests as **acknowledged** data and repeats one
until it is acknowledged, so a sensor must treat a repeat as the same request.
The sensor answers in **broadcast** data only (it never sends acknowledged
data to a display), and may keep sending power pages until its result is
ready. Rev 5.1 section 14.

| Byte | Request: manual zero | Request: auto zero configuration | General response |
|---|---|---|---|
| 0 | `0x01` | `0x01` | `0x01` |
| 1 | `0xAA` | `0xAB` | `0xAC` success, `0xAF` failure |
| 2 | `0xFF` | `0x00` off, `0x01` on | auto zero status: `0x00` off, `0x01` on, `0xFF` not supported |
| 3..5 | `0xFF` | `0xFF` | `0xFF` |
| 6..7 | `0xFF` | `0xFF` | calibration data, **signed** s16 LE, manufacturer-defined (sent on failure too) |

Manual zero is required of every power-only and torque sensor (Tables 7-2 and
7-3); auto zero configuration is optional. The calibration data is for the
user, never for correcting power.

`radiant_profile_power.c` builds the response and puts it out through the
master's own schedule, twice, at least four slots apart, never in `m = 117,
118, 0, 1` or within three slots of a page 82 — this module's choice (the
profile sets no count), so that page `0x10` stays at least twice in every four
messages (below). A provenance client is never offered the slot a copy is due
in (`docs/radiant-provenance-spec.md` 12.3.12, C3/C4).

#### Sensor types and update methods

Section 4.1.2 and Tables 7-2/7-3, facts only:

- **Power-only sensor:** page `0x10` is the default broadcast, sent at least
  twice in every four messages; its pages are updated at a regular time
  interval and **never event-synchronously** ([MD_PWR_003]). Pages 80/81 at
  least once every 121 messages; page 82 optional, at least once every 61.
- **Torque sensor (wheel `0x11` or crank `0x12`):** the torque page is the
  default broadcast, updated time-synchronously or event-synchronously (one
  update per revolution); page `0x10` is interleaved at least once in every 9
  messages, preferably every 5th. An event-synchronous sensor that stops
  rotating sends no new update and repeats its last message; a display reads
  repeats as zero cadence (section 10.4.1.2).
- Page `0x10`'s event count belongs to page `0x10`'s own fields (section
  8.1), so in a torque sensor it is independent of the torque page's.

`apps/power_meter` runs as either: `time` (power-only, page `0x10` alone) or
`crank` (event-synchronous crank torque: `0x12, 0x12, 0x12, 0x10`).

**Device provenance is on by default in `apps/power_meter`** (ADR 0026,
provisional; nRF54L15 and nRF52840), off with
`-Dpower_meter_EXTRA_CONF_FILE=no_provenance.conf`. It serves on `0x0B` in
`time` mode only: a crank-torque rotation carries no provenance page in
Milestone 1 (`docs/radiant-provenance-spec.md` 12.3.12). It signs class 2 (power
meter) with the simulated vouch floor, so it is a bench device. Each unit is
provisioned once (`provenance pubkey`, then `prov cert <240 hex>`); until then
it serves nothing and transmits as with provenance off. Default-on costs
+62,036 B flash and +17,362 B RAM on nRF54L15 (+60,304 B / +16,316 B on
nRF52840), measured against the meter with no `radiant_sec` and no settings
backend. The race server scores it with the instantaneous method and may
forgive a bounded crank hold for "scored power verified" (12.2.7). See
[`provenance-manufacturer-guide.md`](provenance-manufacturer-guide.md).

---

### 3.2 Heart Rate, device type `0x78`

Two things about this profile shape everything else in this document and the
compat layer both.

**Byte 0's high bit is not part of the page number.** That is trap three of
three. It is the page-change toggle, flipped every four messages, which tells a
receiver the sensor has more than one page and it has now seen the set. Page
numbers here are therefore **7-bit — `0x00` to `0x7F`** — and nothing at or above
`0x80` is expressible at all. That is why the manufacturer-private range every
other profile uses (`0xF0`-`0xFF`) is unreachable here, and it is the constraint
that decided the RadiANT compat allocation in `docs/profile-registry.md`.

**Bytes `[4..7]` are the same on every page.** The page number only says what
the three bytes in between mean. A page that changed those four bytes would not
be a new page; it would be a broken sensor.

| Byte | Field | Encoding |
|---|---|---|
| 0 | bits 6..0 page number, bit 7 page-change toggle | toggle flips every 4 messages |
| 1..3 | page-specific | see below |
| 4..5 | heartbeat event time | u16 LE accumulator, 1/1024 s, wraps at 65536 |
| 6 | heartbeat count | u8 accumulator, wraps at 256 |
| 7 | computed heart rate | u8 bpm, **`0` = no reading** |

**`0` and not `0xFF` means "no reading" here**, which is the one place in this
document where the invalid-value table below does not apply. A decoder that
reached for `INVALID_U8` reports a plausible 255 bpm, and `0xFF` on this byte is
a real 255 bpm rather than a sentinel.

Bytes `[1..3]`, per page:

| Page | Kind | `[1]` | `[2]` | `[3]` |
|---|---|---|---|---|
| `0x00` | main | `0xFF` | `0xFF` | `0xFF` |
| `0x01` | background, **optional** | cumulative operating time, u24 LE, 2 s units | | |
| `0x02` | background, **required** | manufacturer id, u8 | serial number, **upper** 16 bits, u16 LE | |
| `0x03` | background, **required** | hardware version, u8 | software version, u8 | model number, u8 |
| `0x04` | main | manufacturer-specific, `0xFF` when unused | previous heartbeat event time, u16 LE, 1/1024 s | |
| `0x06` | background, **required** | `0xFF` | features supported: bit 0 running, 1 cycling, 2 swimming, 3 gym mode; ours are 0 | features enabled, same bits |
| `0x07` | background, **optional** | battery level, %, `0xFF` unknown | fractional voltage, 1/256 V | bits 3..0 whole volts (15 invalid), 6..4 status as in common page 82 |
| `0x09` | on request | bits 1..0: beat times 0 measured, 1 computed from a heart rate; bits 7..2 set | `0xFF` | `0xFF` |

A display may ask for any page the sensor sends, with common page 70. An Edge
1040 asks for pages 2, 3, 6, 7 and 9 right after pairing, and shows no sensor
details until 2 and 3 are answered. Page 7 is sent only once the node has
reported a battery (`radiant_profile_hr_set_battery()` or `_set_battery_level()`).

**Pages 2 and 3 are the two pages this profile document makes mandatory**
("must be implemented by all manufacturers"); page 1 is left to the
manufacturer's discretion. Nothing else in the profile carries a `shall` this
strong, which is why it is worth stating as a table property rather than prose
a reader can skim past.

Page `0x02`'s manufacturer id is **8 bits**, where common page 80's is 16. They
are different fields of different widths and a decoder that shares one struct
between them truncates silently.

**Page 2's serial field is the *upper* 16 bits of a 32-bit serial number, and
the ANT device number supplies the *lower* 16 bits — not the other way
round.** The primary spec (§5.3.4.3) is explicit about which half is which:
"The 32-bit serial number [is] comprised of the upper serial number (most
significant 16 bits) and the device number (least significant 16 bits)." A
field named or documented as the serial's low half, or code that concatenates
`(device_number << 16) | page2_field`, produces a serial number that is
byte-swapped at the 16-bit level — plausible-looking and wrong. The correct
construction is `(page2_field << 16) | device_number`.

Page `0x04` carries two event times on one page, which is what lets a receiver
compute an R-R interval from a single packet instead of differencing two. That
is why a modern strap sends it as its main page and `0x00` in the background
rotation rather than the other way round.

```
bpm = delta_beats * 1024 * 60 / delta_event_time
```

The computed-heart-rate byte is the sensor's own answer and is a convenience;
the accumulator pair is what survives a lost packet. Same division of labour as
accumulated versus instantaneous power.

---

### 3.3 Bike Speed and Cadence, device types `0x79`, `0x7A` and `0x7B`

| Byte | Field | Encoding |
|---|---|---|
| 0..1 | cadence event time | u16 LE accumulator, 1/1024 s, wraps at 65536 |
| 2..3 | cumulative crank revolutions | u16 LE accumulator, wraps at 65536 |
| 4..5 | speed event time | u16 LE accumulator, 1/1024 s, wraps at 65536 |
| 6..7 | cumulative wheel revolutions | u16 LE accumulator, wraps at 65536 |

**There is no page-number byte.** Byte 0 is the low half of the cadence event
time. That is trap two of three, and it is why `ant_pages.decode()` takes a
`device_type` argument that looks redundant: dispatching on `payload[0]` the way
every other profile does will decode this page as whatever page that byte
happens to name. A cadence event time of `0x2010` puts `0x10` in byte 0 and
decodes as a Standard Power page.

The second consequence is quieter: bytes `[4..7]` alone are a valid-looking
speed-only page, so a receiver that reads only those silently drops the cadence
half and reports no error.

```
cadence_rpm = delta_revs * 1024 * 60 / delta_event_time
speed_mps   = delta_revs * wheel_circumference_m * 1024 / delta_event_time
```

#### `0x7A` cadence and `0x7B` speed

These two device types share one layout. Bytes 4..7 are the event time (u16 LE,
1/1024 s) and the cumulative revolutions (u16 LE) on every page. Byte 0 holds
the page number in bits 0..6 and a toggle in bit 7, which flips every 4
messages. `[ref v1.3.0]`

| Page | Bytes 1..3 | Content |
|---|---|---|
| `0x00` default | reserved, `0xFF` `[inferred]` | no page content beyond bytes 4..7 |
| `0x01` operating time | u24 LE, units of 2 s | cumulative operating time `[ref v1.3.0]` |
| `0x02` manufacturer | byte 1 manufacturer ID; bytes 2..3 LE serial number, upper 16 bits | the lower 16 bits are the device number `[ref v1.3.0]` |
| `0x03` product | byte 1 hardware version, byte 2 software version, byte 3 model number | `[ref v1.3.0]` |

Page `0x00` is the main page. The transmitter sends one background page
(`0x01`, `0x02` or `0x03`) every 65th message, rotating through them in that
order. `[ref v1.3.0]` Pages `0x04` and `0x05` belong to later profile
revisions, not to v1.3.0. In the bridge adapter (the receive path), a page
above 3 is unknown, never one of the pages above. `[inferred]`

Page `0x04` (battery status) comes from a later profile revision that is not
held locally: byte 1 reserved `0xFF`, byte 2 fractional battery voltage
(1/256 V), byte 3 bits 0..3 coarse voltage and bits 4..6 battery status (common
page 82 numbering), bit 7 reserved. Only the codec functions
`radiant_profile_bsc_encode_page4()` / `_decode_page4()` and the master's
opt-in `battery_page` (off by default) use it. `[recalled, unverified]`
Page `0x05` is not implemented.

#### The transmit side

`radiant_profile_bsc_tx` (`radiant_profile_bsc_tx.h`) is the master, reusing the
encoders above over `radiant_profile_sched`. 0x79 sends the combined page every
message. 0x7A/0x7B send page 0 with one background page every 65th message,
rotating 1, 2, 3 (and 4 when `battery_page` is set); the toggle flips every 4
messages, background pages included. There are no common pages, so the
scheduler's page 80/81 slots fall through to data. `radiant_sensor_csc` feeds it
and BLE CSCS from the same driver events.

#### The legacy rule

A legacy sensor does not put a page number in byte 0. It sends a constant or
other garbage in bytes 0..3, and only bytes 4..7 are defined on every frame.
So the page byte means nothing until it has changed once. The frame that makes
the change already counts as a page, and a toggle flip counts as a change.
`radiant_profile_bsc_page()` returns -1 before that. Bytes 4..7 decode from the
first frame either way. `[inferred]`

#### The calculator

The calculator turns one event series into an integer. Cadence is in 0.01 rpm
and speed is in mm/s, so no float is needed. Each new event costs one 32-bit
divide and nothing else. The deltas are taken at u16 width, so a wrap of the
event time or the revolution count needs no special case. `[inferred]`

- Cadence: `d_revs * 6 144 000 / d_time`. Speed: `d_revs * circumference_mm * 1024 / d_time`.
- Bounds keep the numerator inside 32 bits, rounding term included.
  Cadence: `d_revs <= 699`, since 699 * 6 144 000 + 32 767 < 2^32. Speed:
  `d_revs * circumference_mm <= 4 190 000 mm` (4.19 km in one event
  interval), since 4 190 000 * 1024 + 32 767 < 2^32. Past either bound the
  divide would wrap. `[inferred]`
- An implausible delta re-baselines the series. That is a delta past a bound,
  or a result past u16. The new event becomes the reference and no value is
  reported. The calculator never publishes a wrapped or saturated number.
  `[inferred]`
- A frame whose event time did not move is "no new event" even if its
  revolution count did: the value is held and the reference is left alone, so
  one bad frame costs nothing. `[ref v1.3.0]` (Δt = 0 holds)
- Stale and the wrap guard are evaluated per frame; there is no timer. A sensor
  that stops transmitting leaves the last value, and the caller owns that case
  from its channel state.
- Stale: no new event for 3000 ms (`stale_ms`, configurable) reports 0. A
  stopped sensor keeps sending its last event time, so a zero delta alone does
  not mean stopped. The 3000 ms default is our choice. `[inferred]`
- Re-baseline: after 60 s with no new event, the next new event re-baselines.
  The event time wraps every 64 s, so the delta may have aliased. This covers
  a receive gap and a long stop alike. `[inferred]`
- The calculator state is 12 bytes.

**Source:** the layouts, the periods and the page rotation come from Dynastream's
ANT+ Embedded Reference Design `antplus_bike_speed_and_cadence` v1.3.0
`[ref v1.3.0]`. It is used as a fact source under
[ADR 0002](decisions.md#adr-0002). No code, identifier or comment was copied
from it. The calculator, its bounds and the stale limit are this project's own.

---

### 3.4 Common pages

#### Page `0x50` (80) — Manufacturer's Information

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x50` |
| 1..2 | reserved | `0xFF` |
| 3 | hardware revision | u8 |
| 4..5 | manufacturer id | u16 LE |
| 6..7 | model number | u16 LE |

#### Page `0x51` (81) — Product Information

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x51` |
| 1 | reserved | `0xFF` |
| 2 | supplemental software revision | u8, `0xFF` = not used |
| 3 | main software revision | u8 |
| 4..7 | serial number | u32 LE, `0xFFFFFFFF` = not supplied |

#### Page `0x52` (82) — Battery Status

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x52` |
| 1 | reserved | `0xFF` |
| 2 | battery identifier | bits 3..0 number of batteries, bits 7..4 identifier; `0xFF` = not used (a single-battery node). Common Data Pages Table 6-13. `0x00` would read as zero batteries |
| 3..5 | cumulative operating time | u24 LE |
| 6 | fractional battery voltage | u8, 1/256 V |
| 7 | coarse voltage (bits 3..0), status (bits 6..4), time resolution (bit 7) | bit 7: 0 = 16 s units, 1 = 2 s units |

Voltage is `coarse + fractional/256`.

**Page 82 is implemented and every profile in this document gets it for free.**
`radiant_profile_common_82()` in `radiant/src/profiles/radiant_profile_common.c`, scheduled through
`common_82_every`, mirrored as `ant_pages.encode_common_82`. **No profile in
this document spends a payload byte on battery state of charge**, because a page
every ANT+ receiver already understands carries it.

#### Page `0x54` (84) — Subfield Data

Decoded. `radiant_profile_common_decode_84()` in `radiant/src/profiles/radiant_profile_common.c`,
surfaced onto the sample bus by `radiant/src/bridge/radiant_common_adapter.c`.
Derived from the **primary** document — `ANT+ Common Data Pages`, D00001198
Rev 3.1, §4 Table 4-1, §6.13 Tables 6-16 and 6-17, and the §6.13.1 worked
example — which is a different provenance from pages 80/81/82 above, and the
two are kept separate on purpose so a clean-room audit does not have to guess
which claim covers which function.

##### The keying rule, which is the architectural point

**Common pages are keyed on the channel's transmission type, not on the device
type.** Table 4-1 splits the page-number byte into ranges, and says of
`0x40`–`0x5D` verbatim:

> Common Data Pages
> The common data pages have their formats defined. Use of these pages is
> defined by the transmission type of the ANT channel parameter. All unused
> pages in this section are undefined and are not to be used.

| Page number | Row | Keyed on |
|---|---|---|
| `0x00`–`0x3F` (0–63) | ANT+ Alliance Device Type Specific | device type |
| `0x40`–`0x5D` (64–93) | **Common Data Pages** | **transmission type** |
| `0x5E`–`0x6F` (94–111) | Reserved for future use | — |
| `0x70`–`0x7F` (112–127) | Manufacturer specific, toggle-bit profiles | device type |
| `0x80`–`0xDF` (128–223) | Reserved for future use | — |
| `0xE0`–`0xFF` (224–255) | Manufacturer specific | device type |

So page 84 is legal on a heart-rate strap, a power meter or a bike light, and a
decoder chosen from the binding's device type would never see it. That single
sentence decides the shape of the receive path:
`apps/dongle_thread/src/rx_tap.c` tests the common range **before** it
dispatches on device type, hands the payload to the common adapter and
*returns* — it does not fall through, because a profile adapter would read
page 84's humidity as one of its own fields. It is the one exception to
that file's "never dispatch on the payload" rule, and it is an exception
because the specification says the payload is what carries the keying here.
The range test is the whole range and not `== 0x54`: what Table 4-1 removes
from device-type keying is `0x40`–`0x5D`, so a profile adapter must not see any
of it. `RADIANT_PROFILE_COMMON_PAGE_RANGE_LAST` is `0x5D` and not `0x5E` — the table's
own decimal column says 64–93.

The consequence is that **every bound channel now feeds a second decoder on
every broadcast**, so one source has two producers. That is why
`radiant/include/radiant/radiant_bridge.h` reserves a `field_id` block: `0x00`–`0x1F`
for the bound profile's own adapter, `0x20`–`0x3F` for common pages (one id per
subpage, at `RADIANT_FIELD_ID_COMMON_BASE + subpage`), `0x40`–`0xFF`
unallocated. A sink keys stored history on `(source, field_id)`, so without the
split the two producers would silently merge two different series.

##### The heart-rate toggle, which breaks the rule on the most common sensor there is

Found during implementation, not in any of the documents above, and it is the
trap in this page. **Device type `0x78` sets bit 7 of the page byte as a
page-change toggle on *every* page it sends, including the common ones**
(§3.2 above, and `ant_pages.decode_hr()` masks the same bit for the same
reason). So on a strap, page 84 arrives as `0x54` or `0xD4` depending on where
the toggle happens to be — and `0xD4` is inside Table 4-1's `0x80`–`0xDF`
"reserved, do not use" row, i.e. in no range that means anything.

Without masking, the common path works on every device type **except** the
single most common ANT+ sensor there is, and then only on roughly half the
broadcasts — the worst failure shape there is to find on a bench. `rx_tap.c`
therefore masks `page &= 0x7F` when `b->devtype == 0x78`, before the range
test, and hands the adapter a body whose byte 0 is already de-toggled. That is
masking a bit the *profile* defines, not choosing a decoder from the payload:
the page number underneath is still the common page number, still keyed on
transmission type, and still handled by the device-type-independent path.

##### Table 6-16 — the byte layout

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x54` |
| 1 | reserved | `0xFF` |
| 2 | subpage 1 — the page value for bytes 4..5 | 1–254, `0xFF` = invalid |
| 3 | subpage 2 — the page value for bytes 6..7 | 1–254, `0xFF` = invalid |
| 4..5 | data field 1 | u16 LE, meaning per subpage 1 |
| 6..7 | data field 2 | u16 LE, meaning per subpage 2 |

Byte 1 is deliberately **not** validated by the decoder: a master that puts
something else there is out of spec in a way that says nothing about bytes
2..7, and rejecting the page over it would discard good weather data to enforce
a byte nobody reads.

##### Table 6-17 — the subpage catalogue, and what this project does with each

Sign is the subpage's business: 1, 7 and 8 are two's complement and the rest are
unsigned, which is why the decoder hands back an uninterpreted `uint16_t` and
the adapter casts.

| Sub | Field | Wire unit | Spec valid range | Vocabulary type | Conversion | `field_id` |
|---|---|---|---|---|---|---|
| 1 | temperature | 0.01 °C signed | −326.67 … +326.67 | `0x10` temperature, K | `raw = centi_C + 27315`, `exp = -2` — **exact** | `0x21` |
| 2 | barometric pressure | 0.01 kPa | 0 … 655.35 kPa | `0x12` pressure, Pa | `raw = wire`, `exp = +1` — **exact** | `0x22` |
| 3 | humidity | 0.01 % | max 100 % | `0x11` humidity, % | `raw = wire`, `exp = -2` — **exact** | `0x23` |
| 4 | wind speed | 0.01 km/h | max 655.35 km/h | `0x16` speed, m/s | `raw = (v x 1000000 + 180) / 360`, `exp = -6` — **lossy** | `0x24` |
| 5 | wind direction | 0.05 ° | max 7199 (359.95°) | `0x18` angle, rad | `raw = (v x 872665 + 500000) / 1000000`, `exp = -6` — **lossy** | `0x25` |
| 6 | charging cycles | count | 0 … 65535 | `0x36` event count, accumulating | delta at u16 wire width, `exp = 0` | `0x26` |
| 7 | minimum operating temperature | 0.01 °C signed | −326.67 … +326.67 | — | **decoded, not posted** (not the present temperature) | `0x27` reserved |
| 8 | maximum operating temperature | 0.01 °C signed | −326.67 … +326.67 | — | **decoded, not posted** (not the present temperature) | `0x28` reserved |
| 9–254 | reserved for future use | — | — | — | declined and counted | — |

**Declining a subpage is a normal answer, not an error**, and the same is true
of the other common pages: 80/81/82 are identity and battery, 83 is time, 85–87
are memory, pairing and errors — none of them a measurement — so
`radiant_common_adapter_decode()` returning 0 for page `0x50` is the answer
rather than a gap. Subpage 6 is the only accumulating quantity on the page and
obeys `radiant-bridge.md` §3.2's differencing rule in full: differenced at its
own u16 width, first sighting establishes `prev` and posts nothing.

**Subpages 7 and 8 are refused on purpose, and are not counted as declined.**
Their names say rated operating range and their (transposed, defect 1 below)
descriptions say recorded extremes; on either reading they are not the present
temperature. Posted as `0x10` temperature they became two Matter Temperature
endpoints and two Home Assistant temperature entities per sensor, neither of
which tracks the room. The
adapter keeps the raw values in `last_raw[]` and posts nothing, the same call
`radiant_env_adapter.h` makes for the Environment profile's 24-hour low and
high. The field ids stay reserved so nothing is renumbered.

**The two lossy conversions are a first for this codebase, and §3.2 is the
wrong lens for them.** Nothing accumulates — wind speed and direction are
instantaneous, each sample independent of the last — so the rounding error is
bounded by half a unit in the last place on that sample alone and does not
compound. What is lossy is the *scale*: 0.01 km/h is exactly 1/360 m/s and
`10^k / 360` is never an integer, because 360 has a factor of 3 and `10^k` has
none; 0.05° is 872.66462… µrad, irrational, so no `(raw, exp)` pair is exact at
any scale. Both are integer round-half-up, and both errors are orders of
magnitude below the sensor's own quantisation.

##### The golden vector, §6.13.1

```
ANT message payload = 54 FF 01 03 6B 0A EA 19
```

Subpage 1 = temperature, `0x0A6B` = 2667 → **26.67 °C**; subpage 3 = humidity,
`0x19EA` = 6634 → **66.34 % RH**. It is a conformance vector from the primary
document. It is the acceptance test for the decoder and is transcribed as
`RADIANT_PROFILE_COMMON_84_GOLDEN_TEMP_CENTI` / `_HUMID_CENTI` in
`radiant_profile_common.h`, so the C test, the Python test and the header cannot drift
apart.

##### Three defects in Table 6-17, recorded rather than silently fixed

Same register as §3.14's note on Controls page `0x49`'s length column: the
source table is internally inconsistent, the self-consistent half is treated as
authoritative, and the other half is written down so nobody "discovers" it
again and flips the code.

1. **Subpages 7 and 8 have their descriptions transposed.** Subpage 7 is
   *named* "Minimum Operating Temperature LSB/MSB" and *described* as "A signed
   value using two's complement of the maximum recorded temperature in °C";
   subpage 8 is the mirror image. The names are self-consistent with each other
   and with the row order, and the two description cells are plainly swapped.
   **Trust the names**: 7 is the minimum, 8 is the maximum. Both decode
   identically, so this costs nothing at the wire and everything at the label.
2. **Table 6-17 prints "Wind Direction LSB" twice** for subpage 5, where the
   second row is plainly the MSB — every other two-byte subpage in the table
   pairs LSB with MSB and the field is stated as 2 bytes. Read as LSB then MSB,
   i.e. the same u16 little-endian as every other subpage.
3. **The temperature valid range is narrower than the field at both ends, with
   no sentinel in the gap.** The table states −326.67 … +326.67 °C for subpages
   1, 7 and 8, while a signed 0.01 °C count in a u16 expresses
   −327.68 … +327.67. Contrast Environment `0x19` (§3.7), where the range stops
   one count short *on the negative side only*, precisely so the `0x8000`
   sentinel is not also a legal reading. Here the gap is symmetric and no
   sentinel is defined inside it, so the decoder does not invent one: it hands
   back the raw two's-complement value and lets the caller decide. Inventing an
   invalid value the specification does not state is how a real −327.00 °C
   reading becomes a silent drop.

##### What "decoded" does and does not claim here

**No ANT+ environmental sensor is on this bench.** Page 84 is verified against
the §6.13.1 golden vector, against `tools/ant_sim.py` replay, and in ztest —
not against a real weather-reporting sensor. A primary-spec-derived,
vector-tested decoder is materially better than third-party evidence, and it
is **not** the same thing as verified on hardware. The same limitation applies to §3.7.

There is deliberately **no encoder**. Nothing in this tree is a weather station,
and an encoder with no transmitter is an untested page that looks shipped.

---

### 3.5 The pages that are not ANT+: `0x70`-`0x72`, `0xF5`-`0xF6`

A capture from a RadiANT compat sensor carries three page numbers no ANT+
document defines: `0x70` the capability beacon, `0x71` Tier I identity
attestation, `0x72` Tier II data attestation. They are **added** to the profile
and nothing existing is touched, which is the whole mechanism — a legacy
receiver skips a page number it does not know, and the data pages above stay
byte-exact.

They are not specified here. `docs/radiant-security-compat.md` section 11 is normative
for the bytes, `docs/profile-registry.md` registers the numbers and the residual
collision risk, and
`docs/decisions.md#adr-0008` records why
the allocation is what it is. `tools/ant_pages.py` encodes and decodes them and
`tools/ant_verify.py` reports `verified` / `unverified` / `clear` over them —
where **`clear` means "no key here" and not "unprotected"**.

The cost, because it is the number the compatibility claim rests on: **2.0 % of
slots** in the default configuration, 0.8 % beacon plus 1.2 % Tier I, against
the **1.65 %** ANT+ itself already spends on common pages 80 and 81 in the
cadence below.

**Provenance pages `0xF5` and `0xF6`** are a second, separate addition, on
Bicycle Power `0x0B` and FE-C `0x11` only. They sit in the manufacturer-specific
range `0xE0`-`0xFF` of the table in 3.4, which only a non-toggle device type
can express, so heart rate cannot carry them. `0xF5` is outbound broadcast
(checkpoints and notices); `0xF6` is inbound acknowledged request frames and
outbound broadcast response frames (the certificate, statements and status).
No bursts. With no verifier present a provenance device sends neither, and a
device with provenance off answers an `0xF6` request as any unknown
acknowledged page (FE-C: page 71 "not supported"; Bicycle Power: nothing).
`docs/radiant-provenance-spec.md` section 12 is normative for the bytes and the slot
rules, `docs/profile-registry.md` registers the numbers (token `RadiANT
provenance`), and `tools/ant_provenance.py` encodes and decodes them. A
provenance channel and a compat channel are mutually exclusive in v1.

---

### 3.6 Light Electric Vehicle, device type `0x14`

Implemented in `radiant/src/profiles/radiant_profile_lev.c` — every page below, both
directions, the travel-mode mapping of Table 6-1, and both ends of the link:
the LEV (master) and the display (slave). Decoded for captures in
`tools/ant_pages.py`. See "Implementation" at the end of this section for
what the code does with the rules. **Recorded in full because it is also the reason an e-bike
has no profile of its own (section 7.1)**, and because a claimant needs the
whole interoperability contract — both channels, every page, the travel-mode
mapping rule — not just a field list to check against.

#### Channel configuration

| Parameter | Display (slave) | LEV (master) |
|---|---|---|
| Channel type | Slave `0x00` | Master `0x10`, bidirectional |
| Network key | ANT+ managed network key | same |
| RF channel | 57 (`0x39`, 2457 MHz) | same |
| Transmission type | `0`, for a pairing search | `5` (`0x05`) |
| Device type | `20` (`0x14`) | `20` (`0x14`) |
| Device number | 1..65535, `0` for wildcard search | 1..65535, **must not be `0x0000`** |
| Channel period | 8192 (4.00 Hz) | 8192 (4.00 Hz) |
| Search timeout | default 30 s, implementation-specific | — |

Every ANT+ message has an 8-byte payload: byte 0 is the page number, bytes
1..7 are page-specific.

#### Data pages and the 4-page rotation

Pages 1, 2 (or 34), and 3 fill the first three channel periods of a 4-page
rotation, one page per period — each therefore at 1 Hz. The fourth period
rotates among page 4, page 5, a common page, or a manufacturer-specific page.
Because LEV speed appears on pages 1, 2 and 3, it updates at an average 3 Hz;
because travel mode / system state / gear state appear on pages 1 and 3, they
update at an average 2 Hz. Page 2 carries remaining range and page 34 carries
fuel consumption instead — they are the same page in every other byte, and a
node sending 34 by default must still send page 2 **at least once every 30
seconds** (120 messages) so a receiver that only knows page 2 stays current.

Either common page 80 or 81 (alternating) must appear roughly every 20th
channel period (~5 s at 4 Hz); Table 7-1 states each individual page's own
cadence as every 40th message. A display's request (common page 70) gets an
immediate reply on the next channel period, after which the LEV **resets its
4-page rotation** back to page 1 — a receiver stays within 0.5 s of current
state even after a request interrupts the pattern.

Pages 1, 2 (or 34), 3, and 5 are required of every LEV; page 4 is optional;
page 16 is required to *decode* (every LEV) but optional to *send* (a display
may be receive-only).

#### Page `0x01` — Speed & System Information 1

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x01` |
| 1 | temperature state | u8 bit field, Table 5-3 below. Optional, `0x00` = unknown |
| 2 | travel mode state | u8 bit field, Table 5-4 below |
| 3 | system state | u8 bit field, Table 5-5 below |
| 4 | gear state | u8 bit field, Table 5-6 below |
| 5 | error message | u8 code, Table 5-7 below. Optional |
| 6 | LEV speed, low byte | u8, low byte of a 12-bit value |
| 7 bits 3..0 | LEV speed, high nibble | 12-bit total: 0.1 km/h, max 409.5 km/h |
| 7 bits 7..4 | reserved | `0xF` |

**Table 5-3 — Temperature state:**

| Bits | Field | Value |
|---|---|---|
| 7 | motor temperature alert | 0 no alert/unknown, 1 overheating |
| 6..4 | motor temperature | 000 unknown, 001 cold, 010 cold/warm, 011 warm, 100 warm/hot, 101 hot, 110..111 reserved |
| 3 | battery temperature alert | 0 no alert/unknown, 1 overheating |
| 2..0 | battery temperature | same 6-level scale as motor temperature |

**Table 5-4 — Travel mode state** (shared by pages 1 and 3, and by page 16's
travel-mode byte):

| Bits | Field | Value |
|---|---|---|
| 7..6 | reserved | `00` |
| 5..3 | current assist level | `000` off, `001`..`111` = assist 1..7 |
| 2..0 | current regenerative level | `000` off, `001`..`111` = regen 1..7 |

**Table 5-5 — System state** (shared by pages 1 and 3): every bit defaults to
0 when the LEV doesn't support the feature, so "off" and "unsupported" share
one code.

| Bits | Field | Value |
|---|---|---|
| 7..5 | reserved | `000` |
| 4 | manual throttle | 0 off/unsupported, 1 on |
| 3 | light on/off | 0 off/unsupported, 1 on |
| 2 | light beam | 0 low/unsupported, 1 high |
| 1 | turn signal, left | 0 off/unsupported, 1 blinking |
| 0 | turn signal, right | 0 off/unsupported, 1 blinking |

**Table 5-6 — Gear state** (shared by pages 1 and 3):

| Bits | Field | Value |
|---|---|---|
| 7 | gear exists | 0 no, 1 yes |
| 6 | manual / automatic | 0 automatic or no gears, 1 manual |
| 5..2 | current rear gear | `0001`..`1111` = gear 1..15, `0000` = none |
| 1..0 | current front gear | `01`..`11` = gear 1..3, `00` = none |

**Table 5-7 — Error message:** a single code, not a fault bit field.

| Code | Meaning |
|---|---|
| 0 | no error |
| 1 | battery error |
| 2 | drive train error |
| 3 | battery end of life |
| 4 | overheating |
| 5..15 | reserved |
| 16..255 | manufacturer-specific |

#### Page `0x02` — Speed & Distance Information

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x02` |
| 1..3 | odometer | u24 LE accumulator, 0.01 km, wraps at 16,777,216 (~167,772 km) |
| 4 | remaining range, low byte | u8, low byte of a 12-bit value |
| 5 bits 3..0 | remaining range, high nibble | 12-bit total: 1 km, max 4095 km. Optional |
| 5 bits 7..4 | reserved | `0xF` |
| 6 | LEV speed, low byte | as page 1 |
| 7 bits 3..0 | LEV speed, high nibble | as page 1 |
| 7 bits 7..4 | reserved | `0xF` |

**Remaining range's own field row prints `0x00` as its "unknown" sentinel**,
not the `0x000`/`0xFFF` pattern the rest of the profile uses for a 12-bit
field split across a nibble (fuel consumption, charging cycle count, wheel
circumference all use `0x000`). Transcribed as printed; almost certainly the
same `0x000` sentinel, since nothing in the spec explains a genuine exception.

#### Page `0x22` (34) — Alternative Speed & Distance Information

Optional; replaces page 2's remaining range with fuel consumption. Every
other byte is identical to page 2, including the odometer and LEV speed
fields.

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x22` (34) |
| 1..3 | odometer | as page 2 |
| 4 | fuel consumption, low byte | u8, low byte of a 12-bit value |
| 5 bits 3..0 | fuel consumption, high nibble | 12-bit total: 0.1 Wh/km, max 409.5 Wh/km, `0x000` = unknown |
| 5 bits 7..4 | reserved | `0xF` |
| 6 | LEV speed, low byte | as page 1 |
| 7 bits 3..0 | LEV speed, high nibble | as page 1 |
| 7 bits 7..4 | reserved | `0xF` |

#### Page `0x03` — Speed & System Information 2

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x03` |
| 1 | battery state of charge | bits 6..0: 1 %, max 100 %. Bit 7: battery-empty warning |
| 2 | travel mode state | Table 5-4, as page 1 |
| 3 | system state | Table 5-5, as page 1 |
| 4 | gear state | Table 5-6, as page 1 |
| 5 | % assist | u8, %, max 100 %. Optional, `0xFF` = unknown |
| 6 | LEV speed, low byte | as page 1 |
| 7 bits 3..0 | LEV speed, high nibble | as page 1 |
| 7 bits 7..4 | reserved | `0xF` |

% assist is `motor power / (motor power + user power)` — the LEV's own
computed answer, not something a receiver could derive from anything else on
the wire.

#### Page `0x04` — Battery Information (optional page)

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x04` |
| 1 | reserved | `0xFF` |
| 2 | charging cycle count, low byte | u8, low byte of a 12-bit value |
| 3 bits 3..0 | charging cycle count, high nibble | 12-bit total: 1 count, max 4095, `0x000` = unknown |
| 3 bits 7..4 | fuel consumption, high nibble | 12-bit total: 0.1 Wh/km, max 409.5 Wh/km, `0x000` = unknown |
| 4 | fuel consumption, low byte | u8, low byte of the field above |
| 5 | battery voltage | u8, 1/4 V, max 63.75 V (raw 255). `0x00` = unknown |
| 6..7 | distance on current charge | u16 LE, 0.1 km, max 6553.5 km, `0x0000` = unknown. LEV resets this after every charge |

**Byte 3 packs the high nibble of two unrelated fields**: bits 3..0 finish
charging cycle count (whose low byte is byte 2), bits 7..4 finish fuel
consumption (whose low byte is byte 4). It is the only byte in this profile
that belongs to two different multi-byte fields at once, and a decoder that
reads byte 3 as one field gets a number that is neither.

#### Page `0x05` — LEV Capabilities

Required of every LEV; sent in the fourth rotation slot at ~1 Hz or less, or
on request (common page 70).

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x05` |
| 1 | reserved | `0xFF` |
| 2 | travel modes supported | Table 5-13 below |
| 3 | wheel circumference, low byte | u8, low byte of a 12-bit value |
| 4 bits 3..0 | wheel circumference, high nibble | 12-bit total: 1 mm, max 4095 mm. Optional |
| 4 bits 7..4 | reserved | `0xF` |
| 5..7 | reserved | `0xFF` each |

**Table 5-13 — Travel modes supported:**

| Bits | Field | Value |
|---|---|---|
| 7..6 | reserved | `00` |
| 5..3 | assist modes supported | `0` (none) to `7` |
| 2..0 | regenerative modes supported | `0` (none) to `7` |

#### Pages `0x06`-`0x0F` — reserved for future main data pages

Spec's own words: reserved for future main data page definitions. No content
defined.

#### Page `0x10` (16) — Display Data (display → LEV, acknowledged)

The one page in this profile that runs the other direction: a display sends
it to report a user-requested state change, as an **acknowledged** message so
the display can confirm the LEV received it. Optional for a display to send;
every LEV must be able to decode it.

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x10` |
| 1 | wheel circumference, low byte | u8, low byte of a 12-bit value |
| 2 bits 3..0 | wheel circumference, high nibble | 12-bit total: 1 mm, max 4095 mm. Optional |
| 2 bits 7..4 | reserved | `0xF` |
| 3 | travel mode | u8, same bit layout as Table 5-4 bits 5..0. `0xFF` = not supported/not set |
| 4..5 | display command | u16 LE bit field, Table 5-15 below |
| 6..7 | manufacturer id | u16 LE, the *display's* ANT+ manufacturer id — informational, not a setting |

**Wheel circumference's "not set" sentinel is printed as `0xFF` in the field
row but `0xFFF` in the prose** (section 5.10.1) — the same table/prose
sentinel mismatch as page 2's remaining range and page 5's wheel
circumference, and the third field to carry it.

**Table 5-15 — Display command**, a 16-bit little-endian bit field (byte 4 =
low byte, byte 5 = high byte), reflecting the state the user requested through
the display:

| Bits | Field | Value |
|---|---|---|
| 15..10 | reserved | `000000` |
| 9..6 | requested rear gear | `0001`..`1111` = gear 1..15, `0000` = none |
| 5..4 | requested front gear | `01`..`11` = gear 1..3, `00` = none |
| 3 | light on/off | 0 off, 1 on |
| 2 | light beam | 0 low, 1 high |
| 1 | turn signal, left | 0 off, 1 blinking |
| 0 | turn signal, right | 0 off, 1 blinking |

Travel mode is a separate byte (3), not part of this bit field — a display
sets gear and light/turn-signal state through the command field and travel
mode through byte 3 in the same message.

#### Common page `0x46` (70) — Request Data Page

Sent display → LEV only, as an acknowledged message; the LEV must never
request a page from the display. Descriptor bytes 1 and 2 are always invalid
for LEV (`0xFF`, `0xFF`) — this profile has no page variants to select with
them.

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x46` (70) |
| 1..2 | reserved | `0xFF` |
| 3 | descriptor byte 1 | `0xFF` = invalid, always invalid for LEV |
| 4 | descriptor byte 2 | `0xFF` = invalid, always invalid for LEV |
| 5 | requested transmission response | bits 6..0: number of transmissions requested, max 4 (one second of data). Bit 7: request an acknowledged reply if possible. `0x80` = transmit until acknowledged, `0x00` = invalid |
| 6 | requested page number | the page to transmit |
| 7 | command type | `0x01` = request data page (the only value LEV uses); `0x02` = request ANT-FS session |

Only broadcast message types may be requested — not acknowledged, not burst.
The LEV must be able to answer a request for any page this document defines,
but may silently ignore a page number it doesn't support; a display using
this page has to handle that "no response" case rather than assume every
request lands. On a valid response the LEV resets its 4-page rotation (see
above).

#### Common pages 80 and 81

Byte-exact against the ANT+ common pages already documented in section 3.4
above — manufacturer's information and product information, same layout, no
LEV-specific variant. **LEV has no use for common page 82 (battery
status)**: page 4 above already carries a richer, LEV-specific battery
picture (voltage, charge-cycle count, distance since charge) than page 82's
generic voltage/percentage fields, so nothing in this profile spends the byte
twice.

#### Travel mode mapping (section 6)

A display and an LEV can support different numbers of travel modes — up to 7
assist and 7 regenerative each — and Table 6-1 is the rule that keeps them
talking about the same setting anyway. Mode numbers are grouped so that
whichever count a device supports, its lowest and highest available numbers
still mean "least" and "most":

| Modes supported | Grouping of modes 1..7 | Recommended settings |
|---|---|---|
| 1 | all of 1..7 | 7 |
| 2 | 1,2,3 / 4,5,6,7 | 3, 7 |
| 3 | 1,2 / 3,4 / 5,6,7 | 2, 4, 7 |
| 4 | 1 / 2,3 / 4,5 / 6,7 | 1, 3, 5, 7 |
| 5 | 1 / 2 / 3 / 4,5 / 6,7 | 1, 2, 3, 5, 7 |
| 6 | 1 / 2 / 3 / 4 / 5 / 6,7 | 1, 2, 3, 4, 5, 7 |
| 7 | 1 / 2 / 3 / 4 / 5 / 6 / 7 | 1, 2, 3, 4, 5, 6, 7 |

The same table applies to assist and regenerative levels independently — a
mode *number* is just a position in this grouping, not a fixed percentage.
When a display supports more modes than the LEV, it hides the modes the LEV
can't reach rather than showing its own full range. When a display supports
fewer modes than the LEV, a user with manual control on the LEV can still
reach the modes the display cannot show, and the display simply interprets
whatever mode number it receives via this same table.

#### Minimum requirements (section 7)

| Required page | Transmission requirement |
|---|---|
| Page 1 | 1 Hz |
| Page 2 (or page 34) | 1 Hz; page 2 itself at least once per 30 s |
| Page 3 | 1 Hz |
| Page 5 | on request |
| Page 16 | on system update or on display request; sent acknowledged |
| Common page 80 | every 40th message |
| Common page 81 | every 40th message |

A display must be able to decode all of the above, and must itself transmit
common pages 80 and 81 at roughly the same every-40th-message cadence,
sending its first common page immediately on detecting the LEV.

#### Implementation

`radiant_profile_lev.c` covers both ends; the suite is
`radiant/tests/src/test_profile_lev.c`, and its golden vectors are shared with
`tools/test_ant_pages.py` (`TestLevPages`).

- **LEV (master), `radiant_profile_lev_next()`.** Pages 1, 2/34, 3 in the
  first three slots; the fourth alternates page 4 and 5 (`send_page_4`) or
  carries page 5 alone. **Common pages 80/81 go out on the 20th channel
  period** — 19 other pages, then the common page (Figure 5-2) — so each of
  them is every 40th message, as Table 7-1 asks. With `use_page_34`, page 2
  goes out **every 120 messages exactly** and first in the very first
  rotation, so a page-2-only display has the range at once. Both cadences
  were off by one rotation before 2026-12-14 (every 24th and every 124th,
  31 s), with no test to notice.
- **Requests.** `radiant_profile_lev_apply_request()` answers on the next
  channel period, at most 4 times, then restarts the rotation; the common
  page that was due moves behind it, 22 periods after the last one in
  Figure 5-3's example. A request for a page the LEV does not send, or an
  ANT-FS session, goes unanswered (`-ENOTSUP`).
- **Receive side, `radiant_profile_lev_rx()`.** Page 16, page 70 and the
  display's common pages. Page 16 is decoded and handed back, and nothing in
  the LEV changes: the travel mode, the command bits and the wheel
  circumference are all the application's to accept or refuse. The result of
  a command reaches the display through the next page 1/3 — which is also how
  a refused command is reported, unchanged state plus maybe an error code. An
  application that accepts the circumference (section 5.8.2 lets a display set
  it) calls `radiant_profile_lev_set_page5()`, and only that changes what page
  5 reports; `0xFFF` (not set) and 0 are not circumferences to apply.
- **Display, `radiant_profile_lev_view_rx()`.** Folds every LEV page and
  80/81 into one view; speed, travel mode, system and gear state follow
  whichever page carried them last.
- **Display, `radiant_profile_lev_disp_on_rx()`.** Called once per received
  message. The first common page goes out on detection (and again after
  `radiant_profile_lev_disp_lost()`), then one every 20th received message,
  alternating 80/81 — counting *received* messages is footnote 1's rule for
  a missed slot. Page 16 and page 70 go acknowledged, page 16 first; one in
  flight at a time, up to 3 re-sends on failure, and a newer page 16
  replaces a failed one instead of re-sending a stale command. A common page
  held back by an acked page goes on the next message regardless.
  `radiant_profile_lev_disp_request()` enforces section 5.11.2: 1..4
  broadcast replies, command type 1.
- **Page `0xFB`** (below, provisional) is off unless `send_ebike` is set, and
  without it the rotation is the ANT+ one alone. With it, the LEV sends the
  page in the second and fourth of the four fourth-slots a common page leaves
  free, answers a request for it, and sends no motor power until it is given
  one. `radiant_profile_lev_set_ebike()` refuses a value that cannot be
  encoded, so a bad one never stops the ANT+ pages. The view decodes it always and returns `-ENOTSUP` for a `0xFB` with
  another marker or version. `radiant_profile_lev_motor_energy_delta_j()`
  takes the signed difference.
- **Encoders refuse** reserved bits (travel mode 7..6, system 7..5, command
  15..10, modes supported 7..6) and the reserved temperature levels 6 and 7.

No app or bridge uses the profile yet; it is a library for one.

#### RadiANT additions to LEV (provisional)

LEV does not carry rider power, motor power in watts, walk assist or the
charger's state. A RadiANT LEV covers them with a second channel and one
optional page. Every page above stays exactly as ANT+ defines it
([ADR 0008](decisions.md#adr-0008)). **No app sends page `0xFB` yet,
and no e-bike has verified it**; its bytes may change until one has.

**The complete e-bike is several standard channels**, each of them a
published ANT+ profile that a head unit can already support:

| Channel | Carries |
|---|---|
| LEV `0x14` | Everything in this section |
| Bicycle Power `0x0B` (section 3.1) | Rider power and cadence |
| Bike Speed and Cadence `0x79`, or Bike Speed `0x7B` | Optional, for a display that takes speed from a speed sensor only |

- **`0x0B` carries the rider's power only, never the motor's.** A receiver
  takes it for the rider's effort, so adding motor power corrupts the
  training record. A bike that cannot separate the two does not
  open the channel.
- **One device number on every channel, and one manufacturer id and serial
  number** (pages 80 and 81 on `0x14` and `0x0B`, page `0x02` on `0x7B`). On
  `0x7B` the device number is the serial's lower 16 bits, so a bike with that
  channel uses those bits on all of them. An equal device number is a hint
  that two channels are one bike. An equal manufacturer id and serial number
  confirms it, unless the serial is `0xFFFFFFFF` (none given). `0x79` has no
  page byte, so there the hint is all there is.

**Page `0xFB` - RadiANT e-bike status.** LEV → display, optional. It sits in
the manufacturer-specific range because the LEV specification offers the
fourth rotation slot to manufacturer pages and keeps pages 6-15 for itself.
Like every page here it follows LEV's conventions, so it has no event counter
in byte 1 and no tag space (section 1, rules 1 and 2).

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0xFB` |
| 1 | RadiANT marker | `0x52` |
| 2 | version | `1` |
| 3 bits 1..0 | charger state | 0 unknown or unsupported, 1 not connected, 2 connected, 3 connected and charging. A bike that cannot tell whether a connected charger is charging sends 2 |
| 3 bits 3..2 | walk assist | 0 unknown or unsupported, 1 inactive, 2 active, 3 reserved (read as unknown) |
| 3 bits 7..4 | reserved | sent as 0, ignored on receipt |
| 4..5 | motor power | sint16 LE, 1 W. `0x8000` = no value, whatever the reason. A receiver also treats `0x8001` and `0x8002` as no value ([radiant-dual-radio.md](radiant-dual-radio.md) section 2.1) |
| 6..7 | net motor energy | u16 LE accumulator, 10 J, wraps at 65 536. No sentinel of its own: invalid whenever bytes 4..5 have no value |

- **Motor power is mechanical**: what the motor delivers to the drivetrain,
  so motor plus rider is the bike's total. It is negative while the motor
  regenerates. A bike that only knows electrical power converts it with its
  own efficiency figure, or sends `0x8000`. Battery power itself is already
  on LEV: fuel consumption (pages 4 and 34, Wh/km) times speed.
- **The energy accumulator is authoritative** (section 1, rule 3). It is the
  running sum of motor power, so it counts down during regeneration, and it
  starts at any value. A receiver takes the difference of two readings modulo
  65 536 and reads the result as a **signed** 16-bit number, unlike the
  accumulators of section 3.10, which only count up. Divided by the time
  between the readings, it is the average motor power. One difference holds up
  to 327 kJ either way, over 5 minutes at 1 kW.
- **A restarted LEV starts the accumulator again**, which a receiver would
  read as a large false difference: 200 kJ ridden, then off and on, takes
  200 kJ off the ride. So the receiver discards its baseline when no LEV
  message of any page has arrived for 2 s, and after a page with no motor
  power. It also discards a difference that implies far more power than the
  motor has shown. A discarded interval counts in neither the energy nor the
  time of an average.
- **The LEV updates both fields just before it sends the page**, and keeps the
  remainder when it rounds the sum to 10 J. A reading one second old is wrong
  by up to 40 % over a 2.5 s interval.
- **Cadence.** Every second fourth slot that no common page takes: 2 pages in
  20 channel periods, 0.4 Hz on average. Page 5 keeps the other 2, or shares
  them with page 4 (0.2 Hz each). The LEV chooses the phase, which a request
  reply may shift. The page is also sent on request (common page 70). This
  rate is why the accumulator is there: an instantaneous value every few
  seconds cannot give a ride average.
- **Receivers** check bytes 0 to 2 before decoding, because another
  manufacturer may use `0xFB` for something else. A display that does not
  know the page should skip it; whether every head unit does is a bench check
  to make before a product sends it.
- **Why motor power is a field at all** (section 1, rule 6). A receiver can
  only estimate it, from `0x0B` and page 3's % assist `a`:
  `rider * a / (100 - a)`, for `a` from 0 to 99 (`0xFF` is unknown). With a
  200 W rider one step of `a` is about 8 W at 50 % and over 200 W at 90 %,
  and regeneration does not appear in it.

**Left out on purpose.** Lock state: an open broadcast of "unlocked" helps a
thief more than the rider. Standstill: LEV speed already says it. Ambient
light and light reserve: no receiver here has a use for them.

#### Accepting display commands safely

LEV has no authentication: **anyone in radio range can send page 16**, and it
asks for a change of assist level, regeneration level, gear, lights, turn
signals or wheel circumference. These rules bind the application; the library
only decodes the page and enforces none of them. They need no new bytes.

1. **Commands are off by default, and each is enabled separately.** Assist and
   regeneration share one byte but are two commands: a forged regeneration
   level can brake a moving bike. This is stricter than the specification,
   which expects a LEV to act on page 16 when it can. A refused command gets
   the specification's answer: pages 1 and 3 keep showing the unchanged
   state. [Yamaha's PASC4 manual](https://www.manualslib.com/manual/3349838/Yamaha-Pasc4.html?page=127)
   documents a LEV that supports no display commands at all.
2. **The wheel circumference in page 16 never reaches the assist cut-off
   speed.** With half the true circumference the bike reads half its true
   speed, and assists to twice the limit. The specification lets a display
   set the circumference; a RadiANT LEV computes its cut-off from a separate,
   manufacturer-set value that nothing received by radio can write. Page 5
   is not touched on receipt either: a LEV that refuses the circumference
   keeps broadcasting its own, and one that accepts it passes it to
   `radiant_profile_lev_set_page5()`.
3. **There is no walk-assist command, and none is to be added here.** Walk
   assist moves the bike only while the rider holds a button. Over the air, a
   lost "released" message would leave the bike moving. Page `0xFB` only reports it.

RadiANT defines no authenticated LEV command.

---

### 3.7 Environment, device type `0x19`

Decoded. `radiant/src/profiles/radiant_profile_env.c` (page codec, decode only) and
`radiant/src/bridge/radiant_env_adapter.c` (the sample-bus mapping);
`apps/dongle_thread/src/self_channels.c` carries two acquisition rows for it.

**This section is derived from the primary specification**: §5.1 channel
configuration, §6.3 data page 0, §6.3.1 transmission info, §6.3.2 supported
pages, §6.4 data page 1, §6.5 the reserved range. Four open-source
implementations agree with Table 6-4 **byte for byte**, and none of them has a
placement field; they corroborate the specification and are not its source.

Device type 25, RF 57. §5.1 permits **two** channel periods — 65535 counts
(0.5 Hz, what the Garmin tempe uses and the profile's low-power default) and
8192 counts (4 Hz) — and page 0's transmission-info field declares which one a
sensor defaults to. §5.1 also **recommends a 45 second receiver search
timeout**, in as many words, "to allow sufficient time for a 0.5 Hz master to
be found"; that is where `RADIANT_PROFILE_ENV_SEARCH_TIMEOUT_S` comes from, against
ANT's own 25 s default.

| Page | Byte | Field |
|---|---|---|
| 0 | 1 | reserved `0xFF` |
| 0 | 2 | reserved `0xFF` |
| 0 | 3 | transmission info: bits 1..0 default rate (`00` = 0.5 Hz, `01` = 4 Hz, `10`/`11` reserved), bits 3..2 UTC time support, bits 5..4 local time support, bits 7..6 reserved |
| 0 | 4..7 | supported pages, u32 LE bitmap — bit position *is* the page number; bit 0 always set, a temperature sensor also sets bit 1, bits 2..31 shall be 0 |
| 1 | 1 | reserved `0xFF` |
| 1 | 2 | event count, u8 accumulator |
| 1 | 3 + 4 bits 7..4 | 24-hour low, 12-bit signed, 0.1 °C, `0x800` invalid |
| 1 | 4 bits 3..0 + 5 | 24-hour high, 12-bit signed, 0.1 °C, `0x800` invalid |
| 1 | 6..7 | current temperature, int16 LE, 0.01 °C, `0x8000` invalid |

**Page 0 reserves both bytes 1 and 2; page 1 reserves only byte 1** and puts
the event count in byte 2. Two pages, two shapes, one byte apart — an encoder
or a test vector that reuses one shape for the other is wrong in a way that
still parses.

**§6.4's stated ranges stop one count short of the field minimum**, and that is
not sloppiness: −204.7 °C (not −204.8) for the two 12-bit fields and
−327.67 °C (not −327.68) for the 16-bit current reading, which is precisely
what keeps the `0x800` and `0x8000` sentinels from also being legal readings.
Contrast common page 84 (§3.4), whose temperature range is narrowed at *both*
ends with no sentinel in the gap at all.

The two 24-hour fields are packed in **opposite directions** and share byte 4,
they are twelve-bit signed and need explicit sign extension from bit 11, and
they use a different scale *and* a different sentinel from the current reading
in the same page. `radiant_profile_env.c` keeps all of that in two helpers so there is
exactly one place to be wrong about the packing.

**It is a thermometer, and that is the fact the rest of the design turns on.**
Pages 0 and 1 are the whole profile and pages 2–63 are reserved (§6.5): there
is **no humidity, no barometric pressure, no wind and no air quality anywhere
in device type `0x19`**, however much the name "Environment" suggests
otherwise. That is what forces common page 84 (§3.4) to exist as a separate
path — everything environmental other than temperature reaches this project
through a page keyed on transmission type, arriving on any profile's channel,
rather than through a device type of its own.

**There is also no sensor placement, sensor location or sensor kind field
anywhere in it.** That single fact is what decides section 6.3, and ANT+ itself
reached the same conclusion: when it needed physiological temperature it minted
Core Temperature `0x7F` (§3.8) rather than extending this.

**No ANT+ environmental sensor is on this bench.** Like page 84, this decoder is
verified against the specification, against `tools/ant_sim.py` and in ztest, and
not against a real sensor. Primary-spec-derived and vector-tested is not the
same as verified on hardware.

---

### 3.8 Core Temperature, device type `0x7F` — reference only

**Not implemented by this project. Recorded because it is direct prior art for
section 6.3's design** — when ANT+ itself needed to carry physiological
temperature, it did not extend Environment `0x19`. It minted a separate device
type, which is the same structural conclusion section 6.3 reaches independently
(there, a `0x60` recipe rather than a device type, but "not an Environment page"
either way).

Evidence is vendor code from an ANT+-certified manufacturer rather than a
primary spec: greenTEG/CoreBodyTemp's own published Connect IQ source
(`CoreSensor.mc`, `const DEVICE_TYPE = 0x7F`) and an independent `openant`
decoder agree byte-for-byte. Device type 127 (`0x7F`), period 8192 (4 Hz), RF 57.

| Page | Byte | Field |
|---|---|---|
| 0 | 2 | data quality: 0 poor, 1 fair, 2 good, 3 excellent, `0xFF` unused |
| 1 | 1 | heat strain index, u8, ×0.1 |
| 1 | 2 | event count, u8 accumulator |
| 1 | 3 + 4 bits 3..0 | skin temperature, 12-bit signed, ×0.05 °C, `0x800` invalid |
| 1 | 4 bits 7..4 + 5 | reserved |
| 1 | 6..7 | core temperature, int16 LE, ×0.01 °C, `0x8000` invalid |
| `0x50`/`0x51`/`0x52` | — | common pages 80/81/82, standard |

Two things worth noting against this project's own choices rather than just
recording the layout:

- **Page 0's data-quality field validates section 6.3's measurement-quality
  field.** ANT+'s own certified solution to "a calculated core temperature is a
  model output that can be wrong during warm-up" was to add a quality field,
  independently of this project reaching the same conclusion for the same
  reason.
- **It is less flexible than section 6.3's placement enum, not more.** Rather
  than one temperature field with a placement code, it hard-codes two fixed
  fields — skin and core — as separate quantities on one page. That works for a
  device that always has both sensors (the CoreBodyTemp strap does), and does
  not generalise to a single-sensor device reporting one placement of several.
  Worth the sentence; not a reason to change section 6.3's design.

---

### 3.9 The common-page cadence trap

Generic ANT+ guidance says common pages must appear at least once per **65**
messages. That number is not what a certified sensor does, and a simulator
built on it sends common pages roughly twice as often as the profile requires —
spending airtime and battery to be less realistic.

The value this project uses comes from sdk-ant's own certified bicycle power
profile, recorded in `tools/ant_pages.py` at `COMMON_PAGE_INTERVAL`:

| Constant | Value |
|---|---|
| `COMMON_PAGE_80_INTERVAL` (sdk-ant) | 119 |
| `COMMON_PAGE_81_INTERVAL` (sdk-ant) | 120 |
| stated minimum | interleave every **121 messages** |
| `ant_pages.COMMON_PAGE_INTERVAL` | 120 |

So the pattern is: 119 data messages, page 80, page 81, repeat — a 121-message
cycle carrying two common pages. `docs/radiant-telemetry.md` puts the RadiANT
descriptor set on the same cadence for the same reason.

---

### 3.10 Accumulator semantics

Every field marked "accumulator" above is a running total in a fixed width that
is **meant** to wrap. The rules, which `tools/test_ant_pages.py` pins:

1. Difference two readings **in the accumulator's own width**:
   `delta_u8(now, before) = (now - before) mod 256`,
   `delta_u16(now, before) = (now - before) mod 65536`.
   A receiver that promotes to a wider signed type before subtracting is
   correct for hours and then produces one large negative delta per wrap.
2. `65500 -> 100` in 16 bits is a delta of **136**, not `-65400`.
3. One baseline per page number per device number. Two power meters share
   device type `0x0B`; merging their streams produces one analysis of two
   unrelated series.
4. An accumulator that advances with no new event is a violation, not a data
   point. `tools/ant_verify.py` counts those and fails on a non-zero count.

### 3.11 Invalid-value sentinels

| Width | Sentinel | Constant |
|---|---|---|
| u8 | `0xFF` | `INVALID_U8` |
| u16 | `0xFFFF` | `INVALID_U16` |
| u32 | `0xFFFFFFFF` | `INVALID_U32` |

A receiver that treats these as numbers reports 255 rpm or 65535 W. The
encoders in `tools/ant_pages.py` take `None` for "not reported" so a caller
never has to remember which sentinel a given page uses.

### 3.12 Capture file format

`tools/ant_pages.py` also owns the `.antcap` line format, because the captures
are replayed through the C decoders in the sibling `zephyr_aerosense` project:

```
# ant capture v1: <seconds> <device_type> <device_number> <8 payload bytes>
12.345678 0B 3A17 1006ff5039300064
```

Deliberately not JSON: one `sscanf` on the C side against a parser dependency.
The device number is not decoration — two sensors can share a device type, and
merging their streams is the same mistake as rule 3 above, made in the analysis
tool instead of the firmware.

### 3.13 Running Dynamics, device type `0x1E`

Numbered last rather than beside the other implemented profiles because 3.4
through 3.12 are already referenced from `docs/profile-registry.md` and from
several source headers; a renumbering to put this in tidy order would break
those citations to buy nothing. It is an implemented profile, not a
reference-only one.

Implemented in `radiant/src/profiles/radiant_profile_rd.c` and mirrored in
`tools/ant_pages.py`; the two are checked against the same vectors by
`tools/test_ant_pages.py` and `radiant/tests/src/test_profile_rd.c`.

#### The metrics

| Metric | Page | Wire scale | Range | Invalid |
|---|---|---|---|---|
| Cadence | `0x00` | 1/32 strides/min | 0–255.97 | integer part 0 |
| Vertical oscillation | `0x00` | 1/4 mm | 0–2047.75 mm | integer part 0 |
| Ground contact time | `0x00` | 1 ms | 0–2047 ms | 0 |
| Stance time | `0x00` | 1/4 % | 0–100 % | integer part 0 |
| Step count | `0x00` | 1 step | 7-bit rollover | none — 0 is a real value |
| Ground contact balance | `0x01` | 1/32 % | 0–100 % | integer part 0 |
| Vertical ratio | `0x01` | 1/32 % | 0–100 % | none stated |
| Step length | `0x01` | 1 mm | 0–8191 mm | none — 0 is a real value |
| Walking flag, module orientation | `0x00`, `0x01` | 1 bit | — | — |
| Horizontal speed (display → sensor) | `0x10` | 1/256 m/s | 0–14.996 m/s | `0x0F` / `0xFF` |

**Every measurement spells invalid as ZERO, not as `0xFF`.** This is the one
implemented profile where section 3.11's sentinels do not apply at all, and a
decoder that reached for `INVALID_U8` reports a stationary runner's stance time
as 63.75 %.

Percentage fields reserve 101–127 rather than leaving them undefined, so a
sensor clamping a computed percentage clamps to 100 and not to the field
maximum. `radiant_profile_rd.c` refuses to encode a reserved value rather than
transmitting it.

#### Three layout traps

- **There is no page-change toggle.** Byte `[0]` is the whole page number, all
  eight bits. That is the opposite of heart rate `0x78` (section 3.2), and a
  decoder that masked with `0x7F` out of habit would work by accident on every
  page this profile currently defines and break when 33–63 are allocated.
- **Ground contact time is split low-bits-first**: three low bits in byte `[4]`
  bits 5–7, eight high bits in byte `[5]`. Every other split field on the
  profile puts its low byte first and its high bits in the shared byte.
- **Two fractions are split across a byte boundary, low bit first.** Stance
  time's 2 bits (byte `[6]` bit 7, then byte `[7]` bit 0) and ground contact
  balance's 5 bits (byte `[1]` bit 7, then byte `[2]` bits 0–3). Reading either
  the other way round is wrong by a factor of two *only when the low bit is
  set*, so half of a naive test set passes.

Page `0x00` sets its one reserved bit to `0`; page `0x01` sets its two reserved
bits to `0b11`. Both are transcribed from the tables and neither is a typo.

#### The two channel configurations, which is the part that is not a layout

A **standalone RD pod** is one channel: device type `0x1E`, RF 57 (2457 MHz),
period 4096 (8 Hz), transmission type 5.

An **HR-RD strap** — the Garmin HRM-Run / HRM-Pro shape — is **two channels**,
and this is the fact that decides how a receiver finds the running dynamics:

1. Its heart-rate channel is an ordinary ANT+ HRM channel (`0x78`, period 8070)
   and **carries no running dynamics at all**. Section 3.2's page set is the
   whole of it.
2. The running dynamics ride a **second channel**, device type `0x1E` again but
   period 8070 and transmission type 1, on one of four permitted RF indices
   (3 / 39 / 61 / 75) rather than the ANT+ 57. **Deployed devices differ on
   the transmission type**: a Garmin HRM-Pro puts its heart-rate type (0xD1)
   on both channels. A Garmin watch never found an RD channel at type 1 beside
   a type 5 heart rate, but pinged at once when both were 5 (bench
   2026-12-11). So `apps/hrm_ble` copies the heart-rate type, and
   RadiANT's receivers search with type 0 (any).
3. A display opens it by sending page `0x4A` as an acknowledged message **on
   the heart-rate channel** after pairing, naming the RF index, the device type
   and the period. A strap with no session leader opens the RD channel where it
   was told.
4. The strap then advertises where it went in the byte HRM page `0x04` reserves
   as manufacturer-specific — byte `[1]` becomes an RF enumeration — so a
   receiver that did *not* become session leader can still find the channel.

**The enumeration is not sorted**: code 1 is 2403 MHz, 2 is 2439, **3 is 2475
and 4 is 2461**. The document states it twice and both statements agree, so it
is transcribed as a table rather than computed. Code 0 means the RD channel is
not open, and — critically — **any value outside the enumeration must not be
interpreted**, because on a strap without running dynamics that byte is
ordinary manufacturer-specific data. `radiant_profile_rd_rf_enum_index()` returns 0 for
both cases so that "do not interpret" is the default rather than something a
caller remembers. This is also why `radiant_profile_hr.c` writes `0xFF` there
by default; an HR-RD strap writes the enumeration instead, and **0 while its RD
channel is closed** — 0, not `0xFF`, is what tells a display "RD capable, ask
me" (`radiant_profile_hr_set_page4_byte1()`).

#### The session leader (D00001679 Rev 1.1 §4.4)

One display leads the session; the others only receive. The machines are
pure, in `radiant/src/profiles/radiant_profile_rd_session.c`, and
`tools/rd_display.py` mirrors the display halves.

| Who | Rule | Timer |
|---|---|---|
| HR-RD strap | the first valid page `0x4A` latches the leader; any later one, from anyone, is ignored | — |
| HR-RD strap | close the RD channel and release the leader if the first page `0x10` ping does not come | 30 s after opening |
| HR-RD strap | the same between pings | 10 s |
| HR-RD strap | page `0x4B` closes at once | — |
| HR-RD display | sends page `0x4A` only when byte `[1]` is exactly 0; pings with page `0x10` at 1 Hz while leading | 1 s |
| HR-RD display | page 70 asking the strap for page `0x4A` names the leader; after 3 unanswered, it only receives | 1 s apart |
| Standalone pod | drops a leader not heard from (page `0x20` or `0x10`) | > 5 s required, 10 s default |
| Pod display | page `0x20` only to a pod whose page `0x00` bidirectional bit is set and whose page `0x01` names no leader; then page `0x10` on every other message | — |

A strap validates page `0x4A` fully: device type 30, one of the four
frequencies, period 8070, and a leader id other than 0 (0 is the strap's own
"reset" value in its page `0x4A` reply). A display's retries are bounded, which
the document leaves open ("retry if necessary"): 3 page `0x4A` attempts a round
with a 30 s pause between rounds, 3 page 70 requests, 3 page `0x20` attempts
(a fresh budget once leadership is won). A passive display — the bridge's
default — never transmits anything to the sensor.

#### Pages 70, 88 and `0x4B`

- **Page 70** is served on both channels of an HR-RD strap: on the RD channel
  for pages 80, 81, 82 (when the battery page is scheduled) and 88; on the
  heart-rate channel for 80, 81, 82 and **`0x4A`**, which is how a display asks
  who leads (MD_HRR_002). A strap with no session answers `0x4A` with leader 0
  and frequency `0xFF`. The display sends the request itself acknowledged
  (§6.10.1, "shall"), and asks for broadcast replies (§6.10.1.2). On the
  2026-12-11 bench a broadcast request never reached our strap. Replies are
  broadcast; a request for acknowledged replies gets 4 broadcast copies
  instead. Heart-rate replies carry the
  page-change toggle like every page on that device type.
- **Page 88** (sensor location, the FIT `body_location` in byte `[7]`) is
  served on request only, and only when the sensor declares a location.
- **Page `0x4B`** (close session) is named in Fig 4-5 and given no layout
  anywhere in the document. The sensor acts on byte `[0]` alone; RadiANT's
  displays never send it (stopping the pings ends a session as surely).

#### On the air: a Garmin HRM-Pro

Receive-only captures, 2026-12-11, with a Garmin watch leading
(`docs/evidence/device-profiles/rd-hrm-pro-onair-2026-12-11.md`). Where the
strap departs from the document, RadiANT follows the strap on receive:

- The RD channel uses the heart-rate channel's device number **and its
  transmission type** (`0xD1` here, not 1). RadiANT's receivers search with
  transmission type 0 (wildcard); its strap sends 1, as written.
- The strap **moves its RD channel** between the four frequencies during a
  session, and HR page 4 can be **absent for minutes** while a watch leads
  (it reappeared about every 10 s once the watch left run mode). A display
  that only follows byte `[1]` can wait indefinitely, so RadiANT's passive
  receivers also hunt: step through the four frequencies with the strap's
  device number (`radiant_profile_rd_hunt`).
- Page `0x01`'s session-leader field read 8265, not the `0xFFFF` the
  document gives an HR-RD strap, and page `0x00`'s bidirectional bit read 1.
  Both are decoded and reported as heard; nothing acts on them.

#### The page numbers do not collide with the RadiANT compat pages

Checked rather than assumed, because this document raised it as an open
question before the specification was in hand. Section 3.5 allocates
`0x70`–`0x72` in the **heart rate** page space. This profile uses `0x00`,
`0x01`, `0x10`, `0x20` and `0x4A` in the **running dynamics** page space, whose
reserved ranges are 2–15, 17–31 and 33–63. The two allocations are disjoint
twice over: different device types, and no shared number. No compat client is
attached to this profile.

The strap's **heart-rate** channel is another matter: a Garmin HRM-Pro sends
heart-rate pages `0x71` and `0x72` of its own, which do share numbers with
section 3.5's compat pages (`docs/evidence/device-profiles/rd-hrm-pro-onair-2026-12-11.md`).
How a RadiANT receiver tells them apart is section 3.5's subject, not this
profile's.

#### What RadiANT does with it

- **Sends.** `apps/hrm_ble` is an HR-RD strap with `rd.conf`
  (`CONFIG_HRM_RUNNING_DYNAMICS`): the RD channel opens when a display asks
  with page `0x4A`, on the frequency asked for, and closes on the strap timers,
  page `0x4B`, off-body standby or BLE suppression. The figures come through a
  pull seam (`src/rd_sensor.h`) with a simulator; step length and vertical
  ratio are derived from the leader's page `0x10` speed when the source leaves
  them 0. See `docs/hrm-reference-design.md`.
- **Bridge.** `radiant/src/bridge/radiant_rd_adapter.c` publishes **all eight
  metrics**: cadence on vocabulary type `0x29` and ground contact time on
  `0x27` (section 4 and `docs/radiant-telemetry.md`), the other six on types
  they already had. `apps/dongle_thread` (with
  `CONFIG_ANT_DONGLE_PROFILES_EXTRA`) discovers standalone pods with a
  self-channel row, and follows a paired heart-rate strap to its RD channel on
  one reserved channel (`src/rd_link.c`, `CONFIG_ANT_DONGLE_RD_LINK`). It
  receives only, unless `CONFIG_ANT_DONGLE_RD_REQUEST` makes it an active
  HR-RD display.
- **Host.** `tools/rd_display.py` is the same display on a transparent
  dongle: `--passive`, `--hrrd` (active, needs `--device`), `--pod`.

#### Independent corroboration: the HRM 600's BLE side, and why it does not touch this section

Two community sources reverse-engineer the Garmin HRM 600's data path: a blog post
(`dropbars.be/blog/reverse-engineering-garmin-hrm600-running-dynamics`) and its
companion repository `codeberg.org/samdumont/openrd-ble-running-dynamics`
(an ESP32/NimBLE simulator of the sensor, referencing Gadgetbridge's public
Garmin BLE protocol notes as its own foundation). Recorded here as
`[community, reverse-engineered]` per this project's own provenance-tagging
convention — corroboration, not a source this section's page layout was
written from.

**The transport is a different, proprietary stack, not ANT+ pages carried over
BLE.** The HRM 600 talks to a watch over Bluetooth using Garmin's own
Multi-Link service, GFDI framing, COBS byte-stuffing, and a protobuf payload
exchanged through an `EventSharing` mechanism — four nested layers with no
relationship to an ANT+ data page at all. This settles a question this
document's HR-RD section otherwise left open: whatever a Garmin watch does
over BLE, it is not "the RD pages, GATT-wrapped." The ANT+ side — this
section's own scope — is a separate, simpler, openly-interoperable path; the
blog post's own words are that "over ANT+ a non-Garmin sensor can feed \[RD]
to a Garmin watch today. The lock is specifically the Bluetooth path."

**The physiological scale factors match this section's exactly**, as
recovered independently by the community `openrd` project's black-box
observation of a transport with no ANT+ ancestry (field names as that project
publishes them; see
[ble-running-dynamics-notes.md](evidence/notes/ble-running-dynamics-notes.md)):

| Field (protobuf name) | Scale | Matches this section's |
|---|---|---|
| `vertical_oscillation_1_4ths_mm` | 0.25 mm | §3.13 vertical oscillation, 1/4 mm |
| `stance_time_1_4ths_percent` | 0.25 % | §3.13 stance time, 1/4 % |
| `ground_contact_balance_1_32nds_percent` | 1/32 % | §3.13 ground contact balance, 1/32 % |
| `vertical_ratio_1_32nds_percent` | 1/32 % | §3.13 vertical ratio, 1/32 % |
| `cadence_1_32_strides_per_min` | 1/32 strides/min | §3.13 cadence, 1/32 strides/min |
| `ground_contact_time_ms`, `step_length_mm`, `step_count` | whole units | §3.13, same |

Two independent reverse-engineering efforts against two unrelated transports
recovering the same seven scale factors is strong corroboration that
`radiant_profile_rd.c`'s wire-scale constants are right, without being a second source
for anything this section states about ANT+ specifically — the BLE schema
names its fields differently and carries them through protobuf, not through an
8-byte ANT+ payload, so there is no byte offset or bit-packing fact to import
from it.

**One field this project's ANT+ source does not define at all**: protobuf field
11, `step_speed_loss_data`, is present in the schema but — per the blog post —
"never observed in captures." Not implemented here; recorded so a future reader
does not wonder whether it was missed.

Full protocol notes — UUIDs, envelope framing, the field table, the
twelve-step handshake — are kept separately in
[`docs/evidence/notes/ble-running-dynamics-notes.md`](evidence/notes/ble-running-dynamics-notes.md) rather
than here, because they describe a BLE application that does not exist in
this repository yet; nothing above depends on that document.

### 3.14 Controls, device type `0x10`
**Scoped to the command surface, not the full 64-page document.** Rev 2.0 also
defines a peripheral-enumeration model — pages 1, 2, 5, 7, 8, 17, 20, 70 and 72,
through which one "generic controllable device" announces a set of child
devices — and a text-transfer sub-protocol for now-playing metadata. Neither is
implemented. What is implemented is page `0x10` (Audio/Video Command) and page
`0x49` (Generic Command): a remote sending transport and menu/stopwatch
commands to a controllable master, which is what "control a device over ANT+"
means in the overwhelming majority of real deployments. The channel this
profile opens is unaffected by the scope decision — this implementation
interoperates with any Rev 2.0 controllable device's command pages regardless
of whether that device also implements peripheral enumeration.

**Channel.** Device type `0x10`, RF 57 (2457 MHz), period 8192 (4 Hz),
transmission type ending in nibble 5. A controllable device's periodic
broadcast has no required main-page content beyond common pages 80/81/82 — the
command pages are slave-initiated (`0x49`, acknowledged) or issued by the
master in response to a local event (`0x10`), not a periodic report.

**The sequence number is shared across both page types, not one per type.**
Table 9-1 and table 9-9 each carry a "Sequence #" byte, and the document is
explicit both draw from the SAME counter: an audio command, a generic command,
then another audio command are sequence numbers N, N+1, N+2. A node emitting
both page types owns one counter and both encoders draw from it —
`radiant_profile_controls_send_av()` and `_send_generic()` share
`struct radiant_profile_controls::sequence`, and a node with two independent counters
would silently disagree with the profile the moment it used both page types in
one session.

**Page `0x49`'s command field is 16 bits, despite what the source table's own
length column says.** Table 9-9 lists byte range "6-7" against a length column
reading "1 Byte" — internally inconsistent, since table 9-8's value range is
0..65535 (65535 = "No Command"), which needs both bytes. The byte range and the
value table are treated as authoritative; the length column is recorded here as
a likely transcription artifact of the source document rather than silently
"corrected" without comment.

**"No Command" is a page a sender must be able to emit, not just decode.**
When a generic-command exchange has an odd number of real commands, the
padding packet's command field must be `0xFFFF` and its serial/manufacturer
bytes must equal the PRECEDING packet's — a "No Command" packet must not itself
look like a new command to a receiver differencing sequence numbers, so it also
does not advance the sequence counter. `radiant_profile_controls_encode_generic()`
enforces this: sequence increments on every command except `0xFFFF`.

**What is deliberately not modelled**: audio-device-class support tiers
(table 9-2's "required for audio / optional for video recorder" columns) are a
receiver-conformance policy question, not a wire fact, and are not transcribed.

### 3.15 Tracker (Asset Tracker), device type `0x29`
**Channel.** Device type `0x29`, RF 57 (2457 MHz), period 2048 (16 Hz),
transmission type ending in nibble 5.

**One tracker reports MANY assets, each named by a 5-bit ASSET INDEX — not a
device number.** Pages 1, 2, 16 and 17 all carry it in byte `[1]` bits 0-4
(reserved top 3 bits `0b111`). Indices are assigned sequentially from 0 and are
**never reused or shifted** when an asset is removed: the document's own rule
is that a removed index's pages simply stop being sent, leaving a hole rather
than a renumbering. `struct radiant_profile_tracker` therefore holds 32 independent
asset slots, addressed by index, not one sensor's worth of state.

**Location is split across TWO pages, and the split is not symmetric.** Page 1
(`0x01`) carries distance, bearing, status and latitude's LOW 16 bits; page 2
(`0x02`) carries latitude's HIGH 16 bits **and all 32 bits of longitude**. A
receiver holding only page 1 does not have half a position report — it has a
quarter of one, since it is also missing the entirety of longitude. The
document's transmission pattern (page 1 always immediately followed by page 2
for the same asset) is what makes this safe in practice; this project's decode
API enforces the pairing by taking both pages together rather than exposing two
independent half-decoders a caller could invoke out of order.

**Units are semicircles and bradians, matched pairs of integer mappings chosen
so neither device needs π:**

| Unit | Formula | Range |
|---|---|---|
| Semicircles (lat/lon) | `value = degrees * 2^31 / 180` | signed 32-bit, two's complement |
| Bradians (bearing) | `value = degrees * 256 / 360` | unsigned 8-bit, 0-255 = 0-360° |

Both are stored as the raw wire integer by this module; degree conversion is
the caller's, the same split `radiant_profile_rd.h` draws between wire scale and
physical units.

**The asset situation enum is asset-type-dependent.** Table 7-5 defines five
values for a dog (`Sitting`/`Moving`/`Pointed`/`Treed`/`Unknown`) and states
`0xFF` "Undefined" for a plain Asset Tracker and for every asset type this
document does not separately enumerate. `PROFILE_TRACKER_SITUATION_*` carries
the dog values because they are the document's own worked case; any other
asset type's situation values are not defined here because the document does
not define them either.

**What is deliberately not modelled**: the higher-rate temporary-RF-channel
text exchange the sibling Controls profile's page 20 can trigger is out of
scope for the same reason page 20 itself is out of scope in §3.14 — it belongs
to Controls, not to Tracker, and neither document's temporary-channel mechanism
is implemented here.

### 3.16 Fitness Equipment (FE-C), device type `0x11`

Decoded **and** encoded since `apps/treadmill`; the two halves are separate
translation units and the sub-section below covers the transmit one. The
receive half is `radiant/src/profiles/radiant_profile_fec.c`, surfaced by
`radiant/src/bridge/radiant_power_adapter.c`. `tools/ant_pages.py` mirrors
both halves (its FE-C section, `FEC_DEVICE_TYPE` and the `PAGE_FEC_*` pages),
so the three-copy vocabulary rule applies to `0x11`. `tools/test_compat_capture.py`
checks that the copies are byte-identical.

**Channel.** Device type `0x11` (17 decimal), RF 57, period **8192** counts —
exactly 4 Hz, the one rate the profile defines. Note §3's warning about `0x11`
being both this device type and Bicycle Power's Wheel Torque *page* number.

**Why it is here at all.** A smart trainer speaks FE-C, not just Bicycle Power,
and page 16 carries an explicit **equipment state** — a more direct "bike in
use" signal than inferring one from an accumulator.

#### Page `0x10` (16) — General FE Data

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x10` |
| 1 | equipment type bit field | bits 0..4 type (Table 8-8), bits 5..7 "do not interpret" |
| 2 | elapsed time | u8 accumulator, 0.25 s, rolls at 64 s |
| 3 | distance traveled | u8 accumulator, 1 m, rolls at 256 m — **no invalid value** |
| 4..5 | instantaneous speed | u16 LE, 0.001 m/s, `0xFFFF` invalid |
| 6 | instantaneous heart rate | bpm, `0xFF` invalid |
| 7 | bits 0..3 capabilities (Table 8-9), bits 4..7 FE state (Table 8-10) |

Every FE type must send this page (§8.5.2), so a treadmill or rower still yields
elapsed time, distance, speed, heart rate and state through it. Pages 19–24, the
per-equipment-type pages, are not decoded.

#### Page `0x19` (25) — Specific Trainer Data

| Byte | Field | Encoding |
|---|---|---|
| 0 | page number | `0x19` |
| 1 | update event count | u8 accumulator |
| 2 | instantaneous cadence | rpm, `0xFF` invalid |
| 3..4 | accumulated power | u16 LE accumulator, 1 W, wraps at 65536 |
| 5 + 6 bits 0..3 | instantaneous power | 12 bits LE, 1 W, `0xFFF` invalid |
| 6 bits 4..7 | trainer status bit field | Table 8-27 |
| 7 bits 0..3 | flags bit field | Table 8-28 |
| 7 bits 4..7 | FE state bit field | Table 8-10 |

**The accumulated-power field starts at byte 3, one earlier than Bicycle Power
page `0x10`'s, which puts it at bytes 4..5.** Two profiles, two offsets, the
same quantity in the same units.

Page 26 (`0x1A`) Specific Trainer *Torque* Data is deliberately absent: power
must be computed from it, every trainer that sends it also sends `0x19`, and a
second differently-scaled route to the same watts is a second thing to get
wrong.

#### Four traps in these two pages

1. **The FE state field is a nibble inside a nibble.** Both tables give byte 7
   as "FE State Bit Field, 4 Bits (4:7)", and Table 8-10 then numbers the bits
   *within* that nibble: bits 0–2 are the state, bit 3 is the lap toggle. So the
   state is `(byte7 >> 4) & 0x07` and the lap toggle is bit 7 of byte 7.
   `(byte7 >> 4) & 0x0F` folds the toggle into the state and turns `IN_USE` (3)
   into 11 on every other lap. States: 1 asleep, 2 ready, 3 in use, 4 finished;
   0 and 5–7 are reserved and are passed through rather than remapped, because
   "reserved" here means a future state and not an error.
2. **`0xFFF` instantaneous power invalidates the accumulator too.** Table 8-25
   says so in as many words. This is the only sentinel in this project where one
   field's invalid value condemns a *different* field, and a receiver honouring
   only the instantaneous half keeps integrating a frozen accumulator.
3. **Distance has no invalid value — it has an enable bit.** §8.5.2.3 states
   this outright: all 256 values of byte 3 are legal distances, and whether byte
   3 means anything is capabilities bit 2. The general rule (§8.5.2.6.1) is that
   *accumulating* optional fields are gated by capabilities bits while
   *instantaneous* ones carry an all-ones sentinel. Reaching for a sentinel on
   distance reads 255 m as "absent". This is the opposite convention from
   §3.11's, and it is the profile's, not an error.
4. **Speed may be a lie, on purpose.** Capabilities bit 3 (§8.5.2.6.2, §6.4.2)
   says bytes 4..5 are *virtual* speed — what the rider would have been doing
   had the trainer been able to apply negative resistance. Not an error, not
   invalid, simply not a measurement of anything physical, so it is reported as
   a flag and the consumer decides.

**Elapsed time is session time, not wall time.** §8.5.2.2: the accumulator
"shall only increment when the fitness equipment is in the `IN_USE` state", so
differencing it across a pause understates the interval by the pause. Correct
for a workout timer, wrong as a basis for integrating power over time — which is
why `radiant_power_adapter.c` integrates against the bridge's own `t_us`
instead.

#### The transmit half, and the treadmill pages — `radiant/src/profiles/radiant_profile_fec_tx.c`

`apps/treadmill` makes this project fitness equipment as well as a receiver.
The encoder is a **second translation unit**, deliberately not an extension of
`radiant_profile_fec.c`: a receiver links the decoder and a treadmill links the
encoder, which is the same split `radiant_profile_power_decode.c` makes against
`radiant_profile_power.c`, and the linker is what enforces it.

| Page | Name | What it carries |
|---|---|---|
| `0x11` (17) | General Settings | Cycle length (stride length, 0.01 m); **incline, sint16 LE, 0.01 %, invalid `0x7FFF`**; resistance level |
| `0x12` (18) | General FE Metabolic | METs (0.01), caloric burn rate (0.1 kcal/h), accumulated calories. Optional |
| `0x13` (19) | Specific Treadmill Data | Cadence in **strides**/min; negative and positive vertical distance, both unsigned accumulators in 0.1 m |
| `0x36` (54) | FE Capabilities | Maximum resistance; **byte 7 bit 2 = Simulation mode** |
| `0x47` (71) | Command Status | Last command id, sequence, status, and a **four-byte echo of the command's own bytes 4–7** |
| `0x30`–`0x33` (48–51) | Basic Resistance, Target Power, Wind Resistance, **Track Resistance** | Decoded. They arrive as acknowledged data from a controller |
| `0x37` (55) | User Configuration | Decoded, user weight only |
| `0x46` (70) | Request Data Page | Decoded; drives on-request delivery of 54, 71, 80 and 81 |

**Track Resistance is the incline command, and the specification says so.**
§8.8.4.1 (p.58) tells equipment that can set its incline directly to apply the
grade parameter as an incline, and tells equipment that cannot (such as
controllable trainers) to turn the grade into gravitational resistance
instead. Page 51 is written treadmill-first and the
trainer reading is the fallback, so **no spec extension and no RadiANT-private
incline page is needed** — see
[ADR 0017](decisions.md#adr-0017).

**A capability bit and its command page move together.** Page 54's simulation
bit (and FTMS's matching feature bits on the BLE side) is derived from the
entry points the product driver supplies. A machine with a fixed deck clears
the bit and answers page 51 with a well-formed command status refusing it,
rather than advertising control it cannot do; a controller that sees the bit
set but gets no effect from page 51 reports the machine as broken. FE-C page 51
grade and FTMS incline set one state member through one tested conversion, and
page 71 reads the result back.

**Grade and incline are the same quantity with different encodings, different
ranges and different sentinels.** This is the trap of the transmit half:

| | Page 51 grade | Page 17 incline |
|---|---|---|
| Type | **unsigned** u16, biased | **two's complement** sint16 |
| Scale | `Grade% = raw × 0.01 − 200.00` | 0.01 % directly |
| Zero | `0x4E20` (20000) | `0x0000` |
| Range | ±200.00 % | ±100.00 % (§10.1.2.1) |
| Invalid | `0xFFFF` → *assume flat* | `0x7FFF` → *cannot report* |

`0xFFFF` read as an incline is −0.01 %, and `0x7FFF` read as a grade is
+127.11 %. Each is a legal-looking reading of the other's sentinel, and neither
produces an error anywhere.

**The interleave is a spec requirement, and it is not the 119/120/121 cadence
`radiant_profile_sched.c` implements.** §10.1 (p.68): page 16 twice consecutively every
4 messages *or* once every 5th; the equipment-specific page (19 for a
treadmill) at least once every 5; pages 17 and 18 at least once every 20;
common 80 and 81 as **two consecutive** background pages every **66**. 66 is not
121 and the engine's placement is hard-coded, so FE-C leaves `common_80`/
`common_81` NULL and claims those two slots through the client seam instead.
`radiant/tests/src/test_profile_fec_tx.c` measures the worst gap of each rule
over 264 messages rather than trusting the schedule to be right by
construction.

**Certification, recorded because it is a process fact and not a wire fact.**
§10.1.3.1 (p.69) says *"At this time, only trainer fitness equipment types may
support the controllable fitness equipment use case."* The certification
programme closed on 2025-06-30 and this project does not certify, so the note
constrains nothing technically. It is written down in ADR 0017 so a future
reader finds it rather than rediscovering it.

**Still out of scope:** calibration pages `0x01`/`0x02`, the torque page `0x1A`,
and the equipment-specific pages for the other machine types (20–24).

### 3.17 Stride-Based Speed and Distance (SDM), device type `0x7C`

Implemented (encode) in `radiant/src/profiles/radiant_profile_sdm.c`, mirrored in
`tools/ant_pages.py`.

**Why a treadmill emits this beside FE-C.** FE-C is what a control-capable head
unit pairs with; SDM is what everything that only knows foot pods pairs with,
which includes Zwift Run and most watches. Two device types, two periods, no
shared page space — so `apps/treadmill` runs two independent masters rather
than one channel with a wider page set.

**Channel.** Device type `0x7C` (124), transmission type 5, RF 57, period
**8134** (~4.03 Hz).

| Page | Name | Encoding |
|---|---|---|
| `0x01` (1) | Default Data | `[1]` time 1/200 s, `[2]` time s, `[3]` distance m, `[4]` distance 1/16 m **high nibble** + speed m/s **low nibble**, `[5]` speed 1/256 m/s, `[6]` **stride count**, `[7]` update latency 1/32 s |
| `0x02` (2) | Base | `[3]` cadence strides/min, `[4]` cadence 1/16 high + speed integer low, `[5]` speed 1/256, `[7]` status. `[1]`, `[2]`, `[6]` reserved **`0x00`** |
| `0x03` (3) | Calories | Page 2's template with accumulated kcal in `[6]` |
| `0x10` (16 dec) | Distance and Strides Summary | `[1..3]` strides, 24-bit LE; `[4..7]` distance, 32-bit LE, 1/256 m. Request-only |
| `0x16` (22 dec) | Capabilities | `[1]` flag bits for time / distance / speed / latency / cadence / calories. **Required on request** |

**Four things here are the opposite of every other profile in this document.**

1. **The period is 8134**, not 8070 and not 8192. A wrong channel period does
   not fail loudly — the channel simply never opens, and nothing on either side
   names the period as the reason.
2. **There is no `0xFF` invalid convention.** An unused field is `0x00` and
   validity is out of band, in page 22's capability bits. `0xFF` in a cadence
   byte is a real 255 strides/min. This is the reverse of §3.16's FE-C rule and
   of §3.11's, and it is the profile's, not an error.
3. **"Page 16" is `0x10` and "page 22" is `0x16`** — the same two digits. The
   document names pages in decimal and the wire carries hex, so the summary
   page and the capabilities page swap places for anybody who reads one number
   in the other base.
4. **Strides are not steps.** One stride is two footfalls, so a runner at 170
   steps per minute is at 85 strides per minute here. FE-C page 19 also counts
   strides; **BLE RSC counts steps** and every real client expects steps there.
   One conversion, one direction, one helper —
   `radiant_ble_rscs_cadence_from_strides16()` in `<radiant/radiant_ble_rscs.h>` — or exactly one
   of the three outputs this project emits will be wrong by a factor of two.

**Page 1's time: a deliberate deviation in `radiant_sensor_rsc`.** The profile
says the time "starts when the SDM is powered on". The running publisher
(`<radiant/radiant_sensor_rsc.h>`, the foot-pod path) feeds page 1 with
**moving time** instead: it advances only while the reading is fresh and the
speed is above 0. A receiver can see this: elapsed time from such a pod stops
while the runner stands still and drifts from the receiver's own clock.
`apps/treadmill` does not use the publisher; it sends its own session time
(in-use time, `treadmill_state.elapsed_ms`).

**The interleave** is `1, 1, X, X` repeating for 64 messages, then pages 80 and
81 twice consecutively: a 66-message cycle, where X alternates between page 2
and page 3 group by group. As with FE-C, 66 is not 121, so the common pair
rides `radiant_profile_sched.c`'s client seam rather than its built-in cadence.

**Status byte** (`[7]` of pages 2 and 3): bits 7..6 location, 5..4 battery,
3..2 health, 1..0 use state. A treadmill reports location **Other** — it is not
on anybody's shoe — and battery **New**, because it is on mains.

### 3.18 Bike Radar, device type `0x28`

**Source rule for this profile.** The ANT+ Bike Radar
Rev 2.1 document (D00001665, deprecated "as is") gives full coverage; on-air
captures of three Garmin units are the authority wherever they reach. Where the
two disagree, the **decoders accept both**, the **master/simulator emits what
the units emit** (if the spec allows it), and the row below cites both. This
overrides §"follow the spec by default" for this profile only. Provenance tags
used in this section:

- `[on-air: <capture>]` — seen on air in `archive/captures/radio/2026-11-25-varia-<capture>.antcap`.
- `spec-only, not seen on air` — implemented from the document; no unit was seen doing it.
- `[spec §x] vs [on-air: id]` — a divergence; both forms handled as above.

**SAFETY.** Telemetry, not a certified radar display. Nothing in this tree is
fit to warn a rider of traffic.

**The units.** Device numbers are each unit's serial number's low 16 bits, and
the transmission type's high nibble is serial bits 16–19 (the 20-bit extended
device number) `[on-air: c1]`. Model number → model is inferred from release
order and should be confirmed against the labels.

| Device # | ttype | Model # (p80) | HW | SW main/supp (p81) | Serial (p81) | Inferred model |
|---|---|---|---|---|---|---|
| 27467 | `0x85` | 2954 | `0x33` | `0x25` / `0x00` | `0xC5386B4B` | Varia RTL510 |
| 59429 | `0xF5` | 3592 | `0x42` | `0x21` / `0x28` | `0xCD0FE825` | Varia RTL515 |
| 25738 | `0x75` | 4684 | `0x42` | `0x43` / `0x00` | `0xD8F7648A` | RearVue 820 |

Every unit also opens a Bike Lights `0x23` channel on the same device number and
transmission type (§3.21), 12.5 ms (~410 counts) from the radar's
slot: radar after light on the RTL510/515, before it on the RearVue `[on-air: c2]`.
All three set the light's page 1 byte 2 bit 1, "Bike Radar Supported" (Bike
Lights Rev 2.0 §7.4.2; byte 2 = `0x2A`: radar supported, taillight, battery
new/full) `[on-air: c1, c2]`. That bit is the Bike Lights profile's only radar
content: it does not name device type `0x28` or say how a combined unit exposes
its radar channel. Bike Radar Rev 2.1 §7.1 adds only two certification test
numbers for combined units (`MD_RDR_LGT_001`, `_003`) without saying what they
test. A display can treat the bit as a hint to look for a `0x28` channel on the
same device number.

**Channel.** Master, device type `0x28`, RF 57, period **4084** (~8.02 Hz;
measured 4083.9–4084.4 on all three `[on-air: c1, c2]`), transmission type low
nibble 5. A display opens a bidirectional slave.

**Pages.**

| Page | Direction | Layout |
|---|---|---|
| 48 `0x30` Radar Targets A | radar → display | targets 1–4: `[1]` threat 2 bits each, `[2]` side 2 bits each, `[3..5]` range 6 bits each (24-bit LE, 3.125 m steps, 0–196.875 m), `[6]`/`[7]` closing speed 4 bits each (low nibble first, 3.04 m/s steps) |
| 49 `0x31` Radar Targets B | radar → display | targets 5–8, same layout |
| 1 Device Status | radar → display | `[1]` bits 0–1 state (0 broadcasting, 1 shutdown requested, 2 shutdown aborted, 3 shutdown forced), bits 2–7 reserved; `[2..6]` `0xFF`; `[7]` bit 0 **inverted** clear-targets (0 = clear), bits 1–7 reserved `0x7F` |
| 2 Device Command | display → radar, acked | `[1]` bits 0–1: 0 abort shutdown, 1 shutdown; bits 2–7 reserved; `[2..7]` `0xFF` |
| 87 `0x57` Error | radar → display | `[2]` bits 0–3 component (0xF system), bits 6–7 level (1 warning, 2 critical); `[3]` profile code (0 saturated, 1 unit skew); `[4..7]` manufacturer code |
| 70 `0x46` Request | display → radar, acked | common page; the radar answers 80/81/82 (and, on two units, 1) |
| 80/81/82 | radar → display | common pages; background |

**Threat 0 is "no target"**: a display must not decode its side, range or
speed, and a radar must send them as 0. Targets are **not guaranteed sorted**
(Rev 2.1); `radiant_radar_adapter.c` computes the nearest itself.

**Findings: spec requirement → what the units did.**

| Spec | On air | Handling |
|---|---|---|
| §5.2 period 4084, ttype `x5` | 4084.0, ttype `0x75/0x85/0xF5` `[on-air: c1]` | as specified |
| §6.3.5 page 48 ≥ 6/8, background ≥ 1 in 260, recommended 1 in 65 | page 48 continuously, **one background page every 65 slots**, rotating 80 → 81 → 82 `[on-air: c1, c2]`; the RTL510/515 add an extra page 82 at irregular points | master: 1 in 65, 80/81/82 (`RADIANT_PROFILE_RADAR_DEFAULT_BACKGROUND_EVERY`) |
| §6.3.1 "no other state": page 1 with clear-targets as main page | idle units send **page 48 with zero targets**, not page 1 `[on-air: c2]`; the RTL515 did send page 1 (state 0, clear) as its only main page for ~10 s, twice, after its light was switched off by button `[on-air: c7]` | decoders accept both; master: page 48 when idle, page 1 when `detecting = false` |
| §6.7 page 1 byte 1 reserved bits `0x3F`, "legacy" `0x00` | RTL515 and RearVue: `0x3F` (`01fe…`); **RTL510: `0x00`** (`0102ffffffffffff`) — `[spec §6.7] vs [on-air: c5a]` | decoder accepts both and reports `legacy_reserved`; master sends `0x3F` unless `legacy_status` |
| §6.8 page 2 reserved bits "set to 0x1F" (a 6-bit field) | the Edge sends **`0x3F`**: `02fdffffffffffff` / `02fcffffffffffff` — `[spec §6.8] vs [on-air: c2, c3]` | encoder sends `0x3F` (`RADIANT_PROFILE_RADAR_CMD_RESERVED`); decoder ignores the bits |
| §6.3.3/6.3.4 Shutdown: power off (state 1/3) **or** stay on (Rev 2.1, aborted pattern ≥ 10 s, page 1 at 1/8–4/8) | **all three stay on**: ~1.52 s after the command, page 1 state 2 alternating with page 48 (**4/8**) for **10.0 s**, then normal; no unit ever sent state 1 `[on-air: c5a, c5b, c2, c3]` | master default = stay on, 12-message delay, status every other message, 81 messages; `power_off_on_command` selects the spec's other option (spec-only, not seen on air) |
| §6.3.4 Abort Shutdown during Shutdown Requested | never reachable: no unit enters state 1 `[on-air: c5a]` | implemented, spec-only, not seen on air |
| Shutdown Forced (state 3) | not seen | spec-only, not seen on air |
| §6.5 threat 1/2, side, range, speed | walkers: threat 1 only, side 0 only, range codes 0–4 (≤ 12.5 m), speed codes 0–1 `[on-air: c3]` | threat 2 and sides 1/2: spec-only, not seen on air (sim covers them; gate 4 showed them on an Edge) |
| Rev 2.1 targets not necessarily sorted | every two-target frame sorted nearest-first, slots packed from 1 (73 frames) `[on-air: c3]` | adapter does not rely on it |
| §6.6 page 49 (> 4 targets) | not seen (walking cannot produce 5 targets) | spec-only, not seen on air; sim "traffic" scenario |
| §6.10.4 page 87 error | not seen | spec-only, not seen on air; sim "error" scenario |
| §6.11.1 page 70: answer 80/81/82; some radars ignore the acked flag | answered with exactly the requested count in consecutive slots ~0.3 s later; **ack-reply bit ignored** (broadcast replies); page 48 / `0x55` requests: no answer; page 1 requests: RearVue and RTL515 answer, **RTL510 does not**; count byte `0x00`: **5 copies** `[on-air: c4]` | master: answers 80/81/82/1, broadcast only |
| §6.3.3–6.3.6 page 48 ≥ 4/8 while page 1 is interleaved | in the 10 s aborted pattern every unit still drops a background page into a page-48 slot about once in 65 (`…1.12.1…`), briefly 3/8 `[on-air: c5a, c5b]` | master does the same (background counter keeps running) |
| §6.11.1 page 70 count byte `0x00` ("invalid") | **5 copies** from every unit `[on-air: c4]` | master: 5 copies (`RADIANT_PROFILE_RADAR_REQ_COUNT0_COPIES`) |
| §6.10.3 low-battery shutdown: interleave page 82 before powering off (recommended) | not seen | not implemented: `begin_shutdown(forced)` runs the plain status pattern |
| ACK of an acked message | the radar's ACK control byte is **`0xF3`** (Spike B's `0xF2` with bit 0 set), payload `22 03 03 00…`, +1562 µs `[on-air: ackbug-sniff]` | radiant now accepts bit 0 on receive (see below) |

**Display-side rules the adapter applies** (spec §6.4, §6.7, §7):

- unavailable from connection until the first page 48/49, and 2 s after the
  last one, timed by `radiant_radar_adapter_tick()`, not by received frames
  (§6.4.1);
- page 87 clears regardless of its content (§6.4.2); page 1 with the
  clear-targets bit at 0 clears (§6.7.2);
- page 1 state 1 or 3 clears **and latches**: in the shutdown pattern page 1
  alternates with page 48 (§6.3.3), and without the latch each page 48 would
  flip AVAILABLE back at 8 Hz. The latch releases on page 1 with state 0 or 2,
  or after 2 s with no page 1. Spec-only, not seen on air (no unit sends
  state 1);
- targets 5–8 are dropped when no page 49 has arrived for 750 ms: page 48
  keeps arriving every 125 ms after a radar drops back to four targets, so
  only page 49's own absence can be the signal (§6.3.6);
- threat 0 is never decoded further (§6.5.1); the nearest target is computed,
  not assumed (Rev 2.1: not sorted);
- acknowledged data from a radar is decoded like broadcast (§7 item 2;
  `apps/dongle_thread` admits `0x4F` for radar bindings only); burst data
  is ignored (§7 item 3).

**What a Garmin display does** `[on-air: c2, c3]` (heard because RadiANT's Rx
scan mode reports a slave's acked frames — see TODO): page 70 requests for 80,
2, `0xF3`, 9, 81 on the light channel; Bike Lights Connect (page 33) making the
RearVue the main light (shared channel `0x24` opens) and the RTL515 secondary;
Light Settings (page 34) mode 4; on power-off, Light Settings "off" to all and a
radar **Shutdown** (`02fd…`). Two minutes after the display goes silent the main
light reverts to unconnected **and its radar channel stops**; the secondary
follows 30 s later — the Bike Lights 2-minute controller timeout, not the
Shutdown command, is what powers the radars down `[on-air: c2, c3]`.

**Control byte on receive.** A Garmin radar acknowledges with control byte
`0xF3`, and a legacy HR strap (#11625) broadcasts `0x08`; neither has bits
2:0 = `010`. Receive checks only that bit 2 is clear
(`radiant_ctrl_low_ok_rx()`, `RADIANT_CTRL_RX_LOW_MASK`), and transmit sends
`010`. Acked transfers to all three radar units complete
`[on-air: ackfix-final]`, and the strap's `0x08` frames pass the check
(`archive/captures/radio/2026-11-25-legacy-hrm-sniff.log`). How the radar
exposed the old check is in
[the evidence](evidence/device-profiles/not-pursued.md#section-318-the-acked-transfer-defect).

**Code.** `radiant/include/radiant/radiant_profile_radar.h`,
`radiant/src/profiles/radiant_profile_radar.c` (codecs and master),
`radiant/src/bridge/radiant_radar_adapter.c` (nearest target, threat, the 2 s
time-based target timeout), `tools/ant_pages.py` `RDR_*` and `RadarMaster`,
`tools/ant_sim.py --profile radar --radar-scenario car|fast|traffic|error|shutdown|idle`,
golden vectors `tools/vectors/varia-radar-onair.antcap`. Gate 4: a Garmin Edge
pairs with the simulated radar and shows approaching vehicles.

---

### 3.19 Weight Scale, device type `0x77`

[The scale profile](../radiant/src/profiles/radiant_profile_scale.c) runs as a
bidirectional master on RF 57 with period 8192 (4 Hz). The transmission type
has low nibble 5. The page number occupies all of byte 0.

It has not been compared with a real scale: a Garmin Index S2
[was not heard on ANT](evidence/index-s2-scale-20261230.md).

| Page | Contents and behavior |
|---|---|
| `0x01` | Body weight. Bytes 1–2 are the user profile ID, byte 3 is the capability field, bytes 4–5 are `FF FF`, and bytes 6–7 are the weight in centi-kg. Multibyte values are little-endian. `FFFE` means computing, `FFFF` means measurement failed. |
| `0x02` | Legacy body composition. Bytes 1–2 identify the profile, byte 3 is `FF`, and bytes 4–7 carry hydration and body fat in hundredths of a percent. |
| `0x03` | Legacy metabolic information. Bytes 1–2 identify the profile, byte 3 is `FF`, and bytes 4–7 carry active and basal metabolic rates in quarter kcal. |
| `0x04` | Legacy body composition. Bytes 1–2 identify the profile, bytes 3–4 are `FF FF`, bytes 5–6 carry muscle mass in centi-kg, and byte 7 carries bone mass in tenths of a kg. |
| `0x3A` | User profile exchange. Bytes 1–2 are the profile ID, byte 3 is the capability field, byte 4 is `FF`, byte 5 is gender in bit 7 and age in bits 0–6, byte 6 is height in cm, and byte 7 is the activity and athlete field. The relay sends `3A FF FF 80 FF 00 00 00` to request a weight-only exchange. |
| `0x46` | The scale ignores common page 70 requests. Page 1 advertises ANT-FS as disabled in capability bit 2. |
| `0x50`, `0x51` | Common manufacturer and product pages, alternating. |
| `0xF6` | Optional signed weigh-in transport, described in [section 12.3.15 of the provenance specification](radiant-provenance-spec.md#12315-weight-scale-0x77-carriage). |

The schedule follows the profile's section 6.3, counted in messages on the
air, including provenance `0xF6` frames: page 1 at least every fourth
message, and a common page at least once in every 21, alternating 80 and 81.
While a display's valid user profile is in use, page 1 carries its profile
ID and pages 2–4 rotate in every fourth message; they remain display data.
A completed reading keeps broadcasting after the rider steps off (section
3.3). The signed statement carries the scale reading,
timing, and settings described in [section 12](radiant-provenance-spec.md#1215-the-manifest-and-the-measurement-settings-record).

---

### 3.20 Shifting, device type `0x22`

Source: ANT+ Device Profile - Shifting Rev 2 (May 2024, API level 1), plus the
Shifting 2 certification test instructions (Leader Rev 4, Follower Rev 3).
The shifting system is the **leader** (bi-directional master), the display the
**follower**: RF 57, period 8192 (4 Hz), transmission type low nibble 5. The
leader sends broadcast only.

**No bridge and no dongle search row, by owner decision (2026-12-11):** gear
state has no Matter or MQTT use. The library has the codecs and a leader; a
display decodes with the codecs.

**This profile reports and cannot command.** Nothing in it asks for a gear
change. Shifting a derailleur from a lever is the draft Gear Changer kind
([radiant-shifting.md](radiant-shifting.md)), which may run this leader
beside it so existing head units still show gears.

| Page | Contents | API level |
|---|---|---|
| `0x01` | Shift System Status. Byte 1 shift event count (advances only when a byte 3-7 field changes); byte 2 bits 0-3 the trim sequence (`0xF` when page 4 is not requestable), bits 4-7 reserved `0xF`; byte 3 current gear rear (bits 0-4, 31 unknown) and front (bits 5-7, 7 unknown); byte 4 the gear totals (0 unknown); bytes 5-6 invalid inboard/outboard shift counts, rear then front; byte 7 shift failure counts. Every count is a nibble that rolls over. A known gear is always below a known total. | 0 |
| `0x02` | Events. Byte 1 event count, bytes 2-6 the five most recent events (newest first): id in bits 0-3, type in bits 4-5 (single, double, long press, system), bits 6-7 reserved 0. Ids 1-8 are function sets; id 15 with type System is "configuration changed"; other non-zero combinations are reserved and ignored. | 1 |
| `0x03` | Function Set Configuration: one nibble per function set (1 = byte 1 low nibble ... 8 = byte 4 high nibble). Bit 0 unused, bits 1-3 single/double/long press enabled. Bytes 5-7 reserved 0. | 1 |
| `0x04` | Trim Index. Byte 1 the trim sequence (in step with page 1), bytes 2-3 the outboard-most index rear/front, bytes 4-5 the current index rear/front. | 1 |
| `0x05` | API Level. Byte 1 type (0 leader, 1 follower), bytes 2-5 the level, little endian; bytes 6-7 `FF FF`. Answered to page 70 only when descriptor 1 is 0. | 1 |
| `0x46` | Common page 70. Count 1-127; the reply-with-ack bit is ignored and replies are broadcast. Count 0 is not a permitted value and is ignored. Descriptor 1 picks the component for 78/79/82. | 0 |
| `0x4E`, `0x4F` | Common pages 78 and 79, multi-component manufacturer and product information. Used instead of 80/81. Byte 2 (78) or byte 1 (79): component count in bits 0-3, component identifier in bits 4-7. | 0 |
| `0x52` | Common page 82 for the component with the lowest battery; others on request. | 0 |

**What the leader sends.** `radiant_profile_shift` is built on
`radiant_profile_sched` with a one-page rotation:

- Page 1 fills the data slots. After a status change it goes out in the next two slots.
- At API level 1, page 2 takes every fourth data slot (about 1 Hz) and two slots after each event. Page 5 takes one data slot in 60 (every 15 s).
- Pages 3 and 4 are on change only, four copies each. A function-set change also records a System "configuration changed" event, which is what tells a follower to request page 3 again (Table 6).
- Pages 78 and 79 take messages 119 and 120 of the 121-message cycle, one component per cycle in turn. Each component's pair therefore repeats every `30 s x n` components. Section 9.3 asks for about 65 s and allows faster with several components.
- Page 82 goes out once in 240 data slots (about 60 s).
- Page 70 replies interrupt every slot except 119 and 120.

A level-0 leader has no pages 2-5 and does not answer a page 5 request, which
is how a follower detects level 0 (8.8.1).

**Findings.** The AXS capture sitting is still to be done (owner bench, see
the plan's Phase 1 bench list). Until then every row above is spec-only.

| Item | Spec | Seen on air | Handling |
|---|---|---|---|
| API level of a SRAM AXS groupset | level 0 or 1 | not yet captured | both decode |

**Code.** `radiant/include/radiant/radiant_profile_shift.h`,
`radiant/src/profiles/radiant_profile_shift.c` (codecs and leader), pages 78/79
in `radiant_profile_common.c`, `tools/ant_pages.py` `SHF_*` and
`ShiftingLeader`, `tools/ant_sim.py --profile shifting --shift-scenario
shift-sweep|front|events|trim` (a recorded groupset plays back through
`--profile replay`). Tests: `radiant/tests/src/test_profile_shift.c`, whose
`cert_` cases are the wire-level steps of the certification instructions, and
`TestShiftingPages` / `TestShiftingLeader` in `tools/test_ant_pages.py`.

### 3.21 Bike Lights, device types `0x23` and `0x24`

Source: ANT+ Device Profile - Bike Lights Rev 2.0 (D00001621, deprecated, used
"as is"), sections 5-8, cross-checked on air against three Garmin units
(Varia RTL510 #27467, RTL515 #59429, RearVue 820 #25738) and a Garmin Edge as
the controller: `tools/vectors/varia-light-onair.antcap` and the 2026-11-25
c2/c3/c7 sessions (about 80 000 light frames).

Two channels, both RF 57 at 4084 counts (~8.02 Hz):

- `0x23`, each light's own **broadcast** channel, transmission type low nibble 5. Every light opens it; it carries the light's state, and a main light also relays its secondaries' pages on it.
- `0x24`, the **shared** channel a main light opens for its secondaries once a controller has formed a network: shared bidirectional master, a 1-byte shared address, transmission type low nibble 6. On it **bytes 0 and 1 swap**: byte 0 is the light index (the shared address), byte 1 the page number. The codecs work on the broadcast layout; `radiant_profile_light_to_shared()` / `_from_shared()` convert.

| Page | Contents |
|---|---|
| `0x01` | Light State. Byte 1 light index (0 unconnected, 1 main, 2-63 secondary); byte 2 bit 1 bike radar supported, bits 2-4 light type, bits 5-7 battery level; byte 3 bits 0-2 sub-light count; byte 4 the sequence number of the last page 34 received (or controller id of the last page 32/33), `0xFF` none; byte 5 beam focus %; byte 6 bit 1 high beam, bits 2-7 mode (0 off, 1-14 standard, 48-63 custom); byte 7 intensity %, `0xFD` brake, `0xFE` auto, `0xFF` invalid |
| `0x02` | Light Capabilities: auto-intensity and beam support, mode count, battery capacity (200 mAh), secondary count, focus/intensity capability, standard-modes bit field (modes 1-14), sync brake, supported light types |
| `0x03`, `0x04`, `0x06` | Sub-light state (two per page, A and A+1), capabilities, and custom-mode support |
| `0x05` | Mode Description, on request: pattern (steady, random, defined), segment time (10 ms), duration, colour, twelve 2-bit segments |
| `0x10`, `0x11` | Connected lights' manufacturer and product information, with a light index; used on the shared channel instead of common 80/81 |
| `0x12` | Main light's channel ID (broadcast only, no light index) |
| `0x13` | Supplementary info: battery % |
| `0x20`-`0x23` | Commands: Disconnect, Connect, Light Settings, Channel Period Decimation |
| `0x46` | Common page 70; byte 1 is the light index, descriptor 1 the sub-light or mode number |

**What the library does.** `radiant_profile_light` has encode and decode for
every page above. `radiant_light_adapter` publishes a light's broadcast channel
onto the sample bus: on/off (mode != 0; bit 1 is high/low beam, not on/off),
mode, intensity, light type, battery, connected and light index, plus an
"available" flag. The dongle discovers `0x23` behind
`CONFIG_ANT_DONGLE_BIKE_LIGHTS` (default n until the live gate passes, like
the radar). Commanding a light is a second option,
`CONFIG_ANT_DONGLE_BIKE_LIGHT_CONTROL` (default n, see "The controller side"
below). In a Matter image a light can also be an On/Off Light endpoint,
`CONFIG_RADIANT_MATTER_BIKE_LIGHT` (experimental, default n,
[radiant-bridge.md §8.3c](radiant-bridge.md)).

**The light's own state.** A main light broadcasts its own page 1 under index 1
**and relays each secondary's page 1** (index 2-63) on the same channel, while
a secondary keeps broadcasting its own page 1 under its index. The adapter
takes the lowest index heard as the light itself; a higher index is adopted
only after the current one has been silent for 2 s, which is how a light
joining a network moves from 0 to 1 or 2.

**Liveness.** Bike Lights defines no display timeout. The adapter uses the
radar's 2 s, keyed on **any light page** rather than on page 1. A connected
light's own page 1 was up to 1.37 s apart with no loss at all, so a page-1
timer would flap at this room's loss; the light pages together never left a gap
over 1 s (p99.9 0.62 s).

**Findings.**

| Item | Spec | Seen on air | Handling |
|---|---|---|---|
| Page 1 byte 3 bits 3-7 | reserved, 0 | `0x08` (bit 3 set) on all three units | carried in `byte3_reserved`, never interpreted; a fresh struct encodes 0 |
| Page 2 byte 4, secondary count | Table 7-8: "4 bits", range 4-63 | RearVue `0x57` (23), RTL515/510 `0x47` (7) | decoded as bits 0-5; six bits are needed for the stated range |
| Page 1 byte 4 on the RearVue 820 | last command's sequence number | its own counter (`0x60`-`0x7F`), one more for each press of its button, as on the RTL510 and RTL515; between presses the RTL515 echoes page 34's sequence (`0x81`, `0x83`, `0x84`) | decoded as the field; a controller confirms on the destination light, as 5.4.1 says |
| Page 33 byte 7 from the Edge | main light's transmission type | `0x76` for a `0x75` main light: the **shared** channel's | carried as `main_trans`; it is what a secondary opens its shared slave with |
| Page 9 | pages 7-15 reserved | RearVue 820, on request | decoded as opaque, never interpreted |
| Page 0 on `0x24` | not defined | the RearVue's first frame after opening the shared channel: address 1, all zero | decoded as opaque (its buffer before the first page) |
| Page `0xF3` | manufacturer range | all three units, on request | decoded as opaque |
| Defined pattern ending "off" | 7.8.6.1: not allowed (reads as a shorter pattern) | - | encoders reject an all-off pattern; a caller rotates "H, off" to "off, H" (the Beacon modes of the light master are written that way) |
| Disconnect byte 2 | Table 7-32 "reserved, 0x00"; 7.16.2 "controller id" | - | 7.16.2 followed |
| Power down | - | RearVue 120 s after the Edge's last frame, RTL515 30 s later | recorded for the controller |

**The light side.** `radiant_light_master` is what a bike light's own
firmware runs, in the shape of the radar master: a state machine with no I/O.
The app calls `radiant_light_master_next()` on each `EVENT_TX` of its `0x23`
channel and sends the page it returns. It feeds every page a controller sends
to `radiant_light_master_rx()`, and it opens or closes the `0x24` channel when
`radiant_light_master_action()` says so. That is a single slot: the app reads
it after every call, or a later change replaces an unread one. Forwards to
secondaries are a single slot too; a second command arriving before the first
went out replaces it, as a controller retries an unacknowledged one. It counts time in broadcast messages.

- Unconnected: `1, 2, 80, 81` repeating, as the RearVue sends it (the Varias add a second page 1). Page 1 goes out three times after every change (7.3.2), and page 70 is answered with broadcasts (7.22.3.3: two copies when the request says 0 or "until acknowledged").
- Connect (7.17.1). Index 1 makes the light the main light. With N secondaries it asks for a shared master on its own device number with transmission type `upper nibble | 6`. It polls each secondary with page 70, twice in a row (7.3.3.2), and relays each one's page 1 after its own `1, 2, 80, 81`. Index 2-63 makes it a secondary: it asks for a shared slave to the device and type the Connect names, and answers there under its index. A connected light never changes its index, and ignores `0xFF`. A main light refuses a Connect for more secondaries than it can poll (8). A later Connect with a higher count adds the next indices (5.2.6.1); a lower one is refused. A Connect for one of its secondaries is forwarded to it, acknowledged (7.17.1). One exception to "never changes its index": a Connect for index 2-63 that names a different main light, from the controller that connected this light, moves it into that network (a Garmin Edge sends this, with no Disconnect first, when the main light it remembers comes back; bench 2026-12-17). A main whose secondaries answered sends them its Disconnects first and refuses that Connect, so the controller's next one joins. Another controller's Connect cannot move it. While a main light is still sending its Disconnects, a new Connect is refused.
- Light Settings (7.18): applied to the light itself when the index is its own or 0 and the light type matches. A command for one sub-light is not applied: these lights have none. An intensity adjustment applies only to a light that reports itself intensity-capable, and a timed mode returns to the intensity it interrupted. A main light forwards a command for one secondary acknowledged, and a command for every light as two broadcasts at address 0. A command for every light is then repeated to each secondary whose page 1 on the shared channel still shows a sequence number from before it (5.4 lets these broadcasts be retried; 5.4.1 makes the number the proof): one copy under that light's index before its next polls, four at most, and only within 160 shared messages (20 s) of the command, so a light still searching for the shared channel gets it and one that joins later does not. Markers and new commands go first. From before it are the number the light showed last, the last one the main sent it before the command or since (a brake setting), and the Connect's. The command's own number ends the repeats, and so does any other: it may be a press on the light, which a repeat would undo. So a light that shows a still older number, with two commands lost since, gets no repeat. A press can still be overridden until the main has heard page 1 with it, or when its number happens to be one of those from before. A newer command for that light ends the repeats too. The brake setting is not repeated, as it would come too late to be true. A command for one light is not repeated either: its controller sees that light's page 1 and retries (5.4.1). Page 1 carries the sequence number either way (5.4.1). An unsupported mode ignores the whole command (7.18.9). Beam "off" turns the light off.
- A mode picked on the light itself (`radiant_light_master_set_local_mode()`, a button): this light only, also on a main light. It keeps the network's phase, and page 1 reports it with a sequence number of the light's own, `0x60`-`0x7F`, one more for each press. The profile has the field keep the last command's number (7.4.7) and has no way to report a press. This is what the RTL510, RTL515 and RearVue 820 do (`varia-c7-modes`), and a Garmin Edge in its Auto light mode goes to Individual on it. With the old number kept, the Edge's next Auto change overrode the press after 6 s (bench 2026-12-25). It holds until a controller asks for something else. Repeats are common (the Edge sends each setting again every 2 s, with a new sequence number, until page 1 confirms it), so the light compares what is asked (mode, beam, intensity, auto), not the number or the bytes. A repeat is confirmed and its brake setting obeyed; "off", another mode, or the same mode at another intensity ends the hold, on the light's own channel and on the shared one. **Limit:** choosing on the controller the mode it asked for before the press looks the same as a repeat, and the press holds. In the bench logs a repeat differs from the first frame in its number only (296 commands on five logs, none of them known to be such a choice). Another mode picked first gets through, and then the wanted one does. That holds for off as well: if the controller asked for off last and a press lit the light again, a second off is held, and a lit mode has to be picked before off works. The Edge itself sent "off" to every light just before most of its single-light changes. A Connect from a controller with another ID forgets what was asked, so its first command always counts.
- Disconnect, and the controller timeout (5.2.5: two minutes, 963 messages, with no controller page, page 18 included; 5.5 for the disconnect it causes): a main light sends Disconnect at address 0 four times (7.16.1), then closes the shared channel once the fourth has gone out (the close is asked on the next shared-channel event, not with the fourth: closing with it still in the radio's buffer drops it). A Disconnect for one secondary is forwarded to it, and that secondary is no longer polled or relayed (5.2.6.2). A secondary that misses four poll rounds is no longer relayed until it answers again. A secondary leaves on a Disconnect for itself or for all, or when the app reports the shared channel lost. Page 35 (decimation) is optional and not offered.

**The controller side.** `radiant_light_controller` is what a head unit, a
watch app or the dongle runs to command a light (L2), and, one controller
per light, to form a network of them (L3). It is a state machine with no I/O and a free-running millisecond
clock that may wrap. Using it from an app:

1. Open a bidirectional `0x23` slave to the light (4084 counts, 57). Once it
   tracks, pass the light's channel ID to `radiant_light_ctrl_set_light()`.
2. Feed every page the light sends to `radiant_light_ctrl_rx()`.
3. At least once per channel period, call `radiant_light_ctrl_next()`. When it
   returns 1, send the frame it gives as acknowledged data, then report that
   transfer's `EVENT_TRANSFER_TX_COMPLETED` or `_FAILED` to
   `radiant_light_ctrl_tx_result()`. It hands out one frame at a time.
4. Start a command with `radiant_light_ctrl_connect()`, `_settings()`,
   `_disconnect()` or `_group_sync()` (RadiANT page `0xFA`, confirmed by
   page 1's sequence echo like Light Settings), and hear its result through
   `cfg.done`: ok, failed or lost.

The rules it follows:

- Connect (7.17) makes the light a main light. It carries the light's own
  type back, so it waits for the first page 1 (7.17.6), and the shared
  channel's transmission type in byte 7, as the Edge sends it. It is done when
  page 1 shows index 1 and the controller ID (7.4.7).
- Light Settings (7.18) is done when page 1 echoes its sequence number. The
  number increments per command, skips 255 and skips the value page 1 shows
  now, so an old echo cannot confirm a new command. Settings work without a
  Connect too (5.6).
- Disconnect is sent at index 0 (5.5) and is done when page 1 shows index 0.
- Retries (5.4.1): a failed transfer goes again at once with the same
  sequence number. A delivered command that is not echoed within 2 s goes
  again. After 4 sends, the command fails.
- Keep-alive (5.2.4): while connected and idle, page 18 every 20 s, under the
  spec's 30 s and well inside the light's 2-minute timeout. A failed one is
  retried 2 s later, not at every call.

**A network (L3).** The controller forms one the way the Edge did on air
(decoded from the bench captures):

1. On the main light's channel, `radiant_light_ctrl_connect_main()` with the
   number of secondaries: `21 01 <n> <cid> ...`. A later call with a higher
   number grows the network (5.2.6.1).
2. On each other light's own channel, after the main light confirmed,
   `radiant_light_ctrl_connect_secondary()` with its index (2, 3, ... in
   order, 5.2.3.2) and the main light's channel ID. The Edge sends `0xFF` in
   the count field and the shared transmission type in byte 7:
   `21 02 FF 04 58 8A 64 76`. It is done when that light's own page 1 shows
   the index and the controller ID.
3. Light Settings for one light go to the main light's controller with that
   light's index, as the Edge sent them. The main light forwards them, and
   the page 1 it relays for that index confirms them (5.4.1). Index 0 reaches
   every light and is confirmed by the main light's own page 1.
4. Only the main light's controller sends the keep-alive (5.2.4). A
   secondary's controller has done its job once the light joined. Its channel
   may close (5.2.3.3), or stay open to watch the light's own page 1.

A controller learns its light's role from the Connect it confirmed: index 1
makes it the main's, 2-63 a secondary's. A main's controller treats page 1
under index 0 or 1 as its light's own and 2-63 as relayed. A secondary's
controller treats its index as its own. A controller with no role yet treats
2-63 as its light's own until it hears index 1 on that channel (then the
light is a main and relays), so a light that is already another network's
secondary still has a page 1 to read. Either becomes unconnected when its
light's own page 1 shows index 0. A secondary's controller refuses index 1
and another light's index; a main's refuses to make its light a secondary,
and the reverse.

A light refuses a Connect for fewer secondaries than it has (a network only
grows) or for more than it can poll, and page 1 does not change, so the
controller ID it already shows would confirm the refused Connect. The
controller therefore refuses both itself: it keeps the count of its last
confirmed Connect and reads page 2's count (never relayed, 7.3.3). Before
page 2 is heard the light decides, and the Connect fails.

`radiant_light_net_plan()` decides what to do with the lights a scan found
(5.2.2, 5.2.3.1). All at index 0: form, with the strongest light (by RSSI,
else the first seen) that can poll all the others as the main (page 2's
count, 4 when unknown), the rest as secondaries in order. Some connected and
some not, with one changed in the last 5 s: wait, since another controller
may be forming a network (5.2.2.2). Otherwise join the main light if it is in
the list, or ask a connected light for page 18 to find it (5.2.2.1). The
planner never proposes to recreate a network: that is the user's call alone
(5.2.2). The app sends a Disconnect, then plans again.

In the dongle, `src/light_ctrl.c` runs one controller per bound light (up to
4) on the self-channel thread, in the same split as `rd_link.c`. The RX tap
only copies page 1 and the transfer events, and the polling thread makes
every send. That thread polls every 125 ms while a command or transfer is in
flight and once a second otherwise. Commands arrive on MQTT
(`docs/radiant-bridge.md` §9.1), one at a time. `connect` makes a light a
main light. `join <main uuid>` on another light's topic runs steps 1 and 2:
the main light with one more secondary, then the light as that secondary.
A network cannot shrink (5.2.6.1), so a join whose light never connects
leaves the main light one index ahead. That light's next join fills that
index instead of growing it again, so a retried join costs no capacity.
Another light's join grows the network as before: the first light may have
joined without being heard, and two lights on one index would be worse
than one index left unused per light that failed. A queued command is checked when its turn comes against the
binding uuid it named, and so is a join's main light, so a rebound index
never gets another light's command.
After that, `mode`/`off` on a secondary's topic go through its main light,
and `mode N all`/`off all` on the main light's topic reach every light.
`sync off`/`sync on` (RadiANT page `0xFA`, group sync across riders) go to
the light on its own channel under its own index; on the main light (index
1) they are the whole network's, which the main light carries to its
secondaries. A light without group sync never echoes them: `failed`. A
connected light keeps its controller. A command for a fifth light takes an
idle controller, or is answered `busy`, so no network lapses. Each light
must be bound and pinned to a self channel. Removing one secondary (5.2.6.2)
is not offered: `disconnect` on the main light takes every light. After a
reboot the dongle does not know the roles again. A network it formed then
lapses on the lights' 2-minute timeout, unless commanded again. On the host,
`tools/ant_light_control.py` drives the Python mirror
(`ant_pages.LightController`) over any ANT stick, for the bench probes.
`--device a,b` opens a channel per light and forms a network: the first
light is the main light, and `mode:N@I` goes through it to light index I.

**RadiANT conventions beyond the spec.** These are documented here; there is no ADR.

| Convention | What | Why |
|---|---|---|
| Nominal timing | Standard flash modes always run at fixed segment times: slow flash 500 ms (60 flashes a minute), fast flash 250 ms, turn signals and hazard 500 ms, self-cancelling turn signals for 4 s. Page 5 says so. All but slow flash are Table 5-1's. | The spec gives "~" values. Lights from different makers blink in step only if they agree on the period. Slow flash was Table 5-1's 1000 ms until 2026-12-29: 30 flashes a minute, dark for a whole second. The table fixes the levels (off, then high) and calls only the times an indication, and the UK asks for 60 to 240 equal flashes a minute from a flashing cycle lamp (Road Vehicles Lighting Regulations 1989, as amended). A light on older RadiANT firmware flashes at half the rate beside a new one in this mode. |
| Beacon, mode 63 | 1 s period, 100 ms pulse, off between: page 5 `defined`, 10 ms x 10, segments `0,0,0,0,0,0,0,0,0,H`, the pulse last (7.8.6.1). | Attention without annoyance. 1 Hz is inside the aircraft anti-collision range (40-100 flashes/min) and far below the 3-30 Hz photosensitive band. A pulse is seen at about peak x duration below ~100 ms (Bloch, Blondel-Rey), so 100 ms looks about 33 % as bright as steady, against about 5 % for 10 ms. |
| Beacon + steady, mode 62 | As 63, low between pulses. | For night, and places where a light must stay lit. On a light that dims, the glow is 15 % of full, so a tail light's flash is 6.7 times as bright as its glow (`apps/bike_light/src/light_duty.h`; a third until 2026-12-29). |
| Brake only, mode 61 | Dark until a brake lights it (page 34 or the light's own sensor), then dark again. Optional, off by default (`brake_only_mode`). Page 1 says mode 61, intensity 0 (`0xFD` while a brake shows); page 5 says steady with every level off, since a defined pattern may not be all off (7.8.6.1). The dongle's `mode 61` command picks it, and the dongle reports the light as on, mode 61. | The rider chooses between two dark states (owner ruling 78). Mode 0 is the other: truly off, and no brake or other override lights it. |
| Steady only | A light's build switch (`CONFIG_BIKE_LIGHT_STEADY_ONLY`, `LIGHT_STEADY_ONLY`), default off: no flash mode 6 or 7 and no Beacon pair. They are absent from pages 2 and 5 and refused as any mode the light lacks (7.18.9). A connect asking for flashing keeps the current mode. A main light still forwards a command for them, and page 1 echoes its sequence number as for any command sent to every light. Send off with mode 0 or a mode the light has: beam "off" with a mode it lacks is ignored too. | Some markets forbid a flashing bicycle light (Germany: StVZO §67). |
| Beacon level | High for tail and side lights, medium for a headlight, so oncoming traffic is not dazzled. Configurable. | |
| Network clock | Page `0xF8` on the shared channel, address 0, about once a second (every 8th shared message; a forwarded command delays it by a message; one forwarded with acknowledgement, to a single light, then costs that marker, as the radio repeats the command in the marker's slot, so two markers are about 2 s apart). Bytes 5-6 carry the **network count**: the main's message count, modulo 65 536, of the message that carries the marker. Every RadiANT secondary takes its pattern phase from it, whatever mode either light runs. Byte 4 bits 0-5 carry the main's mode, for sniffers only; bit 7 is "group sync off" (a rider's `0xFA` said off: the secondaries stop too). Byte 7 is the main's sub-message offset in 1/256 of a message, non-zero once group sync has moved its phase by part of a message. | The spec shares a clock but no phase origin. Lights in the same mode flash at the same instant, one strong flash instead of scattered blinks, even when a controller sets their modes one light at a time (an Edge does). Lights in different modes still flash on shared edges: every standard and Beacon period divides 2 s. Recognised by page, signature `0x52` and version 1. Other lights ignore an unknown page. |

| Group sync across riders | A beacon about every 0.6 s, at a random time, on a channel ID every light shares (device type `0x68`), page `0x01`: `[01][pos lo][pos hi][domain lo][domain hi][sender lo][sender hi][age, bit 7 relay]`. `pos` is the light's place in the 2 s cycle at the frame's transmission, in 1/32768 s. A background scan hears the other riders' lights. Page `0xFA` on `0x23` (`[FA][index][52][01][seq][bit 0 on][FF][FF]`, bytes 0 and 1 swapped on `0x24`) turns it off or on for a rider; page 1 echoes `seq`. Details below. | Riders in a group blink together, whoever made the lights, without a leader and without a controller. Sync is strictly below lighting: it never darkens a light for longer than its mode does. |
| Brake light and overrides | Page 34's Brake Override (byte 5 bits 2-3: 1 force, 2 cancel) lights a light that advertises Synchronous Brake Light (page 2 byte 6 bit 7) at HIGH until a cancel, or 5 s after the last force (`brake_timeout_ms`); page 1 reports intensity `0xFD` meanwhile. Auto Intensity (bits 0-1: 1 off, 2 on; 0 and 3 no change) is reported as `0xFE` and handed to the maker's `apply()`; a chosen percentage ends it. A light in mode 0 is truly off and stays dark; one in mode 61 is dark until the brake. A maker adds its own sources (an IMU brake, a find-my-light flash) through `radiant_light_master_override()`. | 7.18.7 has a heading and no text, so the spec gives a force no length: the cap means a lost cancel (index-0 commands are broadcast, unacknowledged) cannot leave a brake light on. An override is a layer on the output, never a mode: it moves neither the phase, the mode page 1 reports, the turn-signal timer nor sync, so the pattern runs on beneath it and is still in step when it ends. |

**Which mode when.** Advice, not a rule of the protocol:

| When | Mode |
|---|---|
| Day | 7 fast flash, or 63 airplane-style blink to save battery |
| Night, alone | 62 glow + blink |
| Group ride | 5 steady 20 % ([what the Edge's Peloton setting sends](evidence/bench/2026-12-25-light-press.md)) |
| Two rear lights | one steady, one flashing |

Mode 63 is dark 90 % of the time, so it should not be the only light at night.
Modes 5 and 62 need a light that dims: a single LED that is only on or off shows
62 as plain steady, so such a light leaves it off its button.

The evidence for a glow is narrow. In a laboratory study people judged better
how fast a yellow service beacon was coming closer when it dropped to 10 % of
its peak between flashes instead of going dark (1 Hz, lit half the time;
[Rea and Bullough 2016](https://doi.org/10.1016/j.trf.2016.09.018)). It did not
test bicycle lights, 100 ms flashes or less than 10 %. RadiANT's 15 % is a
judgement, not a measured optimum.

Modes 62 and 63 are plain custom modes to any controller, and page 5
describes them exactly, so an Edge can list and select them. Mode 61, when
offered, is a custom mode too; what an Edge shows for its unlit page 5 is not
tested. The maker's own custom modes count down from 61, or from 60 when mode
61 is offered. A light without the Beacon pair that offers mode 61 keeps that
number, which leaves 62 and 63 unused. 5.3 has custom modes counted down from
63 with no gaps, so a controller that only counts down does not find mode 61 on
such a light; one that names it can still pick it. This is RadiANT's own
departure, only with both options on. Brightness figures are from the
photometry literature. No study measured annoyance directly, which is an open
point. Lights that do not run RadiANT (the Varias) blink in step only by
chance.

Page `0xF8` on `0x24`, byte by byte (shared layout, as on air):

| Byte | Contents |
|---|---|
| 0 | shared address `0x00` (every secondary) |
| 1 | page number `0xF8` |
| 2 | signature `0x52` |
| 3 | version `0x01` |
| 4 | bits 0-5 the main's mode, bit 6 reserved 0, bit 7 group sync off |
| 5-6 | network count, little endian |
| 7 | sub-message offset, 1/256 of a message |

Limits of the network clock:
- **Foreign main.** When the main is not a RadiANT light (a Varia, or
  whichever light an Edge made main), nobody sends `0xF8`, and RadiANT
  secondaries keep the phase they started with: in step only by chance. The
  dongle keeps the spec's rule (5.2.3.1: the strongest light becomes the
  main) rather than prefer a RadiANT light.
- **Custom periods.** The count wraps every 65 536 messages, 8168 s, a whole
  number of every period that divides 2 s, so standard and Beacon patterns run
  on across the wrap. A maker's custom mode whose period does not divide
  8168 s slips once at the wrap, every ~2.3 h, on every light alike.

**Pattern clock.** `radiant_light_master_tick()` is called once per message
of the reference channel: a main light after each `0x24` transmission (`0x23`
when it has no secondaries), a secondary on its own timer at the channel
period, re-locked to each frame it hears. The pattern position is the network
count, `(uint16_t)(tick - phase_origin)` messages, plus the marker's
sub-message offset. On its `EVENT_TX` a main ticks for the message that went
out, then builds the next (which goes out a period later); a marker carries
the count of the message it goes out in, one more than the main's count when
it builds it. An event handled more than 2.4 ms after the frame is too late for the
next slot: the last page goes out again, and if it is a marker its count is one too low, unless
`CONFIG_RADIANT_MASTER_LATE_WRITE` is on (the Zephyr and CH572 lights). A slot that did not run
does the same. The PB-03F light has the option off, to save stack: there one skipped slot can still
make the secondaries hold for one message, until the next marker about a second later. A secondary first counts the message a frame came in (the timer
may already have fired for it: `light_clock.h` never counts one message
twice), then passes the frame to `radiant_light_master_rx_shared()`, which
sets the phase from any marker. The timer and the frame arrive at nearly the
same moment in either order, and both orders give the same lock. The latest
marker always wins, so one heard marker corrects any miscount, whatever the
loss. A light on its own restarts its pattern at a mode change; a light in a
network keeps the network's phase, and a timed mode (the 4 s turn signals)
runs from its own mode change. `radiant_light_master_level(us)` gives the
output level `us` after the last tick. The app has no on-air transmit timestamp (`EVENT_TX` carries
none), so the clock is the message count. An event handled late, by up to 5 ms
on a CH572, does not move it: a message is taken as later than expected only by
what two crystals can drift (200 ppm). Steady modes give their level, and random modes
give high and leave the pattern to the app.

**When the reference changes.** A light's own `0x23` messages, a main's `0x24` ones
and those a secondary receives each have a place of their own in time. Going from
one to another (a network formed or ended, a main lost), the light counts
the whole messages that passed and moves its phase by the rest
(`light_clock_new_grid()`, `radiant_light_master_run_on()`), so the pattern
runs on. Until 2026-12-30 it did not, with group sync or without: the pattern jumped once by
the difference of the two places, up to a message (125 ms). On the bench two lights that
lost their main jumped by 42 and 50 ms. The first event on the new
place may itself be handled late. The next eight show that, and the light corrects the
place, not the pattern. What stays is the difference between the most punctual events
before and after: at most 0.5 ms in 4800 simulated changes with events up to 5 ms late
(`apps/bike_light/tests/clock/src/step.c`, which fails above 1 ms left, or a step of 0.5 ms at
one event). A light that handles
every event late for many seconds, with none on time (not a case of that test), falls behind by that lateness:
each event moves the place by up to 25 us, so that the light can follow another
crystal. The first event on time puts it right. A secondary still takes the phase of
its main at the first marker: that step is meant.

**Brake light and overrides.** `radiant_light_master_output(us)` is what
the LED shows: the brighter of the pattern (`radiant_light_master_level()`)
and every active override, and the pattern alone in mode 0. Mode 61 has no
pattern, so only an override shows. Sources:
`RADIANT_LIGHT_OVR_BRAKE` (page 34, the master's own),
`RADIANT_LIGHT_OVR_BRAKE_LOCAL` (the light's own sensor, set by the maker)
and from `RADIANT_LIGHT_OVR_MAKER` up, a maker's (4 in all by default,
`RADIANT_LIGHT_OVERRIDES`, at most 8). Each has a level and a time in whole
messages, or `RADIANT_LIGHT_OVR_UNTIL_CLEARED`, and ends at the tick its
time runs out. Either brake source makes page 1 say `0xFD`, with page 1
repeated at each change so a controller sees it. Holds and group sync read
the pattern, never the output, so a brake cannot spend the hold budget or
hide a dark segment from the safety checks. A locally sensed brake lights
only that light for now: carrying it to the other lights of a network (a
headlight's IMU braking the taillight) is not built. The owner's 2026-11-25
Edge captures hold no brake command (every page 34 has byte 5 `0x10`), so
what the Edge's "auto deceleration" option sends is still to be captured:
`tools/ant_light_control.py` has `brake:force|cancel` and `auto:on|off`
steps to compare against it.

**Group sync across riders** (`radiant_light_sync.h`) is on by default in this
repository's lights: `CONFIG_RADIANT_LIGHT_GROUP_SYNC` in `apps/bike_light`,
`LIGHT_GROUP_SYNC` on the CH572 and the PB-03F, where only a build with the console
has no room for it. Set it to `n` or 0 to build a light without. It costs two more
channels and a receiver that is on 1.1 s in every 20 s. Each light that runs it sends a beacon with its
cycle position, its **domain** (the device number of the light that founded
its phase) and the domain's age code (0 under a minute, else 1 + 8 x log2
of the minutes rounded down, so eight steps per doubling, at most 72, about
7.8 h). Every 20 s, every 5 s in the first minute, the light
scans for 1.1 s at the lowest radio priority and places each beacon it hears
by the radio's RX timestamp. The next scan comes after 3 s when this one heard
a domain to join and the one before did not.
- **The beacon.** A second master channel, transmit only: device type
  `0x68`, device number `0x5247` and transmission type 5 on every light, RF
  57, the ANT+ key, channel period 12252 counts (374 ms). The sender's own
  device number is in the page. One ID for all, because some radios (PHY62xx,
  CH572) match one full address at a time and could not search for every
  light's own number. By the ANT protocol a receiver takes only frames that match
  the channel ID it asked for, where 0 matches anything (*ANT Message Protocol and
  Usage* Rev 5.1, 5.2.3 and 9.5.4.5). So one that searches for a heart rate strap
  should not report a beacon. One that asks for any device type should, also in
  continuous scan mode, as a device of type `0x68` with the number `0x5247`
  (21063): every light under one number. That is from the document. No receiver
  has been tried with these beacons.
- **Its place.** The light opens the channel for each beacon and closes it
  after, so beacons are 0.4-0.7 s apart and each falls at a random place in the
  message period, an eighth of a period (16 ms) clear of the light's own `0x23`
  and `0x24` slots. With a fixed period, two lights whose beacons, or whose own
  slots, met would not hear each other until their crystals had drifted apart,
  which takes minutes. The time alone tells the light when a beacon is over: it
  waits for no radio event, which a full queue could drop.
- **When it is silent.** With nothing to share: in mode 0 (the light is on but
  its LED is dark, so it has no flash to share), while it holds, after a rider's
  `0xFA` off, and while the breaker is open. Lit again, it starts with the first
  minute's scans. A light that switches off sends its last beacon before it
  tells its secondaries, and one whose own `0x23` frames have stopped for a
  second stops too.
- **Roles.** A light on its own and a main light lead. A secondary under a
  RadiANT main follows: it relays its main's domain with the relay bit and
  never moves on its own, since the marker sets its phase. It takes the domain only
  from a beacon of its main within 20 ms of its own place. A main that was switched off
  and on founds a domain, at another phase, while its secondaries still search for it
  with the old one: in its domain they would count as members far off, and move. Until then
  a secondary keeps the domain it had. A secondary
  under a foreign main (no marker within 10 s of connecting) leads, and so does
  one whose RadiANT main has been silent for 40 s. Off:
  mode 0, a rider's `0xFA` off, or its main's marker saying off.
- **Election.** A light joins an established domain (a minute or more) over
  a new one; otherwise a domain at least twice as old (8 codes higher) as
  the oldest domain the light held in the last 10 min, or else, unless its
  own domain is twice as old, one with a lower device number. It switches
  once it has heard that domain in two windows in a row with offsets within
  5 ms. Each light sees a domain's code roll over at its own moment, so two
  domains of about one age are not ranked by age: by the ID they never swap
  back and forth. Measuring age against the oldest domain held, not the
  current one, keeps short chains of switches from coming round to a domain
  left; a rare longer one costs a flip-back each time, minutes apart, and
  the breaker bounds it. A light in a hold neither sends
  a beacon nor uses a window that was open during the hold. It keeps the best few candidates of each
  window, so a spoofer minting a new domain each frame never blocks a
  steady one. The joiner moves; the group does not. A founder that
  restarts founds again under the same ID: the group ignores the founder
  heard at age 0, and the founder, while its own domain is under a minute
  old, takes its ID heard at an established age for its old group and
  joins it, moving itself.
- **In step.** Within a domain each light moves by half the median offset
  to the members it heard (relays count only if no member was heard). The
  median ignores one liar. A quarter of what is left each window goes into
  a rate, so two +-50 ppm crystals stay within about 2 ms; the rate leaks
  1/8 toward zero each window, because a bias every light shares would
  otherwise walk all of them to the limit. Over 20 ms apart (a group
  rejoining), only the light ahead moves, all the way at once.
- **Moving.** Back by holding: a lit segment is held longer, at most 250 ms
  per flash, and the budget comes back only in a dark segment, so no dark
  run ever grows and no flash is held twice. Forward (only ever under
  20 ms) at once. Corrections apply at the next message. A light still
  holding more than 20 ms sends no beacon and acts on no window, since its
  position is not yet the one it chose.
- **Lease.** A light that has heard no member of its domain for 5 min
  founds its own, at the same phase. A rider back from a long ride alone
  then joins the group they meet.
- **Breaker.** A flip back to a domain left within 10 min, a large
  correction inside a domain, or more than 6 switches in 10 min each count.
  Two within 10 min turn group sync off for 30 min. Every switch-on starts
  fresh. An ordinary ride should not trip it. In a simulated 100 h of networks formed and
  ended every few minutes, mode changes, lost mains and another group that comes by, there were
  8 large corrections and no trip; with a main switched off and on twice in 10 min
  beside a lone rider, 22 large corrections in 400 runs and no trip
  (`apps/bike_light/tests/clock/src/group.c`, with more runs than the suite does).

"In step" means within 4 ms of each other: two crystals part by up to 2 ms
between windows, plus the event jitter. That is far below what an eye can
tell apart. The simulation in `apps/bike_light/tests/clock/src/group.c` covers riders
joining, leaving and splitting, two groups merging, a chain longer than
radio range, a lone and an oncoming rider, secondaries under a foreign
main, `0xFA`, a flipping spoofer, a buggy member and 0-90 % loss. It checks
every light's flashes every millisecond throughout. With groups of 2, 5, 10
and 20 riders at 30 % loss and 28 other frames a second from each rider, all
lights were in step after 17, 22, 32 and 33 s on average (five runs each; the
slowest took 46 s). A light switched on beside two others joined within 15 s in
400 of 400 runs, and two groups that met again after an hour apart were in step
within 90 s in 50 of 50. A chain of four, each in range of the next only, was
within 4 ms from 240 s on in 198 of 200; in the other two all four had joined
one domain and the ends were 4-5 ms apart
([seeds and results](evidence/bench/2026-12-29-light-sync-simulation.md)). That
is a model. On the air, three lights on one desk flashed within 7.3 ms of each other
([bench](evidence/bench/2026-12-29-rider-sync.md)).

**What a stranger can do.** A beacon has no authentication, by design: there is
nothing to pair, and its 8 bytes are full. Anyone near can send one. A light
takes nothing from it but a position, a domain and an age, so a stranger can
shift when it flashes, by holds of at most 250 ms per flash; keep it out of step
with its group; and trip the breaker, which turns group sync off for 30 min at a
time. A domain that keeps coming back with another phase also costs battery: one
more scan of 1.1 s in every 23 s. It cannot reach the mode, the brightness, the brake,
overrides or the light's network, and it cannot darken a light for longer than
its mode does. `test_a_stranger_moves_only_the_timing` checks this over an hour
of three kinds of false beacons.

The beacon's page map:

<!-- radiant-registry: pagemap-0x68 -->

| Page | Name | Summary |
|---|---|---|
| `0x00` | Reserved | Unassigned |
| `0x01` | Group sync position | `[0]` `0x01`; `[1..2]` position in the 2 s cycle, 1/32768 s; `[3..4]` domain; `[5..6]` the sender's device number; `[7]` bits 0-6 age code, bit 7 relay. Little-endian |
| `0x02-0x1F` | Reserved | Unassigned; a receiver ignores these |
| `0x20-0x2F` | Reserved for the security envelope | Not used: a beacon has no authentication |
| `0x30-0xEF` | Reserved | Unassigned; a receiver ignores these |
| `0xF0-0xFF` | Vendor-private | Never registered, never bridged |

**Code.** `radiant/include/radiant/radiant_profile_light.h`,
`radiant/src/profiles/radiant_profile_light.c`,
`radiant/include/radiant/radiant_light_master.h`,
`radiant/src/profiles/radiant_light_master.c`,
`radiant/include/radiant/radiant_light_sync.h`,
`radiant/src/profiles/radiant_light_sync.c`,
`radiant/include/radiant/radiant_light_beacon.h`,
`radiant/src/profiles/radiant_light_beacon.c`,
`radiant/include/radiant/radiant_light_controller.h`,
`radiant/src/profiles/radiant_light_controller.c`,
`apps/dongle_thread/src/light_ctrl.c`, `tools/ant_light_control.py`,
`apps/bike_light` (the light on a board, the bench fixture),
`radiant/src/bridge/radiant_light_adapter.c`, `tools/ant_pages.py` `LGT_*`,
`LightMaster` and `encode_lgt_page()`, and `tools/ant_sim.py --profile
bike-light` (the broadcast channel only). Tests:
`radiant/tests/src/test_profile_light.c`, `test_light_master.c`,
`test_light_sync.c`, `test_light_beacon.c`, `test_light_controller.c`, `apps/dongle_thread/tests/light_ctrl_cmd`,
`apps/dongle_thread/tests/light_ctrl`,
`apps/bike_light/tests/clock`,
`test_light_adapter.c`, and `TestLightPages` / `TestVariaGolden` /
`TestLightMaster` / `TestLightController` in `tools/test_ant_pages.py`, where every frame of the light
vector decodes and re-encodes byte for byte. The C and Python light masters
share their test cases.

### Equipment Component Service types (3.22-3.29)

Sections 3.22-3.29 are the device types of the *Equipment Component
Service* ([radiant-actuator.md](radiant-actuator.md)): RadiANT-defined,
dual-radio, each one component kind, all **provisional** claims in
[profile-registry.md](profile-registry.md). They share one page map outside
the kind's own state pages `0x01`-`0x0F`, and one GATT service. Unlike a
`0x60` profile type they do not run the telemetry envelope: their commands
are tagged with per-controller keys (actuator section 10), so they keep
`0x24`-`0x2F` for the security envelope and use `0x20`-`0x23` for the common
command pages (actuator decision 43).

### 3.22 Dropper seatpost V2, device type `0x73` (kind 1)

Normative text: [radiant-actuator.md](radiant-actuator.md) section 24; the common model is [radiant-actuator.md](radiant-actuator.md) Part 3. A provisional claim (actuator decision 44).

| Parameter | Value |
|---|---|
| Device type | `0x73` (provisional) |
| Component kind | 1 |
| Channel period | **273** (120 Hz) awake; in standby every 30th slot (8190, 4 Hz). Observers open at **8190** |
| RF channel | 57 |
| Transmission type | `0x05` |
| BLE | The Equipment Component Service, Seatpost Data (`0x0110`), and the common characteristics (actuator section 23) |
| Vectors | `tests/vectors/ecomp/dropper.json` |

<!-- radiant-registry: pagemap-0x73 -->

| Page | Name | Summary |
|---|---|---|
| `0x00` | Reserved | Unassigned |
| `0x01` | Post state | Mode, position, requested position, release state, last procedure, basis; byte 7 free for `X_AUTH` |
| `0x02` | Height and counts | Height and travel in 0.1 mm, release count, decision reason |
| `0x03` | Measurement record | Common record format (actuator 12.6) |
| `0x04-0x0F` | Reserved | Unassigned |
| `0x10-0x1F` | Reserved | Kind pages 16-31, reserved for every kind |
| `0x20` | Component command | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x21` | Procedure status | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x22` | Component event | Common page 34: a numbered event |
| `0x23` | Input, one frame | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x24-0x2F` | Reserved for the security envelope | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x30` | Component discovery | Common page 48: kind, session id, revisions |
| `0x31` | Component discovery 2 | Common page 49: feature bits, policy, latency, communication loss, command set |
| `0x32` | Parameter descriptor | Common page 50 |
| `0x33` | Parameter value | Common page 51 |
| `0x34` | Sessions | Common page 52: summary and controller rows |
| `0x35` | Faults | Common page 53: fault records and failed-tag counts |
| `0x36` | Usage and service | Common page 54 |
| `0x37` | Coordination and presets | Common page 55 |
| `0x38` | Statistics | Common page 56, layout only |
| `0x39` | Declarations | Common page 57: one declaration record per page |
| `0x3A-0x3B` | Reserved for kind declarations | Common pages 58-59, unused in v1 |
| `0x3C` | Pairing | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x3D` | Pairing answer | Common page 61: the controller's key set, acknowledged data |
| `0x3E-0x45` | Reserved | Unassigned |
| `0x46` | Request | Common page 70: ANT+ request with an entry selector, or a record request |
| `0x47-0x4F` | Reserved | Unassigned |
| `0x50` | Common page 80 | Manufacturer information, byte-exact ANT+ |
| `0x51` | Common page 81 | Product information, byte-exact ANT+ |
| `0x52` | Common page 82 | Battery status, byte-exact ANT+; only with a battery |
| `0x53-0xEF` | Reserved | Other ANT+ common pages and future RadiANT pages |
| `0xF0-0xFF` | Vendor-private | Manufacturer pages; never registered, never bridged |

**GATT counterpart:** page 1 and the mandatory kind pages are `Seatpost Data`; the optional pages are its flag groups. Pages `0x20`-`0x23` are the Control Point, Status and Event; `0x30`-`0x39` and `0x46` are Feature, the Control Point queries and RACP. Pages `0x3C`-`0x3D` have no GATT counterpart: BLE pairs by the guideline's BLE steps.

### 3.23 Suspension V2, device type `0x74` (kind 2)

Normative text: [radiant-actuator.md](radiant-actuator.md) section 25; the common model is [radiant-actuator.md](radiant-actuator.md) Part 3. A provisional claim (actuator decision 44).

| Parameter | Value |
|---|---|
| Device type | `0x74` (provisional) |
| Component kind | 2 |
| Channel period | **273** / 8190, as the dropper |
| RF channel | 57 |
| Transmission type | `0x05` |
| BLE | The Equipment Component Service, Suspension Data (`0x0120`), and the common characteristics (actuator section 23) |
| Vectors | `tests/vectors/ecomp/suspension.json` |

<!-- radiant-registry: pagemap-0x74 -->

| Page | Name | Summary |
|---|---|---|
| `0x00` | Reserved | Unassigned |
| `0x01` | Suspension state | Mode, setting, requested setting, status bits, last procedure, decision reason; byte 7 free for `X_AUTH` |
| `0x02` | Travel | Travel in use (% and 0.1 mm) and total travel |
| `0x03` | Measurement record | Common record format (actuator 12.6) |
| `0x04-0x0F` | Reserved | Unassigned |
| `0x10-0x1F` | Reserved | Kind pages 16-31, reserved for every kind |
| `0x20` | Component command | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x21` | Procedure status | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x22` | Component event | Common page 34: a numbered event |
| `0x23` | Input, one frame | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x24-0x2F` | Reserved for the security envelope | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x30` | Component discovery | Common page 48: kind, session id, revisions |
| `0x31` | Component discovery 2 | Common page 49: feature bits, policy, latency, communication loss, command set |
| `0x32` | Parameter descriptor | Common page 50 |
| `0x33` | Parameter value | Common page 51 |
| `0x34` | Sessions | Common page 52: summary and controller rows |
| `0x35` | Faults | Common page 53: fault records and failed-tag counts |
| `0x36` | Usage and service | Common page 54 |
| `0x37` | Coordination and presets | Common page 55 |
| `0x38` | Statistics | Common page 56, layout only |
| `0x39` | Declarations | Common page 57: one declaration record per page |
| `0x3A-0x3B` | Reserved for kind declarations | Common pages 58-59, unused in v1 |
| `0x3C` | Pairing | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x3D` | Pairing answer | Common page 61: the controller's key set, acknowledged data |
| `0x3E-0x45` | Reserved | Unassigned |
| `0x46` | Request | Common page 70: ANT+ request with an entry selector, or a record request |
| `0x47-0x4F` | Reserved | Unassigned |
| `0x50` | Common page 80 | Manufacturer information, byte-exact ANT+ |
| `0x51` | Common page 81 | Product information, byte-exact ANT+ |
| `0x52` | Common page 82 | Battery status, byte-exact ANT+; only with a battery |
| `0x53-0xEF` | Reserved | Other ANT+ common pages and future RadiANT pages |
| `0xF0-0xFF` | Vendor-private | Manufacturer pages; never registered, never bridged |

**GATT counterpart:** page 1 and the mandatory kind pages are `Suspension Data`; the optional pages are its flag groups. Pages `0x20`-`0x23` are the Control Point, Status and Event; `0x30`-`0x39` and `0x46` are Feature, the Control Point queries and RACP. Pages `0x3C`-`0x3D` have no GATT counterpart: BLE pairs by the guideline's BLE steps.

### 3.24 Brake, device type `0x63` (kind 3)

Normative text: [radiant-future-components.md](radiant-future-components.md) section 3; the common model is [radiant-actuator.md](radiant-actuator.md) Part 3. A provisional claim (actuator decision 44).

| Parameter | Value |
|---|---|
| Device type | `0x63` (provisional) |
| Component kind | 3 |
| Channel period | **4096** (8 Hz) |
| RF channel | 57 |
| Transmission type | `0x05` |
| BLE | The Equipment Component Service, Brake Data (`0x0130`), and the common characteristics (actuator section 23) |
| Vectors | `tests/vectors/ecomp/brake.json` |

<!-- radiant-registry: pagemap-0x63 -->

| Page | Name | Summary |
|---|---|---|
| `0x00` | Reserved | Unassigned |
| `0x01` | Brake state | Demand, engagement, application count, change age, effort, ABS state; byte 7 free for `X_AUTH` |
| `0x02` | ABS detail | ABS mode category and number, episode, cycle and wheel-lift counts |
| `0x03` | Application timing | Application number, start, duration |
| `0x04` | Application result | Peak effort, ABS episodes, entry and exit speed |
| `0x05` | Application distance and work | Distance and braking work |
| `0x06` | Measurement record | Common record format (actuator 12.6) |
| `0x07-0x0F` | Reserved | Unassigned |
| `0x10-0x1F` | Reserved | Kind pages 16-31, reserved for every kind |
| `0x20` | Component command | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x21` | Procedure status | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x22` | Component event | Common page 34: a numbered event |
| `0x23` | Input, one frame | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x24-0x2F` | Reserved for the security envelope | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x30` | Component discovery | Common page 48: kind, session id, revisions |
| `0x31` | Component discovery 2 | Common page 49: feature bits, policy, latency, communication loss, command set |
| `0x32` | Parameter descriptor | Common page 50 |
| `0x33` | Parameter value | Common page 51 |
| `0x34` | Sessions | Common page 52: summary and controller rows |
| `0x35` | Faults | Common page 53: fault records and failed-tag counts |
| `0x36` | Usage and service | Common page 54 |
| `0x37` | Coordination and presets | Common page 55 |
| `0x38` | Statistics | Common page 56, layout only |
| `0x39` | Declarations | Common page 57: one declaration record per page |
| `0x3A-0x3B` | Reserved for kind declarations | Common pages 58-59, unused in v1 |
| `0x3C` | Pairing | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x3D` | Pairing answer | Common page 61: the controller's key set, acknowledged data |
| `0x3E-0x45` | Reserved | Unassigned |
| `0x46` | Request | Common page 70: ANT+ request with an entry selector, or a record request |
| `0x47-0x4F` | Reserved | Unassigned |
| `0x50` | Common page 80 | Manufacturer information, byte-exact ANT+ |
| `0x51` | Common page 81 | Product information, byte-exact ANT+ |
| `0x52` | Common page 82 | Battery status, byte-exact ANT+; only with a battery |
| `0x53-0xEF` | Reserved | Other ANT+ common pages and future RadiANT pages |
| `0xF0-0xFF` | Vendor-private | Manufacturer pages; never registered, never bridged |

**GATT counterpart:** page 1 and the mandatory kind pages are `Brake Data`; the optional pages are its flag groups. Pages `0x20`-`0x23` are the Control Point, Status and Event; `0x30`-`0x39` and `0x46` are Feature, the Control Point queries and RACP. Pages `0x3C`-`0x3D` have no GATT counterpart: BLE pairs by the guideline's BLE steps.

### 3.25 Active aero element, device type `0x64` (kind 4)

Normative text: [radiant-future-components.md](radiant-future-components.md) section 4; the common model is [radiant-actuator.md](radiant-actuator.md) Part 3. A provisional claim (actuator decision 44).

| Parameter | Value |
|---|---|
| Device type | `0x64` (provisional) |
| Component kind | 4 |
| Channel period | **4096** (8 Hz) |
| RF channel | 57 |
| Transmission type | `0x05` |
| BLE | The Equipment Component Service, Aero Element Data (`0x0140`), and the common characteristics (actuator section 23) |
| Vectors | `tests/vectors/ecomp/aero.json` |

<!-- radiant-registry: pagemap-0x64 -->

| Page | Name | Summary |
|---|---|---|
| `0x00` | Reserved | Unassigned |
| `0x01` | Element state | Mode, requested position, position, status bits, lock state, last procedure, decision reason; byte 7 free for `X_AUTH` |
| `0x02` | Input records | Common record format, the inputs the automation uses |
| `0x03-0x0F` | Reserved | Unassigned |
| `0x10-0x1F` | Reserved | Kind pages 16-31, reserved for every kind |
| `0x20` | Component command | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x21` | Procedure status | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x22` | Component event | Common page 34: a numbered event |
| `0x23` | Input, one frame | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x24-0x2F` | Reserved for the security envelope | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x30` | Component discovery | Common page 48: kind, session id, revisions |
| `0x31` | Component discovery 2 | Common page 49: feature bits, policy, latency, communication loss, command set |
| `0x32` | Parameter descriptor | Common page 50 |
| `0x33` | Parameter value | Common page 51 |
| `0x34` | Sessions | Common page 52: summary and controller rows |
| `0x35` | Faults | Common page 53: fault records and failed-tag counts |
| `0x36` | Usage and service | Common page 54 |
| `0x37` | Coordination and presets | Common page 55 |
| `0x38` | Statistics | Common page 56, layout only |
| `0x39` | Declarations | Common page 57: one declaration record per page |
| `0x3A-0x3B` | Reserved for kind declarations | Common pages 58-59, unused in v1 |
| `0x3C` | Pairing | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x3D` | Pairing answer | Common page 61: the controller's key set, acknowledged data |
| `0x3E-0x45` | Reserved | Unassigned |
| `0x46` | Request | Common page 70: ANT+ request with an entry selector, or a record request |
| `0x47-0x4F` | Reserved | Unassigned |
| `0x50` | Common page 80 | Manufacturer information, byte-exact ANT+ |
| `0x51` | Common page 81 | Product information, byte-exact ANT+ |
| `0x52` | Common page 82 | Battery status, byte-exact ANT+; only with a battery |
| `0x53-0xEF` | Reserved | Other ANT+ common pages and future RadiANT pages |
| `0xF0-0xFF` | Vendor-private | Manufacturer pages; never registered, never bridged |

**GATT counterpart:** page 1 and the mandatory kind pages are `Aero Element Data`; the optional pages are its flag groups. Pages `0x20`-`0x23` are the Control Point, Status and Event; `0x30`-`0x39` and `0x46` are Feature, the Control Point queries and RACP. Pages `0x3C`-`0x3D` have no GATT counterpart: BLE pairs by the guideline's BLE steps.

### 3.26 Tire pressure actuator, device type `0x65` (kind 5)

Normative text: [radiant-future-components.md](radiant-future-components.md) section 5; the common model is [radiant-actuator.md](radiant-actuator.md) Part 3. A provisional claim (actuator decision 44).

| Parameter | Value |
|---|---|
| Device type | `0x65` (provisional) |
| Component kind | 5 |
| Channel period | **4096** (8 Hz) |
| RF channel | 57 |
| Transmission type | `0x05` |
| BLE | The Equipment Component Service, Tire Data (`0x0150`), and the common characteristics (actuator section 23) |
| Vectors | `tests/vectors/ecomp/tire.json` |

<!-- radiant-registry: pagemap-0x65 -->

| Page | Name | Summary |
|---|---|---|
| `0x00` | Reserved | Unassigned |
| `0x01` | Tire state | Activity, pressure, target, validity, mode; byte 7 free for `X_AUTH` |
| `0x02` | Verification and procedure | Target source, last verified pressure and its age, last procedure, measurement age |
| `0x03` | Effective limits | Effective floor and ceiling, tolerance |
| `0x04` | Reservoir | Level, reservoir pressure, cartridges, capacity |
| `0x05` | Thermal and rates | Air temperature, rate, leak rate |
| `0x06` | Measurement record | Common record format (actuator 12.6) |
| `0x07-0x0F` | Reserved | Unassigned |
| `0x10-0x1F` | Reserved | Kind pages 16-31, reserved for every kind |
| `0x20` | Component command | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x21` | Procedure status | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x22` | Component event | Common page 34: a numbered event |
| `0x23` | Input, one frame | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x24-0x2F` | Reserved for the security envelope | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x30` | Component discovery | Common page 48: kind, session id, revisions |
| `0x31` | Component discovery 2 | Common page 49: feature bits, policy, latency, communication loss, command set |
| `0x32` | Parameter descriptor | Common page 50 |
| `0x33` | Parameter value | Common page 51 |
| `0x34` | Sessions | Common page 52: summary and controller rows |
| `0x35` | Faults | Common page 53: fault records and failed-tag counts |
| `0x36` | Usage and service | Common page 54 |
| `0x37` | Coordination and presets | Common page 55 |
| `0x38` | Statistics | Common page 56, layout only |
| `0x39` | Declarations | Common page 57: one declaration record per page |
| `0x3A-0x3B` | Reserved for kind declarations | Common pages 58-59, unused in v1 |
| `0x3C` | Pairing | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x3D` | Pairing answer | Common page 61: the controller's key set, acknowledged data |
| `0x3E-0x45` | Reserved | Unassigned |
| `0x46` | Request | Common page 70: ANT+ request with an entry selector, or a record request |
| `0x47-0x4F` | Reserved | Unassigned |
| `0x50` | Common page 80 | Manufacturer information, byte-exact ANT+ |
| `0x51` | Common page 81 | Product information, byte-exact ANT+ |
| `0x52` | Common page 82 | Battery status, byte-exact ANT+; only with a battery |
| `0x53-0xEF` | Reserved | Other ANT+ common pages and future RadiANT pages |
| `0xF0-0xFF` | Vendor-private | Manufacturer pages; never registered, never bridged |

**GATT counterpart:** page 1 and the mandatory kind pages are `Tire Data`; the optional pages are its flag groups. Pages `0x20`-`0x23` are the Control Point, Status and Event; `0x30`-`0x39` and `0x46` are Feature, the Control Point queries and RACP. Pages `0x3C`-`0x3D` have no GATT counterpart: BLE pairs by the guideline's BLE steps.

### 3.27 Fan, device type `0x62` (kind 8)

Normative text: [radiant-future-components.md](radiant-future-components.md) section 12; the common model is [radiant-actuator.md](radiant-actuator.md) Part 3. A provisional claim (actuator decision 44).

| Parameter | Value |
|---|---|
| Device type | `0x62` (provisional) |
| Component kind | 8 |
| Channel period | **8192** (4 Hz) |
| RF channel | 57 |
| Transmission type | `0x05` |
| BLE | The Equipment Component Service, Fan Data (`0x0180`), and the common characteristics (actuator section 23) |
| Vectors | `tests/vectors/ecomp/fan.json` |

<!-- radiant-registry: pagemap-0x62 -->

| Page | Name | Summary |
|---|---|---|
| `0x00` | Reserved | Unassigned |
| `0x01` | Fan state | Mode, requested speed, speed, basis and status bits, last procedure state, decision reason; byte 7 free for `X_AUTH` |
| `0x02` | Input records | Common record format, the inputs a fan with direct listening hears |
| `0x03-0x0F` | Reserved | Unassigned |
| `0x10-0x1F` | Reserved | Kind pages 16-31, reserved for every kind |
| `0x20` | Component command | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x21` | Procedure status | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x22` | Component event | Common page 34: a numbered event |
| `0x23` | Input, one frame | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x24-0x2F` | Reserved for the security envelope | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x30` | Component discovery | Common page 48: kind, session id, revisions |
| `0x31` | Component discovery 2 | Common page 49: feature bits, policy, latency, communication loss, command set |
| `0x32` | Parameter descriptor | Common page 50 |
| `0x33` | Parameter value | Common page 51 |
| `0x34` | Sessions | Common page 52: summary and controller rows |
| `0x35` | Faults | Common page 53: fault records and failed-tag counts |
| `0x36` | Usage and service | Common page 54 |
| `0x37` | Coordination and presets | Common page 55 |
| `0x38` | Statistics | Common page 56, layout only |
| `0x39` | Declarations | Common page 57: one declaration record per page |
| `0x3A-0x3B` | Reserved for kind declarations | Common pages 58-59, unused in v1 |
| `0x3C` | Pairing | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x3D` | Pairing answer | Common page 61: the controller's key set, acknowledged data |
| `0x3E-0x45` | Reserved | Unassigned |
| `0x46` | Request | Common page 70: ANT+ request with an entry selector, or a record request |
| `0x47-0x4F` | Reserved | Unassigned |
| `0x50` | Common page 80 | Manufacturer information, byte-exact ANT+ |
| `0x51` | Common page 81 | Product information, byte-exact ANT+ |
| `0x52` | Common page 82 | Battery status, byte-exact ANT+; only with a battery |
| `0x53-0xEF` | Reserved | Other ANT+ common pages and future RadiANT pages |
| `0xF0-0xFF` | Vendor-private | Manufacturer pages; never registered, never bridged |

**GATT counterpart:** page 1 and the mandatory kind pages are `Fan Data`; the optional pages are its flag groups. Pages `0x20`-`0x23` are the Control Point, Status and Event; `0x30`-`0x39` and `0x46` are Feature, the Control Point queries and RACP. Pages `0x3C`-`0x3D` have no GATT counterpart: BLE pairs by the guideline's BLE steps.

### 3.28 Strength, device type `0x66` (kind 6)

The normative text is [radiant-strength.md](radiant-strength.md). This
section is its summary in the profile list.

| Parameter | Value |
|---|---|
| Device type | `0x66` (provisional) |
| Component kind | 6, *Strength*, of the Equipment Component Service |
| Channel period | **4096** (8 Hz) |
| RF channel | 57 |
| Transmission type | `0x05` |
| Pages | The kind pages below, and the common component pages of [radiant-actuator.md](radiant-actuator.md) |
| Profile version | 1 |
| `X_AUTH` | Optional; when on, the secured range is page 1 alone (its byte 7 is free) |
| BLE | The Equipment Component Service, Strength Data (`0x0160`), Strength Attempt Data (`0x0161`), Strength Set Data (`0x0162`) and the optional Strength Live Data (`0x0163`), and the common characteristics ([radiant-actuator.md](radiant-actuator.md) section 23) |

<!-- radiant-registry: pagemap-0x66 -->

| Page | Name | Summary |
|---|---|---|
| `0x00` | Reserved | Unassigned |
| `0x01` | Primary state | Phase, last attempt and set (low bytes), reps, set state bits, live velocity loss; byte 7 free for `X_AUTH` |
| `0x02` | Attempt head | Attempt ID and set ID in full, attempt flags, MCV |
| `0x03` | Attempt motion | Peak velocity, ROM, MPV |
| `0x04` | Attempt timing | Concentric and eccentric durations, isometric time |
| `0x05` | Attempt power | Mean and peak concentric power, peak force |
| `0x06` | Attempt load | Total load concentric and eccentric, left load |
| `0x07` | Attempt extra | Time to peak velocity, mean eccentric velocity, balance |
| `0x08` | Measurement record | Common record format; quantities 18-25 |
| `0x09` | Set close | Set ID, first attempt ID, attempts, reps, end reason |
| `0x0A` | Set time | Start age and duration |
| `0x0B` | Set result | Rest before, set flags, velocity loss, set index |
| `0x0C` | Set exercise and load | FIT exercise category and subtype, the set's load |
| `0x0D` | Set velocity | Fastest and mean MCV, the fastest attempt |
| `0x0E` | Reserved | Kept for resistance control (strength section 7), not in v1 |
| `0x0F` | Attempt eccentric | Mean and peak eccentric power, mean force |
| `0x10-0x1F` | Reserved | Unassigned |
| `0x20` | Component command | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x21` | Procedure status | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x22` | Component event | Common page 34: a numbered event |
| `0x23` | Input, one frame | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x24-0x2F` | Reserved for the security envelope | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x30` | Component discovery | Common page 48 |
| `0x31` | Component discovery 2 | Common page 49 |
| `0x32` | Parameter descriptor | Common page 50 |
| `0x33` | Parameter value | Common page 51 |
| `0x34` | Sessions | Common page 52 |
| `0x35` | Faults | Common page 53 |
| `0x36` | Usage and service | Common page 54 |
| `0x37` | Coordination and presets | Common page 55; not used by this kind |
| `0x38` | Statistics | Common page 56 |
| `0x39` | Declarations | Common page 57; kind ids 16-23 |
| `0x3A-0x3B` | Reserved for kind declarations | Common pages 58-59, unused by this kind |
| `0x3C` | Pairing | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x3D` | Pairing answer | Common page 61: the controller's key set, acknowledged data |
| `0x3E-0x45` | Reserved | Unassigned |
| `0x46` | Request | Common page 70; history for a paired controller |
| `0x47-0x4F` | Reserved | Unassigned |
| `0x50` | Common page 80 | Manufacturer information, byte-exact ANT+ |
| `0x51` | Common page 81 | Product information, byte-exact ANT+ |
| `0x52` | Common page 82 | Battery status, byte-exact ANT+ |
| `0x53-0xEF` | Reserved | Other ANT+ common pages and future RadiANT pages |
| `0xF0-0xFF` | Vendor-private | Manufacturer pages; never registered, never bridged |

**GATT counterparts** (one Equipment Component Service instance, kind 6):
page 1 is Strength Data; pages 2-7 and 15 are the groups of Strength
Attempt Data; pages 9-13 the groups of Strength Set Data; the optional
Strength Live Data has no page; pages 32-34, 48-57 and 70 are the common
characteristics. Layouts: strength sections 4.2 and 6.2. Vectors:
`tests/vectors/ecomp/strength.json`.

### 3.29 Gear changer, device type `0x67` (kind 7)

The normative text is [radiant-shifting.md](radiant-shifting.md). This
section is its summary in the profile list. A lever is a controller and has
no channel.

| Parameter | Value |
|---|---|
| Device type | `0x67` (provisional) |
| Component kind | 7, *gear changer*, of the Equipment Component Service |
| Channel period | **273** (120 Hz) awake; in standby the same channel sends every 30th slot only (8190 counts, 4 Hz). Observers open at **8190** |
| RF channel | 57 for every drivetrain ([radiant-actuator.md](radiant-actuator.md) section 11.1, ruling 2) |
| Transmission type | `0x05` |
| Pages | The kind pages below, and the common component pages of [radiant-actuator.md](radiant-actuator.md). The page rotation moves on once every 30 slots |
| Profile version | 1 |
| `X_AUTH` | Optional; when on, the secured range is page 1 alone (its byte 7 is free) |
| BLE | The Equipment Component Service, Gear Changer Data (`0x0170`), and the common characteristics ([radiant-actuator.md](radiant-actuator.md) section 23) |

<!-- radiant-registry: pagemap-0x67 -->

| Page | Name | Summary |
|---|---|---|
| `0x00` | Reserved | Unassigned |
| `0x01` | Gear state | Mode, current and requested gear, gear count, basis and state bits, shift count, last procedure; byte 7 free for `X_AUTH` |
| `0x02` | Counters and trim | Trim offset, refused and failed counts, last decision reason, source of the gear |
| `0x03` | Measurement record | Common record format; quantities 26 (a heard gear) and 27 (cadence) |
| `0x04-0x1F` | Reserved | Unassigned |
| `0x20` | Component command | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x21` | Procedure status | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x22` | Component event | Common page 34: a numbered event |
| `0x23` | Input, one frame | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x24-0x2F` | Reserved for the security envelope | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x30` | Component discovery | Common page 48 |
| `0x31` | Component discovery 2 | Common page 49 |
| `0x32` | Parameter descriptor | Common page 50 |
| `0x33` | Parameter value | Common page 51 |
| `0x34` | Sessions | Common page 52; shows each lever's slot |
| `0x35` | Faults | Common page 53 |
| `0x36` | Usage and service | Common page 54 |
| `0x37` | Coordination and presets | Common page 55; the drivetrain group |
| `0x38` | Statistics | Common page 56 |
| `0x39` | Declarations | Common page 57; kind ids 16-19 |
| `0x3A-0x3B` | Reserved for kind declarations | Common pages 58-59, unused by this kind |
| `0x3C` | Pairing | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x3D` | Pairing answer | Common page 61: the controller's key set, acknowledged data |
| `0x3E-0x45` | Reserved | Unassigned |
| `0x46` | Request | Common page 70 |
| `0x47-0x4F` | Reserved | Unassigned |
| `0x50` | Common page 80 | Manufacturer information, byte-exact ANT+ |
| `0x51` | Common page 81 | Product information, byte-exact ANT+ |
| `0x52` | Common page 82 | Battery status, byte-exact ANT+ |
| `0x53-0xEF` | Reserved | Other ANT+ common pages and future RadiANT pages |
| `0xF0-0xFF` | Vendor-private | Manufacturer pages; never registered, never bridged |

**GATT counterparts** (one Equipment Component Service instance per gear
changer, kind 7): page 1 is the fixed part of Gear Changer Data, page 2 its
counters group and page 3 its records group; pages 32-34, 48-57 and 70 are
the common characteristics. Layouts: shifting sections 5.2-5.5 and 10.
Vectors: `tests/vectors/ecomp/shifting.json`.

**Beside it.** A primary may also run the stock Shifting `0x22` leader on
its own device number (shifting section 9); that profile is unchanged.

## 4. Two vocabulary types this document allocates

Both recipes and both device types below need quantities the section 7
vocabulary of `docs/radiant-telemetry.md` does not have. They are allocated
**here and in `tools/ant_pages.py` together**, which is that document's stated
rule: a type that exists in one and not the other is exactly the drift the
mirror exists to prevent.

| Type | Quantity | Canonical unit | Matter cluster | Why |
|---|---|---|---|---|
| `0x27` | time interval | s | — | An **instantaneous** duration. Class `0x30-0x3F` requires the accumulate bit, so `0x37` duration cannot express "this reading is 210 seconds old" or an R-R interval |
| `0x28` | substance concentration | mol/m^3 | — | Blood glucose, and any other molar concentration. **1 mmol/L is exactly 1 mol/m^3**, so the canonical SI unit is the clinical unit and no conversion constant is needed |

**`0x27` is the gap `docs/radiant-telemetry.md` section 7 named and deliberately
left open**, for the RR interval an ANT+ heart rate page 4 carries. The CGM
profile's reading-age field needs the same type, so the gap closes here. Its
first two users are unrelated, which is the evidence that it belongs in the
vocabulary rather than in a profile.

**`0x28` is deliberately not "blood glucose".** A type is a quantity, not an
application; naming it for its first user is how a vocabulary ends up with three
concentration types that differ only in what measured them. `0x21` gas
concentration (ppm) and `0x22` mass concentration (µg/m³) already exist and are
different quantities, not different names for this one.

---

## 5. RadiANT device types

`0x61` is the `0x60` envelope with a pinned schema, per section 1. (`0x62`,
the smart fan of section 5.2, is withdrawn; the number now belongs to the fan
kind of section 3.27.) It partitions all 256 page numbers, because `scripts/check_profile_registry.py` requires it of
any type with status `radiant` and because an unassigned page number should be a
recorded decision.

### 5.1 Continuous glucose monitor, device type `0x61`

| Parameter | Value |
|---|---|
| Device type | `0x61` |
| Channel period | **65535** (0.5 Hz), the slowest strictly-periodic ANT master |
| RF channel | 57 |
| Transmission type | `0x05` |
| Envelope | `0x60`, version 1 |
| Transforms | **`X_AUTH` mandatory, with W ≥ 4** (a 32-bit window tag). See below |
| Schema id | `0x01` for the field set below |

<!-- radiant-registry: pagemap-0x61 -->

| Page | Name | Summary |
|---|---|---|
| `0x00` | Descriptor | The self-describing schema, sent as a set of consecutive frames |
| `0x01-0x0F` | Data | Packed field values against the announced schema |
| `0x10` | Reliable command | Command + sequence + inline tag, receiver -> node |
| `0x11` | Command acknowledge | Result + sequence + inline tag, node -> receiver |
| `0x12` | Sync handoff | One receiver tells another where and when a node it already tracks transmits |
| `0x13` | Frequency move | Target RF index and a countdown; receivers act on expiry, not receipt |
| `0x14-0x1F` | Reserved | Unassigned; a receiver ignores these |
| `0x20-0x2F` | Reserved for the security envelope | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x30-0x4F` | Reserved | Unassigned |
| `0x50` | Common page 80 | Manufacturer information, byte-exact ANT+ |
| `0x51` | Common page 81 | Product information, byte-exact ANT+ |
| `0x52` | Common page 82 | Battery status, byte-exact ANT+ |
| `0x53-0xEF` | Reserved | Other ANT+ common pages and future RadiANT pages |
| `0xF0-0xFF` | Vendor-private | Never registered, never bridged, never assumed to mean anything |

**The mandatory schema.** Field area is bits 0..39 of page `0x01`, because
`X_AUTH` claims byte `[7]`.

| Field id | Quantity | Type | Acc | Signed | Width | Exp | Page | Bit offset | Invalid |
|---|---|---|---|---|---|---|---|---|---|
| `0x01` | glucose concentration | `0x28` | no | no | 12 | -2 | `0x01` | 0 | `0xFFF` |
| `0x02` | reading age | `0x27` | no | no | 12 | 0 | `0x01` | 12 | `0xFFF` |
| `0x03` | trend | `0x40` | no | no | 4 | 0 | `0x01` | 24 | `0xF` |
| `0x04` | sensor status | `0x40` | no | no | 4 | 0 | `0x01` | 28 | `0xF` |

32 of 40 bits used; 8 remain for a profile revision to claim.

- **Glucose is 0.01 mmol/L over 0..40.95 mmol/L.** That is 0.18 mg/dL, which is
  already finer than any sensor's accuracy, and it is *deliberately* not the
  drafted 0.1 mg/dL: a CGM's MARD is around 9 %, so a tenth of a mg/dL is three
  significant figures of false precision. mol/m³ is the canonical unit and is
  numerically identical to mmol/L; a receiver displaying mg/dL multiplies by
  18.016.
- **Reading age is 12 bits of seconds, 0..4094.** The drafted u8 capped at 255 s
  and **a CGM updates every 5 minutes**, so the field overflowed during normal
  operation and reported a fresh reading as stale. This is the one drafted field
  that was outright broken rather than merely arguable.
- **Trend** is the sensor's own smoothed answer over ~15 minutes and is *not*
  receiver-derivable from a few 0.5 Hz samples, which is why it survives rule 6
  of section 1 where the drafted temperature profile's trend field does not.

Trend code space, `0x40` generic enum declared here:

| Code | Meaning |
|---|---|
| 0 | falling rapidly, faster than 2 mg/dL/min |
| 1 | falling, 1 to 2 mg/dL/min |
| 2 | falling slowly |
| 3 | stable |
| 4 | rising slowly |
| 5 | rising, 1 to 2 mg/dL/min |
| 6 | rising rapidly, faster than 2 mg/dL/min |
| 7..14 | reserved |
| 15 | not available |

Sensor status code space:

| Code | Meaning |
|---|---|
| 0 | OK |
| 1 | warming up |
| 2 | expired |
| 3 | error, replace sensor |
| 4 | calibration required |
| 5..14 | reserved |
| 15 | not available |

#### Why `X_AUTH` is mandatory here and nowhere else

Every other profile in this document treats the security transforms as an
opt-in, because a wrong wind reading costs an aero estimate and a wrong PM2.5
reading costs a decision about a window. **A forged glucose reading causes
someone to eat, or not eat.** That is the only profile in this project where an
injected packet has a direct physiological consequence, and a broadcast on an
open network with no authentication is trivially injectable by anyone in range.

So, normative:

- A `0x61` node **must** set `X_AUTH` in descriptor frame 0 byte `[7]`.
- **W ≥ 4** — window code 2 or 3 in descriptor frame 1 byte `[3]`. The window
  tag is W bytes, so W = 2 is a 16-bit tag: at this profile's 0.5 Hz a window
  closes every 4 s, and 2^16 windows of guessing is about **73 hours of
  continuous injection per expected forged reading** — too short for a reading
  someone doses against. W = 4 is a 32-bit tag, 2^32 windows of 8 s, about
  **1,000 years** per expected forgery. The cost is latency: a window's tag
  lags one window, so detection takes W to 2W-1 periods — **8–14 s** at W = 4
  on a reading that changes every 5 minutes. W = 8 would cost 16–30 s and buy
  nothing a 32-bit tag has not already bought here.
- A receiver **must not display a reading it has not verified.** Not as a number
  with a warning icon, not greyed out — an unverified or unverifiable reading is
  reported as **no reading**, the same way heart rate's `0` byte is.
- The same applies to a *stale* reading: a receiver **must** compare the
  reading-age field against its own tolerance and report no reading past it,
  rather than displaying an old number as a current one.

The consequence is stated rather than hidden: **this profile cannot ship until
the security layer does.** `docs/radiant-security.md` owns that layer. Its
descriptor authentication frame — without which an attacker who forges one
descriptor frame gets wrong glucose numbers out of correctly MAC'd packets — is
implemented (`radiant_profile_desc_encode_auth()` and
`radiant_profile_sched_init_auth()`), and this profile's schema is the one its shared
test vectors are built on. What remains is a node application that seals its
descriptor, reseals it on every epoch change, and a receiver that gates every
reading on its own verdict; no `0x61` node exists yet. That is the honest
position and it is preferable to a profile that ships sooner and is wrong in the
field.

**This rule is CGM's because CGM is the profile in this document that needs
it, not because CGM is special.** Any future `0x60` recipe whose reading has a
direct physiological consequence — blood pressure (ANT+ device type `0x12`,
which this project does not implement or decode; no reference section exists
for it because its page layout was not found anywhere verifiable) is the
obvious next candidate — inherits this section's reasoning and its rules
without needing its own restatement. A recipe that meets the "wrong reading,
physiological consequence" test and skips `X_AUTH` has not made a different
engineering choice; it has not read this section.

#### The collision risk, recorded rather than solved

**An ANT+ Glucose Device Profile existed as a members-only beta** — ANT+ tech
bulletin, 5 March 2013, "New revision of CGM Profile 1.0_Beta.009". It never
reached a public 1.0, it is absent from the public device profile list and from
the Android ANT+ plugin's `DeviceType` enum, and **its device type number could
not be verified**.

So `0x61` is claimed knowing that an unpublished 2013 allocation could be
anywhere in the space, including here. Nothing reduces that risk to zero. What
bounds it is the registry's standing rule: a receiver treats a device type as a
hint, the descriptor carries an envelope version and a schema id, and a receiver
that decodes on device type alone has no defence against a collision — which is
the receiver's bug. A foreign profile's bytes will not parse as a valid
descriptor set, and with `X_AUTH` mandatory they will not verify either.

### 5.2 Smart fan, device type `0x62` (withdrawn)

**Withdrawn on 2026-12-18.** The smart fan of 2026-08-11 put a fan on the
`0x60` envelope with page `0x10` commands, no BLE service and only
recommended authentication. Nothing implemented it and no device ever sent
it, so the owner ruled that it be deleted and that `0x62` be kept for the
**fan kind of the Equipment Component Service**: section 3.27 here, and
[radiant-future-components.md](radiant-future-components.md) section 12.
The design rule this section established is kept there: the head unit runs
the control loop, and the fan holds no thresholds and hears no heart rate.
The Matter fan of [radiant-bridge.md](radiant-bridge.md) §8.4a is a
different fan and is unchanged.

---

## 6. `0x60` schema recipes

A recipe is a **published field set on device type `0x60`**: the same envelope,
no device type of its own, no registry claim, no receiver change. A node
implements one by putting these fields in its descriptor. A receiver that
recognises the schema id can name the node; a receiver that does not still
decodes every value, because the descriptor says what they are.

**Recipes are not normative in the way sections 3 and 5 are.** They are the
settled-enough form of a field set, published so that two implementers of the
same sensor produce the same descriptor. Section 7's promotion bar is how one
becomes a device type.

### 6.1 Apparent wind

The registry already recorded this one under "not claimed, and why" — it ships on
`0x60` first, and a device type is worth claiming once its fields have settled.
This recipe is that first ship, not a claim.

| Field id | Quantity | Type | Acc | Signed | Width | Exp | Page | Bit offset |
|---|---|---|---|---|---|---|---|---|
| `0x01` | apparent wind speed | `0x16` | no | no | 12 | -2 | `0x01` | 0 |
| `0x02` | apparent wind yaw angle | `0x18` | no | **yes** | 12 | -3 | `0x01` | 12 |
| `0x03` | differential (pitot) pressure | `0x12` | no | **yes** | 16 | -1 | `0x01` | 24 |
| `0x04` | sensor status | `0x40` | no | no | 4 | 0 | `0x01` | 40 |
| `0x05` | static pressure | `0x12` | no | no | 20 | 0 | `0x02` | 0 |
| `0x06` | air temperature | `0x10` | no | no | 12 | -1 | `0x02` | 20 |
| `0x07` | relative humidity | `0x11` | no | no | 8 | 0 | `0x02` | 32 |
| `0x08` | air distance | `0x34` | **yes** | no | 24 | 0 | `0x03` | 0 |

- **Speed is 0.01 m/s over 0..40.95 m/s**, and the unit is m/s and not "0.01 m/s
  or kph" — the drafted line offered a choice, and a unit a sender picks is not a
  unit.
- **Yaw is 0.001 rad**, about 0.057°, signed over ±4.095 rad. The drafted 1° in an
  int16 was wrong twice: ±180° needs 9 bits, and CdA work needs far better than a
  degree.
- **Air density is deleted.** It is computed from static pressure, temperature and
  humidity, all three of which are now published. A node that publishes only the
  density it computed has thrown away the inputs and given the receiver a number
  it cannot check or recompute — rule 6 of section 1.
- **Differential pressure is published raw**, signed, 0.1 Pa. Dynamic pressure at
  15 m/s is about 138 Pa. This is the field that makes field recalibration and
  zero-offset correction possible, and the drafted profile had no equivalent.
- **Air distance is the accumulating partner** section 5 of
  `docs/radiant-telemetry.md` requires: speed `0x16` integrates to distance
  `0x34`, and the accumulator is what survives a lost packet.

Sensor status: 0 calibrating, 1 ready, 2 blocked or obstructed, 3 fault,
4..14 reserved, 15 not available.

### 6.2 Air quality

| Field id | Quantity | Type | Acc | Signed | Width | Exp | Page | Bit offset |
|---|---|---|---|---|---|---|---|---|
| `0x01` | PM2.5 mass concentration | `0x22` | no | no | 12 | 0 | `0x01` | 0 |
| `0x02` | PM10 mass concentration | `0x22` | no | no | 12 | 0 | `0x01` | 12 |
| `0x03` | CO2 concentration | `0x21` | no | no | 16 | 0 | `0x01` | 24 |
| `0x04` | air temperature | `0x10` | no | no | 12 | -1 | `0x02` | 0 |
| `0x05` | relative humidity | `0x11` | no | no | 8 | 0 | `0x02` | 12 |

Every one of these is an existing vocabulary type, so this recipe adds nothing to
any table. Three fields from the draft are deliberately left out:

- **The composite AQI score and the AQI standard indicator.** AQI is *derived*
  from the concentrations, and the breakpoints change — the US EPA revised the
  PM2.5 breakpoints in 2024. A firmware-computed AQI is a number that goes stale
  in a deployed sensor and can never be corrected, where a receiver-computed one
  is fixed by a software update. The node publishes what it measured.
- **The VOC index.** It is explicitly sensor-vendor-specific and therefore not
  comparable between two sensors, which is the one property a core interoperable
  field must have. A node that wants to publish it uses a vendor-private type in
  `0xF0..0xFF`, which the bridge drops by rule.
- **Ozone and nitrogen dioxide.** Real sensors for both are rare and expensive.
  Nothing stops a node adding them as `0x21` fields — the envelope does not need
  permission — but they are not core.

**Two fields are added, and they matter more than anything dropped.** CO2 is the
most-wanted indoor air number and the draft omitted it entirely. Relative
humidity is not a courtesy: PM mass readings from an optical sensor are
humidity-dependent through hygroscopic particle growth, so **a PM2.5 number
without an RH number alongside it is not comparable to another sensor's**, and a
receiver cannot correct what it was not told.

Rate: an air quality node is the archetypal sparse-mode node. The drafted 2 Hz is
roughly a hundred times what the sensors' own averaging windows support.

### 6.3 Physiological temperature

| Field id | Quantity | Type | Acc | Signed | Width | Exp | Page | Bit offset |
|---|---|---|---|---|---|---|---|---|
| `0x01` | body temperature | `0x10` | no | no | 16 | -2 | `0x01` | 0 |
| `0x02` | sensor placement | `0x40` | no | no | 4 | 0 | `0x01` | 16 |
| `0x03` | measurement quality | `0x24` | no | no | 8 | 0 | `0x01` | 20 |

Temperature is in kelvin at 0.01 K, the vocabulary's canonical unit — 310.15 K is
37.00 °C. The drafted encoding was a u16 at 0.01 °C with a -20 °C offset, which
spans -20 to +635 °C for a quantity whose entire physiological range is 20 to
45 °C, and which invents a second temperature representation for a vocabulary
that already has one.

Placement: 0 core, ingestible; 1 core, calculated from a wearable; 2 skin;
3 tympanic; 4 axillary; 5 oral; 6 generic; 7..14 reserved; 15 not available.

**Measurement quality is the field the draft was missing and the one that
matters most.** A calculated core temperature — the wearable kind, not the pill —
is a model output, and during warm-up or under poor skin contact it is wrong by
degrees while looking entirely plausible. Devices in this class report a
confidence, users are told to ignore readings below it, and a profile without it
publishes a number a receiver cannot qualify.

**The drafted trend field is gone.** Unlike the CGM's, it is a receiver-derivable
smoothing of a 1 Hz signal, and rule 6 of section 1 applies.

#### Why this is not an additive page on ANT+ Environment `0x19`

ADR 0008 permits adding a page number to an ANT+ device type, and `0x19` has a
page-number byte, so the mechanism is available. It is still refused, for a
structural reason rather than a preference:

**Environment page 1 *is* the ambient temperature reading, and the profile has no
placement field of any kind** (section 3.7). So a body-temperature sensor
claiming device type `0x19` has exactly two options, and both are wrong:

- **Emit page 1 with body temperature.** Every existing tempe receiver in range
  then displays 37 °C as the air temperature. The additive-page mechanism
  protects a legacy receiver from pages it does not know; it does nothing about a
  page it *does* know carrying a different quantity than it expects.
- **Omit page 1.** The node is then an Environment sensor that never sends the
  Environment profile's only data page — a broken sensor to every receiver, which
  will report it as a fault rather than as a different kind of device.

There is no third option, and no additive page fixes either. A quantity that
needs a placement field cannot live in a profile that has none.

**ANT+'s own Core Temperature profile, device type `0x7F` (section 3.8), is
prior art for this reasoning rather than a counter-example.** When ANT+ needed
physiological temperature, it did not add a page to Environment either — it
minted a separate device type. That is the same structural answer this section
reaches by a different vehicle (a `0x60` recipe instead of a device type,
because section 5's promotion bar has not been met by anything here yet). Its
own page 0 carries a data-quality field, independently arriving at the same
field this recipe carries for the same reason: a calculated core temperature is
a model output that can be wrong during warm-up, and a receiver needs to be told
when to distrust it.

### 6.4 Presence lock

This is the drafted immobilizer profile with its premise and its cryptography
both removed. What survives is small, and that is the finding.

| Field id | Quantity | Type | Acc | Signed | Width | Exp | Page | Bit offset |
|---|---|---|---|---|---|---|---|---|
| `0x01` | lock state | `0x05` | no | no | 2 | 0 | `0x01` | 0 |
| `0x02` | vehicle speed | `0x16` | no | no | 12 | -2 | `0x01` | 2 |

Lock state: 0 unlocked, 1 locked, 2 alarm triggered, 3 not available. Commands
use page `0x10` command **`0x04` set mode / enum** against field `0x01`, with the
existing sequence number, epoch-covered tag, idempotency rule and acknowledge
page. **No rolling code, no key id, no challenge nonce, no bespoke command page.**

Three normative rules, and they are the whole profile:

1. **A node changes lock state only on an authenticated command.** It **must
   not** change state on the loss of a receiver, a beacon, or any other presence
   signal. The drafted design auto-locked when an ANT signal went away, and this
   project has *measured* its own link rather than assuming it: a **~0.4 % loss
   floor** characterised in `docs/evidence/spike-b-results.md`, plus the drop and
   re-acquire behaviour of a tracking receiver in `docs/radiant-telemetry.md`
   section 8. An immobilizer built on "the signal stopped" engages on a normal
   dropout, and the dropouts are not rare.
2. **A node must refuse to engage while the vehicle is moving.** Field `0x02`
   exists for this and is required on any node that can immobilize. The command
   is rejected with result code `0x06` (busy) while speed is non-zero. A motor
   cut-off on a moving bicycle is an injury, not a security feature.
3. **Presence-based unlocking is the receiver's job, not the node's.** A watch or
   phone that wants to unlock on approach issues a real, authenticated,
   idempotent command. That keeps the entire trust decision in a place where a
   user can see it and a log can record it, and it means a dropout unlocks
   nothing and locks nothing.

**The privacy cost is stated because it is the profile's worst property.** A node
that broadcasts "I am locked" at 1 Hz on a stable device number lets anyone with
a receiver scan a bike rack for locked bikes and follow one across sessions. The
device-number rules of `docs/profile-registry.md` and the page 80/81/82 privacy
rules apply here with more force than anywhere else in this document, and a
deployment that cannot accept a discoverable beacon should not run this recipe at
all.

---

## 7. Considered and not pursued

The reasoning behind each entry, the drafted field lists and the vendor
sources are in
[evidence/device-profiles/not-pursued.md](evidence/device-profiles/not-pursued.md).

### 7.1 E-bike / smart commuter

- **ANT+ LEV `0x14` already is this profile** (section 3.6). It carries battery
  state of charge, assist level, remaining range, motor and battery
  temperature, lights, error codes, odometer, battery voltage, charge cycles,
  gear state, throttle, turn signals, regen level and an acknowledged command
  page.
- **The gap is rider power, motor power in watts, walk assist and charger
  state.** Rider power is ANT+ Bicycle Power `0x0B` on a second channel. Motor
  power is partly LEV's % assist (`motor / (motor + rider)`).
- **The rest is one additive page on `0x14`**, `0xFB`, under ADR 0008. It is
  specified provisionally in section 3.6 and waits for a builder with an
  e-bike to verify against. Walk assist is reported there, never commanded.
- **Two drafted encodings were errors:** `int8` cannot hold −40 °C to +215 °C
  (that is a u8 with a −40 offset), and an unsigned u16 motor power cannot
  express regenerative braking.

### 7.2 Water sports / rowing and paddling

- **On-water paddling uses existing profiles.** Shipping sensors report stroke
  rate as ANT+ Bike Cadence `0x7A` or power as ANT+ Bicycle Power `0x0B`, and
  work with every head unit. A paddle sensor should do the same (a stroke is a
  crank revolution) and put anything paddling-specific on a `0x60` channel
  alongside. This project blesses no field set for that, because it has no
  paddle sensor to settle one against.
- **Indoor rowing is FE-C `0x11`**, equipment type 22, page 22 (stroke count, a
  u8 accumulator; cadence; instantaneous power). The "22, 22" is from
  Concept2's documentation, not a primary ANT+ spec, and is not a general
  FE-C numbering rule. Confidence medium.
- **Not recommended to anyone who builds one:** distance per stroke (a paddle
  sensor has no distance reference), stroke rate as a field (derivable from the
  accumulating stroke count), and slip / wash as a percentage (no
  vendor-independent definition).

### 7.3 The promotion bar

A recipe becomes a device type when, and only when:

1. A real node ships it on `0x60` and the field set has not changed for two
   further releases.
2. A receiver can state what it gains from recognising the type **before**
   decoding a descriptor. "It would be tidier" is not that.
3. The registry's collision check has been repeated at claim time, not reused
   from the proposal.

`0x61` and `0x62` were claimed against criterion 2 alone, which is a departure
recorded here rather than hidden: neither has shipped. If either fails to ship,
the registry's rule is that the row stays with its status changed and the number
is not recycled. `0x62` is the one exception, by owner ruling (2026-12-18): no
device ever sent the smart fan, so nothing can be misread, and the number went
to the fan kind of the Equipment Component Service (section 3.27).

---

## 8. Where the code lives

| File | What it is |
|---|---|
| `radiant/src/profiles/radiant_profile_hr.c` | ANT+ heart rate `0x78` |
| `radiant/src/profiles/radiant_profile_power.c` | ANT+ bicycle power `0x0B`, transmit side |
| `radiant/src/profiles/radiant_profile_power_decode.c` | ANT+ bicycle power page `0x10`, receive side — its own translation unit so a receiver does not link a transmitter (§3.1) |
| `radiant/src/profiles/radiant_profile_fec.c` | ANT+ fitness equipment `0x11`, pages 16 and 25, decode only (§3.16) |
| `radiant/src/profiles/radiant_profile_fec_tx.c` | ANT+ fitness equipment `0x11`, the **transmit** half: a treadmill's pages 16, 17, 18, 19, 54 and 71, plus decoders for control pages 48–51, 55 and 70 (§3.16) |
| `radiant/src/profiles/radiant_profile_sdm.c` | ANT+ stride-based speed and distance `0x7C`, pages 1, 2, 3, 16 and 22 (§3.17) |
| `radiant/src/profiles/radiant_profile_scale.c` | ANT+ weight scale `0x77`, legacy page codecs and broadcast schedule (§3.19) |
| `radiant/src/profiles/radiant_profile_env.c` | ANT+ Environment `0x19`, pages 0 and 1, decode only (§3.7) |
| `radiant/src/profiles/radiant_profile_common.c` | Common pages 80, 81, 82 (encode) and 84 (decode) — two provenances, kept separate (§3.4) |
| `radiant/src/profiles/radiant_profile_rd.c` | ANT+ running dynamics `0x1E` (§3.13) |
| `radiant/src/profiles/radiant_profile_controls.c` | ANT+ controls `0x10`, command surface only (§3.14) |
| `radiant/src/profiles/radiant_profile_tracker.c` | ANT+ tracker `0x29` (§3.15) |
| `radiant/src/profiles/radiant_profile_radar.c` | ANT+ bike radar `0x28`: codecs and a master (§3.18) |
| `radiant/src/bridge/radiant_radar_adapter.c` | Bike radar onto the sample bus: nearest target, threat, the 2 s target timeout (§3.18) |
| `radiant/src/profiles/radiant_profile_lev.c` | ANT+ light electric vehicle `0x14` (§3.6) |
| `radiant/src/profiles/radiant_profile_bsc.c`, `radiant_profile_bsc_tx.c` | ANT+ bike speed and cadence `0x79`/`0x7A`/`0x7B`: codec and calculator, and the master (§3.3) |
| `radiant/src/profiles/radiant_profile_shift.c` | ANT+ shifting `0x22` (§3.20) |
| `radiant/src/profiles/radiant_profile_light.c`, `radiant_light_controller.c`, `radiant_light_master.c`, `radiant_light_sync.c`, `radiant_light_beacon.c` | ANT+ bike lights `0x23`/`0x24`: codecs, the controller, the light and the group sync with its beacon `0x68` (§3.21) |
| `radiant/src/profiles/radiant_profile_actuator.c`, `radiant_act_auth.c`, `radiant_act_core.c`, `radiant_act_controller.c` | The Equipment Component Service's common pages, keys and tags, component core and controller side |
| `radiant/src/profiles/radiant_act_<kind>.c` | One file for each kind of component: `dropper`, `suspension`, `brake`, `aero`, `tire`, `fan`, `strength`, `shifting` (§3.22-3.29) |
| `radiant/src/profiles/radiant_profile_provenance.c`, `radiant_profile_provenance_scale.c` | Device provenance, for power and for a weight scale ([specification](radiant-provenance-spec.md)) |
| `radiant/src/profiles/radiant_profile_sched.c`, `radiant_profile_schedule.c` | Which page goes in the next message, and the descriptor schedule |
| `radiant/src/profiles/radiant_profile_compat.c` | The RadiANT pages inside an ANT+ profile (§3.5) |
| `radiant/src/bridge/radiant_*_adapter.c` | Each decoded profile onto the sample bus |
| `radiant/src/profiles/radiant_profile_telemetry.c` | The `0x60` envelope that the schemas of sections 5.1 and 6 use |
| `radiant/src/profiles/radiant_profile_bits.c` | The MSB-first packer whose vectors are the shared contract |
| `tools/ant_pages.py` | All of the above, mirrored, plus the field-type vocabulary |

A capture of the C stream is committed as `tools/vectors/compat-hr.antcap` and
`tools/vectors/compat-power.antcap`, and `tools/test_compat_capture.py` decodes
every message with the Python encoders and re-encodes it, asserting the bytes
come back identical. A table in section 3 that disagreed with either
implementation therefore fails a test rather than sitting in a document.

No image here sends the schemas of sections 5.1 and 6 yet. They are schemas for
a codec that already exists, which is the point of section 1.

---

## 9. The rest of the official ANT+ profile list

**Not implemented, not decoded, not registered, not machine-checked.** This
table exists so that a reader of this document sees the whole landscape in one
place rather than concluding — wrongly — that a profile's absence from
sections 1–8 means this project overlooked it or considers it out of scope. It
did not, and it does not. Nothing here is a claim: `docs/profile-registry.md`'s
own stated policy is that it records only device types this project
implements, decodes, or has a documented reason to depend on, and that policy
is correct and unchanged. Before building against or claiming any of these,
verify independently against `thisisant.com/developer/ant-plus/device-profiles`
and the registry's own claim process — a number below is "what research turned
up," not "what is safe to build on."

The profiles this project actually has depth on — implemented, decoded, or with
their own reference-only section because a design decision depends on them —
are in the table for completeness of the picture, cross-referenced rather than
repeated. Two rows moved out of "not implemented" in the package that added the
Environment, FE-C and common-page-84 decoders; **the confidence column moved
with them**, from converging open-source evidence to the primary document, which
is the change that matters more than the depth column did.

| Device type | Name | Depth here | Confidence |
|---|---|---|---|
| `0x0B` | Bicycle Power | Implemented (encode) | — |
| `0x10` | Controls | Implemented (command surface only), §3.14 | — |
| `0x11` | Fitness Equipment (FE-C) | Implemented (decode and encode), §3.16 | community |
| `0x12` | Blood Pressure | Not implemented; forward-noted §5.1 as the next profile that would inherit CGM's mandatory-`X_AUTH` rule | community + open-source, type only — no page layout found anywhere |
| `0x13` | Geocache | Not implemented | community |
| `0x14` | Light Electric Vehicle | Implemented (encode and decode), §3.6 | primary spec |
| `0x19` | Environment | Decoded (pages 0 and 1), §3.7 | primary spec |
| `0x1E` | Running Dynamics | Implemented, §3.13 | — |
| `0x29` | Tracker (Asset Tracker) | Implemented, §3.15 | — |
| `0x1F` | Muscle Oxygen | Not implemented |  |
| `0x22` | Shifting | Implemented (codecs, leader, sim), §3.20; no bridge by owner decision | primary spec (Shifting Rev 2, May 2024, API level 1) |
| `0x23` | Bike Lights | Implemented (codecs, adapter), §3.21; dongle row behind `CONFIG_ANT_DONGLE_BIKE_LIGHTS`, default n | primary spec (D00001621 Rev 2.0, deprecated) + on-air verified (three Garmin units, Edge) |
| `0x24` | Bike Lights, shared channel (main light to secondary lights) | Codecs (shared layout), the light side's shared master and slave (`radiant_light_master`, `apps/bike_light`), §3.21 | primary spec (D00001621 Rev 2.0, deprecated): a shared master/slave channel opened between lights, not by a display |
| `0x28` | Bike Radar | Implemented (codecs, master, adapter), §3.18 | primary spec + on-air verified (three Garmin units) |
| `0x30` | Tire Pressure Monitor | Not implemented | open-source only |
| `0x73` | Dropper Seatpost | The ANT+ profile is not implemented. RadiANT uses the number for its own Dropper Seatpost V2, implemented, dual-radio, not compatible with the old document (§3.22, [radiant-actuator.md](radiant-actuator.md); [profile-registry.md](profile-registry.md#radiant-v2-redefinitions)) | primary spec (D00001638 Rev 1.0, deprecated) |
| `0x74` | Suspension | The ANT+ profile is not implemented. RadiANT uses the number for its own Suspension V2, implemented, dual-radio, not compatible with the old document (§3.23, [radiant-actuator.md](radiant-actuator.md); [profile-registry.md](profile-registry.md#radiant-v2-redefinitions)) | primary spec (D000001612 Rev 2.0, deprecated) |
| `0x77` | Weight Scale | Implemented, §3.19 | — |
| `0x78` | Heart Rate | Implemented, §3.2 | — |
| `0x79`/`0x7A`/`0x7B` | Bike Speed and Cadence family | Implemented (decode + calculator, C and Python; C master `radiant_profile_bsc_tx`), §3.3; bridge adapter; dongle row for `0x7B` only, behind `CONFIG_ANT_DONGLE_BIKE_SPEED`, default n | — |
| `0x7C` | Stride-Based Speed and Distance | Implemented (encode)|
| `0x7F` | Core Temperature | Not implemented, reference-only §3.8 | vendor code |
| unverified | Multi-Sport Speed and Distance | Real profile, confirmed via the official list; **device type number could not be verified from any source worth trusting** — a single low-quality search result claimed `15` and is explicitly not transcribed here | unverified |
| unverified | Racquet | Real profile, device type not found | unverified |
| unverified | Extended Display (marketed as "Varia Vision") | Real profile, device type not found | unverified |
| `0x10` on the Garmin Developer network | Ranging | Not pursued. A Garmin profile, not ANT+: Garmin Developer network key, RF 66 (2466 MHz). Its `0x10` does not collide with Controls `0x10`, which lives on the ANT+ network | primary spec (D0001697 Ranging 1.0, deprecated) |
| n/a | Sync | Governs ANT-FS file-transfer session behaviour rather than broadcasting sensor data; not a device-type profile in the sense every other row is | — |

**Reading the confidence column.** "Primary spec" and "vendor code" mean a
claim traceable to the manufacturer or to Garmin's own document — the same
standard section 3.6 and 3.8 hold themselves to. "Open-source only" means a
third-party decoder (`openant` and similar) asserts the number with no
corroborating second source — real enough to avoid colliding with by accident,
not real enough to build a receiver against without independent verification.
"Unverified" means exactly what it says: the profile is real, its device type
is not confirmed here, and this document is not the place that number will
come from.
