# The treadmill node: a fitness-equipment reference design

Checked by: `scripts/build_all.ps1`'s `$treadmillTargets` loop, which builds
every §7.3 row and asserts its `.config` or its expected refusal;
`.github/workflows/release.yml`'s `build-treadmill` job, whose rows cover
eight of those configurations (seven assert their `.config`, one asserts the
refusal) plus `dual.conf;provision.conf` on both SoCs, and whose zero-cost job
asserts the `provision.conf` row's `.config`; and the ztest suites listed in
§7.2, which `.github/workflows/ci.yml` runs with twister on `native_sim`. The
on-air procedures (§7.4 onwards) are checked by a person: nothing
machine-checks a stopwatch.

---

## 1. What this is, and what it is not

`apps/treadmill` is the second manufacturer reference design in this tree,
after [`hrm-reference-design.md`](hrm-reference-design.md). **Read that one
first.** The seam, the Kconfig `choice`, the ISR-to-workqueue hop and the BLE
interval policy are all the same and are argued there at length; this document
covers what is different, and what is different is one thing:

> A chest strap is only ever asked to *report*. A treadmill is also *told* —
> over ANT+ FE-C page 51 and over the BLE FTMS control point — and the two
> commands have to agree.

That symmetry is the whole architecture. Everything else falls out of it.

**Including the problem it creates.** Both control paths landing on one
function is the design working as intended, and it is also exactly what makes
two simultaneous controllers *last-writer-wins with no signal to either*: a head
unit running a simulated climb and a phone running an interval workout are both
told their command succeeded while the deck oscillates between two setpoints,
and neither end can see it. So there is a **control-owner token**
(`<radiant/radiant_ctrl_arbiter.h>`), and the policy is
[§4a](#4a-who-is-allowed-to-command).

**It is not a suppression rule, and the distinction is load-bearing.** Nothing
in this application ever stops a transmitter — FE-C pages 16/17/19/80/81, SDM
`0x7C` and the FTMS Treadmill Data notification all keep running for every
listener regardless of who holds control. *Sharing the air* is a radio question,
answered by the MPSL gate and measured in §7.6. *Whose grade the deck moves to*
is a semantic question with no radio content, which would need answering even if
the two transports were on separate chips. Conflating them is the mistake this
paragraph exists to prevent.

**What it is.** A node with:

- **Two ANT+ masters.** FE-C (`0x11`, period 8192) is what a control-capable
  head unit pairs with; Stride Based Speed and Distance (`0x7C`, period
  **8134**) is what anything that only knows foot pods pairs with, including
  Zwift Run and most watches. A treadmill that sends only SDM is a legitimate
  product too (some do), but it gives up control: SDM has no command pages.
  This node sends both, and `fec_only.conf` drops SDM. The SDM master answers
  a display's page 70 with page 22 (capabilities, its only validity signal)
  or page 16 (totals), as broadcast or, when the request asks for it, as
  acknowledged data (until acknowledged for `0x80`, at most 16 copies). It
  sends page 3 only when calories are declared, and sends each common page
  twice in a row (80, 80, then 81, 81 a cycle later) so a 2 Hz receiver hears
  both. Since 2026-12-11; before that, page 22 was never sent and a half-rate
  receiver got only one of 80 or 81. Acknowledged replies are tested in
  ztest and the simulator, not yet on air.
- **Two BLE services.** FTMS (`0x1826`, hand-written — neither Zephyr nor NCS
  ships it; the module's `radiant_ble_ftms`) and RSC (`0x1814`, the module's
  `radiant_ble_rscs`, which replaced NCS's `bt_rscs_*` so the service builds on
  stock Zephyr and is never published uninitialised).
- **One state struct** in SI units that all four read, and **one function** that
  both control paths land on.
- Optionally a **third ANT+ channel**, a heart-rate slave, whose bpm reaches
  three consumers at once.

**What it is not.**

- **Not validated against a real treadmill.** The simulator is the only
  "hardware" here. Nothing in this tree has been near a motor controller or an
  incline actuator, and `src/treadmill_source.h` is deliberately the boundary
  where that work would start.
- **Not certified, and could not be.** ANT+ certification closed on
  2025-06-30. See [ADR 0017](decisions.md#adr-0017) for the
  one place that shows: §10.1.3.1 of the FE-C spec says only trainer equipment
  types "may support the controllable fitness equipment use case".
- **Not a display.** There is no display driver, no LVGL and nothing proposed.
  Phase 5 makes heart rate *available*; rendering it is a separate project.
- **Not a Thread device.** A gym's occupancy roll-up runs on a
  `apps/dongle_thread` receiving FE-C, not on the treadmill. See §8, and
  [ADR 0011](decisions.md#adr-0011) for why the alternative is
  refused rather than deferred.
- **Not the smart trainer.** See §1a.

---

## 1a. Treadmill or smart trainer: pick one

[`apps/smart_trainer`](smart-trainer-reference-design.md) is the bike
counterpart, and the two look alike: both speak ANT+ FE-C and BLE FTMS, both
take commands from either radio, and both use the same arbiter. They are still
two products with different seams, different commands and different safety
rules. Start from the one that matches your machine and do not mix the two.
(`apps/trainer` is a third thing: an FE-C simulator and bench instrument, not
a reference design.)

| | `apps/treadmill` | `apps/smart_trainer` |
|---|---|---|
| FE-C equipment type | 19, treadmill | 25, trainer |
| FE-C pages sent | 16, 17 (incline), 19 (cadence, vertical distance), optionally 18 | 16, 17 (resistance), 25 (trainer power and cadence) |
| Second ANT+ master | SDM `0x7C` at 8134, for watches and Zwift Run | none |
| FE-C commands acted on | 51 (grade → deck incline). 50 is accepted and ignored. 48 and 49 answer NOT_SUPPORTED | 48 (resistance), 49 (target power), 50 and 51 (road simulation), 55 |
| BLE services | FTMS Treadmill Data `0x2ACD` + RSC `0x1814` | FTMS Indoor Bike Data `0x2AD2` |
| FTMS targets | speed `0x02`, inclination `0x03` | resistance `0x04`, power `0x05`, simulation `0x11`, wheel `0x12` |
| What a command moves | a belt and a deck that carry a person | a brake |
| Motion rule and safety key | **yes** (§4b): remote start is off by default, and a key pull latches a stop | no: the rider supplies all motion |
| Seam | `treadmill_source.h`: `set_speed`, `set_incline`, workout hooks, `remote_motion_allowed` | `trainer_source.h`: `set_target_power`, `set_resistance`, `set_sim`, `set_user` |
| Kconfig prefix | `TREADMILL_*` | `SMART_TRAINER_*` |
| Fallback device number | 4243 | 4245 |

**Shared code lives in the module, never in either app:** the FTMS service and
its Control Point decision table (`radiant_ble_ftms`), the Treadmill Data and
Indoor Bike Data encoders (`radiant_ble_ftms_data`), the control-owner token
(`radiant_ctrl_arbiter`), the FE-C master (`radiant_profile_fec_tx`), product
identity and the BLE pairing window. Neither app includes a header from the
other. Copy-paste between them is limited to board overlays and build
plumbing, and those comments say where each was copied from.

**Incline is not grade.** A trainer turns FE-C page 51's grade into brake
force with road physics. A treadmill tilts its deck to the grade, clamped to
the machine's range. The two answer the same page with different physical
results, and neither app's handling is right for the other's machine.

---

## 2. Build and flash

```
west build apps/treadmill -b nrf54l15dk/nrf54l15/cpuapp -p always \
  -- -DRADIANT_BACKEND=nrf
west flash
```

### The configurations

| Fragment | What it adds |
|---|---|
| *(none)* | Both ANT+ masters, the simulator, no BLE. The baseline. |
| `ble.conf` | FTMS + RSC, SMP and a bonding store |
| `hr_rx.conf` | The ANT+ heart-rate slave (layer it on top of `ble.conf`) |
| `fec_only.conf` | **One** ANT+ master. The coexistence fallback — see §7 |
| `source_custom.conf` | No source at all: the integrator's starting point |
| `provision.conf` | Device provenance (opt-in, below). FE-C only: it turns SDM off |

### Device provenance (opt-in)

The treadmill signs belt distance as provenance class 3 (time and distance,
`docs/radiant-provenance-spec.md` section 12) when built with `provision.conf`. It is
**opt-in**: no preset turns it on.

- **FE-C only.** A provenance manifest's sibling field can name only a `0x0B`
  or `0x11` channel, and the SDM master is `0x7C`, so `provision.conf` turns
  SDM off and the build refuses provenance with SDM (R149). The cost: anything
  that pairs only with a foot pod (Zwift Run, most watches) does not see this
  image. An SDM sibling is reserved for Milestone 2.
- **BLE is allowed.** `provision.conf` combines with `dual.conf` and a product
  identity (FTMS and RSC over BLE). Provenance and SMP share PSA's key store;
  a BLE build has 20 key slots (Zephyr's generic 16 plus provenance's 4), and
  the build refuses fewer. Measured, `dual.conf;provision.conf` against
  `dual.conf` (both with the test identity): +55,392 B flash / +13,036 B RAM on
  nRF54L15, +56,856 B / +13,236 B on nRF52840, slightly under provenance's own
  cost because the delta also drops SDM.
- **What it signs.** The simulator's source is 10 (modelled from the motor
  command), so it signs reported-speed kind 2 (R153), with vouch bit 0
  ("simulated source") as a floor; a competition-mode verifier refuses it.
  The legacy page 16 distance and elapsed time come from the same update as
  the signed distance (R151); the build without provenance is byte-identical.
- **Provisioning, once per unit:** `provenance pubkey`, then
  `prov cert <240 hex>` on the console (the device reboots). Unprovisioned,
  nothing is served and FE-C transmits as without provenance. See
  [`provenance-manufacturer-guide.md`](provenance-manufacturer-guide.md).
- **Refused with provenance:** the `devmem`, `date`, `device` and `kernel`
  shells are off; the flash, flash map, settings and file system shells fail
  the build (R152).

### The one flag people get wrong

Fragments are **image-scoped** and the prefix is the basename of the
application directory:

```
west build apps/treadmill ... -- -DRADIANT_BACKEND=nrf \
  -Dtreadmill_EXTRA_CONF_FILE=ble.conf
```

Not `-DEXTRA_CONF_FILE=` (that lands in the sysbuild cache and never reaches
the image) and not a bare `-DCONFIG_x=y` (same). A wrong prefix names an image
that does not exist and is accepted **in silence**: CMake emits nothing beyond
its end-of-run "manually-specified variables were not used" warning, and the
BLE image builds green with no BLE in it. `apps/hrm_ble` shipped exactly that
after a directory rename and *measured* it — two builds, with the flag and
without, produced byte-identical `.config` files. That is why the CI job asserts
the resulting `.config` rather than merely building.

---

## 3. The source seam

`src/treadmill_source.h`. It is `hrm_sensor.h` with one addition, so read that
header's two rules first — they are restated in this one but argued in that one.

### What is the same

- **Push, not poll**, for measurements. A stride is an edge; a tachometer edge
  knows when it happened and an application tick does not.
- **One atomic store and one `k_work_submit()`** in every `report_*()` call.
  Nothing in that path touches a profile module, `treadmill_state` or the BLE
  stack, so an ISR-driven source adds no third context to modules that have no
  lock.
- **A Kconfig `choice`, never a weak symbol.** Exactly one arm compiles,
  exactly one `treadmill_source_register()` links, and the boot log names it.
  `CONFIG_TREADMILL_SOURCE_CUSTOM` compiles none of them, with no fallback.

### What is new: it is bidirectional

```c
int (*set_incline)(const struct treadmill_source *src, int32_t centi_pct);
int (*set_speed)(const struct treadmill_source *src, uint32_t mm_s);
```

**Three return values, three different things to say on the air**, and this is
the part worth getting right:

| Return | FE-C page 71 | FTMS result code |
|---|---|---|
| `0` | `PASS` | `0x01` Success |
| `-ENOTSUP` | `NOT_SUPPORTED` | `0x02` Op Code not supported |
| other negative | `FAIL` | `0x04` Operation Failed |

`-ENOTSUP` is a first-class answer and not a failure. A manual treadmill with a
fixed deck is a legitimate product: it leaves `set_incline` NULL, and the
application then clears FE-C page 54's Simulation-mode bit **and** FTMS's
Inclination Target Setting bit by itself (`src/treadmill_caps.c` derives every
capability bit from the non-NULL entry points; `CONFIG_TREADMILL_CAP_*_TARGET`
can only take one away). A declared bit with a refused command is what makes a
controller report the machine as broken rather than as fixed-incline.

Returning `0` and doing nothing is the worst of the three: a controller that
sees Success and then watches page 17 report an unchanged incline concludes the
machine is faulty.

### Workout hooks, remote control and console events

```c
int  (*workout_start)(const struct treadmill_source *src);   /* FTMS 0x07 */
int  (*workout_pause)(const struct treadmill_source *src);   /* FTMS 0x08/0x02 */
int  (*workout_resume)(const struct treadmill_source *src);  /* FTMS 0x07 from pause */
int  (*workout_stop)(const struct treadmill_source *src);    /* FTMS 0x08/0x01 */
bool (*remote_motion_allowed)(const struct treadmill_source *src);
int  treadmill_source_report_event(enum treadmill_source_event evt);
```

- The workout hooks are optional. Start/Resume and Stop/Pause are mandatory FTMS
  op codes, so a missing hook is never `0x02`: without `workout_start`/`_resume`
  FTMS answers `0x04` Operation Failed, and without `workout_stop`/`_pause` the
  machine falls back to `set_speed(0)` (a stop) and succeeds if the driver
  accepts it.
- **Report FINISHED or READY promptly after an accepted `set_speed(0)` or
  `workout_stop`.** The application stops counting the belt as moving the moment
  the stop is accepted, but the session, Training Status and page 16 stay
  RUNNING until the report arrives.
- **Pause calls the source, and the source decides** whether the belt stops or
  slows to a walk. Once it *is* paused it reports `TREADMILL_EVT_PAUSED` (and
  `TREADMILL_EVT_RESUMED` after a resume).
- `remote_motion_allowed()` is condition (a) of the motion rule (§4b): true
  only while the safety key is present and remote control is enabled at the
  console. **NULL means no**: such a machine can be watched and stopped from
  either radio, and never started, sped up or tilted remotely.
- Events, delivered once each and in order (a queue, ISR-safe): console
  Start/Stop/Pause, the paused/resumed echoes and the console's pairing control
  (open the BLE pairing window, or forget every bond).
- **The safety key is not a queued event.** `TREADMILL_EVT_SAFETY_KEY_OUT`/`_IN`
  set a level and a pull counter directly, so a full queue cannot lose a pull and
  an out-then-in between two handler passes still latches. **Report the key once
  at start** (a machine without one reports IN): until then it is UNKNOWN and
  nothing moves remotely.
- The actuating wrappers (`treadmill_source_set_*`, `treadmill_source_workout_*`)
  are declared in `src/treadmill_source_ctrl.h`, which only `src/treadmill_cmd.c`
  includes. A radio cannot call the source around the motion rule.

### What "success" means

**A command result reports that the driver accepted the command** — the setter
or workout hook returned 0. It is not a completion and not a state.

**Training Status, the FTMS machine-status notifications and FE-C page 16's
state follow the source's state reports and events, never the command.** A
machine that accepts Start and never starts the belt stays Idle on both radios,
which is the truth. The seam header says this too. The one exception is an
accepted FTMS Reset, which returns the session to Idle because §4.16.2 says so
of Training Status.

**Stopping needs FTMS control.** FTMS Stop, Pause and Set Target Speed 0 are
Control Point procedures, and every procedure except Request Control needs
control (§4.16.2), so a client without it gets `0x05`. That is conformant, and it
is not a safety gap: the console's Stop and the safety key always work locally,
and with `CONFIG_BT_MAX_CONN=1` Request Control always succeeds for the one
client. What a stop never needs is *authorisation* under the motion rule.

### The one call that is easy to leave out

`treadmill_source_report_state()`. It reports the FE state — `READY`, `IN_USE`,
`FINISHED` — which drives the session (§4b) that FE-C page 16 byte 7 is derived
from. **That field is the entire basis
of §8's gym occupancy signal.** A source that never calls it reports `READY`
forever and every dashboard downstream reads zero.

---

## 4. The state module, and why every conversion has a test

`src/treadmill_state.h`. One struct, one owner, integer millimetres.

Five outputs want the same physical facts in different units:

| Quantity | FE-C | ANT+ SDM | BLE FTMS | BLE RSC |
|---|---|---|---|---|
| speed | 0.001 m/s | m/s nibble + 1/256 m/s | **0.01 km/h** | 1/256 m/s |
| distance | 1 m (u8, wraps) | 1 m + 1/16 m | 1 m (u24) | 1 m (u32) |
| incline | **0.01 %** | — | **0.1 %** | — |
| cadence | **strides**/min | **strides**/min, 1/16 | — | **steps**/min |
| stride length | 0.01 m | — | — | 0.01 m |

**Three denominators for one fraction, and one factor of two.** If exactly one
of the five outputs is ever wrong, it will be the cadence: one stride is two
footfalls, so RSC's number is twice FE-C's and twice SDM's. Nordic's
`rscs.h` comments its field as "1 unit = 1 stride/minute", but its own sample
(`nrf/samples/bluetooth/peripheral_rscs/src/main.c`) simulates 150–180, which is
**steps** — strides would be 75–90 and no runner has a 170 stride/min gait.
Steps is what real clients expect.

So: one conversion function per direction, each with a case in a test: the
FE-C/FTMS ones in `treadmill_state.h` (`apps/treadmill/tests/pages/`), the RSC
ones in `<radiant/radiant_ble_rscs.h>` (`radiant/tests/sensor`, mapped from the
treadmill state by `treadmill_rsc.c`, whose bytes `tests/pages` checks against
the old `bt_rscs` output). Not one of them is inlined at a call
site.

**The incline pair is the second trap.** FE-C is 0.01 % and FTMS is 0.1 %, so a
missing factor of ten commands 30 % where 3 % was meant — and the machine would
report it back consistently, forever, with nothing anywhere disagreeing.

**And the grade/incline encodings are not the same encoding**, one page apart:

| | FE-C page 51 grade | FE-C page 17 incline |
|---|---|---|
| type | **unsigned** u16, biased | **two's complement** sint16 |
| scale | `Grade% = raw × 0.01 − 200.00` | 0.01 % directly |
| zero | `0x4E20` | `0x0000` |
| invalid | `0xFFFF` → *assume flat* | `0x7FFF` → *cannot report* |

`0xFFFF` read as an incline is −0.01 %; `0x7FFF` read as a grade is +127.11 %.
Each is a legal-looking reading of the other's sentinel and neither produces an
error.

### No floating point, anywhere

Every output format is an integer with a fixed denominator, and integer
millimetres divide into all of them without a rounding mode to argue about. A
treadmill's distance accumulator also runs for hours, and a float loses its last
millimetre long before it loses its first metre.

Every accumulator keeps a **carry** for the same reason: at 3333 mm/s a 100 ms
tick is 333.3 mm, and dropping the tenth loses 12 metres per hour — about one
percent of a twenty-minute run, and exactly the kind of error a bench reads as a
calibration problem rather than as a bug.

---

## 4a. Who is allowed to command

`radiant/include/radiant/radiant_ctrl_arbiter.h` and
`radiant/src/ble/radiant_ctrl_arbiter.c` (moved from `src/treadmill_control.*`
so a smart trainer shares the policy; `CONFIG_RADIANT_CTRL_ARBITER`, selected by
`CONFIG_TREADMILL_CTRL_POLICY_EXCLUSIVE`, the default), and
`CONFIG_TREADMILL_CTRL_ANT_TIMEOUT_MS` (default 30000). The treadmill gates FE-C
pages 50 and 51; a trainer passes all four command pages to `radiant_ctrl_init()`.

### The policy: explicit beats implicit

The asymmetry is the whole design and it is **spec-native rather than
invented**. FTMS §4.16.2 already requires an explicit `Request Control` (`0x00`)
handshake before any procedure — it *has* an acquire. FE-C has no equivalent: a
controller simply sends page 51 and reads the page 71 answer. So an explicit
claim outranks an implicit one, and each side already carries the wire signal
needed to say no.

| Event | Result |
|---|---|
| FTMS `Request Control` (`0x00`) | Claims. **Preempts an ANT owner** — explicit beats implicit. |
| FTMS `Reset` (`0x01`), or a disconnect | Releases. A disconnect changes nothing else: belt speed **and Training Status** stay as they were (see below). |
| FE-C page 50/51, owner `NONE` or `ANT` | Claims or refreshes implicitly, and applies. |
| FE-C page 50/51, owner `BLE` | **Refused: page 71 status `RADIANT_PROFILE_FEC_CMD_STATUS_REJECTED` (3).** |
| FTMS command with no `Request Control` | `CONTROL_NOT_PERMITTED` (`0x05`), which this file already did. |
| ANT owner idle > `TREADMILL_CTRL_ANT_TIMEOUT_MS` | Released. |
| Safety key out | **Revoked from either owner** (`radiant_ctrl_revoke()`); an FTMS controller is told `0xFF` Control Permission Lost. |

**A disconnect leaves Training Status alone, by design** (review 2026-11-06,
O5 R-2, decided against the change). A dropped link must not stop the belt
under a runner, and while the belt runs, Manual Mode (Quick Start, `0x0D`) is the truth about
the machine. Resetting the status to Idle on disconnect was built and
withdrawn: it would report an idle machine with a moving belt. The cost
accepted instead is that the next client finds a session no client owns, and
its `Start` answers Operation Failed (Table 4.24) until it sends `Stop` or
`Reset` — which is an accurate answer, since the machine *is* started.

Neither refusal code is new: `RADIANT_PROFILE_FEC_CMD_STATUS_REJECTED` is
`radiant_profile_fec_tx.h:103` and `0x05` is FTMS Table 4.24. Both already mean exactly
this. **Silence would be worse than either** — §8.8 is explicit that a
controller reports a machine that does not answer as broken, which is why every
branch of the FE-C handler still ends in a page 71.

**Why ANT+ needs a timeout and BLE does not.** ANT+ is connectionless. A BLE
client that walks away generates a disconnect; an FE-C controller that walks
away generates *nothing at all* — it simply stops sending page 51. An idle
timeout is therefore the only release an implicit ANT claim can ever have, and
without one a single page 51 early in a session would lock a phone out of the
machine until power cycle. The reverse does not apply: a phone that has taken
control is still there whether or not it has commanded anything this minute, so
a BLE claim is released by an event and never by a timer.

**Reads are never gated.** Page 70 (Request Data Page) and page 55 (User
Configuration) are answered whoever holds the token. Refusing a *read* would
make the machine look broken to a head unit that is merely observing it, which
is the opposite of what the token is for. Pages 48 and 49 keep answering
`NOT_SUPPORTED` to everybody, because this machine genuinely does not implement
them — answering `REJECTED` there would report a missing capability as a missing
permission and tell a controller to retry something that can never work.

**Pages 50 and 51 are gated together.** They are the simulation-mode command
set, and honouring half of a parameter set while refusing the other half is how
a controller decides simulation mode is broken and stops sending page 51 too.

### Why it lives in its own kernel-free module

`radiant_ctrl_arbiter.c` includes no Zephyr header, takes no lock and reads no
clock — it is *told* what time it is, exactly like `treadmill_state.c`. That is
not a stylistic echo. **Nothing anywhere tests `src/treadmill_ble.c`:** there is
no ztest for the GATT service, for `write_cp()` or for the advertising payload,
which are covered only by `BUILD_ASSERT`s and the bench procedure in §7. Putting
the policy where it first seemed to belong — inside `treadmill_ble.c` — would
have put it somewhere nothing could reach. In its own module,
`radiant/tests/ftms` compiles it directly and drives the whole policy with no
radio and no stack.

### The lock that is not there

The module is lock-free, and that is only sound because of a change made
alongside it: **both control paths now marshal onto the system workqueue before
they reach it.**

`treadmill_state.h` states the invariant — *"everything that touches this struct
runs on the system workqueue"* — and both paths violated it as wired. An FE-C
page arrives on the `radiant_event` thread; an FTMS write arrives on the BT RX
thread; the physics tick and source reports are on the workqueue. Three writers,
no lock, and `treadmill_ble.h` even admitted it in a comment. A `grep` for
`k_mutex|k_sem|spinlock|irq_lock` across `apps/treadmill/` returned nothing.

The fix restores the invariant rather than adding a second, weaker one beside
it:

- **FE-C** — `radiant_ant_on_message()` copies the eight-byte body into a four-deep
  ring and submits a `k_work`; `apply_control_page()` runs on the workqueue and
  stages page 71 there. Invisible on air: page 71 goes out on the next data slot
  up to 250 ms later either way, against a workqueue turnaround of microseconds.
- **FTMS** — `write_cp()` keeps only the ATT-level validation (§4.16.3 wants
  those two failures as ATT errors) and defers the whole op-code switch to
  `cp_work`. Answering late is free because `cp_respond()` was always a GATT
  *indication*. The connection is `bt_conn_ref()`'d across the hop, and so is
  the one in the disconnect handler — that one does a pointer comparison, and a
  freed `bt_conn` can be reallocated at the same address, which would revoke the
  permission of a client that had just been granted it.

Once both are on one thread, the token needs no lock either — which is the main
reason to prefer this over a mutex.

### Turning it off

`CONFIG_TREADMILL_CTRL_POLICY_NONE` restores last-writer-wins and compiles
`radiant_ctrl_arbiter.c` out entirely, so the "none" build really is the old
behaviour rather than a token that always says yes. It is a legitimate choice
when something outside this node already guarantees a single commander, and it
is not a safe default. The `choice` arm is asserted from the generated
`.config` by both `build_all.ps1` and the `build-treadmill` CI job, because a
`choice` always has *some* arm set and silently shipping the wrong one is the
failure this project keeps paying for.

## 4b. The session, the motion rule, and FTMS

**The FTMS service is shared.** `radiant/src/ble/radiant_ble_ftms.c`
(`<radiant/radiant_ble_ftms.h>`, `CONFIG_RADIANT_BLE_FTMS`) is the service, the
Control Point (Request Control, ATT `0xFE` Procedure Already In Progress, ATT
`0xFD` CCC Improperly Configured), Training Status, the Fitness Machine Status
and the Service Data. Its Control Point decision is a pure function,
`radiant_ble_ftms_cp_decide(request, session, caps, owner, auth)`, and
`radiant/tests/ftms` drives the whole decision table. `src/treadmill_ble.c` plugs
the treadmill in: capabilities, ranges, the Treadmill Data record
(`src/treadmill_ftms_data.c`), and the actuators and authorisation, which are
`src/treadmill_cmd.c`. The Fitness Machine Status now reaches **every**
subscriber, the initiating client included; machine-originated changes are
notified too (`0x02` stopped/paused, `0x03` safety key, `0x04` started/resumed,
`0xFF` control lost).

**The session** (`src/treadmill_session.{h,c}`, kernel-free): IDLE, RUNNING,
PAUSED, STOPPED and a latched SAFETY_STOP, driven only by what the machine
reports — FE state edges and the source's events. FTMS Training Status (Idle,
Manual Mode, Post-Workout) and FE-C page 16 (READY, IN_USE, FINISHED for
paused/stopped/safety — FE state 4 is "FINISHED (PAUSED)") are both derived from
it. Every local Stop or Pause, every safety-key event and every accepted FTMS
Reset **increments the epoch**. A safety-key pull latches SAFETY_STOP and
revokes every remote controller; only a local key-in **plus** a console Start or
Stop clears it. The key is UNKNOWN until the source first reports it.

**Moving is not RUNNING.** The belt can sit at 0 inside a RUNNING session (a
console session started at 0, or a remote Stop the machine has not yet turned
into a FINISHED report). The motion rule's "moving" is RUNNING **and** a reported
belt speed above 0 **and** no remote stop, speed 0 or pause accepted since.

**The motion rule.** A motion command is anything that can start the belt, raise
its speed or move the deck. Every path calls `treadmill_motion_permitted(cmd,
session)` — FTMS Start/Resume, Set Target Speed, Set Target Inclination, the
incline half of FTMS Reset, FE-C page 51 and the BLE grade provider — and it
requires all of:

| | Condition |
|---|---|
| (a) | the source's `remote_motion_allowed()`: key present, remote enabled at the console |
| (b) | not in SAFETY_STOP, and the key reported IN |
| (c) | for Start, Resume, a speed above 0, **or any incline change** (FTMS incline, Reset's incline half, FE-C page 51, the grade provider) while the belt is not **moving**: `CONFIG_TREADMILL_REMOTE_START=y` (**default n**). The Set-Speed auto-start is this rule, not a separate one. |
| (d) | the control token, as in §4a: for FTMS **and the grade provider**, the arbiter's owner is BLE (the grade provider gets no weaker token than FTMS); for FE-C, the implicit claim, made only after the page passes its epoch check |

A refusal answers FTMS `0x05` Control Not Permitted or FE-C `REJECTED`; a
refused grade-provider value is dropped. **Stopping always passes**: speed 0,
FTMS Stop and Pause, and Reset's speed half need no authorisation. Reset stops
the belt **first**, then levels the deck. A Reset whose incline half is needed
(an incline capability and a target that is not already 0) and refused still
stops the belt and answers `0x04`; with no incline half to run it succeeds.
Reset's speed half is `set_speed(0)`, or the stop hook when the source has no
speed control (`set_speed` answers `-ENOTSUP`). Any other refusal from either
is `0x04`. `-ENOTSUP` from both is "this machine cannot": a self-paced belt with
no stop hook still Resets (25372b8e). It does not answer `0x04` there, as FTMS
Stop does, because many apps send Reset as they connect (owner decision,
2026-12-27). A target (incline or speed) changes only when the source
accepts the command, so a refused "incline 0" cannot make a raised deck look
level to the next Reset. A speed-0 target is the exception: a requested stop
zeroes the target whatever the driver said.
**Watch for this with apps:** many FTMS apps send Reset straight after Request
Control. On a machine at rest with the deck inclined and
`CONFIG_TREADMILL_REMOTE_START=n`, that Reset needs an incline move the rule
refuses, so it stops the (already stopped) belt and answers `0x04`. Level the
deck at the console, or accept the `0x04`. A Reset while SAFETY_STOP is
latched also runs only its stop half and answers `0x04`, leaving Training
Status and page 16 on the safety stop. A stop the driver refuses still ends
"moving" at once. A refused FE-C page never takes the ANT token: the order is
capability, epoch, motion rule, then the claim.

**The grade provider needs an FTMS controller.** Under exclusive arbitration its
token is the same as FTMS's (owner == BLE), so it acts only while a BLE client
has run Request Control and holds the machine.

**Queued requests cannot outlive a local stop.** The FTMS pending procedure and
the FE-C control-page ring record the epoch on receipt; a changed epoch at
dequeue refuses an actuating request (`0x04` / `REJECTED`) without reaching the
driver. Stops are not refused for it.

`src/treadmill_cmd.c` is the only file that includes `treadmill_source_ctrl.h`,
and each of its calls into the source sits in one of four doors
(`treadmill_cmd_drive_speed/_incline/_start/_stop`) that call the gate on their
first line; each door has its own test. The FTMS hooks gate again with the epoch
recorded at receipt, even though the core has already asked, so no future
caller can reach the source around the rule. A target incline set over FE-C
page 51 or by the grade provider is notified to FTMS subscribers as `0x06`
Target Incline Changed, like one set over FTMS.

**FTMS Reset follows §4.16.2 without disturbing ANT+.** It sets target speed
and incline to 0 (the incline half under the motion rule), revokes control, and
zeroes the FTMS view's elapsed time, distance and elevation gains through a
baseline held in the Treadmill Data encoder (`src/treadmill_ftms_data.c`). The
ANT+ accumulators are untouched, so a head unit tracking the same run never
sees its distance go backwards. One baseline, not one per client: Reset is a
machine procedure whose status goes to every client, and `CONFIG_BT_MAX_CONN`
is 1. **Training Status goes to Idle** (§4.16.2): an accepted Reset returns the
session to IDLE (page 16 READY) and bumps the epoch. The old deviation is
resolved for both the time fields and Training Status.

**FTMS choices where the spec is not explicit:** parameter lengths must be
exact (`0x03` otherwise, including a write longer than the Control Point buffer,
which gets a Response Code rather than an ATT error); Stop and Pause always
reach the machine in every state; Start while RUNNING is `0x04`; a Resume from
PAUSED is under rule (c). FTMS Table 4.15 lists Start/Resume and Stop/Pause as
mandatory, so a missing workout hook is `0x04` for Start/Resume and a
`set_speed(0)` fallback for Stop/Pause, never `0x02`. FE-C pages 50 and 51 are
gated by the arbiter only when page 54 declares Simulation mode; otherwise they
answer NOT_SUPPORTED. The lap toggle flips only on the source's own FINISHED,
not when PAUSED or SAFETY_STOP read FINISHED on page 16.

---

## 5. Porting to your board

1. **Check the radio TIMER.** With no `chosen { radiant,radio-timer }` the
   backend takes TIMER4 on nRF52, TIMER20 on nRF54L or TIMER2 on the nRF5340
   network core, and stops the build if your board already enables that TIMER.
   `boards/nrf54l15dk_nrf54l15_cpuapp.overlay` shows the explicit form, for
   naming another. On nRF52 only TIMER3 and TIMER4 have the five
   compare/capture channels the backend needs, which is a compile-time `#error`
   rather than something to find on the air.
2. **Write your source.** Start from `src/treadmill_source_custom.c`, which
   contains the instructions, and read `src/treadmill_sim.c` as the worked
   example — particularly its ramp, which is what exercises the reporting loop
   that a snap-to-target implementation would short-circuit.
3. **Set the identity.** The device number comes from the identity record the
   node generates on its first boot (ADR 0020); `CONFIG_TREADMILL_DEVICE_NUMBER`
   is only the fallback when that fails. Set the product record,
   `CONFIG_RADIANT_PRODUCT_*` (`radiant_product.h`): manufacturer id, model
   number and hardware revision (placeholder `1`s by default), the
   manufacturer and model names, and the software revision (the repository
   `VERSION` by default). They feed common pages 0x50/0x51 and, with BLE, the
   Device Information Service, and all land on a head unit's or phone's
   device-information screen.
   `CONFIG_RADIANT_PRODUCT_STRICT` (on in `dual.conf`) refuses to configure
   while the manufacturer id is 255, the manufacturer or model name is empty,
   a RadiANT placeholder or still a `product.conf.example` value (anything
   starting `Your `), or the BLE name is a default (`Zephyr`, the app's
   development name) or a template value. It does **not** check the model
   number or hardware revision: their placeholder `1` cannot be told from a
   real 1, so check those yourself.
4. **Set the ranges to match your machine.**
   `CONFIG_TREADMILL_MAX_SPEED_CENTI_KPH`,
   `CONFIG_TREADMILL_MIN_INCLINE_DECI` and
   `CONFIG_TREADMILL_MAX_INCLINE_DECI` are the machine's range, and they bound
   **every** command path, FE-C included: they apply to an FE-C-only build
   with no BLE, where any ANT+ transmitter in range can send page 51. Without
   them page 51 would be limited only by the wire (±100.00 %). With BLE on
   they are also FTMS's Supported Speed Range and Supported Inclination Range,
   which is what a client reads to learn the legal span before commanding one.
   What happens out of range depends on what the command means:
   - a **simulation grade** (FE-C page 51, the BLE grade seam) is a virtual
     road, so it is **clamped** to the range and page 51 still answers PASS;
   - an **explicit** FTMS Set Target Inclination or Set Target Speed is
     **refused** with Invalid Parameter, and the target is left unchanged.

   The range must include 0, because Reset and FE-C's "assume flat" sentinel
   command it; a `BUILD_ASSERT` checks this. **The values must agree with what
   your source will actually accept**: a range wider than the belt can do
   means being commanded into it and then answering Operation Failed, which a
   client reports as a fault rather than as a limit.
5. **Name it.** `CONFIG_BT_DEVICE_NAME` in `ble.conf`. The default is
   `"RadiANT Treadmill"` and it is deliberately not anybody's product name —
   see [ADR 0003](decisions.md#adr-0003)'s
   amendment. The budget is 29 characters (the name is in the scan response,
   not the advertisement) and a `BUILD_ASSERT` enforces it, because an over-long
   name makes `bt_le_adv_start()` return `-EINVAL` and the node then transmits
   ANT+ perfectly while never advertising.

---

## 6. The production checklist

Nine items. Items 4 and 5 are now met by the firmware; they stay listed so the
reason is recorded.

1. **A per-unit device number.** Met by the firmware since
   [ADR 0020](decisions.md#adr-0020): the node
   generates `K_dev` from its own TRNG on first boot and derives its number
   from it. What you check is the same as `hrm-reference-design.md` §5.1: the
   entropy backend is on (`CONFIG_RADIANT_SEC_RNG_ENTROPY=y`, in `prj.conf`) and
   the boot log says `device number N from the identity record`. If it says
   `identity boot failed ... falling back to Kconfig device number`, every
   machine built from that image shares one number — **for a gym that is
   fatal**. `dual.conf`'s strict identity refuses that fallback.
2. **Your own manufacturer id, if you have one.** Never use someone else's. Without
   one, stay on 255, the ANT+ development id: see
   [the heart rate checklist](hrm-reference-design.md#5-the-production-checklist), item 1.
3. **Real model and revision numbers** in the product record,
   `CONFIG_RADIANT_PRODUCT_MODEL_NUMBER` and `CONFIG_RADIANT_PRODUCT_HW_REV` -
   strict identity cannot tell their placeholder `1` from a real 1.
4. **The capability bits match the machine — automatic.** FE-C page 54's
   Simulation bit and FTMS's Target Setting bits are derived from the source's
   non-NULL entry points (`src/treadmill_caps.c`). Leave a setter NULL if the
   machine cannot do it; use `CONFIG_TREADMILL_CAP_*_TARGET` to withhold one it
   can.
5. **The advertised ranges match the machine — automatic,** provided §5 item 4's
   Kconfig range is the machine's: the same values bound every command path and
   fill FTMS's Supported Range characteristics.
6. **Remote motion authorisation.** Implement `remote_motion_allowed()` from the
   real safety key and a console "remote control" setting, and report
   FINISHED/READY promptly after an accepted stop. Leave
   `CONFIG_TREADMILL_REMOTE_START` off unless the machine's own design makes a
   remotely started belt safe, and document it if you turn it on.
7. **The safety key reaches the firmware.** Report its state once at start, and
   `TREADMILL_EVT_SAFETY_KEY_OUT` and `_IN` on every change, even if the key cuts
   the motor in hardware: that is what latches
   SAFETY_STOP, revokes remote control and cancels queued commands.
8. **Bonds and pairing UX.** The control point requires encryption, so a client
   must bond. `dual.conf` enables `CONFIG_RADIANT_BLE_PAIRING_WINDOW`: new phones
   pair only inside a window the console opens (`TREADMILL_EVT_PAIRING_WINDOW`,
   `CONFIG_TREADMILL_PAIRING_WINDOW_S`), bonded ones always reconnect, the least
   recently used bond is evicted only after a new one succeeds, and
   `TREADMILL_EVT_FORGET_BONDS` clears them all. Wire both to a console control;
   then drop `CONFIG_RADIANT_BLE_PAIRING_WINDOW_AT_BOOT_S`, the power-cycle
   stand-in.
9. **Decide what happens when a second client asks for control.** FTMS §4.16.2
   gives control permission to one client at a time; this build's
   `CONFIG_BT_MAX_CONN` is 1, so the branch that would refuse a second client
   exists and is unreachable. Raising the connection count makes it reachable.

---

## 7. Verifying on a bench

Three of these layers are machine-checked and run in CI: host checks (§7.1),
C unit tests (§7.2) and the build matrix (§7.3). The on-air checks (§7.4 to
§7.6, §7.10 and §7.11) need a person and a radio, and each names its
equipment, its steps and its pass criterion. §7.12 is different: an open list
of what a real deck still owes, with no pass criteria yet. The release gate for this
application with real watches, Zwift and phone apps is
[`compatibility-matrix.md`](compatibility-matrix.md) §4.2, and this section
does not repeat it.

Section numbers 7.4a, 7.4b, 7.7, 7.7a, 7.8 and 7.9 are retired. They held the
bench record from 2026-08-15 to 2026-08-17, which is now in
[`evidence/treadmill/section7-history.md`](evidence/treadmill/section7-history.md).

### What is verified, and where

| Behaviour | Verified by | Evidence |
|---|---|---|
| Unit conversions, accumulators, page rotation, the motion rule, the session, capability derivation, the control-owner token | ztest (§7.2), in CI | the suites themselves |
| Every configuration in §2 configures, builds and has the asserted `.config` | §7.3, in CI | `release.yml` `build-treadmill`, `build_all.ps1` |
| Both ANT+ masters (FE-C `0x11` at 8192, SDM `0x7C` at 8134) on the air from one node, with pages 16, 17, 19, 80 and 81 carrying live values | on air, §7.4 | [history §7.4](evidence/treadmill/section7-history.md#74-on-air-ant--partly-run-2026-08-16): 0.84 % and 3.57 % loss over 90 s at −34 dBm |
| BLE advertises FTMS and RSC, serves both services, notifies Treadmill Data at 1 Hz and holds the connection | on air, §7.5 | [history §7.5](evidence/treadmill/section7-history.md#75-on-air-ble--partly-run-2026-08-17) |
| A connected FTMS client costs the FE-C channel nothing measurable | on air, §7.6 | [history §7.6](evidence/treadmill/section7-history.md#76-both-at-once-and-the-number-that-decides-the-design): 9.54 % connected against 9.58 % advertising only, in a room whose floor failed the absolute gate |
| A receiver reports nothing when no peer transmits | on air, §7.11 (lone master) | [history §7.9](evidence/treadmill/section7-history.md#79-resolved-2026-08-17--the-flood-was-the-radio-replaying-its-last-frame): 0 messages from a lone master |
| Acknowledged transfers complete on air between two boards | on air, the two-board exchange in [`testing.md`](testing.md), "FE-C control regression bench" | [history §7.9](evidence/treadmill/section7-history.md#79-resolved-2026-08-17--the-flood-was-the-radio-replaying-its-last-frame): 8 of 8 completed between two RadiANT boards |

Not yet recorded on air: the FE-C control loop against this application
(§7.10), the arbitration refusal on air (§7.10), the FTMS Control Point cases
(§7.5) and the absolute coexistence gate in a quiet room (§7.6).

### Bench setup

- **The node.** An nRF54L15 DK running a `tread_l15`, `tread_fec_only` or
  `tread_ble` image from §7.3 (`scripts/build_all.ps1 -Only tread_*` builds
  them under `build\`). Flash it with `west flash` from the build directory.
- **Its console.** `scripts/capture_log.ps1 -Port <VCOM>`. The DK's VCOM sends
  nothing until DTR is asserted, which the script does.
- **Its device number.** The node derives its number from the identity it
  generates on first boot ([ADR 0020](decisions.md#adr-0020)).
  Read it from the boot log line `device number N from the identity record`.
  4243 (`CONFIG_TREADMILL_DEVICE_NUMBER`) is only the fallback, and a log that
  says `falling back to Kconfig device number` means the identity boot failed.
- **An ANT+ receiver.** A RadiANT USB stick or UART build, driven by
  `tools/ant_verify.py`.
- **A second RadiANT board** for the acknowledged checks (§7.10, §7.11),
  driven by `tools/ant_fec_control.py` or `tools/ant_ack_pair.py`.
- **A BLE central.** The Windows host radio through `scripts/ble_central.ps1`,
  or a phone.

Read the bench's loss floor before trusting any loss figure: see
[`bench-runbook.md`](bench-runbook.md), "Before anything".

### 7.1 Host checks

```
python -m pytest tools/
python scripts/check_profile_registry.py
python scripts/check_test_counts.py twister-out/twister.json
```

Use the NCS toolchain's Python; this project has no system Python.

**Pass:** pytest reports no failure, and both scripts exit 0.

### 7.2 C unit tests

| Suite | What it pins |
|---|---|
| `apps/treadmill/tests/pages` | The state module: every unit conversion, the accumulators, the session, the motion rule, capability derivation, the Reset baseline, and the control-owner token cases (`src/cmd.c`, `src/session.c`) |
| `apps/treadmill/tests/hr_rx` | The heart-rate slave against a stub `radiant_ant_*` layer |
| `radiant/tests/ftms` | The FTMS Control Point decision table, procedure execution, the status builder, Training Status, Service Data and the arbiter (`test_ctrl_arbiter.c`) |
| `radiant/tests/src/test_profile_fec_tx.c`, `test_profile_sdm.c`, `test_rules.c` | The FE-C and SDM page encoders and the `IN_USE` → occupancy rule |

The assertions worth naming: grade `0x4E20` → 0.00 % and `0x4F4C` →
+3.00 %; incline `0x7FFF` → invalid against grade's `0xFFFF`; pages 16 and 19
each at least once in every five messages over a 264-message trace; the
strides→steps doubling; the distance carry exact over a simulated hour; and the
vertical divisor being 10000 rather than 100.

CI runs them with twister on `native_sim` (`.github/workflows/ci.yml`). On
Windows, which has no `native_sim`, run them on a DK:

```
.\scripts\run_ztest_hw.ps1 -App apps\treadmill\tests\pages -NcsVersion v3.4.3
```

**Pass:** every suite reports `SUITE PASS` with `fail = 0`, and
`scripts/check_test_counts.py` holds the count at or above
`tests/expected_counts.yaml`.

These suites reach no kernel object, radio or clock, which is the property
their CMakeLists claim. They prove the conversions and the decisions. They do
not prove the concurrency: §4a's workqueue marshalling is verified by
inspection only (§9).

### 7.3 Build matrix

Every row below is a `$treadmillTargets` entry in `scripts/build_all.ps1`,
which asserts each row's `.config` (or its refusal), not just a green build.
The CI column names the `.github/workflows/release.yml` row that builds the
same configuration, or says there is none. Flash and RAM are from the
2026-08-15 build with NCS v3.2.4 on `nrf54l15dk/nrf54l15/cpuapp` unless stated
([record](evidence/treadmill/section7-history.md#73-build-matrix)); the provenance rows' costs are in
§2.

| Configuration | `build_all.ps1` dir | `release.yml` row | Flash | RAM |
|---|---|---|---|---|
| FE-C + SDM, no BLE | `tread_l15` | "ANT+ FE-C + SDM" | 96.7 kB (6.7 %) | 41.2 kB (21.4 %) |
| FE-C only (`fec_only.conf`) | `tread_fec_only` | "FE-C only (coexistence fallback)" | 95.4 kB (6.6 %) | 40.9 kB (21.2 %) |
| No source (`source_custom.conf`) | `tread_custom` | "custom source (nothing registered)" | 95.5 kB (6.6 %) | 41.0 kB (21.3 %) |
| **+ FTMS + RSC + SMP** (`ble.conf`) | `tread_ble` | "FTMS + RSC" | **245.9 kB (16.9 %)** | **68.5 kB (35.6 %)** |
| **+ ANT+ HR slave** (`ble.conf;hr_rx.conf`, heaviest) | `tread_ble_hr` | "FTMS + RSC + ANT+ HR slave" | **247.3 kB (17.0 %)** | **68.5 kB (35.6 %)** |
| FE-C + SDM on nRF52840 | `tread_52840dk` | "ANT+ node (nRF52840)" | 86.3 kB (8.3 %) | 41.1 kB (15.7 %) |
| Dual preset, test identity (`dual.conf;../../tests/product_test.conf`) | `tread_dual` | "dual preset, test identity" | not measured | |
| Dual preset, no identity: must be refused | `tread_dual_fail` | "dual preset without an identity is refused" | — | |
| Provenance (`provision.conf`), nRF54L15 and nRF52840 | `tread_prov_l15`, `tread_prov_52840` | the zero-cost job's provenance treadmill row | see §2 | |
| Provenance with SDM: must be refused | `tread_prov_sdm_fail` | — | — | |
| Provenance with BLE (`provision.conf;ble.conf`), nRF54L15 only | `tread_prov_ble` | none (no exact row; the closest, "FE-C provenance and BLE SMP", builds `dual.conf;provision.conf` with the test identity on both SoCs) | see §2 | |

The BLE second stack costs about 150 kB of flash and 27 kB of RAM, and the
third ANT+ channel costs almost nothing on top. 68.5 kB is 35.6 % of the
192 KB RAM region that build reported, which leaves room;
on this part RAM, not flash, is the constraint
([Matter flash spike](evidence/matter-flash-spike.md)). These are build numbers:
whether the radio carries two masters and a BLE connection at once is §7.6.

Build with `scripts/build_all.ps1 -Backend core -RadiantBackend nrf`. A BLE
row's `.config` must have `CONFIG_BT=y` **and**
`CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL=y`: `RADIANT_BACKEND_NRF` has
`depends on !BT || RADIANT_BACKEND_NRF_GATE_MPSL` (`radiant/Kconfig`), so
getting this wrong silently builds the **null radio backend** and the board
transmits nothing. Assert, do not eyeball; the script's loop does.

**Pass:** `build_all.ps1` finishes with no `throw`, which covers every
build, every `.config` assertion and both expected refusals.

### 7.4 On air, ANT+

**Needs:** the node on a `tread_l15` image (both masters) or `tread_fec_only`;
an ANT+ receiver; the device number N from the boot log.

**Use a pinned channel, not `ant_scan.py`, to look for this node.** A wildcard
slave latches onto the first sensor it hears and then reports only that one.
With a commercial trainer in the room it reports the treadmill as absent while
the board transmits perfectly, which reads exactly like a dead radio.

```
python tools/ant_verify.py --serial <stick> --profile fec-treadmill --profile sdm `
       --device-number N --device-number N --seconds 300 --json tread-ant.json
```

Give `--device-number` once per profile: given once, it ramps (N, N+1). For a
UART receiver use `--port COMx` instead of `--serial`. With `tread_fec_only`,
drop the `sdm` profile.

**Pass:**

- both channels pair with device type 17 (`0x11`) and 124 (`0x7C`) at device
  number N;
- page 16 carries `equipment_type 19`, a live speed and an advancing distance;
  page 17 carries the incline; page 19 carries the cadence; pages 80 and 81
  carry the node's identity;
- `loss (exact)` is at or under the 1.5 % default ceiling
  (`DEFAULT_MAX_LOSS_PCT`). Judge that only on a bench that passes the
  runbook's fitness check
  ([`bench-runbook.md`](bench-runbook.md#before-anything-is-the-bench-fit));
  otherwise judge the gap to a control receiver hearing a known-good master in
  the same window.

**Page 54 is not in the broadcast rotation.** It is answered on request (page
70), so its absence from a passive capture is correct.

**The two periods beat.** 8192 and 8134 beat against each other with a period
of about 35 seconds, so if the two masters interact badly the symptom is a slow
cycle of loss on both channels, which a short run reads as noise. Run at least
300 s, and use `tread_fec_only` to answer "is it the second master?" in one
build.

### 7.5 On air, BLE

**Needs:** the node on `tread_ble` (or the dual preset); the Windows host radio
or a phone.

**Use `-Mode hold`, not `-Mode connect`.** `connect` is the heart-rate
instrument: it demands service `0x180D`, reports `no Heart Rate service`
against a treadmill and drops the link. `hold` subscribes to FTMS Treadmill
Data instead:

```
scripts\ble_central.ps1 -Mode scan -Seconds 120
scripts\ble_central.ps1 -Mode hold -Name "RadiANT Treadmill" -Seconds 660
scripts\ble_central.ps1 -Mode ftms-conformance -Machine treadmill -Json ftms-treadmill.json
```

**State the scan duration and the `-Name` in any report.** `ble_central.ps1`
defaults to `-Name "RadiANT HR"` and `-Seconds 10`: the strap's name, and a
tenth of the ≥ 90 s that `CONFIG_TREADMILL_BLE_ADV_INTERVAL_MS`'s help says to
budget at a 1000 ms advertising interval. A scan that finds nothing is evidence
only if both are known.

**Pass:**

| Check | Criterion |
|---|---|
| discoverable by name | `RadiANT Treadmill` (or your `CONFIG_BT_DEVICE_NAME`) seen within the scan |
| advertised services | `0x1826` (FTMS) **and** `0x1814` (RSC) |
| FTMS Service Data AD element | present, flags bit 0 set, machine-type bit 0 set. Omitting it is the most common reason a machine is invisible to an app that otherwise works |
| GATT on connect | `1800`, `1801`, `1826`, `1814` |
| Treadmill Data (`0x2ACD`) | notifies at `CONFIG_TREADMILL_BLE_NOTIFY_INTERVAL_MS` (1 Hz by default), not at the 100 ms node tick |
| connection | held for the whole `hold` run |
| `ftms-conformance` | no FAIL; every INCONCLUSIVE re-run or explained ([`compatibility-matrix.md`](compatibility-matrix.md) §5.1). Among its cases: a Control Point write without Request Control gets `0x05` Control Not Permitted, an unencrypted write fails, and a denied motion command is refused |

`ftms-conformance` pairs the host Just Works, so open the pairing window first.
`ftms-conformance` sees only the BLE side. For the cross-protocol check, use a
phone or a BLE client and an ANT+ receiver together: after Request Control, `Set
Target Inclination` of +3.0 % (wire bytes `03 1E 00`) is indicated as success
and appears in FE-C page 17 within one FE-C cycle.

**Check every field's data type and resolution against the GATT Specification
Supplement, not against FTMS v1.0.** FTMS defers all of them to Assigned
Numbers and prints no 16-bit UUID values at all; a scale factor remembered
rather than read is a silent wrong-by-ten.

### 7.6 Both at once

**Needs:** the node on `tread_ble`; an ANT+ receiver on a pinned FE-C channel;
the Windows host radio holding a connection.

This is the measurement that decides the design. The arbiter's other
characterisations cover one master beside BLE and eight masters beside
802.15.4; only this check covers two ANT+ masters plus BLE on one radio
([record](evidence/treadmill/section7-history.md#76-both-at-once-and-the-number-that-decides-the-design)).
Take two arms in the same sitting:

1. **Connected:** start `scripts\ble_central.ps1 -Mode hold -Name "RadiANT
   Treadmill" -Seconds 660`, then run `tools/ant_verify.py --profile
   fec-treadmill --device-number N --seconds 600 --json connected.json`.
2. **Advertising only:** no central, the same `ant_verify.py` line for 300 s
   into `advertising.json`.

**Pass** (`tools/ab_gates.toml` `[gates.coexistence]`): connected minus
advertising ≤ 0.5 pp (`max_delta_pp`), and the connected arm ≤ 1.5 %
(`absolute_ceiling_pct`). Record the absolute value even when the row is judged
on the delta.

Traps:

- **Do not take an A/B/A across separate sittings in this room.** Its loss
  floor is 5–8 % and unstable, which voids the spread. A run that meets the
  delta and fails the ceiling with every missing packet reported as `RX_FAIL`
  is losing packets on the air, not in the host or the scheduler; the
  [recorded run](evidence/treadmill/section7-history.md#76-both-at-once-and-the-number-that-decides-the-design)
  reads exactly that way.
- `ant_verify.py`'s liveness line reports `the event counter advanced on 0 of
  N packet pairs` on this profile. FE-C pages 16, 17 and 19 carry no event
  counter, so this is most likely the generic counter rule applied to a
  profile without one. It is unconfirmed: do not read it as a pass or a
  failure. Accumulator-continuity violations that scale with the lost packets
  are loss, not a defect.
- `[gates.loss_exact]`'s availability is inverted in a way that has produced
  phantom bugs; read `tools/ab_gates.toml`'s header before believing a bad
  number.

### 7.10 The control loop and arbitration

**Needs:** the node; a second RadiANT board as the FE-C controller (a USB
stick, or a UART build with `--port`); for arbitration, also a BLE central
able to take FTMS control.

**First prove the controller can originate.** Run the read-only request
against a known-good FE-C machine. It changes nothing, and it separates "this
controller cannot originate" from "that machine refused":

```
python tools/ant_fec_control.py --serial <stick> --device <commercial trainer> --request-page 54
python tools/ant_fec_control.py --serial <stick> --device N --grade 3.0
```

`ant_fec_control.py` exits 0 only if the command was both acknowledged and
answered with a page 71 Command Status. The retry is in the tool
(`--attempts`), not in the firmware: Rev 5.1 §5.4.3 gives a single-packet
acknowledged transfer no retries.

**Pass, control loop**, starting from a flat deck: exit 0; the tool prints
`page 71: last command 51 ... status 0 (PASS)`; and within the default 10 s
`--watch-seconds` window it prints `page 17: incline now +3.00 %` (±0.01 %,
the field's resolution). The simulator ramps incline at 1.5 % per second
(`INCLINE_RAMP_CENTI_PER_S`, `src/treadmill_sim.c`), so +3.00 % arrives in
about 2 s plus the page rotation; a real source sets its own bound. Page 51's *commanded* grade is an unsigned `uint16` with
a −200.00 % offset (flat is `0x4E20`); page 17's *reported* incline is a plain
signed `int16`. Decoding one with the other's equation turns +1.20 % into
−198.8 %.

**Pass, arbitration** (§4a): with a BLE client holding FTMS control, the same
`--grade` command is answered with page 71 status 3
(`RADIANT_PROFILE_FEC_CMD_STATUS_REJECTED`), page 17 does not move, and the
FTMS client's target stands. `ant_fec_control.py` still exits 0 here, because
the command was delivered and answered: read the status it prints. After the client releases
control, the command succeeds.

### 7.11 Receive-path regression: the lone master

**Needs:** one RadiANT board; no other ANT originator on the air.

```
python tools/ant_ack_pair.py --lone-master --master-port COMx
```

It opens a master, transmits, and requires that nothing is reported as
received. **Pass:** exit 0. A receive path that replays its last frame fails it
in an empty room. For the two-board acknowledged exchange, see `--sends` in
the tool's header and [`testing.md`](testing.md), "FE-C control regression
bench", which gates a slave-originated exchange against an independent SDK
master.

When counting either end, **keep three numbers apart**: the receiver's own
slots transmitted (4 Hz), broadcasts received, and acknowledged packets
received. Any number near `4 × seconds` is a slot count until proven otherwise.

### 7.12 What a real deck still has to show

Nothing in this section involves a motor controller or an incline actuator:
every result above is against the simulator. This is an open list with no
pass criteria yet. A port to a real machine still owes:

- the control loop of §7.10 against the real source, including a setpoint the
  belt cannot reach (the source must answer Operation Failed, and the Kconfig
  range of §5 item 4 must match what it accepts);
- the safety key reaching the firmware (§6 item 7): pulling it latches
  SAFETY_STOP, revokes remote control and cancels queued commands;
- `remote_motion_allowed()` from the real key and console setting (§6 item 6);
- the [`compatibility-matrix.md`](compatibility-matrix.md) §4.2 rows on the
  release image, and the matrix's "real controller integration" condition for
  calling it manufacturer-ready.

---

## 8. Gym occupancy: what the treadmill does and does not do

**Nothing new on the treadmill at all.** A machine built for §1–§7 is already a
gym occupancy sensor to any dongle that cares: it broadcasts FE-C, an
`apps/dongle_thread` receives, and the bridge publishes.

Do not put Thread on the treadmill. `docs/radiant-bridge.md` §13 lists the
bridge as a Thread Router, Leader or Border Router as **"Not deferred — refused,
on one radio, permanently"** ([ADR 0011](decisions.md#adr-0011)).

**And occupancy stops being a stretch here.** `docs/radiant-bridge.md` §8.2
admits the derived booleans stretch Matter's Occupancy Sensor ("a rider is
occupying the trainer"). A treadmill is the case where it is not inference at
all: FE-C page 16 byte 7 carries an explicit FE state, which is the machine's own
report. `radiant_rules.c` now turns `IN_USE` into `RADIANT_FIELD_OCCUPANCY` on
`RADIANT_RULE_FIELD_EQUIPMENT_IN_USE` — no vocabulary addition needed, because
occupancy `0x02` is already in all three copies.

**What remains open, and it is a measurement rather than a feature.**
`RADIANT_BINDING_MAX` is **8**, and its own comment says it was "sized with the
Matter endpoint count, ANT tracked-channel count, and coexistence budget
together — raising it is a radio decision, not a memory one". A gym with twenty
treadmills needs twenty tracked 4 Hz slave channels on one receiver, and the
largest concurrent load ever measured in this repository is eight ANT masters.
Nothing says it fails; nothing says it works. **Run N synthetic FE-C masters
against one dongle, climb past 8, and record where loss or sweep throughput
falls over.** If the answer is under twenty, the shape is one dongle per bank of
machines — which is fine, and much better discovered on a bench than in a gym.

Three smaller notes, one nastier than it looks:

- **Binding is explicit opt-in, always** (§10.1 rule 1: "no promiscuous ingest,
  ever"). Reasonable for a gym operator, and it means a provisioning flow for N
  machines.
- **Removing a pairing ends its identity.** Pairings survive a reboot
  (`CONFIG_ANT_DONGLE_BINDING_STORE`, default y). A machine whose pairing is
  removed by a button press and paired again gets a **new uuid**, hence new MQTT topics and a fresh set of Home
  Assistant entities, and the old ones stay behind as orphans.
- **Publish pacing is specified and not implemented.** `mqtt_sink.c` publishes
  every sample it is handed. The derived booleans are change-only so occupancy
  is fine; raw speed and FE state at 4 Hz × N machines is not.

The privacy argument that makes `docs/radiant-bridge.md` §10 careful about heart
rate mostly evaporates here: "treadmill 7 is in use" is machine state, not
biometric data about a person.

---

## 9. Known limits

- **The simulator is the only hardware.** Nothing is validated against a motor
  controller or an incline actuator.
- **The FE-C control loop is verified only between RadiANT boards.**
  Acknowledged transfers complete on air between two boards (the two-board
  exchange in [`testing.md`](testing.md), "FE-C control regression bench"),
  and a lone master reports nothing it did not receive (§7.11), so the
  control loop and §4a's arbitration refusal can both be exercised (§7.10). Neither has a recorded on-air result against
  this application yet, and the loop against a real machine is §7.12.
- **The FTMS GATT glue is untested by ztest.** The decisions are not: the
  Control Point decision table, procedure execution, the status builder,
  Training Status, Service Data (`radiant/tests/ftms`), every motion path, the
  session, capability derivation and the Reset baseline
  (`apps/treadmill/tests/pages`). What remains is `radiant_ble_ftms.c` and
  `treadmill_ble.c` themselves — attribute tables, `write_cp()`'s ATT errors,
  indications — covered by `BUILD_ASSERT`s, the build rows and §7.5's bench
  procedure.
- **The workqueue conversion is not covered by a test either.** §4a's marshalling
  is what makes the lock-free state and the lock-free token sound, and no ztest
  can see it — `test_both_control_paths_land_on_one_target` drives both paths
  sequentially on one thread, so a pass there proves the *conversions* and says
  nothing about the concurrency. It is verified by inspection only, and a pass
  on that suite must not be read as covering it.
- **Memory: measured, and it is fine.** §7.3 has the table. The heaviest
  configuration is 247 kB flash and 68.5 kB RAM on an nRF54L15 — 17 % and 36 %.
  The concern was real (the `archive/spikes/mpsl_arb` spike measured the BLE
  second stack at +78.7 kB flash / +16.0 kB RAM before two hand-written GATT
  services, SMP and a bonding store were added on top) and the answer came out
  comfortable. `docs/radiant-bridge.md` §11 still rates nRF52840 as "very
  tight" for a *full bridge* build; this application is not that, and its
  nRF52840 row is 8 % flash and 16 % RAM — but it is ANT+ only, and treat
  nRF54L15 as the target and nRF52840 as build-verified, exactly as `hrm_ble`'s
  own matrix does.
- **Page layouts of varying strength.** `radiant_profile_fec_tx.h` and `radiant_profile_sdm.h`
  both open with an honesty block separating the layouts that carry a table
  citation from the ones recorded by byte offset. Believe a bench run over
  either header.
- **Zwift's native treadmill incline is out of scope.** Zwift sends route grade
  to a KICKR RUN over a *proprietary Wahoo service*, not over FTMS's control
  point and not over FE-C. `treadmill_ble_grade_provider_register()` is a named
  seam with nothing behind it; implementing the protocol would need its own ADR
  in the shape of [ADR 0002](decisions.md#adr-0002), which is the
  same ruling `docs/evidence/notes/ble-running-dynamics-notes.md` already carries for the
  Garmin BLE path.
- **No procedure timeout on the FTMS control point.** FTMS v1.0 §4.16.4 is
  titled "Procedure Timeout" and gives none. The commonly-assumed 30 s is not in
  the spec, and this implementation does not invent one.
- **Grade from the provider seam obeys the motion rule.** A registered grade
  provider's value is a simulation grade like FE-C page 51: clamped to the
  machine range, and dropped when `treadmill_motion_permitted()` refuses it
  (and, under exclusive arbitration, while an FE-C controller holds the token).
