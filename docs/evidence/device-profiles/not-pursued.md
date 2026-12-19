# device-profiles.md: the candidate table and the not-pursued reasoning

Checked by: nothing — treat as narrative.

Each section below is a passage of
`docs/device-profiles.md` as of commit a6f18c68, moved here unchanged when
sections 2 and 7 of the reference became decision lists. Relative links are
repointed to resolve from this directory and headings inside a passage are
demoted two levels; nothing else is edited. The current lists are in
[the device profiles reference](../../device-profiles.md), sections 2 and 7.

---

## Section 2: where each candidate profile landed

Lines 103-117 of `docs/device-profiles.md` at a6f18c68.

The eight profiles drafted in the former `docs/new_device_profiles.md`, and what
the evidence did to them. The "considered and not pursued" entries are in
section 7 with their reasons, because a registry that records only its successes
invites the same proposal again in a year.

| Candidate | Outcome | Why |
|---|---|---|
| E-bike / smart commuter | **Not pursued** → ANT+ LEV `0x14` | LEV already carries battery SoC, assist level, remaining range, motor and battery temperature, lights, errors, gears and a command page |
| Electronic key / immobilizer | **`0x60` recipe**, redesigned | The lock state is one vocabulary field and the command page already exists. The auto-lock-on-signal-loss premise is refused outright |
| Physiological temperature | **`0x60` recipe** | ANT+ Environment `0x19` cannot host it, and the reason is structural |
| Air quality | **`0x60` recipe** | Every field is already in the vocabulary. The composite AQI and VOC index are dropped |
| Wind / anemometer | **`0x60` recipe** | The registry already ruled this ships on `0x60` first, and the fields are still unsettled |
| Water sports / paddling | **Not pursued** | Shipping products already solve it on `0x0B` and `0x7A` |
| Smart fan | **RadiANT device type `0x62`**, now the fan component kind 8 of the Equipment Component Service ([radiant-future-components.md](../../radiant-future-components.md) section 12); the `0x60`-envelope fan was withdrawn on 2026-12-18 | A head unit must discover and name an actuator before commanding it |
| CGM | **RadiANT device type `0x61`** | Same discovery argument, plus a receiver may need to gate on the profile before displaying a reading |

---

## Section 7.1: e-bike / smart commuter

Lines 2367-2396 of `docs/device-profiles.md` at a6f18c68.

**ANT+ LEV, device type `0x14`, already is this profile.** Section 3.6 has the
field list from the primary specification. Of the drafted profile's fields, LEV
carries battery state of charge, assist level in two forms, remaining range,
motor and battery temperature, light status with high beam, and error codes —
plus odometer, battery voltage, charge cycles, gear state, throttle, turn signals
and regen level, none of which the draft had. It has an acknowledged command page.

The gap is three fields: **rider power in watts, motor power in watts, and walk
assist.** That gap does not justify a profile:

- **Rider power is already a complete ANT+ profile.** An e-bike that wants to
  publish it broadcasts ANT+ Bicycle Power `0x0B` on a second channel, which
  every head unit and every training app already decodes, with accumulators this
  project already implements.
- **Motor power** is partly served by LEV's % assist, which is
  `motor / (motor + rider)`. A true watt figure is a real gap.
- **Walk assist** is absent from LEV entirely, including from its command page.

**If this is revived, it is an additive page on `0x14` and nothing else.** The
route is open: LEV has a page-number byte, pages 6..15 are reserved for future
use, and the RadiANT compat allocation `0x70`-`0x72` is unused by LEV, whose only
high page numbers are 16, 34 and the common pages. The conditions ADR 0008
imposes are met. What is missing is a builder — the fields would be motor power,
rider power and a walk-assist command, and this project does not have an e-bike
to verify them against.

Two drafted encodings are recorded because they were errors rather than choices:
`int8` cannot represent "-40 °C to +215 °C" (that is a u8 with a -40 offset, and
the line contradicted itself), and an unsigned u16 for motor power cannot express
regenerative braking.

---

## Section 7.2: water sports / rowing and paddling

Lines 2400-2431 of `docs/device-profiles.md` at a6f18c68.

**No ANT+ profile covers on-water rowing or paddling, and shipping products
already solved it without one.** The Vaaka canoe and kayak sensor reports stroke
rate as an **ANT+ Bike Cadence `0x7A`** sensor. The PerformanceBlade kayak power
meter presents as an **ANT+ Bicycle Power `0x0B`** meter. Both work with every
existing head unit today.

Indoor rowing is covered: **FE-C `0x11`, equipment type 22, page 22**, carrying
stroke count as a u8 accumulator, cadence, and instantaneous power. **The "22,
22" is confirmed against Concept2's own engineering documentation for the
byte layout, but not against a primary ANT+ spec, and it should not be read as
"page number equals equipment-type code" being a general FE-C rule** — a
separate cross-check (GoldenCheetah's decoder) shows FE-C's general page 16
carries the equipment-type code as a data field while equipment-specific pages
are independently numbered elsewhere (stationary bike at `0x15`, trainer at
`0x19`), so 22-and-22 here is Concept2's own coincidence rather than a pattern
to lean on. Confidence: medium, single vendor source, worth a primary-spec
check before this claim is load-bearing for anything.

So the honest recommendation is the one the market already reached: a paddle
sensor broadcasts `0x0B`, where a stroke is a crank revolution and the torque
accumulators are real, and puts anything paddling-specific on a `0x60` channel
alongside. This project blesses no field set for the latter, because it has no
paddle sensor to settle one against.

Three drafted fields are recorded as *not* recommended to anyone who does build
one. **Distance per stroke** is not measurable by a paddle-mounted sensor, which
has no distance reference at all. **Stroke rate** is derivable from the
accumulating stroke count the same profile already carries, which is the
convenience-versus-accumulator pattern applied backwards. **Slip / wash as a
percentage of wasted energy** has no vendor-independent definition, so two
implementations would produce different numbers under one field name — the exact
failure a shared vocabulary exists to prevent.

---

## Section 3.4: the earlier page 84 decoder position

Lines 703-709 of `docs/device-profiles.md` at a6f18c68.

**No ANT+ environmental sensor is on this bench.** Page 84 is verified against
the §6.13.1 golden vector, against `tools/ant_sim.py` replay, and in ztest —
not against a real weather-reporting sensor. A primary-spec-derived,
vector-tested decoder is materially better than the third-party-evidence
position this section used to record, and it is **not** the same thing as
verified on hardware. The same limitation applies to §3.7.

---

## Section 3.18: the source rule's date

Lines 1745-1745 of `docs/device-profiles.md` at a6f18c68.

**Source rule for this profile (owner, 2026-11-25).** The ANT+ Bike Radar

---

## Section 5.1: the authenticated descriptor's date

Lines 2052-2054 of `docs/device-profiles.md` at a6f18c68.

descriptor frame gets wrong glucose numbers out of correctly MAC'd packets — is
implemented (2026-11-07, `radiant_profile_desc_encode_auth()` and
`radiant_profile_sched_init_auth()`), and this profile's schema is the one its shared

---

## Section 3.4: the conformance vector clause

Lines 666-667 of `docs/device-profiles.md` at a6f18c68. The reference keeps the first sentence; the clause after the comma is dropped.

`0x19EA` = 6634 → **66.34 % RH**. A conformance vector from the primary
document, which is exactly what this section previously said the page lacked.

---

## Section 3.18: the acked-transfer defect

Lines 1856-1866 of `docs/device-profiles.md` at a6f18c68.

**The radiant bug this profile found.** Every RadiANT slave reported
`TRANSFER_TX_FAILED` for acked messages a Garmin radar had received and acted on
(0/24), while a Garmin USB-m in the same position got 4/4 completions. The
radar's ACK frame carries control byte `0xF3`; `radiant_frame_decode()` and
`radiant_transfer_ack_matches()` required bits 2:0 = `010`. Receive then checked
bits 2:1 only (`radiant_ctrl_low_ok_rx()`); transmit still sends `010`. After
the fix: 6/6 completions across all three units `[on-air: ackfix-final]`. The
same evening a legacy HR strap (#11625, type 0x78, trans 1) turned out to
broadcast `0x08` (bits 2:0 = `000`) and was invisible to every RadiANT
receiver, so receive now checks bit 2 only
(`archive/captures/radio/2026-11-25-legacy-hrm-sniff.log`).

---

## Section 3.18: gate 4 date

Lines 1873-1874 of `docs/device-profiles.md` at a6f18c68.

golden vectors `tools/vectors/varia-radar-onair.antcap`. Gate 4: a Garmin Edge
paired with the simulated radar and showed approaching vehicles (2026-11-25).
