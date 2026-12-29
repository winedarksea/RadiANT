# The RadiANT device type and page registry

Checked by: `scripts/check_profile_registry.py`, run with the NCS toolchain's
Python interpreter (there is no system Python in this project). It fails on a duplicate device type, a duplicate or overlapping page within a
type, a missing or empty required column, a device type outside 1..127, a value
outside a column's vocabulary, a page claimed here but not in
`docs/radiant-telemetry.md`'s page map (or the reverse), and a period that
disagrees with `tools/ant_pages.py`.

---

## Why this file exists

Garmin ran the ANT+ device type and page allocation until 30 June 2025, when
the membership and certification programs closed. Allocation is the one piece
of that role that genuinely needs a successor: two independent projects that
both pick device type `0x60` produce receivers that decode each other's frames
into confident nonsense, and there is no error to catch it — the CRC passes,
the channel opens, the numbers are just wrong.

A file in a public repository plus a pull-request queue is the cheapest
legitimate successor. It is not authoritative in the way Garmin's list was. It
is a **coordination point that costs nothing and works if people use it**, and
the alternative is no coordination at all.

## The collision risk, stated honestly

**Garmin has stopped allocating. "Stopped" is not "guaranteed never."**

This registry cannot reserve anything against Garmin. If Garmin resumes
allocation, or if an allocation made before the shutdown is simply not publicly
visible, a type claimed here can collide with an official one. Three things
reduce the damage and none of them eliminate it:

1. Claim from the recommended range below, which is where public evidence of
   ANT+ allocation is thinnest.
2. A receiver must treat a device type as a *hint*, not a proof. RadiANT's
   descriptor page carries an envelope version and a schema id precisely so
   that a receiver can notice it is looking at something it does not
   understand. A receiver that decodes on device type alone has no defence
   against a collision, and that is the receiver's bug.
3. Record everything here, including third-party claims, so that a collision is
   discoverable by reading one file.

The registry does **not** enumerate Garmin's full allocation list. Only the
types this project implements or decodes are recorded below as
`ant-plus-reserved`. Before claiming a type, check it against the ANT+ device
profile list as well as against this file; absence here is not evidence of
availability.

## Recommended claim range

| Range | Use |
|---|---|
| `0x01-0x2F` | Dense with ANT+ allocations. Do not claim. |
| `0x30-0x5F` | Sparse ANT+ allocations. Claim only after checking. |
| **`0x60-0x6F`** | **Recommended.** No public evidence of ANT+ allocation. |
| `0x70-0x76` | Sparse. Claim only after checking. |
| `0x77-0x7C` | Dense with ANT+ allocations (weight scale, HRM, bike speed and cadence, SDM). Do not claim. |
| `0x7D-0x7E` | Available, but adjacent to the block above. |
| `0x7F` | **Taken.** ANT+ Core Temperature. Do not claim. |

Device type is **7 bits — the MSB is the pairing bit — so the space is 1..127
(`0x01..0x7F`)**, and `0x00` is not a device type. That leaves a substantial
unallocated range even after Garmin's.

## How to claim

1. Open a pull request against **this file**.
2. Add one row to the device-type table and one row per page to the page table.
3. Fill every column. `scripts/check_profile_registry.py` rejects an empty one.
4. **First merged wins.** Not first opened, not first announced — first merged,
   because that is the only event with an unambiguous timestamp that both
   parties can see.
5. A claim with no public page schema is not a claim. The `Schema` column must
   point at a document, a header, or a decoder somebody else can implement
   against.

Withdrawing a claim leaves the row in place with status changed and the date
kept. A retired type is not recycled; the space is large and confused
deployments are expensive. (`0x62` is the one exception, by owner ruling of
2026-12-18: the smart fan it named was never sent by any device.)

**Status `provisional`** (actuator plan Phase 1, 2026-12-18) is a claim made
during the beta for a type of the Equipment Component Service. It reserves
the number and publishes the v1 bytes so that prototypes can use them; it may
be withdrawn; it becomes `radiant` when the beta ends. A `provisional` type
partitions its pages and reserves `0x24-0x2F` for the security envelope (its
`0x20-0x23` are the common command pages, `docs/radiant-actuator.md`
decision 43). Its page map is cross-checked like a `radiant` type's.

## Device numbers: the provisioning rule

A device type is claimed here. A device **number** is not — it is per-unit, and
this section is the rule for choosing one. It applies to **every device type in
this registry, including the ANT+ compatible ones**, which is deliberate: those
are the types with a real anonymity set, so they are where the rule buys the
most.

**Tier 0, and it is the default. A RadiANT node derives its 16-bit device number
randomly at first provisioning and persists it.** `tools/ant_identity.py
provision` generates one.

This is not a security feature. It is a correction: on an ANT+ sensor the device
number is typically a **factory serial**, so it ties the node to a purchase
record, a warranty, and a previous owner, and anyone in range can follow it
across sessions and locations. Encryption never touched this — the number is
outside the payload because the receiver's hardware filter has to match on it.
Sell or gift a Tier 0 sensor and it is genuinely a different device.

**Zero UX change: no receiver ever loses a sensor**, which is the whole reason
this can be the default. The number is chosen once, at provisioning, and never
moves while a channel is open.

**Exception: bike lights (owner ruling, 2026-12-26).** A light (types `0x23` and
`0x24`) may make its number from its chip's own ID and store nothing. One build
then serves every light, and a light keeps its number through a full erase. The
cost is what the rule above avoids: the number stays with the light for life, so
a new owner has the same one, and whoever hears it can tell it is the same light.
Its page 81
sends the same 16 bits as its serial number, so that adds nothing. [The bike light](../apps/bike_light/README.md#the-device-number)
does this.

Two further tiers are **opt-in and off by default** — re-roll on explicit user
action, and re-roll at every power-up. `docs/radiant-security.md` section 4 is
normative for them, including the cost Tier 2 imposes on standard receivers.
`docs/decisions.md#adr-0006` records why
continuous per-epoch rotation was rejected rather than deferred.

**The 16-bit birthday bound is real and is not new.** Collisions become likely
around 300 devices in range. ANT+ already lives with that — device type and
transmission type have to match as well — and a random number is no worse than a
sequential serial here, only differently distributed.

**And the rule that matters more than any of this:** a node with a privacy
posture must emit page 81 with `serial = 0xFFFFFFFF`, suppress page 82 or zero
its operating time, and report a generic manufacturer, model and revision in
page 80. A 32-bit globally unique serial broadcast in the clear every 30 seconds
is strictly more identifying than the device number, and it is unaffected by any
re-roll. A node that re-rolls its device number and keeps broadcasting its
serial has not changed identity; it has added a field.

## The two schedule-splitting opt-ins

Two columns exist because they are the things a *consumer* of a device type has
to know before it opens a channel, and neither is visible from the frame:

- **LR PHY** — the type uses the RadiANT long-range PHY: **Bluetooth LE Coded**,
  with the coding rate named in the cell. A long-range channel cannot share the
  merged RF 57 RX window, so every one of them splits the receiver's radio
  schedule the way a separate network would have. This is why it is a per-type
  opt-in and not a mode. See [ADR 0007](decisions.md#adr-0007).
- **Adaptive freq** — the type's nodes may operate off RF 57, moving to a
  quieter index on a countdown announced in page `0x13`. Same window-splitting
  cost: an off-57 channel cannot join the merged RF 57 window.

  **Corrected 2026-08-11 by [ADR 0012](decisions.md#adr-0012).**
  This bullet previously read "Discovery and pairing stay on RF 57 so a
  searching receiver still finds every node, but data lives wherever the node's
  descriptor says", copied from ADR 0005 axis 5. The first half is true and
  permanent — **the search sweep is 1 M on RF 57 forever** and no frequency axis
  multiplies it. The second half claims more than the mechanism delivers: a node
  that has moved is not transmitting on RF 57 at all, so a *wildcard* sweep does
  not find it. It is re-acquired from the descriptor a receiver already holds,
  from the sync handoff of page `0x12`, or from the bounded retry list ADR 0012
  publishes — at most five named indices, which is not a sweep and does not
  touch the sweep's "certain within one sweep" guarantee.

**`Adaptive freq`** is `no`, `yes`, or `per-node` (the node announces it in a
descriptor, so a consumer must be prepared for either).

**`LR PHY` carries a coding rate, not a yes.** The previous line of this
document predicted that `yes` would not be enough and named the vocabulary that
would replace it; ADR 0007 built the PHY and this is that replacement, using
those same names rather than a second set:

| Cell | Meaning |
|---|---|
| `no` | 1 M GFSK only. Every ANT+ compatibility type, permanently. |
| `s8` | LE Coded S=8, 125 kbit/s. The one rate this project implements. |
| `s2` | LE Coded S=2, 500 kbit/s. Defined in the vocabulary, deliberately **not** implemented — no build will transmit it. |
| `per-node` | The node announces its rate in the descriptor's schedule block; a consumer must read it before budgeting a window. |

The reason the cell is not `yes` is that a consumer cannot size a receive window
from "long range": at eight bytes an S=8 frame is ~1.3 ms against ~150 µs at
1 M, which is the difference between a slot that fits and one that does not.

On the wire the same vocabulary is three bits in the schedule block — `0`
uncoded (1 M), `1` LE Coded S=8, `2` LE Coded S=2, `3..7` reserved — see
`docs/radiant-telemetry.md` section 6, `TLM_CODING_*` in `tools/ant_pages.py`
and `enum radiant_profile_sched_coding` in `include/radiant/radiant_profile_schedule.h`. Those are
one vocabulary and not three, and `scripts/check_profile_registry.py` enforces
the column against it.

A consumer reading `no` in both columns knows the type is on the merged RF 57
window and costs nothing extra.

---

## Device types

<!-- radiant-registry: device-types -->

| Type | Name | Status | Claimant | Date | Period | LR PHY | Adaptive freq | Notes |
|---|---|---|---|---|---|---|---|---|
| `0x0B` | Bicycle Power | ant-plus-reserved | Garmin / ANT+ | 2025-06-30 | 8182 | no | no | Implemented in `tools/ant_pages.py`; byte-exact to Garmin's profile |
| `0x10` | Controls | ant-plus-reserved | Dynastream / Garmin | 2025-06-30 | 8192 | no | no | Implemented in `tools/ant_pages.py` and `radiant/src/profiles/radiant_profile_controls.c`; pages `0x10` (Audio/Video Command) and `0x49` (Generic Command) only. **Scoped to the command surface** — the peripheral-enumeration pages (1, 2, 5, 7, 8, 17, 20, 70, 72) and text transfer are not implemented; see `docs/device-profiles.md` 3.14. **One sequence counter is shared across both page types**, not one per page |
| `0x11` | Fitness Equipment (FE-C) | ant-plus-reserved | Garmin / ANT+ | 2025-06-30 | 8192 | no | no | **Decoded and encoded.** Receive: `radiant/src/profiles/radiant_profile_fec.c`, pages `0x10` and `0x19`. Transmit: `radiant/src/profiles/radiant_profile_fec_tx.c`, a treadmill's pages `0x10`, `0x11`, `0x12`, `0x13`, `0x36`, `0x47` plus decoders for the control pages `0x30`–`0x33`, `0x37` and `0x46`. **Two translation units on purpose** — a receiver links the decoder and a treadmill links the encoder, the same split `radiant_profile_power_decode.c` makes. `docs/device-profiles.md` 3.16 |
| `0x14` | Light Electric Vehicle (LEV) | ant-plus-reserved | Garmin / ANT+ | 2025-06-30 | 8192 | no | no | **Implemented** in `radiant/src/profiles/radiant_profile_lev.c` — pages `0x01`, `0x02`, `0x22`, `0x03`, `0x04`, `0x05`, `0x10` and the request page `0x46`, encode and decode, plus the Table 6-1 travel-mode mapping, the LEV master and the display side. Decoded in `tools/ant_pages.py`. **The common pair rides every 20th channel period, not the 119/120-of-121 cadence** `radiant_profile_sched.c` implements, so it takes the client seam as FE-C does. `docs/device-profiles.md` 3.6. **This is why no e-bike type is claimed** |
| `0x19` | Environment | ant-plus-reserved | Garmin / ANT+ | 2025-06-30 | 65535 | no | no | **Decoded** in `radiant/src/profiles/radiant_profile_env.c` — pages 0 and 1, receive only. Temperature only, and it has **no sensor placement field**, which is why physiological temperature is a `0x60` recipe rather than an additive page here. **Two periods, not a default and an alternate**: 65535 (0.5 Hz) and 8192 (4 Hz), both legal, page 0 declaring which a given sensor uses — so a receiver must try both. Not in `tools/ant_pages.py`. `docs/device-profiles.md` 3.7 |
| `0x1E` | Running Dynamics | ant-plus-reserved | Garmin / ANT+ | 2025-06-30 | 4096 | no | no | Implemented in `tools/ant_pages.py` and `radiant/src/profiles/radiant_profile_rd.c`; pages `0x00`, `0x01`, `0x10`, `0x20`, `0x4A`. **Two periods**: 4096 (8 Hz) for a standalone pod, 8070 for the RD channel an HR-RD strap opens beside its heart-rate channel — both below. **Byte 0 is the whole page number; there is no page-change toggle**, unlike `0x78`. `docs/device-profiles.md` 3.13 |
| `0x22` | Shifting | ant-plus-reserved | Garmin / ANT+ | 2026-12-11 | 8192 | no | no | Implemented in `tools/ant_pages.py` and `radiant/src/profiles/radiant_profile_shift.c`; pages `0x01`-`0x05`, `0x46`, `0x4E`, `0x4F`, `0x52`. Shifting Rev 2, API level 1. Multi-component common pages 78/79 replace 80/81. No bridge by owner decision. `docs/device-profiles.md` 3.20 |
| `0x23` | Bike Lights | ant-plus-reserved | Garmin / ANT+ | 2026-12-11 | 4084 | no | no | Implemented in `tools/ant_pages.py` and `radiant/src/profiles/radiant_profile_light.c`; pages `0x01`-`0x06`, `0x10`-`0x13`, `0x20`-`0x23`, `0x46`, decode and encode; `radiant_light_adapter.c` publishes the light. Bike Lights Rev 2.0 (deprecated). Cross-checked on air against three Garmin units and an Edge. **A main light relays its secondaries' page 1 on its own channel**; page 9 (RearVue) and `0xF3` are heard and not interpreted. RadiANT's own `0xFA` (group sync on/off) is in the page table below; the sync itself is device type `0x68`. `docs/device-profiles.md` 3.21 |
| `0x24` | Bike Lights, shared channel | ant-plus-reserved | Garmin / ANT+ | 2026-12-11 | 4084 | no | no | The channel a main light opens for its secondaries: shared bidirectional master, 1-byte address, ttype low nibble 6. **Bytes 0 and 1 swap** relative to `0x23` (light index first); codecs convert (`lgt_to_shared` / `lgt_from_shared`). `radiant_light_master` opens it as a main light (shared master) or a secondary (shared slave); page `0xF8` is RadiANT's network clock. `docs/device-profiles.md` 3.21 |
| `0x28` | Bike Radar | ant-plus-reserved | Garmin / ANT+ | 2026-11-25 | 4084 | no | no | Implemented in `tools/ant_pages.py` and `radiant/src/profiles/radiant_profile_radar.c`; pages `0x01`, `0x02`, `0x30`, `0x31`, `0x46`, `0x57`. Cross-checked on air against three Garmin units (Varia RTL510, RTL515, RearVue 820). **A combined radar/tail light also opens Bike Lights `0x23` on the same device number.** Targets are not guaranteed sorted; threat 0 means no target. `docs/device-profiles.md` 3.18 |
| `0x29` | Tracker (Asset Tracker) | ant-plus-reserved | Dynastream / ANT+ | 2025-06-30 | 2048 | no | no | Implemented in `tools/ant_pages.py` and `radiant/src/profiles/radiant_profile_tracker.c`; pages `0x01`, `0x02`, `0x03`, `0x10`, `0x11`, `0x20`. One tracker reports many assets by a 5-bit **asset index**, not a device number. **Location is split across two pages**: page `0x01` carries latitude's low 16 bits, page `0x02` carries the high 16 bits and all of longitude. `docs/device-profiles.md` 3.15 |
| `0x60` | RadiANT Generic Telemetry | radiant | RadiANT project | 2026-08-08 | per-node | per-node | per-node | The envelope in `docs/radiant-telemetry.md`; period is announced in descriptor frame 0. Implemented in `radiant/src/profiles/` and mirrored in `tools/ant_pages.py`. `LR PHY` is `per-node` from ADR 0007: a `0x60` node may run LE Coded S=8, and announces the rate in its schedule block. `Adaptive freq` is `per-node` from ADR 0012: a `0x60` node may move to a quieter RF index, announcing it in page `0x13` first. A node that switched to private mode is exactly this type |
| `0x61` | RadiANT Continuous Glucose Monitor | radiant | RadiANT project | 2026-08-11 | 65535 | no | no | The `0x60` envelope with a pinned schema; `docs/device-profiles.md` 5.1. **`X_AUTH` is mandatory** — a forged reading has a physiological consequence, so an unverified reading is reported as no reading. Not implemented. **Claimed knowing an ANT+ Glucose profile existed as a 2013 members-only beta whose device type could not be verified** |
| `0x62` | RadiANT Fan | provisional | RadiANT project | 2026-12-18 | 8192 | no | no | Equipment Component Service, kind 8; `docs/radiant-actuator.md` Part 3 and `docs/radiant-future-components.md` section 12. **Provisional**: reserves the number and publishes the v1 bytes; may be withdrawn; final when the beta ends. Page map `docs/device-profiles.md` 3.27. **Reused by owner ruling (2026-12-18)**: it was the `0x60`-envelope Smart Fan, claimed 2026-08-11, which no device ever sent; that profile is withdrawn (`docs/device-profiles.md` 5.2). Implemented in `radiant/src/profiles/radiant_act_fan.c` (`CONFIG_RADIANT_ACT_FAN`) and `apps/equipment` (`EQUIPMENT_KIND_FAN`); the model is `tools/ant_component.py` `Fan` |
| `0x63` | RadiANT Brake | provisional | RadiANT project | 2026-12-18 | 4096 | no | no | Equipment Component Service, kind 3; `docs/radiant-actuator.md` Part 3 and `docs/radiant-future-components.md` section 3. **Provisional**: reserves the number and publishes the v1 bytes; may be withdrawn; final when the beta ends. Page map `docs/device-profiles.md` 3.24. Implemented: `radiant/src/profiles/radiant_act_brake.c` (`CONFIG_RADIANT_ACT_BRAKE`), reference devices 1-2 in `apps/equipment` (`brake_lever.conf`, `brake_abs.conf`) |
| `0x64` | RadiANT Active Aero Element | provisional | RadiANT project | 2026-12-18 | 4096 | no | no | Equipment Component Service, kind 4; `docs/radiant-actuator.md` Part 3 and `docs/radiant-future-components.md` section 4. **Provisional**: reserves the number and publishes the v1 bytes; may be withdrawn; final when the beta ends. Page map `docs/device-profiles.md` 3.25. Implemented: `radiant/src/profiles/radiant_act_aero.c` (`CONFIG_RADIANT_ACT_AERO`), reference devices 3-4 in `apps/equipment` (`aero_helmet_vent.conf`, `aero_panel.conf`) |
| `0x65` | RadiANT Tire Pressure Actuator | provisional | RadiANT project | 2026-12-18 | 4096 | no | no | Equipment Component Service, kind 5; `docs/radiant-actuator.md` Part 3 and `docs/radiant-future-components.md` section 5. **Provisional**: reserves the number and publishes the v1 bytes; may be withdrawn; final when the beta ends. Page map `docs/device-profiles.md` 3.26. Implemented in `radiant/src/profiles/radiant_act_tire.c` (`CONFIG_RADIANT_ACT_TIRE`) and `apps/equipment` (`EQUIPMENT_KIND_TIRE`); the model is `tools/ant_component.py` `Tire` |
| `0x66` | RadiANT Strength | provisional | RadiANT project | 2026-12-18 | 4096 | no | no | Equipment Component Service, kind 6; `docs/radiant-actuator.md` Part 3 and `docs/radiant-strength.md`. **Provisional**: reserves the number and publishes the v1 bytes; may be withdrawn; final when the beta ends. Page map `docs/device-profiles.md` 3.28. Implemented in `radiant/src/profiles/radiant_act_strength.c` (`CONFIG_RADIANT_ACT_STRENGTH`) and `apps/equipment` (`EQUIPMENT_KIND_STRENGTH`); the model is `tools/ant_component.py` `Strength` |
| `0x67` | RadiANT Gear Changer | provisional | RadiANT project | 2026-12-18 | 273 | no | no | Equipment Component Service, kind 7; `docs/radiant-actuator.md` Part 3 and `docs/radiant-shifting.md`. **Provisional**: reserves the number and publishes the v1 bytes; may be withdrawn; final when the beta ends. 273 counts awake, every 30th slot in standby (observers open at 8190). Page map `docs/device-profiles.md` 3.29. Implemented: `radiant/src/profiles/radiant_act_shifting.c` (`CONFIG_RADIANT_ACT_SHIFTING`), reference devices 3-5 in `apps/equipment` (`shifting_rear.conf`, `shifting_front.conf`, `shifting_hub.conf`), levers in `apps/remote` (`shift_lever_*.conf`); the model is `tools/ant_component.py` `GearChanger` |
| `0x68` | RadiANT Light Sync Beacon | radiant | RadiANT project | 2026-12-29 | 12252 | no | no | Group sync across riders for bike lights (`docs/device-profiles.md` 3.21). **Every light sends it with the same channel ID**: device number `0x5247`, transmission type 5; the sender's own number is in the page. So a radio that matches one address at a time hears every light with one search. Transmit only, a beacon about every 0.6 s at a random time, so there is no period to track; no Equipment Component. **Reserved for this, not yet proven on the air**: tested in simulation only, in no release yet, and the v1 bytes may still change until it has run between lights Implemented in `radiant/src/profiles/radiant_light_beacon.c` and `tools/ant_pages.py` |
| `0x73` | RadiANT Dropper Seatpost V2 | provisional | RadiANT project | 2026-12-18 | 273 | no | no | Equipment Component Service, kind 1; `docs/radiant-actuator.md` Part 3 and section 24 there. **Provisional**: reserves the number and publishes the v1 bytes; may be withdrawn; final when the beta ends. A V2 redefinition of the ANT+ type (below). 273 counts awake, every 30th slot in standby (observers open at 8190). Page map `docs/device-profiles.md` 3.22. Implemented in `radiant/src/profiles/radiant_act_dropper.c` (`CONFIG_RADIANT_ACT_DROPPER`) and `apps/equipment` (`EQUIPMENT_KIND_DROPPER`); the model is `tools/ant_component.py` `Dropper` |
| `0x74` | RadiANT Suspension V2 | provisional | RadiANT project | 2026-12-18 | 273 | no | no | Equipment Component Service, kind 2; `docs/radiant-actuator.md` Part 3 and section 25 there. **Provisional**: reserves the number and publishes the v1 bytes; may be withdrawn; final when the beta ends. A V2 redefinition of the ANT+ type (below). 273 counts awake, every 30th slot in standby (observers open at 8190). Page map `docs/device-profiles.md` 3.23. Implemented: `radiant/src/profiles/radiant_act_suspension.c` (`CONFIG_RADIANT_ACT_SUSPENSION`), the reference fork and shock in `apps/equipment` (`suspension_fork.conf`, `suspension_shock.conf`); the model is `tools/ant_component.py` `Suspension` |
| `0x77` | Weight Scale | ant-plus-reserved | Garmin / ANT+ | 2025-06-30 | 8192 | no | no | Implemented in `radiant/src/profiles/radiant_profile_scale.c`. `docs/device-profiles.md` 3.19 |
| `0x78` | Heart Rate | ant-plus-reserved | Garmin / ANT+ | 2025-06-30 | 8070 | no | no | Implemented in `tools/ant_pages.py`; pages `0x00`-`0x04`. Half and quarter rates below. **Byte 0 bit 7 is a page-change toggle, so page numbers here are 7-bit** |
| `0x79` | Bike Speed and Cadence, combined | ant-plus-reserved | Garmin / ANT+ | 2025-06-30 | 8086 | no | no | Implemented: C decoder + calculator `radiant/src/profiles/radiant_profile_bsc.c`, Python `tools/ant_pages.py`. **No page-number byte** |
| `0x7A` | Bike Cadence | ant-plus-reserved | Garmin / ANT+ | 2025-06-30 | 8102 | no | no | Implemented: C decoder + calculator `radiant/src/profiles/radiant_profile_bsc.c`, Python `tools/ant_pages.py` |
| `0x7B` | Bike Speed | ant-plus-reserved | Garmin / ANT+ | 2025-06-30 | 8118 | no | no | Implemented: C decoder + calculator `radiant/src/profiles/radiant_profile_bsc.c`, Python `tools/ant_pages.py` |
| `0x7C` | Stride-Based Speed and Distance | ant-plus-reserved | Garmin / ANT+ | 2025-06-30 | 8134 | no | no | Implemented (encode) in `radiant/src/profiles/radiant_profile_sdm.c` and mirrored in `tools/ant_pages.py`; pages `0x01`, `0x02`, `0x03`, `0x10` and `0x16`. **The period is 8134, not 8192 and not 8070** — close enough to both to read as a typo, and a receiver told either never opens the channel. **This profile has no `0xFF` invalid convention at all**: an unused field is `0x00` and validity is out of band in page 22 (`0x16`). `docs/device-profiles.md` 3.17 |
| `0x7F` | Core Temperature | ant-plus-reserved | Garmin / ANT+ | 2025-06-30 | — | no | no | Recorded so a claimant does not repeat the search, and because it corroborates `docs/device-profiles.md` 6.3's design decision. Vendor code states period 8192 (4 Hz); the column stays `—` because this project has not implemented the type. Confirmed via two independent vendor/open-source implementations (greenTEG/CoreBodyTemp's own code, `openant`) rather than a primary spec. Fields in `docs/device-profiles.md` 3.8 |

`Period` is the channel period in counts of 1/32768 s, `per-node` when the type
does not fix one, and `—` when this project has not implemented the type and
will not record a number it has not verified. Where a number is present and the
type appears in `tools/ant_pages.py`, the checker asserts they agree.

<a id="radiant-v2-redefinitions"></a>
### RadiANT V2 redefinitions of ANT+ types

Under the 2026-12-14 amendment to [ADR 0008](decisions.md#adr-0008), an ANT+
device type may be redefined as a RadiANT V2 only if it was never really used
in real products **and** its design proved unsuitable. A V2 keeps the type
number, has new pages, and is not compatible with the old document (the V2
types of the Equipment Component Service keep none of the old page numbers:
`docs/radiant-actuator.md` decision 10). Every V2 type is listed here with the reason it
qualifies. Its row in the device-types table above was added when its page map
was frozen (actuator plan Phase 1a, 2026-12-18, status `provisional`).

| Type | Old document | V2 | Why it qualifies |
|---|---|---|---|
| `0x73` (115) | Dropper Seatpost, D00001638 Rev 1.0, deprecated | Dropper Seatpost V2, dual-radio ([radiant-actuator.md](radiant-actuator.md)) | Almost no products used it (Magura's newest dropper moved from ANT+ to Bluetooth). Like every ANT+ profile, its commands carry no authentication, and a post the rider sits on needs it. The 2026-12-14 design review found its page set unsuitable for authenticated, lifecycle-tracked control |
| `0x74` (116) | Suspension, D000001612 Rev 2.0, deprecated | Suspension V2, dual-radio ([radiant-actuator.md](radiant-actuator.md)) | Almost no products used it (Fox Live Valve Neo avoids Bluetooth between components). Like every ANT+ profile, its commands carry no authentication. The 2026-12-14 design review found its page set unsuitable for authenticated, lifecycle-tracked control |

**Counter-example: Tire Pressure `0x30` stays stock ANT+.** Deployed bike
TPMS sensors already broadcast it, so it fails the first test. Its BLE twin is
the SIG TPMS Service `0x1860`, followed as published, and neither side is
realigned to the dual-radio guideline.

<a id="gatt-uuid-aliases"></a>
### GATT UUID aliases

Every RadiANT GATT UUID is the base `CCA4xxxx-D02F-4955-9D18-249D5C55801B`
with a 16-bit alias ([radiant-dual-radio.md](radiant-dual-radio.md) 5.1).
Alias `0x0000` is reserved and `0xF000-0xFFFF` is the manufacturers'. The
checker requires unique aliases and a Data characteristic for every
`provisional` type of the Equipment Component Service.

<!-- radiant-registry: gatt-uuids -->

| Alias | Name | Type | Schema |
|---|---|---|---|
| `0x0001` | Equipment Component Service | service | `docs/radiant-actuator.md` 23.1 |
| `0x0002` | Equipment Component Feature | common | `docs/radiant-actuator.md` 23.7 |
| `0x0003` | Equipment Component Control Point | common | `docs/radiant-actuator.md` 23.3 |
| `0x0004` | Equipment Component Status | common | `docs/radiant-actuator.md` 23.4 |
| `0x0005` | Equipment Component Event | common | `docs/radiant-actuator.md` 23.5 |
| `0x0006` | Reserved | reserved | — |
| `0x0007` | Equipment Controller Call | common | `docs/radiant-actuator.md` 23.8 |
| `0x0110` | Seatpost Data | `0x73` | `docs/radiant-actuator.md` 24.5 |
| `0x0120` | Suspension Data | `0x74` | `docs/radiant-actuator.md` 25.5 |
| `0x0130` | Brake Data | `0x63` | `docs/radiant-future-components.md` 3.12 |
| `0x0140` | Aero Element Data | `0x64` | `docs/radiant-future-components.md` 4.11 |
| `0x0150` | Tire Data | `0x65` | `docs/radiant-future-components.md` 5.14 |
| `0x0160` | Strength Data | `0x66` | `docs/radiant-strength.md` |
| `0x0161` | Strength Attempt Data | `0x66` | `docs/radiant-strength.md` |
| `0x0162` | Strength Set Data | `0x66` | `docs/radiant-strength.md` |
| `0x0163` | Strength Live Data | `0x66` | `docs/radiant-strength.md` |
| `0x0170` | Gear Changer Data | `0x67` | `docs/radiant-shifting.md` |
| `0x0180` | Fan Data | `0x62` | `docs/radiant-future-components.md` 12.15 |

### Permitted channel periods, per compat profile

**A period is the one setting in the compat design that a receiver cannot skip
past.** An unknown page number is ignored; a wrong period means the channel
never opens at all, with no error anywhere that names the period as the cause.
`period` is a manufacturer setting under
`docs/decisions.md#adr-0008`, so the
choice is from a **closed set** rather than a rate somebody picks, and the set
is enumerated here and in `tools/ant_pages.py` where
`scripts/check_profile_registry.py` cross-checks the two.

<!-- radiant-registry: compat-periods -->

| Type | Rate | Period | Approx. | Constant in `tools/ant_pages.py` |
|---|---|---|---|---|
| `0x78` | standard (default) | 8070 | ~4.06 Hz | `HRM_PERIOD` |
| `0x78` | half | 16140 | ~2.03 Hz | `HRM_PERIOD_HALF` |
| `0x78` | quarter | 32280 | ~1.02 Hz | `HRM_PERIOD_QUARTER` |
| `0x0B` | standard (default) | 8182 | ~4.005 Hz | `BPWR_PERIOD` |
| `0x1E` | standalone pod (default) | 4096 | 8 Hz | `RD_PERIOD` |
| `0x1E` | HR-RD strap's run channel | 8070 | ~4.06 Hz | `RD_PERIOD_HR_RD` |
| `0x28` | standard (default) | 4084 | ~8.02 Hz | `RDR_PERIOD` |
| `0x22` | standard (default) | 8192 | 4 Hz | `SHF_PERIOD` |
| `0x23` | standard (default) | 4084 | ~8.02 Hz | `LGT_PERIOD` |
| `0x24` | shared channel | 4084 | ~8.02 Hz | `LGT_PERIOD` |
| `0x68` | only; the channel is opened for each beacon and closed after it | 12252 | ~2.67 Hz on paper; one beacon every 0.4-0.7 s in fact, at a random time | `LGT_BEACON_PERIOD` |
| `0x14` | standard (default) | 8192 | 4 Hz | `LEV_PERIOD` |
| `0x10` | standard (default) | 8192 | 4 Hz | `CTRL_PERIOD` |
| `0x29` | standard (default) | 2048 | 16 Hz | `TRK_PERIOD` |
| `0x11` | standard (default) | 8192 | 4 Hz | `FEC_PERIOD` |
| `0x7C` | standard (default) | 8134 | ~4.03 Hz | `SDM_PERIOD` |

**Bicycle power has one rate and that is a recorded fact, not an omission.** No
reduced-rate variant is registered for `0x0B` because this project has not
verified one against its own code, and the registry's rule is that it does not
write down a number it has not verified. A compat power node uses 8182.

The Period column above records each profile's **default**, which is what the
device-type table carries; `HRM_PERIODS` and `BPWR_PERIODS` hold the full sets
and the checker asserts the default is a member of its own set. A node running
at a reduced rate spends **proportionally less** of its slots on RadiANT, not
more: Tier I's interval `T` is in seconds and is decoupled from the data rate,
so halving the message rate halves the number of data pages an attestation page
displaces.

## Pages

One row per page or contiguous page range, per device type. Ranges are written
`0xNN-0xMM` and are expanded before the duplicate check, so two rows that
overlap are an error.

For any type with status `radiant` or `provisional`, the rows must **partition
`0x00..0xFF` exactly** — no gaps, no overlaps. That is stricter than it needs to be and it
is deliberate: an unassigned page number should be a recorded decision, because
the unclaimed one is the one two implementations both reach for.

**Compat pages carry the token `RadiANT compat` in their Name column**, plus
`beacon` or `attestation` — for example `RadiANT compat beacon`. That is a
convention `scripts/check_profile_registry.py` looks for rather than a
decoration: it is how the checker finds the rows whose arity it has to police.
The allocation is **two page numbers, not three** — SWITCH and RETURN are frame
indices inside the beacon page's frame set — it is the same numbers in every
compat profile, every number is `<= 0x7F` because heart rate's byte 0 carries a
page-change toggle in bit 7, and **none of it may ever land on `0x79`**, which
has no page-number byte at all. See
`docs/decisions.md#adr-0008`.

**Provenance pages carry the token `RadiANT provenance`** instead
(`docs/radiant-security-compat.md` 11.8 and
`docs/radiant-provenance-spec.md` 12.3.1). They are a separate allocation
that the two-number rule does not cover: pages `0xF5` and `0xF6`, the base
`0xF0` bitwise-or subtype 5 (device to verifier) or 6 (verifier to device), in
the manufacturer-specific range `0xE0`-`0xFF` that only a **non-toggle** device
type can express. Bicycle Power (`0x0B`) and FE-C (`0x11`) carry both pages.
Weight Scale (`0x77`) carries only the request and response page `0xF6`.
The checker enforces the range and exact allocation per device type.

### The compat allocation, and why these numbers

**Beacon `0x70`. Attestation `0x71`–`0x72`.** The same numbers on `0x0B` and on
`0x78`, so a receiver has one rule.

- **`0x70` is the beacon and also the nibble base of the attestation claim.**
  Byte `[0]` of an attestation page is `0x70 | subtype`, and that subtype is the
  same nibble the MAC'd nonce carries at position 9 — so the page byte is
  *derived* from the subtype rather than being a second, independent statement
  of it.
- **Why the attestation claim is two numbers and the allocation is still two,
  not three.** ADR 0008 pins the subtype nibble into byte `[0]`, and byte `[0]`
  is the page number. Neither tier has a spare bit anywhere else: Tier I spends
  `[1..2]` on the counter and `[3..7]` on a 40-bit tag, Tier II spends `[1]` on
  the window index and `[2..7]` on a 48-bit tag. So the two tiers **cannot**
  share one byte-`[0]` value, and the checker's rule is the one that reflects
  this — the attestation claim is *one contiguous, nibble-aligned claim* of one
  or two numbers. What ADR 0008 rejected was a **third independent claim**: a
  Tier II page allocated separately, elsewhere in the namespace, verified on its
  own terms. That is still rejected. The count that matters to the 7-bit
  namespace is the nibble block, and this design occupies one.
- **`0x73` is not used.** It is what subtype `0x03`, the SWITCH/RETURN
  announcement, would be under the same rule — and the announcement rides frames
  2 and 3 of the beacon page's own frame set instead, which is exactly how the
  third page number is avoided.
- **Why the `0x70` block.** ANT+'s own common pages sit at or below `0x57`
  within the 7-bit space, and the manufacturer-private range every other profile
  uses (`0xF0`–`0xFF`) is **unreachable on heart rate**, whose byte 0 cannot
  express anything `>= 0x80`. `0x70`–`0x72` is the high, sparse end of the space
  a heart-rate sensor can actually express.

**The residual risk, recorded rather than solved.** A manufacturer-specific page
number is only unique per manufacturer id, so a vendor's private page on `0x0B`
or `0x78` may already use `0x70`, `0x71` or `0x72`. This project has **no
authoritative list of vendors' private page usage and does not claim one**;
these numbers are unclaimed by ANT+'s own common and background pages and by
every profile in this registry, and that is the whole of the evidence. What
bounds the damage is that a collision fails closed rather than quietly: the
beacon carries a version nibble that a foreign page will not match, and an
attestation tag computed over a foreign page's bytes does not verify, so the
receiver reports `unverified` instead of believing it. A receiver that decodes
on page number alone has no defence, and that is the receiver's bug — the same
rule this registry already states for device types.

<!-- radiant-registry: pages -->

| Type | Page | Name | Schema | Notes |
|---|---|---|---|---|
| `0x0B` | `0x10` | Standard Power Only | `ant_pages.encode_power_std` | acc_power and inst_power, LE |
| `0x0B` | `0x11` | Wheel Torque | `ant_pages.encode_power_torque` | Four independent accumulators |
| `0x0B` | `0x12` | Crank Torque | `ant_pages.encode_power_torque` | Four independent accumulators |
| `0x0B` | `0x20` | Crank Torque Frequency | `ant_pages.encode_power_torque_freq` | **Big-endian**, unlike every other page here |
| `0x0B` | `0x50` | Common page 80, manufacturer | `ant_pages.encode_common_80` | Interleaved at message 119 of 121 |
| `0x0B` | `0x51` | Common page 81, product | `ant_pages.encode_common_81` | Interleaved at message 120 of 121 |
| `0x0B` | `0x52` | Common page 82, battery | `ant_pages.encode_common_82` | Optional |
| `0x0B` | `0x70` | RadiANT compat beacon | `ant_pages.encode_compat_beacon` | Two frames, four during a switch countdown. Carries **no epoch** |
| `0x0B` | `0x71-0x72` | RadiANT compat attestation | `ant_pages.encode_compat_attest_tier1` | The base `0x70` bitwise-or the subtype nibble: `0x71` Tier I identity, `0x72` Tier II data. One contiguous nibble-aligned claim |
| `0x0B` | `0xF5` | RadiANT provenance session page | `ant_provenance.session_page` | Outbound broadcast: checkpoints and notices, MAC under the session key, 32-bit tag. Subtype nibble 5 = MAC direction byte device to verifier. The serving channel of a power meter and of a dual-profile trainer. `docs/radiant-provenance-spec.md` 12.3.7 |
| `0x0B` | `0xF6` | RadiANT provenance request and response | `ant_provenance.split_request` | Inbound acknowledged request frames and outbound broadcast response frames (objects, status). Subtype nibble 6 = MAC direction byte verifier to device. No bursts. `docs/radiant-provenance-spec.md` 12.3.2-12.3.5 |
| `0x78` | `0x00` | Default heart rate | `ant_pages.encode_hr_default` | Bytes `[4..7]` are the same on every page of this type |
| `0x78` | `0x01` | Cumulative operating time | `ant_pages.encode_hr_cumulative_time` | Background page; u24 LE, 2 s units |
| `0x78` | `0x02` | Manufacturer information | `ant_pages.encode_hr_manufacturer` | Background page; 8-bit manufacturer id, not common page 80's 16 |
| `0x78` | `0x03` | Product information | `ant_pages.encode_hr_product` | Background page |
| `0x78` | `0x04` | Previous heartbeat time | `ant_pages.encode_hr_previous_beat` | Main page; two event times on one page give an R-R interval from one packet. **Byte `[1]` on an HR-RD strap is the RD frequency enum** (1 = 2403, 2 = 2439, 3 = 2475, 4 = 2461 MHz; 0 = RD capable, closed); on any other strap it is manufacturer data, `0xFF` from RadiANT, and must not be interpreted (`docs/device-profiles.md` 3.13) |
| `0x78` | `0x06` | Capabilities | `ant_pages.encode_hr_capabilities` | Background page; RadiANT supports no sport mode and no gym mode |
| `0x78` | `0x07` | Battery status | `ant_pages.encode_hr_battery` | Background page, only once the node knows its battery |
| `0x78` | `0x09` | Device information | `ant_pages.encode_hr_device_info` | On request: beat times measured or computed |
| `0x78` | `0x50` | Common page 80, manufacturer | `ant_pages.encode_common_80` | Byte-exact ANT+, and it carries the toggle in bit 7 like every page here |
| `0x78` | `0x51` | Common page 81, product | `ant_pages.encode_common_81` | Byte-exact ANT+ |
| `0x78` | `0x70` | RadiANT compat beacon | `ant_pages.encode_compat_beacon` | The same number as on `0x0B`, so a receiver has one rule |
| `0x78` | `0x71-0x72` | RadiANT compat attestation | `ant_pages.encode_compat_attest_tier1` | The same numbers as on `0x0B`. **Collides:** a Garmin HRM-Pro sends HR pages `0x71`/`0x72` of its own (on air 2026-12-11). A failed page counts as a forgery only after the sender claimed compat (matching beacon hint or a verified page); before that it is `foreign`. `radiant-security-compat.md` 11.8 |
| `0x1E` | `0x00` | Running Dynamics A | `ant_pages.encode_rd_a` | Main page; cadence, vertical oscillation, ground contact time, stance time %, step count. Ground contact time keeps its **three low** bits in byte `[4]` and its eight high bits in byte `[5]` |
| `0x1E` | `0x01` | Running Dynamics B | `ant_pages.encode_rd_b` | Main page; ground contact balance, vertical ratio, step length, module orientation, session leader id |
| `0x1E` | `0x10` | Session Leader Speed Metrics | `ant_pages.encode_rd_speed` | Back channel, display -> sensor. Two sentinels of two different widths, either one invalidating the speed |
| `0x1E` | `0x20` | Session Leader Request | `ant_pages.encode_rd_leader_request` | Acknowledged message, display -> sensor. Not used by an HR-RD strap |
| `0x1E` | `0x4A` | Open Channel Command | `ant_pages.encode_rd_open_channel` | **Rides the `0x78` channel, not this one**: it is what tells an HR-RD strap where to open its RD channel. Also the strap's reply to a page 70 for `0x4A` (leader 0, frequency `0xFF` with no session: `ant_pages.encode_rd_open_channel_reply`) |
| `0x1E` | `0x4B` | Close session | — | Display -> sensor; named in the document's Fig 4-5 with **no layout given**. A sensor acts on byte `[0]` alone; RadiANT's displays never send it |
| `0x1E` | `0x46` | Common page 70, request data page | `ant_pages.encode_common_70` | Display -> sensor, broadcast. An RD master serves 80, 81, 82 (when scheduled) and 88; on the heart-rate channel an HR-RD strap also serves `0x4A`. "Until acknowledged" is answered with 4 broadcast copies |
| `0x22` | `0x01` | Shift System Status | `ant_pages.encode_shf_status` | Gears rear (5 bits, 31 unknown) and front (3 bits, 7 unknown), totals, invalid-shift and failure nibbles; event count advances only on a change of those |
| `0x22` | `0x02` | Events | `ant_pages.encode_shf_events` | Five most recent (type, id), newest first; API level 1 |
| `0x22` | `0x03` | Function Set Configuration | `ant_pages.encode_shf_functions` | Eight nibbles, bit 0 unused; API level 1 |
| `0x22` | `0x04` | Trim Index | `ant_pages.encode_shf_trim` | Trim sequence in step with page 1; API level 1 |
| `0x22` | `0x05` | API Level | `ant_pages.encode_shf_api` | Type 0 leader / 1 follower, level u32 LE |
| `0x22` | `0x46` | Common page 70, request | `ant_pages.encode_common_70` | Count 1-127, reply-with-ack ignored; descriptor 1 picks a component |
| `0x22` | `0x4E` | Common page 78, multi-component manufacturer | `ant_pages.encode_common_78` | Component count and identifier in byte 2 |
| `0x22` | `0x4F` | Common page 79, multi-component product | `ant_pages.encode_common_79` | Component count and identifier in byte 1 |
| `0x23` | `0x01` | Light State | `ant_pages.encode_lgt_state` | Light index, radar-supported bit, type, battery, sub-light count, last command sequence, focus, beam and mode, intensity. Byte 3 bit 3 set by every Garmin unit (reserved, carried) |
| `0x23` | `0x02` | Light Capabilities | `ant_pages.encode_lgt_caps` | Secondary count decoded as 6 bits (Table 7-8 says 4; the RearVue sends `0x57`) |
| `0x23` | `0x03` | Sub-light State | `ant_pages.encode_lgt_sub_state` | Two sub-lights per page, A and A+1; all-zero A+1 = absent |
| `0x23` | `0x04` | Sub-light Capabilities | `ant_pages.encode_lgt_sub_caps` | Capabilities of one sub-light, 1-4, with a part-of-principal-light flag |
| `0x23` | `0x05` | Mode Description | `ant_pages.encode_lgt_mode` | Twelve 2-bit segments; a defined pattern must end lit |
| `0x23` | `0x06` | Sub-light Mode Support | `ant_pages.encode_lgt_sub_modes` | Custom modes 48-63 |
| `0x23` | `0x10` | Connected Lights' Manufacturer Info | `ant_pages.encode_lgt_mfr` | Page 80 with a light index |
| `0x23` | `0x11` | Connected Lights' Product Info | `ant_pages.encode_lgt_product` | Page 81 with a light index |
| `0x23` | `0x12` | Main Light's Channel ID | `ant_pages.encode_lgt_main_id` | Broadcast only; no light index |
| `0x23` | `0x13` | Supplementary Info | `ant_pages.encode_lgt_supplement` | Battery % |
| `0x23` | `0x20` | Disconnect | `ant_pages.encode_lgt_disconnect` | Command; light index 0 = all |
| `0x23` | `0x21` | Connect | `ant_pages.encode_lgt_connect` | Command; byte 7 is the shared channel's ttype as the Edge sends it |
| `0x23` | `0x22` | Light Settings | `ant_pages.encode_lgt_settings` | Command; sequence echoed in page 1 byte 4 |
| `0x23` | `0x23` | Channel Period Decimation | `ant_pages.encode_lgt_decimation` | Command |
| `0x23` | `0x46` | Common page 70, request | `ant_pages.encode_lgt_request` | Byte 1 the light index, descriptor 1 the sub-light or mode |
| `0x24` | `0xF8` | RadiANT light phase marker | `ant_pages.encode_lgt_phase` | Manufacturer range, additive (ADR 0008). Sent by a RadiANT main light at shared address 0 about once a second; byte 1 `0xF8`, byte 2 `0x52`, byte 3 version 1, byte 4 bits 0-5 the main's mode (informative) and bit 7 group sync off (a rider's `0xFA` said off), bytes 5-6 the network count (the main's message count, mod 65 536, of the message carrying it), byte 7 the sub-message offset in 1/256 of a message. Recognised by all three, ignored by other lights as an unknown page. `docs/device-profiles.md` 3.21 |
| `0x23` | `0xF9` | Reserved: an early group sync position | — | In development builds until 2026-12-29, in no release. Nothing sends or reads it: the position is page `0x01` of device type `0x68`. The number is not reused |
| `0x23` | `0xFA` | RadiANT group sync on/off | `ant_pages.encode_lgt_group_cmd` | Manufacturer range, additive (ADR 0008). Command, acknowledged, as Light Settings: byte 1 the light index (0 every light; a main light takes 1 for its network), byte 2 `0x52`, byte 3 version 1, byte 4 the sequence echoed in page 1, byte 5 bit 0 on, bits 1-7 reserved 0, bytes 6-7 `0xFF`. Bytes 0 and 1 swap on `0x24`, as for the light pages. A light without group sync ignores it, so the echo never comes. `docs/device-profiles.md` 3.21 |
| `0x1E` | `0x58` | Common page 88, sensor location | `ant_pages.encode_common_88` | FIT `body_location` in byte `[7]`, bytes `[1..6]` reserved `0xFF`. On request only, and only when the sensor declares a location |
| `0x28` | `0x30` | Radar Targets A | `ant_pages.encode_rdr_targets` | Targets 1-4: threat and side 2 bits each, range 6 bits each (3.125 m), closing speed 4 bits each (3.04 m/s) |
| `0x28` | `0x31` | Radar Targets B | `ant_pages.encode_rdr_targets` | Targets 5-8, same layout; alternates with `0x30` above four targets |
| `0x28` | `0x01` | Device Status | `ant_pages.encode_rdr_status` | State in bits 0-1; reserved bits `0x3F` (spec, RTL515/RearVue) or `0x00` (legacy, RTL510); byte 7 bit 0 is an **inverted** clear-targets flag |
| `0x28` | `0x02` | Device Command | `ant_pages.encode_rdr_command` | Acknowledged, display -> radar: 0 abort shutdown, 1 shutdown. The Garmin units answer Shutdown by staying on |
| `0x28` | `0x57` | Common page 87, error | `ant_pages.encode_common_87` | Error state main page; profile codes 0 saturated, 1 unit skew |
| `0x28` | `0x46` | Common page 70, request | `ant_pages.encode_common_70` | Acknowledged, display -> radar; replies are broadcast whatever bit 7 asks |
| `0x1E` | `0x50` | Common page 80, manufacturer | `ant_pages.encode_common_80` | Interleaved at message 119 of 121, inside this profile's "once every 260 messages" |
| `0x1E` | `0x51` | Common page 81, product | `ant_pages.encode_common_81` | Interleaved at message 120 of 121 |
| `0x1E` | `0x52` | Common page 82, battery | `ant_pages.encode_common_82` | Optional |
| `0x10` | `0x10` | Audio/Video Command | `ant_pages.encode_ctrl_av` | One sequence counter shared with page `0x49` |
| `0x10` | `0x49` | Generic Command | `ant_pages.encode_ctrl_generic` | Command field is **16 bits** despite the source table's own length column; `0xFFFF` is "No Command" and does not advance the sequence counter |
| `0x10` | `0x50` | Common page 80, manufacturer | `ant_pages.encode_common_80` | Byte-exact ANT+ |
| `0x10` | `0x51` | Common page 81, product | `ant_pages.encode_common_81` | Byte-exact ANT+ |
| `0x10` | `0x52` | Common page 82, battery | `ant_pages.encode_common_82` | Optional |
| `0x29` | `0x01` | Asset Location Page 1 | `ant_pages.encode_trk_location_1` | Latitude's **low** 16 bits; distance, bearing, status |
| `0x29` | `0x02` | Asset Location Page 2 | `ant_pages.encode_trk_location_2` | Latitude's **high** 16 bits plus the whole 32-bit longitude |
| `0x29` | `0x03` | No Assets | `ant_pages.encode_trk_no_assets` | Sent in place of the location pair when nothing is connected |
| `0x29` | `0x10` | Asset Identification Page 1 | `ant_pages.encode_trk_ident_1` | Colour, first 5 name characters |
| `0x29` | `0x11` | Asset Identification Page 2 | `ant_pages.encode_trk_ident_2` | Asset type, last 5 name characters |
| `0x29` | `0x20` | Disconnect Command | `ant_pages.encode_trk_disconnect` | Sent 5 times before the tracker turns off |
| `0x29` | `0x50` | Common page 80, manufacturer | `ant_pages.encode_common_80` | Byte-exact ANT+ |
| `0x29` | `0x51` | Common page 81, product | `ant_pages.encode_common_81` | Byte-exact ANT+ |
| `0x29` | `0x52` | Common page 82, battery | `ant_pages.encode_common_82` | Optional |
| `0x11` | `0x10` | General FE Data | `ant_pages.encode_fec_general` | Sent by every FE type (§8.5.2). Distance is gated by capabilities **bit 2** and has no invalid value; speed and heart rate carry all-ones sentinels. Byte 7's high nibble is a state in three bits plus a lap toggle |
| `0x11` | `0x11` | General Settings | `ant_pages.encode_fec_settings` | **The incline report, and mandatory for a treadmill** (§10.1.2.1). Bytes 4–5 are a plain sint16 in 0.01 %, invalid `0x7FFF` — a different sentinel and a different encoding from page `0x33`'s grade |
| `0x11` | `0x12` | General FE Metabolic | `ant_pages.encode_fec_metabolic` | Optional. METs, caloric burn rate, accumulated calories |
| `0x11` | `0x13` | Specific Treadmill Data | `ant_pages.encode_fec_treadmill` | Cadence in **strides** per minute (one stride is two footfalls); positive and negative vertical distance accumulators in 0.1 m, both unsigned |
| `0x11` | `0x19` | Specific Trainer Data | `radiant/src/profiles/radiant_profile_fec.c` | Decode only. `0xFFF` instantaneous power condemns the accumulated-power field too — the one cross-field sentinel in this project |
| `0x11` | `0x30` | Basic Resistance | `ant_pages.encode_fec_basic_resistance` | Control page, controller → equipment, as acknowledged data. Byte 7, 0.5 % units |
| `0x11` | `0x31` | Target Power | `ant_pages.encode_fec_target_power` | Control page. Bytes 6–7, 0.25 W |
| `0x11` | `0x32` | Wind Resistance | `ant_pages.encode_fec_wind_resistance` | Control page. Byte 6's wind speed is **biased by +127**, so 127 on the wire is a still day. A treadmill accepts and acknowledges it and does nothing with it |
| `0x11` | `0x33` | Track Resistance | `ant_pages.encode_fec_track_resistance` | **The incline command.** Bytes 5–6, `Grade% = raw × 0.01 − 200.00`, `0xFFFF` means assume flat. Byte 7 is rolling resistance and a treadmill **must ignore it** (§8.8.4.2) |
| `0x11` | `0x36` | FE Capabilities | `ant_pages.encode_fec_capabilities` | Byte 7 **bit 2 is Simulation mode**, which is what unlocks page `0x33`. Declaring the bit and honouring the page go together in both directions |
| `0x11` | `0x37` | User Configuration | `ant_pages.encode_fec_user_config` | Control page. User weight only; the bicycle wheel/weight/gear fields are deliberately not transcribed — a treadmill has no wheel |
| `0x11` | `0x46` | Request Data Page | `ant_pages.encode_fec_request` | Control page. Drives on-request delivery of `0x36`, `0x47`, `0x50` and `0x51` |
| `0x11` | `0x47` | Command Status | `ant_pages.encode_fec_cmd_status` | Owed for **every** acknowledged control page. Bytes 4–7 echo the command's own bytes 4–7 **position for position**, so page `0x33`'s grade comes back at bytes 5–6 |
| `0x11` | `0x50` | Common page 80, manufacturer | `ant_pages.encode_common_80` | Interleaved with 81 as **two consecutive** background pages every 66 messages — not the 119/120-of-121 cadence `radiant_profile_sched.c` implements, which is why FE-C takes the client seam |
| `0x11` | `0x51` | Common page 81, product | `ant_pages.encode_common_81` | The second of the consecutive pair |
| `0x11` | `0xF5` | RadiANT provenance session page | `ant_provenance.session_page` | Outbound broadcast: checkpoints and notices, MAC under the session key, 32-bit tag. Subtype nibble 5 = MAC direction byte device to verifier. Slot 3 only, FE-C-only devices (F1-F5). `docs/radiant-provenance-spec.md` 12.3.7 |
| `0x11` | `0xF6` | RadiANT provenance request and response | `ant_provenance.split_request` | Inbound acknowledged request frames and outbound broadcast response frames (objects, status). Subtype nibble 6 = MAC direction byte verifier to device. No bursts. `docs/radiant-provenance-spec.md` 12.3.2-12.3.5 |
| `0x77` | `0x01` | Body weight | `docs/device-profiles.md` 3.19 | Main page, `u16` centi-kg |
| `0x77` | `0x02-0x04` | User-specific measurements | `docs/device-profiles.md` 3.19 | Optional legacy display pages |
| `0x77` | `0x3A` | User profile | `docs/device-profiles.md` 3.19 | Profile exchange with legacy displays |
| `0x77` | `0x50-0x51` | Common manufacturer and product pages | `docs/device-profiles.md` 3.19 | Alternating background pages |
| `0x77` | `0xF6` | RadiANT provenance request and response | `ant_provenance.split_request` | Certificate, plain weigh-in statement, RESEND and status. `docs/radiant-provenance-spec.md` 12.3.15 |
| `0x14` | `0x01` | Speed & System Information 1 | `radiant/src/profiles/radiant_profile_lev.c` | Main page, 1 Hz. Temperature state, travel mode, system state, gear state, error code, and the 12-bit speed split byte `[6]` plus byte `[7]`'s low nibble |
| `0x14` | `0x02` | Speed & Distance Information | `radiant/src/profiles/radiant_profile_lev.c` | Main page, 1 Hz. u24 odometer in 0.01 km, 12-bit remaining range in km |
| `0x14` | `0x03` | Speed & System Information 2 | `radiant/src/profiles/radiant_profile_lev.c` | Main page, 1 Hz. Battery state of charge with an empty-warning bit 7, and % assist whose unknown value is `0xFF` rather than 0 |
| `0x14` | `0x04` | Battery Information | `radiant/src/profiles/radiant_profile_lev.c` | Optional. **Byte `[3]` finishes two unrelated fields** — bits 3..0 the charge-cycle count, bits 7..4 the fuel consumption |
| `0x14` | `0x05` | LEV Capabilities | `radiant/src/profiles/radiant_profile_lev.c` | Required of every LEV, sent in the fourth rotation slot or on request. Travel modes supported and wheel circumference |
| `0x14` | `0x06-0x0F` | Reserved | — | The spec's own "reserved for future main data page definitions" |
| `0x14` | `0x10` | Display Data | `radiant/src/profiles/radiant_profile_lev.c` | **Display → LEV, acknowledged.** Optional to send, mandatory to decode. Gear and light state in a 16-bit command field, travel mode in its own byte |
| `0x14` | `0x22` | Alternative Speed & Distance | `radiant/src/profiles/radiant_profile_lev.c` | Page 34. Page `0x02` with fuel consumption where the range is; a node sending it must still send `0x02` at least once every 30 s |
| `0x14` | `0x46` | Request Data Page | `radiant/src/profiles/radiant_profile_lev.c` | Common page 70, display → LEV only, acknowledged. The reply goes out on the next channel period and **resets the 4-page rotation** |
| `0x14` | `0x50` | Common page 80, manufacturer | `ant_pages.encode_common_80` | Byte-exact ANT+; alternates with 81 roughly every 20th channel period |
| `0x14` | `0x51` | Common page 81, product | `ant_pages.encode_common_81` | The other half of the alternation |
| `0x14` | `0xFB` | RadiANT e-bike status | `radiant/src/profiles/radiant_profile_lev.c` | Manufacturer range, additive (ADR 0008). **Provisional**: no app sends it, no e-bike has verified it (`docs/device-profiles.md` 3.6). Optional, LEV → display, 2 in 20 channel periods or on request: byte 1 `0x52`, byte 2 version 1, byte 3 charger state and walk assist, bytes 4-5 motor power (sint16, 1 W), bytes 6-7 net motor energy (10 J accumulator) |
| `0x7C` | `0x01` | Default Data | `ant_pages.encode_sdm_default` | Time (1/200 s), distance (1 m + 1/16 m), speed (m/s nibble + 1/256 m/s), **stride count**, update latency (1/32 s). Byte 4 is two nibbles |
| `0x7C` | `0x02` | Base | `ant_pages.encode_sdm_supplementary` | Cadence (1/16 strides/min), speed, status byte. Reserved bytes are **`0x00`**, not `0xFF` |
| `0x7C` | `0x03` | Calories | `ant_pages.encode_sdm_supplementary` | The page 2 template with accumulated calories in byte 6 — the only byte that differs |
| `0x7C` | `0x10` | Distance and Strides Summary | `ant_pages.encode_sdm_summary` | **Page 16 decimal.** 24-bit strides, 32-bit distance in 1/256 m. Session totals for displaying, unlike page 1's rolling accumulators for differencing. Request-only |
| `0x7C` | `0x16` | Capabilities | `ant_pages.encode_sdm_capabilities` | **Page 22 decimal, and required on request in Rev 1.6.** This page *is* the validity convention this profile has instead of sentinels |
| `0x7C` | `0x50` | Common page 80, manufacturer | `ant_pages.encode_common_80` | Interleaved with 81 as two consecutive pages on a **66-message** cycle: 1,1,X,X for 64 messages, then the pair |
| `0x7C` | `0x51` | Common page 81, product | `ant_pages.encode_common_81` | The second of the consecutive pair |
| `0x79` | none | Combined speed and cadence | `ant_pages.encode_bsc_combined` | This device type has **no page-number byte**; byte 0 is the low half of the cadence event time, so it can never carry an additional page and gets no compat row, permanently |
| `0x60` | `0x00` | Descriptor | `ant_pages.encode_tlm_descriptor` | Frame set; the retained message. C: `radiant_profile_desc_encode` |
| `0x60` | `0x01-0x0F` | Data | `ant_pages.encode_tlm_data` | Field area packed MSB-first against the descriptor. C: `radiant_profile_data_encode` |
| `0x60` | `0x10` | Reliable command | `ant_pages.encode_tlm_command` | Sequence + inline 16-bit tag, idempotent. **Layout only** - the idempotency rule and the tag need a key, and land with the command path |
| `0x60` | `0x11` | Command acknowledge | `ant_pages.encode_tlm_command_ack` | Result code + inline 16-bit tag. Layout only, as above |
| `0x60` | `0x12` | Sync handoff | `ant_pages.encode_tlm_handoff` | Two frames under one page number. C: `radiant_profile_handoff_encode`. Carries **no epoch**, and that is a constraint rather than an omission |
| `0x60` | `0x13` | Frequency move | `ant_pages.encode_tlm_freq_move` | One-frame set; target RF index and a countdown in units of eight transmitted messages. C: `radiant_profile_freq_encode`. Receivers act on countdown EXPIRY, not on receipt, so every one of them retunes on the same message |
| `0x60` | `0x14-0x1F` | Reserved | — | Unassigned; a receiver ignores these |
| `0x60` | `0x20-0x2F` | Reserved for the security envelope | `docs/radiant-security.md` | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x60` | `0x30-0x4F` | Reserved | — | Unassigned |
| `0x60` | `0x50` | Common page 80 | `ant_pages.encode_common_80` | Byte-exact ANT+ |
| `0x60` | `0x51` | Common page 81 | `ant_pages.encode_common_81` | Byte-exact ANT+ |
| `0x60` | `0x52` | Common page 82 | `ant_pages.encode_common_82` | Byte-exact ANT+, optional |
| `0x60` | `0x53-0xEF` | Reserved | — | Other ANT+ common pages and future RadiANT pages |
| `0x60` | `0xF0-0xFF` | Vendor-private | — | Never registered, never bridged |
| `0x61` | `0x00` | Descriptor | `ant_pages.encode_tlm_descriptor` | The `0x60` envelope unchanged. A profile type pins a schema, not a codec |
| `0x61` | `0x01-0x0F` | Data | `ant_pages.encode_tlm_data` | Schema `0x01` is the four fields of `docs/device-profiles.md` 5.1, all on page `0x01` |
| `0x61` | `0x10` | Reliable command | `ant_pages.encode_tlm_command` | Layout only, as on `0x60` |
| `0x61` | `0x11` | Command acknowledge | `ant_pages.encode_tlm_command_ack` | Layout only, as on `0x60` |
| `0x61` | `0x12` | Sync handoff | `ant_pages.encode_tlm_handoff` | As on `0x60`; carries no epoch |
| `0x61` | `0x13` | Frequency move | `ant_pages.encode_tlm_freq_move` | Allocated for one rule across every RadiANT type. This profile pins `Adaptive freq` to `no`, so a conforming node never sends it |
| `0x61` | `0x14-0x1F` | Reserved | — | Unassigned; a receiver ignores these |
| `0x61` | `0x20-0x2F` | Reserved for the security envelope | `docs/radiant-security.md` | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x61` | `0x30-0x4F` | Reserved | — | Unassigned |
| `0x61` | `0x50` | Common page 80 | `ant_pages.encode_common_80` | Byte-exact ANT+ |
| `0x61` | `0x51` | Common page 81 | `ant_pages.encode_common_81` | Byte-exact ANT+ |
| `0x61` | `0x52` | Common page 82 | `ant_pages.encode_common_82` | Byte-exact ANT+, optional. Carries battery, so the schema spends no field on it |
| `0x61` | `0x53-0xEF` | Reserved | — | Other ANT+ common pages and future RadiANT pages |
| `0x61` | `0xF0-0xFF` | Vendor-private | — | Never registered, never bridged |
| `0x68` | `0x00` | Reserved | — | Unassigned |
| `0x68` | `0x01` | Group sync position | `ant_pages.encode_lgt_beacon` | Bytes 1-2 the light's position in the 2 s cycle at the frame's transmission (1/32768 s), bytes 3-4 its domain (the founding light's device number, never 0), bytes 5-6 the sender's device number (never 0), byte 7 bits 0-6 the domain's age code (0 under 1 min, else 1 + 8 x log2 minutes rounded down, at most 72) and bit 7 relay (a secondary carrying its main's domain). The page number is also the version of the layout. `docs/device-profiles.md` 3.21 |
| `0x68` | `0x02-0x1F` | Reserved | — | Unassigned; a receiver ignores these |
| `0x68` | `0x20-0x2F` | Reserved for the security envelope | `docs/radiant-security.md` | Not used: a beacon has no authentication |
| `0x68` | `0x30-0xEF` | Reserved | — | Unassigned; a receiver ignores these |
| `0x68` | `0xF0-0xFF` | Vendor-private | — | Never registered, never bridged |
| `0x62` | `0x00` | Reserved | — | Unassigned |
| `0x62` | `0x01` | Fan state | `docs/radiant-future-components.md` section 12 | Mode, requested speed, speed, basis and status bits, last procedure state, decision reason; byte 7 free for `X_AUTH` |
| `0x62` | `0x02` | Input records | `docs/radiant-future-components.md` section 12 | Common record format, the inputs a fan with direct listening hears |
| `0x62` | `0x03-0x0F` | Reserved | — | Unassigned |
| `0x62` | `0x10-0x1F` | Reserved | — | Kind pages 16-31, reserved for every kind |
| `0x62` | `0x20` | Component command | `docs/radiant-actuator.md` 14.1 | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x62` | `0x21` | Procedure status | `docs/radiant-actuator.md` 14.3 | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x62` | `0x22` | Component event | `docs/radiant-actuator.md` 17 | Common page 34: a numbered event |
| `0x62` | `0x23` | Input, one frame | `docs/radiant-actuator.md` 14.4 | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x62` | `0x24-0x2F` | Reserved for the security envelope | `docs/radiant-security.md` | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x62` | `0x30` | Component discovery | `docs/radiant-actuator.md` 18.1 | Common page 48: kind, session id, revisions |
| `0x62` | `0x31` | Component discovery 2 | `docs/radiant-actuator.md` 18.2 | Common page 49: feature bits, policy, latency, communication loss, command set |
| `0x62` | `0x32` | Parameter descriptor | `docs/radiant-actuator.md` 19.1 | Common page 50 |
| `0x62` | `0x33` | Parameter value | `docs/radiant-actuator.md` 19.2 | Common page 51 |
| `0x62` | `0x34` | Sessions | `docs/radiant-actuator.md` 20.1 | Common page 52: summary and controller rows |
| `0x62` | `0x35` | Faults | `docs/radiant-actuator.md` 20.2 | Common page 53: fault records and failed-tag counts |
| `0x62` | `0x36` | Usage and service | `docs/radiant-actuator.md` 20.3 | Common page 54 |
| `0x62` | `0x37` | Coordination and presets | `docs/radiant-actuator.md` 20.4 | Common page 55 |
| `0x62` | `0x38` | Statistics | `docs/radiant-actuator.md` 20.5 | Common page 56, layout only |
| `0x62` | `0x39` | Declarations | `docs/radiant-actuator.md` 21 | Common page 57: one declaration record per page |
| `0x62` | `0x3A-0x3B` | Reserved for kind declarations | — | Common pages 58-59, unused in v1 |
| `0x62` | `0x3C` | Pairing | `docs/radiant-actuator.md` 28.1 | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x62` | `0x3D` | Pairing answer | `docs/radiant-actuator.md` 28.1 | Common page 61: the controller's key set, acknowledged data |
| `0x62` | `0x3E-0x45` | Reserved | — | Unassigned |
| `0x62` | `0x46` | Request | `docs/radiant-actuator.md` 22 | Common page 70: ANT+ request with an entry selector, or a record request |
| `0x62` | `0x47-0x4F` | Reserved | — | Unassigned |
| `0x62` | `0x50` | Common page 80 | `ant_pages.encode_common_80` | Manufacturer information, byte-exact ANT+ |
| `0x62` | `0x51` | Common page 81 | `ant_pages.encode_common_81` | Product information, byte-exact ANT+ |
| `0x62` | `0x52` | Common page 82 | `ant_pages.encode_common_82` | Battery status, byte-exact ANT+; only with a battery |
| `0x62` | `0x53-0xEF` | Reserved | — | Other ANT+ common pages and future RadiANT pages |
| `0x62` | `0xF0-0xFF` | Vendor-private | — | Manufacturer pages; never registered, never bridged |
| `0x63` | `0x00` | Reserved | — | Unassigned |
| `0x63` | `0x01` | Brake state | `docs/radiant-future-components.md` section 3 | Demand, engagement, application count, change age, effort, ABS state; byte 7 free for `X_AUTH` |
| `0x63` | `0x02` | ABS detail | `docs/radiant-future-components.md` section 3 | ABS mode category and number, episode, cycle and wheel-lift counts |
| `0x63` | `0x03` | Application timing | `docs/radiant-future-components.md` section 3 | Application number, start, duration |
| `0x63` | `0x04` | Application result | `docs/radiant-future-components.md` section 3 | Peak effort, ABS episodes, entry and exit speed |
| `0x63` | `0x05` | Application distance and work | `docs/radiant-future-components.md` section 3 | Distance and braking work |
| `0x63` | `0x06` | Measurement record | `docs/radiant-future-components.md` section 3 | Common record format (actuator 12.6) |
| `0x63` | `0x07-0x0F` | Reserved | — | Unassigned |
| `0x63` | `0x10-0x1F` | Reserved | — | Kind pages 16-31, reserved for every kind |
| `0x63` | `0x20` | Component command | `docs/radiant-actuator.md` 14.1 | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x63` | `0x21` | Procedure status | `docs/radiant-actuator.md` 14.3 | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x63` | `0x22` | Component event | `docs/radiant-actuator.md` 17 | Common page 34: a numbered event |
| `0x63` | `0x23` | Input, one frame | `docs/radiant-actuator.md` 14.4 | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x63` | `0x24-0x2F` | Reserved for the security envelope | `docs/radiant-security.md` | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x63` | `0x30` | Component discovery | `docs/radiant-actuator.md` 18.1 | Common page 48: kind, session id, revisions |
| `0x63` | `0x31` | Component discovery 2 | `docs/radiant-actuator.md` 18.2 | Common page 49: feature bits, policy, latency, communication loss, command set |
| `0x63` | `0x32` | Parameter descriptor | `docs/radiant-actuator.md` 19.1 | Common page 50 |
| `0x63` | `0x33` | Parameter value | `docs/radiant-actuator.md` 19.2 | Common page 51 |
| `0x63` | `0x34` | Sessions | `docs/radiant-actuator.md` 20.1 | Common page 52: summary and controller rows |
| `0x63` | `0x35` | Faults | `docs/radiant-actuator.md` 20.2 | Common page 53: fault records and failed-tag counts |
| `0x63` | `0x36` | Usage and service | `docs/radiant-actuator.md` 20.3 | Common page 54 |
| `0x63` | `0x37` | Coordination and presets | `docs/radiant-actuator.md` 20.4 | Common page 55 |
| `0x63` | `0x38` | Statistics | `docs/radiant-actuator.md` 20.5 | Common page 56, layout only |
| `0x63` | `0x39` | Declarations | `docs/radiant-actuator.md` 21 | Common page 57: one declaration record per page |
| `0x63` | `0x3A-0x3B` | Reserved for kind declarations | — | Common pages 58-59, unused in v1 |
| `0x63` | `0x3C` | Pairing | `docs/radiant-actuator.md` 28.1 | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x63` | `0x3D` | Pairing answer | `docs/radiant-actuator.md` 28.1 | Common page 61: the controller's key set, acknowledged data |
| `0x63` | `0x3E-0x45` | Reserved | — | Unassigned |
| `0x63` | `0x46` | Request | `docs/radiant-actuator.md` 22 | Common page 70: ANT+ request with an entry selector, or a record request |
| `0x63` | `0x47-0x4F` | Reserved | — | Unassigned |
| `0x63` | `0x50` | Common page 80 | `ant_pages.encode_common_80` | Manufacturer information, byte-exact ANT+ |
| `0x63` | `0x51` | Common page 81 | `ant_pages.encode_common_81` | Product information, byte-exact ANT+ |
| `0x63` | `0x52` | Common page 82 | `ant_pages.encode_common_82` | Battery status, byte-exact ANT+; only with a battery |
| `0x63` | `0x53-0xEF` | Reserved | — | Other ANT+ common pages and future RadiANT pages |
| `0x63` | `0xF0-0xFF` | Vendor-private | — | Manufacturer pages; never registered, never bridged |
| `0x64` | `0x00` | Reserved | — | Unassigned |
| `0x64` | `0x01` | Element state | `docs/radiant-future-components.md` section 4 | Mode, requested position, position, status bits, lock state, last procedure, decision reason; byte 7 free for `X_AUTH` |
| `0x64` | `0x02` | Input records | `docs/radiant-future-components.md` section 4 | Common record format, the inputs the automation uses |
| `0x64` | `0x03-0x0F` | Reserved | — | Unassigned |
| `0x64` | `0x10-0x1F` | Reserved | — | Kind pages 16-31, reserved for every kind |
| `0x64` | `0x20` | Component command | `docs/radiant-actuator.md` 14.1 | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x64` | `0x21` | Procedure status | `docs/radiant-actuator.md` 14.3 | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x64` | `0x22` | Component event | `docs/radiant-actuator.md` 17 | Common page 34: a numbered event |
| `0x64` | `0x23` | Input, one frame | `docs/radiant-actuator.md` 14.4 | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x64` | `0x24-0x2F` | Reserved for the security envelope | `docs/radiant-security.md` | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x64` | `0x30` | Component discovery | `docs/radiant-actuator.md` 18.1 | Common page 48: kind, session id, revisions |
| `0x64` | `0x31` | Component discovery 2 | `docs/radiant-actuator.md` 18.2 | Common page 49: feature bits, policy, latency, communication loss, command set |
| `0x64` | `0x32` | Parameter descriptor | `docs/radiant-actuator.md` 19.1 | Common page 50 |
| `0x64` | `0x33` | Parameter value | `docs/radiant-actuator.md` 19.2 | Common page 51 |
| `0x64` | `0x34` | Sessions | `docs/radiant-actuator.md` 20.1 | Common page 52: summary and controller rows |
| `0x64` | `0x35` | Faults | `docs/radiant-actuator.md` 20.2 | Common page 53: fault records and failed-tag counts |
| `0x64` | `0x36` | Usage and service | `docs/radiant-actuator.md` 20.3 | Common page 54 |
| `0x64` | `0x37` | Coordination and presets | `docs/radiant-actuator.md` 20.4 | Common page 55 |
| `0x64` | `0x38` | Statistics | `docs/radiant-actuator.md` 20.5 | Common page 56, layout only |
| `0x64` | `0x39` | Declarations | `docs/radiant-actuator.md` 21 | Common page 57: one declaration record per page |
| `0x64` | `0x3A-0x3B` | Reserved for kind declarations | — | Common pages 58-59, unused in v1 |
| `0x64` | `0x3C` | Pairing | `docs/radiant-actuator.md` 28.1 | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x64` | `0x3D` | Pairing answer | `docs/radiant-actuator.md` 28.1 | Common page 61: the controller's key set, acknowledged data |
| `0x64` | `0x3E-0x45` | Reserved | — | Unassigned |
| `0x64` | `0x46` | Request | `docs/radiant-actuator.md` 22 | Common page 70: ANT+ request with an entry selector, or a record request |
| `0x64` | `0x47-0x4F` | Reserved | — | Unassigned |
| `0x64` | `0x50` | Common page 80 | `ant_pages.encode_common_80` | Manufacturer information, byte-exact ANT+ |
| `0x64` | `0x51` | Common page 81 | `ant_pages.encode_common_81` | Product information, byte-exact ANT+ |
| `0x64` | `0x52` | Common page 82 | `ant_pages.encode_common_82` | Battery status, byte-exact ANT+; only with a battery |
| `0x64` | `0x53-0xEF` | Reserved | — | Other ANT+ common pages and future RadiANT pages |
| `0x64` | `0xF0-0xFF` | Vendor-private | — | Manufacturer pages; never registered, never bridged |
| `0x65` | `0x00` | Reserved | — | Unassigned |
| `0x65` | `0x01` | Tire state | `docs/radiant-future-components.md` section 5 | Activity, pressure, target, validity, mode; byte 7 free for `X_AUTH` |
| `0x65` | `0x02` | Verification and procedure | `docs/radiant-future-components.md` section 5 | Target source, last verified pressure and its age, last procedure, measurement age |
| `0x65` | `0x03` | Effective limits | `docs/radiant-future-components.md` section 5 | Effective floor and ceiling, tolerance |
| `0x65` | `0x04` | Reservoir | `docs/radiant-future-components.md` section 5 | Level, reservoir pressure, cartridges, capacity |
| `0x65` | `0x05` | Thermal and rates | `docs/radiant-future-components.md` section 5 | Air temperature, rate, leak rate |
| `0x65` | `0x06` | Measurement record | `docs/radiant-future-components.md` section 5 | Common record format (actuator 12.6) |
| `0x65` | `0x07-0x0F` | Reserved | — | Unassigned |
| `0x65` | `0x10-0x1F` | Reserved | — | Kind pages 16-31, reserved for every kind |
| `0x65` | `0x20` | Component command | `docs/radiant-actuator.md` 14.1 | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x65` | `0x21` | Procedure status | `docs/radiant-actuator.md` 14.3 | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x65` | `0x22` | Component event | `docs/radiant-actuator.md` 17 | Common page 34: a numbered event |
| `0x65` | `0x23` | Input, one frame | `docs/radiant-actuator.md` 14.4 | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x65` | `0x24-0x2F` | Reserved for the security envelope | `docs/radiant-security.md` | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x65` | `0x30` | Component discovery | `docs/radiant-actuator.md` 18.1 | Common page 48: kind, session id, revisions |
| `0x65` | `0x31` | Component discovery 2 | `docs/radiant-actuator.md` 18.2 | Common page 49: feature bits, policy, latency, communication loss, command set |
| `0x65` | `0x32` | Parameter descriptor | `docs/radiant-actuator.md` 19.1 | Common page 50 |
| `0x65` | `0x33` | Parameter value | `docs/radiant-actuator.md` 19.2 | Common page 51 |
| `0x65` | `0x34` | Sessions | `docs/radiant-actuator.md` 20.1 | Common page 52: summary and controller rows |
| `0x65` | `0x35` | Faults | `docs/radiant-actuator.md` 20.2 | Common page 53: fault records and failed-tag counts |
| `0x65` | `0x36` | Usage and service | `docs/radiant-actuator.md` 20.3 | Common page 54 |
| `0x65` | `0x37` | Coordination and presets | `docs/radiant-actuator.md` 20.4 | Common page 55 |
| `0x65` | `0x38` | Statistics | `docs/radiant-actuator.md` 20.5 | Common page 56, layout only |
| `0x65` | `0x39` | Declarations | `docs/radiant-actuator.md` 21 | Common page 57: one declaration record per page |
| `0x65` | `0x3A-0x3B` | Reserved for kind declarations | — | Common pages 58-59, unused in v1 |
| `0x65` | `0x3C` | Pairing | `docs/radiant-actuator.md` 28.1 | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x65` | `0x3D` | Pairing answer | `docs/radiant-actuator.md` 28.1 | Common page 61: the controller's key set, acknowledged data |
| `0x65` | `0x3E-0x45` | Reserved | — | Unassigned |
| `0x65` | `0x46` | Request | `docs/radiant-actuator.md` 22 | Common page 70: ANT+ request with an entry selector, or a record request |
| `0x65` | `0x47-0x4F` | Reserved | — | Unassigned |
| `0x65` | `0x50` | Common page 80 | `ant_pages.encode_common_80` | Manufacturer information, byte-exact ANT+ |
| `0x65` | `0x51` | Common page 81 | `ant_pages.encode_common_81` | Product information, byte-exact ANT+ |
| `0x65` | `0x52` | Common page 82 | `ant_pages.encode_common_82` | Battery status, byte-exact ANT+; only with a battery |
| `0x65` | `0x53-0xEF` | Reserved | — | Other ANT+ common pages and future RadiANT pages |
| `0x65` | `0xF0-0xFF` | Vendor-private | — | Manufacturer pages; never registered, never bridged |
| `0x66` | `0x00` | Reserved | — | Unassigned |
| `0x66` | `0x01` | Primary state | `docs/radiant-strength.md` section 4 | Phase, last attempt and set (low bytes), reps, set state bits, live velocity loss; byte 7 free for `X_AUTH` |
| `0x66` | `0x02` | Attempt head | `docs/radiant-strength.md` section 4 | Attempt ID and set ID in full, attempt flags, MCV |
| `0x66` | `0x03` | Attempt motion | `docs/radiant-strength.md` section 4 | Peak velocity, ROM, MPV |
| `0x66` | `0x04` | Attempt timing | `docs/radiant-strength.md` section 4 | Concentric and eccentric durations, isometric time |
| `0x66` | `0x05` | Attempt power | `docs/radiant-strength.md` section 4 | Mean and peak concentric power, peak force |
| `0x66` | `0x06` | Attempt load | `docs/radiant-strength.md` section 4 | Total load concentric and eccentric, left load |
| `0x66` | `0x07` | Attempt extra | `docs/radiant-strength.md` section 4 | Time to peak velocity, mean eccentric velocity, balance |
| `0x66` | `0x08` | Measurement record | `docs/radiant-strength.md` section 4 | Common record format; quantities 18-25 |
| `0x66` | `0x09` | Set close | `docs/radiant-strength.md` section 4 | Set ID, first attempt ID, attempts, reps, end reason |
| `0x66` | `0x0A` | Set time | `docs/radiant-strength.md` section 4 | Start age and duration |
| `0x66` | `0x0B` | Set result | `docs/radiant-strength.md` section 4 | Rest before, set flags, velocity loss, set index |
| `0x66` | `0x0C` | Set exercise and load | `docs/radiant-strength.md` section 4 | FIT exercise category and subtype, the set's load |
| `0x66` | `0x0D` | Set velocity | `docs/radiant-strength.md` section 4 | Fastest and mean MCV, the fastest attempt |
| `0x66` | `0x0E` | Reserved | — | Kept for resistance control (strength section 7), not in v1 |
| `0x66` | `0x0F` | Attempt eccentric | `docs/radiant-strength.md` section 4 | Mean and peak eccentric power, mean force |
| `0x66` | `0x10-0x1F` | Reserved | — | Unassigned |
| `0x66` | `0x20` | Component command | `docs/radiant-actuator.md` 14.1 | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x66` | `0x21` | Procedure status | `docs/radiant-actuator.md` 14.3 | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x66` | `0x22` | Component event | `docs/radiant-actuator.md` 17 | Common page 34: a numbered event |
| `0x66` | `0x23` | Input, one frame | `docs/radiant-actuator.md` 14.4 | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x66` | `0x24-0x2F` | Reserved for the security envelope | `docs/radiant-security.md` | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x66` | `0x30` | Component discovery | `docs/radiant-actuator.md` 18.1 | Common page 48 |
| `0x66` | `0x31` | Component discovery 2 | `docs/radiant-actuator.md` 18.2 | Common page 49 |
| `0x66` | `0x32` | Parameter descriptor | `docs/radiant-actuator.md` 19.1 | Common page 50 |
| `0x66` | `0x33` | Parameter value | `docs/radiant-actuator.md` 19.2 | Common page 51 |
| `0x66` | `0x34` | Sessions | `docs/radiant-actuator.md` 20.1 | Common page 52 |
| `0x66` | `0x35` | Faults | `docs/radiant-actuator.md` 20.2 | Common page 53 |
| `0x66` | `0x36` | Usage and service | `docs/radiant-actuator.md` 20.3 | Common page 54 |
| `0x66` | `0x37` | Coordination and presets | `docs/radiant-actuator.md` 20.4 | Common page 55; not used by this kind |
| `0x66` | `0x38` | Statistics | `docs/radiant-actuator.md` 20.5 | Common page 56 |
| `0x66` | `0x39` | Declarations | `docs/radiant-actuator.md` 21 | Common page 57; kind ids 16-23 |
| `0x66` | `0x3A-0x3B` | Reserved for kind declarations | — | Common pages 58-59, unused by this kind |
| `0x66` | `0x3C` | Pairing | `docs/radiant-actuator.md` 28.1 | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x66` | `0x3D` | Pairing answer | `docs/radiant-actuator.md` 28.1 | Common page 61: the controller's key set, acknowledged data |
| `0x66` | `0x3E-0x45` | Reserved | — | Unassigned |
| `0x66` | `0x46` | Request | `docs/radiant-actuator.md` 22 | Common page 70; history for a paired controller |
| `0x66` | `0x47-0x4F` | Reserved | — | Unassigned |
| `0x66` | `0x50` | Common page 80 | `ant_pages.encode_common_80` | Manufacturer information, byte-exact ANT+ |
| `0x66` | `0x51` | Common page 81 | `ant_pages.encode_common_81` | Product information, byte-exact ANT+ |
| `0x66` | `0x52` | Common page 82 | `ant_pages.encode_common_82` | Battery status, byte-exact ANT+ |
| `0x66` | `0x53-0xEF` | Reserved | — | Other ANT+ common pages and future RadiANT pages |
| `0x66` | `0xF0-0xFF` | Vendor-private | — | Manufacturer pages; never registered, never bridged |
| `0x67` | `0x00` | Reserved | — | Unassigned |
| `0x67` | `0x01` | Gear state | `docs/radiant-shifting.md` section 5 | Mode, current and requested gear, gear count, basis and state bits, shift count, last procedure; byte 7 free for `X_AUTH` |
| `0x67` | `0x02` | Counters and trim | `docs/radiant-shifting.md` section 5 | Trim offset, refused and failed counts, last decision reason, source of the gear |
| `0x67` | `0x03` | Measurement record | `docs/radiant-shifting.md` section 5 | Common record format; quantities 26 (a heard gear) and 27 (cadence) |
| `0x67` | `0x04-0x1F` | Reserved | — | Unassigned |
| `0x67` | `0x20` | Component command | `docs/radiant-actuator.md` 14.1 | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x67` | `0x21` | Procedure status | `docs/radiant-actuator.md` 14.3 | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x67` | `0x22` | Component event | `docs/radiant-actuator.md` 17 | Common page 34: a numbered event |
| `0x67` | `0x23` | Input, one frame | `docs/radiant-actuator.md` 14.4 | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x67` | `0x24-0x2F` | Reserved for the security envelope | `docs/radiant-security.md` | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x67` | `0x30` | Component discovery | `docs/radiant-actuator.md` 18.1 | Common page 48 |
| `0x67` | `0x31` | Component discovery 2 | `docs/radiant-actuator.md` 18.2 | Common page 49 |
| `0x67` | `0x32` | Parameter descriptor | `docs/radiant-actuator.md` 19.1 | Common page 50 |
| `0x67` | `0x33` | Parameter value | `docs/radiant-actuator.md` 19.2 | Common page 51 |
| `0x67` | `0x34` | Sessions | `docs/radiant-actuator.md` 20.1 | Common page 52; shows each lever's slot |
| `0x67` | `0x35` | Faults | `docs/radiant-actuator.md` 20.2 | Common page 53 |
| `0x67` | `0x36` | Usage and service | `docs/radiant-actuator.md` 20.3 | Common page 54 |
| `0x67` | `0x37` | Coordination and presets | `docs/radiant-actuator.md` 20.4 | Common page 55; the drivetrain group |
| `0x67` | `0x38` | Statistics | `docs/radiant-actuator.md` 20.5 | Common page 56 |
| `0x67` | `0x39` | Declarations | `docs/radiant-actuator.md` 21 | Common page 57; kind ids 16-19 |
| `0x67` | `0x3A-0x3B` | Reserved for kind declarations | — | Common pages 58-59, unused by this kind |
| `0x67` | `0x3C` | Pairing | `docs/radiant-actuator.md` 28.1 | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x67` | `0x3D` | Pairing answer | `docs/radiant-actuator.md` 28.1 | Common page 61: the controller's key set, acknowledged data |
| `0x67` | `0x3E-0x45` | Reserved | — | Unassigned |
| `0x67` | `0x46` | Request | `docs/radiant-actuator.md` 22 | Common page 70 |
| `0x67` | `0x47-0x4F` | Reserved | — | Unassigned |
| `0x67` | `0x50` | Common page 80 | `ant_pages.encode_common_80` | Manufacturer information, byte-exact ANT+ |
| `0x67` | `0x51` | Common page 81 | `ant_pages.encode_common_81` | Product information, byte-exact ANT+ |
| `0x67` | `0x52` | Common page 82 | `ant_pages.encode_common_82` | Battery status, byte-exact ANT+ |
| `0x67` | `0x53-0xEF` | Reserved | — | Other ANT+ common pages and future RadiANT pages |
| `0x67` | `0xF0-0xFF` | Vendor-private | — | Manufacturer pages; never registered, never bridged |
| `0x73` | `0x00` | Reserved | — | Unassigned |
| `0x73` | `0x01` | Post state | `docs/radiant-actuator.md` section 24 | Mode, position, requested position, release state, last procedure, basis; byte 7 free for `X_AUTH` |
| `0x73` | `0x02` | Height and counts | `docs/radiant-actuator.md` section 24 | Height and travel in 0.1 mm, release count, decision reason |
| `0x73` | `0x03` | Measurement record | `docs/radiant-actuator.md` section 24 | Common record format (actuator 12.6) |
| `0x73` | `0x04-0x0F` | Reserved | — | Unassigned |
| `0x73` | `0x10-0x1F` | Reserved | — | Kind pages 16-31, reserved for every kind |
| `0x73` | `0x20` | Component command | `docs/radiant-actuator.md` 14.1 | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x73` | `0x21` | Procedure status | `docs/radiant-actuator.md` 14.3 | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x73` | `0x22` | Component event | `docs/radiant-actuator.md` 17 | Common page 34: a numbered event |
| `0x73` | `0x23` | Input, one frame | `docs/radiant-actuator.md` 14.4 | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x73` | `0x24-0x2F` | Reserved for the security envelope | `docs/radiant-security.md` | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x73` | `0x30` | Component discovery | `docs/radiant-actuator.md` 18.1 | Common page 48: kind, session id, revisions |
| `0x73` | `0x31` | Component discovery 2 | `docs/radiant-actuator.md` 18.2 | Common page 49: feature bits, policy, latency, communication loss, command set |
| `0x73` | `0x32` | Parameter descriptor | `docs/radiant-actuator.md` 19.1 | Common page 50 |
| `0x73` | `0x33` | Parameter value | `docs/radiant-actuator.md` 19.2 | Common page 51 |
| `0x73` | `0x34` | Sessions | `docs/radiant-actuator.md` 20.1 | Common page 52: summary and controller rows |
| `0x73` | `0x35` | Faults | `docs/radiant-actuator.md` 20.2 | Common page 53: fault records and failed-tag counts |
| `0x73` | `0x36` | Usage and service | `docs/radiant-actuator.md` 20.3 | Common page 54 |
| `0x73` | `0x37` | Coordination and presets | `docs/radiant-actuator.md` 20.4 | Common page 55 |
| `0x73` | `0x38` | Statistics | `docs/radiant-actuator.md` 20.5 | Common page 56, layout only |
| `0x73` | `0x39` | Declarations | `docs/radiant-actuator.md` 21 | Common page 57: one declaration record per page |
| `0x73` | `0x3A-0x3B` | Reserved for kind declarations | — | Common pages 58-59, unused in v1 |
| `0x73` | `0x3C` | Pairing | `docs/radiant-actuator.md` 28.1 | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x73` | `0x3D` | Pairing answer | `docs/radiant-actuator.md` 28.1 | Common page 61: the controller's key set, acknowledged data |
| `0x73` | `0x3E-0x45` | Reserved | — | Unassigned |
| `0x73` | `0x46` | Request | `docs/radiant-actuator.md` 22 | Common page 70: ANT+ request with an entry selector, or a record request |
| `0x73` | `0x47-0x4F` | Reserved | — | Unassigned |
| `0x73` | `0x50` | Common page 80 | `ant_pages.encode_common_80` | Manufacturer information, byte-exact ANT+ |
| `0x73` | `0x51` | Common page 81 | `ant_pages.encode_common_81` | Product information, byte-exact ANT+ |
| `0x73` | `0x52` | Common page 82 | `ant_pages.encode_common_82` | Battery status, byte-exact ANT+; only with a battery |
| `0x73` | `0x53-0xEF` | Reserved | — | Other ANT+ common pages and future RadiANT pages |
| `0x73` | `0xF0-0xFF` | Vendor-private | — | Manufacturer pages; never registered, never bridged |
| `0x74` | `0x00` | Reserved | — | Unassigned |
| `0x74` | `0x01` | Suspension state | `docs/radiant-actuator.md` section 25 | Mode, setting, requested setting, status bits, last procedure, decision reason; byte 7 free for `X_AUTH` |
| `0x74` | `0x02` | Travel | `docs/radiant-actuator.md` section 25 | Travel in use (% and 0.1 mm) and total travel |
| `0x74` | `0x03` | Measurement record | `docs/radiant-actuator.md` section 25 | Common record format (actuator 12.6) |
| `0x74` | `0x04-0x0F` | Reserved | — | Unassigned |
| `0x74` | `0x10-0x1F` | Reserved | — | Kind pages 16-31, reserved for every kind |
| `0x74` | `0x20` | Component command | `docs/radiant-actuator.md` 14.1 | Common page 32: a command, a 3-packet burst with slot, counter and 64-bit tag |
| `0x74` | `0x21` | Procedure status | `docs/radiant-actuator.md` 14.3 | Common page 33: broadcast, or a 2-packet burst tagged to one controller |
| `0x74` | `0x22` | Component event | `docs/radiant-actuator.md` 17 | Common page 34: a numbered event |
| `0x74` | `0x23` | Input, one frame | `docs/radiant-actuator.md` 14.4 | Common page 35: the one-frame Input form with a 32-bit tag |
| `0x74` | `0x24-0x2F` | Reserved for the security envelope | `docs/radiant-security.md` | Epoch and key-generation announcement, v2 TESLA key disclosure |
| `0x74` | `0x30` | Component discovery | `docs/radiant-actuator.md` 18.1 | Common page 48: kind, session id, revisions |
| `0x74` | `0x31` | Component discovery 2 | `docs/radiant-actuator.md` 18.2 | Common page 49: feature bits, policy, latency, communication loss, command set |
| `0x74` | `0x32` | Parameter descriptor | `docs/radiant-actuator.md` 19.1 | Common page 50 |
| `0x74` | `0x33` | Parameter value | `docs/radiant-actuator.md` 19.2 | Common page 51 |
| `0x74` | `0x34` | Sessions | `docs/radiant-actuator.md` 20.1 | Common page 52: summary and controller rows |
| `0x74` | `0x35` | Faults | `docs/radiant-actuator.md` 20.2 | Common page 53: fault records and failed-tag counts |
| `0x74` | `0x36` | Usage and service | `docs/radiant-actuator.md` 20.3 | Common page 54 |
| `0x74` | `0x37` | Coordination and presets | `docs/radiant-actuator.md` 20.4 | Common page 55 |
| `0x74` | `0x38` | Statistics | `docs/radiant-actuator.md` 20.5 | Common page 56, layout only |
| `0x74` | `0x39` | Declarations | `docs/radiant-actuator.md` 21 | Common page 57: one declaration record per page |
| `0x74` | `0x3A-0x3B` | Reserved for kind declarations | — | Common pages 58-59, unused in v1 |
| `0x74` | `0x3C` | Pairing | `docs/radiant-actuator.md` 28.1 | Common page 60: the open pairing window, the component's key set, the result, the wrapped broadcast root |
| `0x74` | `0x3D` | Pairing answer | `docs/radiant-actuator.md` 28.1 | Common page 61: the controller's key set, acknowledged data |
| `0x74` | `0x3E-0x45` | Reserved | — | Unassigned |
| `0x74` | `0x46` | Request | `docs/radiant-actuator.md` 22 | Common page 70: ANT+ request with an entry selector, or a record request |
| `0x74` | `0x47-0x4F` | Reserved | — | Unassigned |
| `0x74` | `0x50` | Common page 80 | `ant_pages.encode_common_80` | Manufacturer information, byte-exact ANT+ |
| `0x74` | `0x51` | Common page 81 | `ant_pages.encode_common_81` | Product information, byte-exact ANT+ |
| `0x74` | `0x52` | Common page 82 | `ant_pages.encode_common_82` | Battery status, byte-exact ANT+; only with a battery |
| `0x74` | `0x53-0xEF` | Reserved | — | Other ANT+ common pages and future RadiANT pages |
| `0x74` | `0xF0-0xFF` | Vendor-private | — | Manufacturer pages; never registered, never bridged |

The page-map table in `docs/radiant-telemetry.md` and the `0x60` rows here are
cross-checked against each other, page number and name, so the two cannot
drift. The page maps of the `provisional` types are in `docs/device-profiles.md`
3.22-3.29, cross-checked the same way.

---

## Not claimed, and why

- **A dedicated CdA (aerodynamic drag) device type** for the sibling
  `zephyr_aerosense` sensor. It ships on `0x60` first. A device type is worth
  claiming once its fields have settled, and a registry that fills with
  aspirational entries is worth less than one that does not.
- **A long-range PHY type.** The column exists, nothing uses it, and the axis
  is deliberately not in v1.
