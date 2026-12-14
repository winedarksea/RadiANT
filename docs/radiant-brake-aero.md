# Future bicycle components: Brake and Active Aero (draft)

**Status (2026-12-14): extensible draft, not built, no device type
claimed.** Neither component exists today as an electronic product that
speaks a radio protocol. The aim is a profile that **works well for the
first devices and can grow once they gather feedback**. Section 2 says how
it grows. Facts from the web research are marked as such in section 7,
with sources. Everything else is design.

Both are new **component kinds** of the *Bicycle Component Service* of
[radiant-actuator.md](radiant-actuator.md) (owner ruling 2026-12-14: one
service, future kinds kept in view). They follow the design guideline
[radiant-dual-radio.md](radiant-dual-radio.md) and reuse the actuator
model: procedures, lifecycle, roles, controller table, security, events and
parameters. This document only states what is **different or new** for
each kind. Where it says nothing, the actuator specification applies as it
stands.

| Kind | What it is | Commands | Closest existing kind |
|---|---|---|---|
| Brake | A disc brake that reports activation and actuation details, and an ABS unit's state | Configuration and query only. No command applies or releases braking force | Suspension (reports travel and decisions) |
| Active Aero | An aerodynamic element that moves between positions, on a signal or by itself (speed, cornering, crosswind, braking) | Motion, mode, configuration | Suspension (semantic positions, automatic mode, decision reasons) |

---

## 1. Where they fit

### 1.1 Kind codes

The Feature characteristic and discovery page 48 carry a **component
kind**. Provisional values:

| Kind | Component |
|---|---|
| 1 | Seatpost (dropper) |
| 2 | Suspension |
| 3 | Brake |
| 4 | Active aero element |
| 5-239 | Reserved for future kinds (controlled shifting, a derailleur clutch, a height-adjustable stem, ...) |
| 240-254 | Manufacturer |
| 255 | Unknown |

Each kind adds one Data characteristic (`Brake Data`, `Aero Element
Data`), its range characteristics and its RadiANT state pages. Feature,
Control Point, Status, RACP and Event stay shared.

### 1.2 Device types

Not claimed yet. The registry's rule is that a type is claimed once its
fields have settled ([profile-registry.md](profile-registry.md), "Not
claimed, and why"). Two shapes are possible, and the owner picks one before
either kind's Phase 1 (question 1 in section 6):

- **One type per kind** (recommended): a brake type and an aero type in the
  recommended claim range `0x60`-`0x6F`, for example `0x63` and `0x64`.
  This matches the ruling that kept `0x73`/`0x74` as separate types. A
  receiver that wants brakes searches for the brake type.
- **One shared "Bicycle Component" type** with the kind on page 48: one
  claim for every future kind, but a receiver must open a channel to learn
  what it found, and state page numbers must be split between kinds.

### 1.3 Feature bits

Bits 0-15 keep their meaning from section 4 of the actuator specification.
**Bits 16-31 become kind-specific**: their meaning depends on the kind.
The dropper keeps 16-23 and suspension keeps 24-31 as drafted, so nothing
changes for them. Brake and Aero define their own 16-31 (sections 3.6 and
4.6).

---

## 2. How the profile grows: early devices first, expansion later

The first products will be prototypes from one or two makers, and the
fields that matter will only become clear in use. So the profile is built
to grow without breaking a receiver that knows only the first version.

1. **A small mandatory set per kind, everything else optional.** The
   *day-one* fields (marked **D1** in sections 3 and 4) are the ones a
   receiver can rely on. Every other field sits behind a flag bit on BLE
   and a feature bit that announces its RadiANT page. A device that has a
   field says so. A receiver that does not know a bit ignores it.
2. **Growth is additive only.** New fields take new flag bits and new
   pages. New enumeration values are appended. Reserved values read as
   *unknown* (guideline section 2.2). The profile version stays 1 for the
   whole beta. Additions go in by flag bit, never by a version bump.
3. **Experiments go in the manufacturer range first.** A maker trying a new
   quantity uses manufacturer pages, parameter ids and event codes
   (`0xF0`-`0xFF`), or a Generic Telemetry (`0x60`) channel alongside. The
   apparent-wind recipe ([device-profiles.md](device-profiles.md) section
   6.1) is the house precedent. A field is **promoted** into the profile once
   it has settled: a defined unit and range, and evidence from a real device.
   Promotion gives it a new flag bit and a standard encoding. It never
   adopts the manufacturer encoding in place, so an early device is never
   misread.
4. **Every enumeration has *Other* and a manufacturer range**, so an
   element or a trigger the draft did not foresee can be reported now and
   named later.
5. **The parameter mechanism carries tuning.** Thresholds, hysteresis and
   dwell times are parameters with descriptors (actuator section 4, bit 2).
   A maker can expose a new parameter in the manufacturer range before it is
   standardised.
6. **Feedback has a path.** The event ring, the counters, and the reserved
   *recording sessions* group (bit 8) are where field data comes from. Brake
   traces are the first real use case for recording sessions (section 3.4).

---

## 3. Brake (kind 3)

### 3.1 Scope: report, never actuate

A brake component **reports**. It never applies or releases braking force
because of a wireless command, and nothing it reports may be the only input
to a safety function.

- **Actuation and any ABS modulation stay on the brake's own wired path.**
  Every shipping electronic brake system found in the research is wired
  (Bosch eBike ABS, Blubrake, Magura cut-off switches). The one wireless
  brake research system (Saarland) did not ship.
- **Motor cut-off stays wired.** An e-bike's brake cut-off switch to the
  motor controller is not replaced by this profile. A motor controller may
  *also* listen, for logging.
- **Reported state is advisory.** A brake light, a head unit, suspension or
  aero automation may act on it. Each of them must stay safe if the report
  is late, lost or forged.

**Future: advisory inputs to braking.** The owner raised anti-lock functions
that might one day engage through this protocol. A command class is
reserved for that and not defined: *advisory inputs*. The rule it will
follow is that an advisory input may only **raise a safety margin**, never
lower one. "Low grip ahead: use the more sensitive ABS mode" would be
allowed. "Apply the brake", "release the brake" or "switch ABS off" would
never be. The brake's own wired logic always has the last word, and a stale
input is ignored. Defining the class needs its own safety case first.

### 3.2 One component per brake

A front and a rear brake are two components, each with its own device
number and service instance. A group ties them, as for fork and shock. The
**wheel** is a declaration (Feature, page 48), not a Data field: front,
rear, other (a tandem or a trailer). An ABS unit reports on the component
of the brake it modulates. Bosch's ABS, for example, modulates only the
front brake and watches the rear wheel for lift.

### 3.3 Who uses the data

| Consumer | What it uses | Latency that matters |
|---|---|---|
| Brake light | *Applied* | Report latency (section 3.5) |
| Head unit, phone, dongle (ride analysis) | Application summaries, ABS interventions, counters | None: events and history |
| Suspension or aero automation | *Applied*, as a decision input (for example "firm on braking", "stow on braking") | Report latency |
| Rider display (as on Bosch Kiox) | ABS ready, fault, mode; the last braking's duration and distance | Class D |
| Service tool | Pad wear, rotor temperature, fault history | Class D |

The **brake light** link closes a gap in the Bike Lights work. A light
already has a source for a locally sensed brake
(`RADIANT_LIGHT_OVR_BRAKE_LOCAL`), but carrying a brake to other lights is
not built ([device-profiles.md](device-profiles.md) section 3.21). A brake
component's *applied* field, relayed by the dongle or a coordinator as the
Bike Lights page 34 Brake Override, is that path.

### 3.4 Fields

Provisional. Types and sentinels follow the guideline (section 2.1).
**D1** = day-one, mandatory in the group's page.

**Group A: brake state** (RadiANT page 1; Data, first flag group)

| Field | Type | Unit, resolution | Range | Notes |
|---|---|---|---|---|
| Applied **D1** | bit | | 0, 1 | The brake is applied now. How it is sensed is declared (section 3.6) |
| Application count **D1** | uint16 | count, wrapping | 0-65535 | +1 at each new application. An observer that missed a short press still sees that one happened. Counters survive a lossy broadcast better than pulses |
| Change age **D1** | uint8 | 10 ms | 0-2.53 s, saturating | Time since *Applied* last changed. A light or a log can then place the edge in time, and the report latency can be measured |
| Effort | uint8 | % of declared full scale | 0-100 | Lever travel or line pressure, normalised. Present when the brake senses more than on/off |
| Fault | uint8 | enum | | None, sensor, calibration, ABS, other; manufacturer range |

**Group B: ABS** (page 2; feature bit 16)

| Field | Type | Unit | Notes |
|---|---|---|---|
| ABS state **D1** | uint8 enum | | Not fitted, ready, intervening, fault (normal braking remains), disabled by rider, unavailable (for example a wheel-speed sensor lost) |
| ABS mode **D1** | uint8 | | The manufacturer's mode number. Names come from the parameter descriptors, so a head unit can show "Trail" without a table of its own |
| Intervention count **D1** | uint16 | count, wrapping | ABS control cycles since boot |
| Wheel lift count | uint8 | count, wrapping | Rear-wheel lift detections |

**Group C: last application** (page 3; feature bit 17). This is one summary
per braking event. It is also logged as an event (section 3.7).

| Field | Type | Unit, resolution | Notes |
|---|---|---|---|
| Application number **D1** | uint16 | | The *Application count* it belongs to |
| Duration **D1** | uint16 | 0.01 s | |
| Peak effort | uint8 | % | |
| Entry speed, exit speed | uint16 | 0.01 m/s | Needs a wheel-speed input. The same unit as the apparent-wind recipe |
| Distance | uint16 | 0.1 m | What the Bosch Kiox shows for the last braking |
| ABS interventions | uint8 | count, saturating | During this application |

**Later groups** (feature bits 18 and up; promoted when a device has them)

| Field | Type | Unit, resolution | Range, note |
|---|---|---|---|
| Line pressure | uint16 | 0.01 bar | 0-655 bar |
| Brake force | sint16 | 1 N | ±32 kN. The one research product found measured ±4500 N |
| Brake torque | sint16 | 0.1 N·m | ±3276 N·m |
| Peak deceleration | sint16 | 0.01 m/s² | |
| Rotor temperature | sint16 | 0.1 °C | **Departs from GATT's Temperature (0.01 °C, which stops at 327 °C)**, because rotors are reported at 300-450 °C and above |
| Pad remaining, inboard and outboard | uint8 each | 0.1 mm | 0-25.0 mm. A pad is commonly called worn below about 2.5 mm of material |
| Hydraulic condition | uint8 enum | | OK, air suspected, fluid low; manufacturer range |

**High-rate data stays off the broadcast.** Research instruments sample
brake force or torque at 100-1000 Hz. That is a logging stream for the
reserved *recording sessions* group, fetched over a BLE connection or a
RadiANT burst transfer. It never goes on the state pages. The state pages
carry the current state at the channel rate, and the application summary
once per braking event.

### 3.5 Report latency

The actuator specification's latency classes measure a **command** to the
actuator. A brake has no command on its hot path, but it has a **report**
path: from the brake being applied to *Applied* reaching a listener. A brake
component therefore declares a **report latency class**, using the same
letters:

- The target for a brake light is **class B (50 ms P95)**. A 4 Hz page
  alone gives up to 250 ms, which is too slow for a light.
- On RadiANT a component can transmit only in its own slot. So a brake
  either runs a fast channel period, or has an option the transport
  experiment (Phase 0B) may provide: a change sent on the next fast-grid
  opportunity. Phase 0B is asked to measure the report direction too.
- On BLE, *Applied* goes out as a notification at once on a connection, and
  as an advertising update for observers.

### 3.6 Declarations and feature bits

Declared in Feature and on page 48:

- **Wheel**: front, rear, other.
- **Applied source**: lever switch, line pressure threshold, force
  threshold, derived from deceleration. A switch's polarity varies by maker,
  so the component reports the logical *applied* and never the raw contact.
- **Effort source and full scale**: lever travel, line pressure (bar), force
  (N).
- **Report latency class**.

Kind-specific feature bits: 16 ABS group, 17 last-application group, 18-31
later groups as they are promoted.

### 3.7 Commands, events, parameters

- **Commands**: Query, Configuration and Service only. *Set ABS mode* is a
  Mode command, refused while riding (actuator section 8). Calibrate effort
  zero and full scale (service). Reset service counters (service). There is
  **no Motion class**. The advisory-input class (section 3.1) is reserved:
  its opcodes return *Op Code Not Supported*.
- **Communication-loss behaviour**: not applicable, because nothing moves.
  It is declared as *Hold*.
- **Events**: brake application (the group C summary), ABS intervention
  burst, ABS fault and recovery, pad wear low, over-temperature, sensor
  fault.
- **Parameters** (standard ids from Phase 1): the applied threshold in % of
  effort, wheel circumference (for speed and distance), pad-wear warning
  level, over-temperature warning level.

### 3.8 Security notes

Telemetry stays readable by anyone, as for every kind. One new risk comes
with readable telemetry: a **forged *Applied*** can light someone's brake
light or make their aero stow. Both consumers stay safe, which section 3.1
requires, but a rider could be annoyed or a light drained. A brake light
pairs to its brake by device number. Where that is not enough, it is the
first concrete use for broadcast integrity (guideline section 4.5) or
`X_AUTH` on the brake's state page.

---

## 4. Active Aero (kind 4)

### 4.1 Scope

An **aero element** is one moving aerodynamic part, or a set of parts that
always move together: helmet vents, a deployable fairing or panel, a
spoiler or wing, an airbrake, a bar or cockpit position. One element is one
component, with its own device number. A group ties the elements of one
bike, as for fork and shock. A helmet is a component like any other: it
belongs to the rider rather than the bike, but the group says what it
follows.

The research found one automatic bicycle example, a vented helmet research
prototype that closes its vents on fast descents and sprints and opens them
on slow climbs. Active aero in cars and motorcycles, with speed-band
deployment and driver-armed devices, gives the patterns below.

### 4.2 Race rules: a locked mode is mandatory

No major race body found allows moving aerodynamic parts. The UCI forbids
added fairings and aerodynamic devices (article 1.2.034). World Triathlon and
IRONMAN forbid equipment that reduces air resistance. The IHPVA rules forbid
powered aerodynamic devices and geometry that changes during use. So:

- **Locked** is a core mode of this kind, not an option. A locked element
  holds its declared lock position, refuses every motion command (*blocked:
  mode*) and makes no automatic change.
- **Locked persists across power loss** (NVM), unlike the other modes. A
  battery swap must not unlock a bike before a race.
- Locking is a Mode command, allowed while riding. Unlocking is a
  Configuration command, refused while riding (actuator section 8).
- The state shows *locked* on both radios, so a rider can check it. Making
  that check trustworthy to an official needs a signed state (guideline
  section 4.5). That is noted here, and not designed.

### 4.3 Position, effect and safe position

Position is 0-100 % with semantic positions, as for suspension. Each element
**declares what its positions mean**, so a coordinator can reason about an
element it has never seen:

| Declaration | Values |
|---|---|
| Element type | Vent, fairing or panel, spoiler or wing, airbrake, cockpit position, other; manufacturer range |
| 0 % means | Always **Stowed**: retracted, closed or lowest profile |
| Effect of deploying | Less drag, more drag, more cooling, more stability; manufacturer range |
| Discrete positions | 0 = continuous, otherwise the count (2 = stowed and deployed only) |
| Safe position | Stowed, deployed or hold. The default is stowed. A vent may declare deployed (open), because open is the cooling-safe state |
| Lock position | Stowed by default |
| Full-travel time | ms. The time a full move takes |

Semantic positions: Stowed, Deployed, Intermediate, Custom *n*, Unknown.

### 4.4 Automatic mode and decision reasons

In automatic mode the element moves itself and reports a **decision
reason** with each change, as suspension does:

| Reason | Typical behaviour |
|---|---|
| Speed | Deploy above a speed and stow below a lower one. The gap between the two thresholds is the hysteresis |
| Braking | Stow (or deploy, for an airbrake) while the brake is applied |
| Cornering | No deployment while leaning past a threshold |
| Crosswind | Stow side-area elements when the yaw angle is high |
| Gradient | Open vents on a slow climb |
| Temperature | Open vents when hot |
| Rider | A rider command (an override, actuator section 8) |
| Input lost | An input the decision needs went stale: go to the safe position |
| Battery, fault, lock | As named |
| Other, manufacturer | |

Rules that apply in every automatic mode:

- **No automatic deployment while braking or cornering.** Braking and
  cornering always win over speed. An element whose effect is *more drag*
  (an airbrake) is the exception for braking, as it declares.
- **Hysteresis and dwell.** Thresholds come in pairs (deploy, stow), and a
  minimum dwell time stops oscillation near a threshold. Car spoilers use the
  same deploy/stow speed band. These are parameters, so feedback from early
  devices can tune them without changing the spec.
- **The rider wins** (actuator section 8, rule 1). A rider command overrides
  automation until the override ends.

**Inputs from other components.** An element's own sensors (speed, IMU)
may be enough. Inputs it takes from elsewhere come through the coordinator
or the bridge, each with an age: *Applied* from a brake component, apparent
wind speed and yaw from an aerodynamics sensor (the `0x60` apparent-wind
recipe), speed from a speed sensor. A drag estimate (CdA) is too slow and
noisy for control. Airspeed and yaw are the useful inputs. **An input older
than its timeout parameter counts as lost** (reason *input lost*, safe
position). This adds to the communication-loss rules of actuator section 9:
an automatic element can keep running on its own sensors after its
controllers go quiet, but not on a stale input from elsewhere.

### 4.5 Fields

**Group A: element state** (page 1; Data, first flag group)

| Field | Type | Unit | Notes |
|---|---|---|---|
| Mode **D1** | uint8 enum | | Manual, automatic, locked, safe fallback, and the common transport, service, degraded |
| Requested position **D1** | uint8 | % | |
| Actual position **D1** | uint8 | % | *Unknown* when the element has no position sensing (feature bit 0) |
| Semantic position **D1** | uint8 enum | | Section 4.3 |
| Moving **D1** | bit | | |
| Decision reason **D1** | uint8 enum | | Section 4.4; the reason for the last change |
| Last procedure **D1** | | | The common field (actuator section 7) |
| Fault | uint8 enum | | None, jammed, position sensor, over-temperature, other; manufacturer range |

**Group B: decision inputs** (page 2; feature bit 16). These are the values
the last automatic decision used, so a rider or a log can see *why*.

| Field | Type | Unit, resolution |
|---|---|---|
| Speed | uint16 | 0.01 m/s |
| Apparent wind yaw | sint16 | 0.001 rad (as the apparent-wind recipe) |
| Lean angle | sint16 | 0.1 ° |
| Gradient | sint16 | 0.01 % |
| Input source | uint8 enum | Own sensor, other component, bridge |
| Input age | uint8 | 10 ms, saturating |

**Later groups** (feature bits 17 and up): motion time of the last move,
cycle counter (uint24, the wear figure for service), actuator current,
actuator temperature, finer position resolution (0.1 %), and multi-position
presets beyond Stowed and Deployed.

### 4.6 Commands, declarations, events, parameters

- **Commands**: the actuator commands carry over: `SET_POSITION(STOWED |
  DEPLOYED | Custom n)`, `MOVE_TO(%)`, `STOP`, `CANCEL`, `SET_MODE(MANUAL |
  AUTO | LOCKED)`, `APPLY_PRESET`. New ones: `UNLOCK` (configuration),
  `CALIBRATE` and `CLEAR_FAULT` (service).
- **Latency class**: C (150 ms) is expected for most elements, because an
  aero change is not urgent. An element that reacts to braking or cornering
  declares B.
- **Communication-loss behaviour**: *Hold* by default in manual mode.
  Automatic mode keeps running on the element's own sensors, and the
  input-lost rule (section 4.4) covers inputs from elsewhere. An element
  may declare *Safe position after T*.
- **Battery**: below the low threshold the element goes to its safe position
  and stays there (*blocked: battery* for other moves).
- **Power-up**: the element starts in its safe position (or its lock
  position, if locked) and makes no automatic move until its inputs are
  fresh.
- **Feature bits**: 16 decision-input group, 17-23 later groups,
  24-31 triggers supported (speed, braking, cornering, crosswind, gradient,
  temperature, two reserved).
- **Events**: automatic change (with reason and inputs), lock, unlock,
  safe position entered (with reason), jam, fault.
- **Parameters** (standard ids from Phase 1): deploy speed, stow speed,
  minimum dwell, maximum yaw for deployment, maximum lean for deployment,
  stow on braking (yes or no), input timeout, maximum moves per minute (a
  wear and battery limit).

---

## 5. What the common model gains

Writing these two kinds against the actuator model is a design check of
that model, as the guideline's appendix does for the aerodynamics sensor and
the rep counter. The check passes, with these additions to the actuator
specification and the guideline, made at their Phase 1:

1. **The component kind** field in Feature and page 48 (section 1.1).
2. **Kind-specific feature bits 16-31** (section 1.3). This changes no bit
   of the dropper or suspension.
3. **A report latency class** beside the command latency class, for
   components whose hot path is a report (section 3.5). Phase 0B measures
   the report direction too.
4. **A kind with no Motion class** (the brake). The mandatory core still
   applies: the controller table exists for configuration and service, and
   *authenticated control* covers those classes.
5. **Decision inputs from other components**, with an age, and the
   *input lost* rule (section 4.4). The coordinator relays them. Suspension
   gains the same option (for example "firm while braking").
6. **A mode that persists across power loss** (aero's *locked*). Every other
   mode resets to its default at boot.
7. **A first real use for recording sessions** (brake traces) and two for
   broadcast integrity (a forged brake light, the race lock).
8. **A reserved advisory-input command class** that may only raise a safety
   margin (section 3.1).

## 6. Questions for the owner

1. **Device types**: one per kind (recommended; for example `0x63` brake,
   `0x64` aero, claimed when each kind's fields settle), or one shared
   Bicycle Component type with the kind on page 48?
2. **Brake scope**: no Motion class, and an advisory-input class that is
   reserved and may only raise a safety margin. Is that the right fence for
   the anti-lock future?
3. **Brake light**: should the dongle and the coordinator relay a brake
   component's *Applied* as the Bike Lights page 34 Brake Override? And is a
   pairing by device number enough, or should a light require an
   authenticated brake state?
4. **Brake report latency**: is class B (50 ms) the right target for a brake
   light, given the faster channel and the battery cost it means at the
   lever?
5. **Race lock**: locking allowed while riding, unlocking not, and persistent
   across power loss. Should a signed state for officials be designed now or
   left for later?
6. **Aero safe position**: declared per element, with stowed as the default
   and open vents as the usual exception?

## 7. Research basis (Sonnet web research, 2026-12-14)

**Fact** means the research found a source; **inference** means the
research or this document concluded it. Several primary documents (UCI
regulations, the Bosch help pages, ANT+ LEV, CiA 454) would not load. The
claims about them come from news quotes and search results, and need
checking against the primary text before anything is frozen.

Brakes:

- Fact: Bosch eBike ABS reads a wheel-speed sensor on each wheel about 200
  times a second, modulates only the front brake, and detects rear-wheel
  lift. An ABS fault disables ABS and leaves normal braking. The Kiox display
  shows the ABS mode and the duration and distance of the last braking.
  <https://road.cc/ebiketips/content/news/first-ride-bosch-abs-for-e-bikes-662>,
  <https://ebike-mtb.com/en/bosch-ebike-abs-2023-review/>
- Fact: Blubrake uses a front wheel-speed sensor and a frame IMU. Early
  versions vibrated the lever; later e-bike versions modulate front
  pressure.
  <https://road.cc/content/tech-news/213546-italian-company-blubrake-develops-electronic-anti-lock-braking-system>
- Fact: e-bike brake cut-off switches (Magura HIGO, Tektro HD-E5140) are
  binary, sold in both normally-open and normally-closed forms, with no
  common pinout.
  <https://www.bike-components.de/en/Magura/3-finger-Ball-Head-Brake-Lever-HIGO-Closer-for-MT4e-MT5e-p82708>,
  <https://www.treefortbikes.com/Tektro-HD-E5140-E-Bike-Disc-Brake>
- Fact: the Sensitivus caliper brake force sensor (now discontinued) measured
  ±4500 N above 100 Hz, as an analog output to a data logger.
  <https://sensitivus.com/products/brake-force-sensor/caliper-brake-sensor/>
- Fact: BrakeAce measures rotor torque with strain gauges, reported at
  1000 Hz over Bluetooth to a phone.
  <https://bikerumor.com/brakeace-wireless-braking-analysis-mtb-tool-promises-to-make-you-a-faster-rider/>
- Fact: no commercial bicycle rotor-temperature or pad-wear sensor was found.
  Peak rotor temperatures are reported at about 300-450 °C and more.
  <https://cyclingweekly.com/news/product-news/is-heat-build-up-in-disc-brakes-something-to-worry-about-310878>.
  A pad is called worn below 2.5 mm of material:
  <https://www.ternbicycles.com/en/support/kb/348017/how-check-brake-pad-wear>
- Fact: a Saarland University wireless brake reached 250 ms from grip to
  brake and was never a product.
  <https://cordis.europa.eu/article/id/33925-scientists-develop-wireless-bicycle-brake->
- Fact: no brake field was found in the SIG Cycling Power, CSC or Fitness
  Machine services. ANT+ Bike Lights has a brake override (page 34).
- Unverified: EN 15194 reportedly sets a motor stop distance with a lever
  cut-off switch (a secondary source:
  <https://sensitivus.com/insights/eu-rules-and-regulations-e-bikes/>). It is
  not used here, because motor cut-off stays wired (section 3.1).
- Inference: actuation and ABS modulation stay wired; reported state is
  advisory; high-rate data belongs on a logging path.

Active aero:

- Fact: the Dynaero helmet is a research prototype whose vents a servo closes
  on fast descents and sprints and opens on slow climbs. The article says it
  would not be legal under current racing rules.
  <https://newatlas.com/bicycles/shape-shifting-bike-helmet-aerodynamics-dynaero>
- Fact: UCI article 1.2.034 prohibits fairings and aerodynamic devices added
  to the structure.
  <https://www.cyclingnews.com/news/bianchi-oltre-rcs-air-deflectors-are-illegal-uci-confirms>.
  World Triathlon and IRONMAN prohibit equipment that reduces air
  resistance: <https://www.slowtwitch.com/triathlon/make-the-fairing-rules-make-sense-again>,
  <https://tri247.com/triathlon-news/elite/ironman-competition-rules-cracks-down-shortcuts-new>.
  The IHPVA rules (3.1.1, 3.1.6) forbid powered aerodynamic devices and
  geometry that changes during use: <https://www.ihpva.org/rules.htm>
- Fact: production and prototype motorcycle active aero (CFMoto, Honda and
  QJ Motor patents, Moto Guzzi V100 deflectors) deploys by speed or IMU.
  <https://www.speedweek.com/en/a/aero-is-becoming-a-playground-active-wings-in-supersport-and-touring-bikes>
- Fact: car spoilers deploy and stow at different speeds (for example the
  Tesla Model X owner's manual), and F1 DRS is armed by the driver within an
  enabled zone and can be disabled by race control.
  <https://www.autosport.com/f1/news/what-is-drs-f1-how-does-it-work/>
- Fact: aero sensors (Aerosensor, Notio Konect, Body Rocket, Velosense)
  measure dynamic pressure, yaw, air density and CdA, and pair over ANT+ or
  Bluetooth. <https://thisisant.com/directory/aerosensor>,
  <https://www.bikeradar.com/news/notio-konect-provides-all-your-aero-data-without-a-wind-tunnel/>
- Inference: the locked mode, the per-element safe position, the hysteresis
  and dwell rules, and the "no deployment while braking or cornering" rule.
