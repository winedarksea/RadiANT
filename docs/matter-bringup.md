# The Matter bridge: what it costs, what it needs, and what runs where

Reference for the `matter.conf` arm of `apps/dongle_thread` — the CHIP stack,
Nordic's vendored bridge core, and the ANT-to-Matter glue — on
`nrf54l15dk/nrf54l15/cpuapp` and `nrf52840dk/nrf52840`.
`docs/evidence/matter-flash-spike.md` is the predecessor: it built NCS's Matter
*template* with radiant appended as a module. This is the other direction —
this repository's own application with CHIP turned on inside it, which is the
shipping arrangement.

Checked by: nothing — treat as narrative.

The build measurements below come from linker figures, `.map` attributions,
`nm` read-back and generated `.config` files. What has run on hardware is in
§11; the onboarding steps for a user are in
[`apps/dongle_thread/README.md`](../apps/dongle_thread/README.md#matter-onboarding-on-the-nrf54l15-dk).

---

## 1. The arm

| File | What it is |
|---|---|
| `apps/dongle_thread/matter.conf` | the opt-in image fragment, layered on `thread.conf` |
| `apps/dongle_thread/matter_sysbuild.conf` | `SB_CONFIG_MATTER=y` and the tier-1 opt-outs, passed by name |
| `apps/dongle_thread/Kconfig` | `CONFIG_ANT_DONGLE_MATTER`, plus connectedhomeip's `Kconfig.features` / `Kconfig.defaults` and NCS's `samples/matter/common/src/Kconfig`, sourced inside `if CHIP` |

There is deliberately **no `apps/dongle_thread/sysbuild.conf`** — it would apply
to all the existing coexistence arms, whose section 7.4 baselines have to stay
comparable. `matter_sysbuild.conf` is named on the command line instead.

```powershell
. .\scripts\env.ps1 -NcsVersion v3.4.3
$ErrorActionPreference = 'Continue'   # AFTER env.ps1, never before
Push-Location C:\ncs\v3.4.3

west -z C:\ncs\v3.4.3\zephyr build -s <repo>\apps\dongle_thread `
     -d <repo>\build\m_ram -b nrf54l15dk/nrf54l15/cpuapp -p always -- `
     "-DANT_RADIO=core" "-DRADIANT_BACKEND=nrf" `
     "-DEXTRA_CONF_FILE=thread.conf;matter.conf" `
     "-DSB_EXTRA_CONF_FILE=matter_sysbuild.conf" > $log 2>&1
```

This is the recipe `.github/workflows/release.yml`'s "dongle_thread: Matter
(CHIP + bridge core)" row uses. For the nRF52840, swap
`-b nrf52840dk/nrf52840`; nothing else changes.

**Four mechanics that cost bench time:**

- **Quote every `-D` argument.** PowerShell 5.1 splits
  `-DSB_EXTRA_CONF_FILE=matter_sysbuild.conf` into two arguments at the dot, and
  CMake receives `-DSB_EXTRA_CONF_FILE=matter_sysbuild` plus a stray `.conf` —
  failing with `File not found: .../matter_sysbuild`, a message naming a file
  nobody wrote. `-DEXTRA_CONF_FILE=` survives unquoted only because the semicolon
  already forces quoting.
- **Redirect west to a log file and judge on `$LASTEXITCODE`.** PowerShell 5.1
  wraps a native command's stderr in ErrorRecords and west writes ordinary
  progress there; with `Stop` in force the first progress line aborts the run and
  reads exactly like a broken toolchain. `scripts/build_p4.ps1` says the same at
  length.
- **`-d` cannot be a deep path on this machine.** A build directory under
  `AppData\Local\Temp\...` overruns `MAX_PATH` twice over:
  first as `ninja: error: mkdir(...): No such file or directory` inside
  `cracen_psa_driver`, then — for the Matter arm specifically, which survives
  that — as `fatal error: .../CHIPConfig.h: Invalid argument` out of
  connectedhomeip's GN sub-build, whose include paths are long relative chains
  computed from the build directory's depth. Neither message names path length.
- **Read `.config` from `build/<dir>/dongle_thread/zephyr/.config`, never from
  the build log.** `nrf/sysbuild/CMakeLists.txt`'s Matter block writes
  `CONFIG_CHIP` into the image from `SB_CONFIG_MATTER` *after* the application's
  own fragments have been read, so an unset `SB_CONFIG_MATTER` does not conflict
  with `CONFIG_CHIP=y` — it silently overrides it (trap 1).

---

## 2. Flash and RAM

### 2.1 What each layer costs on `nrf54l15dk/nrf54l15/cpuapp`

No MCUboot (`SB_CONFIG_BOOTLOADER_MCUBOOT=n`), so FLASH is the whole
`slot0_partition` (1524 KB) and RAM is 256 KB = 262 144 B. The current Matter
image links at **859 232 B flash and 250 820 B RAM, 11 324 B of RAM free**
(§2.7). The non-Matter control arm, `thread.conf;bridge.conf`, is about
310 KB flash and 187 KB RAM. The stage-by-stage build record is in
[evidence/matter/build-history.md](evidence/matter/build-history.md#the-progression-on-nrf54l15dk).

**Neither big step costs what it looks like.**

- **Turning `CONFIG_CHIP=y` on with no Matter code costs about 114 KB flash and
  33 KB RAM, and none of it is CHIP.** `--gc-sections` discards essentially all
  of `libCHIP.a` at that stage (zero `chip::` symbols). The cost is CHIP's
  **Kconfig-driven dependencies**: the SoftDevice Controller and the whole BLE
  host, PSA/CRACEN crypto, the NFC onboarding stack, the ZMS lookup cache,
  Zephyr sockets and `eventfd`, and the enlarged net buffer counts.
- **Vendoring the bridge core costs about 284 KB flash and 73 KB RAM, and it is
  not the bridge core** either. It is dominated by `source_common.cmake`, which
  compiles `matter_init.cpp` and `board.cpp` unconditionally; both define
  *statically initialised objects* —
  `Nrf::Matter::InitData::sDeviceInfoProviderDefault`,
  `sOperationalKeystoreDefault`, `Nrf::Board::sInstance`. Static objects with
  vtables are roots `--gc-sections` cannot discard, each dragging a chain of
  CHIP behind it (3 696 `chip::` symbols where there had been zero). The second
  contributor is `libmatter-data-model.a`, which exists once something calls
  `ncs_configure_data_model()`.

`libradiant.a` is byte-identical with and without CHIP (26 921 / 140 / 9 684
text / data / bss at the measured stages), which is the check that nothing in
the Matter arm leaks into the module.

### 2.2 nRF5340 DK — CHIP only, no radiant backend (see §8.3)

Two images, because sysbuild builds `ipc_radio` for the network core.

| Image | FLASH | of | % | RAM | of | % |
|---|---:|---:|---:|---:|---:|---:|
| `dongle_thread` (cpuapp) | 333 416 B | 1 MB | 31.80 % | 177 528 B | 448 KB | 38.70 % |
| `ipc_radio` (cpunet) | 189 876 B | 256 KB | 72.43 % | 54 064 B | 64 KB | 82.50 % |

### 2.3 nRF52840 — the cheaper part on both axes

Same source tree, same `-D` flags, against an nRF54L15 control, NCS v3.4.0,
linker `Memory region / Used Size` (the figure the region check enforces, not
`size` on the ELF), at the commit recorded in §2.7. **Both parts have exactly
256 KB of RAM**, so every RAM caveat here applies to both.

| | FLASH | region | % | RAM | region | % | RAM free |
|---|---:|---:|---:|---:|---:|---:|---:|
| **`nrf52840dk/nrf52840`** | **851 720 B** | 1 MB | **81.23 %** | **242 244 B** | 256 KB | **92.41 %** | **19 900 B** |
| `nrf54l15dk/nrf54l15/cpuapp` | 859 232 B | 1524 KB | 55.06 % | 250 820 B | 256 KB | 95.68 % | 11 324 B |
| Δ (nRF52840 − nRF54L15) | **−7 512 B** | | | **−8 576 B** | | | **+8 576 B** |

The flash and RAM breakdowns further down are from an earlier build (797 684 B
flash, 233 816 B RAM on the nRF52840); the comparison they were taken against
is in [the build history](evidence/matter/build-history.md#nrf52840-the-early-comparison-table).
They are not re-measured on the current tree.

The nRF54L15 carries CRACEN/PSA driver material and an RRAM flash-sync path the
nRF52840 does not, and the nRF52840's SoftDevice Controller variant selected here
is the peripheral-only `s112` build (36 662 B of text). **Nobody should assume
the nRF54L15 is required on budget grounds.**

NCS v3.4.0 still supports Matter on this part, checked rather than assumed:
`nrf52840dk/nrf52840` is in `nrf/samples/matter/template/README.rst`'s board list
and in the `platform_allow` / `integration_platforms` lists of `light_bulb`,
`light_switch`, `temperature_sensor`, `contact_sensor`, `smoke_co_alarm` and
`window_covering`; seven samples carry a `boards/nrf52840dk_nrf52840.overlay`;
`nrf/dts/samples/matter/nrf52840_partitions.dtsi` exists and is current. No Matter
Kconfig in `chip-module/` gates on the SoC series in a way that excludes nRF52 —
the only SoC-conditional line in that tree is a stack-size default (§8.2).

Two files make the board target work:
`apps/dongle_thread/boards/nrf52840dk_nrf52840.overlay` (the `radiant,radio-timer`
chosen node on `timer4` — TIMER0/1/2 have only four CC channels and the backend
prefers five, and TIMER0 is MPSL's on this family anyway; the `ant-uart` alias on
`uart1`; four unused peripherals off) and
`apps/dongle_thread/boards/nrf52840dk_nrf52840.conf` (UART transport, console and
log on the J-Link VCOM instead of RTT). **`radiant/Kconfig` needed no change** —
its nrf arm already reads
`depends on SOC_COMPATIBLE_NRF52X || SOC_COMPATIBLE_NRF54LX`.

**Where the flash goes** — `text` only, from `zephyr.map`. The parse totals
711 988 B against the section's 711 996 B: 8 bytes, **99.999 %**. (`rodata`,
77 540 B, is excluded; the same parser over-counts it.)

| Archive | text | note |
|---|---:|---|
| `libCHIP.a` | **213 770** | 30.0 % of all text |
| `libopenthread-mtd.a` | 85 426 | |
| `libmatter-data-model.a` | 79 550 | the ZAP output + ember |
| `libsoftdevice_controller_peripheral.a` | 36 662 | one object, `s112` |
| `libapp.a` | 31 730 | `apps/common` + this app's `src/` + NCS sample-common |
| `libsubsys__bluetooth__host.a` | 27 674 | commissioning BLE |
| `libnrf-802154-driver.a` | 26 320 | |
| `libsubsys__net__ip.a` | 24 306 | present because of the sockets finding, §4.3 |
| **`libradiant.a`** | **22 808** | **3.2 % of text. RadiANT is not the problem.** |
| `libzephyr.a` | 22 158 | |
| `libkernel.a` | 17 862 | |
| `liboberon_3.0.19.a` | 17 440 | |
| `libmpsl.a` | 16 096 | |
| `libpsa_core.a` | 13 892 | |
| everything else | ~76 000 | ~20 archives, none over 8 KB |

Largest single objects: the SDC blob (36 662), the MPSL blob (16 096),
`GroupDataProviderImpl.cpp` (15 840), `CASESession.cpp` (15 060), `mle.cpp`
(11 726), `psa_crypto.c` (10 768).

**Where the RAM goes** — `bss` + `noinit` + `datas` + `device_states` +
`k_heap_area`; **231 638 B of 233 816 B attributed, 99.1 %.** Byte for byte the
same shape as the nRF54L15 table in §2.5, which cross-checks both.

| Archive | RAM | | Top symbols | bytes |
|---|---:|---|---|---:|
| `libCHIP.a` | 60 684 | | `chip::System::PacketBuffer::sBufferPool` | 19 500 |
| `libapp.a` | 38 610 | | `chip::Server::sServer` | 13 840 |
| `libmatter-data-model.a` | 23 038 | | `ot::gInstanceRaw` | 11 736 |
| `libkernel.a` | 18 906 | | `chip::app::sInteractionModelEngine` | 10 096 |
| `libsubsys__net__ip.a` | 12 544 | | `sHeapMemory` (CHIP malloc arena) | 10 240 |
| `libopenthread-mtd.a` | 11 742 | | `kheap__system_heap` | 8 276 |
| `libsubsys__bluetooth__host.a` | 10 853 | | `sChipThreadStack` | 8 256 |
| **`libradiant.a`** | **9 747** | | `mbedtls_heap` | 8 192 |
| `libmbedtls_zephyr.a` | 8 192 | | `api_xfer` (ours) | 6 144 |
| `libzephyr.a` | 8 057 | | `ot_stack_area` | 4 160 |

### 2.4 `CONFIG_HEAP_MEM_POOL_SIZE`: 24 584 bytes for a heap with no caller

Two lines in `matter.conf` took the vendored-core image from 96.57 % of RAM to
87.18 % — **8 988 B free → 33 612 B free.** Each step is a separate incremental
build and each figure is the linker's own `RAM: ... B  256 KB  ...%` line.

| Step | Line | RAM | Δ | FLASH | Δ |
|---|---|---:|---:|---:|---:|
| baseline | - | 253 156 | - | 681 400 | - |
| 1 | `CONFIG_CHIP_NFC_ONBOARDING_PAYLOAD=n` | 253 116 | **−40** | 680 256 | **−1 144** |
| 2 | `CONFIG_HEAP_MEM_POOL_SIZE=8192` | **228 532** | **−24 584** | 680 256 | 0 |
| | **total** | **228 532** | **−24 624** | **680 256** | **−1 144** |
| 3 (2026-12-09, full Matter plane) | `CONFIG_HEAP_MEM_POOL_SIZE=0` | 260 084 → **251 780** | **−8 304** | 859 640 → 859 568 | −72 |
| 4 (same day) | `radiant_crc_repair()` call compiled out without `CONFIG_RADIANT_CRC_REPAIR` | **250 820** | **−960** | 859 232 | −336 |

Steps 3 and 4 were measured on the current image, not the vendored-core stage
above, so their baseline is that day's release-config build. Step 4 is not a
`matter.conf` line: the call alone kept the 960 B syndrome table linked in
every image that never turns repair on.

**Step 2 is the finding.** `thread.conf` sets `CONFIG_HEAP_MEM_POOL_SIZE=32768`
and calls it "the heap OpenThread wants". On the Matter arm that is not what it
is:

```
zephyr/modules/openthread/platform/memory.c:13-15
    void *otPlatCAlloc(size_t aNum, size_t aSize) { return calloc(aNum, aSize); }
```

OpenThread allocates through **libc**, and
`CONFIG_CHIP_MALLOC_SYS_HEAP_OVERRIDE=y` redirects libc `malloc`/`calloc`
globally into CHIP's own 10 KB `sys_heap` (`__wrap_malloc` is at `0x00037ca4`).
So OpenThread's dynamic allocation comes out of `CHIP_MALLOC_SYS_HEAP_SIZE`, and
`HEAP_MEM_POOL_SIZE` — a different heap with a different API — does not serve it.
**Trap 10 covers OpenThread as well: not only `apps/common` and the ANT stack
share CHIP's 10 KB, OpenThread does too.** `thread.conf`'s own comment
is therefore inaccurate on any arm that overrides libc `malloc`, and at best
unproven on the others.

What *can* reach `_system_heap` was checked, not assumed. Disassembling the ELF,
the object at `0x200013c0` is referenced from exactly four places:

```
statics_init                  init_mem_slab_obj_core_list
k_thread_system_pool_assign   z_thread_alloc_helper
```

`z_thread_alloc_helper`'s only caller is `z_thread_malloc`, whose only caller is
`queue_insert`'s alloc path — `k_queue_alloc_append`/`_prepend`. And `nm` on the
final ELF finds **none** of `k_malloc`, `k_calloc`, `k_realloc`, `k_heap_alloc`,
`k_queue_alloc_append`, `k_object_alloc` or `k_thread_stack_alloc`. The only
archive the linker pulled in *because of* a heap reference is `net_buf`'s
`buf.c` (`k_heap_alloc`), and `CONFIG_NET_BUF_FIXED_DATA_SIZE=y` means its pools
are static. Zephyr's own required-minimum machinery agrees: **no subsystem in
this build declares a `CONFIG_HEAP_MEM_POOL_ADD_SIZE_*` symbol at all**, so the
computed requirement is zero.

**Step 3 took it to 0, which is safer than any margin.** In Zephyr v3.4.0,
`kernel/mempool.c` compiles `k_malloc`, `k_calloc`, `k_realloc`,
`k_aligned_alloc`, `k_thread_system_pool_assign` and `_system_heap` only when
`K_HEAP_MEM_POOL_SIZE > 0`, so a future caller fails **at link time** instead of
getting a runtime NULL from a pool sized by guesswork. `k_free` stays defined and
is safe on NULL; `lib/net_buf/buf.c`'s heap pools compile out too. The 8192
"margin" needed a hand-run `nm` check after every merge; the linker now does it
on every build. Kconfig fallout: mcumgr `img_mgmt` and `settings_mgmt`,
`FILE_SYSTEM`, FatFs and Zephyr CoAP all `depends on HEAP_MEM_POOL_SIZE > 0` and
would silently vanish if enabled on this arm. Any change that wants them
(BT-SMP DFU, for example) must restate a measured heap. The line is **restated in `matter.conf` rather
than edited in `thread.conf`**, so the non-Matter arms keep the images their
section 7.4 numbers were taken on.

**Step 1, NFC, is 40 bytes today** and is kept for a forward reason:
`--gc-sections` has already discarded the whole `nfc_t2t` / NDEF chain because
nothing calls `NFCOnboardingPayloadManagerImpl` until `main()` exists. Once
`main()` reaches `Server::Init()`, NCS's `matter_event_handler.cpp` (compiled
unconditionally by `source_common.cmake`) calls `ShareQRCodeOverNFC()` and
`libnfc_t2t.a`'s buffers plus the NFCT driver become reachable. This line means
they never arrive. The symbol's own `default n` in `chip-module/Kconfig` is
overridden by `chip-module/Kconfig.defaults:232`'s `default y` — reading only the
first file would tell you it was already off.

### 2.5 Where the nRF54L15's RAM goes, by symbol

Measured at the vendored-core stage (253 156 B). The `.map` attributes 249 628 B
(98.6 %) to a named object. `noinit` is where Zephyr puts thread stacks and the
kernel heap; `bss` and `datas` are the rest.

| # | Bytes | % of RAM | Symbol | Sect | Object | Sized by |
|---:|---:|---:|---|---|---|---|
| 1 | **32 860** | 12.54 % | `kheap_buf__system_heap` | noinit | `libkernel.a(mempool.c)` | `CONFIG_HEAP_MEM_POOL_SIZE` = 32768 |
| 2 | **19 500** | 7.44 % | `chip::System::PacketBuffer::sBufferPool` | bss | `libCHIP.a(SystemPacketBuffer)` | `CONFIG_CHIP_SYSTEM_PACKETBUFFER_POOL_SIZE` = 15 × 1300 B |
| 3 | **15 304** | 5.84 % | `chip::Server::sServer` | bss | `libmatter-data-model.a(Server.cpp)` | `CHIP_MAX_FABRICS`, `CHIP_MAX_ACTIVE_CASE_CLIENTS`, `CHIP_MAX_ACTIVE_DEVICES` |
| 4 | **11 736** | 4.48 % | `ot::gInstanceRaw` | bss | `libopenthread-mtd.a(instance.cpp)` | OpenThread message/child/router tables |
| 5 | **10 240** | 3.91 % | `sHeapMemory` (CHIP's malloc arena) | bss | `libCHIP.a(SysHeapMalloc)` | `CONFIG_CHIP_MALLOC_SYS_HEAP_SIZE` — **trap 10** |
| 6 | **10 096** | 3.85 % | `chip::app::sInteractionModelEngine` | bss | `libCHIP.a(InteractionModelEngine)` | `CHIP_IM_MAX_NUM_*` — **not Kconfig-exposed** |
| 7 | **9 216** | 3.52 % | CHIP event-loop thread stack | noinit | `libCHIP.a(PlatformManagerImpl)` | `CONFIG_CHIP_TASK_STACK_SIZE` (9216 because CRACEN) |
| 8 | **8 192** | 3.13 % | `mbedtls_heap` | bss | `libmbedtls_zephyr.a` | `CONFIG_MBEDTLS_HEAP_SIZE` |
| 9 | **6 144** | 2.34 % | OpenThread thread stack | noinit | `libopenthread_utils.a(openthread.c)` | `CONFIG_OPENTHREAD_THREAD_STACK_SIZE` |
| 10 | **6 144** | 2.34 % | `api_xfer` | bss | `libapp.a(radiant_ant.c)` | ours — the ANT host transfer buffers |
| 11 | 4 192 | 1.60 % | `default_settings_zms` | bss | `libzephyr.a(settings_zms.c)` | ZMS lookup cache |
| 12 | 4 096 | 1.56 % | main thread stack | noinit | `libkernel.a(init.c)` | `CONFIG_MAIN_STACK_SIZE` (thread.conf) |
| 13 | 4 096 | 1.56 % | ISR stack | noinit | `libkernel.a(init.c)` | `CONFIG_ISR_STACK_SIZE` |
| 14 | 4 048 | 1.54 % | `buf32` (log message buffer) | bss | `libzephyr.a(log_core.c)` | `CONFIG_LOG_BUFFER_SIZE` |
| 15 | 3 896 | 1.49 % | `ThreadStackManagerImpl::sInstance` | bss | `libCHIP.a` | CHIP's OT glue |
| 16 | 3 840 | 1.46 % | BT ACL RX pool | noinit | `bluetooth/host(buf.c)` | `BT_BUF_ACL_RX_SIZE` 251 × `(BT_MAX_CONN+1+BT_BUF_ACL_RX_COUNT_EXTRA)` |
| 17 | 3 840 | 1.46 % | `api_ch` | bss | `libapp.a(radiant_ant.c)` | ours |
| 18 | 3 144 | 1.20 % | `g` | bss | `libradiant.a(radiant_event.c)` | ours |
| 19 | 2 848 | 1.09 % | `PlatformManagerImpl::sInstance` | bss | `libCHIP.a` | CHIP |
| 20 | 2 828 | 1.08 % | `sdc_mempool` | bss | `bluetooth/controller(hci_driver.c)` | SoftDevice Controller |
| 21 | 2 820 | 1.08 % | `global_data` | bss | `libpsa_core.a(slot_management)` | PSA key slots |
| 22 | 2 580 | 0.98 % | `m_nrf_802154_rx_buffers` | bss | `libnrf-802154-driver.a` | 802.15.4 |
| 23 | 2 304 | 0.88 % | ANT host thread stack | noinit | `libapp.a(radiant_ant.c)` | ours |
| 24 | 2 264 | 0.86 % | `s` | bss | `libradiant.a(radiant_sched.c)` | ours |
| 25 | 2 112 | 0.81 % | UART transport stack | noinit | `libapp.a(ant_uart_transport.c)` | ours |
| 26 | 2 080 | 0.79 % | `gGroupPeerTable` | bss | `libCHIP.a(SessionManager)` | `CHIP_MAX_FABRICS` |
| 27 | 2 048 | 0.78 % | `channels` | bss | `libradiant.a(radiant_channel.c)` | ours |
| 28 | 2 048 ×6 | 4.69 % | net_tc / net_pkt ×2 / log_core / mpsl_init / bridge_pump / ant_serial_bridge stacks | noinit | various | per-subsystem thread stacks |

By archive: `libCHIP.a` 61 363 · `libkernel.a` 43 234 (32 860 of it line 1) ·
`libapp.a` 30 253 · `libmatter-data-model.a` 20 428 (15 304 of it `sServer`) ·
`net/ip` 12 504 · `libopenthread-mtd.a` 11 742 · `libzephyr.a` 10 649 ·
`bluetooth/host` 9 822 · **`libradiant.a` 9 768 — 3.7 % of the image** ·
`libmbedtls_zephyr.a` 8 192 · `libopenthread_utils.a` 6 340 ·
`libnrf-802154-driver.a` 5 922 · everything else ~19 400 across 20 archives, none
over 3.2 KB.

**Read line 1 and line 5 together.** The image carries two general-purpose heaps
of 32 KB and 10 KB plus an 8 KB mbedTLS heap — 51 KB, 20 % of the part — and the
32 KB one has no caller.

**Method.** `ram_report` cannot answer this on its own: it groups by **source
path**, so 42 484 B land in `(hidden)` and 36 950 B in `(no paths)` — 79 434 B,
31 % of the image, in two buckets with no owner, and every CHIP static that
matters is in them. Use the `.map`. Note also that `west build -t
dongle_thread:ram_report` does not work, nor does pointing `-d` at the
application sub-directory: west resolves the domain back to the top-level build
directory either way and ninja reports `unknown target`. Run
`ninja -C <build>\dongle_thread ram_report` directly.

### 2.6 Levers measured and deliberately not taken

Both were measured in a probe build and are not applied, so they can be taken
later with bench evidence rather than under pressure.

| Lever | From → to | Measured saving | Why not taken |
|---|---|---:|---|
| `CONFIG_CHIP_SYSTEM_PACKETBUFFER_POOL_SIZE` | 15 → 8 | **9 100 B** (`sBufferPool` 19 500 → 10 400; 1 300 B/buffer, exactly) | CHIP's only message buffer supply, shared by BTP commissioning and every Thread exchange. Exhaustion is a dropped message, not a crash — a runtime failure a `.config` read-back cannot see, on the one code path that allocates hardest. 15 is what Nordic ships and tests in every Matter sample including `matter_bridge`. |
| `CONFIG_CHIP_MAX_ACTIVE_CASE_CLIENTS` / `_MAX_ACTIVE_DEVICES` | 5 → 2 | **3 408 B** (`sServer` 15 304 → 11 896) | Both default to `CHIP_MAX_FABRICS` *because* `CHIP_PERSISTENT_SUBSCRIPTIONS=y`: they size the outgoing-CASE pools that resume subscriptions after a reboot. At 2, a device joined to 5 fabrics cannot resume all of them — a correctness regression against documented Matter behaviour, for 1.3 % of the part. |

Not touched and not measured:

| Symbol (current value) | Worth | Reason it stays |
|---|---|---|
| `CONFIG_CHIP_MALLOC_SYS_HEAP_SIZE` (10 240 B) | — | Trap 10, and §2.4 made it *more* load-bearing. If anything it goes **up**, and that is a measurement (`CONFIG_SYS_HEAP_RUNTIME_STATS` + a bench run). |
| `CONFIG_CHIP_MAX_FABRICS=5` | `sServer` + `gGroupPeerTable`, and eases §4.4 | 5 is the Matter specification's minimum for a commissionable device. |
| `CONFIG_CHIP_TASK_STACK_SIZE` (9 216 B) and every thread stack | up to ~4 KB across CHIP/OpenThread/BT | Needs a real high-water mark (`CONFIG_INIT_STACKS` + `kernel stacks` on a bench run). |
| `CONFIG_MBEDTLS_HEAP_SIZE` (8 192 B) | — | Serves OpenThread's DTLS: a runtime number with no static bound. |
| `CONFIG_BT_BUF_ACL_RX_COUNT_EXTRA` (3 840 B pool) | ~1.3 KB at `EXTRA=2` | Nordic sizes it `6 - (BT_MAX_CONN + 1)` (`Kconfig.defaults:198`); it changes HCI flow-control credits on the one link commissioning runs over. |
| `CONFIG_ZVFS_OPEN_MAX=30` (1 440 B `fdtable`) | ~670 B at 16 | CHIP's `Kconfig.defaults:48` sets it; declared `ZVFS_OPEN_ADD_SIZE_*` contributions total 8. Socket exhaustion only appears under load. |
| `CONFIG_LOG_BUFFER_SIZE` (4 048 B), `CONFIG_MAIN_STACK_SIZE`, `CONFIG_NET_*_STACK_SIZE`, the 802.15.4 and net_pkt pools, `CONFIG_MPSL_TIMESLOT_SESSION_COUNT=3` (96 B) | — | All either `thread.conf`'s or the board's, and inside what the P3/P4 coexistence arms measure. |

`source_common.cmake`'s statics are not a lever either: `board.cpp` costs
376 B of bss and 68 B of text, and `matter_init.cpp` 528 B. The 61 KB of
`libCHIP.a` RAM is CHIP's singletons retained through the reference graph two
small `.data` statics root. **The root is 24 bytes and the tree is 61 KB**,
which is why "delete the roots" is not a strategy and "size the singletons" is.
The symbol listing is in
[evidence/matter/build-history.md](evidence/matter/build-history.md#levers-the-surviving-nrf-symbols).

### 2.7 Endpoint 2 is the ANT+ Discovery switch

Endpoint 2 is the ANT+ Discovery switch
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
clusters and the On/Off Lighting attributes and commands that upstream's
placeholder (an On/Off Light, `0x0100`) carried.
`CONFIG_ANT_DONGLE_MATTER_DISCOVERY_SWITCH=n` disables the endpoint at boot
instead (`src/matter/README.md`, patched files).

The dynamic endpoints need no ZAP template on a fixed endpoint: every
dynamic-endpoint attribute is external storage served by the device class, and
cluster ids come from CHIP's complete `Clusters.h`, not from the ZAP.

**`Binding` is the endpoint's sixth server.** It is the only Binding server in
the data model, and NCS's `binding_handler.cpp` (which
`BridgeManager::Init()` calls) links against the Binding cluster's
`Manager` and `Table`: without it the image fails to link.

Read back from the regenerated `zap-generated/endpoint_config.h`:

```
GENERATED_ENDPOINT_TYPES  { ZAP_CLUSTER_INDEX(0), 14,  19 },   <- endpoint 0
                          { ZAP_CLUSTER_INDEX(14), 2,   0 },   <- endpoint 1, aggregator
                          { ZAP_CLUSTER_INDEX(16), 6,  87 }    <- endpoint 2, the switch
ATTRIBUTE_MAX_SIZE (106)             ZAP_FIXED_ENDPOINT_DATA_VERSION_COUNT 21
```

Endpoint 2's attribute data is 87 B, in 6 `DataVersion` slots (one per server
cluster). The switch costs less flash and RAM than the placeholder endpoint
upstream ships in its place
([record](evidence/matter/build-history.md#endpoint-2-before-and-after)).

**The current image**, NCS v3.4.0, the README recipe, linker
`Memory region / Used Size`, measured 2026-12-09 after the kernel heap went to
0 and the CRC-repair call site was compiled out (§2.4; the 12-02 `d3edf322`
figures are in the build history):

| Board | FLASH | RAM | RAM free |
|---|---:|---:|---:|
| `nrf54l15dk/nrf54l15/cpuapp` | 859 232 B | 250 820 B | 11 324 B |
| `nrf52840dk/nrf52840` | 851 720 B | 242 244 B | 19 900 B |

§2.3 and §9 use these figures. Still **do not add `OccupancySensing` to the ZAP**
(trap 19): its server's init callback runs on every dynamic endpoint and writes
back into the application's external-storage callback.

### 2.8 Seeed XIAO nRF54LM20A: the release row with MCUboot and OTA

The `matter_xiao` row of `build_all.ps1` (2026-12-12, e9984d0b) is the first
Matter image with MCUboot, OTA and generated factory data. It is the release row
plus `rgb_pwm.conf`, built with `HEAP_MEM_POOL_SIZE=0` and signed with ed25519.
The secondary slot is on the XIAO's SPI NOR. Linker `Memory region / Used Size`,
NCS v3.4.0:

| image | FLASH | region | % | RAM | region | % |
|---|---:|---:|---:|---:|---:|---:|
| app (`dongle_thread`) | 909 376 B | 1 949 552 B | 46.65 % | 257 028 B | 511 KB | 49.12 % |
| MCUboot | 39 972 B | 52 KB | 75.07 % | 26 048 B | 511 KB | 4.98 % |

- **RAM is no longer the wall on this part.** About 255 KB of the app's 511 KB
  is free.
- **The RGB LED costs little:** the same row without `rgb_pwm.conf` was
  906 132 B / 255 780 B.
- **The OTA image** (`matter.ota`, 909 693 B) carries version `1.3.0+0`. It
  comes from `apps/dongle_thread/VERSION`, which must equal the root `VERSION`
  (`tools/test_ci_actions.py`). Without that file every version field reads 0.
- **The larger bridge (6 self channels, 48 endpoints, `matter_lm20.conf`)
  builds, and is not in any row yet.** RAM 270 164 B / 511 KB (51.63 %),
  13 136 B more than the release row. FLASH 910 832 B (46.72 %). The plan
  asked for 8, and three compile-time limits stood in the way:
  - The self channels sit from channel 7 downward, below the RD link, so 6
    is the most. Moving them was not taken, since it changes every bridge's
    CAPABILITIES reply.
  - The sample bus ring was a fixed 32 entries, which allowed at most 3 self
    channels. It is now `CONFIG_RADIANT_BRIDGE_RING_CAP`, and the app raises
    it only above 3 channels (56 at 6).
  - The bridge's reserved-index mask was 32 bits; it is now 64.

  See TODO.md. The bench sitting is in
  [archive/benchmarks/2026-12-12-xiao-matter](../archive/benchmarks/2026-12-12-xiao-matter/README.md).

---

## 3. The vendored NCS files — a maintenance liability list

`apps/dongle_thread/src/matter/`, from NCS v3.4.0, toolchain bundle
`dcbdc366a1`. Its `README.md` is the provenance record; every upstream licence
header is untouched.

| Path | Source | Verbatim? |
|---|---|---|
| `core/bridge_manager.{h,cpp}` | `nrf/applications/matter_bridge/src/core/` | **yes** |
| `core/matter_bridged_device.{h,cpp}` | same | **yes** |
| `core/bridged_device_data_provider.{h,cpp}` | same | **yes** |
| `core/bridge_storage_manager.{h,cpp}` | same | **yes** |
| `core/util/bridge_util.h` | `src/core/util/` | **yes** |
| `default_zap/bridge.zap` | `src/default_zap/` | **yes** |
| `default_zap/bridge.matter` | same | **yes** |
| `default_zap/zap-generated/` (8 files) | `src/default_zap/zap-generated/` | **yes** |
| `Kconfig` | derived from `src/core/Kconfig` | no — BT menu removed |
| `chip_project_config.h` | ours | no |
| `bridge_core_asserts.cpp` | ours | no |
| `README.md` | ours | no |

**Non-obvious dependencies, each a link-time or configure-time failure if
forgotten:**

- **`core/util/bridge_util.h`** is a header-only device factory template with no
  `.cpp`, and it is `#include "bridge_util.h"` from `bridge_manager.h` — so
  `core/util/` has to be on the include path in its own right.
- **`nrf/samples/matter/common/src/binding/binding_handler.cpp`** is **referenced
  in place, not copied.** `BridgeManager::Init()` and `HandleCommand()` both need
  it, it is NCS's file rather than the bridge's, it is on the include path
  anyway, and upstream's own `CMakeLists.txt` does the same.
- **`CONFIG_CHIP_ENABLE_READ_CLIENT=y`** — `binding_handler.cpp` needs it.
- **`CONFIG_NCS_SAMPLE_MATTER_PERSISTENT_STORAGE=y`** — without it the vendored
  `bridge_storage_manager.cpp` compiles and fails to link.
- **`CONFIG_NCS_SAMPLE_MATTER_ZAP_FILE_PATH`** is the single line that decides
  which data model the image contains. Unset, `ncs_get_zap_parent_dir()` returns
  an empty parent and the build reaches for whatever
  `zap-generated/endpoint_config.h` the include path finds first.
- **`CONFIG_CHIP_PROJECT_CONFIG`** points at `src/matter/chip_project_config.h`.
- **`CONFIG_STD_CPP17=y`.** connectedhomeip's GN build passes `-std=gnu++17`;
  Zephyr's flags are appended after it and carry `-std=gnu++11` from the default
  arm of the `STD_CPP` choice, and the last `-std` wins. The failure is ~40 lines
  of `'underlying_type_t' in namespace 'std' does not name a template type` in
  `ErrorStr.cpp`, which reads like a broken toolchain. Every NCS Matter sample
  sets this in its own `prj.conf`; nothing sets it for you.
- **`CONFIG_CHIP_FACTORY_DATA_NONE=y`.**
  `SB_CONFIG_MATTER_FACTORY_DATA_GENERATE=n` only stops factory data being
  *generated*. Which provider the image *consumes* is a separate Kconfig choice
  defaulting to `CHIP_FACTORY_DATA_NRFCONNECT_BACKEND`, which
  `select CHIP_FACTORY_DATA`, which needs a `factory_data` devicetree partition.
  Without this line the build fails in `FactoryDataProvider.h:40-41` on
  `DT_N_NODELABEL_factory_data_partition_REG_IDX_0_VAL_SIZEU` — a devicetree
  error message for a Kconfig problem.
- **`CONFIG_EVENTFD=y`** — see §4.3.

**Left behind on purpose.** The entire BLE-central provider (`src/ble/` —
`ble_connectivity_manager.cpp`, `ble_bridged_device_factory.cpp`, both BLE data
providers and the eleven `BRIDGE_BT_*` Kconfig symbols), because that subsystem
bridges *BLE* sensors and this product bridges *ANT+*; it is not present to be
enabled, so `CONFIG_BRIDGED_DEVICE_BT` is ABSENT rather than `n`. Also
`src/simulated_providers/` (shell-driven fakes); `src/bridged_device_types/` (all
five upstream types); `app_task.cpp`, `main.cpp`, `bridge_shell.cpp` and
`zcl_callbacks.cpp` (`main()` is ours, and `zcl_callbacks.cpp` is entirely inside
`#ifdef CONFIG_BRIDGE_SMART_PLUG_SUPPORT`); and `src/onoff_plug_zap/`, because a
second data model nothing selects is a second thing to keep in sync (trap 13).
**Matter's commissioning BLE is untouched and still on** — `CONFIG_BT=y`, and
`bridge_storage_manager.h` still includes `<zephyr/bluetooth/addr.h>`.

**Licensing.** Ten vendored headers fail `scripts/check_license.py`'s
Apache-2.0 SPDX assertion: five `core/*.h` carry `LicenseRef-Nordic-5-Clause`,
and five `zap-generated/*.h` **are** Apache-2.0 but ZAP's templates emit the long
licence text with **no SPDX line**. Retagging somebody else's file to satisfy a
checker would be a false licence claim — the exact failure that script exists to
catch, pointed the other way — so all ten are on its `ALLOWLIST` by name, each
with the licence it actually carries. The exemption did not have to cover the
vendored `.cpp` files, because `SOURCE_SUFFIXES` contains `.c` and not `.cpp`;
that is a pre-existing gap, and widening the suffix set changes what the whole
tree is asserted about. `docs/third-party.md` carries the redistribution
obligation — the second `LicenseRef-Nordic-5-Clause` entry after
`radiant/coex154_ti/`.

**The ZAP directory is genuinely the one the build consumes**, proven two
independent ways rather than inferred from `BYPASS_IDL`:

1. The three committed `.cpp` files compile from this repository's path into the
   `matter-data-model` target — `callback-stub.cpp.obj`,
   `CodeDrivenInitShutdown.cpp.obj`, `IMClusterCommandHandler.cpp.obj` under
   `modules/connectedhomeip/CMakeFiles/matter-data-model.dir/<repo>/apps/dongle_thread/src/matter/default_zap/zap-generated/`.
2. CHIP's own `attribute-storage.cpp` does
   `#include <zap-generated/endpoint_config.h>`, and its compile line in
   `build.ninja` carries `-I.../src/matter/default_zap` and
   `-I.../src/matter/default_zap/zap-generated` **ahead of everything in
   `modules/lib/matter`**. There is no other `endpoint_config.h` it could resolve
   to.

Corroborating: the build compiles clusters only this ZAP asks for —
`bridged-device-basic-information-server.cpp` is in `matter-data-model` and is in
no NCS build that is not a bridge. `chip_zapgen` did not run, which is what
`BYPASS_IDL` is for, so the committed directory is the artefact rather than a
cache of one. The model itself, read back from `endpoint_config.h` rather than
from the `.zap`:

```
FIXED_ENDPOINT_ARRAY  { 0x0000, 0x0001, 0x0002 }
FIXED_DEVICE_TYPES    { 0x12, 1 }, { 0x16, 4 }, { 0x0E, 2 }, { 0x13, 3 }, { 0x010A, 3 }
FIXED_PARENT_ENDPOINTS { kInvalidEndpointId, kInvalidEndpointId, 1 }
```

Endpoint 0 = OTA Requestor + Root Node, **endpoint 1 = Aggregator (`0x000E`)**,
endpoint 2 = the ANT+ Discovery switch of §2.7 (Bridged Node + On/Off Plug-in
Unit, under the Aggregator). Dynamic endpoints start at 3 either way.

---

## 4. Kconfig read-back, and the traps in it

`ABSENT` means the symbol is not defined at all in that build's Kconfig tree — a
different and more informative answer than `n`.

| Symbol | nRF54L15 Matter arm | nRF52840 | nRF5340 cpuapp (CHIP-only) | control (`bridge.conf`) |
|---|---|---|---|---|
| `CONFIG_CHIP` | **y** | **y** | **y** | not set |
| `CONFIG_ANT_DONGLE_MATTER` | y | y | y | ABSENT (`depends on CHIP`) |
| `CONFIG_ANT_DONGLE_MATTER_MAP` | **y** | y | — | **not set** |
| `CONFIG_ANT_DONGLE_PROFILES_EXTRA` | **y** | — | — | **not set** |
| `CONFIG_BT` | **y** (never written by hand) | **y** | **y** | — |
| `CONFIG_MPSL` | y | y | ABSENT (cpunet only) | y |
| `CONFIG_MPSL_TIMESLOT_SESSION_COUNT` | **3** | **3** | 0 (invisible) | 2 |
| `CONFIG_RADIANT_BACKEND_NRF` | **y** | **y** | ABSENT | y |
| `CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL` | **y** | **y** | not set | y |
| `CONFIG_RADIANT_BACKEND_NULL` | not set | **not set** | y | not set |
| `CONFIG_SOC_COMPATIBLE_NRF52X` | — | **y** | — | — |
| `CONFIG_RADIANT_BRIDGE` | y | y | y | y |
| `CONFIG_STD_CPP17` / `CONFIG_EVENTFD` | y / y | — | y / y | — |
| `CONFIG_CHIP_USE_OPENTHREAD_ENDPOINT` | **ABSENT** | — | **ABSENT** | — |
| `CONFIG_PICOLIBC` | y | — | y | — |
| `CONFIG_CHIP_MALLOC_SYS_HEAP_OVERRIDE` / `_SIZE` | y / 10240 | — | y / 10240 | — |
| `CONFIG_HEAP_MEM_POOL_SIZE` | **0** | **0** | 32768 | — |
| `CONFIG_CHIP_NFC_ONBOARDING_PAYLOAD` | **not set** | — | y | — |
| `CONFIG_NFC_T2T_NRFXLIB` | not set | — | — | — |
| `CONFIG_CHIP_SYSTEM_PACKETBUFFER_POOL_SIZE` | 15 | — | — | — |
| `CONFIG_CHIP_MAX_FABRICS` / `_ACTIVE_CASE_CLIENTS` / `_ACTIVE_DEVICES` | 5 / 5 / 5 | — | — | — |
| `CONFIG_CHIP_PROJECT_CONFIG` | `"src/matter/chip_project_config.h"` | — | — | ABSENT |
| `CONFIG_NCS_SAMPLE_MATTER_ZAP_FILE_PATH` | `"${APPLICATION_CONFIG_DIR}/src/matter/default_zap/bridge.zap"` | — | — | ABSENT |
| `CONFIG_BRIDGE_MAX_DYNAMIC_ENDPOINTS_NUMBER` | **16** | — | — | ABSENT |
| `CONFIG_BRIDGE_MAX_BRIDGED_DEVICES_NUMBER` / `_PER_PROVIDER` | 16 / 2 | — | — | ABSENT |
| `CONFIG_BRIDGE_AGGREGATOR_ENDPOINT_ID` | **1** | — | — | ABSENT |
| `CONFIG_BRIDGE_MIGRATE_PRE_2_7_0` / `_VERSION_1` | **ABSENT** (menu not vendored; the store is checked, never converted: `src/matter/README.md`) | ABSENT | — | ABSENT |
| `CONFIG_BRIDGED_DEVICE_BT` | **ABSENT** (menu not vendored) | — | — | ABSENT |
| `CONFIG_NCS_SAMPLE_MATTER_PERSISTENT_STORAGE` | y | — | — | ABSENT |
| `CONFIG_CHIP_ENABLE_READ_CLIENT` | y | — | — | ABSENT |
| `CONFIG_CHIP_FACTORY_DATA_NONE` | y | — | — | ABSENT |
| `CONFIG_DK_LIBRARY` | **ABSENT** | — | — | ABSENT |
| `CONFIG_ANT_DONGLE_MATTER_HR_PASSENGER` | **not set** (default `n`; `docs/radiant-bridge.md` §8.3b) | — | — | ABSENT (inside `if CHIP`) |
| `CONFIG_RADIANT_BRIDGE_RULES_EQUIPMENT_CLEAR_S` | **30** (In Use clear delay) | — | — | same in the MQTT bridge arm |
| `CONFIG_RADIANT_BRIDGE_HR_MAX_PRIOR` / `_HR_REST_PRIOR` | **180 / 65** (zone prior, `docs/radiant-bridge.md` §6.2) | — | — | same in the MQTT bridge arm |
| `CONFIG_RADIANT_BRIDGE_HR_PROFILES` / `_HR_PRIOR_WEIGHT_S` | **8 / 1800** (§6.3–6.5; 0 slots = prior only) | — | — | same in the MQTT bridge arm |
| `CONFIG_ANT_DONGLE_BINDING_STORE` | y (bindings persisted under `radiant/bind/<n>`) | — | — | y |
| `CONFIG_CHIP_OTA_REQUESTOR` / `_FACTORY_DATA` / `BOOTLOADER_MCUBOOT` | not set | not set | not set | — |
| `CONFIG_FLASH_LOAD_OFFSET` / `_SIZE` | — | 0 / 0 (app owns the whole 1 MB) | — | — |
| settings backend | `SETTINGS_ZMS=y` (RRAM) | | `SETTINGS_NVS=y` | |

### 4.1 `CONFIG_BT=y` arrives by itself, and the backend survives it

Nothing in `matter.conf`, `thread.conf` or `prj.conf` says `CONFIG_BT=y`. It is
`connectedhomeip/config/nrfconnect/chip-module/Kconfig.defaults:152` —
`config BT / default y` inside `if CHIP`. That makes the `!BT` half of
`radiant/Kconfig:84` unmet, and only `RADIANT_BACKEND_NRF_GATE_MPSL=y` keeps the
backend off NULL. The read-back confirms `RADIANT_BACKEND_NRF=y` with
`RADIANT_BACKEND_NULL` not set on both the nRF54L15 and the nRF52840, so the
silent fallback this project has shipped three times did not happen (trap 3).

### 4.2 `radiant` survives `--gc-sections`

The flash spike's failure mode was a green Matter build whose entire radiant
archive was discarded (a 596-byte image). `nm` on the final ELFs rules it out.
nRF54L15, full Matter arm:

```
radiant_radio_init          KEPT     ant_matter_start             KEPT
radiant_sched_tick          KEPT     ant_matter_note_sample       KEPT
radiant_matter_row          KEPT     ant_matter_binding_changed   KEPT
radiant_matter_convert      KEPT     radiant_matter_sink          KEPT
radiant_matter_endpoint_for KEPT     radiant_matter_glue_sink     KEPT

chip:: symbols            3599       Nrf bridge-core symbols        71
```

nRF52840, plus **4 700 demangled `chip::` symbols** and the sink section placed
(`_radiant_sink_list_start` 0x000c2bb0, `_radiant_sink_list_end` 0x000c2bf0 —
four entries, 64 bytes):

```
00034fc4 T radiant_radio_init          000c2bb0 D radiant_liveness_sink
00032f94 T radiant_sched_tick          000c2bc0 D radiant_matter_glue_sink
0001297c T radiant_matter_row          000c2bd0 D radiant_matter_sink
00078388 T radiant_matter_convert      000c2be0 D radiant_rules_sink
000129dc T radiant_matter_endpoint_for
0001528c T ant_matter_start
```

**3 599 and 71 are the headline.** The CHIP-only stage measured zero `chip::`
symbols and the vendored-core stage zero `Nrf::Bridge*` symbols, and in both
cases the build was green. Only the full Matter arm's ELF has the Matter plane *reachable*
rather than merely linkable.

### 4.3 CHIP is on its Zephyr-sockets path here, not the one Nordic tests

`connectedhomeip/config/nrfconnect/chip-module/Kconfig:475-478`:

```
config CHIP_USE_OPENTHREAD_ENDPOINT
	bool "Use OpenThread TCP/UDP stack directly"
	default y
	depends on OPENTHREAD && !WIFI && !NETWORKING
```

`thread.conf` sets `CONFIG_NETWORKING=y` and has to: `mqtt_sink.c` needs
Zephyr sockets on top of OpenThread. So `!NETWORKING` is unmet,
`CHIP_USE_OPENTHREAD_ENDPOINT` is **ABSENT**, and
`chip_system_config_use_sockets = true` appears in the generated `args.gn`.
**Every NCS Matter sample builds the other way** — no Zephyr IP stack at all,
CHIP talking to OpenThread's own UDP directly.

The immediate consequence is `CONFIG_EVENTFD=y`: `SystemConfig.h:819-824` only
reaches for `<zephyr/posix/sys/eventfd.h>` when `CONFIG_EVENTFD` is defined and
reaches for a nonexistent bare `<sys/eventfd.h>` otherwise, so
`src/system/WakeEvent.cpp:44` fails to compile without it. The larger consequence
is that this arm carries a whole Zephyr IP stack CHIP does not need (12 504 B of
RAM, 24 306 B of text) and its UDP path through `UDPEndPointImplSockets` is a
different code path from the samples'. Layering `matter.conf` on `thread.conf` is
what produces this, and it is right while this arm has to stay comparable to the
coexistence arms — but it should be decided again, explicitly, when it stops
having to.

### 4.4 Storage partitions, from the generated `zephyr.dts`

nRF54L15 DK: `storage_partition` at `0x174000 + 0x9000` = **36 KB** (ZMS).
nRF5340 DK cpuapp: `0x0f8000 + 0x8000` = **32 KB** (NVS). Neither board has a
`factory_data` partition at all. Fabrics + ACLs + the OT dataset + radiant's
settings in 32 KB is a partition-layout job that is entirely ahead, and
`CONFIG_CHIP_MAX_FABRICS` is the symbol that couples RAM to it.

### 4.5 `CONFIG_NCS_SAMPLE_MATTER_LEDS=n` is a no-op, twice over

`NCS_SAMPLE_MATTER_LEDS depends on DK_LIBRARY` and this arm does not enable
`DK_LIBRARY`, so the symbol is invisible; and `board.cpp` is compiled for real
with *both* of its LED guards false, so the collision the line was written to
prevent (NCS's `board.cpp` driving DK LEDs 0-3 against
`apps/common/ant_heartbeat_led.c`'s `led0`) cannot occur. The line stays as a
record of the decision; it is not what prevents the collision. A second owner of
`led0` would show up as a flash pattern that does not match
`CONFIG_ANT_DONGLE_HEARTBEAT_LED_ON_MS`/`_OFF_MS`, rather than as nothing.

### 4.6 CHIP's Kconfig zeroes radiant's own log level

`chip-module/Kconfig.defaults` supplies a `LOG_DEFAULT_LEVEL` of 1 that lands
ahead of radiant's, and `CONFIG_RADIANT_LOG_LEVEL` follows the global default,
so without a pin every `LOG_MODULE_REGISTER(..., CONFIG_RADIANT_LOG_LEVEL)` in
`radiant/` is errors-only on this arm, `LOG_WRN` included. `matter.conf` pins
`CONFIG_RADIANT_LOG_LEVEL_WRN=y`. `RADIANT_LOG_LEVEL` is choice-derived, so
`CONFIG_RADIANT_LOG_LEVEL=2` does not configure; a bench image that wants INF
passes `-DCONFIG_RADIANT_LOG_LEVEL_INF=y`
([first found](evidence/matter/hardware-bringup.md#item-2---the-mpsl-sitting-with-config_bty)).

---

## 5. The `static_assert` pin

`apps/dongle_thread/src/matter/bridge_core_asserts.cpp` is a translation unit
containing nothing but assertions, because the two numbers live on opposite sides
of a language boundary: `chip_project_config.h` is pulled into CHIP's headers
before anything of RadiANT's exists, and `radiant_matter.h` is a C header the
vendoring must not edit.

```c++
static_assert(CHIP_DEVICE_CONFIG_DYNAMIC_ENDPOINT_COUNT == RADIANT_MATTER_MAX_ENDPOINTS, ...);
static_assert(Nrf::BridgeManager::kMaxBridgedDevices    == RADIANT_MATTER_MAX_ENDPOINTS, ...);
static_assert(Nrf::BridgeManager::kAggregatorEndpointId != 0, ...);
```

**Verified by breaking it on purpose.** With the first assertion temporarily
written `== RADIANT_MATTER_MAX_ENDPOINTS - 1` and only that object rebuilt:

```
bridge_core_asserts.cpp:51:57: error: static assertion failed:
  CHIP_DEVICE_CONFIG_DYNAMIC_ENDPOINT_COUNT ... and RADIANT_MATTER_MAX_ENDPOINTS ... disagree.
  Trap 15: ...
note: the comparison reduces to '(16 == 15)'
```

The compiler's note is the read-back that matters: **both sides really are 16**,
not two undefined macros comparing equal to each other as zero.

The pair being guarded is the CHIP side against `RADIANT_MATTER_MAX_ENDPOINTS`.
`CHIP_DEVICE_CONFIG_DYNAMIC_ENDPOINT_COUNT` and
`CONFIG_BRIDGE_MAX_DYNAMIC_ENDPOINTS_NUMBER` cannot drift — upstream defines the
first *as* the second. Not pinned, and confirmed as a fact rather than fixed:
**the aggregator really is endpoint 1 in this ZAP and `radiant_matter.c`'s
`RADIANT_MATTER_ENDPOINT_FIRST` really is `1u`** (trap 6).

---

## 6. The `.config` regression gate

### 6.1 The arms, and why there are six

`.github/workflows/release.yml`'s `build-new-apps` job builds six configurations
of this application: the five coexistence arms `apps/dongle_thread/Kconfig` names
— `gate.conf`, `thread.conf`, `thread_sed.conf`, `coex.conf`, `bridge.conf` —
plus a `plain` row with no `EXTRA_CONF_FILE` and `-DRADIANT_BACKEND=null`.
`scripts/build_all.ps1` builds none of them (its matrices are `apps/dongle` /
`apps/dongle_ti` and `apps/hrm_ble`); `scripts/build_p4.ps1` builds three
(`p4ctrl`/`gate.conf`, `p4med`/`thread.conf`,
`p4sed`/`thread.conf;thread_sed.conf`, each with
`-DCONFIG_RADIANT_SWEEP_DEBUG=y`, which is a property of that bench sitting
rather than of the images). `plain` is not a coexistence baseline, but it is an
existing CI arm and the only one on the null backend; excluding it on the grounds
of a naming convention would be exactly the kind of silent narrowing that has
disarmed checks in this repository before. All six are gated.

| Arm | `-DANT_RADIO` | `-DRADIANT_BACKEND` | `EXTRA_CONF_FILE` |
|---|---|---|---|
| `plain` | `core` | `null` | *(none)* |
| `gate` | `core` | `nrf` | `gate.conf` |
| `med` | `core` | `nrf` | `thread.conf` |
| `sed` | `core` | `nrf` | `thread.conf;thread_sed.conf` |
| `coex` | `core` | `nrf` | `coex.conf` |
| `bridge` | `core` | `nrf` | `thread.conf;bridge.conf` |

All on `nrf54l15dk/nrf54l15/cpuapp`, all `-p always`, no `-DSB_EXTRA_CONF_FILE`
on any. The file compared is `<out>/<arm>/dongle_thread/zephyr/.config` — the
image's, under the sysbuild layout, not the sysbuild one. One normalisation is
required when diffing across a `git worktree`: Kconfig writes the module's own
path into `.config` as a comment
(`# radiant (<tree>/apps/dongle_thread/../../radiant)`), which is the worktree's
location and not a change.

### 6.2 Compare `.config` as a set of lines, not as a diff

A baseline comparison holds when, compared as *sets* of lines, the arms differ
in no symbol's value and in no symbol's presence beyond what the change
predicts. `# CONFIG_CHIP is not set` is present in all six arms,
which is what makes that comparison mean something. The last comparison, against
baseline `244857e`, met it: no symbol changed value, and the only added line was
`# CONFIG_ANT_DONGLE_MATTER_MAP is not set` on `bridge`, predicted by the
`if RADIANT_BRIDGE` wrap. Its per-arm line counts are in
[the build history](evidence/matter/build-history.md#the-config-baseline-comparison).

**`CONFIG_NCS_SAMPLE_MATTER_LEDS` and
`CONFIG_NCS_SAMPLE_MATTER_TEST_EVENT_TRIGGERS` appear in none of the six arms'
`.config` files, at any value, in any form** — zero occurrences of the string
`NCS_SAMPLE_MATTER`. Kconfig omits a symbol from `.config` when its dependencies
are unmet rather than writing the commented form, and `if CHIP` with
`CONFIG_CHIP` not set is exactly that.

**Symbols do move position** (28 to 51 per arm in the last comparison), and that
is a property of the Kconfig tree rather than generator noise. `apps/dongle_thread/Kconfig`
`osource`s three files — connectedhomeip's `Kconfig.features` and
`Kconfig.defaults` and NCS's `samples/matter/common/src/Kconfig` — **before**
`source "Kconfig.zephyr"`. Kconfig's writer emits each symbol once, at the FIRST
node in the menu tree that defines it, and those three files are full of
`config X / default …` overrides for symbols Zephyr and NCS define elsewhere:
`BT` at `Kconfig.defaults:152`, `OPENTHREAD` at `:278`, `SHELL` at `:507`,
`MBEDTLS_HEAP_SIZE` at `:378`, `ZVFS_OPEN_MAX` at `:48`,
`SPI_NOR_FLASH_LAYOUT_PAGE_SIZE` at `Kconfig.features:31`. Each one's first
definition node is inside this application's Kconfig, so its line moves to
the top of the file. `TRUSTED_STORAGE_BACKEND_AEAD_MAX_DATA_SIZE` moves too and
is not an `NCS_SAMPLE_MATTER_*` symbol at all — it comes from
`nrf/samples/matter/common/src/persistent_storage/Kconfig:42`, reached through
that file's `rsource`; its value (256) is Zephyr's own.

**`if CHIP` does not prevent this and cannot**: Kconfig's `if` adds a dependency,
it does not hide a definition, and a symbol's *value* is computed globally from
all its nodes — which is why the values do not move with the lines. **So `diff
zephyr/.config` is not a usable regression gate for this application unless the
comparison is order-insensitive**, and any future baseline comparison has to say
so. Sourcing the three files after `source "Kconfig.zephyr"` would restore
positional stability.

### 6.3 The image gate, which a `.config` diff cannot see

The rule: on `plain`, `gate`, `med`, `sed` and `coex`, a change that does not
touch those arms leaves the **allocated sections byte-identical and the
defined-symbol set identical**, base against head, on
`arm-zephyr-eabi-size -A` and `arm-zephyr-eabi-nm --defined-only`. Only
`.debug_line` and `.debug_str` may differ, because a baseline worktree at a
different filesystem path changes debug info that `-fmacro-prefix-map` does not
reach — the same allocated-sections-only rule the `zero-cost` CI job argues for.

`bridge` is the one existing arm that sets `CONFIG_RADIANT_BRIDGE`, so the
Matter-only profile and adapter sources are gated on a Kconfig symbol of their
own: **`ANT_DONGLE_PROFILES_EXTRA`, `default n` and
`default y if ANT_DONGLE_MATTER`**, beside `ANT_DONGLE_MATTER_MAP` inside
`if RADIANT_BRIDGE`. `matter.conf` needs no line: the
`default y if ANT_DONGLE_MATTER` is the whole mechanism, and an explicit `=y`
would only be a second place to keep in step. `CMakeLists.txt` puts the seven
sources and the `radiant/src/profiles` include directory behind the symbol
while `radiant_bridge.c`, `radiant_binding.c`, `radiant_hr_adapter.c`,
`radiant_rules.c`, `radiant_liveness.c` and `src/bridge_pump.c` stay under
`CONFIG_RADIANT_BRIDGE`; `src/rx_tap.c` puts the three extra adapter arrays,
their init calls, the Table 4-1 common-page path and the `0x0B`/`0x11`/`0x19`
dispatch arms behind `#ifdef`, so with the symbol off it is the `0x78`-only
tap.

**In `src/self_channels.c` the off path is the single-profile code verbatim, not
a one-row table.** A single-row table with a modulo-1 rotation reads better and
does *not* give the same image: it still emits `self_profiles[]`, `self_row[]`
and `configure_and_open()`, still makes a per-row
`radiant_ant_channel_search_timeout_set()` call the single-profile path never
makes, and still carries the profile-naming log strings in `.rodata`.
Byte-identity is the requirement, so the guard is one `#ifdef` around the table
and the open/retune helpers plus two more inside `self_thread_fn()`.

The measurement behind this rule, including a 112 B flash / 512 B RAM residual
on `bridge` attributed object by object to unrelated changes, is in
[the build history](evidence/matter/build-history.md#the-image-gate-measurement).

### 6.4 The compiled-sources inventory

| Arm | `CONFIG_RADIANT_BRIDGE` | `ANT_DONGLE_PROFILES_EXTRA` | extra sources compiled |
|---|---|---|---|
| `med`, `coex` | n | — | **none** |
| `bridge` | y | n | **none** |
| Matter (`thread.conf;matter.conf`) | y | y | all seven |

The seven are `radiant_power_adapter.c`, `radiant_env_adapter.c`,
`radiant_common_adapter.c`, `radiant_profile_common.c`, `radiant_profile_power_decode.c`,
`radiant_profile_fec.c` and `radiant_profile_env.c`; `radiant_hr_adapter.c` is
compiled whenever `CONFIG_RADIANT_BRIDGE` is set. The object counts from the
comparison that introduced the symbol are in
[the build history](evidence/matter/build-history.md#the-compiled-sources-inventory-before-the-gate).
On the Matter arm all seven are in `app.dir` with 15-19 references each in
`zephyr.map` (`radiant_common_adapter` 19, `radiant_power_adapter` 18,
`radiant_profile_common` 18, `profile_env` 17, `radiant_env_adapter` 16, `radiant_profile_fec`
16, `profile_power_decode` 15); the `bridge` arm has none of them.

**`radiant_profile_power.c` is NOT compiled** — only `radiant_profile_power_decode.c`. That split
is the reason the CMake comment gives for existing (the master side reaches
`radiant_profile_compat.c` and thence `radiant_sec`), and the object inventory is where
it can be checked rather than asserted. `radiant/tests` is unaffected: it
compiles these sources unconditionally and knows nothing of the new symbol,
verified by building it rather than assumed (`nrf5340dk/nrf5340/cpuapp`,
`--no-sysbuild`, `-p always`, exit 0, all seven objects present).

---

## 7. What runs where: threads, sinks and deadbands

```
ANT pump (prio 7)          CHIP event loop (K_PRIO_PREEMPT(1))
  |                          |
  writes shadow              reads shadow, calls the data model
  under k_mutex              under no lock of ours
  |                          ^
  +-- 1 Hz delayable work ---+  PlatformMgr().ScheduleWork(), single-in-flight
```

**The pump thread never takes the CHIP stack lock.** `LockChipStack()` from a
priority-7 thread lets it block the priority-1 thread servicing BLE commissioning
and OpenThread — the exact coupling `src/bridge_pump.c` exists to prevent,
approached from the other side. So the pump writes a static shadow row under an
ordinary `k_mutex`, that mutex is never held across a CHIP call, and no CHIP API
is called from any thread but CHIP's own.

The flush is armed by a **delayable work item** rather than a `k_timer` (whose
handler runs in ISR context, where a queue put is not something to do casually)
and rather than a thread (which would cost a stack for microseconds of work).
`atomic_cas` keeps a single flush in flight, so a slow CHIP thread coalesces
rather than queueing.

**`main()` does not move.** `ant_matter_start()` is called from
`ant_dongle_post_radio_init()`, **returns immediately**, and does nothing but
create a thread — because that hook runs before `usb_ant_class_init()`, and this
repository has already paid once for a pre-transport stall being
indistinguishable from a dead board (`thread.conf:60-75`: 31.04 s in
`net_config_init()`, read as a hung board by a human and by `ant_verify.py` in the
same session).

**Four sinks, not two and not three.** `src/matter/ant/ant_matter_sink.c`
registers `radiant_matter_glue_sink`, a second `RADIANT_SINK_DEFINE()` beside the
one in `radiant/src/bridge/radiant_matter.c`, because that first sink cannot see
two things the Matter plane needs: **bindings** (`radiant_matter.c` passes `NULL`
for `binding_changed`, since a type map has no use for a device number, and the
glue needs one for the stable key it persists an endpoint id against) and
**staleness** (`RADIANT_SAMPLE_STALE` arrives on fields the type map declines —
heart rate first, on a strap — so a `want()` filtered to mapped types would never
observe it). The Matter arm therefore links four and `bridge_pump.c` logs
`bridge: 4 sinks` at boot: `radiant_liveness_sink`, `radiant_rules_sink`,
`radiant_matter_sink`, `radiant_matter_glue_sink`. The CI row's
`assert_sink_names` diffs them as an **exact set**, not a subset, so an
out-of-date list fails the build; the row lists four.

**Reboot and recovery.** Paired sensors survive a reboot
(`CONFIG_ANT_DONGLE_BINDING_STORE`, default y here because `thread.conf`
enables settings; `docs/radiant-bridge.md` section 5). At boot `bridge_pump.c`
restores the newest stored bindings, one per self channel (two on this arm),
with their old `uuid`s, and `self_channels.c` gives each its channel pinned,
**with no button press and no pairing window**. The glue is told through the
same `binding_changed` a fresh bind uses, so the source is bound again before
its first sample and the endpoints persisted against its stable key are
adopted rather than re-created. A long or short press that evicts a sensor
deletes its record, so the next boot does not bring it back; a host that takes
a self channel only releases the binding, and the next boot re-pins it. The
records are written on a bind and an eviction only, through the same
settings/ZMS store as the Matter fabric data (key prefix `radiant/bind/`,
separate from the glue's `br/`). `CONFIG_ANT_DONGLE_PAIRING_WINDOW_AT_BOOT` is
therefore needed once, to pair, and not on every boot of a bench image.

**Reachable means bound.** A bridged endpoint is
Reachable exactly while its sensor has a binding: the bind sets it, the unbind
clears it, and nothing else writes it. A sensor that goes quiet (a strap on the
hook, a trainer in standby) is asleep, not gone, and Apple Home shows an
unreachable bridged node as "No Response", so absence is carried by the values
instead. At the liveness stale edge (8x the channel period) the rules engine
posts every occupancy output `false`, and `radiant_matter.c` writes each
measured row (temperature, humidity, pressure and its ScaledValue, flow) as
`RADIANT_MATTER_VALUE_NULL`, which the device serves as the attribute's null.
The value stays null until the next fresh sample, which the reset deadband lets
through at once; pressure's constant `Scale` is never nulled. Reachability
does not follow liveness: the rules engine's DERIVED Worn/Active=0 sample at
the same stale edge would flip it straight back, which would make it
effectively random.

Restored endpoints follow the same rule. They are built unreachable, because
their binding may not have come back, and the first flush after the restore
turns every unclaimed one reachable whose key a bound source has; a binding
restored later arms the same check through its bind. Its
occupancy endpoints then read `false` and its measured endpoints null until
the sensor is heard and adopts them. An unbind turns them unreachable again
until the purge retires them. Once a restored sensor is heard, every occupancy
output it feeds posts its current value straight away (normally `false`: the
rules announce each output on its first input), so an idle trainer has an In
Use endpoint before it is first ridden. An eviction also erases the strap's
heart-rate profile (`radiant/hrp/<uuid>`, `docs/radiant-bridge.md` §6.5), and a
bind or unbind resets the slot's rule and liveness state, so a different
sensor paired into the slot reports its first occupancy rather than inheriting
the previous sensor's.

**Deadbands.** `radiant_matter.h` carries `deadband` and `heartbeat_s` per row,
with sentinels `RADIANT_MATTER_DEADBAND_EVERY` (−1) and `_ON_CHANGE` (0), so a
zeroed row gets on-change suppression — the one suppression that can never lose
information. These are an **efficiency** measure and not a conformance one:
min/max interval enforcement belongs to the Matter server's `ReadHandler` and
writing an attribute at 4 Hz is legal, merely wasteful — each write walks the
subscription list and bumps `DataVersion` on the CHIP thread, which sits above
the ANT host thread, and a controller subscribing with `MinIntervalFloor = 0`
would put 4 Hz per attribute straight into the coexistence budget of
`docs/radiant-bridge.md` section 7. **The threshold is compared after conversion,
in the cluster's own units**, so a 0.5 degC temperature deadband is `50`;
comparing before conversion would make it depend on whichever exponent a decoder
happened to pick. The heartbeat is not optional: without one a sensor whose
reading never changes stops writing forever, and "unchanged" becomes
indistinguishable from "gone" to anything reading timestamps rather than
the null a stale edge writes. The heartbeat is checked only when a sample arrives, so it fires
on streaming rows; the occupancy row is change-only and needs none, because the
CHIP attribute holds its last value.

**`CONFIG_ANT_DONGLE_MATTER_HR_PASSENGER`** (default `n`, defined in
`src/matter/Kconfig` inside `if CHIP`) makes `src/main.c` call
`radiant_matter_set_hr_passenger(true)` before the Matter task starts. Each
heart-rate binding then gains a Flow Sensor (`0x0306`) endpoint. Home Assistant
displays exactly the bpm figure (unit shown: m³/h). Flow Measurement
`MeasuredValue` holds bpm × 10 because the cluster's unit is 0.1 m³/h and HA
divides by 10 (deadband 2 bpm, heartbeat 60 s). The endpoint is served by
`MeasurementSensorDevice`'s fourth device type. The Flow Measurement cluster has
a ZAP server count of 0, as Occupancy Sensing and Pressure Measurement do; the
endpoint's cluster list is dynamic. Deliberately mislabelled, which is why it is
off: see `docs/radiant-bridge.md` §8.3b.

**Tests.** `radiant_matter` is 28 cases; the full `radiant/tests` application is
**723 passing, 0 failing**, run on real hardware (nRF5340 DK) via
`scripts/run_ztest_hw.ps1`.

### 7.1 Turning sensors and outputs off

There are three levels, from coarsest to finest:

| Level | How | When it takes effect |
|---|---|---|
| A whole sensor | Evict it with a long press | At once, and it stays evicted across reboots |
| One entity, at runtime | Disable the entity in the controller (Home Assistant) | At once; the dongle still serves it |
| One output, at build time | `CONFIG_RADIANT_BRIDGE_RULES_OUT_{WORN,ACTIVE,AT_REST,ZONE2,ZONE3,IN_USE}`, all default `y` | The next image you flash |

A Kconfig output set to `n` is never derived, so it disappears from Matter
**and** is never announced over MQTT. On a broker that already holds its
retained discovery message (`homeassistant/sensor/<uuid>_<key>/config`) the
dongle does not clear it: delete the entity in Home Assistant, or publish an
empty retained message to that topic. `ACTIVE` is "bike in use" (energy advancing);
`IN_USE` is FE-C equipment in use. Turning one output off does not change the
others: Zone 2 and the heart-rate profile keep working with Zone 3 off.

**There is no runtime switch on the dongle.** The Matter image has no control
channel to put one behind: `CONFIG_SHELL=n`, there is no mcumgr, and MQTT is
only in `bridge.conf`. Adding any of them costs RAM, which is the limit on this
image (§2), so disabling the entity in the controller is the runtime answer.

**Existing entities go away rather than staying "unavailable".** When an output
is turned off in Kconfig, the endpoint restored for it from flash is removed at
the next boot, along with its stored record. Evicting a sensor removes its
entities too, even if the sensor has not been heard since the last reboot.
An image built without the rules sink (`CONFIG_RADIANT_BRIDGE_RULES=n`) derives
no outputs at all, so it retires every stored occupancy endpoint at boot.

---

## 8. Per-SoC blockers

### 8.1 nRF52840: the arbitrated gate on a part with the old PPI

`nrf52840 + RADIANT_BACKEND_NRF_GATE_MPSL` builds. RADIO's
`PUBLISH_`/`SUBSCRIBE_` registers do not exist on a part with the old PPI, so
`radio_endpoints_save()` and `radio_endpoints_attach()`
(`radiant_radio_nrf.c`) check `RADIANT_NRF_RADIO_EP` (`DPPIC_PRESENT`) as well
as the gate: on a PPI part `save()` leaves `radio_ep.saved` false and the
per-grant swap is inert, because there is no endpoint register for another
stack to hold. On a DPPIC part the code is unchanged. The build failure this
section recorded, and the patched copy the early nRF52840 figures were
taken on, are in
[evidence/matter/build-history.md](evidence/matter/build-history.md#nrf52840-the-two-if-gaps).

### 8.2 Stack sizes the gate needs, and where they come from

`radiant/Kconfig`'s own help calls these requirements rather than tuning knobs,
and the failure mode it describes is a silent reboot loop that looks like a
wedged board. Read back from the nRF52840 Matter arm's generated `.config`
(NCS v3.4.0, `thread.conf;matter.conf`):

| Symbol | `radiant/Kconfig` wants | nRF52840 gets | Who sets it |
|---|---:|---:|---|
| `ISR_STACK_SIZE` | 4096 | 4096 | `radiant/Kconfig`'s default |
| `SYSTEM_WORKQUEUE_STACK_SIZE` | 4096 | 4096 | an assignment in `thread.conf` |
| `RADIANT_GATE_WQ_STACK_SIZE` | 4096 | 4096 | the gate's own work queue |
| `MPSL_WORK_STACK_SIZE` | nothing | 1024 | Nordic's default |

A Kconfig default loses to any definition parsed earlier whose condition holds.
`SYSTEM_WORKQUEUE_STACK_SIZE` loses to OpenThread's `default 1120`, which is
why `thread.conf` assigns 4096 (an assignment does not lose that race) and why
the gate runs its scheduler work on its own queue, whose stack nothing else
can override. `radiant/Kconfig` has no default for `MPSL_WORK_STACK_SIZE`: one
stood there until v1.4.0, and whether it won depended on the order in which the
build read the modules. CHIP has one:

```
modules/lib/matter/config/nrfconnect/chip-module/Kconfig.defaults:81-82
    config MPSL_WORK_STACK_SIZE
        default 2048 if SOC_SERIES_NRF54L   # nRF54L requires more memory due to crypto backend
```

So the nRF54L15 gets 2048 by coincidence, CHIP asking for it for an unrelated
reason, and **the nRF52840 gets 1024**, as every Bluetooth and RadiANT image on
the bench does. The gate gets only BLOCKED, CANCELLED and SESSION_IDLE on MPSL's
low-priority thread, and its handlers hand their work on. In a gear changer with
RadiANT and Bluetooth (nRF52840, 200 connections) it had used at most 504 bytes
([readout](../archive/benchmarks/2026-12-30-first-press/stacks_after_200.txt)); a
Matter image was not measured. Raising it is 1 024 B of RAM, an assignment in
`matter.conf` or `thread.conf`. It is open (§9).

### 8.3 nRF5340: the gate cannot configure for cpuapp at all

`matter.conf` with `-DRADIANT_BACKEND=nrf` fails at Kconfig on MPSL's
dependencies:

```
warning: MPSL has direct dependencies SOC_SERIES_BSIM_NRFXX || SOC_SERIES_NRF52
|| SOC_NRF5340_CPUNET || SOC_NRF54H20_CPURAD || SOC_SERIES_NRF54L ||
SOC_SERIES_NRF71 with value n, but is currently being y-selected by
RADIANT_BACKEND_NRF_GATE_MPSL

error: Aborting due to Kconfig warnings
```

`radiant/Kconfig` admits `SOC_COMPATIBLE_NRF53X` for the network-core endpoint
(`docs/backends.md`), but the cpuapp has no RADIO, and
**`RADIANT_BACKEND_NRF_GATE_MPSL` `select MPSL` unconditionally, while MPSL does
not exist on `nrf5340/cpuapp` at all** — the nRF5340's radio *and its arbiter*
are on cpunet, so the gate has to move to cpunet with the backend, and the
Kconfig consequence is that **no `apps/dongle_thread` fragment that names the
gate can configure for `nrf5340/cpuapp`.** That includes `thread.conf`, `gate.conf`,
`coex.conf` and `bridge.conf`, i.e. every arm this application has.

A third, unrelated blocker means **`apps/dongle_thread` has never been configured
for this board**: `prj.conf` selects `CONFIG_SEGGER_RTT_MODE_NO_BLOCK_SKIP` and
`CONFIG_LOG_BACKEND_RTT_MODE_DROP` while `boards/nrf5340dk_nrf5340_cpuapp.conf`
turns RTT off without unsetting them, leaving two orphaned choice selections; and
that board file's own header still tells the reader to build it with
`-DEXTRA_CONF_FILE=stub.conf`, a file this application does not have. Both are
Kconfig-warning-level and therefore fatal.

The §2.2 numbers were taken with an uncommitted scratch fragment —
`thread.conf` + `matter.conf` with every MPSL and backend line removed, plus the
three board-hygiene overrides, and `-DRADIANT_BACKEND=null`. **They answer the
CHIP-side question and nothing about RadiANT on that part.** The netcore
selection also cannot live in the shared `matter_sysbuild.conf`, because
`SB_CONFIG_NETCORE_IPC_RADIO` and its two transports do not default on and the
symbols do not exist on the nRF54L15 (`SUPPORT_NETCORE` is nRF53/nRF54H only), so
they are command-line flags: `-DSB_CONFIG_NETCORE_IPC_RADIO=y`,
`-DSB_CONFIG_NETCORE_IPC_RADIO_IEEE802154=y`,
`-DSB_CONFIG_NETCORE_IPC_RADIO_BT_HCI_IPC=y`.

---

## 9. What is not settled

1. **Peak RAM, on either part.** Every figure here is static. Matter allocates
   hardest during commissioning, out of the 10 KB CHIP heap that OpenThread also
   uses, and no number here bounds that. `CONFIG_CHIP_MALLOC_SYS_HEAP_SIZE` may
   have to go up, straight out of the remaining headroom. **The margin is one
   subsystem wide, not two:** anyone who adds a second general-purpose heap,
   raises `BRIDGE_MAX_DYNAMIC_ENDPOINTS_NUMBER` above 16, or turns MCUboot on
   (tier 1, deferred, and a shipping requirement) spends the whole of §2.4's
   result.
2. **The kernel-heap `nm` check is conditional and must keep being re-run.** It
   is 24 584 of the 24 624 bytes reclaimed and rests on `k_malloc` having no
   caller.
3. **DFU is the real nRF52840 constraint and is untested.** This image has no
   MCUboot, no factory data and no OTA. NCS's own nRF52840 Matter layout
   (`nrf/dts/samples/matter/nrf52840_partitions.dtsi`) is 28 KB MCUboot +
   **960 KB slot0** + 4 KB factory data + 32 KB storage, with **slot1 on an
   external QSPI part** (`mx25r64`), because two 960 KB slots do not fit in 1 MB.
   The current 841 000 B image (§2.7) fits in the 983 040 B slot0 with
   142 040 B (14.4 %) spare — before
   factory data and the OTA requestor, which the nRF54L15's 1524 KB makes a
   non-question. **A shipping nRF52840 bridge needs an external flash chip on the
   board.** That is a BOM decision, and the one place where the nRF52840 is the
   worse part.
4. **The nRF52840 DK target in §2.3 has not run on the DK.** The Feather run
   exercises the nRF52840 `timer4` backend alongside Thread and Matter; the
   DK's `uart1` transport has not run on that board.
   See §11 and the
   [Feather results](evidence/matter/hardware-bringup.md#feather-matter-over-thread-commissioning).
5. **Trap 5 and trap 19 are read off source, not observed** — that every
   dynamic-endpoint attribute is external storage, and that declaring
   `OccupancySensing` in the ZAP is a trap rather than a help.
6. **Trap 13 has no automated check.** Nothing in this repository would notice a
   hand-edit of `zap-generated/`; NCS ships a `check_zap.py` that could be wired
   into CI.
7. **`MPSL_WORK_STACK_SIZE` is 1024 on the nRF52840** and its use in a
   Matter image was not measured (§8.2).

---

## 10. Credentials and endpoint identity

### 10.1 Test credentials

The Matter images commission with CHIP's test Device Attestation Certificate
and the default setup passcode **20202021**, on purpose
([ADR 0027](decisions.md#adr-0027)). The choice is visible rather than hidden:

- `CONFIG_ANT_DONGLE_TEST_MATTER_CREDENTIALS` marks every image that has them.
  It is derived (`def_bool CHIP_FACTORY_DATA_NONE` in
  `apps/dongle_thread/Kconfig`), not set by a fragment, so it cannot be left
  off.
- The image warns on every boot: "test DAC and default passcode".
- The release check (`.github/actions/assert-kconfig`,
  `release-check: "true"`) refuses an image with that symbol, or with
  `CHIP_FACTORY_DATA_NONE=y` or `CHIP_FACTORY_DATA_USE_DEFAULT_CERTS=y` (checked
  directly, so the check does not trust the derivation), unless its row in
  `release.yml` says `accept_test_matter_credentials: "true"`. A row cannot
  inherit the acceptance by accident.
- [`apps/dongle_thread/README.md`](../apps/dongle_thread/README.md#matter-onboarding-on-the-nrf54l15-dk)
  tells the user.

What controllers do with a test-attested device:

- **CHIP's own controllers** (CHIP Tool, and the `home-assistant-chip-core`
  Python controller) commission it once they are told to trust the test PAA.
  This is the documented bench path.
- **Home Assistant** uses the same CHIP controller code through its Matter
  Server. Whether a stock install trusts the test PAA is **not verified**.
- **Apple Home** is reported to show an "Uncertified Accessory" prompt and to
  offer to add the device anyway. **Not verified.**
- **Google Home** is documented to refuse uncertified devices unless the test
  vendor and product IDs are registered against the user's account in the
  Google Home Developer Console. **Not verified.**

Any of these reopens the decision: an actuator endpoint (a lock, door, alarm
or relay); a way to show a per-device code (a display, a label, or a console a
user can open); distribution beyond hobbyists, or certification; a major
controller refusing test-attested devices outright; a reported hijack during
the commissioning window.

### 10.2 Endpoint identity and the store

A bridged endpoint's identity is frozen ([ADR 0028](decisions.md#adr-0028)):
changing any of the values below orphans every commissioned user's endpoints,
so a change means writing a migration. How the bridge classifies its store at
startup (`StoreStartup::Classify`, in
`apps/dongle_thread/src/matter/bridge_storage_codec.h`) is in the same
decision's constraints.

**The UniqueID.** The key is `UniqueId::StableKey(devnum, devtype,
trans_type)` (`bridge_storage_codec.cpp`): FNV-1a 64 over the bytes (devnum
low, devnum high, device type, transmission type).

| Row | Form | Length | Example (strap #11625, 0x78, ttype 0x01) |
|---|---|---|---|
| Derived (a rule output) | `%016x` key, `%02x` field id | 18 | `c22421c43b40a47840` |
| Measured | the 18, then `t` and `%02x` field type | 21 | `c22421c43b40a47800t01` |

Lowercase hex, zero-padded. A derived id ignores the field type, because rule
outputs own their field ids. A measured id carries it, because a field id is
unique only within its producer.

**The store.** Keys are node names joined with `/` under `br`:

| Key | Holds |
|---|---|
| `br/brd_cnt` | bridged device count |
| `br/brd_ids` | the device indexes in use |
| `br/brd/<index>` | one `BridgedDeviceV2` record |
| `br/ver` | the record format, **2** |
| `br/brd_ep_hw` | the endpoint high-water mark, 2 bytes (`uint16_t` next id) |
| `br/brd_ep_mk` | the mark's format marker, **1** |

The CHIP fabrics and the Thread dataset are not part of this scheme. Removing
the last fabric, or a boot with no fabric, clears `br/` (see
`apps/dongle_thread/src/matter/README.md`); the `br_reset` marker is gone. A
failed clear writes `br_refuse`, and every boot then retries the clear and
restores no bridged endpoints until it succeeds.

**Enforcement.** `apps/dongle_thread/tests/matter_storage` pins all of the
above with golden vectors: fixed `(devnum, devtype, ttype, fieldId, fieldType,
derived)` inputs mapped to exact keys and UniqueID strings, the six key names,
`kCurrentVersion == 2` and marker `== 1`. `BridgeStorageManager` takes its key
names and version from `StorageLayout`, so the test pins the values the image
uses. A failing vector means "write the migration", never "update the vector".

---

## 11. What has run on hardware

The sittings are recorded in
[evidence/matter/hardware-bringup.md](evidence/matter/hardware-bringup.md);
`archive/benchmarks/2026-11-30-l15-matter-onboarding/` and
`archive/benchmarks/2026-12-05-matter-coex/` hold the logs.

**Verified:**

- **nRF54L15 DK, commissioning from a Linux CHIP controller over BLE**
  (`home-assistant-chip-core`, BlueZ, an nRF52840 Dongle running `hci_usb` as
  the adapter): PASE, attestation against the test PAA, the Thread dataset,
  operational discovery over SRP and `CommissioningComplete`, in 12–15 s. The
  DK attaches as a Thread child within about 2 s of receiving the dataset and
  is reachable from the LAN through the border router.
- **Reset on an existing fabric:** the DK rejoins as a child in under a
  second, does not advertise over BLE, and serves CASE reads.
- **Removing the last fabric** erases the fabric, logs `Last Matter fabric
  removed: bridge store cleared`, leaves Thread and reopens BLE commissioning with
  the same setup payload; a fresh controller commissions it again.
- **Feather nRF52840, Matter over Thread with a live ANT+ heart-rate strap**,
  commissioned on-network from a preloaded dataset: the heart-rate endpoint
  reports live values and the derived `Worn`, `Active` and `At Rest` endpoints
  change under a subscription. The lean Feather image (logging and extra
  profile decoders off) links at 766 368 B flash and 257 240 B RAM.
- **Server-side behaviour on the nRF54L15 DK:** the CHIP server starts,
  dynamic endpoints are restored from storage under their stable identity and
  created for new sources, common pages from a non-environmental channel reach
  temperature and humidity endpoints through the deadbands, and the MPSL gate
  stays fault-free with `CONFIG_BT=y`.
- **Coexistence, nRF54L15 DK, short run**
  ([record](../archive/benchmarks/2026-12-05-matter-coex/README.md)): attached
  and idle, Matter takes no radio time from ANT+ (no denied slots, loss equal
  to the ANT-only legs). With a live subscription the scheduler denies the ANT+
  channel 20 slots per leg against 0-2 in the other legs; loss rises by
  +0.46 pp, which is not significant on loss alone (p = 0.16), so the denial
  counter is what shows the cost.

**Not verified:**

- BLE commissioning from macOS: macOS needs Apple's Bluetooth Central Matter
  Client Developer Mode profile for writes to `FFF6`, and neither the Python
  controller nor Apple's framework completed PASE without it.
- BLE dataset delivery on the Feather, and reboot persistence and fabric
  removal on that board.
- A live sensor endpoint on the commissioned nRF54L15 DK (it needs a strap and
  a `sw0` press at the bench).
- The occupancy `ZONE2+` outputs and the trainer coast dwell (a 20 s boundary)
  on air; both share code paths with outputs that were observed.
- A formal `ant_ab.py` coexistence gate on the Matter arm, and changing
  measurements or commissioning under load.
- The nRF52840 DK board target (§9).
