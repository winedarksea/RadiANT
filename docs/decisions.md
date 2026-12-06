# Architecture decisions

Checked by: `scripts/check_links.py`, which fails if an `adr-00NN` anchor that
code or a document cites is missing here. The **Constraints on code** lines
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

Status values: **Accepted**; **Accepted, amended by ADR N** (the amendment is
folded into the text); **Resolved by ADR N** (the problem record stands, the
fix is decided elsewhere); **Superseded by ADR N**; **Proposed (not built)**.

## Index

| ADR | Title | Status | Decision in one line |
|---|---|---|---|
| [0001](#adr-0001) | Backend selection and the release default | Accepted | Releases are built from `-DANT_RADIO=core`; `sdk_ant` stays a hand-built A/B reference and `stub` the seam's proof |
| [0002](#adr-0002) | Clean-room policy | Accepted | No `libant.a` internals ever; `radiant/**` link-layer code is strict clean-room; ANT+ profile layouts are open spec |
| [0003](#adr-0003) | Naming, trademark and USB identity | Accepted, amended by ADR 0017 | The name is RadiANT with a mandatory "compatible, not endorsed" qualifier; `0FCF:1009` stays, the descriptor strings are ours; composite USB is Proposed (not built) |
| [0004](#adr-0004) | Licence: Apache-2.0 | Accepted | Apache-2.0 for its express patent grant and retaliation clause, with `NOTICE` carrying the trademark statement |
| [0005](#adr-0005) | Extensions live inside the ANT+ network | Accepted, amended by ADRs 0007, 0012, 0016 | Every RadiANT extension is on network `A6 C5`, RF 57, through four extension axes; no second network |
| [0006](#adr-0006) | Security v1 scope; `X_PRIV` withdrawn | Accepted | v1 security is `X_AUTH` + `X_CONF`; device-number rotation is rejected, replaced by identity tiers |
| [0007](#adr-0007) | The long-range coded PHY | Accepted, amended by ADR 0016 | LE Coded S=8 for opted-in RadiANT types, behind `CONFIG_RADIANT_PHY_LR_CODED` (default n); length extension only where the PHY hides it |
| [0008](#adr-0008) | Additive pages on ANT+ types; compat security | Accepted | Additive pages are allowed on ANT+ device types (never `0x79`); compat security is three layers with Tier I identity attestation on by default |
| [0009](#adr-0009) | The hostless node's monotonic counter | Accepted, amended by ADR 0020 | A boot counter is the epoch and a pair counter indexes the pairing scalar; the counter advances before the pubkey is sent |
| [0010](#adr-0010) | The bridge is two planes | Accepted | MQTT carries values, Matter carries derived semantics and control and is how the device joins Thread |
| [0011](#adr-0011) | The bridge is never a router | Accepted | On one radio the bridge is a Thread leaf only; a 2-in-1 border router needs a second radio |
| [0012](#adr-0012) | Adaptive frequency | Accepted (motivation refuted) | A node may move once, announced, to a quiet RF index; the mechanism is built, the Wi-Fi motivation was refuted on the bench |
| [0013](#adr-0013) | The sweep is the elastic consumer | Accepted | Under an arbiter, tracked slots are inviolate and the search sweep absorbs the cost of sharing the radio |
| [0014](#adr-0014) | What a second vendor's silicon cost | Accepted | The HAL held on the CC26x2; it cost one capability field (`min_filter_hamming_bits`) and per-backend PHY constants |

---

<a id="adr-0001"></a>
## ADR 0001 — Backend selection and the release default

- **Status:** Accepted. The release-default clause is resolved: Tier 3 passed
  on 2026-08-20 and releases switched to `core`.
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
  the reference transmitter, is built on Garmin's profile code so a pass is
  not our decoder agreeing with our encoder; and it is a same-afternoon
  fallback. The backend is chosen by the build, never by what happens to be on
  disk: a disk-following default made a bare `west build` produce a
  proprietary image on any bench that had the checkout. The switch to `core`
  happened by editing this record against a stated bar (Zwift pairing power,
  HR and a controllable trainer, holding a 30-minute ride with resistance
  changes), not by a workflow default drifting.
- **Constraints on code:**
  - `ANT_RADIO` is decided in CMake before Kconfig exists
    (`apps/common/ant_radio_backend.cmake`, default `core` unconditionally),
    and CMake writes `CONFIG_ANT_DONGLE_RADIO_<X>=y` so `.config` records it.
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

- **Status:** Accepted, with the profile-scope correction of 2026-08-10
  (recorded in ADR 0008) folded in.
- **Decision:** The posture is graded, and the line between the grades is a
  directory boundary:
  - **Absolute, for everyone, forever:** no output of disassembling,
    decompiling or instrumenting `libant.a`. Public symbol names (`nm`) and
    archive membership (`ar t`) are inventory facts; the code is off limits.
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
    | everyone | | `libant.a` internals, ever |

  - Every `radiant/*.c` names its actual sources in its header comment
    (`Provenance: <sources>`; "written from the sources in ADR 0002" is not an
    answer). Enforced by review only. At `9794daf5`, 42 of the 96 `.c` files
    under `radiant/src` state no source in their first 40 lines (mostly
    `bridge/`, `ble/` and some `profiles/`).
  - `ant_network_address_set()` stays limited to a table seeded with the ANT+
    key and returns `INVALID_PARAMETER_PROVIDED` for any other key
    (`radiant/src/ant_api/radiant_ant.c`). The key-to-address function is
    never fitted from samples.
- **Evidence:** none beyond this record; the policy is enforced by how work is
  handed out. Related: [third-party.md](third-party.md).

<a id="adr-0003"></a>
## ADR 0003 — Naming, trademark and USB identity

- **Status:** Accepted, amended by ADR 0017 (no trademarked default device
  name). The USB identity is accepted and **recorded as an open risk**. The
  driver-free composite USB device is **Proposed (not built)**.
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
  - Composite USB (interface 0 byte-identical, a second WinUSB interface with
    MS OS 2.0 descriptors) is proposed behind three gates: interface 0 still
    binds libusb0 on a clean and a driver-installed machine, Zwift still pairs
    and holds a sensor, and the experiment bumps `bcdDevice`. Any regression
    reverts it. It has not been built.
- **Why:** Host matching is numeric everywhere (Windows hardware IDs, udev,
  IOKit, libusb), so changing the VID/PID breaks every host with no migration
  path, while the strings carry no compatibility load, only a claim. The
  nominative use of the mark is defensible only with the qualifier. The USB
  identity is a device asserting Dynastream's numbers to a host, which is
  harder to defend than a qualified name; nobody has cleared it, so it is kept
  in writing as open until a request from Garmin, commercial sale, or a host
  ecosystem that no longer needs the numbers changes the answer. The $0.08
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
- **Evidence:** [evidence/adr/0003.md](evidence/adr/0003.md) (the module and
  API rename history, 2026-08-09 and 2026-11-22). Related:
  ADR 0017, [`../NOTICE`](../NOTICE).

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
  or is on its reasoned allowlist.
- **Evidence:** none. Related: [`../LICENSE`](../LICENSE),
  [`../NOTICE`](../NOTICE), [third-party.md](third-party.md).

<a id="adr-0005"></a>
## ADR 0005 — Extensions live inside the ANT+ network

- **Status:** Accepted, amended by ADR 0007 (axis 4 is the coded PHY), ADR 0012
  (axis 5 is built, and one clause corrected) and ADR 0016 (the merge rule the
  window count depends on).
- **Decision:** Every RadiANT extension lives on the ANT+ network, address
  `A6 C5`, RF 57 (2457 MHz), and is expressed through these axes, numbered as
  first stated:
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
  - Profiles choose the slowest period the data tolerates: 32 channels at 4 Hz
    with ~400 µs windows is ~19 % receive duty.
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

- **Status:** Accepted, amended by ADR 0016: the PHY is compiled in only with
  `CONFIG_RADIANT_PHY_LR_CODED=y`, default n.
- **Decision:**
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
  (ADR 0016), so an ANT+-only image must not pay it.
- **Constraints on code:**
  - `radiant/src/radiant_radio_nrf.c` keys `phys[]`, the air lead, the PHY
    switch cost and `apply_format()`'s mode set on
    `defined(RADIO_MODE_MODE_Ble_LR125Kbit) && defined(CONFIG_RADIANT_PHY_LR_CODED)`.
    Advertised `min_arm_lead_us` with the symbol off: 168 µs (nRF54L15),
    328 µs (nRF52840); with it on, 456 / 616 µs.
  - `apply_format()` pairs `RADIANT_LEN_FROM_BODY` with the coded PHY only; a
    length-extended **1 M** format owes its own decision record (device-type
    isolation is a weaker argument than physical invisibility, and the 2026-08-11
    interop capture proved harmlessness, not usability).
  - `radiant_profile_sched_coding_implemented()` returns false for rate 2; the
    encoder refuses to announce it.
  - Open: the nRF52840 errata 191 coded-PHY workaround is not applied in
    `apply_format()`. It is latent in shipping images (the coded PHY is default
    n) and biases any S=8 sensitivity gate run with an nRF52840 at one end.
  - `t_sync` for S=8 (−30 µs RX, +1 µs TX) and `phy_switch_us` (20 µs) are
    bounded seeds, not measured. The ≥ 6 dB sensitivity gate has not been run.
- **Evidence:** [evidence/adr/0007.md](evidence/adr/0007.md) (the 1 M
  length-extension interop capture, the `t_sync` bounds, the verification
  status). Specification: [backends.md](backends.md).

<a id="adr-0008"></a>
## ADR 0008 — Additive pages on ANT+ device types, and the compat security layer

- **Status:** Accepted.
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
  `radiant-security.md` §11 and `radiant-telemetry.md` §2.
- **Evidence:** none. Specification:
  [radiant-security.md](radiant-security.md) §11.

<a id="adr-0009"></a>
## ADR 0009 — The hostless node: one monotonic counter closes both holes

- **Status:** Accepted, amended by ADR 0020 (decision 2: `K_dev` is generated
  on the device at first boot; a factory may still write its own).
- **Decision:**
  1. A hostless node persists a `u32` boot counter in NVM, +1 every boot,
     never reset. With no clock it **is** the epoch; with a clock the epoch is
     coarse real time (minutes since a fixed RadiANT date).
  2. `K_dev` is a per-device secret, the identity Tier 0 device-number source,
     generated on the device from its own TRNG on the first boot that finds no
     record (ADR 0020).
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
  behaviour, unlike the per-epoch ratchet that was deferred.
- **Constraints on code:** the counters are never reset independently of
  `K_dev` (a reset counter under an unchanged key repeats a scalar and an
  epoch). Not solved, and stated: rollback of the whole NVM image by someone
  holding the device; nodes with no NVM; inferring elapsed time from a boot
  epoch.
- **Evidence:** none. Specification:
  [radiant-security.md](radiant-security.md) §3.5, §4,
  §7.4 and §11.

<a id="adr-0010"></a>
## ADR 0010 — The bridge is two planes: MQTT for values, Matter for semantics

- **Status:** Accepted, with its 2026-08-11 amendment folded in.
- **Decision:** The data plane is MQTT over Thread (raw bpm, accumulators,
  RSSI, battery), discovered by Home Assistant through retained MQTT Discovery
  messages; it is normative for values. The control plane is Matter: derived
  booleans ("elevated", "worn") on standard clusters, and actuation through a
  hub or a direct binding; it is normative for first run, because Matter
  commissioning is the household-viable way onto the Thread network. Raw values
  are also published on a manufacturer-extension cluster, as a secondary
  no-broker path. Plain MQTT over TCP; MQTT-SN is rejected (it needs a gateway
  nothing provides). A Matterless MQTT build with out-of-band Thread
  provisioning exists as the small-flash option, not the entry product.
- **Why:** Matter has no heart-rate cluster, and a custom cluster is invisible
  to every controller until someone else's code learns it. MQTT Discovery
  creates a fully formed entity from a retained JSON message with no code
  anywhere. Thread carries no device model, so without Matter the node is
  invisible to Home Assistant, and Matter's QR commissioning is what a
  household can drive.
- **Constraints on code:** nothing goes over the air: the envelope's rule that
  no Matter or Zigbee semantics appear in an ANT frame is absolute. The Matter
  endpoint for a derived boolean declares Contact or Occupancy Sensor because
  no honest device type exists. The discovery generator is table-driven off the
  field-type vocabulary.
- **Evidence:** none. Specification: [radiant-bridge.md](radiant-bridge.md)
  §1, §8, §9.2.

<a id="adr-0011"></a>
## ADR 0011 — The bridge rebroadcasts; it is never a router

- **Status:** Accepted, with its 2026-08-11 and 2026-12-04 amendments folded
  in.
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
- **Constraints on code:** `apps/dongle_thread/src/main.c` `BUILD_ASSERT`s,
  under `CONFIG_OPENTHREAD`, `OPENTHREAD_MTD=y` with `OPENTHREAD_FTD` unset,
  and refuses `OPENTHREAD_COPROCESSOR`, `OPENTHREAD_BORDER_ROUTER` and
  `OPENTHREAD_BORDER_ROUTING`. `.github/workflows/release.yml` reads back the
  MTD/FTD lines on the Thread MED, SED, MQTT and Matter rows.
- **Evidence:** none. Specification:
  [radiant-bridge.md §7](radiant-bridge.md) (the coexistence gate in §7.4).

<a id="adr-0012"></a>
## ADR 0012 — Adaptive frequency: leaving 2457 MHz, slowly and out loud

- **Status:** Accepted. The mechanism stands and is tested; **its stated
  motivation is refuted**: the 2026-08-11 gate found loss flat (0.42–0.59 %)
  across 2402, 2426, 2457 and 2480 MHz, so a fixed Wi-Fi interferer is not the
  cause of the residual loss. Library code only: no application calls
  `radiant_profile_freq_init()`.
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
- **Why:** The announcement reuses Layer C's countdown arithmetic so one
  message moves N listeners at once. A node that has moved is not on RF 57, so
  ADR 0005's "a searching receiver still finds every node" is corrected: a
  moved node is re-acquired from the descriptor, the sync handoff (page
  `0x12`), or a bounded retry list of at most five indices (last target, the
  three defaults, RF 57), never by multiplying the sweep.
- **Constraints on code:** `radiant_profile_freq.c` declines to announce once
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
    search counter; the host sees `EVENT_CHANNEL_COLLISION` (ADR 0024).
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
