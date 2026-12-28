# The heart-rate node: a manufacturer reference design

Checked by: `.github/workflows/release.yml`'s `build-node` job (every configuration
named in §2 and §4 is built there and its `.config` asserted symbol by symbol),
`apps/hrm_ble/tests/sim_sched` (§6's first drift check), `apps/hrm_ble/sample.yaml`
and `scripts/build_all.ps1`'s node rows. **§7's bench procedures are narrative** —
they name numbers that were measured once, on one bench, and nothing re-measures
them.

`apps/hrm_ble` is an ANT+ heart-rate monitor built entirely out of `radiant` and
`radiant/src/profiles/`. It is the design a manufacturer copies.

---

## 1. What this is, and what it is not

**What it is.** A complete ANT+ device type 0x78 sensor: the clean-room link
layer, a real profile with page 0x00's event count and event time, the common
pages 0x50/0x51 a head unit reads, the hostless identity record of ADR 0009, and
— optionally — the SIG Heart Rate Service over BLE on the same radio, arbitrated
through MPSL timeslots. It was the first image in this repository where RadiANT
transmits as a **master** with a profile on top.

**What it is not.**

- **It is not a product.** §5's checklist has fourteen items, and several of them
  (the manufacturer ID, the placeholder revisions, signing) are yours to do.
- **It is not a bench instrument, though its intervals are shaped like one.**
  An ANT+ master owns its slot phase, so a BLE coexistence measurement needs a
  node whose ANT+ side is a master; a dongle, being a slave, cannot stand in.
  The intervals in §3 serve that purpose and are load-bearing, not vestigial.
- **It is not Garmin-compatible beyond ANT+.** The BLE half is the standard SIG
  service, not Garmin's proprietary Multi-Link/GFDI, and it carries no running
  dynamics. See `docs/evidence/notes/ble-running-dynamics-notes.md`. Over ANT+,
  `rd.conf` adds running dynamics (`0x1E`) on a second channel.
- **It carries no RadiANT extension pages.** The compat layer is linked and
  inert: `radiant_profile_hr_set_compat()` is never called, so on the air this is a plain
  ANT+ 0x78 sensor. A strap that measures BLE coexistence must broadcast
  exactly what a commercial strap broadcasts, and that is also the right
  default for a reference design.

---

## 2. Build and flash

```powershell
. .\scripts\env.ps1 -Bundle 5f5ef0cea0 -NcsVersion v3.4.3
Push-Location C:\ncs\v3.4.3
west -z C:\ncs\v3.4.3\zephyr build -s <repo>\apps\hrm_ble `
     -d <repo>\build\node -b nrf54l15dk/nrf54l15/cpuapp -p always `
     -- -DRADIANT_BACKEND=nrf
Pop-Location
```

`west` must run with its working directory inside the workspace even though
`-s`/`-d`/`-z` all point elsewhere: `build` is an extension command discovered
through the manifest.

### The configurations

| Fragment | What it adds |
|---|---|
| *(none)* | ANT+ only. The baseline, and where a port starts |
| `ble.conf` | SIG HRS over BLE (`radiant_ble_hrs`, DIS, appearance 833), plus the MPSL gate. ANT+ keeps transmitting while a phone is connected, which is also the arm that actually stresses the arbiter |
| `dual.conf;product.conf` | the shippable dual-radio preset: `ble.conf`'s contents plus strict product identity (`product.conf` is your copy of `product.conf.example`; without it the configure is refused) |
| `ble.conf;ble_suppress.conf` | …but ANT+ stops for the duration of a BLE connection |
| `sensor_example.conf` | the seam's second implementation instead of the simulator |
| `sensor_custom.conf` | no implementation of the seam at all — the integrator's starting point |
| `rd.conf` (alone or after `ble.conf`) | an HR-RD strap: ANT+ Running Dynamics on a second channel when a display asks for it (§7a) |
| `lowpower.conf` (alone or after `ble.conf`) | the battery preset (`CONFIG_HRM_BATTERY`): no log, console or UART driver; off-body standby after 15 s without skin contact; the node tick at 500 ms instead of 100 ms; the HFXO released between slots where the board allows. Build it with `boards/sense_wake_<board>.overlay`. See [`battery-builds.md`](battery-builds.md) |

### The one flag people get wrong

```
-Dhrm_ble_EXTRA_CONF_FILE=ble.conf
```

**The prefix is the basename of the application directory**, because that is how
sysbuild derives an image's name. While this directory was `strap/`,
`-Dstrap_EXTRA_CONF_FILE=` was right; after the rename the same flag named an
image that does not exist. CMake said nothing beyond its end-of-run
"manually-specified variables were not used" warning, `CONFIG_BT` stayed unset,
`radiant/Kconfig`'s `depends on !BT || RADIANT_BACKEND_NRF_GATE_MPSL` was
satisfied by its `!BT` half, and **the BLE image built green with no BLE in it.**

That is a measured claim, not a plausible one: two builds, one with the flag and
one without, produced **byte-identical `.config` files**, the with-flag one
recording `# CONFIG_BT is not set`.

Three things stand between that and a repeat, and none of them is a comment:

1. `build-node` in CI asserts the resulting `.config` symbol by symbol. A
   build-only check passes the no-op without noticing; only a read-back does not.
2. `CONFIG_HRM_BLE_HRS` `select`s the MPSL gate and `default`s
   `MPSL_TIMESLOT_SESSION_COUNT` to the gate's sessions (2 with the default
   `RADIANT_GATE_MPSL_D2`), so turning BLE on carries the interlock
   with it however it is turned on.
3. `apps/hrm_ble/CMakeLists.txt` fails the configure with a named message if
   `CONFIG_BT` is set without `CONFIG_HRM_BLE_HRS`.

A bare `-DEXTRA_CONF_FILE=` is no better than the wrong prefix — it lands in the
sysbuild cache and never reaches the image — and neither is a bare `-DCONFIG_x`.
That is why even the sensor choice travels as a conf fragment.

---

## 3. The sensor seam

`apps/hrm_ble/src/hrm_sensor.h` is the one boundary a manufacturer implements.
Read its header before anything else in the application; the reasoning below is a
summary of it.

### Shape

```c
struct hrm_sensor_api {
	int  (*start)(const struct hrm_sensor *sensor);   /* required */
	int  (*stop)(const struct hrm_sensor *sensor);    /* optional */
	void (*poll)(const struct hrm_sensor *sensor);    /* optional, node tick */
	void (*suspend)(const struct hrm_sensor *sensor); /* optional, standby */
	void (*resume)(const struct hrm_sensor *sensor);  /* optional, standby */
};

int  hrm_sensor_register(const struct hrm_sensor *sensor);
void hrm_sensor_report_beat(uint16_t event_time_1024);
void hrm_sensor_report_rate(uint8_t bpm);               /* any context */
void hrm_sensor_report_contact(bool detected);          /* any context */
uint16_t hrm_sensor_now_1024(void);

/* struct hrm_sensor also carries `bool contact_supported`: a capability,
 * fixed at registration. */
```

A driver may report beats, rates or both; both radios work either way. A rate
**goes stale**: each report (a repeat of the same value included) and each beat
keeps it valid for `CONFIG_HRM_BPM_STALE_MS` (3000 by default, at least 2500),
after which ANT+ byte 7 and the BLE rate are both 0. A driver that can sense
skin contact sets `contact_supported` and calls `hrm_sensor_report_contact()` on
every change; losing contact invalidates the rate on both radios at once and
discards RR-Intervals not yet sent. Beats and rates reported while contact is
lost count on ANT+ (beats) and nothing else.

**A gap never revives an old rate.** After contact loss or expiry the last
reported value is not shown again: until a fresh `hrm_sensor_report_rate()`,
both radios carry a rate derived from the snapshot's own recent valid
RR-Intervals (60·1024 / their mean), and 0 until there is at least one. A
driver that never reports a rate gets the derived rate throughout.

### Why it is push, and why not the two obvious alternatives

**Push (source-driven), not poll.** A real detector is an ISR on an analogue
front end's comparator line; it knows *when the beat happened*. An application
tick only knows when it last looked, and cannot recover the difference. The
direction is the design.

**Not Zephyr's `sensor` API.** `zephyr/drivers/sensor.h` has no heart-rate
channel and no beat trigger, so a heart-rate driver must invent an unnamed
`SENSOR_CHAN_PRIV_START + n` — which is a smell, but not the reason. The reason
is that it is a *poll-a-scalar* model and a beat is an *edge*. A sensor-API strap
re-derives the beat instant from whatever tick did the fetch, which is
structurally the same mistake that produced the 72-versus-66.7 bpm drift bug
this application already shipped once (§6). Adopting it would have made that bug
the architecture.

**Not a weak symbol.** A weak default a manufacturer overrides is one signature
typo away from silently keeping the default — which here means a shipped chest
strap reporting a constant simulated 72 bpm.

### Why the seam is here and not lower

`radiant_profile_hr_beat(&hr, event_time)` plus `radiant_profile_hr_set_computed(&hr, bpm)` is
precisely what ANT+ page 0x00 carries. A seam that did not match the wire format
would make every integrator write the same adapter to get back to it.

### The concurrency rule

`radiant_profile_hr` has no lock and is **already** reached from two contexts: the system
workqueue, which advances the accumulators, and the radiant callback path
(`radiant_ant_on_message()` → `load_next_page()` → `radiant_profile_hr_next()`), which reads
them. An ISR-driven sensor would make that three-way.

So `hrm_sensor_report_beat()` does not touch `radiant_profile_hr` at all. It pushes
one `{seq, event_time}` record into a lock-free single-producer/single-consumer
ring (`src/hrm_beat_ring.h`, 8 entries, Zephyr atomics so the slot store is
ordered before the index that publishes it) and submits one work item. The
handler runs on the workqueue (context 1, which already existed) and drains
**every** record, so a coalesced submission still yields every beat-to-beat
interval. A beat that finds the ring full is not stored but still advances the
sequence number, so the ANT+ event count stays exact and the intervals across
the overflow are dropped — a missing RR-Interval is legal, a wrong one is not.

Each record updates **one snapshot** (the module's `<radiant/radiant_sensor_hr.h>`):
`{bpm, stale deadline, contact, RR baseline, pending RR}`. ANT+ byte 7 and the
BLE Heart Rate Measurement are both read from it, so a receiver on either radio
cannot see a rate the other does not. BLE notifies at **1 Hz** while a collector
is subscribed — the snapshot plus the pending RR-Intervals, oldest first; those
the ATT MTU cannot carry wait for the next notification (HRS 1.0 §3.1.1.5), and
only what a successful notification carried is removed — so BLE does not
depend on whether the driver reports beats, rates or both. The pending buffer
(16) drops its oldest entry when full, the one legal loss.

The worker's pass order is its own kernel-free, tested function
(`src/hrm_sensor_pass.h`): a new contact loss first, then the rate, then the
beats, then contact as it is **after** the drain. So beats drained in a pass
that starts with contact lost — noise while off the skin, even if the regain
arrived before the pass ran — count on ANT+ and produce no interval and no rate.

When the ring overflowed, ANT+ gets one profile update for the coalesced beats
(`radiant_profile_hr_beats()`): the count advances by n and page 4's previous
event time stays at the last beat really delivered. **A receiver may treat page
4's (current − previous) as an R-R interval only when the event count advanced
by exactly 1**; a larger jump spans several beats.

The consumer compares sequence numbers with modular arithmetic, never with `<`,
which is why 16 bits suffice. The ring is **single-producer by construction**:
exactly one sensor registers, so exactly one context reports beats. That is what
`hrm_sensor_register()`'s `-EEXIST` exists to keep.

### The Kconfig is a `choice`, and that is the safety property

`HRM_SENSOR_SIMULATED` (default) / `HRM_SENSOR_EXAMPLE` / `HRM_SENSOR_CUSTOM`.

A `bool` ("enable the simulator") lets a manufacturer forget to turn it off. A
`choice` makes that unrepresentable: exactly one arm compiles, exactly one
`hrm_sensor_register()` call links, and the boot log names which.

Under `HRM_SENSOR_CUSTOM` **nothing in this tree implements the seam**. If your
code does not call `hrm_sensor_register()`, the node logs an error and transmits
`RADIANT_PROFILE_HR_INVALID_BPM` forever. That is the correct failure and is deliberately
**not** a fallback to the simulator: a strap quietly reporting a simulated rate
on a real chest is invisible from the receiving end; a strap reporting nothing is
not.

Note that `RADIANT_PROFILE_HR_INVALID_BPM` is **0**. On this profile `0xFF` is a real
255 bpm and is not a sentinel.

### A worked example

```c
/* my_afe.c - a driver for a real front end. */
#include "hrm_sensor.h"

static void afe_comparator_isr(const struct device *port, ...)
{
	/* If your AFE latched the edge into a timer capture, convert THAT to
	 * 1/1024 s and pass it. hrm_sensor_now_1024() is the fallback, not the
	 * goal: the whole reason the seam takes an instant is so a driver that
	 * has a better one can use it. */
	hrm_sensor_report_beat(hrm_sensor_now_1024());
}

static int afe_start(const struct hrm_sensor *s)
{
	/* Power the AFE, configure the comparator, enable the interrupt. */
	return 0;
}

static void afe_poll(const struct hrm_sensor *s)
{
	/* Each node tick (CONFIG_HRM_NODE_TICK_MS: 100 ms, 500 ms in the battery
	 * build), thread context. Contact detection, AGC, battery. Compute your
	 * averaged rate here if you average one - and see §6, because your
	 * averaging code is at least as likely to disagree with the accumulator
	 * pair as the scheduler was. */
	hrm_sensor_report_rate(my_averaged_bpm());
}

static const struct hrm_sensor_api afe_api = {
	.start = afe_start,
	.poll  = afe_poll,
};
static const struct hrm_sensor afe_sensor = {
	.name = "ACME AFE-1",   /* logged at boot, verbatim */
	.api  = &afe_api,
};

static int afe_register(void) { return hrm_sensor_register(&afe_sensor), 0; }
SYS_INIT(afe_register, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
```

Build it with `-Dhrm_ble_EXTRA_CONF_FILE=sensor_custom.conf` and add your `.c` to
`apps/hrm_ble/CMakeLists.txt`. `src/hrm_sensor_example.c` is the same shape,
compiled in CI, with the ISR-context rules spelled out inline.

---

## 4. Porting to your board

There is no board file that will be right for your hardware, so the checklist is
worth more than any of the three in `apps/hrm_ble/boards/`.

1. **The radio TIMER, which must have at least five CC channels, or four on
   nRF52.** The backend needs `t_sync` capture, RX start, window close, a
   software now-capture and TX start. Receive-start and transmit-start cannot
   share a compare on nRF53 and nRF54L, because a DPPI event may publish to only
   one channel; nRF52's PPI lets them. Too few is a compile-time `#error`. With no
   `chosen { radiant,radio-timer }` the backend takes a per-family default -
   TIMER4 on nRF52 (TIMER3 or TIMER2 on a part without it), TIMER20 on nRF54L, TIMER2 on the nRF5340 network core - as
   long as that node is still `status = "disabled"`, i.e. no Zephyr driver owns
   it; a board that enables it for anything else gets a build error asking for
   the chosen node. Name it explicitly (chosen node plus `status = "okay"`, which is
   what every board file in `apps/` does) when you want a different TIMER or want
   the claim visible in devicetree. The `status` is bookkeeping only: the backend
   reads the node's address and `cc-num` and nothing else, and an nRF54L15 image
   built with timer20 disabled is byte-identical to one built with it enabled.
   A bus fault here is not the node's status. The fault class is a wrong
   hardcoded address (0x400F0000).
   - ⚠ On nRF54L, `mpsl.rst` lists MPSL as owning TIMER10 **and** TIMER20 while
     `mpsl_hwres.h` reserves only TIMER10. TIMER20 was **measured** not to
     collide on the nRF54L15, and TIMER22 behaved identically. If a future MPSL
     revision claims it, this is the line that moves.
2. **A `storage_partition`,** because `CONFIG_SETTINGS_NVS` backs the identity
   record and `radiant/src/node/Kconfig` makes `RADIANT_SEC` non-optional — every
   part of `node_ident` derives keys, down to the boot counter's epoch. A node
   without it is a node with no identity, which is the one thing ADR 0009 says a
   node must have.
3. **The LFCLK source.** The ANT+ channel period is 8070 counts of 32768 Hz; an
   RC oscillator's tolerance shows up directly as a rate a receiver has to
   re-track.
4. **The 22-character device-name budget,** if you build the BLE half. See §5.5.

`apps/hrm_ble/boards/` has `nrf54l15dk` (the one board any of this has run on),
`nrf54lm20dk` and `nrf52840dk`. **The last two are build-verified only.** The
nRF52840 entry exists because `RADIANT_BACKEND_NRF` depends on
`SOC_COMPATIBLE_NRF52X || SOC_COMPATIBLE_NRF54LX` and until it was added only the
nRF54L half was ever compiled — on the family most existing ANT+ silicon actually
is. `radiant/Kconfig` records that the nRF52840's on-air behaviour is *predicted*
from the nRF54L15 measurements and has not been confirmed. Do not read a green
build as a working node.

---

## 5. The production checklist

Fourteen items. Items 3 and 4 are met by the firmware since ADR 0020 — see §5.1 for
what you still check.

1. **Manufacturer ID.** Set `CONFIG_RADIANT_PRODUCT_MANUFACTURER_ID` to your own ANT+
   ID if you have one. Never use someone else's. Without one, stay on the default 255
   and say so in your product's documents. It is the ANT+ development ID: a display
   may show no maker name, or "development". `CONFIG_RADIANT_PRODUCT_STRICT` (item 2)
   refuses 255, so set it to `n` in `product.conf` and check by hand what it checks
   for you: the names, and that the boot log takes the device number from the identity
   record (item 3).
2. **Model number, hardware and software revision, names.** Common pages
   0x50/0x51 (and page 0x02) and, with BLE, the Device Information Service come
   from one record, `CONFIG_RADIANT_PRODUCT_*` (`radiant_product.h`). The model
   number and hardware revision default to placeholder `1`s and the names to
   placeholders; the software revision defaults to the repository `VERSION`.
   A head unit's device-information screen displays them, and placeholders
   look exactly like real values from the outside.
   `CONFIG_RADIANT_PRODUCT_STRICT` (on in `dual.conf`) refuses to configure
   while the manufacturer id is 255, the manufacturer or model name is empty,
   a RadiANT placeholder or still a `product.conf.example` value (anything
   starting `Your `), or the BLE name is a default (`Zephyr`, the app's
   development name) or a template value. It does **not** check the model
   number or hardware revision: their placeholder `1` cannot be told from a
   real 1, so check those yourself.
3. **Device number from the identity record, not from Kconfig.** The boot log
   must say `device number N from the identity record`.
   `CONFIG_HRM_DEVICE_NUMBER` is used only when identity boot fails, and the
   log then says so at error level — a unit on that branch shares its number
   with every other unit built from the same image. ADR 0009 makes the number a
   property of the node's identity, not of the image.
4. **`K_dev` exists,** per ADR 0009. Since ADR 0020 the node generates it from
   its own TRNG on first boot (`identity provisioned on first boot`, once), so
   this needs an entropy backend in your build
   (`CONFIG_RADIANT_SEC_RNG_ENTROPY=y`, on in `prj.conf`) and nothing else. A
   factory that writes its own key through `radiant_node_ident_provision()` keeps it.
5. **The 22-character BLE name budget.** Against the 31-byte legacy advertising
   payload: flags `1+1+1 = 3`, UUID16 list `1+1+2 = 4`, name `1+1+N = 2+N`, so
   `9 + N ≤ 31` and **N ≤ 22**, not the "~24" sometimes quoted. Over the budget, `bt_le_adv_start()` returns `-EINVAL`, and
   `main.c` calls `(void)hrm_ble_start()` — so an over-long product name ships a
   node that transmits ANT+ perfectly and **never advertises**, with the only
   evidence a log line on a board with no console attached. A `BUILD_ASSERT`
   enforces the budget. The appearance (833) goes in the scan response, so it costs
   this budget nothing. HRP does not require an appearance; it is good practice
   (the phone shows a heart-rate icon, a collector can filter on it).
6. **Beat-schedule drift.** See §6 — this is the item with the history.
7. **The suppression policy.** `CONFIG_HRM_SUPPRESS_ANT_WHEN_CONNECTED` defaults
   off: the strap keeps transmitting ANT+ while a phone is connected, so a watch
   and a phone are served at once, and the MPSL gate arbitrates the two stacks
   for the whole connection. Turning it on (`ble_suppress.conf`) stops ANT+
   while connected, because the phone already gets the rate over the SIG
   service; that saves air and power, but a watch on ANT+ loses the strap until
   the phone disconnects. Decide it deliberately; it changes what your device
   costs in air.
8. **Never ship `-DRADIANT_BACKEND=null`.** A null-radio node boots, logs
   `transmitting`, and puts nothing on the air — indistinguishable from a dead
   antenna. `radiant_assert_backend()` in the application's `CMakeLists.txt` and
   the `.config` read-backs in CI and `build_all.ps1` are what catch it; the
   failure has cost this project a Feather flash and a whole session, twice.
9. **The honest gaps.** This application has **no signing, no watchdog and no
   version string.**
   - Signing: whatever the target's bootloader supports. On UF2 targets the
     answer is nothing at all and physical access is the trust boundary.
   - Watchdog: **deliberately absent, and not an oversight.** On a node with a
     4.06 Hz transmit obligation *and* an MPSL timeslot user, the feeding policy
     has to tie to the slot rather than to a 1 Hz thread. Get it wrong and you
     ship a strap that resets during a BLE connection, which reads from the far
     end as an intermittent radio — the most expensive class of symptom to chase.
     A watchdog added as a hygiene checkbox here is worse than none.
   - Version: there is no `VERSION` file in this repository yet, so
     `APP_VERSION_STRING` is unavailable.
10. **The Device Information Service strings.** The Heart Rate Profile requires
    DIS, and a phone's device screen shows it. Manufacturer Name and Model
    Number come from `CONFIG_RADIANT_PRODUCT_MANUFACTURER_NAME` /
    `_MODEL_NAME`, the revisions from the product record, and the Serial Number
    from the unit's 32-bit serial (absent under `RADIANT_PRODUCT_PRIVACY`,
    which `dual.conf` sets; put `CONFIG_RADIANT_PRODUCT_PRIVACY=n` in
    `product.conf` to show it).
    Check them in nRF Connect on a real unit; strict mode refuses only the
    placeholders it can recognise.
11. **Contact support and contact status.** Set `contact_supported` in your
    `struct hrm_sensor` only if your front end has a lead-off detector, and call
    `hrm_sensor_report_contact()` on every change. Support is the BLE
    Measurement's "contact supported" bit and never changes during a
    connection; status is the "detected" bit, live. Claiming support without
    reporting status shows a strap permanently "on the chest"; Zephyr's stock
    HRS does exactly that, which is one reason this application does not use
    it.
12. **RR-Intervals.** They are derived from the instants you pass to
    `hrm_sensor_report_beat()`, in 1/1024 s, so their quality is your
    timestamp's quality: pass the AFE's captured edge, not
    `hrm_sensor_now_1024()` read late in a thread. A collector computing HRV
    sees every jitter you add. A driver that reports only a rate sends no
    RR-Intervals, which is legal.
13. **Rate expiry.** `CONFIG_HRM_BPM_STALE_MS` (3000) is how long a rate stays
    valid without a report or a beat. Report your rate at least that often while
    you have one; when your detector loses the signal, stop reporting (or report
    0) and both radios show "no reading" instead of the last value forever. After
    that gap the old value never returns: beats bring back a rate derived from
    their intervals until you report a fresh one. The same number is the longest
    RR-Interval sent, which is why it cannot go below 2500 ms (30 bpm is a
    2000 ms interval).
14. **Reconnect.** Advertising restarts from `recycled`, retries with backoff and
    has a watchdog (`radiant_ble_adv`), so a dropped link or a failed restart
    does not leave the unit undiscoverable. Verify it on your hardware: force a
    link drop and power-cycle, and check that the collector reconnects and the
    ANT+ side never paused (§7).

### 5.1 Identity: closed by ADR 0020

Of the ways to provision `K_dev` (a bench-only first-boot flag, a one-shot
provisioning image, a factory programmer step,
[history](evidence/hrm/history.md#identity-the-gap-before-adr-0020)), [ADR
0020](decisions.md#adr-0020) chose a fourth: **the node generates `K_dev` from
its own TRNG on the first boot that finds no `K_dev` record**, with no factory
tooling, and the key never leaves the chip. No protocol needs `K_dev` off the
device — a printed or QR-code key is `K_root`, a different key.

What a manufacturer still checks:

- **An entropy backend is on.** `CONFIG_RADIANT_SEC_RNG_ENTROPY=y` (in
  `prj.conf`), so `.config` shows `CONFIG_RADIANT_SEC_HAS_RNG=y` and
  `CONFIG_RADIANT_NODE_IDENT_SELF_PROVISION=y`. Without one the node boots on
  the Kconfig number and logs an error every boot.
- **The boot log shows the identity record.** First boot: `identity provisioned
  on first boot`, then `device number N from the identity record`. Every later
  boot: the same `N` and no provisioned line.
- **A full flash erase re-rolls the number.** Erasing the storage partition is
  a factory reset; receivers paired to the unit re-pair once. A reflash that
  programs only the image keeps it.

---

## 6. Drift: three checks at three costs

This is the bug that escaped 681 ztest cases.

The beat schedule advanced on a 100 ms tick with an 833 ms interval (72 bpm).
Written as `next_beat_ms = elapsed_ms + interval_ms` it looks equivalent to
`next_beat_ms += interval_ms` and is not: `elapsed_ms` is quantised to the tick,
so re-anchoring turns 833 ms into 900 ms and compounds the rounding instead of
cancelling it. **A 60 s BLE hold measured 67 HR notifications against a claimed
72.** It was found on a bench, with a stopwatch, by accident.

Three checks, deliberately at three different costs:

1. **A unit test on the now-pure scheduler — free, every CI run.** This is the
   check that did not exist. `src/hrm_sim_sched.c` is a pure function with no
   globals, no kernel calls and no clock, precisely so that
   `apps/hrm_ble/tests/sim_sched` can drive 36 000 virtual ticks through it in
   microseconds on any board. It asserts 4322 beats per hour at 72 bpm and
   exactly 72 in every minute after the first (the first carries the anchoring
   beat at *t* = 0). It also reimplements **the bug** locally and asserts that
   variant produces exactly **67** in the first minute and 4000 in the hour — so
   the test demonstrably discriminates between the bug and the fix, rather than
   merely agreeing with whatever the code currently does. The suite runs because
   the `ztest` job passes `-T app/apps/hrm_ble/tests`; `tests/expected_counts.yaml`'s
   scenario floor is what says so if that argument is ever dropped.
2. **A 60 s bench hold counting beats over BLE**, by counting the
   RR-Intervals in the 1 Hz notifications. §7.
3. **A debug-build runtime self-check** that byte 7 agrees with `61440·n/Σdt`
   within 5 %. *Not implemented.*

**The general lesson is the third one**, and it is the reason this section is in
a manufacturer's document rather than only in a commit message: **the computed
field and the event-count/event-time pair must agree.** A manufacturer's own
averaging code is at least as likely to break that as the scheduler was, and
nothing in ANT+ will tell them — the two fields simply disagree, and a head unit
believes whichever one it happens to read.

---

## 7. Verifying on a bench

**Narrative.** These procedures were run once, on one bench, and nothing
re-measures them.

- **ANT+ side.** `tools/ant_verify.py` against a dongle, reading `loss (exact)`
  and never wall-clock, `timing` and never `jitter`. The measurement discipline
  in `testing.md` applies unchanged.
- **BLE connections.** `scripts/ble_central.ps1` from the Windows host radio. It
  is single-user and is needed at the same time as the nRF54L15 DK, so the two
  cannot be split across sessions.
- **Advertising rate: use nRF Connect Mobile, not the host radio.** The Windows
  BLE stack does not surface per-advertisement timing.
- **Budget ≥ 90 s before calling a node missing, and this is the number people
  get wrong.** At a 1009 ms advertising interval a scanner saw **18
  advertisements in 120 s**, and a 12 s scan and a 40 s scan **both found
  nothing** while the node was demonstrably on the air. A short scan finding
  nothing is not evidence of a problem.
- **The beat-count hold.** 60 s connected, count the RR-Intervals the HRS
  notifications carry: expect 72 at the default rate, in 60 notifications (one a
  second). This is check 2 of §6, the check that found the drift bug
  ([record](evidence/hrm/history.md#the-beat-count-hold)).
- **Contact toggle (the simulator).** Press **Button 0** (`sw0`) on the DK: the
  log says `skin contact lost`, the next Measurement's flags read `0x04`
  (contact supported, not detected) with a rate of 0 and no RR-Intervals, and
  ANT+ byte 7 reads 0 with the event count frozen. Press again: `skin contact
  detected`, then flags `0x06` with the rate back within a second (the simulator
  reports a fresh rate with its first beat) and `0x16` (RR present) from the
  second beat on. `CONFIG_HRM_SENSOR_SIM_CONTACT_TOGGLE_S=<n>`
  toggles it on a timer instead, for a bench with nobody at the button.
- **What nRF Connect should show** on the dual build: the Device Information
  Service, appearance 833 (Heart Rate Belt) in the scan response and in the GAP
  Appearance characteristic, and a Heart Rate Service with exactly two
  characteristics — Heart Rate Measurement (notify) and Body Sensor Location
  (read, 1 = Chest) — and **no Heart Rate Control Point**.

- **ANT+ and BLE together.** Run the default `ble.conf` image as an A/B/A of
  600 s legs (advertising / connected / advertising) against a same-window
  control on a second receiver. A held connection at the 1 s interval costs
  nothing measurable: the measured legs were +5.30, +5.63 and +6.20 points of
  ANT+ loss above the control
  (`archive/benchmarks/2026-11-22-hrm-dual/`). Use one receiver per
  transmitter: two HR channels at 8070 counts on one stick collide with each
  other and measure the stick.

### Why the intervals are the policy, not a power setting

`CONFIG_HRM_BLE_ADV_INTERVAL_MS` defaults to 1000 and
`CONFIG_HRM_BLE_MIN_CONN_INTERVAL_UNITS` to 800 (1 s), and shortening either is
**not a power/latency trade — it is a decision to take air away from ANT+.**

MPSL gives applications only `PRIORITY_NORMAL`, and other MPSL users — the
SoftDevice Controller among them — rank **above anything an application can
request**. There is no setting that makes ANT+ outrank BLE. So RadiANT's priority
is delivered by *shaping the other stack's demand*, which is exactly what
`nrf/samples/esb/esb_ptx_ble` does with its 1 s connection interval.

A phone will ask for far less — iOS asks for tens of milliseconds — and accepting
hands the controller a recurring high-priority event for the life of the
connection. The shared connection-parameter policy
(`radiant/src/ble/radiant_ble_conn.c`, configured from
`CONFIG_HRM_BLE_MIN_CONN_INTERVAL_UNITS`) rewrites the request in `le_param_req`
and logs it, so a degraded node is traceable to a phone connection rather than
looking like a radio fault.

The cost of the long interval is discovery latency, and that cost is the ≥ 90 s
floor above. It is a real trade, made deliberately, in one direction.

---

## 7a. Running dynamics: the HR-RD strap (`rd.conf`)

`CONFIG_HRM_RUNNING_DYNAMICS` makes the node an HR-RD strap, the shape of a
Garmin HRM-Pro: running dynamics (ANT+ device type `0x1E`) on a second channel
beside heart rate. The profile is D00001679 Rev 1.1 (deprecated by the ANT
team, still what watches speak); `docs/device-profiles.md` §3.13 has the pages
and the session rules.

**What happens on the air.**

1. Heart-rate page 4 byte `[1]` reads `0` instead of `0xFF`: "RD capable, RD
   channel closed".
2. A display sends page `0x4A` on the heart-rate channel naming a frequency
   (2403, 2439, 2461 or 2475 MHz). The first valid one makes that display the
   session leader; any later one is ignored until the session ends.
3. The node opens an RD master there. Its channel id is the heart-rate one
   with device type `0x1E`: the same device number and the same transmission
   type. The profile says type 1, but a Garmin watch only finds the channel
   when the two types match. The period is 8070. Byte `[1]` now names the
   frequency (1-4). A page 70 for `0x4A` on the heart-rate channel answers
   who leads.
4. The leader pings with page `0x10` (its speed). No first ping within 30 s,
   or a 10 s gap later, closes the channel and releases the leader; so does
   page `0x4B`, off-body standby, and BLE suppression closing the heart-rate
   channel.

**The source seam** is `src/rd_sensor.h`, and it is **pull**, the opposite of
the heart-rate seam, because these are filtered per-stride figures rather than
edges whose instant matters: the node tick asks `read(now_ms)` for cadence,
ground contact time, vertical oscillation, stance, balance, step length,
vertical ratio and the walking flag, in physical units. `src/rd_sensor_sim.c`
is the reference (an easy run, `CONFIG_HRM_RD_SENSOR_SIMULATED`);
`CONFIG_HRM_RD_SENSOR_CUSTOM` compiles none, and your code defines
`rd_sensor_get()`. A source without a speed estimate leaves step length and
vertical ratio 0: the node derives them from the leader's page `0x10` speed
(`src/hrm_rd_metrics.c`, tested on native_sim by `tests/rd_metrics`), and uses
a nominal metre without one. The step count integrates cadence (two steps a
stride), restarting after standby rather than counting the gap.

**Contexts.** The two-context rule of §3 holds: the radiant event thread only
queues a display's pages into a four-entry inbox (`src/hrm_rd.c`) and encodes
the next RD page under `k_sched_lock()`; the node tick owns the session, both
profiles' RD state and the channel. The RD channel is always reopened from a
fresh assign, for the stale-buffer reason `ant_reopen()` gives.

**Cost** on the nRF52840: 3.8 KB of flash and 384 B of RAM, and one more ANT
channel for the MPSL gate to arbitrate (no extra timeslot session).

**With `ble.conf`.** The RD slots used to follow the heart-rate slots by a few
milliseconds, and under the MPSL gate the heart-rate master then heard nothing
a display sent: 0 of 200 requests on the nRF54L15. The core now opens the RD
channel in the middle between the heart-rate slots (ADR 0024 decision 6), and
180 of 200 are answered, as many as without RD
(`docs/evidence/bench/2026-12-26-two-masters-ble.md`). Beside Bluetooth more RD
messages are lost than without it; the record has the numbers.

**Bench.** `tools/rd_display.py --hrrd --device <n>` is an active HR-RD
display on a transparent dongle; `--passive` only listens. A Garmin watch
paired to the node is the other check: it should show running dynamics in a
run activity.

---

## 8. Known limits

- **The nRF52840 and nRF54LM20 board files are build-verified only.** No bench
  time on either.
- **`radiant`'s nRF52840 on-air behaviour is predicted, not confirmed.** The
  address arithmetic and packet configuration were measured on nRF54L15; the
  ramp-up and turnaround figures are from the datasheet, and the two `t_sync`
  calibration constants are seeded from Zephyr's per-SoC BLE chain delays rather
  than measured.
- **The BLE half has been compiled on an nRF52 but never run there.** The
  `node_dual_52840` row (`scripts/build_all.ps1`, and the matching `build-node`
  row) builds SDC, MPSL and the gate together on the nRF52840; no nRF52 bench
  session has run it.
- **A full flash erase re-rolls the device number** — §5.1, ADR 0020.
- **No signing, watchdog or version string** — §5, item 9.
- **The MPSL gate's BLE arm is the less-measured one.** The placement lead that
  replaced bug 22's `elastic_skew_us` (`gate_min_arm_lead_us()`, bug 26) was
  verified beside OpenThread, not beside BLE ([P4 coexistence
  bugs](evidence/p4-coexistence-bugs.md)). One on-air A/B/A (§7) found a held
  1 s connection no worse than advertising alone. Not separated: the ~5-6 points
  the node loses above the control in every leg, which mixes advertising events
  that outrank ANT+ with the link to that receiver. A phone requesting a short
  interval (the `le_param_req` rewrite) was not exercised; the Windows central
  sets its interval directly.
- **Wider RadiANT limits** — discovery, loss floor, the sweep gap — are the
  dongle's, and live with it rather than here.
