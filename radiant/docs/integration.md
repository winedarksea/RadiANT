# Integration guide

There are two ways to use RadiANT. Almost everyone wants the first.

- **The `radiant_ant_*` API.** RadiANT runs itself. You configure channels and receive
  messages. This is what every application in this repository uses.
- **The low-level API.** You write the runtime that connects the scheduler, search
  and event queue yourself. Only worth it if `radiant_ant_*` cannot do what you need.

## The `radiant_ant_*` API

This is [`samples/hr_receiver`](../samples/hr_receiver/), which CI builds. Follow
the [README](../README.md) to add the module first.

`prj.conf`:

```
CONFIG_RADIANT=y
CONFIG_RADIANT_ANT_API=y
```

### Open a channel

Every call returns `RADIANT_WIRE_RESPONSE_NO_ERROR` (0) or an ANT response code.

```c
#include <radiant/radiant_ant.h>

static const uint8_t ant_plus_key[8] = {
	0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45
};

int main(void)
{
	radiant_ant_init();
	radiant_ant_network_address_set(0, ant_plus_key);

	radiant_ant_channel_assign(0, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, 0, 0);
	radiant_ant_channel_id_set(0, 0, 0x78, 0);        /* any heart-rate sensor */
	radiant_ant_channel_period_set(0, 8070);          /* 4.06 Hz */
	radiant_ant_channel_radio_freq_set(0, 57);        /* 2457 MHz */
	radiant_ant_channel_search_timeout_set(0, 0xFF);  /* search until found */
	radiant_ant_channel_open(0);
	return 0;
}
```

`radiant_ant_init()` starts RadiANT's own thread, so `main()` can return.

### Receive

Define `radiant_ant_on_message()` once in your application. It is resolved at link time,
with no registration call, and it runs on RadiANT's event thread, so it must not
block.

```c
void radiant_ant_on_message(const struct radiant_ant_msg *msg)
{
	if (msg->id == RADIANT_WIRE_MESG_BROADCAST_DATA_ID && msg->len >= 9) {
		uint8_t channel = msg->data[0];
		const uint8_t *page = &msg->data[1];

		printk("ch %u: %u bpm\n", channel, page[7]);
	}
}
```

`data[0]` is the channel and the eight payload bytes follow. Byte 7 of every
heart-rate page is the computed heart rate. Events arrive the same way, with `id`
set to `RADIANT_WIRE_MESG_RESPONSE_EVENT_ID` and the event code in `data[2]`.

### Transmit

Assign the channel as `RADIANT_WIRE_CHANNEL_TYPE_MASTER`, give it your own device number,
open it, and supply each next page when `RADIANT_WIRE_EVENT_TX` arrives. See
[`samples/hr_transmitter`](../samples/hr_transmitter/).

### Send a command from a control that sleeps

A coin-cell button or shift lever keeps its channel **closed** and spends nothing
between presses. On a press it opens a slave channel and queues the command at
once. RadiANT holds the command, and sends it in the reply slot of the first
frame it hears from the other part (the receiver-initiated link, `ri`, of
[section 5.4](../../docs/radiant-dual-radio.md#54-mixing-controllers-and-components)
of the dual-radio guideline).

```c
/* On a press. period is the master's awake period: 273 counts is 120 Hz. */
radiant_ant_channel_assign(CH, RADIANT_WIRE_CHANNEL_TYPE_SLAVE, NET, 0);
radiant_ant_channel_id_set(CH, paired_device_number, paired_device_type, 0);
radiant_ant_channel_period_set(CH, 273);
radiant_ant_channel_radio_freq_set(CH, paired_rf);
radiant_ant_channel_search_timeout_set(CH, 255);      /* you end it, below */
radiant_ant_channel_open(CH);
radiant_ant_acknowledge_message_tx(CH, 8, command);   /* now: do not wait for sync */
```

Then follow the events on `CH`:

| Event | Do |
|---|---|
| `RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED` | The other part has it. Close the channel |
| `RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED` | Send the same command again, with the same press counter, until the press is too old to act on. Then close |
| `RADIANT_WIRE_EVENT_CHANNEL_CLOSED` | Call `radiant_ant_channel_unassign()`, and only then open it for the next press |

- **The receiver drops repeats by the press counter.** An acknowledgement can be
  lost after the command arrived, so a retry may be a second copy.
- **How long a press lives** is the receiver's to say: at least four of its
  standby beacons, and at least 1 s
  (`radiant_profile_standby_press_ms()`).
- **Put your own tag in the payload.** A channel secured by the link layer does
  not send from the first frame it hears.

The other part is a master that listens in every slot it sends. At 120 Hz it uses
`radiant_profile_standby` and `radiant_ant_master_slot_every_set()`
(`CONFIG_RADIANT_MASTER_STANDBY`) to go to 4 Hz when nobody is pressing.

**Beside Bluetooth, a 120 Hz master needs a shorter placement lead.** The default,
24 ms, is for images that also run Thread. It is longer than the 8.3 ms slot, so
the master would leave slots out without any error. For an image with Bluetooth and
no Thread, set:

```
CONFIG_RADIANT_GATE_MPSL_PLACE_LEAD_US=3000
CONFIG_RADIANT_GATE_MPSL_PLACE_MIN_US=2250
```

Or, pending its bench check (EC plan 3a, bench block B0), let the gate pick:
`CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD=y` places only transmits on a 3 ms lead
(`CONFIG_RADIANT_GATE_MPSL_SHORT_LEAD_US`) and leaves every other request on the
default. If MPSL refuses four short-notice transmits in a row, or the scan lead goes
contended, the gate goes back to the full lead for two seconds. At 120 Hz four
slots are 33 ms, about one 30 ms Bluetooth scan window, and on the full lead such a
master sends one slot in four. `CONFIG_RADIANT_GATE_MPSL_SHORT_LEAD_RUN` sets the
number (default 4). `apps/equipment` sets 16 for its front and rear gear changers
(owner ruling 113, 2026-12-23): forwarded shifts took 145 ms in the median on the
bench, not 314 ms. The two recipes are
alternatives: with `ADAPTIVE_LEAD`, leave `PLACE_LEAD_US` above
`SHORT_LEAD_US` (the build refuses a short lead at or above the full one, where it
would do nothing).

A slave of a 120 Hz master has the same trouble with its windows: on the default lead
it hears one slot in three at the best. `CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD_RX=y`
places those on the short lead too, except while a channel searches (ADR
0021 decision 16; not tested on air).

A Bluetooth advertiser still refuses some of those slots: its events are in MPSL's
timeline an advertising interval ahead, and MPSL refuses a timeslot request whole
if any of it meets one. A listening master's request is mostly follow-on (the
slave reply window 2.19 ms after the frame and the answer to a reply, about 4.5 ms
of 6), so beside a 100-150 ms connectable advertiser a 120 Hz master lost about one
slot in nine (bench B0, 2026-12-20). `CONFIG_RADIANT_GATE_MPSL_TX_GROW=y` (needs
`CONFIG_RADIANT_GATE_MPSL_EXTEND`) requests each transmit for its own air and asks
for the follow-on as an extension when the grant starts; a refused extension costs
that slot's reply window and the frame still goes out. On the bench that took the
refused slots from 10.7 % to about 6 %.

A connection's events are refused around the same way, but each one is booked a
whole interval ahead, so it always wins: every transmit whose request meets the
time the controller set aside for the event is refused. That time holds a packet
pair at the link's data length, which Zephyr's host raises to the controller's
maximum on connecting (`CONFIG_BT_AUTO_DATA_LEN_UPDATE`). If your GATT values are
short, cap it; at a 15 ms interval, latency 0, this took a 120 Hz master from 91
to about 97 slots a second
([bench](../../docs/evidence/bench/2026-12-20-mpsl-120hz-connected.md)):

```
CONFIG_BT_CTLR_DATA_LENGTH_MAX=27
```

With these, every slot goes out while Bluetooth is quiet. Count
`RADIANT_WIRE_EVENT_TX` for a few seconds to check your own build: it should be
120 a second. A Bluetooth connection at a 7.5 ms interval takes about half of the
slots (61 a second were left on the
[bench](../../docs/evidence/bench/2026-12-15-act-link.md)), and a press then waits
for the next one that goes out.

**Beside more than one Bluetooth link, reserve short connection events too.**
Nordic's controller sets 7.5 ms aside for each event by default, so a phone link, a
lever link and a 120 Hz master collide for minutes at a time. With 2.5 ms, the slowest
1 % of forwarded presses went from 249 ms to 57 ms
([bench](../../docs/evidence/bench/2026-12-16-act-forward.md#connection-event-length)):

```
CONFIG_BT_CTLR_SDC_MAX_CONN_EVENT_LEN_DEFAULT_OVERRIDE=y
CONFIG_BT_CTLR_SDC_MAX_CONN_EVENT_LEN_DEFAULT=2500
```

A sensor with one phone link and 4 Hz masters does not need this: the treadmill app
gained nothing from it
([bench](../../docs/evidence/bench/2026-12-16-conn-event-len.md)).

**Beside Thread, book a slave channel's burst air.** The 802.15.4 radio driver
holds MPSL's timeline tightly enough that every grant extension is refused, so a
burst on a tracked channel (a command sent in reply to a master's frame, or a
master's multi-packet answer) has air for its first packet only. Tell the scheduler
how many packets a channel's bursts carry, and each tracked window asks for that
much air past its follow-on whenever no neighbouring operation needs it:

```c
radiant_ant_channel_burst_air_set(ch, 3);   /* 0 (the default) to 8 packets */
```

Unassigning the channel clears it. The Thread controller dongle does this for each
Equipment Component channel (`apps/dongle_thread/src/act_ctrl.c`).

### Decode profiles

For anything beyond a heart-rate byte, set `CONFIG_RADIANT_PROFILES=y` to get the
page encoders and decoders, or `CONFIG_RADIANT_BRIDGE=y` to get decoded samples
delivered to sinks you register. [`../../docs/radiant-bridge.md`](../../docs/radiant-bridge.md)
describes the bridge.

For rpm and speed from a Bike Speed and Cadence sensor without the bridge (a watch, for
example), `radiant_profile_bsc_calc_update()` in
[`include/radiant/radiant_profile_bsc.h`](../include/radiant/radiant_profile_bsc.h) turns each
decoded event into a value in 0.01 rpm or mm/s.

The full API is [`include/radiant/radiant_ant.h`](../include/radiant/radiant_ant.h).

## The low-level API

Checked by [`../../tests/import_smoke/`](../../tests/import_smoke/), which is this
walkthrough as a buildable application. CI builds it against an isolated copy of
`radiant/`.

This path stops short of a working receiver: see the note at the end. Every line
here is real and linked.

### 1. Bring the module in

With west, the project entry in the [README](../README.md) is enough; skip the
`ZEPHYR_EXTRA_MODULES` line below. Do not `import:` this repository's
`west.yml`: it pulls in all of sdk-nrf v3.4.3. Without west, add the module
before `find_package(Zephyr)`:

```cmake
list(APPEND ZEPHYR_EXTRA_MODULES path/to/radiant)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(my_hr_receiver)

target_sources(app PRIVATE src/main.c)
```

`prj.conf`:

```
CONFIG_RADIANT=y
CONFIG_RADIANT_BRIDGE=y
```

Leave `CONFIG_RADIANT_ANT_API` off: it defines the hooks in step 2.

### 2. The two hooks the module needs from you

`radiant/include/radiant/radiant_event.h` declares two functions and calls
them; nothing in the module defines them, so a build that forgets one fails
at link time rather than shipping a silent data race:

```c
unsigned int radiant_event_crit_enter(void) { return irq_lock(); }
void radiant_event_crit_exit(unsigned int key) { irq_unlock(key); }
void radiant_event_wakeup(void) { /* wake your drain thread here */ }
```

A real port wakes a work queue or gives a semaphore here; this walkthrough's
own [`main.c`](../../tests/import_smoke/src/main.c) just polls, so its
`radiant_event_wakeup()` is empty.

### 3. Receive a message

`radiant/include/radiant/radiant_msg.h` declares the one function the
module calls for every message it decides you should see -
`radiant_on_message()` - implemented outside the module, resolved at link
time, no registration call:

```c
void radiant_on_message(const struct radiant_msg *msg)
{
    if ((msg->id != RADIANT_WIRE_MESG_BROADCAST_DATA_ID &&
         msg->id != RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID) ||
        msg->len != 9u) {
        return;                              /* not an 8-byte channel-scoped data message */
    }
    uint8_t channel = msg->data[0];
    radiant_hr_adapter_decode(&hr_adapter, channel, &msg->data[1], now_us());
}
```

`radiant_hr_adapter_decode()` (`radiant/include/radiant/radiant_hr_adapter.h`)
reads the four bytes every ANT+ HR page carries unchanged - event time, beat
count, computed heart rate - and posts up to three records onto the sample
bus via `radiant_bridge_post()`. The caller need not look at the page: those
four bytes are the same on every heart-rate page, and the adapter skips the
common pages, which carry other data there.

### 4. Register a sink

A sink is a registration, not a case in a switch - `RADIANT_SINK_DEFINE`
links every translation unit's definition into one array with no central
list to edit, the same shape Zephyr's own `DEVICE_DEFINE` uses:

```c
static bool want_hr(const struct radiant_sample *s)
{
    return s->field_type == RADIANT_FIELD_HEART_RATE;
}

static void publish_hr(const struct radiant_sample *s)
{
    printk("HR source=%u bpm=%lld\n", s->source, s->raw);
}

RADIANT_SINK_DEFINE(hr_sink, want_hr, publish_hr, NULL);
```

`want()` is a first refusal - `NULL` means "wants everything" - and
`publish()` runs in thread context from `radiant_bridge_drain()`, so it may
block: write to a socket, a flash log, an MQTT client, whatever your product
actually wants heart rate to go. See
[`../../docs/radiant-bridge.md`](../../docs/radiant-bridge.md) for the full
sink/binding/rule design if you want more than one source feeding one sink.

### 5. Open a channel

`radiant/include/radiant/radiant_channel.h` mirrors the ANT serial
protocol's own four channel calls almost one to one:

```c
radiant_channel_init();
radiant_event_init();

radiant_channel_assign(0 /* channel */, 0x00 /* slave */, 0 /* network */, 0);
radiant_channel_id_set(0, 0 /* wildcard device number */, 0x78 /* HR */, 0);
radiant_channel_open(0, 0 /* offset */, (radiant_time_t)0 /* now */);
```

Type `0x00` and device number `0` (wildcard) ask for exactly what an
unconfigured ANT+ receiver asks for: any HR sensor, on any of the network's
usual channels. `radiant_channel.c` calls no HAL function - it only updates
channel state - so this much links and runs correctly even with no radio
behind it at all, which is what makes it safe to demonstrate without one.

### 6. Drive it

```c
while (1) {
    radiant_event_drain(0);      /* deliver anything queued, oldest first */
    radiant_bridge_drain();      /* dispatch anything the adapter posted */
    k_sleep(K_SECONDS(1));
}
```

### What this does not do

This walkthrough never calls `radiant_sched_init()` or `radiant_radio_init()`
- the two calls that actually arm a radio and let the scheduler drive it.
Without them, `radiant_channel_open()` above reaches `SEARCHING` and stays
there forever: correct behaviour for an unarmed channel, and proof that the
API sequence above is real and linkable, but not a receiver that will ever
hear a heart-rate strap.

Wiring a real receiver needs `struct radiant_sched_cbs`, the radio callbacks
`radiant_sched_radio_cbs()` returns, and a thread driving it all. That is what
[`src/ant_api/radiant_ant.c`](../src/ant_api/radiant_ant.c) does, and
`radiant_ant_init()` shows the order: `radiant_channel_init()`, `radiant_event_init()`,
`radiant_sched_init()`, `radiant_radio_init()`, `radiant_search_init()`, with each
step preconditioning the next.

## BLE and sensor building blocks

These are for a product that is itself a sensor (a heart-rate strap, a trainer,
a treadmill) and speaks BLE beside ANT+, and (the last four) for a receiver
that collects BLE sensors beside ANT+ ones. Each has a pure core, tested on
native_sim under `tests/ble`, `tests/sensor` and `tests/cps`, and a thin Zephyr glue file.
The glue is exercised over the air by BabbleSim loop tests under `tests/bsim`
(two simulated nRF52s: our peripheral against a test central, one test per
service plus the control points and the pairing window), run separately from
the native_sim suites; see `docs/testing.md`, "BabbleSim GATT loop tests".

- **Advertising payload** (`radiant_ble_adv_payload.h`, part of
  `CONFIG_RADIANT_BLE`). Fill a `struct radiant_ble_adv_payload_cfg` with the
  16-bit service UUIDs, optional service data, and where the appearance and
  the name go (advertising data, scan response, or neither), then call
  `radiant_ble_adv_payload_init()`. It builds `ad[]`/`sd[]`, applies the
  device-number name suffix (dropped when it would not fit), checks the 31-byte
  budget (`-E2BIG`), and hands the result to `radiant_ble_adv_init()`. The
  `RADIANT_BLE_ADV_BYTES_*` macros let an app `BUILD_ASSERT` its budget.
- **SC Control Point core** (`radiant_ble_sc.h`, `CONFIG_RADIANT_BLE_SC`).
  `radiant_ble_sc_cp_decide()` turns a CSCS/RSCS SC Control Point write into
  either an ATT error or an action plus the response to indicate. The
  `radiant_ble_sc_dialect_cps` table gives the Cycling Power numbering of the
  common procedures (opcodes, response code, ATT errors). The CPS-only
  procedures are decided by `radiant_ble_cps` on top of it (below). The app
  owns the GATT service and performs the action.
- **Pairing key** (`CONFIG_RADIANT_BLE_PAIRING_KEY=<input key code>`). Holding
  that key for `_HOLD_MS` opens the pairing window for `_WINDOW_S` seconds.
  The key comes from the Zephyr input subsystem (`gpio-keys` or any other
  input driver).
- **Cycling Power Service** (`radiant_ble_cps.h`, `CONFIG_RADIANT_BLE_CPS`).
  Measurement 0x2A63 from a pure encoder (power, pedal balance, accumulated
  torque, wheel and crank revolution data, accumulated energy in kJ; fields
  whose Feature bit is clear are dropped), Feature 0x2A65, Sensor Location,
  and the Control Point 0x2A66: the common procedures through the SC core's
  CPS dialect, Set/Request Crank Length (1/2 mm, 110.0..236.5 mm), and Start
  Offset Compensation, which is asynchronous: the app's
  `start_offset_compensation` callback starts it and
  `radiant_ble_cps_offset_done()` indicates the SINT16 offset or Operation
  Failed (the procedure stays in progress until then; other writes get
  0xFE). Every other op code is Op Code Not Supported. Configure it with
  `radiant_ble_cps_init()` (feature word, supported locations, callbacks)
  before advertising, and notify with `radiant_ble_cps_notify()`.
- **Power publisher** (`radiant_sensor_power.h`, `CONFIG_RADIANT_SENSOR_POWER`).
  The driver reports periodic power and cadence, or one event per crank
  revolution (event time in 1/1024 s, torque or energy). The publisher
  credits the device's one energy accumulator, drives the ANT+ power master
  (pages 0x10 and 0x12) and fills the CPS snapshot from the same report,
  synthesises crank data from the cadence for a power-only driver, keeps the
  lifetime crank and energy counters (persist them with
  `radiant_sensor_settings_update()`), and handles staleness. It owns the one
  calibration seam: the driver's `zero_offset()` hook is reached from ANT+
  page 0x01 (`radiant_sensor_power_ant_cal()`) and from the CPS Control Point
  (`radiant_sensor_power_ble_cal()`), one at a time, and
  `radiant_sensor_power_cal_result()` (with the token the hook was given; a
  stale token is dropped) answers the radio that asked. Before you stop
  ticking it (a sleep), call `radiant_sensor_power_cal_cancel()`. Not
  thread-safe: call it under the same lock as the power master. The app links
  the power profile and the energy accumulator. `apps/power_meter` is the
  worked example (`ble.conf`, `dual.conf`).
- **HR publisher** (`radiant_sensor_hr.h`, `CONFIG_RADIANT_SENSOR_HR`).
  Turns a beat queue into HR plus RR intervals for both ANT+ and BLE HRS
  output; moved here from `apps/hrm_ble`.
- **Speed/cadence** (`radiant_sensor_csc.h` `CONFIG_RADIANT_SENSOR_CSC`,
  `radiant_ble_cscs.h` `CONFIG_RADIANT_BLE_CSCS`, `radiant_profile_bsc_tx.h`
  with `CONFIG_RADIANT_PROFILES`). The driver reports wheel and crank
  revolutions (`radiant_sensor_csc_wheel()` / `_crank()`, n revolutions, the
  newest at a 1/1024 s event time). The publisher hands the ANT+ events to the
  Bike Speed and Cadence master (`radiant_profile_bsc_tx_set_wheel()` /
  `_set_crank()`; combined 0x79, or 0x7A/0x7B with background pages 1–3, and
  page 4 if `battery_page` is set) and the CSC Measurement to
  `radiant_ble_cscs_notify()` once a second (`radiant_sensor_csc_ble_step()`).
  The BLE wheel count is a u32 lifetime count that Set Cumulative Value
  replaces; the ANT+ u16 accumulator never jumps. Register the CSCS sensor
  (`radiant_ble_cscs_register()`, with `radiant_sensor_csc_set_cumulative_cb`)
  after `settings_load()`: with `CONFIG_RADIANT_SENSOR_SETTINGS` the stored
  wheel count and sensor location come back. The running wheel count is
  written on a disconnect and, mid-ride, at most every
  `CONFIG_RADIANT_BLE_CSCS_PERSIST_S` (600 s) through
  `radiant_ble_cscs_record_wheel()`: a power cut loses at most that window,
  after which a collector that kept its baseline sees the count step back
  once. Wheel, crank and multiple locations are build-time features
  (`CONFIG_RADIANT_BLE_CSCS_WHEEL`, `_CRANK`, `_MULTI_LOCATION`).
  Threading: the publisher, the `radiant_profile_bsc_tx_set_*()` calls and
  the CSCS calls run on the system workqueue; a driver reporting from an ISR
  or another thread hops there first. `radiant_profile_bsc_tx_next()` runs in
  the ANT transmit path on the preemptible event thread, so it must not
  preempt a setter (or be preempted by one): wrap it in
  `k_sched_lock()`/`k_sched_unlock()`, as `apps/treadmill` does around its
  FE-C `next()`, or hop it to the workqueue. One Control Point procedure is
  in flight at a time across all connections.
  [`samples/csc_sensor`](../samples/csc_sensor/) is the worked example, built
  from the module alone: GPIO edges through a message queue to the workqueue,
  one master channel with `CONFIG_RADIANT_MAX_CHANNELS=1`, and the ANT+-only,
  BLE-only and dual presets. The dual one is the sysbuild path, with the
  image-scoped `csc_sensor_EXTRA_CONF_FILE`, the MPSL gate the BLE and ANT+
  options select together, and `CONFIG_RADIANT_BACKEND_REQUIRE_LIVE`; its
  README has the size of each preset.
  `radiant/tests/ble_build/src/main.c` shows the wiring.
- **Running Speed and Cadence Service** (`radiant_ble_rscs.h`,
  `CONFIG_RADIANT_BLE_RSCS`). RSCS on stock Zephyr, in place of NCS's
  `bt_rscs`. The Feature bits, the Sensor Location and the supported
  locations are Kconfig (`CONFIG_RADIANT_BLE_RSCS_*`), so the GATT table never
  depends on an init call; the SC Control Point (present when Total Distance,
  calibration or multiple locations is on) runs on the SC core, and
  `radiant_ble_rscs_register()` attaches the Set Cumulative Value, calibration
  and location actions. `radiant_ble_rscs_encode()` and the unit helpers
  (speed in 1/256 m/s, cadence in STEPS per minute from SDM strides, total
  distance in 0.1 m) are pure. With `CONFIG_RADIANT_SENSOR_SETTINGS` a chosen
  location persists (`radiant_ble_rscs_restore()` after `settings_load()`),
  and `CONFIG_RADIANT_BLE_RSCS_PERSIST_TOTAL` keeps the total distance
  (`radiant_ble_rscs_stored_total()`). `apps/treadmill` uses it.
- **Running publisher** (`radiant_sensor_rsc.h`, `CONFIG_RADIANT_SENSOR_RSC`).
  One snapshot fed with speed, cadence and stride reports drives the ANT+ SDM
  master (`radiant_sensor_rsc_to_sdm()`: motion, moving time, distance,
  strides, latency) and the RSC Measurement (`radiant_sensor_rsc_ble_step()`,
  1 Hz while subscribed). A stale reading zeroes speed and cadence on both;
  Set Cumulative Value moves the BLE total only. Single context: hand the
  Control Point action (BT RX thread) to it before calling
  `radiant_sensor_rsc_set_total()`.
- **Battery** (`radiant_battery.h`, `CONFIG_RADIANT_BATTERY`). One runtime
  battery state, set by the app (`radiant_battery_set()`) or polled from the
  `radiant,battery` chosen node (a `fuel_gauge` device, or a voltage sensor
  read through an OCV table; a failed read keeps the last good value, and a
  device that is late to come up is picked up at the next poll). When
  `CONFIG_BT_BAS` is on, the state feeds BAS and BAS level status; with no
  known charge, Battery Level reads 0 % beside BLS "Unknown" (never Zephyr's
  boot-time 100 %). ANT+ page 82 and the SDM status code use
  `radiant_battery_get_ant82(count, index)` / `_get_sdm()` with the
  `radiant_profile_*_set_battery()` setters, which are not thread-safe: call
  them from the master's own context. Page 82's battery identifier is `0xFF`
  (not used) for a single battery. Start a state from
  `radiant_battery_state_init()`: an operating time you give wins, the uptime
  is only the fallback and restarts on every reboot.
- **Persisted settings** (`radiant_sensor_settings.h`,
  `CONFIG_RADIANT_SENSOR_SETTINGS`). Small key/value settings (wheel size,
  calibration offset, location) in the `rsens` settings subtree. Writes are
  coalesced: a control-point change is written after `_SET_GUARD_MS`, a
  frequently changing value at most every `_FLUSH_MIN_S` seconds (a failed
  write backs off from 1 s, doubling to 5 min), and anything
  dirty on BLE disconnect.
- **FTMS data records** (`radiant_ble_ftms_data.h`, part of
  `CONFIG_RADIANT_BLE_FTMS`). Pure encoders for all six machine types:
  Treadmill (0x2ACD), Cross Trainer (0x2ACE), Step Climber (0x2ACF), Stair
  Climber (0x2AD0), Rower (0x2AD1) and Indoor Bike Data (0x2AD2). The struct is
  the record: `flags` exactly as on the air (bit 0 "More Data" clear = the
  type's main values present, such as speed or stroke rate) and each value
  already in the record's unit. The app picks the fields and converts its own
  state; the encoder writes the selected fields in order (`-ENOMEM` when `cap`
  is short). For the cross trainer, climbers and rower,
  `radiant_ble_ftms_<type>_data_part()` splits a long record into
  notifications; `apps/treadmill` has its own. Only the treadmill and the bike
  have a GATT service and an app here, so the other four have not been on air.
- **Weight Scale Service** (`radiant_ble_wss.h`, `CONFIG_RADIANT_BLE_WSS`).
  Weight Measurement (0x2A9D, indicate) and Feature (0x2A9E). Call
  `radiant_ble_wss_set_feature()` once and `radiant_ble_wss_measurement()` for
  each stable reading (refused with `-EINVAL` if it carries a field the
  Feature does not declare); the service holds it, indicates it once to each
  encrypted subscriber (late and second collectors included, a peer that
  confirmed it not again on reconnect), from the system workqueue, and drops
  an untimed reading after `_HOLD_S`. `radiant_ble_wss_weight_si()` / `_imperial()` convert from
  0.01 kg. Pure encoder tested in `apps/scale/tests/wss`.
- **Body Composition record** (`radiant_ble_bcs.h`, `CONFIG_RADIANT_BLE_BCS`,
  off by default). Encoder only for 0x2A9C and the 0x2A9B Feature value; no
  GATT service is registered.
- **Measurement decoders** (`radiant_ble_decode.h`,
  `CONFIG_RADIANT_BLE_DECODE`), for a receiver. Pure functions from the bytes
  of a notification to a struct: Heart Rate Measurement (0x2A37), Cycling
  Power Measurement (0x2A63), CSC (0x2A5B), RSC (0x2A53) and the data records
  of the six FTMS machine types (0x2ACD to 0x2AD2). Every optional field has a
  `has_*` flag and is checked against the length (`-EMSGSIZE` for a
  truncated record, never an over-read); RFU flag bits and trailing bytes are
  ignored. Values stay in the characteristic's units. HRS RR-Intervals are
  read in place (`radiant_ble_dec_hrs_rr()`), so the buffer must outlive the
  decoded struct. Usable from any central; tested under `tests/ble_decode`.
- **BLE source** (`radiant_ble_source.h`, `CONFIG_RADIANT_BLE_SOURCE`, needs
  `CONFIG_RADIANT_BRIDGE`), for a receiver. The entry point your own central
  calls: `radiant_ble_source_attach(identity, kind)` when a Heart Rate, Cycling
  Power or CSC Measurement is subscribed, `radiant_ble_source_on_notify(src,
  uuid16, data, len, t_us)` for each notification, `_detach()` on a disconnect
  (per-peer state is kept for the reconnect), `_forget()` when the bond is
  deleted. Each record is turned into the ANT+ page the equivalent ANT+
  sensor sends and goes through the ANT+ adapter, so a BLE sensor's samples
  have exactly the field ids, types and values of its ANT+ twin (HR 0x78,
  power 0x0B, speed/cadence 0x79) and every sink handles them unchanged. The
  peer is bound as a BLE row (`struct radiant_binding::transport`, RAM only)
  with a uuid derived from its identity address, so MQTT/Matter identity is
  the same every boot without a store. Pass the IDENTITY address (after
  pairing, `bt_conn_get_dst()` resolves it), not a resolvable private one.
  RSC is not mapped yet (no ANT+ SDM adapter to match). No Bluetooth host
  needed; tested under `tests/ble_source`. Binding announcements are not an
  ordered log: an unbind (a reused detached slot, a forget) and its
  `binding_changed(index, NULL)` are separate steps, so an ANT+ bind on
  another thread can take that index in between and a sink can see the new
  row announced before the old row's NULL. A sink should check
  `radiant_binding_get(index)` when it handles each announcement.
- **BLE central** (`radiant_ble_central.h`, `CONFIG_RADIANT_BLE_CENTRAL`), a
  replaceable reference on stock Zephyr APIs. Call
  `radiant_ble_central_init()` after `bt_enable()` and `settings_load()`, and
  `radiant_ble_central_pair_window_open(seconds)` from a button or shell: only
  then does it scan (bounded, active, matching the HRS/CPS/CSCS UUIDs), and
  it connects, bonds Just Works and subscribes. Bonded sensors reconnect
  through the filter accept list and `bt_conn_le_create_auto()`, which runs
  only while one is missing, at a low duty (`_RECONNECT_INTERVAL_MS` /
  `_WINDOW_MS`); the host resubscribes them (`BT_GATT_AUTO_RESUBSCRIBE`). The
  connection interval moves to ~1 s once subscribed. `CONFIG_BT_MAX_PAIRED`
  must not exceed `_MAX_PEERS` (2); `radiant_ble_central_forget_all()` clears
  the bonds. A sensor that refuses to bond streams but reconnects only through
  a new window. `radiant/samples/dual_receiver` is the worked example.
- **zbus sink** (`radiant_zbus_sink.h`, `CONFIG_RADIANT_ZBUS_SINK`, needs
  `CONFIG_ZBUS`). Republishes every drained sample on `radiant_sample_chan`
  as a `struct radiant_zbus_sample` (the sample plus its binding's transport),
  so a UI adds a zbus listener instead of a sink. Only the drain publishes;
  the sensor path never touches zbus.

## Equipment Components and remotes

The Equipment Component core (`radiant_act_core.h`, `CONFIG_RADIANT_ACT`) and
its controller side (`radiant_act_controller.h`, `CONFIG_RADIANT_ACT_CONTROLLER`)
are kernel-free; two apps put them on a board:

- `apps/equipment` is one app for every component kind. The kind comes from
  Kconfig (`choice EQUIPMENT_KIND`), the radios from an overlay: `ant.conf`,
  `ble.conf` or `dual.conf`, plus `<kind>_<device>.conf` for a kind on a
  device, passed under sysbuild as
  `-Dequipment_EXTRA_CONF_FILE="ant.conf;<kind>_<device>.conf"`. A new kind
  adds `src/Kconfig.kind_<x>`, `src/kind_<x>.c` (defining the one
  `struct eq_kind`) and its overlay, and touches nothing else in the app;
  its `README.md` has the steps.
- `apps/remote` is a lever or button pod: it pairs with a component, joins
  it and sends each press as an `ri` frame.

`apps/dongle_thread` is a controller too: its `ecomp.conf` overlay
(`CONFIG_ANT_DONGLE_ECOMP_CONTROL`, on an MQTT bridge build) commands the
components it binds. Their pairing (`CONFIG_RADIANT_ACT_PAIRING`) selects the
X25519 and AES primitives only (`CONFIG_RADIANT_SEC_X25519`), not
`CONFIG_RADIANT_SEC`, so an `ecomp.conf` image does not answer the host
security messages `0xF1`-`0xF5` (owner ruling 25, 2026-12-19). Host security
is opt-in: layer `apps/dongle/security.conf` as well
(`../dongle/security.conf` from `apps/dongle_thread`).
