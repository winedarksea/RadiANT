# RadiANT architecture

Checked by: `scripts/check_links.py` for links and anchors; file, function
and Kconfig names: nothing — treat them as narrative, checked by hand at
`10427e7d`.

This page shows how the pieces fit together. It traces one host command down
to the radio and one sensor sample out to MQTT or Matter, and it names the
boundaries an integrator or a backend author works against. Each section links
to the reference that owns the detail. This page owns none of it.

---

## 1. The pieces

| Directory | What it is | Reference |
|---|---|---|
| `radiant/` | The clean-room ANT link layer as a Zephyr module: channel state machines, search, the radio scheduler, the event queue, transfers, payload security, profile codecs (`src/profiles/`), the sample bus and sinks (`src/bridge/`), BLE helpers (`src/ble/`), node identity (`src/node/`) and the radio backends | [`radiant/README.md`](../radiant/README.md) |
| `apps/common/` | The dongle firmware shared by `apps/dongle`, `apps/dongle_thread` and `apps/dongle_ti`: the transports, the ANT serial bridge and the boot sequence | [`backends.md`](backends.md#transports) |
| `apps/dongle/` | The USB dongle. Six of the released images are built from it ([§7](#7-shipping-configurations)) | [`../README.md`](../README.md) |
| `apps/dongle_thread/` | The same dongle plus a second stack: Thread, BLE, the MQTT bridge or the Matter bridge | [`radiant-bridge.md`](radiant-bridge.md), [`matter-bringup.md`](matter-bringup.md) |
| `apps/dongle_ti/` | The dongle on a TI CC26x2 LaunchXL, through radiant's `cc26xx` backend | [`backends.md`](backends.md#ti-coexistence) |
| `apps/hrm_ble`, `apps/treadmill`, `apps/smart_trainer`, `apps/power_meter` | Sensor and equipment nodes: RadiANT transmits as a master with a profile on top, optionally beside BLE: HRS (`hrm_ble`), FTMS + RSC (`treadmill`), FTMS (`smart_trainer`), CPS (`power_meter`, `ble.conf`/`dual.conf`) | [`hrm-reference-design.md`](hrm-reference-design.md), [`treadmill-reference-design.md`](treadmill-reference-design.md), [`smart-trainer-reference-design.md`](smart-trainer-reference-design.md), [`battery-builds.md`](battery-builds.md) |
| `apps/trainer`, `apps/sim`, `apps/scale`, `apps/coex154` | Bench instruments: an FE-C trainer with ACK faults, the reference transmitter, a weight scale simulator, an 802.15.4 load generator | [`trainer-sim.md`](trainer-sim.md), [`testing.md`](testing.md) |
| `protocol/ant_wire.yaml` | The one source of every serial-protocol constant. `scripts/gen_ant_wire.py` renders it into `radiant/include/radiant/radiant_wire.h`, `tools/ant_wire.py` and a region of [`ant-serial-protocol.md`](ant-serial-protocol.md) | [`ant-serial-protocol.md`](ant-serial-protocol.md) |
| `tools/` | Host-side Python over the serial protocol: probe, conformance, A/B, sensor simulation, the provenance verifier | [`testing.md`](testing.md#the-tools) |

The layering, top to bottom:

```
 host (Zwift, ANT_DLL, tools/*.py)              sinks (MQTT broker, Matter controller)
        |  USB bulk or UART, 0xA4 frames               ^
 apps/common transport  -> ant_rx_ring_buf             |  bridge_pump thread
 apps/common/ant_serial_bridge.c  <---------------  rx_tap.c -> sample bus
        |  radiant_ant_*()        ^ radiant_ant_on_message()
 radiant/src/ant_api/radiant_ant.c  (channels, search, transfers, event thread)
        |  radiant_sched_request_*() / radiant_sched_tick()
 radiant/src/radiant_sched.c
        |  radiant_radio_rx() / _tx()   (radiant_radio_hal.h)
 backend: radiant_radio_nrf.c (direct or MPSL gate) | radiant_radio_cc26xx.c | null
```

## 2. Tracing a host command

The example is Zwift opening a slave channel for a heart-rate strap. The host
sends `OPEN_CHANNEL` (`0x4B`) after assigning the channel and setting its ID and
period.

1. **Transport.** The USB class (`apps/common/usb_ant_class.c`, or
   `usb_ant_class_next.c` on the new USB stack) or the UART transport
   (`apps/common/ant_uart_transport.c`) puts the received bytes into
   `ant_rx_ring_buf` and gives `ant_rx_sem`. The contract that all three
   transports implement is `apps/common/ant_transport.h`. No transport parses
   anything.
2. **Framing and dispatch.** `bridge_thread_fn()` in
   `apps/common/ant_serial_bridge.c` drains the ring through `process_byte()`.
   This parser checks the XOR checksum (which covers the `0xA4` SYNC byte) and
   then calls `dispatch()`. The `RADIANT_WIRE_MESG_OPEN_CHANNEL_ID` arm calls
   `radiant_ant_channel_open()`. Every constant comes from
   `<radiant/radiant_wire.h>`. The bridge names no sdk-ant symbol, which is why
   it builds against any backend.
3. **The radio seam.** `radiant_ant_channel_open()` is a static inline in
   `radiant/include/radiant/radiant_ant.h` over
   `radiant_ant_channel_open_with_offset()`. That header is the roughly
   50-function contract between the bridge and a link layer
   ([`sdk-ant-contract.md`](sdk-ant-contract.md)). Each function returns the
   wire response code itself, and `send_response()` forwards it to the host
   unchanged.
4. **radiant's API layer.** `radiant_ant_channel_open_with_offset()` in
   `radiant/src/ant_api/radiant_ant.c` takes `api_lock`, moves the channel
   state machine (`radiant_channel_open()` in `radiant/src/radiant_channel.c`),
   sets up its transfer engine and calls `api_pump_kick_locked()`. That
   function runs one scheduling pass, `api_pump_locked()`, inline on the
   calling thread (here the bridge thread) while it still holds `api_lock`,
   and then wakes the event thread, `api_event_thread()`.
5. **The pump.** `api_pump_locked()` is the same pass whichever thread runs
   it. A host call runs it inline as above, so the first window of a host
   command is armed on the bridge thread. The event thread runs it for
   housekeeping and after each scheduler completion. The new channel is
   `SEARCHING`, so it joins the shared search sweep through the static
   `api_search_begin()`, which calls `radiant_search_begin()` in
   `radiant/src/radiant_search.c`. `api_post_search_window()` posts the sweep's
   window to the scheduler, and a tracked channel would instead post its next
   receive window (`api_post_track_rx()`) or master slot
   (`api_post_master_tx()`). The pass ends with a single
   `radiant_sched_tick()`.
6. **The scheduler.** `radiant/src/radiant_sched.c` is the only place in
   radiant that calls the radio. A post (`radiant_sched_request_rx()` /
   `_tx()`) changes the plan and returns. `radiant_sched_tick()` commits it.
   Overlapping windows from different channels merge into one
   `radiant_radio_rx()` that carries one address filter per channel
   (`arm_rx_window()`). The merge reach is the backend's arm lead
   ([ADR 0016](decisions.md#adr-0016)).
7. **The backend.** `radiant_radio_rx()` is declared in
   `radiant/include/radiant/radiant_radio_hal.h` and defined by exactly one
   backend per image ([§5](#5-backends-and-the-hal-boundary)). On nRF,
   `radiant/src/radiant_radio_nrf.c` validates the request, asks
   `gate_acquire()` for the air (`radiant_radio_nrf_gate.h`), and only then
   programs the RADIO, a TIMER compare and the (D)PPI links.

**The way back.** A received frame takes the reverse path:

1. The backend's completion callback goes through the scheduler's
   `radiant_sched_radio_cbs()` to `api_sched_rx()` in `radiant_ant.c`.
2. A broadcast on a tracked channel goes through `api_post_rx()` to
   `radiant_event_post_rx()` (`radiant/src/radiant_event.c`). That call is ISR
   safe and only queues the frame.
3. The event thread runs `radiant_event_drain()`. It assembles each message and
   calls the port hook `radiant_on_message()`, which `radiant_ant.c` forwards
   field for field to `radiant_ant_on_message()`.
4. `radiant_ant_on_message()` is defined once per image. In the dongle image
   that definition is in `ant_serial_bridge.c`; an application that does not
   link the serial bridge defines its own
   ([`radiant/docs/integration.md`](../radiant/docs/integration.md)). Nothing
   registers it: `radiant_on_message()` calls it by name, on the event thread
   inside `radiant_event_drain()`. The bridge's definition wraps the message
   in a frame and queues it with `usb_ant_send_async()`.

Responses and events go through two different paths, a direct write and a
queue. `ant_transport_tx_fence()` orders them around a `SYSTEM_RESET`.

The boot order that makes this work is `ant_dongle_main_run()` in
`apps/common/ant_dongle_main.c`. It calls `radiant_ant_init()`, then
`usb_ant_class_init()`, `ant_serial_bridge_init()` and
`ant_transport_enable()`, in that order. The radio backend must hold its HFXO
request before a transport or a second stack starts the clock
(`apps/common/ant_dongle_main.h` says why).

## 3. Tracing a sensor sample

This path exists only in `apps/dongle_thread` built with
`CONFIG_ANT_DONGLE_RX_TAP=y` (set by `bridge.conf` and `matter.conf`). In
`apps/dongle` the hook compiles away and the image is byte-identical without it
(the `zero-cost` job in `.github/workflows/release.yml` checks this).

1. **Ingest.** `radiant_ant_on_message()` first calls `ant_dongle_rx_tap()`
   (`apps/dongle_thread/src/rx_tap.c`). It reads a copy, and the frame still
   goes to the host unchanged. The tap admits broadcast data (and acknowledged
   data for a radar binding only). It drops every frame from a channel with no
   binding: binding is opt-in, and nothing in the tap can create one.
2. **Binding.** `apps/dongle_thread/src/self_channels.c` drives the dongle's
   own slave channels. A sensor binds (`radiant_binding_bind()`,
   `radiant/src/bridge/radiant_binding.c`) only while a `sw0` pairing window is
   open. After that it stays pinned to its channel ID until the user evicts
   it ([`radiant-bridge.md` §10.1b](radiant-bridge.md#101b-paired-sensors-are-pinned-the-zwift-model)).
   `apps/dongle_thread/src/binding_store.c` persists the bindings.
3. **Decode.** The tap picks the decoder from the **binding's** device type,
   never from the payload. The one exception is the common pages
   `0x40`-`0x5D`, which every bound channel also feeds to
   `radiant_common_adapter.c`. An adapter, for example
   `radiant_hr_adapter_decode()` in `radiant/src/bridge/radiant_hr_adapter.c`,
   turns a page into `struct radiant_sample` records: a source (the binding
   index, not a device number), a field type from the telemetry vocabulary, a
   decimal exponent and a raw value.
4. **The bus.** `radiant_bridge_post()` (`radiant/src/bridge/radiant_bridge.c`)
   copies the record into a 32-slot ring. It never blocks, and when the ring is
   full it drops the oldest record and counts the drop
   ([`radiant-bridge.md` §3](radiant-bridge.md#3-the-sample-bus)).
5. **The drain.** The pump thread in `apps/dongle_thread/src/bridge_pump.c`
   calls `radiant_bridge_drain()`. The drain hands every sample to every sink
   whose `want()` accepts it. Sinks are registered with `RADIANT_SINK_DEFINE()`
   (`radiant/include/radiant/radiant_bridge.h`) into an iterable linker
   section. The pump also runs the 1 Hz liveness tick.
6. **Sinks.** Which sinks link depends on the build arm:
   - In both arms, `radiant_rules.c` (activity and zone booleans,
     [§6](radiant-bridge.md#6-the-rule-evaluator)) and `radiant_liveness.c`
     (stale marking) post derived samples back onto the bus.
   - The MQTT arm adds `apps/dongle_thread/src/mqtt_sink.c`: plain MQTT over
     TCP with retained discovery messages
     ([§9](radiant-bridge.md#9-the-mqtt-plane)). This arm is source-only:
     copy `apps/dongle_thread/network.conf.example` to `network.conf`, fill in
     your Thread dataset and broker, and build with
     `thread.conf;bridge.conf;network.conf`. `apps/dongle_thread/CMakeLists.txt`
     stops at configure time on the bench key or the example's placeholder.
   - The Matter arm (`thread.conf;matter.conf`) adds `radiant_matter.c` (the
     field-type to cluster map, [§8.1](radiant-bridge.md#81-endpoint-model--one-table-keyed-on-the-vocabulary-type))
     and the glue sink `apps/dongle_thread/src/matter/ant/ant_matter_sink.c`,
     which handles bindings and endpoint names. The `build-new-apps` Matter row
     in `.github/workflows/release.yml` asserts exactly these four sink names.
7. **Into CHIP.** `radiant_matter.c` calls the weak
   `radiant_matter_attr_write()`. The Matter image's strong definition is in
   `apps/dongle_thread/src/matter/ant/ant_bridge.cpp`. It runs on the pump
   thread and only copies the value into a static shadow under a mutex.
   `FlushHandler()` runs on CHIP's own thread, scheduled through
   `PlatformMgr().ScheduleWork()` at 1 Hz with at most one flush in flight.
   It writes every dirty attribute in one pass. Bridged endpoints come from
   NCS's vendored bridge core in `apps/dongle_thread/src/matter/core/`
   ([`matter-bringup.md` §3](matter-bringup.md#3-the-vendored-ncs-files--a-maintenance-liability-list)).

The thread priorities hold this together. Lower numbers preempt higher ones.

| Thread | Priority | Rule |
|---|---|---|
| CHIP event loop | connectedhomeip's default (`CONFIG_CHIP_TASK_PRIORITY`, not overridden; `apps/dongle_thread/src/matter/matter_app.cpp` notes it must be measured) | Only this thread calls a CHIP API |
| ANT serial bridge (`BRIDGE_PRIORITY`) | 5 (`RADIANT_ANT_HOST_THREAD_PRIORITY`) | Host commands, and the pump pass each one runs inline under `api_lock`, which can arm the radio |
| radiant event thread (`API_EVENT_PRIORITY`) | 6 | Housekeeping and completion pump passes, event drain |
| bridge pump (`PUMP_PRIORITY`) | 7 | May block in a socket write. It never takes the CHIP stack lock |

[`matter-bringup.md` §7](matter-bringup.md#7-what-runs-where-threads-sinks-and-deadbands)
has the full table, with deadbands and stacks.

Translation stops at the sinks. No Matter or MQTT semantics ever reach an ANT
frame ([`radiant-bridge.md` §2](radiant-bridge.md#2-the-structural-rule-translation-never-reaches-the-air)).

## 4. The public integration surface

**The module API.** `radiant/include/radiant/` is the public header set. A
firmware project uses it as a Zephyr module: the repository root's
`zephyr/module.yml` points at `radiant/`, so one west project entry is enough.
The headers fall into these groups:

| Headers | For |
|---|---|
| `radiant_ant.h`, `radiant_wire.h` | The `radiant_ant_*` API: configure channels, receive through `radiant_ant_on_message()`. Every application here uses it. `radiant_wire.h` is generated |
| `radiant_profile_*.h` | Profile encoders and decoders (heart rate, power, FE-C, SDM, scale, radar, telemetry `0x60` and others) |
| `radiant_bridge.h`, `radiant_binding.h`, `radiant_rules.h`, `radiant_liveness.h`, `radiant_matter.h`, `radiant_*_adapter.h` | The sample bus, sinks and adapters |
| `radiant_ble_*.h`, `radiant_product.h`, `radiant_ctrl_arbiter.h` | BLE services beside ANT, the product identity record, and the command-ownership arbiter for equipment |
| `radiant_node_ident.h`, `radiant_node_nvm.h`, `radiant_node_provenance.h`, `radiant_sec*.h` | Hostless identity, its storage seam, device provenance and payload security |
| `radiant_radio_hal.h` | The backend contract ([§5](#5-backends-and-the-hal-boundary)) |
| `radiant_sched.h`, `radiant_search.h`, `radiant_event.h`, `radiant_channel.h` | The low-level API, for a project that writes its own runtime instead of using `radiant_ant.c` |

[`radiant/docs/integration.md`](../radiant/docs/integration.md) walks through
both the `radiant_ant_*` API and the low-level API, and
[`radiant/samples/`](../radiant/samples/) builds a receiver and a transmitter.

**The serial protocol.** The dongle speaks the ANT serial protocol: `0xA4`
frames over USB bulk endpoints as `0FCF:1009`, or over a UART. Any host that
drives a Garmin USB stick drives it unchanged. RadiANT's own messages are
`0xF1`-`0xF8`. [`ant-serial-protocol.md`](ant-serial-protocol.md) is the
reference, with framing, the generated message tables and the capabilities
reply decoded.
[`ant-serial-protocol.md` § RadiANT extension messages](ant-serial-protocol.md#radiant-extension-messages)
lists the extensions, and [`radiant-security.md` §9](radiant-security.md#9-host-side-new-mesg_-ids-which-ant-never-had)
specifies the security ones.

**On the air.** [`ant-radio-link.md`](ant-radio-link.md) is the clean-room
link-layer reference. [`radiant-telemetry.md`](radiant-telemetry.md) defines
device type `0x60`. [`device-profiles.md`](device-profiles.md) covers every
profile, and [`profile-registry.md`](profile-registry.md) records who claimed
which number.

## 5. Backends and the HAL boundary

Two independent choices decide what sits under the bridge.

**`ANT_RADIO` decides who implements `radiant_ant.h`.** It is a CMake variable
read in `apps/common/ant_radio_backend.cmake`:

| Value | Implementation | Role |
|---|---|---|
| `core` | `radiant/src/ant_api/radiant_ant.c` over radiant | Ships ([ADR 0001](decisions.md#adr-0001)) |
| `sdk_ant` | `apps/common/ant_radio_sdk_ant.c` over Nordic's `libant.a` | A/B reference, built by hand, never by CI |
| `stub` | `apps/common/ant_radio_stub.c` | Accepts everything and transmits nothing. It proves the seam holds |

**`RADIANT_BACKEND` decides who implements `radiant_radio_hal.h`.** It is a
Kconfig choice in `radiant/Kconfig` that defaults to the SoC's own radio:

| Choice | File | Notes |
|---|---|---|
| `RADIANT_BACKEND_NRF` | `radiant/src/radiant_radio_nrf.c` | nRF52, nRF53 net core and nRF54L. The radio-ownership seam inside it is `radiant_radio_nrf_gate.h`: `radiant_radio_nrf_gate_direct.c` owns the RADIO outright, and `radiant_radio_nrf_gate_mpsl.c` (`CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL`) asks MPSL for timeslots beside BLE or 802.15.4 |
| `RADIANT_BACKEND_CC26XX` | `radiant/src/radiant_radio_cc26xx.c` | TI CC13x2/CC26x2 through the TI RF driver, with RF-scheduler coexistence in `radiant_radio_cc26xx_arb.c` ([ADR 0015](decisions.md#adr-0015)) |
| `RADIANT_BACKEND_NULL` | `radiant/src/radiant_radio_null.c` | Real clock and lifecycle, refuses every arm. Used for compile checks and `native_sim` |
| `RADIANT_BACKEND_NONE` | none | The application supplies the HAL. The ztest suite links `radiant/tests/fake_radio.c`, a full HAL with a virtual clock |

The HAL is phrased in absolute 64-bit microsecond times, RF index, dBm and
per-operation packet formats, with no register semantics. A backend reports
what it can do through `radiant_radio_caps_get()`, and the scheduler reads
`max_filters` and `min_arm_lead_us` from that instead of assuming nRF numbers.
Under an arbiter a backend may refuse the air (`RADIANT_RADIO_EDENIED`), and
the scheduler accounts for that separately from a missed instant.
[`backends.md` § HAL contract](backends.md#hal-contract) gives the rules, and
[ADR 0014](decisions.md#adr-0014) records what a second vendor's silicon cost
the HAL.

## 6. Identity and storage

**A dongle stores no identity of its own.** The host is its epoch authority
(the `0xF3` message), and its USB serial number is derived from the chip
([`backends.md` § The serial number the host sees](backends.md#the-serial-number-the-host-sees)).

**A node owns its identity.** `radiant_node_ident_boot()`
(`radiant/src/node/radiant_node_ident.c`) runs once, before any channel is
armed. It advances and persists a boot counter, derives the epoch, and derives
the Tier 0 device number and the serial number from `K_dev`, a 128-bit key:

- With `CONFIG_RADIANT_NODE_IDENT_SELF_PROVISION`, a boot that finds **no**
  `K_dev` record generates one from the device RNG. Any other load failure
  writes nothing, so a flaky read never re-rolls the identity
  ([ADR 0020](decisions.md#adr-0020)).
- A store that contradicts itself (a missing `K_dev` beside counters, for
  example) is refused until `radiant_node_ident_wipe()` clears it.
- The pairing counter advances and is durably written before a derived public
  key goes on the air ([ADR 0009](decisions.md#adr-0009)).

Storage goes through the seam `radiant/include/radiant/radiant_node_nvm.h`. The
shipping backend is Zephyr settings over NVS
(`radiant/src/node/radiant_node_nvm_settings.c`). No RAM fallback exists, so a
build with no backend fails to link.
[`radiant-security.md` §4](radiant-security.md#4-identity-what-replaces-x_priv)
specifies the identity tiers.

**Device provenance** adds a P-256 device key, generated on first boot and
checked against the manufacturer's certificate on every boot
(`radiant_node_provenance_init()`). If the certificate is present and the key
is absent, provenance is disabled. It is never silently re-keyed. See
[`provenance-manufacturer-guide.md`](provenance-manufacturer-guide.md) and
[`radiant-provenance-spec.md`](radiant-provenance-spec.md).

**The bridge** (`apps/dongle_thread`) persists three things in settings:

- bindings (`binding_store.c`);
- heart-rate zone profiles (`hr_profile_store.c`, [`radiant-bridge.md` §6.5](radiant-bridge.md#65-persistence-and-what-it-is-keyed-to));
- in a Matter image, the bridged-endpoint store under `br/`.

**Matter endpoint identity is frozen** ([ADR 0028](decisions.md#adr-0028)). A
bridged endpoint's UniqueID is built from `UniqueId::StableKey()`, an FNV-1a 64
hash of the sensor's device number, device type and transmission type, plus
the field ID (and, for a measured field, the field type). The key names, record
format 2 and the endpoint marker are pinned by golden vectors in
`apps/dongle_thread/tests/matter_storage`.

At boot, `BridgeStorageManager::CheckStoreVersion()` asks
`RadiantMatter::StoreStartup::Classify()`
(`apps/dongle_thread/src/matter/bridge_storage_codec.h`) what to do with the
store it finds:

- `br/ver` = 2: restore.
- No key under `br/` at all: initialise an empty store.
- Anything else: refuse. Nothing is written, Matter keeps running with no
  bridged endpoints, and the ANT side runs.

A Matter factory reset or the 20 s `sw0` hold clears a refused store
([`radiant-bridge.md` §8.6](radiant-bridge.md#86-what-the-bridge-stores-and-what-boot-does-with-an-unreadable-store)).
The `sw0` hold is the full reset: it erases the whole storage partition, so
the ANT+ pairings, Matter fabrics and Thread dataset go with it
(`CONFIG_ANT_DONGLE_FACTORY_RESET_PRESS_MS` in `apps/dongle_thread/Kconfig`,
[`radiant-security.md` Tier 1](radiant-security.md#tier-1--re-roll-on-explicit-user-action-opt-in-off-by-default)).

The hobby Matter image commissions with CHIP's test DAC and the default
passcode, deliberately and visibly ([ADR 0027](decisions.md#adr-0027),
[`matter-bringup.md` §10](matter-bringup.md#10-credentials-and-endpoint-identity)).

## 7. Shipping configurations

A release attaches nine files from eight `ship-*` jobs in
`.github/workflows/release.yml`, and the `publish` job refuses to run without
every one of them. Eight are firmware. The ninth is the bill of materials,
`radiant_sbom.spdx.json`, from `ship-sbom` ([SBOM note](eu/sbom.md)). Six are USB dongle images, which build `apps/dongle` with
`-DANT_RADIO=core` on the legacy USB stack (`transport = "USB_LEGACY"`). The
seventh job builds the Matter bridge (`apps/dongle_thread`) for the Seeed XIAO
nRF54LM20A and ships two files: a merged hex with MCUboot, and the same image
as a Matter `.ota`. That image is signed with MCUboot's default ed25519 key,
on purpose ([ADR 0027](decisions.md#adr-0027)).

Each job's settings are the row of its name in
[`release/shipping.toml`](../release/shipping.toml), which
`scripts/build_all.ps1` builds from too:

| Job | Board | Extra conf | Artifact |
|---|---|---|---|
| `ship-feather` | `adafruit_feather_nrf52840/nrf52840/uf2` | `rgb.conf` + `rgb_feather.overlay` | `radiant_dongle.uf2` |
| `ship-feather-quiet` | `adafruit_feather_nrf52840/nrf52840/uf2` | `quiet.conf` (no LED) | `radiant_dongle_feather_quiet.uf2` |
| `ship-nrf52840dongle` | `nrf52840dongle/nrf52840` | none | `radiant_dongle_nrf52840dongle.zip` |
| `ship-promicro` | `promicro_nrf52840/nrf52840/uf2` | none | `radiant_dongle_promicro.uf2` |
| `ship-promicro-synth` | `promicro_nrf52840/nrf52840/uf2` | `synth.conf` (no 32.768 kHz crystal) | `radiant_dongle_promicro_synth.uf2` |
| `ship-promicro-security` | `promicro_nrf52840/nrf52840/uf2` | `security.conf` (`CONFIG_RADIANT_SEC`, host messages `0xF1`-`0xF4`) | `radiant_dongle_promicro_security.uf2` |
| `ship-xiao-matter` | `xiao_nrf54lm20a/nrf54lm20a/cpuapp` (in `boards/seeed/`) | `thread.conf;matter.conf;matter_release.conf;rgb_pwm.conf`, sysbuild `matter_release_sysbuild.conf` | `radiant_matter_xiao_nrf54lm20a.hex`, `.ota` |

Every dongle row asserts its `.config`, including `CONFIG_RADIANT_CRC_REPAIR=y`,
`CONFIG_RADIANT_PROFILE_SANITY=y` and `CONFIG_RADIANT_HOT_PATH_O2=y`. The
Matter row asserts the L15 Matter gate's list and release check, plus MCUboot,
the OTA requestor, factory data and the signing key sysbuild used.

The other applications are build gates, not release assets. `build-new-apps`
(`apps/dongle_thread` and `apps/dongle_ti`), `build-node`, `build-treadmill`,
`build-smart-trainer`, `build-trainer` and `build-power-meter` build and assert
their configurations on every release, and `publish` waits for all of them.
The MQTT bridge is source-only. On the nRF54L15 DK the Matter image is built from the steps in
[`apps/dongle_thread/README.md`](../apps/dongle_thread/README.md#matter-onboarding-on-the-nrf54l15-dk).
[`backends.md` § Build targets](backends.md#build-targets) lists every board
and build.

## 8. Design principles

Each principle is a decision in [`decisions.md`](decisions.md). The ADR states
the rule and its constraints on code.

- **Clean room.** No `libant.a` internals, ever. The link layer is written from
  public sources and from on-air measurement
  ([ADR 0002](decisions.md#adr-0002)), and `sdk_ant` remains only as an A/B
  reference ([ADR 0001](decisions.md#adr-0001)).
- **One seam per boundary.** The bridge talks only to `radiant_ant.h`, and
  radiant talks only to `radiant_radio_hal.h`. A second vendor's silicon fit
  behind the HAL with one new capability field
  ([ADR 0014](decisions.md#adr-0014)).
- **Stay on the ANT+ network.** Every extension lives on network `A6 C5`,
  RF 57. No second network is created
  ([ADR 0005](decisions.md#adr-0005)), and a node may move to another RF
  index only once, and only with an announcement
  ([ADR 0012](decisions.md#adr-0012)).
- **Compatible by default, extensions opt-in.** Payload security is two
  switches, `X_AUTH` and `X_CONF`, and `X_PRIV` is withdrawn
  ([ADR 0006](decisions.md#adr-0006)). `CONFIG_RADIANT_SEC` defaults to n;
  inside it `CONFIG_RADIANT_SEC_AUTH` and `CONFIG_RADIANT_SEC_CONF` default to
  y, and both transforms stay off at run time until a host configures a
  channel. Additive pages on ANT+ types are allowed,
  never on `0x79` ([ADR 0008](decisions.md#adr-0008)). The coded PHY is
  `default n` ([ADR 0007](decisions.md#adr-0007)).
- **Tracked channels come first.** Under an arbiter, tracked slots are
  inviolate and the search sweep absorbs the cost of sharing
  ([ADR 0013](decisions.md#adr-0013)). On MPSL each committed operation is
  booked a period ahead ([ADR 0021](decisions.md#adr-0021)). Contended slots
  alternate the loser ([ADR 0024](decisions.md#adr-0024)).
- **The arm lead is a radius.** Two windows closer than `min_arm_lead_us`
  merge, because they cannot both be armed
  ([ADR 0016](decisions.md#adr-0016)).
- **Search is one window.** The search matches every device number at once
  ([ADR 0022](decisions.md#adr-0022)). The slip guard repairs a single deleted
  bit only when the CRC verifies ([ADR 0019](decisions.md#adr-0019)).
- **The bridge translates and never routes.** MQTT carries values and Matter
  carries semantics ([ADR 0010](decisions.md#adr-0010)). On one radio the bridge
  is a Thread leaf only ([ADR 0011](decisions.md#adr-0011)).
- **Identity is generated on the device and never silently re-rolled**
  ([ADR 0009](decisions.md#adr-0009), [ADR 0020](decisions.md#adr-0020)).
  Matter endpoint identity changes only with a boot-time migration
  ([ADR 0028](decisions.md#adr-0028)).
- **Provisional values never reach a wire field or a frozen vector**
  ([ADR 0026](decisions.md#adr-0026)).
- **Measure without a meter, and label the estimate.** The power proxy is a
  pinned struct read over SWD, and every figure from it is an estimate
  ([ADR 0025](decisions.md#adr-0025)). Diagnostics use one paged message,
  `0xF7` ([ADR 0023](decisions.md#adr-0023)).

## 9. Where to read next

- Building a firmware product on the module: [`radiant/README.md`](../radiant/README.md),
  then [`radiant/docs/integration.md`](../radiant/docs/integration.md).
- Writing or porting a backend: [`backends.md`](backends.md), then
  [`ant-radio-link.md`](ant-radio-link.md).
- Writing a host tool: [`ant-serial-protocol.md`](ant-serial-protocol.md) and
  [`sdk-ant-contract.md`](sdk-ant-contract.md).
- The bridge: [`radiant-bridge.md`](radiant-bridge.md), then
  [`matter-bringup.md`](matter-bringup.md).
- Security and provenance: [`radiant-security.md`](radiant-security.md),
  [`radiant-security-compat.md`](radiant-security-compat.md),
  [`radiant-provenance-spec.md`](radiant-provenance-spec.md).
- Before debugging anything: [`gotchas.md`](gotchas.md) and
  [`testing.md`](testing.md).
- The full index: [`README.md`](README.md).
