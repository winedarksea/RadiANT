# RadiANT architecture

Checked by: `scripts/check_links.py` for links and anchors. Nothing checks the
file, function and Kconfig names; they were checked by hand at `8f2371b3`.

This page is the short version of how RadiANT works today and why it is built
that way. The page behind each link has the detail.

**ANT in four sentences.** A sensor is a *master*: it sends one 8-byte *page*
at a fixed rate on its *channel*, and anyone may listen. A receiver is a
*slave*: it searches until it hears the master, then wakes just before each
message. A channel is named by a device number, a *device type* (heart rate is
`0x78`) and a transmission type, on one frequency and one *network*: an 8-byte
key that sets the address its frames carry. An ANT+ *profile* says what the pages
of one device type mean.

**RadiANT** is an open implementation of that radio link, compatible with
ANT+, with ANT+ profiles on top and a few of its own. From the same library
this repository builds a USB dongle, a bridge to MQTT and Matter, and sensors,
trainers, lights and bike components to build products from.

---

## 1. The parts

```
 host app (Zwift, tools/)   MQTT broker, Matter hub    product code (apps/*, your own)
      | USB or UART               ^                         |              |
 serial bridge              sample bus, sinks           profiles      BLE services
 (apps/common)              (src/bridge, dongle_thread) (src/profiles)  (src/ble)
      |                           ^                         |              |
      +-------------+-------------+-------------------------+              |
                    |  radiant_ant.h: channels in, messages out            |
              radiant_ant.c: channels, search, transfers                   |
                    |                                                      |
              radiant_sched.c: one plan for one radio                      |
                    |  radiant_radio_hal.h                                 |
              radio backend  <--------- shares the radio with -------- BLE or Thread
```

| Where | What it is |
|---|---|
| [`radiant/`](../radiant/README.md) | The library, a Zephyr module: the link layer, the radio backends, profiles (`src/profiles/`), the sample bus (`src/bridge/`), BLE services (`src/ble/`), helpers for sensors (`src/sensor/`), identity (`src/node/`) and security |
| [`radiant/port/`](../radiant/port/README.md) | The same link layer without an operating system, for the PHY6222/PHY6252 (PB-03F module) and the CH572 |
| `apps/dongle`, `apps/dongle_ti` | The USB dongle, and the same firmware on TI boards over a UART. They share `apps/common/` |
| [`apps/dongle_thread`](../apps/dongle_thread/README.md) | The dongle with Thread beside it: the MQTT bridge or the Matter bridge |
| `apps/hrm_ble`, `apps/power_meter`, `apps/treadmill`, `apps/smart_trainer`, [`samples/csc_sensor`](../radiant/samples/csc_sensor/) | ANT+ sensors and machines, each with its standard Bluetooth service as an option |
| [`apps/bike_light`](../apps/bike_light/README.md) | A complete ANT+ bike light, a starting point for a [small maker](radiant-light-maker-guide.md) |
| [`apps/equipment`](../apps/equipment/README.md), [`apps/remote`](../apps/remote/README.md) | RadiANT's own profiles for parts that take commands (seat post, suspension, brake, aero, tire, fan, strength, gear changer), and the lever or button pod that commands them |
| `apps/trainer`, `apps/sim`, `apps/scale`, `apps/coex154` | Bench instruments ([testing](testing.md), [trainer simulator](trainer-sim.md)) |
| `protocol/ant_wire.yaml` | The one source of the serial-protocol constants. `scripts/gen_ant_wire.py` writes the C header, the Python module and the tables in the [protocol reference](ant-serial-protocol.md) from it |
| `tools/` | Python on the host: probe, scan, bench tools, simulators, and reference models that the C code is tested against |

## 2. How a message travels

### A host opens a channel, and hears a sensor

The host first assigns the channel, sets its ID, frequency and period, and opens
it, one message each.

1. The USB class or the UART transport puts the bytes in a ring and wakes the
   bridge thread. No transport parses anything (`apps/common/ant_transport.h`).
2. `ant_serial_bridge.c` checks the frame and calls the function for that
   message, here `radiant_ant_channel_open()`. The return value is the response
   code the host gets.
3. `radiant_ant.c` updates the channel and runs one planning pass on the
   calling thread. A channel that has no sensor yet joins the shared search.
   Once the search hears a sensor that matches, the channel *tracks* it: it asks
   for one short receive window each period. A master asks for its next transmit.
4. `radiant_sched.c` turns those requests into one radio operation at a time.
   Windows of several channels that lie close together become one receive with
   several addresses. No other file starts a transmit or a receive.
5. The backend checks the request and *arms* it: it programs the hardware to
   act at that microsecond. Beside Bluetooth or Thread on nRF it first gets the
   radio from *MPSL*, Nordic's radio arbiter.
6. A frame comes back in the radio interrupt. What cannot wait is done there: an
   acknowledgement is due about 1.55 ms after the message. The rest is queued.
7. The event thread takes the message from the queue and calls
   `radiant_ant_on_message()`. Every image defines that function once and
   nothing registers it. In a dongle it is the serial bridge.
8. The bridge sends the host a Broadcast Data message (`0x4E`: the channel number
   and the 8-byte page) over USB or the UART.

A sensor uses the same path from step 3 down. Its code opens a master channel
and gives it a new page after each transmit. Without an operating system there are
no threads: the main loop does the event thread's work.

### A sensor reaches MQTT or Matter

Only `apps/dongle_thread` does this. The host still gets every message.

1. `rx_tap.c` reads a copy of each message. It ignores a channel that is not
   bound to a paired sensor. Pairing needs a window that the user opened, by the
   button, from Matter or over MQTT
   ([pairing](radiant-bridge.md#101b-paired-sensors-are-pinned-the-zwift-model)).
2. An adapter for the sensor's profile turns the page into *samples*: a source,
   a field type, a value and its scale
   ([the sample bus](radiant-bridge.md#3-the-sample-bus)).
3. The bus is a ring that never blocks. When it is full it drops the oldest
   sample and counts it. The pump thread hands each sample to every *sink* that
   wants it.
4. Two sinks add to the bus: the rules (worn, in use, heart-rate zones) and
   liveness (this sensor has gone quiet). The others leave it:
   [MQTT](radiant-bridge.md#9-the-mqtt-plane), or
   [Matter](radiant-bridge.md#8-the-matter-plane), where Matter's own thread
   picks the values up once a second.

Commands go the other way, as an option: from MQTT to a paired light or
component, and from Matter to a paired light.

### A lever shifts a gear

1. `apps/remote` keeps its radio off between presses. A press opens the channel;
   the lever hears one beacon of the gear changer and answers it with an
   acknowledged message that carries the button, a counter and an
   authentication tag. A Bluetooth lever writes the same command to a GATT
   Control Point.
2. Both radios end in one place, `radiant_act_core.c`. It checks who may
   command what, never runs the same command twice, and calls the code of the
   kind (`apps/equipment/src/kind_*.c`) that moves the part.
3. The component sends the result back, and shows the state it has reached, not
   the one that was asked for
   ([the model](radiant-actuator.md#6-procedures)).

## 3. What runs where

**In one image**

| Runs in | What | Rule |
|---|---|---|
| Radio interrupt | Completed operations, acknowledgements, the next arm | Never blocks. Beside Bluetooth or Thread on nRF, calls to the kernel go through a software interrupt (`radiant_swi.c`) |
| Host thread, priority 5 (dongles) | Host commands, with the planning pass each one causes | Runs before the event thread, or an event could reach the host ahead of the reply to its own command |
| Event thread, priority 6 | Planning, time-outs, `radiant_ant_on_message()` | Your code in that function must not block |
| Bridge threads, priority 7 | The bus, sinks, MQTT, pairing | May wait for the network. The pump never takes Matter's lock ([threads](matter-bringup.md#7-what-runs-where-threads-sinks-and-deadbands)) |
| Main loop (no operating system) | The event thread's work, in `radiant_ant_poll()`, and the product's own. There are no host or bridge threads | Keep it short ([why](../radiant/port/README.md#how-the-core-runs)) |

A lower number runs first.

**On which chip.** Exactly one backend is compiled into an image. On Zephyr,
Kconfig picks the chip's own radio; in `radiant/port/`, CMake does
([contract and backends](backends.md#hal-contract)).

| Chip | Backend | Another stack on the same radio |
|---|---|---|
| nRF52, nRF54L, nRF5340 network core | `radiant_radio_nrf.c` | The *direct gate* owns the radio. The *MPSL gate* (nRF52840, nRF54L) asks MPSL for time slots, beside Bluetooth, Thread or Matter. It needs the nRF Connect SDK |
| TI CC13x2/CC26x2 | `radiant_radio_cc26xx.c` | 802.15.4 through TI's RF driver; built, never run against a live peer |
| CH572 | `radiant_radio_ch572.c`, on the shared `radiant_radio_simple.c` | A small Bluetooth peripheral of our own (`radiant/port/ble`): a demonstrator, not a product |
| PHY6222/PHY6252 | `radiant_radio_phy62xx.c` | None. A Bluetooth trainer without RadiANT is a demonstrator, run on one bench |
| None (`native_sim`) | `radiant_radio_null.c`, or the tests' `fake_radio.c` | None |

The dongle has a second choice above this one: `-DANT_RADIO=core` is RadiANT and
ships, `sdk_ant` is Nordic's closed library for comparisons, and `stub` has no
radio ([backends](backends.md#radio-backends-sdk_ant--core--stub)).

## 4. The boundaries

| Boundary | What it promises |
|---|---|
| [`radiant_ant.h`](../radiant/docs/integration.md) | Channels in, messages out. What a product, the dongle and the comparison library all use |
| [`radiant_radio_hal.h`](backends.md#hal-contract) | "Send this so that its address ends at time T", "listen from T0 to T1". No registers, absolute microseconds, and a list of what the chip can do |
| [The serial protocol](ant-serial-protocol.md) | The one a Garmin stick speaks, on USB `0FCF:1009` or a UART. RadiANT's own messages are [`0xF1`-`0xF8`](ant-serial-protocol.md#radiant-extension-messages) |
| [The air](ant-radio-link.md) | Frames that ANT devices understand. [Device profiles](device-profiles.md) has every page; the [registry](profile-registry.md) has who claimed which number |
| [The Equipment Component Service](radiant-actuator.md) | One model for every part that takes commands, the same on RadiANT and Bluetooth |

## 5. Identity, security and storage

- **A dongle keeps no identity.** Its serial number comes from the chip.
- **A node makes its own.** With node identity on, the first boot draws a secret
  key, and the device number is derived from it. A damaged store is refused, not
  replaced ([identity](radiant-security.md#4-identity-what-replaces-x_priv)).
- **Sensor data is open** unless a product turns
  [payload security](radiant-security.md) on. Commands to a component are always
  authenticated ([how](radiant-actuator.md#10-security)).
- **Provenance** is separate: a device signs its measurements with a key that
  its manufacturer certified, for races
  ([guide](provenance-manufacturer-guide.md)).
- **The bridge stores** its paired sensors and components, heart-rate profiles and
  Matter endpoints. It refuses a Matter store it cannot read and leaves it untouched
  ([what boot does](radiant-bridge.md#86-what-the-bridge-stores-and-what-boot-does-with-an-unreadable-store)).

## 6. Design principles

The owner settled these. Where a decision record exists, the link goes to it.

**Working with what people own**

- **Do what ANT+ does.** Pages, periods and answers follow the published ANT
  documents unless another way is clearly much better, because a watch or an app
  must not notice the difference. On Bluetooth, follow what deployed devices do.
- **Extend beside ANT+, never inside its pages.** Add new device types and new page
  numbers, which a receiver skips. Never change the layout of a page that real
  products use, which would break them. One exception: two types that no real
  product used, `0x73` and `0x74`, are redefined ([ADR 0008](decisions.md#adr-0008)).
- **Stay on the ANT+ network and frequency by default.** Channels on one
  frequency can share a receive window, which is what makes 32 of them fit
  ([ADR 0005](decisions.md#adr-0005)).
- **Clean room.** No closed binary is ever disassembled, so that anyone can use
  and trust the result ([ADR 0002](decisions.md#adr-0002)). Products are ANT+
  *compatible*, not certified ([ADR 0003](decisions.md#adr-0003)).

**The radio**

- **A paired sensor comes before the search.** A lost slot is lost data; a search
  only takes longer ([ADR 0013](decisions.md#adr-0013)). When two sensors want
  the same moment, they take turns losing ([ADR 0024](decisions.md#adr-0024)).
- **One contract for every chip.** Rules above the backend ask what the radio can
  do and never which chip it is, so a new chip is an addition
  ([ADR 0014](decisions.md#adr-0014)).
- **Off costs nothing.** An option that is off leaves no code in the image, so
  the dongle does not pay for a sensor's features. The `zero-cost` job in
  `release.yml` checks this for payload security, provenance and a few others.

**Products**

- **RadiANT carries data and commands; it does not decide.** The head unit, the
  watch or the maker's firmware does, because only they know the ride and the
  rider ([why](radiant-future-components.md#22-where-decisions-are-made)).
- **Bluetooth for connections and commands, RadiANT for sending data out.** A
  connection is the quickest way to one partner; a broadcast costs the same for
  one listener or twenty. Many parts will have only RadiANT, to avoid
  Bluetooth's fees, so it must do both jobs well
  ([dual radio](radiant-dual-radio.md#1-why-two-radios)).
- **A lost command is better than one run twice.** The rider sees that nothing
  moved and presses again; a second gear change comes as a surprise
  ([procedures](radiant-actuator.md#6-procedures)).
- **When the link is lost, hold.** A part keeps the state the rider chose, and
  one that does otherwise must say so ([failure](radiant-actuator.md#9-failure-behaviour)).
- **Keep the common model small.** Every addition is work for every maker, so it
  needs a clear value.
- **A small maker can afford it**, with a pre-certified Bluetooth module
  ([the goal](radiant-link-review.md#the-goal)). On nRF, Bluetooth's modulation is
  the default because the stock receivers measured needed less power with it. That
  it also suits such modules is hoped for, not shown
  ([ADR 0032](decisions.md#adr-0032)).

**The bridge, security and evidence**

- **The bridge translates.** No Matter or MQTT identifier ever goes into an ANT
  frame ([ADR 0010](decisions.md#adr-0010)). It is only ever a leaf of the Thread network: it misses frames while it listens to
  ANT, and a router's misses would hurt others
  ([ADR 0011](decisions.md#adr-0011)).
- **Open by default, security by choice.** Strangers being able to read a sensor
  is why ANT+ devices work together
  ([security](radiant-security.md#1-open-broadcast-is-the-default-and-that-is-a-feature)).
- **An identity never changes by accident**, because every paired receiver would
  lose the device ([ADR 0020](decisions.md#adr-0020),
  [ADR 0028](decisions.md#adr-0028)).
- **Measure, and label what was not.** A guess that reaches a frozen byte or a
  test vector looks like a fact from then on ([ADR 0026](decisions.md#adr-0026)).

All decisions, with their constraints on code, are in
[`decisions.md`](decisions.md).

## 7. What is released

Six dongle images and a Matter bridge for the Seeed XIAO nRF54LM20A
([list](../README.md#ci)). Each image's exact configuration is its row in
[`release/shipping.toml`](../release/shipping.toml). The sensors, the light, the components and
the ports without an operating system are source to build from
([build targets](backends.md#build-targets)).

To find the page for a task, use the [documentation index](README.md).
