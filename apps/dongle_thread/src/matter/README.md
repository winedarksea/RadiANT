# `apps/dongle_thread/src/matter/` — the vendored Matter bridge core

**Package E3 of the Matter plan.** This directory is NCS's Matter bridge core,
copied into this repository, plus the two small files this application has to
own itself. It is what turns `CONFIG_CHIP=y` (package E1, which linked the CHIP
stack and called none of it) into a build that carries a bridge data model, an
Aggregator endpoint and the dynamic-endpoint machinery.

## Provenance

| | |
|---|---|
| Source | `C:\ncs\v3.4.0\nrf\applications\matter_bridge\src\` |
| NCS version | **v3.4.0** (toolchain bundle `dcbdc366a1`) |
| Copied on | 2026-08-15 |
| Upstream licence | `LicenseRef-Nordic-5-Clause` (the `core/` files) and Apache-2.0 (the ZAP output, which is Project CHIP's) |

**Every upstream file below is byte-for-byte identical to its source, except
the four marked PATCHED and the regenerated data model** (see the paragraphs after the list). Nothing was
reformatted, retagged or "tidied". If a future reader needs to diff against a
newer NCS, the copy is a straight `Copy-Item`:

```
core/bridge_manager.h                      <- src/core/, PATCHED (below)
core/bridge_manager.cpp                    <- src/core/, PATCHED (below)
core/matter_bridged_device.{h,cpp}         <- src/core/
core/bridged_device_data_provider.{h,cpp}  <- src/core/
core/bridge_storage_manager.h              <- src/core/, PATCHED (below)
core/bridge_storage_manager.cpp            <- src/core/, PATCHED (below)
core/util/bridge_util.h                    <- src/core/util/
default_zap/bridge.zap                     <- src/default_zap/, EDITED (endpoint 2)
default_zap/bridge.matter                  <- regenerated from bridge.zap
default_zap/zap-generated/*                <- regenerated from bridge.zap
```

**`core/bridge_storage_manager.cpp` is patched** (security review 2026-11-20
item 2). Upstream's record loaders checked each stored string length against
the bytes read, never against the `char[32]` it was copied into, so a corrupted
settings record overran the stack at every boot. The V2 loader now loads and
then calls `bridge_storage_codec.h`'s decoder; `StoreBridgedDevice()` refuses a
length the loader would refuse. Every change carries a `RadiANT:` comment. When
re-copying from a newer NCS, check whether upstream has fixed this, and re-apply
the patch if it has not. The record format is unchanged.

**`core/bridge_storage_manager.{h,cpp}` check the store's version and never
convert it.** Upstream's `MigrateData()` and its converters for the
pre-NCS-2.7.0 layout and for version 1 are not kept, and neither is the Kconfig
"Migration options" menu: this bridge only ever stores version 2.
`CheckStoreVersion()` decides what `Init()` does with the store it finds
(`bridge_storage_codec.h`'s `StoreStartup`, tested in
`apps/dongle_thread/tests/matter_storage`). A store whose `br/ver` is 2 is
restored. A store with no key at all under `br/` gets `br/ver` = 2 written.
Every other store is left untouched and `Init()` fails: `br/ver` holding another
value, `br/ver` present but unreadable or of the wrong length, or `br/ver`
missing beside any other `br/` key (a record at any slot, the list, the count,
the endpoint mark or its marker), which one settings pass over `br/` finds.
With the store refused, Matter keeps running with its fixed endpoints, fabrics
and commissioning, no bridged endpoint is created, and the ANT side runs; the
log names the two ways to clear the store, a Matter factory reset or the `sw0`
long-hold wipe. `StoreStartup`'s comment lists the NCS functions this was
checked against.

**`core/bridge_manager.cpp` and `core/bridge_storage_manager.{h,cpp}` are
patched for the endpoint high-water mark** (security review 2026-11-20 item B).
Upstream rebuilt the next dynamic endpoint id at every boot as
max(restored ids) + 1, so the id of a device that was unbound before a reboot,
or whose record did not restore, was handed to the next new device - a reuse
Matter forbids. `BridgeStorageManager` gains one key, `br/brd_ep_hw` (a
`uint16_t`, the next id), with `StoreEndpointHighWater()` /
`LoadEndpointHighWater()`. `BridgeManager::Init()` seeds the counter from it,
the restore still raises it past every restored id, and a raised counter is
written back once after the restore. A fresh allocation writes the mark
*before* `CreateEndpoint()` makes the id visible to a controller, so a power
loss between the two cannot leave an exposed id uncovered; if that write fails
the endpoint is not created. An id the stored mark already covers costs no
write, which keeps upstream's ENDPOINT_EXISTS skip loop from writing per
skipped id. 0xFFFF (`chip::kInvalidEndpointId`) is never tried or stored: it
wraps to the first dynamic id like upstream's wrap to 0.

**The same three files are patched again for a missing versus an unreadable
mark** (security review 2026-11-21). `LoadEndpointHighWater()` returns
`EndpointHighWater::MarkLoad` (Absent / Valid / Unreadable) instead of a
bool: the persistent-storage API's `NonSecureLoad()` fails alike for a
missing key, a read error, an oversized value and the settings backend's
empty-value marker, so a failed load asks `NonSecureHasEntry()` whether the
key exists. Only Absent takes the legacy max(restored) + 1 fallback. An
Unreadable mark (present but not loadable, the wrong size, or 0xFFFF)
restores the stored devices, skips the boot write-back (it would replace the
mark with max(restored) + 1) and refuses every new allocation with
`CHIP_ERROR_PERSISTED_STORAGE_FAILED`; each refused attempt re-reads the mark
(the ANT bridge retries a bind every second) and the first Valid or Absent
read lets allocation resume past it. A mark that stays malformed blocks new
sensors until the store is repaired or factory-reset: that is the price of
never guessing an id. `sPersistedEndpointHighWater` became
`sEndpointMark` (`EndpointHighWater::Mark`: the persisted value plus whether
it is known). One limit is below this layer: Zephyr's
`settings_load_subtree_direct()` returns 0 whatever its backend does, and the
ZMS settings loader (`settings_zms_load()`) deletes an entry whose name or
value it cannot read without reporting it, so a
fault that hides the key reads as missing to `NonSecureHasEntry()` too.

**`core/bridge_storage_manager.{h,cpp}` and the codec gain a format marker for
the mark** (security review 2026-11-22), which closes that limit for a single
fault. A second key, `br/brd_ep_mk` (one byte, 1), is written only once the
mark is in storage: after a successful `StoreEndpointHighWater()`, or by a
`LoadEndpointHighWater()` that finds the mark Valid on a store from before the
marker. `EndpointHighWater::Classify()` takes whether the marker exists, and a
missing mark beside the marker is Unreadable, not Absent, so a mark lost after
it was written defers new ids instead of falling back to max(restored) + 1. A
store with neither key is still the legacy case. Losing the marker alone is
harmless (the mark loads; the marker is rewritten); losing both is a double
fault and still reads as legacy. A lost mark does not come back, so new
sensors stay refused until the bridge's storage is cleared.
`NeedsMarker()` is the ordering rule, tested with the rest in
`apps/dongle_thread/tests/matter_storage`.

**No Matter fabric, no bridge store.** `BridgeStorageManager` clears the
`br/` settings subtree in two places:

- when the last Matter fabric is removed, a FabricTable delegate clears `br/`
  synchronously and seals it: no `br/` write until the reboot that CHIP's
  erase-and-reboot performs. If a fabric is added inside CHIP's delay, CHIP
  skips that reboot, so the bridge reboots by itself about 10 s later;
- at every boot with an empty fabric table, before devices are restored or
  endpoints allocated. An already-empty `br/` is not erased again. A `br/`
  holding only `br/ver` is erased and rewritten at each such boot.

A failed clear is sticky. If either clear fails or keys remain, the bridge
writes `br_refuse`, a key outside `br/` and outside `radiant/bind/`. While
that key exists, every boot, with or without fabrics, retries the clear and
refuses bridged endpoints until a clear is verified. Only then is
`br_refuse` deleted. So a bridge that failed its clear and was then
recommissioned does not hand the old records to the new fabric. Refused
means commissioning, the root, the aggregator and endpoint 2 keep working, but
no bridged endpoint is restored or created, so no sensor appears and nothing
bound to one is driven. If the `br_refuse`
write fails too, the bridge logs it; nothing more can hold the refusal. There is
no `br_reset` marker any more. A boot with no fabric deletes a leftover
`br_reset` from older firmware, best effort, and that key decides nothing.

Accepted edges: an uncommissioned bridge rebuilds its endpoints and ids on
each boot, and a fabric table that fails to load and reads as 0 fabrics also
clears `br/`.

CHIP handles its own Matter state and Thread credentials. Recommission the
bridge and let sensor traffic repopulate its endpoints. This clear keeps the
ANT+ pairings (`radiant/bind/*`).
Holding `sw0` for 30 s is the full one: `factory_reset_matter.cpp` runs
`src/factory_reset.h`'s wipe on the CHIP thread with the Thread stack locked,
as CHIP's `DoFactoryReset()` does, and it erases the whole settings
partition. `br/` goes with everything else, so it plays no part there.

**`core/bridge_manager.cpp` is patched for the provider quota** (security
review 2026-11-21). Upstream's `AddSingleDevice()` counted a new data
provider in `mNumberOfProviders` at admission and never gave the slot back
when a later step failed (the high-water write, an insert, or
`CreateEndpoint()`), so repeated storage failures exhausted the quota and kept
new sensors out after storage recovered. The count now follows the map
(`bridge_storage_codec.h`'s `ProviderSlots`): admission only checks the
quota, the count rises after a successful `Insert()`, and every erase of a
pair this call inserted passes `FiniteMap::Erase()`'s result to
`ProviderSlots::Erased()`. `CreateEndpoint()`'s internal-error path already
calls `SafelyRemoveDevice()`, which erases the entry and decrements (upstream,
unchanged); the caller's own `Erase()` then returns false, so the slot is
returned exactly once. `dataProvider->Init()` now runs after the high-water
gate, still before the insert.

**`core/bridge_manager.cpp` is patched for the endpoint-exists retry**
(2026-11-22). In `AddSingleDevice()`'s auto-id loop, `CreateEndpoint()`
returns `CHIP_ERROR_SENTINEL` when `emberAfSetDynamicEndpoint()` reports
`CHIP_ERROR_ENDPOINT_EXISTS`, and the loop is meant to retry with the next id.
Upstream erases the pair from `mDevicesMap` on every non-success, SENTINEL
included, so the retry's `CreateEndpoint()` fails `Contains(index)` with
`CHIP_ERROR_INTERNAL` and the device is dropped. The pair is now erased only
for errors other than SENTINEL, so the retry finds it. The loop still ends:
at most `kMaxBridgedDevices - 1` other dynamic endpoints exist and each try
advances the id once. The explicit-id branch is unchanged (a caller-chosen id
cannot be retried, so erasing there is right). Upstream note drafted in
`archive/upstream/ncs-matter-bridge-endpoint-exists-retry.md`. Re-check on an
NCS re-copy: drop the patch if upstream's loop stops erasing on SENTINEL.

**`core/bridge_manager.cpp` is patched for the ANT+ Discovery switch**
(2026-12-01). `Init()` disables the last fixed endpoint as a placeholder.
With `CONFIG_ANT_DONGLE_MATTER_DISCOVERY_SWITCH=y` (the default) that call is
compiled out, because endpoint 2 is the switch
(`ant/discovery_switch.cpp`). `mFirstDynamicEndpointId` is still computed as
last fixed + 1 = 3, so persisted endpoint ids do not move. Re-apply it on a
re-copy; drop it only if the switch moves off the last fixed endpoint.

**`core/bridge_manager.{h,cpp}` are patched for slot reservations**
(2026-12-05). A storage index is also the device's slot in `mDevicesMap` and
its CHIP dynamic endpoint index. `BridgeManager` gains a reserved mask
(`mReserved`, one bit per index) with `ReserveIndex()`, `ReleaseIndex()`,
`IsReserved()` and `ReservedCount()`, and `AddSingleDevice()`'s automatic
allocation skips a reserved index. The explicit-index path ignores the mask,
because it is how a reserved record comes back. Re-apply this on a re-copy;
it has no upstream equivalent.

**A failed restore is not permanent** (`ant/ant_bridge.cpp`, 2026-12-05). A
record the boot cannot restore (unreadable, out of CHIP heap, a device type
this build does not serve, or the add failed) used to be noted only in a local
array. The next create, unbind or retirement then rewrote `br/brd_ids` from
`BridgeManager`'s live list, which dropped it, and a new endpoint could take
its slot and overwrite the record. Now:

- **The stored list is the bridge's own.** `ant_bridge.cpp` keeps
  `bridge_storage_codec.h`'s `StoredIndexes::List` beside the store and
  writes only that. It starts as the loaded list, cleaned of out-of-range and
  repeated indexes (written back once if anything was dropped). It gains an
  index when a new record is stored and loses one only when a record is
  removed. It keeps creation order, which orphan collection relies on, with
  one accepted exception: a record whose first store failed and that a later
  rename stores is listed then, at the end, so after a reboot it counts as
  newer than it is and is collected after endpoints created since.
- **A list that does not read is not an empty list.**
  `BridgeStorageManager::LoadBridgedDevicesList()` (a RadiANT addition) reads
  `br/brd_ids` whatever `br/brd_cnt` says, and trusts it: the ids are written
  first, so a failed count write must not hide them. A count that disagrees is
  only logged. The ids are read into 255 bytes, the most any image can write,
  so a list longer than this build's slots loads and is cut down at once
  (logged as an error and written back) instead of failing. After a failed
  load it asks `NonSecureHasEntry()`, as `LoadEndpointHighWater()` does. If
  `br/brd_ids` is present but unreadable, the boot rebuilds the list from the
  record keys that exist (`BridgeStorageManager::HasBridgedDevice()`,
  `StoredIndexes::Probe()`), in slot order, logs an error that creation order
  is lost, runs the normal restore on it and writes it back once. An emptied
  bridge removed its records before its list, so a stale or unreadable
  `brd_ids` beside no records rebuilds to an empty list. No `brd_ids` key is a
  fresh or emptied store (`StoredIndexes::Classify()`).
- **A skipped record keeps its entry, its slot and its id.** It stays an
  unclaimed restored entry with no live endpoint. Its slot is reserved, so no
  new endpoint can take it. If the record was readable, the entry keeps its
  UniqueID, type and endpoint id, and `BridgeManager::NoteEndpointId()` (a
  RadiANT addition to `bridge_manager.{h,cpp}`) raises the next-id counter
  past that id. It is a maximum (`EndpointHighWater::NoteMax()`), never a
  wrap: an id below the first dynamic endpoint, 0xFFFE or 0xFFFF is ignored
  (clamping the counter to 0xFFFF would block every new endpoint for the boot
  over one corrupt record; 0xFFFF is never stored as the mark). At boot the restore's write-back then stores a mark that
  covers it, even on a store with no mark key. After boot a raise is written
  at once, never lower (`EndpointHighWater::NeedsRaiseWrite()`). If the record
  was not readable, the UniqueID is empty and no adoption, purge or duplicate
  check can match it.
- **It comes back without a reboot.** When its sensor is heard, the flush
  re-reads the record and adds it again at its own slot and endpoint id, then
  adoption runs as usual. Attempts are spaced 2, 4, 8 and 16 s apart
  (`RebuildPolicy::BackoffMs()`). After `RebuildPolicy::kMaxRebuildTries` (5)
  failures, about 30 s after the first, the record is retired and the sensor
  gets a new endpoint id (logged as a warning). If the record at that index
  turns out to describe a different endpoint, the entry takes that identity
  instead and is not counted as a failure, so no retirement can delete a
  record that is not its own. Unreadable records are read again about once a
  minute, with no limit. One that reads, or takes a new identity that way, is
  retired at once if it has no UniqueID, if a row already has a live endpoint
  with its UniqueID (the sensor was heard while the record was unreadable), if
  it is a disabled rule output, or if the user evicted its sensor while its
  identity was unknown (`RebuildPolicy::DecideReread()`). For that last one,
  while any entry's identity is unknown, a user unbind (long press or window
  eviction; `self_channels_on_user_unbind()` in `bridge_app.h`) puts the
  sensor's key in a ring of 8 (`Orphans::EvictedKeys`). A host-takeover
  release does not, and a sensor that is merely not bound now keeps its entry.
  A re-bind cancels its key; a full ring drops its oldest key with a warning.
  Known limit: the ring is RAM only, so an eviction and a reboot before the
  record reads leave that record kept, unreachable, until orphan collection.
  If the rebuild finds the record now holds the UniqueID of the row being
  created, that row waits and adopts it on the next pass instead of creating
  a second endpoint.
- **Only a retirement deletes it.** Skipped records are counted as in use
  when the bridge decides whether it is full. They are collected oldest-first
  with the other unclaimed entries when a slot is needed. The eviction purge,
  the disabled-output retirement and the duplicate and device-type-changed
  retirements cover readable ones.

Bench check: `CONFIG_ANT_DONGLE_MATTER_TEST_FAIL_RESTORE_INDEX` (with
`..._READS` and `..._ADD`, see `apps/dongle_thread/Kconfig`) makes one stored
record's read or add fail. With the index at -1 nothing is compiled, and the
release check refuses any other value.

Bench check: `CONFIG_ANT_DONGLE_MATTER_TEST_BR_CLEAR_FAULT` (0 off, 1 or 2)
makes the `br/` clear report failure, as `bench_br_clear_fault.conf` sets it.
1 skips the removal clear only, so the next boot clears and lifts
`br_refuse`. 2 also skips every boot clear, so the bridge stays refused
across recommissioning and reboots; flashing an image without the fault
(settings kept) then clears `br/` and deletes `br_refuse`. The release check
refuses any value but 0.

**What the tests cover, and what they do not.** The counter arithmetic
(upstream's raise and wrap guard included), the stored value's codec, the
load classification, the unknown-mark rules and the provider bookkeeping live
in `bridge_storage_codec.h`'s `EndpointHighWater` and `ProviderSlots`, and
`apps/dongle_thread/tests/matter_storage` tests them on native_sim, together
with a *model* of the bind/unbind/reboot sequence written in the test (with
read, write and `CreateEndpoint()` faults). It does NOT test
`bridge_manager.cpp`'s wiring (the calls, their order, the power-loss window):
CHIP does not build on native_sim. That wiring is covered by review, by the
Matter build (nm and `.config` checks) and by an on-device check, which is an
owner step.

To verify factory reset on a test bridge, commission it, add a sensor and
delete only `br/brd_ep_hw` from settings. Reboot and confirm the old endpoint
is restored and new endpoints are deferred. Remove the last Matter fabric
and look for `Last Matter fabric removed: bridge store cleared` in the log.
Recommission and confirm that a new sensor gets an endpoint.

A store without the key behaves exactly as
upstream; neither the record format nor `kCurrentVersion` changes. Every
change carries a `RadiANT:` comment; re-apply it on a re-copy unless upstream
has started persisting the counter itself.

Four files in this directory are **ours**, carry this repository's Apache-2.0
tag, and are not upstream copies:

- `chip_project_config.h` — the CHIP project-config header. Upstream's has one
  load-bearing line in it (see trap 15 below) and a set of log-verbosity
  overrides; ours restates the load-bearing line and explains it.
- `bridge_core_asserts.cpp` — a translation unit whose entire content is
  `static_assert`s. See trap 15.
- `bridge_storage_codec.{h,cpp}` — the bounds-checked bridged-device record
  decoder that the patched loader calls, and the endpoint high-water mark's
  codec, counter arithmetic and load classification, the provider-quota
  bookkeeping (`ProviderSlots`), and the bridge's orphan, stored-list and
  rebuild rules (`Orphans`, `StoredIndexes`, `RebuildPolicy`). It includes no CHIP header, so
  `apps/dongle_thread/tests/matter_storage` tests it on native_sim.
- `factory_reset_matter.cpp` — the CHIP-thread half of the `sw0` factory
  reset (`../factory_reset.h`): `ScheduleWork()`, `LockThreadStack()`, then
  the wipe, as CHIP's own `DoFactoryReset()` orders it.

`Kconfig` is also ours: it is upstream's `src/core/Kconfig` with the whole
`if BRIDGED_DEVICE_BT` menu removed, so it is a derivative rather than a copy
and is written in this repository's register.

## What was deliberately LEFT BEHIND, and why

Upstream `matter_bridge` is an *application*. This is not an application; it is
a library that RadiANT will drive. So:

**The entire BLE-central provider.** `src/ble/` — `ble_connectivity_manager.cpp`,
`ble_bridged_device_factory.cpp`, the two BLE data providers, the scan/GATT/
recovery machinery and every `BRIDGE_BT_*` Kconfig symbol. That subsystem exists
to bridge *Bluetooth LE* sensors, and this product bridges *ANT+*. The plan's
research finding 5 says to build with `CONFIG_BRIDGED_DEVICE_BT=n`, which is
exactly what drops it; here it is not even present to be enabled.

**BE CAREFUL WITH THE WORD "BLUETOOTH" IN THIS DIRECTORY.** Dropping the BLE
provider does NOT drop `CONFIG_BT`. Matter's *commissioning* transport is BLE
and arrives as a Kconfig `default` from connectedhomeip's `Kconfig.defaults`
(see `matter.conf`'s long note, and trap 3 of the plan). Two different
Bluetooths; only one of them is gone. Nothing in this directory includes a
Bluetooth header: upstream's `<zephyr/bluetooth/addr.h>` include in
`bridge_storage_manager.h` served only the BLE provider's address storage and
is not kept.

**The simulated providers.** `src/simulated_providers/` — the shell-driven fake
sensors upstream uses when there is no BLE. The ANT provider (package E4) is the
real answer to the same question.

**Every bridged device type.** `src/bridged_device_types/` — `onoff_light`,
`onoff_light_switch`, `generic_switch`, `temperature_sensor`, `humidity_sensor`.
Package E5 writes an occupancy device type on `humidity_sensor.cpp`'s pattern,
and the plan's package D decides which of the sensor types this product actually
instantiates. Vendoring types nobody instantiates would put untested code in the
image and would make the E5 review a diff against a copy rather than a design.

**The application shell.** `app_task.cpp`, `main.cpp`, `bridge_shell.cpp`,
`zcl_callbacks.cpp`. `main()` is package E6's, and it does not move — see the
plan. `zcl_callbacks.cpp` is entirely inside `#ifdef CONFIG_BRIDGE_SMART_PLUG_SUPPORT`
upstream and is empty without it.

**`src/onoff_plug_zap/`** — the alternative data model for the smart-plug build.
One ZAP is enough; a second one that nothing selects is a second thing to keep
in sync (trap 13).

## The ZAP is committed OUTPUT, and it is build-critical

`default_zap/zap-generated/` is not a cache and must not be regenerated,
reformatted or hand-edited.

`ncs_configure_data_model()` (`nrf/samples/matter/common/cmake/data_model.cmake`)
calls `chip_configure_data_model()` with **`BYPASS_IDL`** and
`GEN_DIR <here>/zap-generated`. `BYPASS_IDL` means `chip_zapgen` never runs at
build time: the checked-in directory *is* what the build compiles. Meanwhile
`chip_codegen` DOES run, every build, on `bridge.matter`. So there are two
descriptions of one data model in this directory and only one of them is
regenerated automatically.

**They can disagree, and the failure is silent** (trap 13): a cluster that is in
`bridge.matter` but not in `zap-generated/endpoint_config.h` gets metadata with
no init callback — enumerable, wrong, and no error anywhere.

Therefore: `bridge.zap`, `bridge.matter` and `zap-generated/` move **together**,
and the generated two are never hand-edited. **The ZAP tool is not in the
toolchain bundle** (trap 14). The 2026-12-01 regeneration (endpoint 2 became
the Discovery switch) fetched the pinned ZAP
(`scripts/setup/zap.version`, v2025.10.23-nightly) with
`modules/lib/matter/scripts/tools/zap/zap_download.py` from the v3.4.0
toolchain's Python, then ran the two passes `west zap-generate` runs:
`scripts/tools/zap/generate.py bridge.zap -t src/app/zap-templates/app-templates.json -o zap-generated`,
then `generate.py bridge.zap -o zap-generated` (which writes `bridge.matter`),
then `scripts/west/zap_common.py`'s post-processing. It ran in a staging copy,
because `bridge.zap`'s relative package paths assume the file sits inside the
NCS tree. `west zap-generate` itself also works but installs ZAP into the SDK
tree. The local clang-format was not Pigweed's pinned one, so that
regeneration rewrapped lines it did not change.

## The data model this ZAP describes

Endpoint 0 is the Matter root node. **Endpoint 1 is the Aggregator (device type
`0x000E`)** — `CONFIG_BRIDGE_AGGREGATOR_ENDPOINT_ID` names it and
`BridgeManager::CreateEndpoint()` passes it as every dynamic endpoint's parent.
Endpoint 2 is the **ANT+ Discovery switch** (2026-12-01): On/Off Plug-in Unit
(`0x010A`) plus Bridged Node (`0x0013`), parent endpoint 1, served by
`ant/discovery_switch.cpp` (`docs/matter-bringup.md` §2.7). It was upstream's
disabled On/Off Light placeholder until then; `BridgeManager::Init()` still
disables it when `CONFIG_ANT_DONGLE_MATTER_DISCOVERY_SWITCH=n` (patched files
above). Either way it tells `emberAfFixedEndpointCount()` where the dynamic
range starts, so dynamic endpoints begin at 3. Read back from
`zap-generated/endpoint_config.h`:

```
FIXED_ENDPOINT_ARRAY  { 0x0000, 0x0001, 0x0002 }
FIXED_DEVICE_TYPES    { 0x12, 1 }, { 0x16, 4 }, { 0x0E, 2 }, { 0x13, 3 }, { 0x010A, 3 }
```

endpoint 0 = OTA Requestor (`0x12`) + Root Node (`0x16`), endpoint 1 =
Aggregator (`0x0E`), endpoint 2 = Bridged Node (`0x13`) + On/Off Plug-in Unit
(`0x010A`). Do not add a new fixed endpoint at 3: it would collide with a
persisted dynamic endpoint id 3.

**This is trap 6 in the plan, and it is now a fact rather than a prediction:**
`radiant_matter.c`'s `RADIANT_MATTER_ENDPOINT_FIRST` is `1u`, and CHIP endpoint 1 is the
aggregator. RadiANT's endpoint ids are an opaque key and the glue maps them to
CHIP ids — package D/E4's problem, recorded here because this directory is where
the collision becomes visible.

## Trap 15, and the one number three files have to agree on

`CHIP_DEVICE_CONFIG_DYNAMIC_ENDPOINT_COUNT` does not only size the dynamic
endpoint table its own header comment describes. Descriptor is a code-driven
cluster with one server instance per endpoint, and
`modules/lib/matter/src/app/clusters/descriptor/CodegenIntegration.cpp` sizes its
`gServers` array as *fixed + dynamic*. Set it too small and the Nth bridged
endpoint registers **with no Descriptor at all**: enumerable, no cluster list,
no warning, no error.

Three numbers must be equal:

| Number | Where |
|---|---|
| `CHIP_DEVICE_CONFIG_DYNAMIC_ENDPOINT_COUNT` | `chip_project_config.h`, here |
| `CONFIG_BRIDGE_MAX_DYNAMIC_ENDPOINTS_NUMBER` | `Kconfig`, here |
| `RADIANT_MATTER_MAX_ENDPOINTS` | `radiant/include/radiant/radiant_matter.h:179` |

`radiant_matter.h`'s own comment already says all three must agree and that "the
glue static_asserts the three together". `bridge_core_asserts.cpp` is that
static_assert, and it exists at E3 rather than at E4 because it costs nothing now
and because the failure it catches is invisible.

## What is NOT here yet

Nothing in this repository *calls* any of this. There is no data provider
(package E4), no occupancy device type (E5) and no `main()` handoff (E6). The
consequence is measurable and is stated plainly in `docs/matter-bringup.md`:
these objects link, and then `--gc-sections` discards almost all of them, exactly
as E1 found for `libCHIP.a`. A flash delta is therefore **not** evidence that
this vendoring worked, and the readback document does not use one as such.
