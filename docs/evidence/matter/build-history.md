# matter-bringup.md: build history and superseded wording

Checked by: nothing — treat as narrative.

Each section below is a passage of
`docs/matter-bringup.md` as of commit a6f18c68, moved here unchanged when the
reference was rewritten to state the current build. Relative links are
repointed to resolve from this directory and headings inside a passage are
demoted two levels; nothing else is edited. The current figures and
behaviour are in [the Matter bring-up reference](../../matter-bringup.md).

---

## The progression on nrf54l15dk

Lines 78-125 of `docs/matter-bringup.md` at a6f18c68.

No MCUboot (`SB_CONFIG_BOOTLOADER_MCUBOOT=n`), so FLASH is the whole
`slot0_partition` (1524 KB) and RAM is 256 KB = 262 144 B.

| Stage | FLASH | % | RAM | % | RAM free |
|---|---:|---:|---:|---:|---:|
| `thread.conf` baseline, no Matter | 282 768 B | 18.12 % | 147 632 B | 56.32 % | |
| CHIP configured, no Matter code | 397 168 B | 25.45 % | 180 368 B | 68.80 % | |
| bridge core vendored and linked | 681 400 B | 43.66 % | 253 156 B | 96.57 % | 8 988 B |
| after the two RAM cuts (§2.4) | 680 256 B | 43.59 % | 228 532 B | 87.18 % | 33 612 B |
| **E4-E6, the Matter plane live** | **804 756 B** | **51.57 %** | **242 428 B** | **92.48 %** | **19 716 B** |
| release config, 2026-12-09 (before the next row) | 859 640 B | 55.08 % | 260 084 B | 99.21 % | 2 060 B |
| kernel heap 0 + CRC-repair call site gated (2026-12-09) | 859 232 B | 55.06 % | 250 820 B | 95.68 % | 11 324 B |

Control arm, same source tree, `thread.conf;bridge.conf`, no Matter: 310 060 B
flash (19.87 %) and 187 144 B RAM (71.39 %).

**Neither big step is the cost of the thing it looks like.**

- **+114 400 B flash / +32 736 B RAM (+7.33 pp / +12.48 pp) to turn
  `CONFIG_CHIP=y` on with no Matter code.** `nm -C` on that ELF finds **zero**
  `chip::` symbols: `--gc-sections` discards essentially all of `libCHIP.a`
  (495 865 B text / 618 / 62 079 on the nRF54L15; 495 983 / 618 / 61 055 on the
  nRF5340). The delta is the cost of CHIP's **Kconfig-driven dependencies** — the
  SoftDevice Controller and the whole BLE host, PSA/CRACEN crypto, the NFC
  onboarding stack, the ZMS lookup cache, Zephyr sockets and `eventfd`, and the
  enlarged net buffer counts.
- **+284 232 B flash / +72 788 B RAM (+18.21 pp / +27.77 pp) to vendor the bridge
  core.** Also not the bridge core, which is itself entirely gc'd out at that
  stage (zero `Nrf::Bridge*`, zero `emberAf*`). It is dominated by
  `source_common.cmake`, which compiles `matter_init.cpp` and `board.cpp`
  unconditionally and both define *statically initialised objects* —
  `Nrf::Matter::InitData::sDeviceInfoProviderDefault`,
  `sOperationalKeystoreDefault`, `Nrf::Board::sInstance`. Static objects with
  vtables are roots `--gc-sections` cannot discard, each dragging a chain of CHIP
  behind it: **3 696 `chip::` symbols where there had been zero.** Second
  contributor: `libmatter-data-model.a`, which did not exist before because
  nothing called `ncs_configure_data_model()`.

Archives at the vendored-core stage, `arm-zephyr-eabi-size -t`; the ELF is
`text 674 884 / data 6 508 / bss 246 826`:

| Archive | text | data | bss | at the CHIP-only stage |
|---|---:|---:|---:|---|
| `libmatter-data-model.a` | 374 612 | 956 | 23 875 | did not exist |
| `libCHIP.a` | 520 851 | 618 | 62 095 | 495 865 / 618 / 62 079 |
| `libapp.a` | 38 395 | 725 | 32 139 | 20 709 / 309 / 29 002 |
| `libradiant.a` | 26 921 | 140 | 9 684 | **26 921 / 140 / 9 684 — identical** |

`libradiant.a` byte-identical across every stage is the check that nothing in
this work leaked into the module.

---

## nRF52840: the framing of the early comparison

Lines 138-139 of `docs/matter-bringup.md` at a6f18c68.

Same source tree, same day, same `-D` flags, against an nRF54L15 control. **Both
parts have exactly 256 KB of RAM**, so every RAM caveat here applies to both.

---

## Levers: the probe build

Lines 346-347 of `docs/matter-bringup.md` at a6f18c68.

Both were built and measured in a probe (RAM 216 028 B / 82.41 %) and reverted,
so they can be taken later with bench evidence rather than under pressure.

---

## Levers: the surviving Nrf symbols

Lines 366-384 of `docs/matter-bringup.md` at a6f18c68.

`source_common.cmake`'s statics are not a lever either. Every surviving `Nrf::`
symbol, `nm -C --print-size`:

```
00066176   2  T  Nrf::LEDWidget::Set(bool)
00066178   2  T  Nrf::LEDWidget::Blink(unsigned int, unsigned int)
00010998  68  T  Nrf::Board::UpdateStatusLED()
20005f20 376  B  Nrf::Board::sInstance
200003b0   8  D  Nrf::Matter::InitData::sDeviceInfoProviderDefault
200003b8  16  D  Nrf::Matter::InitData::sOperationalKeystoreDefault
```

`board.cpp` costs 376 B of bss and 68 B of text — its LED paths are all inside
`#ifdef CONFIG_DK_LIBRARY`, which is absent, and `led_widget.cpp` reduces to two
2-byte stubs. `matter_init.cpp` adds 528 B directly, 504 of it
`sThreadNetworkDriver`. The 61 363 B of `libCHIP.a` RAM is not these six symbols;
it is CHIP's singletons retained through the reference graph those two `.data`
statics root. **The root is 24 bytes and the tree is 61 KB**, which is why
"delete the roots" is not a strategy and "size the singletons" is.

---

## Endpoint 2: before and after

Lines 388-445 of `docs/matter-bringup.md` at a6f18c68.

**Until 2026-12-01 endpoint 2 was upstream's disabled placeholder**, an On/Off
Light (`0x0100`) carrying `Identify, Groups, OnOff, Descriptor, Binding,
BridgedDeviceBasicInformation, Switch, TemperatureMeasurement,
RelativeHumidityMeasurement`. This section used to argue it had to stay as a
"palette template" for the dynamic endpoints' clusters. That argument did not
hold: the Pressure and Flow dynamic endpoints already worked with no ZAP
declaration at all, because every dynamic-endpoint attribute is external
storage served by the device class, and cluster ids come from CHIP's complete
`Clusters.h`, not from the ZAP.

**Now** (owner decision 2026-12-01) endpoint 2 is the ANT+ Discovery switch
(`src/matter/ant/discovery_switch.cpp`): **On/Off Plug-in Unit (`0x010A`) plus
Bridged Node (`0x0013`), parent endpoint 1**, so the Aggregator's PartsList
lists it and controllers show it as a switch or outlet named by NodeLabel.
Servers: `Identify`, `Groups` (mandatory for the device type), `OnOff` (no
Lighting feature; `Off`/`On`/`Toggle`; `OnOff` in RAM, default false),
`Descriptor`, `Binding` (see below), and `BridgedDeviceBasicInformation` with only `NodeLabel`
(`ANT+ Discovery`), `Reachable` (1) and `UniqueID` (`radiant-ant-discovery`),
all in RAM. They must be RAM: an external attribute on a fixed endpoint goes to
`BridgeManager::HandleRead()`, which knows only dynamic endpoints and fails
the read. Removed: `Switch`, both measurement clusters, all client
clusters and the On/Off Lighting attributes and commands.
`CONFIG_ANT_DONGLE_MATTER_DISCOVERY_SWITCH=n` brings back the old behaviour of
disabling the endpoint at boot (`src/matter/README.md`, patched files).

**`Binding` stays**, as the endpoint's sixth server. It was the only Binding
server in the data model, and NCS's `binding_handler.cpp` (which
`BridgeManager::Init()` calls) links against the Binding cluster's
`Manager` and `Table`: without it the image fails to link.

Read back from the regenerated `zap-generated/endpoint_config.h`:

```
GENERATED_ENDPOINT_TYPES  { ZAP_CLUSTER_INDEX(0), 14,  19 },   <- endpoint 0
                          { ZAP_CLUSTER_INDEX(14), 2,   0 },   <- endpoint 1, aggregator
                          { ZAP_CLUSTER_INDEX(16), 6,  87 }    <- endpoint 2, the switch
ATTRIBUTE_MAX_SIZE (106)             ZAP_FIXED_ENDPOINT_DATA_VERSION_COUNT 21
```

Endpoint 2's attribute data fell from 702 B to 87 B (the placeholder's
`BridgedDeviceBasicInformation` strings dominated it) and its `DataVersion`
slots (one per server cluster) from 9 to 6.

**Measured, 2026-12-02** (NCS v3.4.0, the README recipe, linker
`Memory region / Used Size`), HEAD `d3edf322` against the same tree with the
switch, the reachability change and the null values:

| Board | FLASH before | after | Δ | RAM before | after | Δ |
|---|---:|---:|---:|---:|---:|---:|
| `nrf54l15dk/nrf54l15/cpuapp` | 848 908 B | 848 236 B | −672 B | 260 052 B | 259 300 B | −752 B |
| `nrf52840dk/nrf52840` | 841 640 B | 841 000 B | −640 B | 251 544 B | 250 776 B | −768 B |

So bringing endpoint 2 alive costs nothing: dropping the placeholder's
clusters pays for the switch with RAM to spare. The nRF54L15 now has 2 844 B of
RAM free. (The nRF52840 figures in §2.3 are from an older tree; on this one
the baseline is 841 640 B / 251 544 B.) Still **do not add `OccupancySensing` to the ZAP**
(trap 19): its server's init callback runs on every dynamic endpoint and writes
back into the application's external-storage callback.

---

## nRF52840: the two if gaps

Lines 1098-1142 of `docs/matter-bringup.md` at a6f18c68.

**`nrf52840 + RADIANT_BACKEND_NRF_GATE_MPSL` does not build from the repository
as measured**; the nRF52840 figures above were taken on a patched copy.

```
:3474: error: 'NRF_RADIO_Type' has no member named 'PUBLISH_ADDRESS'
:3475: error: 'NRF_RADIO_Type' has no member named 'PUBLISH_RXREADY'
:3476: error: 'NRF_RADIO_Type' has no member named 'SUBSCRIBE_RSSISTART'
:3477: error: 'NRF_RADIO_Type' has no member named 'SUBSCRIBE_RXEN'
:3478: error: 'NRF_RADIO_Type' has no member named 'SUBSCRIBE_TXEN'
:3479: error: 'NRF_RADIO_Type' has no member named 'SUBSCRIBE_DISABLE'
:3581: error: implicit declaration of function 'radio_ep_reg'
```

Not a Matter problem and not a budget problem. It is the failure the file's own
comment describes: RADIO's `PUBLISH_`/`SUBSCRIBE_` registers do not exist on a
part with the old PPI. The `RADIANT_NRF_RADIO_EP` discriminator
(`#if defined(DPPIC_PRESENT)`) was applied to `radio_ep_reg()` and to
`radio_endpoints_attach_off_at_init()`, and **was not applied to
`radio_endpoints_save()` and `radio_endpoints_attach()`**, which are guarded by
`#if defined(CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL)` alone. So the direct nRF52840
build compiles and the arbitrated one does not — and every build in this project
that exercises arbitration is on an nRF54L or nRF53, which have DPPIC, so nothing
noticed. **Any** nRF52840 `GATE_MPSL` build fails the same way, coexistence arms
included. The fix costs nothing on any DPPIC part (the `#if` selects the existing
code byte for byte); the bodies are empty because on a PPI part there is no
endpoint register for another stack to hold:

```c
#if defined(CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL) && !RADIANT_NRF_RADIO_EP
static void radio_endpoints_save(void)
{
	radio_ep.saved = false;
	radio_ep_mine_mask = 0U;
}

static void radio_endpoints_attach(bool on)
{
	ARG_UNUSED(on);
}
#endif

#if defined(CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL) && RADIANT_NRF_RADIO_EP
   ... the existing two functions, unchanged ...
#endif
```

---

## Two stack-size defaults that do not land

Lines 1146-1172 of `docs/matter-bringup.md` at a6f18c68.

`radiant/Kconfig`'s own help calls both of these requirements rather than tuning
knobs, and the failure mode it describes is a silent reboot loop that looks like
a wedged board.

| Symbol | `radiant/Kconfig` wants | nRF52840 got | nRF54L15 got |
|---|---:|---:|---:|
| `ISR_STACK_SIZE` | 4096 | **4096** | 4096 |
| `SYSTEM_WORKQUEUE_STACK_SIZE` | 4096 | **1120** | **1120** |
| `MPSL_WORK_STACK_SIZE` | 2048 | **1024** | 2048 |

`radiant/Kconfig`'s `default N if RADIANT_BACKEND_NRF_GATE_MPSL` wins for
`ISR_STACK_SIZE` (nothing else supplies an earlier default) and **loses for the
other two**, because an earlier definition already supplies one. For
`MPSL_WORK_STACK_SIZE` the earlier definition is CHIP's own:

```
modules/lib/matter/config/nrfconnect/chip-module/Kconfig.defaults:80
    config MPSL_WORK_STACK_SIZE
        default 2048 if SOC_SERIES_NRF54L   # nRF54L requires more memory due to crypto backend
```

So **the nRF54L15 gets 2048 by coincidence** — CHIP asking for it for an
unrelated reason — and the nRF52840 gets 1024, which `radiant/Kconfig` explicitly
says is not enough. `SYSTEM_WORKQUEUE_STACK_SIZE` comes out 1120 on **both**
boards, so that half is a pre-existing condition of the shipping nRF54L15 image.
**Costed: raising both to what `radiant/Kconfig` asks for is 2 976 + 1 024 =
4 000 B of RAM**, which the nRF52840's 28 328 B of headroom absorbs comfortably.

---

## nRF5340: the Kconfig capture and admission

Lines 1176-1197 of `docs/matter-bringup.md` at a6f18c68.

`matter.conf` with `-DRADIANT_BACKEND=nrf` fails at Kconfig:

```
warning: The choice symbol RADIANT_BACKEND_NRF (radiant/Kconfig:57) was selected
(set =y), but RADIANT_BACKEND_NULL ended up as the choice selection.

warning: MPSL has direct dependencies SOC_SERIES_BSIM_NRFXX || SOC_SERIES_NRF52
|| SOC_NRF5340_CPUNET || SOC_NRF54H20_CPURAD || SOC_SERIES_NRF54L ||
SOC_SERIES_NRF71 with value n, but is currently being y-selected by
RADIANT_BACKEND_NRF_GATE_MPSL

error: Aborting due to Kconfig warnings
```

Two blockers. `radiant/Kconfig` admits `SOC_COMPATIBLE_NRF52X ||
SOC_COMPATIBLE_NRF54LX` only, so the backend falls to NULL; and
**`RADIANT_BACKEND_NRF_GATE_MPSL` `select MPSL` unconditionally, and MPSL does
not exist on `nrf5340/cpuapp` at all** — the nRF5340's radio *and its arbiter* are
on cpunet, so the gate has to move to cpunet with the backend, and the Kconfig
consequence is that **no `apps/dongle_thread` fragment that names the gate can
ever configure for `nrf5340/cpuapp`.** That includes `thread.conf`, `gate.conf`,
`coex.conf` and `bridge.conf`, i.e. every arm this application has.

---

## DFU headroom on the earlier image

Lines 1238-1240 of `docs/matter-bringup.md` at a6f18c68.

   797 684 B fits in the 983 040 B slot0 with 185 356 B (18.9 %) spare — before
   factory data and the OTA requestor, which the nRF54L15's 1524 KB makes a
   non-question. **A shipping nRF52840 bridge needs an external flash chip on the

---

## Factory reset, before it existed

Lines 1253-1255 of `docs/matter-bringup.md` at a6f18c68.

7. **Factory reset is untouched.** Both boards put OpenThread's dataset, Matter's
   fabrics and (if `CONFIG_RADIANT_NODE_NVM_SETTINGS` is ever on) radiant's node
   identity in one settings partition.

---

## Reachability before reachable-means-bound

Lines 997-1010 of `docs/matter-bringup.md` at a6f18c68.

**Reachable means bound** (owner decision 2026-12-01). A bridged endpoint is
Reachable exactly while its sensor has a binding: the bind sets it, the unbind
clears it, and nothing else writes it. A sensor that goes quiet (a strap on the
hook, a trainer in standby) is asleep, not gone, and Apple Home shows an
unreachable bridged node as "No Response", so absence is carried by the values
instead. At the liveness stale edge (8x the channel period) the rules engine
posts every occupancy output `false`, and `radiant_matter.c` writes each
measured row (temperature, humidity, pressure and its ScaledValue, flow) as
`RADIANT_MATTER_VALUE_NULL`, which the device serves as the attribute's null.
The value stays null until the next fresh sample, which the reset deadband lets
through at once; pressure's constant `Scale` is never nulled. Before this, any
STALE sample set Reachable false, and the rules engine's DERIVED Worn/Active=0
sample at the same edge flipped it straight back, so reachability was
effectively random.

---

## Restored occupancy outputs

Lines 1019-1021 of `docs/matter-bringup.md` at a6f18c68.

output it feeds posts its current value straight away (normally `false`: the
rules announce each output on its first input). Before 2026-11-26 an idle
trainer had no In Use endpoint at all until it was first ridden. An eviction also erases the strap's

---

## nRF52840: the early comparison table

Lines 141-149 of `docs/matter-bringup.md` at a6f18c68.

| | FLASH | region | % | RAM | region | % | RAM free |
|---|---:|---:|---:|---:|---:|---:|---:|
| **`nrf52840dk/nrf52840`** | **797 684 B** | 1 MB | **76.07 %** | **233 816 B** | 256 KB | **89.19 %** | **28 328 B** |
| `nrf54l15dk/nrf54l15/cpuapp` | 804 756 B | 1524 KB | 51.57 % | 242 428 B | 256 KB | 92.48 % | 19 716 B |
| Δ (nRF52840 − nRF54L15) | **−7 072 B** | | | **−8 612 B** | | | **+8 612 B** |

Both are the linker's own `Memory region / Used Size` line, which is what the
region check enforces — not `size` on the ELF. `arm-zephyr-eabi-size` on the
nRF52840 ELF for cross-reference: `text 791 268 / data 6 402 / bss 227 610`.

---

## The .config baseline comparison

Lines 786-801 of `docs/matter-bringup.md` at a6f18c68.

Against baseline `244857e`:

| Arm | base lines | head lines | added | removed | net new content | symbols relocated |
|---|---:|---:|---:|---:|---|---:|
| `plain` | 2607 | 2608 | 29 | 28 | one blank line | 28 |
| `gate` | 2617 | 2618 | 29 | 28 | one blank line | 28 |
| `med` | 3544 | 3545 | 51 | 50 | one blank line | 50 |
| `sed` | 3545 | 3546 | 51 | 50 | one blank line | 50 |
| `coex` | 3135 | 3136 | 47 | 46 | one blank line | 46 |
| `bridge` | 3588 | 3590 | 52 | 50 | + `# CONFIG_ANT_DONGLE_MATTER_MAP is not set` | 51 |

Compared as *sets* of lines, five arms differ by one blank line and nothing else.
**No symbol changed value; no symbol was added or removed except
`ANT_DONGLE_MATTER_MAP` on `bridge`**, which is a comment line predicted by the
`if RADIANT_BRIDGE` wrap. `# CONFIG_CHIP is not set` is present in all six, which
is what makes that sentence mean something.

---

## The image gate measurement

Lines 836-907 of `docs/matter-bringup.md` at a6f18c68.

`plain`, `gate`, `med`, `sed`, `coex`: **allocated sections byte-identical and
the defined-symbol set identical**, base against head, on
`arm-zephyr-eabi-size -A` and `arm-zephyr-eabi-nm --defined-only`. Only
`.debug_line` and `.debug_str` differ, by ~250-550 B, because the baseline
worktree lives at a longer filesystem path than the repository and
`-fmacro-prefix-map` does not reach debug info — the same allocated-sections-only
rule the `zero-cost` CI job argues for.

**`bridge` was not**, because the seven new profile/adapter sources were added
inside `if(CONFIG_RADIANT_BRIDGE)` and `bridge.conf` is the one existing arm that
sets it:

| | base | head | delta | **after the fix** | residual |
|---|---:|---:|---:|---:|---:|
| FLASH | 307 496 B (19.70 %) | 310 060 B (19.87 %) | +2 564 | **307 608 B** | **+112 B** |
| RAM | 185 672 B (70.83 %) | 187 144 B (71.39 %) | +1 472 | **186 184 B** | **+512 B** |
| `text` | 280 444 | 282 628 | +2 184 | **280 540** | **+96** |
| `rodata` | 19 808 | 20 196 | +388 | **19 824** | **+16** |
| `bss` | 78 882 | 80 356 | +1 474 | **79 394** | **+512** |
| defined symbols | 5 993 | 6 014 | +22, −1 | **5 992** | **−1** |

The fix: those sources are gated on a Kconfig symbol of their own,
**`ANT_DONGLE_PROFILES_EXTRA`, `default n` and `default y if ANT_DONGLE_MATTER`**
— the same treatment `ANT_DONGLE_MATTER_MAP` already had, beside it inside
`if RADIANT_BRIDGE`. `matter.conf` needed no line: the
`default y if ANT_DONGLE_MATTER` is the whole mechanism, and an explicit `=y`
would only be a second place to keep in step. `CMakeLists.txt` puts the seven
sources and the `radiant/src/profiles` include directory behind the new symbol
while `radiant_bridge.c`, `radiant_binding.c`, `radiant_hr_adapter.c`,
`radiant_rules.c`, `radiant_liveness.c` and `src/bridge_pump.c` stay under
`CONFIG_RADIANT_BRIDGE`; `src/rx_tap.c` puts the three extra adapter arrays,
their init calls, the Table 4-1 common-page path and the `0x0B`/`0x11`/`0x19`
dispatch arms behind `#ifdef`, so with the symbol off it is the `0x78`-only tap
it was before.

**In `src/self_channels.c` the off path is the original code verbatim, not a
one-row table.** A single-row table with a modulo-1 rotation reads better and
does *not* restore the old image: it still emits `self_profiles[]`, `self_row[]`
and `configure_and_open()`, still makes the per-row
`radiant_ant_channel_search_timeout_set()` call the original never made, and still
carries the profile-naming log strings in `.rodata`. Byte-identity was the
requirement, so the guard is one `#ifdef` around the table and the open/retune
helpers plus two more inside `self_thread_fn()`.

Every other allocated section — `.ARM.exidx`, `initlevel`, `device_area`,
`_static_thread_data_area`, all seven `*_driver_api_area`s,
`net_socket_register_area`, `log_const_area`, `log_backend_area`, `tbss`,
`radiant_sink_area`, `.last_section`, `noinit` — is byte-identical.

**The residual +112 B / −1 symbol is not this fix**, and per-object
`arm-zephyr-eabi-size` says so directly:

| object | base `text` | head `text` | `bss` | why |
|---|---:|---:|---|---|
| `self_channels.c.obj` | 1708 | **1708** | 1692 → **1692** | **identical** |
| `rx_tap.c.obj` | 215 | 223 (+8) | 132 → 196 (+64) | `struct radiant_hr_adapter` grew |
| `radiant_rules.c.obj` | 751 | 835 (+84) | 640 → 1088 (+448) | the file was rewritten |
| `radiant_hr_adapter.c.obj` | 204 | 212 (+8) | 0 → 0 | the running-total fix |
| `mqtt_sink.c.obj` | 3192 | 3208 (+16) | 3350 → 3350 | an 18-line diff |

Everything else in `app.dir` is byte-identical on all three columns. 116 B of
object growth against 112 B in the image is the linker's alignment, and
448 + 64 = 512 accounts for the RAM delta exactly. All three causes are in files
outside the gated CMake list: `radiant_hr_adapter` publishing a running total for
`RADIANT_HR_FIELD_BEAT_COUNT` instead of a per-message delta needed a
`uint64_t acc_beats`, taking the struct from 16 B to 24 B and `rx_tap.c`'s
`hr_adapters[RADIANT_BINDING_MAX]` array from 0x80 to 0xC0 (the +4 B in each of
`ant_bridge_channel_bind()` and `ant_dongle_rx_tap()` is the index scaling
changing from a shift by 16 to a multiply by 24); and `radiant_rules.c`'s rewrite
dropped its static helper `dwell_update`, which is the `−1`. **Byte-identity is
therefore reachable for the gated work and was reached**; 0.036 % of flash and
0.20 % of RAM remain, fully attributed, none of it changing what the radio does.

---

## The compiled-sources inventory before the gate

Lines 911-915 of `docs/matter-bringup.md` at a6f18c68.

| Arm | `CONFIG_RADIANT_BRIDGE` | objects, base | objects, head | new sources compiled |
|---|---|---:|---:|---|
| `med` | n | 678 | 678 | **none** |
| `coex` | n | 280 | 280 | **none** |
| `bridge` (before the fix) | y | 694 | **701** | all seven |
