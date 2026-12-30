# Architecture decisions

Checked by: `scripts/check_links.py`, which fails if an `adr-00NN` anchor that
a document cites is missing here. The **Constraints on code** lines
were checked by hand against the tree at `9794daf5` (file, symbol and Kconfig
default); nothing re-checks them automatically, so a constraint that stops
being true is caught only by review.

One section per decision record. The numbers are stable identifiers: code and
Kconfig help cite them as `ADR 00NN`, and a number keeps its meaning for the
life of the project. Each section states the decision as it stands today,
with any amendments folded in. The investigations, bench sittings and
candidate lists behind a decision are in `evidence/adr/00NN.md`, and the
detailed technical specification lives in the topic document named in the
section.

Status values: **Accepted**; **Accepted, amended by ADR N** (or by ADR N and ADR M; the
amendment is folded into the text); **Resolved by ADR N** (the problem record stands, the
fix is decided elsewhere); **Superseded by ADR N**; **Proposed (not built)**.

## Index

| ADR | Title | Status | Decision in one line |
|---|---|---|---|
| [0001](#adr-0001) | Backend selection and the release default | Accepted | Releases are built from `-DANT_RADIO=core`; `sdk_ant` stays a hand-built A/B reference and `stub` the seam's proof |
| [0002](#adr-0002) | Clean-room policy | Accepted, amended by ADR 0008, ADR 0029 | No `libant.a` internals ever; `radiant/**` link-layer code is strict clean-room; ANT+ profile layouts are open spec |
| [0003](#adr-0003) | Naming, trademark and USB identity | Accepted, amended by ADR 0017 | The name is RadiANT with a mandatory "compatible, not endorsed" qualifier; `0FCF:1009` stays, the descriptor strings are ours; composite USB is Proposed (not built) |
| [0004](#adr-0004) | Licence: Apache-2.0 | Accepted | Apache-2.0 for its express patent grant and retaliation clause, with `NOTICE` carrying the trademark statement |
| [0005](#adr-0005) | Extensions live inside the ANT+ network | Accepted, amended by ADR 0007, ADR 0012 and ADR 0016 | Every RadiANT extension is on network `A6 C5`, RF 57, through four extension axes; no second network |
| [0006](#adr-0006) | Security v1 scope; `X_PRIV` withdrawn | Accepted | v1 security is `X_AUTH` + `X_CONF`; device-number rotation is rejected, replaced by identity tiers |
| [0007](#adr-0007) | The long-range coded PHY | Accepted, amended by ADR 0016 | LE Coded S=8 for opted-in RadiANT types, behind `CONFIG_RADIANT_PHY_LR_CODED` (default n); length extension only where the PHY hides it |
| [0008](#adr-0008) | Additive pages on ANT+ types; compat security | Accepted, amended 2026-12-14 | Additive pages are allowed on ANT+ device types (never `0x79`); compat security is three layers with Tier I identity attestation on by default |
| [0009](#adr-0009) | The hostless node's monotonic counter | Accepted, amended by ADR 0020 | A boot counter is the epoch and a pair counter indexes the pairing scalar; the counter advances before the pubkey is sent |
| [0010](#adr-0010) | The bridge is two planes | Accepted | MQTT carries values, Matter carries derived semantics and control and is how the device joins Thread |
| [0011](#adr-0011) | The bridge is never a router | Accepted | On one radio the bridge is a Thread leaf only; a 2-in-1 border router needs a second radio |
| [0012](#adr-0012) | Adaptive frequency | Accepted | A node may move once, announced, to a quiet RF index; the mechanism is built, the Wi-Fi motivation was refuted on the bench |
| [0013](#adr-0013) | The sweep is the elastic consumer | Accepted | Under an arbiter, tracked slots are inviolate and the search sweep absorbs the cost of sharing the radio |
| [0014](#adr-0014) | What a second vendor's silicon cost | Accepted | The HAL held on the CC26x2; it cost one capability field (`min_filter_hamming_bits`) and per-backend PHY constants |
| [0015](#adr-0015) | CC26xx coexistence: RF-driver scheduling | Accepted | Coexistence on CC26x2 is a backend variant plus an `RF_scheduleCmd` scheduler policy, isolated in four build arms |
| [0016](#adr-0016) | The merge reach is the arm lead | Accepted, amended 2026-12-22 | Two windows closer than `min_arm_lead_us` merge, because they can never both be armed |
| [0017](#adr-0017) | FE-C page 51 is the treadmill incline command | Accepted | No private incline page; capability bits move with their command pages; no trademarked default names |
| [0018](#adr-0018) | Under MPSL a search must listen through the arm lead | Resolved by ADR 0021 | The problem record: ~30 % of phases deaf under MPSL because the scan returned its grant at every tracked slot |
| [0019](#adr-0019) | Slip guard: short hardware match and CRC-checked repair | Accepted, amended by ADR 0022 | A tracking address with a long alternating run matches `[A6 C5]` in hardware and repairs a single deleted bit if the CRC verifies |
| [0020](#adr-0020) | `K_dev` is generated on the device at first boot | Accepted | First boot draws `K_dev` from the device RNG, only beside an empty store; any other failure writes nothing |
| [0021](#adr-0021) | On MPSL, tracked slots are booked a period ahead | Accepted, amended 2026-12-26 | A second timeslot session books each committed operation with full notice while the scan runs in the other |
| [0022](#adr-0022) | The search matches every device number in one window | Accepted | Search windows match `[A6 C5]` and take `devnum_lo` from the payload; one set instead of 32 |
| [0023](#adr-0023) | `0xF7 MESG_RADIANT_DIAG` | Accepted | A request-only, paged, fixed-length diagnostic message, pinned at structure version 1 |
| [0024](#adr-0024) | Contended slots alternate the loser; a scheduler drop is a collision | Accepted, amended 2026-12-26 | Neither channel loses two contended slots in a row, and a scheduler-dropped slot raises `EVENT_CHANNEL_COLLISION`, never toward search |
| [0025](#adr-0025) | A power proxy and an LF-anchored timebase | Accepted | A pinned SWD-read power struct replaces a meter; the HFXO is released in idle gaps with time kept on the LF counter |
| [0026](#adr-0026) | Device provenance: the decision gate | Accepted | Where provenance pages ride (`0x0B`, FE-C slot 3) and the rule that provisional values never touch a wire field or frozen vector |
| [0027](#adr-0027) | Hobby Matter release uses the test DAC, default passcode and default MCUboot key | Accepted | Deliberate, visible, refused by the release check unless the row opts in |
| [0028](#adr-0028) | Matter endpoint identity is frozen at first release | Accepted | UniqueID derivation and bridge store names and versions change only with a boot-time migration |
| [0029](#adr-0029) | Any network key, with a RadiANT-native address | Accepted, amended 2026-12-09 | Published keys (ANT+, public, ANT-FS) map to their real addresses; unkeyed networks are the public network; every other key gets RadiANT's own published address, never Garmin's function |
| [0030](#adr-0030) | Provenance crypto suites and large-object carriage | Accepted | P-256 stays the only production suite for now; a one-byte suite id and a large-object carriage let another scheme be added beside it, and PQ candidates are tested off the production path |
| [0032](#adr-0032) | nRF transmits 1 Mbit/s frames with BLE's modulation | Accepted | `CONFIG_RADIANT_NRF_TX_BLE_1MBIT` is default y; receiving stays in `Nrf_1Mbit`; a build that means the narrow mode says `=n` |

---

<a id="adr-0001"></a>
## ADR 0001 — Backend selection and the release default

- **Status:** Accepted.
- **Decision:** One seam, three backends. The bridge
  (`apps/common/ant_serial_bridge.c`) speaks only the module's contract,
  `<radiant/radiant_ant.h>` (`radiant_ant_*`, about 50 functions) and
  `<radiant/radiant_wire.h>` (`RADIANT_WIRE_*` constants). Three
  implementations sit behind it: `core` (the clean-room `radiant` module, the
  shipping backend), `sdk_ant` (thin forwarders onto Nordic's private
  `libant.a`, kept as the A/B reference) and `stub` (the no-op radio). Release
  artifacts are built from `-DANT_RADIO=core` only. `sdk_ant` is selected only
  when someone types `-DANT_RADIO=sdk_ant`, and it is built by hand on a bench,
  never by CI.
- **Why:** Losing access to the private sdk-ant repository must not stop the
  tree building, and a clean-room link layer needs a known-correct reference to
  be measured against. So `sdk_ant` is kept as a measurement instrument, not as
  a product: every Tier 2 gate in `docs/testing.md` is phrased relative to it;
  its `BUILD_ASSERT` block in `apps/common/ant_radio_sdk_ant.c` is the only
  mechanical check that `RADIANT_WIRE_*` matches Garmin's values; `apps/sim`,
  the reference transmitter, is built on sdk-ant's profile code so a pass is
  not our decoder agreeing with our encoder; and it is a same-afternoon
  fallback. The backend is chosen by the build, never by what happens to be on
  disk: a disk-following default made a bare `west build` produce a
  proprietary image on any bench that had the checkout. The release default
  changes only by amending this decision against a stated bar (Zwift pairing
  power, HR and a controllable trainer, holding a 30-minute ride with resistance
  changes), never by a workflow default drifting; `core` met that bar
  ([the switchover record](evidence/adr/0001.md#switchover-2026-08-20)).
- **Constraints on code:**
  - `ANT_RADIO` is decided in CMake before Kconfig exists
    (`apps/common/ant_radio_backend.cmake`): a sysbuild `ANT_RADIO` wins, else
    the calling application's `default_radio` argument, else `core`. No path
    reads the disk to choose. CMake writes `CONFIG_ANT_DONGLE_RADIO_<X>=y` so `.config` records it.
    `scripts/build_all.ps1` asserts that symbol and builds `core` and `stub`
    with `ANT_MODULE_DIR` pointing at a path that does not exist, which proves
    independence from sdk-ant.
  - Every wire constant and contract symbol is prefixed (`RADIANT_WIRE_*`,
    `radiant_ant_*`). sdk-ant's error macros are computed expressions, so an
    unprefixed name would be a hard redefinition error in the shim, which
    includes both trees and asserts one against the other.
  - Events flow through a fixed `radiant_ant_on_message()` that the bridge
    implements; no sdk-ant event type crosses the seam.
  - `.github/workflows/release.yml` has no `build-sdk-ant` job, and no job
    needs a secret. `scripts/build_all.ps1 -Backend sdk_ant` needs
    `-NcsVersion v3.2.4` passed explicitly.
  - Known cost: nothing in CI compiles `apps/sim`; it is built by hand before a
    bench sitting.
- **Evidence:** [evidence/adr/0001.md](evidence/adr/0001.md) (the switchover
  record and the original release clause);
  [evidence/zwift-fec-validation.md](evidence/zwift-fec-validation.md) (the
  first Zwift acceptance with a capture, 2026-11-17). Detail:
  [backends.md](backends.md#radio-backends-sdk_ant--core--stub).

<a id="adr-0002"></a>
## ADR 0002 — Clean-room policy

- **Status:** Accepted, amended by ADR 0008, ADR 0029, and the 2026-12-14
  third-party-binaries extension below.
- **Decision:** The posture is graded, and the line between the grades is a
  directory boundary. The profile-scope rule below is ADR 0008's correction,
  folded in.
  - **Absolute, for everyone, forever:** no output of disassembling,
    decompiling or instrumenting `libant.a`. Public symbol names (`nm`) and
    archive membership (`ar t`) are inventory facts; the code is off limits.
  - **Absolute, extended 2026-12-14, to every third-party closed binary:**
    Garmin's `ANT_DLL.dll`, Zwift's executables, Nordic's closed `nrfxlib`
    blobs (MPSL, the SoftDevice Controller, the 802.15.4 service layer), TI's
    ROM and RF patches, and any vendor firmware. Learn about them only from
    their documentation, their export/import tables and plain strings
    (inventory facts, as `nm` is), and their observed behaviour: calling the
    API, watching USB or the air, reading registers on our own hardware.
    A register value found that way may also be written by our code, even
    where the vendor does not document the register (owner ruling 2026-12-25,
    for the CH572's `0x4000C154`).
    Disassembling RadiANT's own objects stays fine, and so does an image that
    links a closed blob, provided the analysis stays out of the blob's code.
    Nothing learned from a blob's code goes into a doc or a decision.
    Open source that was itself derived from such a disassembly is not a
    permitted source either, whatever its licence (2026-12-25).
  - **Strict, for link-layer code in `radiant/**`:** no sdk-ant source,
    headers, samples or docs, and no non-redistributable documents for the link
    layer. Facts reach code only through
    [`ant-radio-link.md`](ant-radio-link.md), each tagged `[rev5.1 §x]`,
    `[rtl_433]`, `[measured]` or `[inferred]`.
  - **Pragmatic, for ANT+ device profiles:** a page layout is a fact about an
    interoperation target, so profile documents may be read and implemented
    anywhere in the library (`radiant/src/profiles/`, `tools/ant_pages.py`,
    the profile docs). Verbatim profile-PDF prose is never copied.
  - **rtl_433 is GPL-3.0:** facts from it are fine; its expression (loop
    structure, bit extraction, names, comments) never enters an Apache-2.0
    file, verbatim or paraphrased. A file that genuinely must derive from it
    lives in a separate GPL directory, host-side only, never linked into an
    image.
  - Permitted sources: ANT Message Protocol and Usage Rev 5.1 (D00000652) and
    the archived bulletins; on-air observation of hardware the project owns;
    expired patents (US8855246B2); public datasheets; `github.com/ant-wireless`
    (Apache-2.0 host glue, no link-layer code).
- **Why:** A clean-room defence cannot be made retroactively: one person
  disassembling `libant.a` once contaminates the rebuild, and nothing can prove
  afterwards that it did not happen. The link layer is where the licence
  (which forbids reverse engineering) and the patents bite, so its defence has
  to be procedural. A profile layout has no design freedom to infringe, the
  certification programme it served closed on 30 June 2025, and refusing to
  read it would only make the profiles slower and wronger. A rule checkable by
  looking at a path survives a deadline; a judgement call does not.
- **Constraints on code:**
  - Read scope is assigned by role, so the boundary is a property of who does
    the work:

    | Role | May read | May not read |
    |---|---|---|
    | `radiant/**` link-layer authors | Rev 5.1, `docs/ant-radio-link.md`, spike outputs, this repository, public datasheets | sdk-ant (at all), anything derived from `libant.a` |
    | sdk-ant shim author (`apps/common/ant_radio_sdk_ant.c`) | sdk-ant headers, the only role that may | `libant.a` internals |
    | profile authors (C and Python) | additionally, the non-redistributable profile PDFs | sdk-ant, `libant.a` internals |
    | everyone | | `libant.a` internals, ever; the code of any third-party closed binary |

  - Every `radiant/*.c` names its actual sources in its header comment
    (`Provenance: <sources>`; "written from the sources in ADR 0002" is not an
    answer). Enforced by review only. Counted at `9794daf5` by the rule "no
    line containing `Provenance:` in the first 40 lines", 55 of the 96 `.c`
    files under `radiant/src` (recursive) lack the statement; 48 of them never
    use the word "provenance" anywhere in the file.
  - The serial-protocol table (`protocol/ant_wire.yaml`, generated into
    `radiant/include/radiant/radiant_wire.h`) is not link-layer code. It may
    carry numeric ids and bit names confirmed by the sdk-ant shim when a host
    could read them off the open wire from any stick (message ids, reply
    lengths, capability bits), or when they are Nordic-specific and used only
    on Nordic MCUs. Each such entry keeps its `sdk-ant-shim` tag, and moves to a
    `rev5.1` or `observed` source once one exists. Never prose, structure or
    code (owner ruling 2026-12-14).
  - Network keys: see [ADR 0029](#adr-0029). The known-key table holds only
    published keys (ANT+, public, ANT-FS); Garmin's key-to-address function
    is never fitted from samples.
- **Why the 2026-12-14 extension:** a review that day found two places where
  the spirit of the absolute rule had been broken for binaries it did not then
  name. The 2026-08-21 Zwift-shim notes quoted instructions and addresses from
  `ANT_DLL.dll`. A 2026-11-18 power investigation searched a linked nRF54L15
  image's disassembly, MPSL and SDC code included, and wrote down conclusions
  about MPSL's scheduler. Both passages were removed. The ANT_DLL findings had
  fed only the host-side Zwift shim, which now rests on observed behaviour. The
  MPSL change (select `NRFX_POWER`) rests on the open-source `mpsl_init.c`
  callbacks and a hardware check, both still documented. Neither reached
  `radiant/**` link-layer code.
- **Evidence:** none beyond this record; the policy is enforced by how work is
  handed out. `scripts/check_workq_stack.py`, which the apps' builds run on the
  linked image, stays out of closed code: the linker's map tells it which bytes
  come from objects the build compiled or from the toolchain's open libraries,
  and the disassembler gets a copy in which all other code is zero.
  Related: [third-party.md](third-party.md).

<a id="adr-0003"></a>
## ADR 0003 — Naming, trademark and USB identity

- **Status:** Accepted, amended by ADR 0017.
- **Decision:**
  - The project and its extension family are **RadiANT**. On first use in any
    user-facing text it carries the qualifier "an open-source, clean-room
    implementation compatible with the ANT+ specifications": always described
    as compatible, never as endorsed or certified. `NOTICE` is the
    authoritative statement.
  - Naming rule for code: **the prefix names the author, the suffix may name
    the target** (`RADIANT_NET_ADDR_ANT_PLUS_0`). The C module is `radiant`
    (directory, `RADIANT_*` Kconfig, `<radiant/...>` includes); the user API is
    `radiant_ant_*` / `RADIANT_ANT_*` in `<radiant/radiant_ant.h>` beside the
    lower-level `radiant_channel_*`; wire constants are `RADIANT_WIRE_*`;
    exported profile and node symbols are `radiant_profile_*` /
    `radiant_node_*`. Names that describe Garmin's protocol keep the protocol's
    name: `protocol/ant_wire.yaml`, `tools/ant_*.py`, `docs/ant-*.md`, prose
    "ANT"/"ANT+".
  - Firmware enumerates as `0FCF:1009` (the ANT USB-m stick), because every
    host driver and application finds the stick by those numbers and nothing
    else. The descriptor **strings** are ours: `ANT_DONGLE_USB_MANUFACTURER`
    "RadiANT Project", `ANT_DONGLE_USB_PRODUCT` "RadiANT ANT+ compatible USB
    stick".
  - [ADR 0017](#adr-0017) adds: no trademarked default device name anywhere.
  - The USB identity is an **open risk, recorded as one**, not a resolved
    question.
  - **Proposed (not built):** composite USB (interface 0 byte-identical, a
    second WinUSB interface with MS OS 2.0 descriptors), behind three gates: interface 0 still
    binds libusb0 on a clean and a driver-installed machine, Zwift still pairs
    and holds a sensor, and the experiment bumps `bcdDevice`. Any regression
    reverts it.
- **Why:** Host matching is numeric everywhere (Windows hardware IDs, udev,
  IOKit, libusb), so changing the VID/PID breaks every host with no migration
  path, while the strings carry no compatibility load, only a claim. The
  nominative use of the mark is defensible only with the qualifier. The USB
  identity is a device asserting Dynastream's numbers to a host, which is
  harder to defend than a qualified name; nobody has cleared it, so it is kept
  in writing as open until a request from Garmin, commercial sale, or a host
  ecosystem that no longer needs the numbers changes the answer. **What we rely
  on:** that presenting these identifiers is a functional interoperability
  measure, not passing the device off as Garmin's; that no packaging,
  marketing, documentation or user-visible text (the descriptor strings
  included) claims Garmin origin; that `NOTICE` states whose marks these are and
  why the identifiers are present; and that no unit is sold as a Garmin
  product. On Windows the name a user sees comes from whichever INF binds the
  driver, not from the firmware. With Garmin's own package (as Zwift installs
  it) that is Garmin's text, which this repository neither ships nor controls;
  with our own `archive/drivers/ant_libusb_win32.inf` (written here) the
  strings name the VID/PID and say "or compatible", and the provider line says
  RadiANT is not affiliated with Garmin or Dynastream. The $0.08
  per-unit royalty that removing `libant.a` avoids is a consequence, not a
  reason.
- **Constraints on code:**
  - `CONFIG_ANT_DONGLE_BCD_DEVICE` stays `0x0000` in shipping images: Windows
    caches descriptor verdicts per VID/PID/`bcdDevice` (`usbflags`), and any
    experimental descriptor change must bump it.
  - The single-interface `CONFIG_ANT_DONGLE_MSOS_DESCRIPTORS` option that
    exists today is **not** the composite design: it advertises WinUSB on the
    ANT interface itself, which hides the device from Zwift's libusb0-only
    `ANT_DLL`, so it is default n and set only by `stub.conf` for bring-up
    (`apps/dongle/Kconfig`).
  - `tools/ant_probe.py` asserts the identifiers on the wire; nothing asserts
    the strings.
  - What we will not do: treat the trademark statement in `NOTICE` as
    discharging the USB identity question. It discharges the naming question
    only.
  - Accepted costs: the qualifier on first use in every user-facing text, and
    a USB identity risk that recording does not reduce.
- **Evidence:** [evidence/adr/0003.md](evidence/adr/0003.md) (the module and
  API rename history, the identifier and string reasoning, the composite
  design's gates, the consequences). Related:
  [ADR 0017](#adr-0017), [`../NOTICE`](../NOTICE).

<a id="adr-0004"></a>
## ADR 0004 — Licence: Apache-2.0

- **Status:** Accepted.
- **Decision:** RadiANT is licensed under Apache-2.0. `LICENSE` is the verbatim
  text, `NOTICE` carries attribution and the trademark statement, and every
  source file carries `SPDX-License-Identifier: Apache-2.0`.
  `tools/ant_pages.py`, shared with the sibling `zephyr_aerosense` project, is
  Apache-2.0 for the same reason (that project's relicensing is its own task).
- **Why:** This project implements a patented protocol with no patent pledge
  and no freedom-to-operate analysis. Apache-2.0 §3 is an express patent grant
  from every contributor with a retaliation clause, which MIT and BSD do not
  have at any price. It also matches Zephyr and Garmin's own `ant-wireless`
  host code, gives `NOTICE` defined redistribution semantics (§4(d)) for the
  trademark statement, declines trademark rights (§6), and states the inbound
  licence for contributions (§5). Rejected: MIT/BSD (no patent terms), GPL/LGPL
  (wrong for embedded commercial firmware), MPL-2.0 (per-file copyleft on
  statically linked firmware), dual licensing (no commercial model). Apache-2.0
  protects against contributors' patents, not Garmin's; the underlying patent
  exposure is unchanged.
- **Constraints on code:** `scripts/check_license.py` (CI host-tests job)
  asserts that `LICENSE` is Apache-2.0, that `NOTICE` agrees, and that every
  `.c`, `.h`, `.py`, `.ps1`, `.cmake` and `CMakeLists.txt` carries the SPDX tag
  or is on its reasoned allowlist. `NOTICE` is kept accurate as third-party
  components change. Apache-2.0 protects against contributors' patents only.
- **Evidence:** none. Related: [`../LICENSE`](../LICENSE),
  [`../NOTICE`](../NOTICE), [third-party.md](third-party.md).

<a id="adr-0005"></a>
## ADR 0005 — Extensions live inside the ANT+ network

- **Status:** Accepted, amended by ADR 0007, ADR 0012 and ADR 0016.
- **Decision:** Every RadiANT extension lives on the ANT+ network, address
  `A6 C5`, RF 57 (2457 MHz), and is expressed through these axes, numbered as
  first stated (ADR 0007 makes axis 4 the coded PHY, ADR 0012 builds axis 5
  and corrects one clause, [ADR 0016](#adr-0016) sets the merge rule the window
  count depends on):
  1. new pages within existing device types (receivers skip unknown pages);
  2. new device types (a receiver never opens an unknown type), recorded in the
     public [profile registry](profile-registry.md), claimed by PR, first merged
     wins;
  3. *withdrawn:* longer frames via a "length byte". There is no length field
     in an ANT frame (byte 3 is a control byte), so the axis has no mechanism.
     The number is kept so later axes do not renumber;
  4. a long-range PHY per device type, built as LE Coded S=8 ([ADR 0007](#adr-0007));
  5. adaptive frequency per device type, built ([ADR 0012](#adr-0012)).
  ANT+ compatibility channels never change PHY or frequency.
- **Why:** A second network buys exactly one thing that matters, escape from
  2457 MHz, and costs the whole design its merged receive window: channels on
  one frequency share one hardware window, which is why 32 tracked sensors
  cost sixteen windows rather than 32 (two device numbers per window on nRF,
  `caps.max_addr_groups`). Axis 5 gives the same escape scoped to the types
  that ask for it. Longer payloads are unavailable on either option: no
  non-eight-byte ANT frame has ever been put on the air. Revisit only if
  2457 MHz is shown to be the limit across the board (bench data does not
  support it: [ADR 0012](#adr-0012)), or if a frame with a payload other than
  eight bytes is put on the air and decoded.
- **Constraints on code:**
  - Radio configuration is per operation (`struct radiant_pkt_format` on every
    arm), which is what makes per-channel frequency and PHY free for the
    scheduler.
  - `radiant_sched.c` merges only windows on the same format and RF index.
  - Do not invent a length mechanism for an ANT frame, and do not write a
    profile that assumes one. Tier 4's longer-than-8-byte interop sub-case in
    `docs/testing.md` has nothing to emit.
  - Profiles choose the slowest period the data tolerates. 32 channels at 4 Hz
    with ~400 µs windows is 32 × 4 × 400 µs, about 5 % receive duty; the ~19 %
    in the original record holds only at ~1.5 ms per window (a wide guard).
- **Evidence:** [evidence/adr/0005.md](evidence/adr/0005.md) (the axis-3
  withdrawal and the original context);
  [evidence/spike-b-results.md](evidence/spike-b-results.md) (byte 3 is a
  control byte). Detail:
  [backends.md](backends.md#the-capability-query) (`max_addr_groups`).

<a id="adr-0006"></a>
## ADR 0006 — Security v1 is `X_AUTH` + `X_CONF`; `X_PRIV` is withdrawn

- **Status:** Accepted.
- **Decision:**
  1. v1 security is two per-channel payload transforms, `X_AUTH` and `X_CONF`,
     confined to two hook points in the API layer. Neither touches the address
     path, search, RX filters, the scheduler or the device ID lists.
  2. `X_PRIV`, continuous per-epoch device-number rotation, is **rejected**,
     not deferred.
  3. Identity is a provisioning rule in three tiers: Tier 0, a device number
     random at first provisioning and stable after (the only one on by
     default); Tier 1, re-roll on user action; Tier 2, re-roll at power-up,
     with keyed receivers re-acquiring by trial `X_AUTH` verification.
  4. Descriptor frame 0 INFO bit 3 stays reserved-must-be-zero and the 4-byte
     epoch field stays (`X_CONF` needs the epoch as its key clock), so
     revisiting rotation is format-compatible.
  5. Everything except identity Tier 0 is off by default.
  6. Common-page privacy: page 81 carries serial `0xFFFFFFFF`, page 82 is
     suppressed or zeroed, page 80 reports generic manufacturer, model and
     revision.
- **Why:** Rotation breaks every standard receiver, so it is usable only on
  RadiANT-only types whose population is about zero: an anonymity set of one.
  Five fields still link across a rotation (device and transmission type;
  period, RF and schema id; the event counter; timing phase; INFO bit 3 itself),
  a global 128 s tick makes every node rotate together, and below ~1 Hz a
  clockless receiver cannot learn the epoch at all. Every rotation trigger is
  free except mid-session rotation, which costs the whole address path. A
  page-81 serial leaks more than the device number ever did. What is lost, and
  said: an observer who sees a node twice in one session links the sightings.
- **Constraints on code:** `CONFIG_RADIANT_SEC` is default n; the `zero-cost`
  job in `.github/workflows/release.yml` checks a disabled build carries
  nothing; `radiant_sec.c` contains no call to `radiant_sec_aes_ecb()`.
  `scripts/check_profile_registry.py` pins the decision's wire facts in
  `radiant-security.md` and `radiant-telemetry.md`.
- **Evidence:** none. Specification:
  [radiant-security.md](radiant-security.md) §3.7 and §4.

<a id="adr-0007"></a>
## ADR 0007 — The long-range coded PHY

- **Status:** Accepted, amended by ADR 0016.
- **Decision:** The PHY is compiled in only with
  `CONFIG_RADIANT_PHY_LR_CODED=y` (default n), so an ANT+-only image does not
  pay its arm lead ([ADR 0016](#adr-0016)).
  1. `RADIANT_PHY_LR_CODED` (the old reserved `LR_GFSK` value) is Bluetooth LE
     Coded at **S=8** only, with FEC in hardware. S=2 stays a reserved value in
     the schedule block's coding field with no code behind it.
  2. A RadiANT-authored frame configuration, `RADIANT_FRAME_CFG_LR`, with a
     4-byte address and a real length byte (`RADIANT_LEN_FROM_BODY`), body up
     to 40 bytes.
  3. **Length extension is permitted exactly where the PHY already makes us
     invisible**: on a PHY a stock receiver cannot demodulate. Not "on RadiANT
     device types", not "off RF 57".
  4. ANT+ compatibility channels are permanently excluded from this PHY and
     from length extension. A private-mode switch lands on 1 M / RF 57 and any
     PHY move happens afterwards through the descriptor.
  5. Discovery never moves: the sweep is 1 M, RF 57, the 3-byte search format.
     The one exception is a host opening a keyed slave on another frequency,
     which the sweep follows; nothing may rely on it.
  6. A node's frame stays under 25 % of its channel period at its announced
     rate, enforced by encoder refusal.
- **Why:** Coded PHY buys ~8 dB from FEC already in the silicon for one
  register write, where narrower GFSK buys ~3 dB per halving of bandwidth and
  needs a soft-decision receiver. FEC block 1 is always coded at S=8 (376 µs),
  so S=2 is only 2.1× cheaper, the wrong side of the trade for one format and
  one calibration. A stock receiver does not fail to parse a coded frame, it
  never sees one, which is stronger isolation than any network address. The
  `min_arm_lead_us` the PHY adds is a multi-channel exclusion radius, not slack
  ([ADR 0016](#adr-0016)), so an ANT+-only image must not pay it.
- **Constraints on code:**
  - `radiant/src/radiant_radio_nrf.c` keys `phys[]`, the air lead, the PHY
    switch cost and `format_prepare()`'s mode set on
    `defined(RADIO_MODE_MODE_Ble_LR125Kbit) && defined(CONFIG_RADIANT_PHY_LR_CODED)`.
    Advertised `min_arm_lead_us` with the symbol off: 168 µs (nRF54L15),
    328 µs (nRF52840); with it on, 456 / 616 µs.
  - `format_prepare()` pairs `RADIANT_LEN_FROM_BODY` with the coded PHY only; a
    length-extended **1 M** format owes its own decision record (device-type
    isolation is a weaker argument than physical invisibility, and the 2026-08-11
    interop capture proved harmlessness, not usability).
  - `radiant_profile_sched_coding_implemented()` returns false for rate 2; the
    encoder refuses to announce it.
  - The nRF52840 erratum 191 workaround (high packet error rate on the coded
    PHY) goes with every mode write in `radiant_radio_nrf.c`, and is undone
    before the RADIO returns to another stack (2026-12-26). It is compiled only
    with the coded PHY. Tested on a register model, not yet on air. S=8 bench
    results with an nRF52840 from before this are lower bounds.
  - `t_sync` for S=8 (−30 µs RX, +1 µs TX) and `phy_switch_us` (20 µs) are
    bounded seeds, not measured. The ≥ 6 dB sensitivity gate has not been run.
- **Evidence:** [evidence/adr/0007.md](evidence/adr/0007.md) (the 1 M
  length-extension interop capture, the `t_sync` bounds, the verification
  status). Specification: [backends.md](backends.md#the-long-range-coded-phy).

<a id="adr-0008"></a>
## ADR 0008 — Additive pages on ANT+ device types, and the compat security layer

- **Status:** Accepted. Amended 2026-12-14: unused ANT+ types may be redefined
  as RadiANT V2 (last bullet).
- **Decision:**
  1. Additive pages are permitted on ANT+ device types; modifying an existing
     page layout stays forbidden. Device type `0x79` is excluded permanently,
     because its payload has no page byte.
  2. The compat layer is A a capability beacon, B attested clear broadcast,
     C a private-mode switch and D adding a receiver, using exactly two page
     numbers, the same two in every compat profile.
  3. Confidentiality on a compat channel is a **switch**, not an addition:
     an encrypted copy beside the clear page protects nothing.
  4. Attestation is two tiers, roman-numbered: **Tier I (identity) on by
     default**, a 40-bit CMAC over no payload every `T` (default 20 s,
     decoupled from the data rate, 1.2 % of slots at 4 Hz); **Tier II (data)
     off**, a 48-bit window CMAC over `N-1` messages.
  5. A default compat sensor spends 2.0 % of slots on RadiANT (0.8 % beacon +
     1.2 % Tier I), against the 1.65 % ANT+ already spends on pages 80 and 81.
  6. `private_policy` is `never` / `physical` / `command` / `always`, default
     `never`; precedence is NVM if provisioned, else Kconfig.
  7. The epoch is not broadcast; receivers recover it by forward search.
- **Why:** No standard ANT+ page has a spare byte, so the tag needs its own
  page. The threat model separates accidental collision (an identity question,
  the mainstream case, solved cheaply by Tier I) from eavesdropping (Layer C,
  only where the user owns the receiver); forged-value injection is in neither,
  so the expensive Tier II is off. The epoch is the boot counter on a hostless
  node ([ADR 0009](#adr-0009)), so broadcasting it would be a fingerprint.
  Rejected: a third page number, an over-air policy command (a mute attack),
  per-receiver switching, a mode flip on the same channel. Attestation tiers
  are roman and identity tiers arabic, and no document uses one numeral system
  for both.
- **Constraints on code:** `CONFIG_RADIANT_SEC_COMPAT` is default n and
  depends on `CONFIG_RADIANT_SEC`, zero-cost when off. `radiant_sec_compat.c`
  authenticates bytes and names no page number or field. The domain byte is
  `0x04` (`RADIANT_SEC_DOM_COMPAT_MAC`) with the subtype inside the MAC'd nonce.
  `scripts/check_profile_registry.py` pins the byte-level facts in
  `radiant-security-compat.md` §11 and `radiant-telemetry.md` §2.
- **Evidence:** none. Specification:
  [radiant-security-compat.md](radiant-security-compat.md) §11.
- **Amendment 2026-12-14 (owner): RadiANT V2 of unused ANT+ types.** Rule 1
  ("modifying an existing page layout stays forbidden") does not cover an ANT+
  device type that was never really used in real products and whose design
  proved unsuitable. Such a type may be redefined as a RadiANT V2: same device
  type number, old page numbers, new page content, and no compatibility with
  the old document. ANT+ types for real, widely used profiles (power, heart
  rate, speed and cadence, FE-C, SDM and the rest) stay strictly aligned with
  their ANT+ documents. Each V2 type is listed in
  [profile-registry.md](profile-registry.md#radiant-v2-redefinitions) with the
  reason it qualifies: Dropper Seatpost `0x73` and Suspension `0x74`. Tire
  Pressure `0x30` is the counter-example: real bike sensors broadcast it, so
  it stays stock ANT+. A V2 type that also has a BLE service follows the
  design guideline [radiant-dual-radio.md](radiant-dual-radio.md). That
  guideline covers only RadiANT-defined profiles and excludes the established
  ANT+/BLE pairs. The security model of `0x73`/`0x74` is binding through
  their own specification, [radiant-actuator.md](radiant-actuator.md), not
  through the guideline.

<a id="adr-0009"></a>
## ADR 0009 — The hostless node: one monotonic counter closes both holes

- **Status:** Accepted, amended by ADR 0020.
- **Decision:**
  1. A hostless node persists a `u32` boot counter in NVM, +1 every boot,
     never reset. With no clock it **is** the epoch; with a clock the epoch is
     coarse real time (minutes since a fixed RadiANT date).
  2. `K_dev` is a per-device secret, the identity Tier 0 device-number source,
     generated on the device from its own TRNG on the first boot that finds no
     record ([ADR 0020](#adr-0020)); a factory may still write its own.
  3. The pairing scalar is `KDF(K_dev, "pair" || pair_counter)`, with
     `pair_counter` a second NVM `u32`, +1 per pairing window entered.
  4. **`pair_counter` is advanced and durably written before the public key
     leaves the radio.** If the write fails the node does not enter the
     window. If the boot counter cannot be advanced, no transform enables.
  5. An optional entropy backend is visible to policy only as
     `caps.has_rng`. Scalar precedence: host-supplied (`0xF5`), else the RNG,
     else the KDF; all three advance `pair_counter` first.
  6. The counters live in the node application, not in `radiant`, which still
     only receives an epoch through its API.
- **Why:** A strap has no host to send `0xF3` (epoch) or `0xF5` (scalar), so
  without state that survives a power cycle it can never enable a transform or
  pair safely. Advancing after completion reuses the scalar on every abandoned
  pairing (the common case), which destroys forward secrecy and makes the
  pairing pubkey a stable identifier, an identity Tier 2 leak by the back door.
  Writes are once per boot and once per pairing window, bounded by user
  behaviour, unlike a per-epoch ratchet (not built).
- **Constraints on code:** the counters are never reset independently of
  `K_dev` (a reset counter under an unchanged key repeats a scalar and an
  epoch). Not solved, and stated: rollback of the whole NVM image by someone
  holding the device; nodes with no NVM; inferring elapsed time from a boot
  epoch.
- **Evidence:** none. Specification:
  [radiant-security.md](radiant-security.md) §3.5, §4 and
  §7.4, and [radiant-security-compat.md](radiant-security-compat.md) §11.

<a id="adr-0010"></a>
## ADR 0010 — The bridge is two planes: MQTT for values, Matter for semantics

- **Status:** Accepted.
- **Decision:** The data plane is MQTT over Thread (raw bpm, accumulators,
  RSSI, battery), discovered by Home Assistant through retained MQTT Discovery
  messages; it is normative for values. The control plane is Matter: derived
  booleans ("elevated", "worn") on standard clusters, and actuation through a
  hub or a direct binding; it is normative for first run, because Matter
  commissioning is the household-viable way onto the Thread network. Raw values
  are also published on a manufacturer-extension cluster, as a secondary
  no-broker path. Plain MQTT over TCP; MQTT-SN is rejected (it needs a gateway
  nothing provides). A Matterless MQTT build with out-of-band Thread
  provisioning exists as the small-flash option, not the entry product,
  because it forfeits the Matter first run.
- **Why:** Matter has no heart-rate cluster, and a custom cluster is invisible
  to every controller until someone else's code learns it. MQTT Discovery
  creates a fully formed entity from a retained JSON message with no code
  anywhere. Thread carries no device model, so without Matter the node is
  invisible to Home Assistant, and Matter's QR commissioning is what a
  household can drive.
- **Constraints on code:** nothing goes over the air: the envelope's rule that
  no Matter or Zigbee semantics appear in an ANT frame is absolute. The Matter
  endpoint for a derived boolean declares Occupancy Sensor (Contact Sensor is
  rejected, radiant-bridge.md §8.2) because no honest device type exists. The discovery generator is table-driven off the
  field-type vocabulary.
- **Evidence:** [evidence/adr/0010.md](evidence/adr/0010.md) (the amendment
  that separated "normative for values" from "first run"). Specification:
  [radiant-bridge.md](radiant-bridge.md) §1, §8, §9.2.

<a id="adr-0011"></a>
## ADR 0011 — The bridge rebroadcasts; it is never a router

- **Status:** Accepted.
- **Decision:** On one radio the bridge takes a Thread leaf role only (CSL
  child by preference, then fast-poll SED, then MED) and is refused the Router,
  Leader and Border Router roles and the BLE mesh relay and observer roles. A
  2-in-1 border router needs a second 802.15.4 part on the board, pinned away
  from 2457 MHz (Thread channel 15, 25 or 26), which is a BOM decision. The
  dongle, bridge and border-router RCP configurations are mutually exclusive.
- **Why:** Duty cycle is the wrong metric. An ANT blackout is ~1.3 ms with the
  PHY switch, a full-size 802.15.4 frame ~4.25 ms, so a frame is clipped with
  probability `N (F + B) / P`: about 18 % of full-size frames at eight tracked
  sensors on 4 % duty (derived, not measured). What decides a role is **blast
  radius**: a leaf's misses are absorbed by its own retries, a router's orphan
  other people's devices, and RX cannot be deferred around ANT slots, so a
  router fails as "others cannot reach us". A sleepy role is better for
  coexistence than MED, because it hands the bridge its own receive phases.
  The purpose collision (a border router needs a capable host, and a capable
  host is better served over USB) supports the rule but does not carry it:
  under a no-custom-code constraint the Thread path is the low-friction one
  even when a host is present.
- **Constraints on code:** `apps/dongle_thread/src/main.c` `BUILD_ASSERT`s,
  under `CONFIG_OPENTHREAD`, `OPENTHREAD_MTD=y` with `OPENTHREAD_FTD` unset,
  and refuses `OPENTHREAD_COPROCESSOR`, `OPENTHREAD_BORDER_ROUTER` and
  `OPENTHREAD_BORDER_ROUTING`. `.github/workflows/release.yml` reads back the
  MTD/FTD lines on the Thread MED, SED, MQTT and Matter rows.
- **Evidence:** [evidence/adr/0011.md](evidence/adr/0011.md) (the two
  amendments). Specification: [radiant-bridge.md §7](radiant-bridge.md) (the
  coexistence gate in §7.4).

<a id="adr-0012"></a>
## ADR 0012 — Adaptive frequency: leaving 2457 MHz, slowly and out loud

- **Status:** Accepted.
- **Decision:**
  1. A RadiANT-native node moves once, to a quiet index, and stays. Blind
     frequency-diverse repetition and per-event hopping (CSA #2) are declined.
  2. Default candidates are BLE's advertising channels, RF 2, 26 and 80; the
     descriptor carries any index 0–124.
  3. Selection is one pure ranking function,
     `radiant_profile_freq_select()`, over channel-quality evidence: rank on
     `busy_dbm`, tie-break on floor then lower index, no move without evidence
     for the incumbent, and a 6 dB margin or stay.
  4. A move is announced in-band on page `0x13` with a countdown in
     transmitted messages; receivers act on expiry, counting slots, not
     received messages. Sparse nodes are refused.
  5. Moves are minutes-scale, never automatic back to RF 57, and the
     announcement is not authenticated (revisit if an off-57 actuator type
     appears).
  6. An off-57 window never joins the merged window; discovery never moves;
     ANT+ compatibility channels are permanently excluded.
- **Why:** The mechanism stands and is tested, but **its stated motivation
  is refuted**: loss is flat across 2402, 2426, 2457 and 2480 MHz on the bench,
  so a fixed Wi-Fi interferer is not the cause of the residual loss
  ([evidence/adr/0012.md](evidence/adr/0012.md)). The announcement reuses Layer C's countdown arithmetic so one
  message moves N listeners at once. A node that has moved is not on RF 57, so
  ADR 0005's "a searching receiver still finds every node" does not hold for it: a
  moved node is re-acquired from the descriptor, the sync handoff (page
  `0x12`), or a bounded retry list of at most five indices (last target, the
  three defaults, RF 57), never by multiplying the sweep.
- **Constraints on code:** library code only: no application calls
  `radiant_profile_freq_init()`. `radiant_profile_freq.c` declines to announce once
  `move_at <= msgs + 1` (otherwise the node re-anchors forever and never
  moves), pinned by `radiant/tests/src/test_freq.c` and
  `tools/test_ant_pages.py`; it never calls `radiant_search.c`.
  `radiant_sched.c` refuses to merge windows whose `rf_index` differs
  (`test_an_off_57_window_never_joins_the_merged_one`). With
  `CONFIG_RADIANT_ED_SCAN` off (default) the node-side path has no evidence and
  never moves; with it on, nothing outside `radiant/tests/src/test_ed.c` calls
  `radiant_sched_request_ed()`, so RF-4's ED-scan gate cannot yet measure
  anything. No dB figure is claimed anywhere.
- **Evidence:** [evidence/adr/0012.md](evidence/adr/0012.md) (the failed gate
  and what is still owed). Wire format: page `0x13` in `tools/ant_pages.py`
  and `radiant/include/radiant/radiant_profile_freq.h`.

<a id="adr-0013"></a>
## ADR 0013 — The sweep is the elastic consumer; tracked slots are inviolate

- **Status:** Accepted.
- **Decision:** When `radiant` shares the radio with another stack:
  1. A tracked slot (tracked RX, master TX, and the acknowledged-data reply
     reserved with it as `follow_on_us`) is never shortened, displaced or
     traded by anything `radiant` decides.
  2. The other stack's share comes out of the search sweep, which fills gaps
     and yields.
  3. Elasticity is discovered, not configured: a scan chunk is granted short
     and extended repeatedly, so the yield point is the arbiter's own answer.
  4. Denial (`RADIANT_RADIO_EDENIED` / `RADIANT_RADIO_STATUS_DENIED`) and a
     bound on window length (`caps.max_window_us`) are separate signals and
     never expressed as each other.
  5. The product priority is delivered by shaping the other stack's demand
     (long BLE advertising and connection intervals, a sleepy Thread role,
     late coex request modes, ANT+ suppression while a BLE connection is
     live), because MPSL does not let an application outrank the SoftDevice
     Controller or 802.15.4.
- **Why:** Zwift tears down and rebuilds a background-scan channel every
  4–5 s for the whole session, so "scanning is a bounded pairing state" is
  false and a rule refusing to scan while Thread runs would kill Matter for the
  entire ride. ANT has no retry, so a dropped tracked slot is unrecovered loss.
- **Constraints on code:**
  - Do not bound the sweep's request in `api_post_search_window()` against the
    earliest tracked slot (measured: 2–3 sensors found instead of 5;
    `test_the_scan_keeps_finding_devices_while_another_channel_tracks`).
  - Do not chunk the search dwell (seven `test_search.c` cases).
  - A backend never silently shortens a granted window; it advertises
    `caps.max_window_us`, so search credit matches what was listened to.
  - A denied chunk still counts as "ran" for keeping the sweep's slot, with
    zero dwell credited.
  - A denied tracked window charges the guard but never `RX_FAIL` or the
    search counter; the host sees `EVENT_CHANNEL_COLLISION` ([ADR 0024](#adr-0024)).
  - The combined build is not the default; if the arbiter's own cost exceeds
    +1.5 pp of `loss (exact)` with no second stack, it is abandoned for the
    two-box handoff.
- **Evidence:** the Zwift USBPcap cadence is the load-bearing fact; the
  discovery gate replays it. Detail:
  [backends.md](backends.md#inside-radiant-one-nrf-backend-two-gates),
  [radiant-bridge.md §7](radiant-bridge.md).

<a id="adr-0014"></a>
## ADR 0014 — A second vendor's silicon: what the HAL held, and what it did not

- **Status:** Accepted.
- **Decision:** Keep the HAL's shape; add one capability field
  (`caps.min_filter_hamming_bits`); keep PHY constants per backend. The
  CC2652R backend (`radiant/src/radiant_radio_cc26xx.c`) runs the unmodified
  core: codec, scheduler, channels, search, transfers and serial bridge, with
  no part-number `#ifdef` above the HAL.
- **Why:** The CC26x2 matches addresses with a correlator, and two templates
  one bit apart make it fire on neither, silently (0 frames at 1 bit, 18 at
  4 bits, against 21–24 for a single word). A capability contract can only
  express constraints someone thought to ask about; a second vendor is how
  they are found. PHY overrides copied from another PHY's SmartRF block were
  silently harmful (AGC reference, deviation), and a PHY gate whose
  denominator is "frames it detected" passes a receiver that drops half of
  everything.
- **Constraints on code:**
  - Search pairs set `k` with `k ^ 0xFF` (8 bits apart, an involution) when a
    backend asks for distance; the tracked merge refuses two filters 1 to
    `min_filter_hamming_bits − 1` bits apart (`radiant_rx_filters_separable()`
    in `radiant_radio_hal.h`, scheduler rule 6). cc26xx sets it to 4.
  - Window edges: the cc26xx end trigger stops sync search, so the receiver
    stays `RX_END_SLOP_US` (Kconfig default 500 µs) past `t_close`, declared as
    `caps.rx_close_hold_us`.
  - The RX intermediate frequency is `CONFIG_RADIANT_CC26XX_INT_FREQ`, default
    `0x1000` (1.0 MHz); 0.5 MHz put the ANT signal across DC.
  - Transmit power is real: `apply_power()` with `radiant_cc26xx_txp[]`,
    `caps` −20 … +5 dBm.
  - A PHY gate counts against a paced transmitter's known count
    (`tools/ant_sim.py`), never against frames the receiver chose to report.
  - `tools/ant_ab.py` refuses cross-vendor pairs (rig fields differ); gating
    them needs a deliberate harness rule.
- **Evidence:** [evidence/adr/0014.md](evidence/adr/0014.md) (the A/B/A
  sitting, the sensitivity attempt, the bench notes);
  `archive/benchmarks/2026-11-13-ti-todo/` (the intermediate-frequency fix).
  Detail: [backends.md](backends.md#the-capability-query).

<a id="adr-0015"></a>
## ADR 0015 — CC26xx coexistence: RF-driver scheduling, not a portable gate

- **Status:** Accepted.
- **Decision:** On the CC13x2/CC26x2 the second RF client is Zephyr's 802.15.4
  driver (NCS v3.4.0 has no BLE stack and no DMM for this part). Coexistence is
  a compile-time variant inside the backend plus a custom RF-scheduler policy,
  not a copy of the nRF gate header: command structures are RAM a separate
  processor reads at dispatch, so there is nothing to stage, and
  `RF_scheduleCmd` answers synchronously, so the gate collapses to yes or no.
  - `CONFIG_RADIANT_BACKEND_CC26XX_MULTI_PATCH` swaps the resident CPE patch to
    `rf_patch_cpe_multi_protocol` (mandatory with a second client: the patch is
    fixed for the power cycle).
  - `CONFIG_RADIANT_BACKEND_CC26XX_COEX` selects it, links
    `radiant_radio_cc26xx_arb.c` (the `RFCC26XX_schedulerPolicy` hooks) and
    makes `post_op()` call `RF_scheduleCmd` instead of `RF_postCmd`.
  - Four build arms isolate the costs: 1 none (the floor), 2 `ti_patch.conf`
    (patch alone), 3 `ti_gate.conf` (scheduler, patch held), 4 `ti_coex.conf` +
    `ti_coex.overlay` (the neighbour). The arbiter's cost is arm 3 against
    arm 2, never against arm 1.
- **Why:** On the default policy arbitration is impossible, not weak:
  `RF_verifyGap` refuses to insert anything ahead of 802.15.4's background RX,
  which has no end, so every ANT window is rejected while 802.15.4 receives.
  The patch swap was measured to cost nothing on this PHY (identical best
  score, zero `nRxNok`), but it is kept as its own arm so a PHY regression and a
  scheduling regression cannot hide in one number.
- **Constraints on code:**
  - All four build arms compile and link. Arms 2 and 3 run on hardware; arm 4
    has **never run against a live 802.15.4 peer**, so the forked driver's
    re-post branch has never executed, and no arm-2-versus-arm-3 coexistence
    comparison exists ([evidence/adr/0015.md](evidence/adr/0015.md)).
  - The non-coex path compiles to the same code with or without the coex
    sources present (arm 1's image size does not move).
  - Own commands use `allowDelay = RF_AllowDelayNone`; RX reserves
    `follow_on_us` in its scheduler `endTime`; TX gets `TX_TAIL_SLOP_US`; a
    negative handle is `RADIANT_RADIO_EDENIED`, never `EIO`;
    `RF_EventCmdPreempted` maps to `STATUS_DENIED`, tested before
    Cancelled/Aborted.
  - Under coex, `caps` is patched after `RF_open()`: `min_arm_lead_us` grows by
    a PHY-switch lead (~1414 µs), `min_arm_lead_in_grant_us` is 600, and
    `max_window_us` is ~20 ms. Master bursts cannot chain under coex.
  - The submit hook delegates foreign commands verbatim to
    `RF_defaultSubmitPolicy`, refuses an overlapping `PRIO_NORMAL` (elastic,
    window ≥ 10 ms) own command, head-inserts `PRIO_HIGH`, and treats an own
    command already Aborted/Stopped/Cancelled as absent; the execute hook
    returns `AbortOngoing` only for a foreign running command.
  - The only sanctioned change to the neighbour is the survival fix in
    `radiant/coex154_ti/` (a vendored driver with a re-post branch and an
    `rx_active` flag); `ti_coex.conf` sets `CONFIG_IEEE802154_CC13XX_CC26XX=n`
    so exactly one driver compiles.
- **Evidence:** [evidence/adr/0015.md](evidence/adr/0015.md);
  `archive/benchmarks/2026-11-12-ti-coex-rearm/`, `2026-11-12-ti-lead/`.
  Detail: [backends.md](backends.md#ti-coexistence),
  [testing.md](testing.md#cc26xx-coexistence-build-arms).

<a id="adr-0016"></a>
## ADR 0016 — The merge reach is the arm lead, because the arm lead is an exclusion radius

- **Status:** Accepted, amended 2026-12-22 (who may merge under the cap).
- **Decision:** Merge rule 3's reach is `arm_lead()`: a member must lie within
  the leader's own window extended by `min_arm_lead_us`, not merely overlap it,
  and not within the accumulated union. `could_join_armed()` applies the
  identical test. ANT+-only images advertise the 1 M lead (168 / 328 µs);
  the coded PHY's longer lead comes only with it ([ADR 0007](#adr-0007)).
- **Amendment 2026-12-22:** a bounded member merges only if its expected sync,
  the middle of its window, lies under the cap of rule 4 with
  `RADIANT_SCHED_MERGE_COVER_US` (100 µs, the locked guard) to spare. Before, it
  was enough that its window started under the cap, and its frame could be due
  after the close: about one slot lost per crossing, and every shared slot of
  two sensors that stay 1.9 to 2.0 ms apart. A member left out is served from
  its own window after the leader's. Only the sync has to fit, since `t_close`
  bounds `t_sync` and the receive tail covers the body. It matters where the
  reach is long (MPSL's 24.4 ms, or the CC26x2 coexistence lead with wide
  windows); at a reach of 328 µs a locked pair that far apart never merged.
  On the bench (MPSL), a pair held 2 ms apart: about 593 of 600 packets heard
  per 30 s, against about 475 without it. Not tested next to heavy Bluetooth or
  Matter traffic.
- **Why:** `pass_step()` declares a window `DONE_MISSED` once
  `t_end < now + arm_lead`, so two windows closer than the lead cannot be armed
  in sequence; merging is the only way to hear both. With literal overlap
  (reach about 2 × the 100 µs locked guard) two tracked channels in a band
  `max(0, L − 2G)` wide can neither merge nor be armed, and the later one is
  dropped every period, about 1 % of slots per channel at eight channels and
  invisible at one. Lowering the lead alone is rejected: it shrinks the band
  (to zero on nRF54L15, 128 µs on nRF52840) but keeps the mechanism, which
  returns the day any build advertises a longer lead.
- **Constraints on code:**
  - Rule 4, `RADIANT_SCHED_MERGE_SPAN_MAX_US` (2000 µs past the leader's open),
    is unchanged and bounds the merged span.
  - Cost: up to `arm_lead` of extra receive per merged pair per period
    (~0.07 % duty at 4 Hz, receive current only).
  - Residual, recorded rather than fixed: `caps.max_addr_groups` is 2 on nRF,
    so three tracked channels inside one lead still drop the third
    (`test_three_tracked_slots_inside_one_lead_still_drop_the_third`).
  - `radiant/tests/fake_radio.c` keeps a mutable `min_arm_lead_us`; the
    merge-reach tests use nRF52840's 328 µs because the mock's 200 µs preset has
    no band. The bad-band sweep in `test_sched.c` is the test to keep.
  - An on-air control for this defect must be built from a pre-fix revision;
    raising the lead with `CONFIG_RADIANT_PHY_LR_CODED` cannot reopen the band.
  - Open: whether the rule removes the ~2 s `RX_FAIL_GO_TO_SEARCH` dropouts is
    not discriminated on air.
- **Evidence:** [evidence/adr/0016.md](evidence/adr/0016.md) (verified in ztest
  and on air with 12 tracked channels). Detail:
  [backends.md](backends.md#the-merge-reach-and-why-it-is-min_arm_lead_us).

<a id="adr-0017"></a>
## ADR 0017 — FE-C page 51 is the treadmill incline command; no private page

- **Status:** Accepted.
- **Decision:**
  - FE-C page 51 (`0x33`, Track Resistance) is the incline command for a
    treadmill. The profile is written treadmill-first ("equipment capable of
    adjusting the incline directly should apply the grade") with the trainer
    reading as the fallback, so no RadiANT-private incline page is invented.
    FE-C page 51 grade and FTMS incline set one state member through one tested
    conversion, and the result is read back on the mandatory page 71.
  - A capability bit and its command page move together: FE-C page 54's
    simulation bit (and FTMS's matching feature bits) are derived from the
    entry points the product driver supplies, so a machine with a fixed deck
    clears both and refuses page 51 with a well-formed status rather than
    advertising control it cannot do.
  - The BLE name goes in the scan response: the advertising payload (flags, two
    UUID16s, FTMS service data) leaves 13 bytes, too few for a name. A
    scannable advertiser answers `SCAN_REQ`, which costs radio time against the
    ANT+ masters; that cost is accepted.
  - Amendment to ADR 0003: the application ships no trademarked default name
    (`CONFIG_BT_DEVICE_NAME` defaults to "RadiANT Treadmill" and is exposed for
    the user to change), and no other company's product name appears in a
    default string, a code-comment example or a docs example.
- **Why:** A private page would be invisible to every existing controller. A
  capability bit without its command page makes a controller report the
  machine as broken. Some apps key compatibility off a BLE name, so a
  plausible default name is an invitation to impersonate a product. The
  profile's note that only trainers may support the controllable use case is a
  certification rule, and the certification programme closed on 2025-06-30.
- **Constraints on code:** the page number is in
  `radiant_profile_fec_tx.h` and the decode branch in
  `apps/treadmill/src/main.c`; `radiant/tests/src/test_profile_fec_tx.c` pins
  the grade encoding and the command-status obligation;
  `apps/treadmill/src/treadmill_ble.c` `BUILD_ASSERT`s the 29-byte scan-response
  budget.
- **Evidence:** none. Detail: [device-profiles.md §3.16](device-profiles.md#316-fitness-equipment-fe-c-device-type-0x11),
  [treadmill-reference-design.md](treadmill-reference-design.md).

<a id="adr-0018"></a>
## ADR 0018 — Under MPSL a search must listen through the arm lead

- **Status:** Resolved by ADR 0021.
- **Decision:** This section records the problem and why the rejected
  candidates are rejected; [ADR 0021](#adr-0021) is the fix. The problem: on an
  MPSL build without booking, every fresh grant request is placed the default
  24.4 ms ahead (Thread refuses requests with less than 16 ms of notice), and
  the search hands its grant back at three boundaries per tracked period (after
  the tracked slot, between two 94 ms chunks, before the next slot), so about
  30 % of phases, locked to the tracked slot, are never listened to. A second
  master in that band is not discovered, while time-based dwell credit
  advances every set as if it had heard everything
  ([evidence/adr/0018.md](evidence/adr/0018.md)). The requirement placed on any
  fix: a tracked slot depends on a request placed with full notice, never on an
  extension, and the search is not deaf at fixed phases.
- **Why:** This is not the inherent cost of sharing a radio: it appears with
  no other stack and MPSL refusing nothing. It is RadiANT's own
  choreography, notice × grant boundaries per period, scaling with tracked
  channels rather than with the other stack's load. Candidates: (a) hold the
  elastic grant through the tracked slot (needs extensions, which Thread
  refuses, so rejected in ADR 0021); (b) route tracked frames
  through the search window (breaks ADR 0016's rule 1, rejected); (c) yield one
  tracked slot in K to search (breaks ADR 0013 rule 1, last resort only);
  (d) pipeline the next request, by a second timeslot session (d2, taken) or
  `ACTION_REQUEST` at a grant's end (d1, not taken).
- **Constraints on code:** ADR 0021's fix is built and on by default
  (`CONFIG_RADIANT_GATE_MPSL_D2`, `default y if RADIANT_BACKEND_NRF_GATE_MPSL`,
  `radiant/Kconfig`). MPSL accepts an extension past 100 ms total; the
  100 ms limit is on a single requested length
  ([phase 0c](evidence/adr18-eval/phase-0c.md)). A request in an idle second
  session placed while the first session's grant runs is granted first come,
  first served; a scan must not extend over a tracked start before that start's
  request is placed.
- **Evidence:** [evidence/adr/0018.md](evidence/adr/0018.md) (the full
  measurement and candidate analysis); [evidence/adr18-eval/](evidence/adr18-eval/summary.md).

<a id="adr-0019"></a>
## ADR 0019 — A tracking address the nRF demodulator slips on gets a short hardware match and a CRC-checked repair

- **Status:** Accepted, amended by ADR 0022.
- **Decision:** This decision covers **tracking** windows; the search
  format's own short match is [ADR 0022](#adr-0022)'s. On the nRF RADIO in `Nrf_1Mbit` mode, an alternating bit run of
  about nine bits near the address end costs bit sync by exactly one deleted
  bit. Per receive window:
  1. if no filter's 5-byte address `[A6 C5 dnl dnh dtype]` contains an
     alternating run of `CONFIG_RADIANT_NRF_SLIP_GUARD_RUN` (default 9) bits or
     more, the full 5-byte hardware match is used, unchanged (about 95 % of
     device numbers);
  2. otherwise the hardware matches only `[A6 C5]`, the other three address
     bytes arrive as payload and are compared in software (`t_sync` corrected
     by their airtime), and when the compare fails,
     `radiant_addr_split_repair()` tests whether the received bits are the
     filter's address with one bit deleted; the reconstructed frame is
     delivered only if its CRC verifies.
  Transmitters avoid the problem where they can: a RadiANT master logs a
  warning for a channel ID whose run reaches `RADIANT_ADDR_ALT_RUN_AVOID` (8),
  `tools/ant_identity.py` never generates one, and self-provisioned identities
  redraw ([ADR 0020](#adr-0020)).
- **Why:** The slip happens inside the hardware-matched address or just after
  it, so at a full match the frame is never delivered and cannot be repaired;
  a fixed 2-byte match for every address costs noise matches on clean numbers
  and still fails for numbers whose run joins `C5`'s own `0101`. RX-mode and
  preamble changes would also change sensitivity. The repair changes no RF
  setting, so sensitivity cannot move; a false repair needs 23 address bits
  that are ours with one deletion and a passing CRC (2^-16).
- **Constraints on code:** built as `CONFIG_RADIANT_NRF_SLIP_GUARD`, default
  y. The logic is pure in `radiant/src/radiant_addr_split.c`
  (ztest `radiant_addr_split`) and wired in `radiant_radio_nrf.c`
  (`rx_sw_addr_len()`, the END branch). A merged window with one at-risk
  filter matches 2 bytes for all its filters. Only a single deletion in the
  address is repaired; insertions, body errors and double slips stay lost.
  `CONFIG_RADIANT_NRF_TRACK_HW_ADDR_LEN` (default 5) is a measurement knob.
  Open: at −50 to −60 dBm guarded boards still lose 0.2–1.25 % on runs of
  8–12 bits; whether the threshold should be 8 needs a controlled-level run.
- **Evidence:** [evidence/adr/0019.md](evidence/adr/0019.md);
  `archive/benchmarks/2026-11-07-devnum-rx-loss/`. Detail:
  [ant-radio-link.md](ant-radio-link.md#the-nrf-demodulator-slips-on-long-alternating-runs).

<a id="adr-0020"></a>
## ADR 0020 — `K_dev` is generated on the device at first boot

- **Status:** Accepted.
- **Decision:** This amends [ADR 0009](#adr-0009) decision 2.
  1. On the first boot that finds no `K_dev` record,
     `radiant_node_ident_boot()` draws 16 bytes with `radiant_sec_rng()`,
     provisions them through `radiant_node_ident_provision()` (key before
     counters, each confirmed by read-back), wipes its copy and logs
     `identity provisioned on first boot` once.
  2. Only "never written" triggers it: `RADIANT_NODE_NVM_ENOENT` beside an
     otherwise empty store. Any other load failure, or a set of records only a
     lost record explains, is `RADIANT_NODE_IDENT_EIO` and writes nothing. A
     format marker (`RADIANT_NODE_NVM_KEY_FMT`), written after every other
     record, makes every record mandatory from then on.
  3. Any failure falls back to the Kconfig device number with no transforms,
     logged at error level on every boot. A `CONFIG_RADIANT_PRODUCT_STRICT`
     build stays off the air instead
     ([radiant-security.md §4](radiant-security.md#4-identity-what-replaces-x_priv)).
  4. Node applications link an entropy backend
     (`CONFIG_RADIANT_SEC_RNG_ENTROPY`: CRACEN on nRF54L, the RNG peripheral on
     nRF52840, not CryptoCell). Policy never names a backend; it reads
     `caps.has_rng`.
  5. `apps/trainer` opts out (`CONFIG_RADIANT_NODE_IDENT_SELF_PROVISION=n`) and
     keeps device number 4244 for `tools/fec_ack_sweep.py`.
  6. A draw whose derived number has an alternating run ≥ 8 for any of the
     seven checked ANT+ device types, in either pairing-bit state, is redrawn,
     at most 16 times. On exhaustion the last draw is kept and the boot does
     not fail (about 1 in 10^15). An all-zero draw is never redrawn: it is
     what a failed backend leaves, and it stays an RNG failure. An
     already-provisioned key is never touched and `derive_devnum()` does not
     change, so existing nodes keep their numbers and their paired receivers.
- **Why:** Without on-device generation nothing provisions `K_dev` in the
  field, so Tier 0, the only privacy feature on by default, does not run and
  every unit of a build shares one identity. `K_dev` feeds only on-device derivations (the Tier 0 number and the
  pairing scalar), so a factory never needs to know it; a key generated in the
  chip never exists anywhere else and needs no factory tooling. Re-provisioning
  on a read error would silently orphan every paired receiver.
- **Constraints on code:** `radiant_node_ident_wipe()` (`K_dev` first, then the
  counters, then the marker) is the Tier 1 reset and the way out of `EIO`; a
  delete on NVS is not an erase. A full flash erase re-rolls the device number
  (accepted). The flash and RAM cost comes from
  `CONFIG_RADIANT_SEC_RNG_ENTROPY=y`, not from the self-provision symbol, so a
  product that does not self-provision drops that line too. Dongles get their
  epoch and scalar from the host and do not enable `RADIANT_NODE_IDENT`.
  `test_every_combination_of_present_records` checks all 32 record sets.
  Checked on an nRF54L15 DK; the nRF52840 entropy path is build-verified only.
- **Evidence:** [evidence/adr/0020.md](evidence/adr/0020.md) (flash and RAM
  cost, bench verification). Specification:
  [radiant-security.md](radiant-security.md) §4; code
  `radiant/src/node/radiant_node_ident.c` (`records_consistent()`).

<a id="adr-0021"></a>
## ADR 0021 — On MPSL, tracked slots are booked a period ahead in a second session

- **Status:** Accepted, amended 2026-12-22 (decision 7, and decisions 8 to 15
  added), 2026-12-23 (options 17 and 18) and 2026-12-26 (decision 19).
- **Decision:** This resolves [ADR 0018](#adr-0018). It is built and on by
  default on every MPSL gate build (`CONFIG_RADIANT_GATE_MPSL_D2`).
  1. The MPSL gate opens two timeslot sessions. The core **books** each
     committed operation (a tracked window or a transmit) about a period
     ahead, placed with full notice in whichever session is free, while a scan
     chunk runs in the other; the scan runs up to a small gap
     (`CONFIG_RADIANT_GATE_MPSL_D2_GAP_US`, 3000) before the booked instant and
     the operation is armed into its booking at the in-grant lead. A booking has
     no op id, callback or terminal, so the HAL's one-operation rule stands.
  2. A frame-bearing tracked window releases its grant early through the grant
     handoff.
  3. After a run of refused extensions the gate skips extensions for a while.
  4. A two-state stack policy, OPEN or CONTENDED, keyed on the
     extension-refusal run, sets the scan placement lead: 3 ms
     (`..._D2_SCAN_LEAD_US`) and 16 ms beside a contending stack
     (`..._D2_CONTENDED_LEAD_US`, the measured knee beside OpenThread).
  5. A booking carries a dithered ~10 ms scan tail, armed in-grant, which closes
     the band after each tracked window; a refused tailed booking is placed
     once more at plain length.
  6. Requests reach MPSL oldest first; a bounded window is booked before it is
     armed; a committed operation within 2.5 ms of the air an earlier one holds
     joins that booking (the R1 join) and is armed into its grant; a refused
     joined booking is re-placed at plain length, so it costs the joiner, never
     the earlier slot.
  7. A window that a burst may follow also books the burst's air
     (`burst_tail_us`). Beside one neighbour it leaves that air out only when
     the neighbour's own air, plus one 2.5 ms session gap, would overlap it.
     With two neighbours within an arm lead both sessions are wanted, so a
     whole lead is kept clear, as before (`burst_clear()`, amendment
     2026-12-22).
  8. **Added 2026-12-22:** a booking is made no earlier than it has to be.
     This changes "about a period ahead" in decision 1. `book_ahead()` leaves
     an operation for the pass after the armed one if it can still be placed
     with a full arm lead plus 2 ms then: always behind a bounded operation,
     and behind a scan chunk only while another booking waits. The notice MPSL
     gets for such a booking falls from up to a period to, at the least, the arm
     lead (24.4 ms by default). In return the second session stays free for the
     sweep, and a neighbour's next slot is posted before the booking beside it
     is made.
  9. **Added 2026-12-22:** with more operations inside one lead than
     sessions, a booking also takes in the operation that follows it
     (`join_ride()`), however far apart the two are. A session is free for the
     next request only once the operation it carries has run, and that request
     needs a whole lead, so the third of three could not be booked and was lost
     every period until the phases drifted apart. One request stays under 30 ms
     (`RADIANT_SCHED_JOIN_MAX_US`) and off air another booking holds. The cost:
     the grant is held between the two frames, up to about 24 ms that neither the
     sweep nor another stack gets; a refused longer request costs the rider,
     not the slot in front, only if MPSL answers in time to place a shorter one.
     On the bench, at a held phase of 12 to 14 ms, the scheduler lost 6 to 12
     slots per run instead of 37 to 51 (three runs each).
  10. **Added 2026-12-22:** the rule in decision 7 counts only the instants
     that are known. It also left the burst's air out beside a neighbour near
     *now*, since that one might be back a period later, when the booking ran.
     Bookings are now made about a lead ahead (decision 8), so such a neighbour
     is over before the burst, and with one near now a booking a period ahead is
     hardly ever made. The scan tail keeps the check. In the scheduler simulation
     (three tracked channels and a sweep) 80 % of commands get through at the
     first attempt instead of 74 %; the bench result is under decision 11.
  11. **Added 2026-12-22:** a booking that carries operations of more than one
     channel also holds the air of a burst on any of them (`burst_end()`). It
     asked for the join alone, or, led by a neighbour that has no bursts, for
     that one's needs, so a burst beside a neighbour within about 2.5 ms ended
     after packet 0 or 1 on every slot the two share. Not if an operation
     outside the booking is in the way, or past the 30 ms of a joined request.
     In the same simulation 87 % get through at the first attempt, and 91 %
     instead of 51 % with the neighbour 1.3 to 2.2 ms behind. The cost: a longer
     request beside such a neighbour, which MPSL may refuse more often.
     On the bench, commands answered with every fix, against a build without
     decisions 9 to 11 and the [ADR 0016](#adr-0016) amendment: at random phase
     292 of 302 (97 %) against 240 of 261 (92 %); with a treadmill held 2 ms
     after an aero panel 212 of 218 (97 %, three runs) against 8 of 30 (one run).
  12. **2026-12-22 (owner approved):** a burst's air is given up for no neighbour that
     can be carried with it. This replaces the neighbour rules of decision 7
     (`burst_clear()` is gone) and the last limit of decision 11.
     (a) An operation of another channel inside the burst's air is taken into
     the booking, as a joined one is, for a transmit that starts a burst too.
     The air is left out only if the request would pass 30 ms, or reach air
     another booking holds. (b) A window that ends less than an arm lead before
     a transmit is booked first, and the transmit rides that booking or takes
     the other session. Before, the transmit was armed at once: the window lost
     its slot for nothing, and as it was still pending the transmit's booking
     left the burst's air out. While two phases held, that was every command (a
     tire at pairing, 1.3 ms after another of the same period).
     In the scheduler simulation, five tracked channels as on that bench: at the
     phase of the bench 99 % of commands get through at the first attempt
     instead of 24 %, at random phases 99 % instead of 48 % (with a sweep, 54 %).
     The other channels lose fewer slots while commands are sent (1.3 to 2.3 %
     instead of 1.7 to 3.4 %), and as few as before when none are. The cost: a
     channel whose slot lies inside the burst's air loses it to a burst that
     now runs in full (6.8 % instead of 2.2 % at 8.8 ms after, a burst about
     every 0.6 s), and requests beside a neighbour are longer, which MPSL may
     refuse more often. **Not tested** on air.
  13. **2026-12-22 (owner approved):** packet 0 of a slave's burst waits a period rather
     than cut into another burst (`CONFIG_RADIANT_BURST_GIVE_WAY`, selected by
     `CONFIG_RADIANT_GATE_MPSL_D2`). Bursts to two masters of one period, given
     in the same period, interleave. With the second master 1.3 to 1.8 ms behind
     the first, our packet 0 to it is due in the first's acknowledgement window
     (2190 us after its beacon, against 3500 to 4000 us after the first's). The
     transmit won, the window was MISSED, that transfer failed, and both were
     sent again at the same phase; on the air the first master's acknowledgement
     also covered packet 0 at the second. Near 3 ms the same happens with packet
     1, and again one packet interval (3110 us) later. Now such a packet 0 is
     not sent: it goes in its master's next slot, by when the other burst is
     over. It is judged from the receive window the running exchange waits in and
     the transmit that follows it (`gives_way()`). The wait, and any other packet
     0 that was not sent, uses one of the five retries; before, the transfer
     ended there.
     In a simulation of the whole stack with two modelled masters, 89 phases
     from 0.2 to 9 ms: neither command failed at 80 phases instead of 0 in the
     MPSL gate's shape, and at 77 instead of 47 without a gate. The gate's model
     is harsher than the bench, where 8 of 8 got through at 2.6 to 2.9 ms without
     this; and from about 4 ms it loses the second master's slots with and
     without it, not explained. The cost: the
     second command arrives a period later, also at some phases where the two
     fitted between each other, and its slave does not hear its master's beacon
     in the slot packet 0 takes. Not helped: 2.1 to 2.3 ms, where the second
     master's beacon covers our packet 0 to the first on the air. On the bench
     (2026-12-22, the Thread dongle and two tires at 4 Hz, one preset to both),
     20 of 20 were taken: 8 at 1.4 to 1.65 ms, 6 at 2.9 to 3.1 ms and 6 at 4.2
     to 4.4 ms. Before, 0 of 4 were at 1.2 to 1.5 ms. **Not tested** on air: 2.1
     to 2.3 ms.
  14. **2026-12-22 (owner approved):** a tracking slave listens to its master's frame
     before it sends packet 0 of a transfer. This is in the shared core, on
     every backend, with no option. Packet 0 was armed ahead, for the projected
     reply slot, and took the channel's tracked window's place, so the slave was
     deaf in that slot. When the master opened an exchange there, packet 0
     (`0x82`) went out where the acknowledgement (`0xD2`) was due, and both
     transfers were lost. Measured at 120 Hz over 34 s with a sniffer: of 180
     openers 93 were answered `0xD2` and 83 `0x82`, and none of those 83 was
     acknowledged; the master counted 85 wrong acknowledgements. Now the window
     runs as in any slot. After a broadcast from the master packet 0 goes 2190
     us after the frame as heard. An exchange opener is answered and its
     exchange received, and packet 0 waits for the next slot. A window that ran
     and heard nothing sends packet 0 at the projected instant, as before. It is
     posted when the window ends, not from the frame: a transmit posted there
     would end a window shared with another channel's acknowledgement. Rev 5.1
     says the same of a slave's acknowledged data: sent "immediately after a
     message is received from the master", and not at all after GO_TO_SEARCH,
     which now ends a waiting transfer.
     A slot let pass unsent is not one of the five retries: Rev 5.1 sec 5.4.3
     counts packets that fail to transmit, and a component that answers in
     several slots running would use them up. It has a bound of its own, 16
     slots, after which the transfer fails, so a master that opens in every slot
     is always answered and the slave's host is always told. This also replaces
     the count in decision 13 while the channel tracks, and the slave now hears
     its master's frame in the slot packet 0 takes.
     The cost: the receiver is on for one tracked window per packet 0, a slot
     not heard is reported as EVENT_RX_FAIL while a transfer waits (it was not
     reported at all), and 704 B of flash on a plain nRF52840 stick, with no
     RAM. On the MPSL gate packet 0 goes into the tracked window's own grant, as
     acknowledged data does. After a window that heard nothing, the grant may
     already be given back; packet 0 then waits a slot. Not changed: a searching
     channel still sends on its old grid. On the bench (2026-12-22, a USB stick
     and a 120 Hz dropper seatpost, 34 s): 0 of 263 openers were answered `0x82`,
     where it was 36 of 239 with the old stick and the same seatpost.
  15. **2026-12-22 (owner approved):** a master's own next slot is chosen with the lead of a
     transmit, not of a receive (`caps.min_arm_lead_tx_us`, only with
     `CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD`). The gate places a receive 24 ms
     ahead and a transmit 3 ms ahead, and the scheduler knew both. The ANT layer
     used the 24 ms twice: for the first slot after an inbound burst, and for the
     slot packet 0 of the master's own burst or acknowledged data goes in, while no
     beacon is sent. At 120 Hz that is slot 5 after the beacon and slot 4. In 34 s
     with an over-the-air sniffer, a 120 Hz dropper seatpost on RadiANT and BLE
     (nRF52840) was silent to slot 5 after 131 inbound bursts, and to slot 4
     before its own transfers 130 times. The same application without MPSL did it
     once. 44 of 81 queries went unanswered, against 4 of 232 without MPSL.
     Now it is slot 2 after a three-packet burst, and slot 1 for its own.
     Its own burst then takes the slot its beacon is already staged for. MPSL holds
     that request and cannot take it back, so with `CONFIG_RADIANT_GATE_MPSL_TX_GROW`
     the request serves the burst's packet 0, and the burst's follow-on is asked for
     when the grant starts, as a beacon's is. While the gate has withdrawn the short
     lead, both use the full one, as before.
     The cost: packet 0 has the notice of a beacon, so a stack that refuses short
     notice can refuse it, and the transfer then fails; and if the beacon's slot is
     too near for packet 0, that slot goes empty. Not changed: a slave, a build
     without the adaptive lead, and waking from standby, which still takes the full
     lead. On the bench (2026-12-22, same test): no silence to slot 5 in 170
     bursts, 15 of 150 queries unanswered, median answer 100 ms instead of 151.
     With decision 14 in the stick, 9 of 186. Beside a Bluetooth connection, idle
     to 50 writes/s, every one of 54 commands was answered. **Not tested:** a long
     run.
  16. **Accepted 2026-12-22 (owner).** A tracked window may be placed on the
     short lead too, in `CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD_RX` (default n;
     on in gear changer images on MPSL, in no other).
     A slave of a 120 Hz master posts its next window one period, 8.3 ms, ahead,
     and the gate wants 24.6 ms for a receive. So it hears one slot in three at
     the best, and after a transfer of its own it is deaf for four or five slots.
     That is when the master answers, two slots later. With the option a window
     that the full lead would cut or miss needs 3.6 ms, as a transmit does, and
     the slot after a transfer is chosen with the same lead.
     Not while any channel searches: windows in every 8.3 ms slot would leave the
     search no air, so then the full lead stays. Sixteen refused windows withdraw
     the short lead for both, for two seconds, and so does a contending stack such
     as Thread. Four, the transmit's limit, says little here: a window's request is
     several times longer, and Bluetooth refuses more of them at any notice.
     Windows and transmits are counted apart, but one granted short-lead request
     of either kind ends both counts (text corrected 2026-12-23; it said "sixteen
     in a row", and the code always did this). The counts look for a stack that
     refuses short notice as such, and a grant is evidence against one. So on a
     device that also sends a 120 Hz beacon, its granted beacons keep the lead
     while many windows are refused. Counting each kind strictly by itself was
     tried in simulation and left out: it withdraws the lead where only Bluetooth's
     timing is in the way, and the device then hears and sends less
     ([evidence](evidence/adr/0021.md)).
     The cost: the receiver and the crystal run in every slot of such a master
     instead of one in three, and MPSL is asked for about 6 ms of each 8.3 ms, so
     another stack finds less free air. What Bluetooth has already placed still
     wins. Not solved: a device that is also a 120 Hz master, with its own beacon
     less than about 4.5 ms after the tracked one, hears nothing on either lead,
     since the beacon's lead then takes the window's slot (simulated only).
     On air, two gear changers on nRF52840 with Bluetooth on: grouping by buttons
     worked in 6 tries of 6, and in 1 of 6 without the option. The answer's
     openers acknowledged went from 3 of 105 to 20 of 45. A Bluetooth lever's
     200 presses all shifted at an unchanged median of 73 ms, and the adverts heard
     did not drop. **Not tested:** the nRF54L15, the Thread dongle, and the power
     cost.
  17. **2026-12-23 (owner ruling 104: allowed as an option, off by default).** A
     held request keeps its 1 ms retry beside a waiting one
     (`CONFIG_RADIANT_SCHED_HELD_RETRY_ALWAYS`, default n, in no image).
     A request the arbiter refused twice over is held, and
     `radiant_sched_recheck_at()` tells the owner's thread to try it again after
     1 ms. The pass that held it ends there, so the request of a second channel is
     left neither booked nor held. For that one the function answered "only the
     50 ms tick helps", and the held one waited too. A gear changer with two
     channels then sent nothing for up to 183 ms in simulation, and a slave at
     120 Hz gives up after 67 ms.
     With the option the held retry's instant stands, and its pass serves every
     request. It cannot spin. A refusal moves the instant on by 1 ms, and when a pass stopped
     at the other request and did not try the held one, the next is 1 ms from now,
     not at once.
     The cost: while the arbiter goes on refusing, up to 1000 passes a second
     instead of 20, as with one channel today; each runs with interrupts off. In
     simulation, a press a second, the rear's thread ran 303 to 346 passes a second
     instead of 269 to 332, for all its work. No RAM.
  18. **2026-12-23 (owner ruling 104: allowed as an option, off by default).** A
     search goes on past an exchange it cannot acknowledge
     (`CONFIG_RADIANT_SEARCH_PAST_UNANSWERED`, default n, in no image).
     On the gate the frame that ends a search always comes too late for its
     acknowledgement. When it is a burst's packet 0 or acknowledged data the core
     drops it, tracks its slot, and tells the host nothing. Packet 0 is repeated
     every 3.74 ms with the same bytes, so that slot may be none of the master's.
     With the option such a frame is passed over, as if it had been missed. The
     channel stays in the search until a broadcast, or an exchange it can answer.
     Two other forms were tried in the same simulation. *Telling the app* (a
     callback; the app then searches again) did as well (5 %), but every app has to
     handle it, a USB host could learn of it only by an event code that ANT does
     not have, and the wrong slot is still tracked until then. *Passing over only
     what may be a repeat* (nothing heard for 4 ms before it) did worse (13 %): a lost
     packet 0 makes its repeat look like the first.
     The host sees what ANT describes: searching until a message comes, then
     tracking. A receive-only channel owes no acknowledgement and is not affected,
     nor is a background scan.
     The cost and the risk: a master that sends only exchanges is acquired up to
     1 s later, after which the next one is taken as without the option
     (`API_SEARCH_PAST_US`); the search holds the receiver, and air another stack
     wants, for that time. A held command waits as long. 16 B of RAM per channel.

     **Before either option is on in an image** (owner ruling 104) it needs a
     bench set beside Bluetooth and the owner's approval. The set is listed in the
     evidence record. Both are simulated only. The simulated gate refuses a second
     channel's requests more strictly than MPSL does, so the gain is overstated.
     In simulation with the app's own ways round off, option 17 took the presses
     lost while awake from 18.1 % to 1.9 %, and option 18 those from standby from
     23 % to 5 %. With the app's own ways on, neither changes the result.

  19. **2026-12-26:** a master's reply window is not given up for another
     channel's transmit one arm lead behind it. That transmit is first booked,
     from the same pass, and then needs no lead (`arm_next()`, `tx_cut()`). The
     booking had been left to this pass (`book_can_wait()`), which armed the
     transmit at once instead. With the second of two masters of one period 26.6
     to 27.05 ms behind the first, the first heard none of its slave's frames.
     If the booking is refused, all is as before. In the scheduler, not the gate,
     and only with `caps.booking`. Simulated
     (`test_two_masters_by_phase`). **Not tested** on air. ADR 0024 decision 6
     keeps masters away from that phase by itself in most cases; this is for a
     phase the application chose, and for periods that drift past it.

  A 45-minute soak of decisions 1 to 11, three tracked components and the sweep,
  heard 581 to 600 of about 600 packets per 30 s and lost one packet to our own
  scheduler. **Not tested:** next to heavy Bluetooth or Matter traffic, where
  MPSL may refuse the longer requests of decisions 9 and 11 more often.
- **Why:** Under Thread, MPSL refuses extensions and grants requests placed
  with a full lead, so a tracked slot can only
  depend on a request placed with notice. A second session lets that notice run
  while the scan's grant is live. Left out: (a) a held grant (needs
  extensions), (d1) an `ACTION_REQUEST` chain (the scan tail closes the same
  boundary with no new request path), a third session (not needed).
- **Constraints on code:**
  - HAL additions, compiled out unless `RADIANT_BACKEND_NRF_GATE_MPSL`:
    `caps.booking`, `caps.min_arm_lead_elastic_us`, `RADIANT_RX_ELASTIC`,
    `radiant_radio_book()`. `CONFIG_RADIANT_GATE_MPSL_D2` selects
    `CONFIG_RADIANT_SCHED_BOOKING`.
  - `CONFIG_MPSL_TIMESLOT_SESSION_COUNT` must be one higher than without D2,
    because MPSL flash sync takes a session from the same pool; with the count
    one short the gate's second open succeeds and the first flash write fails
    `-ENOMEM`. `radiant_radio_nrf_gate_mpsl.c` `BUILD_ASSERT`s it, and the BLE
    product Kconfigs default the count to 2 with D2
    ([gotchas.md](gotchas.md#mpsl-session-count)).
  - Every high-priority `ACTION_END` clears the RADIO vector's pending bit if
    the timeslot took the radio: otherwise a RADIO interrupt latched at END
    and taken after the timeslot closes asserts MPSL (69:108)
    ([gotchas.md](gotchas.md#mpsl-assert-69-108)).
  - `place_one()` clears `want_place` only for the request it sent
    (`place_seq`): MPSL can refuse it, and the handler put a shorter one in its
    place, before the call returns. Clearing that one too lost the session
    until reset (in 1.3.0; fixed 2026-12-22).
  - Known limits: a window inside the earlier channel's acknowledged-reply
    exchange cannot be served; a transmit leads no join or ride, except with a
    burst's air (decision 12), so a receive within ~6.6 ms behind a master
    transmit is refused; a request deferred for the other session can be
    overtaken by a younger one. Three tracked operations within one lead are
    covered by decision 9. Six windows
    5.5 ms apart still lose the last, at the 30 ms limit.
- **Evidence:** [evidence/adr/0021.md](evidence/adr/0021.md) (the stage
  corrections and the 69:108 investigation);
  [evidence/adr18-eval/summary.md](evidence/adr18-eval/summary.md),
  [d2.md](evidence/adr18-eval/d2.md), phases
  [3a](evidence/adr18-eval/phase-3a.md), [3b](evidence/adr18-eval/phase-3b.md),
  [3c](evidence/adr18-eval/phase-3c.md), [4](evidence/adr18-eval/phase-4-fix.md);
  `archive/benchmarks/2026-11-15-assert-69108/`. Detail:
  [backends.md](backends.md#booking-under-mpsl).

<a id="adr-0022"></a>
## ADR 0022 — On nRF and cc26xx, the search matches every device number in one window

- **Status:** Accepted.
- **Decision:** `CONFIG_RADIANT_SEARCH_SHORT_MATCH` is default y on every nRF
  and cc26xx image (`radiant/Kconfig`); this replaces ADR 0019's "the search
  format is not touched" scope line. A search window matches `[A6 C5]` in hardware and takes
  `devnum_lo` from the first received byte, so the sweep is one set and every
  dwell hears every device number. A backend opts in with
  `caps.filter_wildcard_dev`; a `radiant_rx_filter.wild_last` filter asks for
  any value in the last address byte and `radiant_rx_event.wild_value` reports
  it. `radiant_search.c` then uses one set with one filter. The 24-bit images
  are `apps/dongle/long_match.conf` and `apps/dongle_ti/ti_long_match.conf`,
  built by hand (no CI job, by decision).
- **Why:** With a 3-byte match the nRF steps through 32 sets of 260 ms, so a
  device is listened for once every 8.3 s: in the Zwift captures that is ~0.3
  sightings/s against a Garmin stick's 2.6–4.9/s. The CRC still covers the whole on-air address, so
  a corrupted `devnum_lo` cannot become a device. The cost is noise matches
  (~10/s more CRC failures, all dropped before the search), which in a search
  window only delay the next real frame. The four gates pass on nRF and on TI,
  and the default covers every nRF image (MPSL, Matter, nRF5340 net core,
  nRF54L15), including images without gate runs of their own
  ([evidence/adr/0022.md](evidence/adr/0022.md)).
- **Constraints on code:**
  - On nRF only search windows are short-matched; tracking keeps ADR 0019's
    rule. On cc26xx `nSwBits` is fixed per `RF_open()`, so the 16-bit sync word
    applies to tracking too (the remaining three address bytes are compared in
    software) and the received wild byte feeds the software CRC.
  - A wild filter is never slip-repaired (no expected byte).
  - `test_wildcard_crc_failure_is_not_a_device` pins the CRC rule.
  - Open: on the MPSL gate with several pinned channels the scan heard almost
    nothing in one Zwift capture; that is scan airtime under tracking
    (ADRs 0018 and 0021), not this decision.
- **Evidence:** [evidence/adr/0022.md](evidence/adr/0022.md) (gates, TI bench,
  Zwift acceptance); `archive/benchmarks/2026-11-11-scan-rate/`,
  `2026-11-12-gate3/`, `2026-11-12-ti-wildcard/`. Detail:
  [ant-radio-link.md](ant-radio-link.md#wildcard-search-one-window-on-a-short-match),
  [backends.md](backends.md#the-capability-query).

<a id="adr-0023"></a>
## ADR 0023 — `0xF7 MESG_RADIANT_DIAG`: a request-only, paged diagnostic message

- **Status:** Accepted.
- **Decision:** `0xF7` from the reserved RadiANT block is `MESG_RADIANT_DIAG`.
  1. Request-only: `MESG_REQUEST [page, 0xF7]`, page in the channel byte;
     never emitted unsolicited, so a host that never asks sees an unchanged
     byte stream. An absent page answers `INVALID_PARAMETER_PROVIDED`.
  2. Every page is 36 bytes: page, structure version 1, flags (bit 0: a field
     reads "not measured"), backend id (0 null, 1 nRF, 2 cc26xx, 0xFF fake),
     then eight u32 LE counters.
  3. Counters wrap, never saturate; readers diff a before/after pair. Fields
     documented as worst-since-boot are levels and are not diffed.
  4. "Not measured" is `0xFFFFFFFF`, never 0.
  5. Pinned at version 1: a field's meaning never changes; a new meaning is a
     new page or a reserved field, never a version bump.
  6. Core pages mean the same on every backend; backend pages come from one
     hook, `radiant_radio_diag_get()`, with a fixed index table.
  7. Zero cost when off.
  - 0xF6 keeps its own layout for loss accounting; it carries
    `uart_rx_overruns` at [32..33] and every build answers 34 bytes, an
    unmeasurable optional field reading `0xFFFF` and real counts clamping at
    `0xFFFE`.
- **Why:** Without it the always-compiled `radiant_api_stats`,
  `radiant_sched_stats` and `radiant_search_stats` are reachable only through
  logs and a debugger, and a debugger connect wipes the CC2652R's SRAM;
  bench-only patches remapping 0xF6 would be rewritten for every question. A paged, fixed-length, request-only
  message costs one id of four reserved and never moves an offset.
- **Constraints on code:** built behind `CONFIG_RADIANT_DIAG_COUNTERS`
  (default n) and, on the dongles, `CONFIG_ANT_DONGLE_DIAG` (default n,
  depends on the 0xF6 health counters). The layout is in
  `radiant/include/radiant/radiant_diag.h`; pages are built by
  `radiant_ant_diag_page()` (`radiant/src/ant_api/radiant_ant.c`) and answered
  by `apps/common/ant_serial_bridge.c`; `tools/ant_diag.py` reads them. The
  wire description is generated from `protocol/ant_wire.yaml`.
- **Evidence:** [evidence/adr/0023.md](evidence/adr/0023.md) (context, field
  history, the dated amendments for pages 9-12 and the 0xF6 field and
  sentinel). Specification: [backends.md](backends.md#diagnostic-counters-0xf7),
  [ant-serial-protocol.md](ant-serial-protocol.md).

<a id="adr-0024"></a>
## ADR 0024 — Contended tracked slots alternate the loser, and a scheduler drop is a collision

- **Status:** Accepted, amended 2026-12-22 (decision 5) and 2026-12-26
  (decision 6, on air the same day on one chip:
  [bench](evidence/bench/2026-12-26-two-masters-ble.md); decision 7, not on air).
- **Decision:**
  1. **Alternate the loser.** `radiant_sched.c` keeps `s.lost_mask`: a
     channel's bit is set when its bounded receive expires behind, or is cut
     short by, another bounded operation, and cleared when it is next armed.
     `turn_candidate()` in `arm_next()` lets the earliest bounded receive give
     way to a later flagged one when serving the earliest first would leave the
     later one's expected sync behind the earliest's close plus the lead;
     `want_preempt()` skips the flipped-back case (`s.turn_yield`, counted as
     `turn_yields`). Neither channel loses two contended slots in a row.
  2. **A scheduler drop is a collision.** A tracked window ending `MISSED`,
     `ABORTED` or `DENIED` with nothing heard takes the
     denial accounting (`radiant_channel_on_slot_denied()`: the clock advances,
     the guard grows, the miss run does not) and raises
     `EVENT_CHANNEL_COLLISION` (0x09) instead of `RX_FAIL`. Only a window armed
     and run to its close empty counts toward search. Collisions share the
     denial bound, `RADIANT_CHANNEL_DENY_TO_SEARCH` (16). A denied master
     transmit stays silent. A master transmit slot our own scheduling skipped
     (`MISSED` or `ABORTED` while the channel is tracking) raises
     `EVENT_CHANNEL_COLLISION` too, in place of `EVENT_TX`, and still counts in
     `slots_missed`; a `FAILED` one (the backend refused it) stays silent
     (amendment 2026-12-07).
  3. **A listening master posts its next transmit from its turnaround's
     completion** (`api_sched_done()`, `API_SLOT_MASTER_RX`), as a slave
     re-posts its next window, so the scheduler's pass in that same
     completion sees it before it can commit the radio to another channel's
     transmit up to a period away (amendment 2026-12-07). The payload and the
     transmit power are taken at the turnaround's close; a host write or 0x60
     after it reaches the slot after next, as a write after the pump's post
     always did. Not for `MASTER_TX_ONLY` (its completion precedes
     `EVENT_TX`) or a secured master (the pump posts it under `api_lock`).
  4. 0xF7 page 11 carries the scheduler contention counters, including
     `slots_collided` and `turn_yields`; `slots_denied` (another stack) and
     `slots_collided` (our scheduling) stay separate.
  5. **On a booking backend (MPSL) the earliest window does not give way once it
     is booked** (amendment 2026-12-22). The later one is served after it from
     the other session. Giving way made the later channel lead a union that lay
     in neither booking, which our own bookings refused, every period. An
     earliest window that is not yet booked gives way only to one whose expected
     sync comes before the radio can be re-armed after its close
     (`rx_tail()` + `book_lead()` + the dispatch slack), not within a whole arm
     lead.
  6. **A master opens clear of our other masters** (amendment 2026-12-26). A
     master opened with no start offset, beside open masters whose period has a
     common divisor of 8 ms or more with its own, sends its first slot in the
     middle of the widest gap they leave, up to one period later than it would
     alone (`place_master()`, radiant_channel.c; the bare-metal light, which places its
     two channels itself, is built without it). All our masters run from one
     clock, so a pair of one period keeps for good the phase it starts with (periods
     that are only related can drift, by the rounding of a slot to whole microseconds:
     8190 beside 273 counts, 9 us every quarter of a second). A few
     milliseconds apart, one of the two lost its reply window or its slot in
     every period. An offset the application gives is kept to the count.
     Alternating the loser, as in 1, would still cost each of them half its
     slots, where a clear phase costs neither anything. Rev 5.1 sec 5.2 lets the
     master choose the moment: it first looks for a place where it does not
     interfere, then transmits every period. The cost: 296 to 424 B of flash with
     decision 19 of ADR 0021, no RAM, 128 B of stack during the open.
     Not covered: periods with no such divisor drift through each other and
     share the loss while they cross (8182 beside 8192 on MPSL: about 40 slots in
     every 820 cost one of the two its slot or its reply window); periods one
     count apart cross for a minute and a half, about every half hour; slaves,
     whose phase is their master's.
  7. **After two misses in a row, one window looks further** (amendment
     2026-12-26). A tracking slave's window is its measured guard, 25 µs wider a
     miss or denial, at most 400 µs. That covers a clock, not a master that moves:
     heart-rate strap #11625 sends each frame that follows a watch's request 92 µs
     early, four or five in a row, every 10.8 s. In 12 of 22 such rounds our window
     lost it for 8 slots and went to search. So the window after exactly two misses
     reaches 400 µs further on each side, unless more than two windows of the run
     were denied (`guard_core_us()`); a channel with the fast-beacon offset keeps its
     own rule. In a model, 11 searches in 23 rounds become 1. Not tested on air. The
     cost, also from the model: 1 µs of receive time a slot at 5 % loss, 33 µs at
     30 %; that window is refused more often beside another stack, and is then asked for
     again, three times at most. It also opens 400 µs earlier: beside Bluetooth, a
     sensor 1350 to 1750 µs behind the strap no longer fits the same receive window
     and can lose that one message. Data, and the rules compared: `archive/benchmarks/2026-12-26-strap-jumps/`.
- **Why:** When two windows can neither merge nor both be armed, the earliest
  always won, so the later channel lost every period until drift parted them,
  and eight such losses sent it to search: FE-C, which carries Zwift's
  commands, lost runs of eight. Garmin's stick reports its own scheduling
  losses as collisions. The FE-C crossing loss that prompted it is on the air
  (no receiver hears those frames), so this decision guarantees
  only that whatever makes a pair unservable alternates and is reported, and
  can no longer send a channel to search on its own.
- **Constraints on code:** ADR 0016's rule 4 stays one-sided (the cap counts
  past the leader's open), so an earlier channel can merge in behind a later
  leader; a symmetric cap was measured worse. The MPSL booking path still books
  earliest-first, so with a sweep running, two overlapping windows that cannot
  merge (different RF channels) do not alternate: the earlier is booked first and
  the later loses every slot. This is an open limit, older than the amendment.
  Tests:
  `test_two_unservable_slots_alternate_the_loser`,
  `test_d2_two_unservable_slots_alternate_the_loser`,
  `test_three_tracked_channels_latch_none_out`,
  `test_a_scheduler_dropped_slot_is_a_collision_not_an_rx_fail`,
  `test_scheduler_collisions_never_send_a_channel_to_search`,
  `test_a_missed_master_slot_reposts_with_no_pump_at_all`,
  `test_a_filtered_master_collision_never_reaches_the_host`,
  `test_a_listening_masters_next_slot_is_posted_from_the_turnaround_close`,
  `test_two_masters_the_faster_one_sends_every_slot`,
  `test_two_masters_are_both_served_whenever_the_second_opens`,
  `test_four_masters_are_all_served`,
  `test_a_master_opened_beside_another_takes_the_middle_of_its_gap`.
- **Evidence:** [evidence/adr/0024.md](evidence/adr/0024.md) (the `DENIED`
  amendment, ztest and bench verification);
  `archive/benchmarks/2026-11-17-fec-crossing/`,
  `2026-11-22-denied-slots/`. Detail:
  [backends.md](backends.md#the-merge-reach-and-why-it-is-min_arm_lead_us).

<a id="adr-0025"></a>
## ADR 0025 — A power proxy instead of a meter, and an LF-anchored timebase that lets the HFXO go

- **Status:** Accepted.
- **Decision:** Every option is default n except the MPSL arm guard, which
  applies to every MPSL build. TI standby is not built. **Every current quoted
  for this decision is an estimate**: there is no current meter on the bench.
  1. `CONFIG_RADIANT_POWER_DIAG` adds the global `radiant_power_diag`
     (`RPD1`, version 1, 0x58 bytes of u32, layout pinned by `_Static_assert`),
     published under a seqlock every second and read over SWD by
     `scripts/jlink_peek.ps1`; `tools/ant_power_est.py` prices it per
     component with a cited datasheet current. Not a 0xF7 page, because a
     battery node has no host link.
  2. `CONFIG_RADIANT_NRF_LP_STATS` adds `radiant_nrf_lp_stats` (`RPL1`; 0x5C
     direct, 0x74 MPSL), a separate symbol because the first struct is pinned.
  3. `CONFIG_RADIANT_NRF_LOW_POWER` releases the HFXO and stops the radio
     TIMER in idle gaps, keeping time on the LF counter (GRTC on nRF54L,
     RTC1 on nRF52840), and wakes in two LF-tick edges: request the HFXO, then
     start the cleared TIMER by (D)PPI on a known tick. LF crystal only.
  4. On the MPSL gate the timeslot START is the wake: MPSL owns the crystal
     (`XTAL_GUARANTEED` kept), and the backend restarts its TIMER from the GRTC
     at each START.
  5. Every MPSL build carries the arm guard: `gate_grant_gen()` is odd only
     while a timeslot loans the radio, and `program_tx/rx/ed` write registers
     under PRIMASK only if the claim's generation is still live, else fail
     ETIME.
  6. TI: radiant's own `RFCC26XX_hwAttrs`; `CONFIG_RADIANT_CC26XX_XOSC_HF_RELEASE`
     (default n) lets the RF driver release the 48 MHz crystal between slots,
     enabled only in `radiant/samples/hr_transmitter/ti_lowpower.conf`.
- **Why:** Without this option the nRF backend's only timebase is a TIMER
  clocked from the HFXO, so a 4 Hz node keeps the crystal and nRF54L CONSTLAT
  on for >98 % of every period: ~811 µA estimated, ~97 % of it those two terms. With the option on
  the estimate is ~36–41 µA. A board with no meter needs a proxy to show
  the saving at all.
- **Constraints on code:**
  - `RADIANT_NRF_LOW_POWER` depends on `CLOCK_CONTROL_NRF_K32SRC_XTAL` and
    `!NRF_GRTC_TIMER_SOURCE_LFLPRC`, and refuses at run time on the wrong LF
    source. It sleeps only when the next operation is beyond the wake lead +
    LF overhead + `RADIANT_NRF_LP_KEEP_ON_US` (3000), never within
    `RADIANT_NRF_LP_LINGER_MS` (1000) of enable or a `PRIO_NORMAL` acquire. A
    late anchor or wake fails the operation and never transmits late.
  - TIMER anchors come only from LF compare events: a GRTC capture taken while
    the CPU sleeps returns a stale value
    ([gotchas.md](gotchas.md#grtc-capture-stale)).
  - `RADIANT_NRF54L_MPSL_CONSTLAT_HOLD` is default n: MPSL's own acquire covers
    the timeslots.
  - `XOSC_HF_RELEASE` is refused at compile time in images with an ANT host
    link, on the cc2652p_dongle and on coexistence builds.
  - Regression guard: `test_idle_without_near_op_requests_no_hfxo` with its
    positive control (`radiant/tests/backend/src_lp/`).
  - Accepted residual: a TI receiver sees a small excess of last-bit errors and
    RX_FAIL from a low-power nRF transmitter (G1, owner pass).
- **Evidence:** [evidence/adr/0025.md](evidence/adr/0025.md) (baseline, gate
  table, H3); the 2026-11-18 power-gate results in
  [evidence/bench/2026-11-18-power-gates.md](evidence/bench/2026-11-18-power-gates.md);
  [evidence/spike-lp-clock-results.md](evidence/spike-lp-clock-results.md);
  `archive/benchmarks/2026-11-18-*`, `2026-11-19-*`. Detail:
  [backends.md](backends.md#low-power-timebase-and-the-power-proxy),
  [battery-builds.md](battery-builds.md), [bench-runbook.md](bench-runbook.md)
  ("Power without a meter").

<a id="adr-0026"></a>
## ADR 0026 — Device provenance: the decision gate, and the rule for provisional values

- **Status:** Accepted.
- **Decision:**

  | # | Decision |
  |---|---|
  | 1 | A dual-profile trainer serves provenance on `0x0B`; its FE-C channel carries no provenance page |
  | 2 | FE-C-only devices and the treadmill share FE-C slot 3 three ways (page 71, on-request pages, provenance): unchanged while provenance is idle; round robin while pending, so page 71 waits at most 14 messages |
  | 3 | `0x0B` cap: one provenance page in any four slots, never back to back, and never leaving fewer than two page `0x10` in four; worst power-page gap 0.749 s against a stated 1.00 s ceiling |
  | 4 | The tick latch rides events the device already has, with no timer of its own (measurement update; while a session is open and updates pause, a transmit event; before signing; before a settings change) |
  | 5 | Default-on in `apps/trainer` and `apps/power_meter` on nRF54L15 and nRF52840 (provisional; fallback nRF54L15 only) |
  | 6 | FE-C floor 4 s (provisional), `0x0B` floor 2 s, default T 16 s |
  | 7 | `_SESSIONS` default 2 with section 12.1.10's admission rule (provisional) |
  | 8 | Failure budgets and policy windows are reference figures (provisional; `F` 16, `R` 64, `F_dev` 64, and the rest listed in section 12.5) |

  Values marked provisional are confirmed or moved by bench phase C, which
  amends this section. `apps/scale` and `apps/smart_trainer` (simulated
  source) also default provenance on (`RADIANT_SEC_PROVENANCE` in their
  Kconfig).

  **The rule for provisional values:** each is a Kconfig default or a verifier
  policy value, never a wire field and never inside a frozen vector. A vector
  that depends on one carries it as an explicit input. A move that would touch
  a frozen vector or section 12's wire format goes to the owner.
- **Why:** The stock-receiver ride showed `0x0B` clean at 12.5 % and 25 % of
  slots with no head-unit dropout, while the spike's FE-C hook (no fairness)
  never sent a provenance page under Zwift's ~1.3 s commands. Heart rate is not
  a target (its 7-bit page byte cannot express `0xE0`–`0xFF`). Provenance and
  compat are mutually exclusive on a channel in v1 (one client seam), refused
  at init.
- **Constraints on code:** the slot-3 fairness (F1–F5) and the `0x0B` rules
  (C1–C5) are specified in [radiant-provenance-spec.md](radiant-provenance-spec.md) §12.3.11
  and §12.3.12 and pinned by their tests; section 12.5 lists every provisional
  value and its kind.
- **Evidence:** [evidence/adr/0026.md](evidence/adr/0026.md) (the ride, the
  build sizes);
  [evidence/provenance-bench-results-20261201.md](evidence/provenance-bench-results-20261201.md).
  Specification: [radiant-provenance-spec.md](radiant-provenance-spec.md) §12;
  [provenance-manufacturer-guide.md](provenance-manufacturer-guide.md).

<a id="adr-0027"></a>
## ADR 0027 — The hobby Matter release commissions with the test DAC and the default passcode

- **Status:** Accepted. Amended 2026-12-13: the MCUboot signing key too.
- **Decision:** The published Matter image of `apps/dongle_thread` (built with
  `CONFIG_CHIP_FACTORY_DATA_NONE=y`) uses CHIP's test Device Attestation
  Certificate and the default passcode 20202021, on purpose and visibly:
  `CONFIG_ANT_DONGLE_TEST_MATTER_CREDENTIALS` is derived (`def_bool`) from the
  CHIP choice so it cannot be left off; the image warns on every boot; the
  release check refuses the symbol, `CHIP_FACTORY_DATA_NONE=y` or
  `CHIP_FACTORY_DATA_USE_DEFAULT_CERTS=y` unless the row says
  `accept_test_matter_credentials: "true"`; `apps/dongle_thread/README.md`
  tells the user. The image that ships with MCUboot (the XIAO nRF54LM20A) is
  signed with MCUboot's default ed25519 key, `root-ed25519.pem`, for the same
  reason: there is no manufacturer to hold a private key. The release
  workflow pins that key and the ed25519 type.
- **Why:** The target has no display, no label and no console a user can open,
  so a per-device passcode would be unreadable. The passcode works only in the
  15-minute commissioning window while the fabric table is empty; later
  administrators are added through windows an existing administrator opens.
  The bridge exposes sensors only, whose values are unauthenticated ANT+
  anyway, and the test DAC proves nothing nobody relies on. Anyone can sign
  an image with the default MCUboot key, but delivering it needs
  administrator rights on the fabric (to point the board at an OTA provider)
  or the debug port, and either already lets them replace the firmware. A
  stable key means every shipped board takes every later release. CHIP's own
  controllers commission it once told to trust the test PAA; Home Assistant,
  Apple Home and Google Home behaviour is **not verified** on this bridge.
- **Constraints on code:** reopen the decision for an actuator endpoint, a way
  to show a code, distribution beyond hobbyists or certification, a major
  controller refusing test-attested devices, or a reported hijack. Reversing it
  is deleting the `accept_test_matter_credentials` line. Changing the MCUboot
  key strands every board already shipped on its version, and they need a
  reflash over the debug port. The MQTT image carries no Matter credentials.
- **Evidence:** `archive/benchmarks/2026-12-05-matter-ep-freeze/`.
  Detail: [matter-bringup.md](matter-bringup.md).

<a id="adr-0028"></a>
## ADR 0028 — Matter endpoint identity is frozen at first release

- **Status:** Accepted.
- **Decision:** The bridged-endpoint UniqueID and the bridge store's names and
  format numbers are frozen at the first published Matter image.
  - `key = UniqueId::StableKey(devnum, devtype, trans_type)`, FNV-1a 64 over
    (devnum low, devnum high, device type, transmission type).
  - Derived (rule output) UniqueID: `%016x` key + `%02x` field id, 18
    characters. Measured: the same 18, then `t` and `%02x` field type, 21
    characters. Lowercase hex, zero-padded.
  - Store keys under `br`: `br/brd_cnt`, `br/brd_ids`, `br/brd/<index>`
    (`BridgedDeviceV2`), `br/ver` (record format **2**), `br/brd_ep_hw`
    (endpoint high-water mark), `br/brd_ep_mk` (its marker, **1**).
- **Why:** Controllers key entities, history and automations on the UniqueID
  and endpoint id; changing either re-identifies the device and orphans its old
  entities. No published image predates the current scheme, which passes on
  air (`archive/benchmarks/2026-12-03-matter-create-debounce/`).
- **Constraints on code:** `apps/dongle_thread/tests/matter_storage` pins all of
  the above with golden vectors generated from `ff4e1c17`'s own code;
  `BridgeStorageManager` takes names and version from `StorageLayout`
  (`apps/dongle_thread/src/matter/bridge_storage_codec.h`). Any change to
  `StableKey()`, `Format()`, a key name, the record layout, `kCurrentVersion`
  or the marker ships with a boot-time migration; a failing vector means
  "write the migration", never "update the vector". No version bump during
  beta. A re-rolled device number makes new entities (accepted).
  Boot (`RadiantMatter::StoreStartup::Classify` in
  `apps/dongle_thread/src/matter/bridge_storage_codec.h`, called from
  `BridgeStorageManager::CheckStoreVersion()`) refuses the store, writes
  nothing and keeps the bridged endpoints off when `br/ver` holds a value
  other than 2, cannot be read, or has a length other than one byte, or when
  `br/ver` is missing while other `br/` keys exist. Only a store with no `br/`
  keys at all is initialised (`br/ver` = 2). So the migration a format change
  needs is a deliberate edit to `Classify` plus a converter.
- **Evidence:** `archive/benchmarks/2026-12-03-matter-create-debounce/`,
  `archive/benchmarks/2026-12-05-matter-ep-freeze/`. Detail:
  [radiant-bridge.md §8.6](radiant-bridge.md#86-what-the-bridge-stores-and-what-boot-does-with-an-unreadable-store), [matter-bringup.md](matter-bringup.md).

<a id="adr-0029"></a>
## ADR 0029 — Any network key, with a RadiANT-native address

- **Status:** Accepted. Amends ADR 0002 (its network-key bullet).
- **Decision:**
  - The known-key table stays limited to permitted sources. Today that is the
    ANT+ key `B9 A5 21 FB BD 72 C3 45` → `A6 C5`.
  - Every other key is accepted (`NO_ERROR`) and mapped by a RadiANT-native
    function designed here and published in
    [ant-radio-link.md](ant-radio-link.md#the-radiant-native-address-for-every-other-key-inferred-design-adr-0029)
    (`radiant_net_addr_native()`): CRC-16/CCITT-FALSE over a fixed domain
    string, a seed byte and the key, re-seeded until the address is not
    reserved (`A6 C5`, `00 00`, `FF FF`, within Hamming distance 3 of `A6 C5`,
    or a poor sync word).
  - The native address is **RadiANT-to-RadiANT only, never interoperable with
    Garmin ANT devices**, frozen once released, and **never adjusted toward or
    compared against Garmin emissions**. The never-fit rule is unchanged.
  - User-entered key→address pairs observed from owned hardware stay out of
    scope; the licence question stays deferred, as in
    [sdk-ant-contract.md](sdk-ant-contract.md).
  - A network key is not security. The address is two bytes and anyone can
    compute it from the key: it separates networks, it does not hide them.
    Privacy is the RadiANT security layer's job (ADR 0006).
  - The search sweep hears one address by default: network 0's if keyed, else
    the lowest keyed network's. A search on a private network beside a keyed
    ANT+ network 0 acquires nothing there (it is told so once, in the log;
    a background scan there still hears the sweep's address, as a keyless one
    always did); the sweep re-initialises only when the address it should
    hear changes.
  - `CONFIG_RADIANT_SEARCH_MULTI_ADDR` (default **n**, compiled out) lets the
    sweep take turns, one set each, on the distinct addresses that have a
    searching channel (at most `_MAX`, default 2). Each address keeps its own
    cursor, frequency and seen entries, and a frame reaches only channels on
    its address. With one such address it is the single-address sweep; with
    two, each gets half the sweep, so ANT+ discovery slows while a private
    search is open. Off by default because a host that keeps one open all the
    time (Zwift's network 1/2 scans) would pay that for the whole session.
- **Why:** A host that keys a private network got `INVALID_PARAMETER_PROVIDED`
  and had no recovery, while a Garmin stick accepts any key. Between RadiANT
  devices the address only has to be agreed, not Garmin's, so a published
  function of our own gives private networks without touching the clean-room
  line. Zwift's startup keys (`e8e432681d5647c5` on network 1, zeros on
  network 2) are now accepted; it still finds its sensors on network 0, and
  those keys no longer re-initialise the ANT+ sweep.
- **Constraints on code:** `radiant_ant_network_address_set()` is the only
  place a key becomes an address. The function and its vectors
  (`test_the_native_address_matches_its_frozen_vectors`) are frozen: a failing
  vector means the code broke, never "update the vector". A/B work against
  `libant.a` uses the ANT+ key, the only key both map alike. The 0xF6 reply
  counts native keys at [34..35]; `key_rejects` [10..11] now counts only
  malformed requests. ADR 0005 is untouched: RadiANT's own extensions stay on
  `A6 C5`.
- **Evidence:** unit tests in `radiant/tests/api` (vectors, the reserved rule,
  Zwift's three keys with one re-init, re-key, RF declaration). On-air
  RadiANT-to-RadiANT and Garmin non-interop: pending the bench sitting.
- **Amendment 2026-12-09 (owner ruling): published keys.**
  - Measuring the on-air address of a key Garmin **publishes** (its public
    network-keys page) from owned hardware is permitted. It is one measurement
    per published key, not a fit: fitting Garmin's function from samples, and
    measuring unpublished keys, stay forbidden.
  - The known-key table now holds three published keys: ANT+ → `A6 C5`, the
    public network key `E8 E4 21 3B 55 7A 67 C1` → `5B 25`, and ANT-FS
    `A8 A4 23 B9 F5 5E 63 C1` → `3B A3`. Method and runs are in
    [ant-radio-link.md](ant-radio-link.md#known-keys-measured-2026-12-09).
    The Garmin developer key is not in the table: the USB-m given it stays on
    the public network, so its address is unknown.
  - The all-zero key maps to `5B 25`. ANT does not accept it (Garmin's page
    calls it invalid), and a USB-m given it stays on the public network.
    Zwift writes it on network 2, so that scan is the public network, as on a
    real stick.
  - A network with no key installed is on the public network (`5B 25`), as
    Rev 5.1 sec 5.2.5 and 9.5.2.7 describe. It still counts as unkeyed for
    the sweep: the sweep never prefers it over a keyed network, and once any
    key is installed an unkeyed channel is offered what the sweep hears, as
    before. With no key anywhere the sweep is on the public network and an
    unkeyed channel declares its RF.
  - The native function's reserved set now also excludes `5B 25`, `3B A3`
    and their Hamming-distance-3 neighbours. This landed before any release
    carried the native function, and no frozen vector moved.
  - A/B work against `libant.a` may use any of the three known keys.
  - Evidence: unit tests (`test_the_published_keys_map_to_their_measured_addresses`,
    `test_an_unkeyed_slave_searches_the_public_network_on_its_own_rf`, the
    reserved rule), full CI twister list green (20,187 cases, 58 scenarios).
    On air, Pro Micro (nRF core backend) against the Garmin USB-m at RF 66,
    both directions: public, ANT-FS, all-zero and unkeyed network 0 all
    interoperate (28–43 broadcasts of ~40–48 sent, first at ~0.25 s, the same
    as a same-window ANT+ control); a private key still hears 0 both ways.

<a id="adr-0030"></a>
## ADR 0030 — Provenance crypto suites and large-object carriage

- **Status:** Accepted (owner ruling 2026-12-09). Phase 0 (spec, registry)
  and phase 1 (suite-shaped firmware) are built. Phase 2 (large-object
  carriage, Kconfig default n) has its core, op 6, BLE kind-5 segments and
  the host reassembler built; the ANT transfer-channel burst sender, the
  host burst receiver and the transfer benches are not. Phase 3 measured
  ML-DSA-44 and ML-KEM-768 on test images (evidence); the end-to-end
  experimental suite (test backend, `0xF0` verifier, two-board run) and the
  SLH-DSA spike are not built.
- **Decision:**
  - **P-256 stays the production algorithm**, kept reliable and efficient.
    Post-quantum algorithms are tested, never written into the spec or into
    production code, until a later owner ruling chooses one. The owner's
    confidence in ML-DSA-44 is limited (published theoretical attack work),
    so any choice today would be speculative.
  - **Threat and scope.** A quantum computer that runs Shor's algorithm
    recovers a P-256 private key from its public key, one key at a time.
    Every key is public, so the target is a root (a whole manufacturer),
    not one device: migration goes roots and batches first, device keys
    last. The concern is forward-only: live races must verify correctly
    after P-256 falls. Forgeries for races finished before a break do not
    matter, so archival signatures and re-signing history are out of
    scope.
  - **One suite byte, algorithm-neutral.** Certificate byte 0 (it was
    "version", always `0x01`) names the suite. `0x01` is P-256 and its
    objects are byte-identical to before. `0x02`–`0xEF` are reserved for
    future production suites, `0xF0`–`0xFE` are experimental (a production
    verifier always rejects them; only test images and test tools use them),
    and `0x00` and `0xFF` are reserved. A v1 receiver already rejects any
    byte 0 other than `0x01`, so nothing is bumped
    ([beta: structure versions stay at 1](radiant-provenance-spec.md#1213-certificate-and-batch-certificate)).
  - **A request selects a suite.** GET_CERT payload byte 0 and GET_STATEMENT
    payload byte 0 (both reserved before) carry a selector: `0` asks for
    the device's own suite, any other value names one. A device answers a
    suite it does not hold with NOT_SUPPORTED detail 1, which is what a
    device without selectors already answered for that byte.
  - **Each suite signs under its own labels**: byte 31 of every signing
    label carries the suite id (no label text is longer than 30 bytes), and
    suite 1 keeps the table's bytes unchanged. A signature cannot be
    replayed across suites. The session KDF label is not a signing label
    and never carries a suite.
  - **Mixed fleets need nothing from the devices.** The device never
    verifies a signature; a suite is a property of its certificate, and the
    verifier accepts a set of suites. Registry roots and batches get an
    optional `"alg"`; a production registry carries only `"p256"`.
  - **Large-object carriage**, algorithm-neutral, for objects up to about
    16 KB (a PQ signature is 2.4–17 KB). Object lengths are `u16`, objects
    travel in segments of at most 256 B with a segment bitmap driving
    resends (a lost burst costs one segment), over BLE in the existing
    envelope and over ANT as outbound bursts on a **short-lived dedicated
    transfer channel**, so FE-C and power head units never see a burst; a
    new acked `0xF6` op from the reserved range requests segments. Bursts
    on the shared channel stay forbidden (12.3.1) and would need bench
    evidence with Garmin and Zwift listening. **Suite 1 never uses it:**
    every suite 1 object stays on the existing page and BLE formats.
  - **Production status.** Suite-shaped firmware and `u16` lengths are in
    production code with no behaviour change. Large-object carriage is
    behind `CONFIG_RADIANT_SEC_PROVENANCE_LARGE_OBJ` (default n) and stays out
    of release images until a non-P-256 suite exists. Experimental suites
    exist only in test images and test tools.
  - Approving this decision is the owner ruling ADR 0026 requires for a
    section 12 wire reservation.
- **Why:** nothing on the wire, in the registry or in the firmware named an
  algorithm, every object size was a literal and objects were capped at
  190 B, so a second scheme meant rewriting the core. The suite byte and the
  segment carriage make a later scheme a backend, a suite number and a table
  entry, and let P-256 boards and boards on a newer scheme verify side by
  side under one registry. Testing candidates now, off the production path,
  tells us what they cost on our SoCs before anyone has to choose.
- **Constraints on code:** `struct radiant_sec_prov_suite`
  (`radiant/include/radiant/radiant_sec_provenance_crypto.h`) is the only
  place a suite's sizes and key operations live; the core takes every object
  length and signature offset from `radiant_sec_prov_device_suite()`, and a
  static assert keeps every page-carried object at 190 B or less. The
  frozen vectors in `tools/vectors/provenance/set1/` never change for this.
  `tools/ant_provenance.py` and `tools/ant_provenance_trust.py` are the
  production verifier and accept suite 1 and `alg` `"p256"` only.
- **Evidence:** [evidence/adr/0030.md](evidence/adr/0030.md) (the candidate
  list, the NCS v3.4.0 survey with file references, the phase 1
  measurements). Specification:
  [radiant-provenance-spec.md](radiant-provenance-spec.md) §12.1.3 (suites),
  §12.1.13 and §12.3.16 (large-object carriage).

<a id="adr-0032"></a>
## ADR 0032 — nRF transmits 1 Mbit/s frames with BLE's modulation

- **Status:** Accepted 2026-12-24.
- **Decision:** `CONFIG_RADIANT_NRF_TX_BLE_1MBIT` is default y on every nRF
  build. A 1 Mbit/s transmit runs the RADIO in `Ble_1Mbit` (±250 kHz) instead of
  `Nrf_1Mbit` (±160-170 kHz). The frame's bits, bit rate and timing stay the
  same. Receiving stays in `Nrf_1Mbit`, the mode that stock sensors use, and
  the coded PHY is not affected. `=n` gives the old mode.
- **Why:** the stock receivers measured need less power for the same loss, and a wider signal
  suits a pre-certified BLE module: the simulated 6 dB bandwidth is 670 kHz
  against 460-480 kHz, where the US rule for digital modulation asks for 500 kHz.
  The decision rests on reception alone. The 6 dB bandwidth has **not been
  shown**, and the decision did not wait for it. On 2026-12-25 a tinySA could not
  judge it. Band edges, harmonic and power density were close to BLE's, but the
  restricted bands' absolute limits were not measured
  ([record](evidence/bench/2026-12-25-spectrum.md)).
- **Limits, set before the runs, for each stock stick:** `Ble_1Mbit` needs no more
  than 1 dB extra power at the upper end of the 95 % interval; the estimated
  strong-signal loss is no more than 2 points worse; beside Bluetooth, late and
  denied transmits are no more frequent than for `Nrf_1Mbit` frames in the same
  run.
- **Results** ([record](evidence/bench/2026-12-24-ble-default.md)). Every limit passed
  on both sticks, Stick 2's power beside Bluetooth only in a repeat. Power is the
  extra that `Ble_1Mbit` needs for 5 % loss, strong is its strong-signal loss minus
  that of `Nrf_1Mbit`. Negative is better, and the brackets are 95 % intervals.

  | Run (2026-12-24, 12 min) | Garmin USB-m | ANT Stick 2 |
  |---|---|---|
  | R1: Feather, no Bluetooth: power | -2.12 dB [-3.45, -1.15], pass | -2.99 dB [-4.77, -1.34], pass |
  | R1: strong | -0.41 points [-1.27, +0.40], pass | +0.21 points [-0.41, +1.00], pass |
  | R2: Feather, Bluetooth connected (MPSL): power | -2.58 dB [-3.56, -1.57], pass | unclear, see below |
  | R2: strong | +0.00 points [-1.00, +1.03], pass | -0.21 points [-0.86, +0.42], pass |
  | R2b, R2 repeated for Stick 2: power | -3.50 dB [-4.17, -2.87], pass | -3.37 dB [-4.05, -2.62], pass |
  | R2b: strong | -3.29 points [-5.20, -1.48], pass | -2.67 points [-4.47, -1.00], pass |
  | R3: nRF52 DK (nRF52832), no Bluetooth: power | -3.23 dB [-3.99, -2.51], pass | -3.52 dB [-4.10, -2.96], pass |
  | R3: strong | -1.84 points [-4.09, +0.20], pass | -1.43 points [-3.27, +0.44], pass |

  - **Late and denied transmits:** none in either mode in any run (1462 to 1464
    frames a mode), pass. In R2 and R2b the Bluetooth link was up for 100 % of the
    run.
  - **Stick 2 received too well in R2 to judge its power:** its 5 % point for
    `Nrf_1Mbit` came out at -22.9 dBm, outside the 0 to -16 dBm that the method
    needs. R2b was fixed before it ran to decide Stick 2 only.
  - **An Edge and a watch,** each paired to `hr_transmitter` on the nRF52 DK in the
    default build, read steady nearby and in the next room. The owner watched them;
    dropouts were not counted.
  - The comparison of 2026-12-16 ([record](evidence/bench/2026-12-16-ble-modulation.md))
    gave the same direction for the Garmin: -3.35 dB [-3.96, -2.80] with the
    Feather sending and -3.65 dB [-5.37, -1.91] with the nRF54L15 DK. Two nRF
    receivers needed 2.48 to 2.93 dB less. It found acknowledged data, bursts and
    arrival time unchanged. Over both days the Garmin's figure is 2.12 to 3.65 dB
    less (six runs), and Stick 2's 2.99 to 3.52 dB less (three runs, without R2).
  - **This is two stock sticks, one Edge, one watch and one room.** Acknowledged data
    and bursts were not run beside Bluetooth or from the nRF52832.
  - **The nRF5340 network core** had a quick check on 2026-12-25 with one Garmin stick
    close by, two minutes a mode at each power: at 0 dBm no message lost in either
    mode, at -20 dBm 3 of 488 in `Ble_1Mbit` and 7 of 488 in `Nrf_1Mbit`
    ([log](../archive/benchmarks/2026-12-25-nrf5340-ble-mode/README.md)).
  - **Untested on air in `Ble_1Mbit`,** though the default covers them:
    - the nRF52810, nRF52805, nRF52811 and nRF52820. The nRF52810 and nRF52805
      ran only in emulation on an nRF52832, and not in this mode
      ([record](evidence/bench/2026-12-16-nrf52-small-parts.md#not-checked));
    - an nRF54L under MPSL. The records have the nRF54L15 DK sending this mode
      without MPSL only; R2 and R2b cover MPSL on the nRF52840;
    - the nRF52832 under MPSL: R3 had no Bluetooth;
    - `CONFIG_RADIANT_NRF_LOW_POWER`, on an nRF54L or any other part.
- **Constraints on code:** a build or measurement that means the narrow mode says
  `CONFIG_RADIANT_NRF_TX_BLE_1MBIT=n`; it never relies on the default
  (`radiant/samples/spectrum_tx`, whose image reports the RADIO's MODE register;
  `tools/tinysa_compare.py` refuses the wrong one). The option changes the
  transmit's own copy of the format in `radiant_radio_nrf.c`, never the memo that
  the receive path shares. `radiant/tests/backend` sets the symbol by hand, so its
  suites must follow this default; `radiant.backend.nrf_1mbit` covers the option
  off.
