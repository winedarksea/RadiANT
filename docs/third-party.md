# Third-party components

Checked by: nothing — treat as narrative. Nothing here is machine-verified.
The sdk-ant repository and revision below are duplicated in `west.yml`, which is
now their **only** other home: the `SDK_ANT_REVISION` variable in
`.github/workflows/release.yml` went with the `build-sdk-ant` job when release
artifacts moved to the clean-room backend on 2026-08-20, so there is one fewer
copy to drift. The URLs are only as live as the weekly link check makes them.
Everything else is a legal and policy position, which no test can assert.

Every component this project touches, what its licence is, and what this
project's posture toward it is. "Posture" is the load-bearing column: several
of these are things we deliberately read, or deliberately do not read, or
deliberately do not redistribute, and the reason is not inferable from the
licence alone.

The clean-room rules that this table is an inventory *for* live in
[`decisions.md#adr-0002`](decisions.md#adr-0002).
Where the two disagree, the ADR wins.

The machine-readable list of what a release is built from, with each
project's pinned commit, is the release SBOM ([`eu/sbom.md`](eu/sbom.md)).
`scripts/gen_sbom.py` keeps its own short list of the vendored components
in the table below; update both together.

---

## Summary

| Component | Licence | Redistributed here? | May we read it? |
|---|---|---|---|
| `ant-nrfconnect/sdk-ant` | Proprietary, not redistributable | No | Only the `sdk-ant-shim` role |
| `libant.a` (inside sdk-ant) | Proprietary binary, $0.08/unit royalty | No | **No.** Never disassembled |
| Zephyr RTOS | Apache-2.0 | No (fetched by west) | Yes, freely |
| nRF Connect SDK (`sdk-nrf`, `nrfxlib`) | Nordic 5-clause BSD / Apache-2.0 / proprietary blobs | No (fetched by west) | Source: freely. Closed blobs: docs, headers and behaviour only, never their code |
| Other third-party closed binaries (`ANT_DLL.dll`, Zwift, TI ROM/RF patches) | Proprietary | No | Docs, export/import tables, strings and observed behaviour only, never their code ([ADR 0002](decisions.md#adr-0002)) |
| NCS Matter bridge core (`apps/dongle_thread/src/matter/core/`) | `LicenseRef-Nordic-5-Clause` | Yes — vendored verbatim | Yes, freely |
| NCS Matter bridge ZAP output (`.../matter/default_zap/zap-generated/`) | Apache-2.0 (long form, no SPDX line) | Yes — vendored verbatim | Yes, freely |
| NCS Matter bridge ZAP source (`bridge.zap`, `bridge.matter`) | Unmarked upstream — see note below | Yes — vendored verbatim | Yes, freely |
| Zephyr's `xiao_nrf54lm20a` board (`boards/seeed/xiao_nrf54lm20a/`) | Apache-2.0 | Yes, backported, some files changed | Yes, freely |
| PHY62xx SDK (Phyplus), for `radiant/port/phy62xx/` | Vendor's own text, `SDK_LICENSE`: "confidential and proprietary" | No, neither the SDK nor an image built with it | We read source and headers; this is not a licence grant. The chip's ROM: called, never read |
| WCH's CH570/CH572 SDK and its radio library `libCH57xRF.a`, for `radiant/port/ch572/` | Repository `LICENSE` is Apache-2.0; notices in some files limit use to WCH's chips. The library is a closed binary | No, neither the SDK nor an image built with it | Headers: yes. The library: **no**, never disassembled |
| rtl_433 | GPL-3.0-or-later | No | Facts only, never expression |
| ANT Message Protocol Rev 5.1 (D00000652) | Free download, Garmin copyright | No — pointers only | Yes, freely |
| ANT+ device profile documents | Not freely redistributable, Garmin copyright | No | Only for `radiant/src/profiles/`, `tools/ant_pages.py`, profile docs |
| Garmin libusb-win32 driver package | Garmin package wrapping LGPL libusb0 | **No** | N/A |
| pyusb | BSD-3-Clause | No (pip) | Yes, freely |
| p256-m (Mbed TLS) | Apache-2.0 or GPL-2.0-or-later | No; its formulas and constants in `radiant/port/ble/ble_crypto.c`, under Apache-2.0 | Yes, freely |
| RFC 7748 (X25519) | IETF standard, free | N/A — clean-room, nothing vendored | Yes, freely |

---

## `ant-nrfconnect/sdk-ant`

**What it is.** Nordic Semiconductor's ANT support for the nRF Connect SDK: a
Zephyr module supplying the ANT headers (`include/`, `init/`), the ANT+ profile
libraries that `sim/` is built from, and the prebuilt radio binary `libant.a`.
Pinned at `v2.1.0`.

**Licence.** Proprietary. Access to the repository is granted per GitHub
account under Garmin's terms for the SDK — which is why
`.github/workflows/release.yml` needs a personal access token rather than the
automatic `GITHUB_TOKEN`, and why `west.yml` puts it in a disabled group. The
licence text (`LICENSE.txt` in that repository) explicitly forbids
reverse-engineering the binary.

**Posture.** *Optional backend, never vendored.* sdk-ant remains a first-class
selectable backend — see
[`decisions.md#adr-0001`](decisions.md#adr-0001) —
because it is the reference the clean-room stack is measured against and the
only configuration that can compile-assert our protocol constants against
Garmin's own header values. What we will not do is copy any of it into this
repository. Vendoring the headers would violate the licence, destroy the
clean-room defence, and convert a public repository into a legal problem; the
`#include "ant_interface.h"` in `apps/common/ant_serial_bridge.c` is meant to end up
*deleted*, not *duplicated*.

**Read scope.** Only the agent or contributor writing
`apps/common/ant_radio_sdk_ant.c` may open this tree. Everyone writing `radiant/**`
is barred from it. That split is the clean-room boundary; see
[`decisions.md#adr-0002`](decisions.md#adr-0002).

## `libant.a`

**What it is.** One object, `libant_obfuscated.elf`, inside sdk-ant's archive:
the ANT link layer, 30,768 B of flash and 2,389 B of RAM in the shipping
nRF52840 image. 271 global functions, 210 of them name-stripped to hashes; 59
public `antlib_*` entry points.

**Licence.** Proprietary binary, distributed under the sdk-ant terms, carrying
a **$0.08 per unit royalty** on shipped devices. Removing it removes the
royalty — which is a consequence of the rebuild, not its motivation.

**Posture.** *Disassembly is forbidden absolutely.* Not "discouraged", not
"only if we need to": forbidden, permanently, sunset or no sunset. One person
disassembling it once contaminates the rebuild retroactively and there is no
way to prove afterwards that it did not happen. Public symbol names obtained
from `nm` and archive membership from `ar t` are inventory facts about a file
and have been recorded; the contents of the code have not been examined and
must not be. See [`decisions.md#adr-0002`](decisions.md#adr-0002).

## Zephyr RTOS

**Licence.** Apache-2.0.

**Posture.** Upstream dependency, fetched by `west update`, not redistributed
by this repository. Same licence as this project, so there is no compatibility
question and no notice obligation beyond the one Apache-2.0 already imposes.
Read freely — it is the platform this firmware is written against.

## Zephyr's XIAO nRF54LM20A board, backported (`boards/seeed/xiao_nrf54lm20a/`)

**Licence.** Apache-2.0, the same as this project.

**Source.** Zephyr `main` at commit
`1bb704fee7298612c990eba0f4599d076066a8ea`, path
`boards/seeed/xiao_nrf54lm20a/`, plus the shared
`openocd_nrf54l.cfg` it sources. NCS v3.4.0's Zephyr predates the board.

**Posture.** *Backported, partly changed.* The connector, pinctrl,
`pre_dt_board.cmake` and both OpenOCD files are copied unchanged, except that
`support/openocd.cfg` sources its helper from beside itself. The board
metadata, Kconfig, `board.cmake`, defconfig, `.dts` and common `.dtsi` were
changed for NCS v3.4.0 and for the ANT images. Apache-2.0 4(b) asks for a
notice in changed files: each one says so in its header, and the board's
`README.md` lists what changed. Delete the directory once the NCS release in
use ships the board upstream.

## nRF Connect SDK (`sdk-nrf`, `nrfxlib`, HALs)

**Licence.** Mixed. `sdk-nrf` is predominantly under the Nordic 5-clause BSD
licence (`LicenseRef-Nordic-5-Clause`) with Apache-2.0 portions; `nrfxlib`
ships precompiled binaries (MPSL, the SoftDevice controller) under Nordic's
proprietary terms.

**Posture.** Upstream dependency, fetched by `west update`, not redistributed.
Source is read freely. The closed blobs (MPSL, the SoftDevice Controller) are
learned about only from Nordic's documentation, their headers and their
observed behaviour, never from their code: clause 5 of the licence forbids
reverse engineering them, and [ADR 0002](decisions.md#adr-0002) has covered
them explicitly since 2026-12-14. One nuance worth recording: the MPSL gate
(`radiant/src/radiant_radio_nrf_gate_mpsl.c`) links a closed Nordic binary — but
*only in a build that selects it*. The default direct gate stays free of it,
which is one of the reasons direct is the default rather than a fallback.

## PHY62xx SDK (Phyplus), for the PB-03F

**What it is.** The chip vendor's SDK for the PHY6222/PHY6252. The build of
[`radiant/port/phy62xx/`](../radiant/port/phy62xx/README.md) reads its headers,
compiles one of its files (`lib/ble_controller/rf_phy_driver.c`, the radio
set-up) and turns its list of ROM addresses (`misc/bb_rom_sym_m0.gcc`) into a
linker script in the build folder.

**Where it comes from.** The person building fetches it and sets
`PHY62XX_SDK_DIR`. The copy used here is the folder `bthome_phy6222/SDK` of
[pvvx/THB2](https://github.com/pvvx/THB2), a public repository that is not the
vendor's.

**Licence.** The SDK's file `SDK_LICENSE`, repeated in THB2's own `LICENSE`. It
begins "Phyplus Microelectronics Limited confidential and proprietary. All
rights reserved." and says:

> Your use of this Software is limited to those specific rights granted under
> the terms of the business contract, the confidential agreement, the
> non-disclosure agreement and any other forms of agreements as a customer or a
> partner of Phyplus. You may not use this Software unless you agree to abide by
> the terms of these agreements. You acknowledge that the Software may not be
> modified, copied, distributed or disclosed unless embedded on a Phyplus
> Bluetooth Low Energy (BLE) integrated circuit, either as a product or is
> integrated into your products. Other than for the aforementioned purposes, you
> may not use, reproduce, copy, prepare derivative works of, modify, distribute,
> perform, display or sell this Software and/or its documentation for any
> purposes.

**Posture.** Nothing of it is in this repository. The compiled
`rf_phy_driver.c` does end up in a built PB-03F image. No CI job builds that
image and no release contains it. Nothing here gives permission to use the SDK.

## WCH's CH572 SDK and radio library

**What it is.** WCH's SDK for the CH570 and CH572. The build of
[`radiant/port/ch572/`](../radiant/port/ch572/README.md) reads its register
headers. An image with a radio also links `EVT/EXAM/RF/LIB/libCH57xRF.a`, a
closed binary.

**Where it comes from.** WCH's public repository,
[openwch/ch570](https://github.com/openwch/ch570). The person building fetches
it and sets `CH572_SDK_DIR`. The CI job `ch572` fetches it at one pinned commit
and keeps no copy.

**Licence.** The repository's `LICENSE` is the text of the Apache License 2.0,
with its copyright line left as the template. Some files, among them the radio
library's header `CH572rf.h`, carry this notice:

> Attention: This software (modified or not) and binary are used for
> microcontroller manufactured by Nanjing Qinheng Microelectronics.

The library comes with no licence text of its own.

**Posture.** Nothing of it is in this repository. The library ends up in every
CH572 image with a radio. No release contains one. It is never disassembled:
the rule for closed binaries in [ADR 0002](decisions.md#adr-0002) covers it.

## NCS Matter bridge core, vendored (`apps/dongle_thread/src/matter/`)

**What it is.** The bridge-manager, bridged-device and storage-manager
sources and the committed ZAP data model from
`nrf/applications/matter_bridge/src/`, copied into this repository so
RadiANT's Matter bridge (package E3 of the Matter plan) has an Aggregator
endpoint and dynamic-endpoint machinery to drive. Copied from **NCS v3.4.0**,
toolchain bundle `dcbdc366a1`, on 2026-08-15. The provenance table, the
verbatim copy list and everything deliberately left behind — the
BLE-central provider (`src/ble/`), the simulated providers, all five bridged
device types, `app_task.cpp`/`main.cpp`/`bridge_shell.cpp`/
`zcl_callbacks.cpp`, and the `onoff_plug_zap/` alternative data model — are
recorded in `apps/dongle_thread/src/matter/README.md` and
`docs/matter-bringup.md`; this entry only tracks the licence
obligation.

**Licence — two, by file group, and one group unmarked.**

- `core/bridge_manager.{h,cpp}`, `core/matter_bridged_device.{h,cpp}`,
  `core/bridged_device_data_provider.{h,cpp}`,
  `core/bridge_storage_manager.{h,cpp}`, `core/util/bridge_util.h` — nine
  files, each headed `Copyright (c) 2023 Nordic Semiconductor ASA` /
  `SPDX-License-Identifier: LicenseRef-Nordic-5-Clause`. The full licence
  text is the `LicenseRef-Nordic-5-Clause` entry in
  `C:\ncs\v3.4.0\nrf\LICENSE` — the same 5-clause BSD-style text already
  summarised in the nRF Connect SDK entry above, with clause 4 restricting
  use to Nordic silicon and clause 5 forbidding reverse engineering of
  anything shipped in binary form. It is not reproduced a second time here,
  matching how this document treats the GPL and BSD texts elsewhere: the
  vendored files carry it verbatim in their own headers, which is where it
  ships with the source.
- `default_zap/zap-generated/access.h`, `CodeDrivenCallback.h`,
  `endpoint_config.h`, `gen_config.h`, `PluginApplicationCallbacks.h`,
  `callback-stub.cpp`, `CodeDrivenInitShutdown.cpp`,
  `IMClusterCommandHandler.cpp` — eight files, each headed
  `Copyright (c) 2022 Project CHIP Authors` and the full Apache-2.0 licence
  text in long form. This is Project CHIP's code, generated by the ZAP tool
  and committed because the build runs with `BYPASS_IDL` (see the README):
  this directory is the data model itself, not a regenerable cache of one.
- `default_zap/bridge.zap` and `default_zap/bridge.matter` carry **no
  licence header at all, upstream or here** — `bridge.zap` is ZAP's JSON
  save file (JSON has no comment syntax to carry one) and `bridge.matter`
  opens with only `// This IDL was generated automatically by ZAP.` /
  `// It is for view/code review purposes only.`. Both sit in the same
  upstream directory as the Apache-2.0 `zap-generated/` output and describe
  the same data model, which is why the table above lists them the same
  way, but neither file states its own licence and none was found stated
  elsewhere in the `nrf` or `modules/lib/matter` trees for these two paths
  specifically. **Flagged rather than asserted.**

**Posture.** *Vendored, source form, modified where marked.* This is the second
component in this repository redistributed under a licence other than its
own — the first, `radiant/coex154_ti/ieee802154_cc13xx_cc26xx.c`, is itself
Apache-2.0 and needed no entry here, which is why this is the first "yes" in
the Redistributed column. Five of the nine Nordic files carry RadiANT changes
since the copy (`bridge_manager.{h,cpp}`, `bridge_storage_manager.{h,cpp}`,
`matter_bridged_device.h`; each change is marked with a `RadiANT:` comment).
Those changes are distributed under the same Nordic licence as the file they
sit in. No file's header was retagged — retagging a vendored file to force an Apache-2.0 SPDX line onto it
would be a false licence claim, which is exactly the failure
`scripts/check_license.py` exists to catch. Its `ALLOWLIST` instead carries
the ten `.h` files above by name, each with the licence it actually carries;
the `.cpp` files fall outside that checker's `SOURCE_SUFFIXES` and need no
entry, a pre-existing gap in the checker recorded in its own comments rather
than a decision about these files.

## rtl_433

**What it is.** A GPL software-defined-radio decoder suite. Its
`src/devices/ant_antplus.c` decodes ANT+ frames off the air and is, together
with the expired patent US8855246B2, the best public description of the on-air
frame format.

**Licence.** **GPL-3.0-or-later.** Incompatible with shipping Apache-2.0
firmware.

**Posture.** *Facts yes, expression never.* The boundary is the one copyright
law actually draws: the centre frequency, the network address bytes, the CRC
polynomial and initial value, the absence of whitening, the preamble rule and
the field order are **facts about a radio protocol** and are not copyrightable.
They are recorded, with provenance tags, in `docs/ant-radio-link.md`. rtl_433's
*code* — its loop structure, its variable naming, its bit-extraction
expressions, its comments — is copyrightable and must not appear, verbatim or
paraphrased, in any file in this repository.

**The escape hatch, stated in advance so nobody improvises one.** If some file
genuinely must derive from rtl_433's expression rather than from its facts, it
does not get quietly relicensed and it does not get "cleaned up" until it looks
different. It lives in a separate, clearly GPL-headered directory, is excluded
from the shipped image and from anything linked into it, and is used only as a
host-side analysis tool. Deciding that after the fact is not possible: there is
no cheap way to unwind a GPL derivation once it is inside an Apache-2.0 binary.
See [`decisions.md#adr-0002`](decisions.md#adr-0002).

## ANT Message Protocol and Usage, Rev 5.1 (D00000652)

**What it is.** Garmin's specification of the host↔dongle *serial* protocol —
the `0xA4`-framed messages `apps/common/ant_serial_bridge.c` implements. It is the
document that makes this project possible: it describes exactly the layer we
must be byte-compatible at, and it is free.

**Licence / availability.** Free download from thisisant.com, no login and no
agreement to sign. Garmin retains copyright in the document.

**Posture.** *Permitted source, pointers only.* Free to download is not the
same as ours to republish, so the PDF is not committed. What is committed is
`archive/specs/README.md` — title, document number, URL, SHA-256, retrieval
date and a Wayback snapshot we submitted ourselves — plus our own derived prose
in `docs/`. The derived prose is the durable artifact; the link is the thing
most likely to rot, which is what the weekly link check exists for.

## ANT+ device profile documents

**What they are.** The per-device-type specifications: heart rate (`0x78`),
bicycle power (`0x0B`), speed and cadence (`0x79`), fitness equipment (`0x11`),
and the common pages. They define the 8-byte page layouts that make a sensor
interoperable.

**Licence / availability.** Not freely redistributable. Obtaining a copy has
been free since January 2025 and no longer requires certification; this
project holds one from other work. Garmin retains copyright.

**Posture.** *Permitted, but only in three places.* These documents may be used
for `radiant/src/profiles/`, for `tools/ant_pages.py`, and for the profile
documentation — and **nowhere in `radiant/**`**. The link layer stays strictly
clean-room; page semantics do not need to be, because a page layout is a fact
about an interoperability target with no program left behind it. Use the
tables and the semantics; copy no prose. This is the "graded, not absolute"
posture, and the grading rationale is written into
[`decisions.md#adr-0002`](decisions.md#adr-0002) precisely so it is not
re-argued file by file.

Unofficial mirrors of these documents found on the web are listed as
references where useful but are not committed: doing so would combine
redistribution risk with clean-room contamination in one act.

## Garmin's libusb-win32 driver package

**What it is.** The Windows driver package Garmin ships for ANT USB sticks. It
wraps libusb0 (LGPL) but the package as distributed is Garmin's.

**Posture.** **Not redistributed.** libusb0's LGPL does not make the vendor
package redistributable, and no reading of it does. What this repository
carries instead is more useful anyway: `archive/drivers/README.md` recording
the SHA-256, both provenance paths and a Wayback snapshot; **our own**
`ant_libusb_win32.inf`, written from scratch, binding libusb0 to
`VID_0FCF&PID_1009/1008/1004` — an INF is a table of identifiers, and ours
covers our device by construction; and `install-notes.md` capturing the two
facts that cost real time to learn (choose libusb-win32, not WinUSB or libusbK;
and the Windows `usbflags` cache means the host may never re-query a changed
descriptor).

The driver-free alternative — a second vendor interface carrying MS OS 2.0
descriptors so Windows auto-binds WinUSB with no install step — is an
experiment recorded in
[`decisions.md#adr-0003`](decisions.md#adr-0003), not a
shipped feature.

## pyusb

**Licence.** BSD-3-Clause.

**Posture.** Host-side test dependency for everything in `tools/`, installed by
`pip`, not vendored. Pure Python: it imports fine with no libusb present, which
is why the `host-tests` CI job can run the page and simulator tests on a runner
with no USB device attached.

## X25519 — the third-party component that is deliberately *not* here

**There isn't one, and that is a decision rather than an omission.**

`radiant/src/ext/radiant_x25519.c` sits in an `ext/` directory, which
normally means vendored code. It is not: it is clean-room, written from
[RFC 7748](https://www.rfc-editor.org/info/rfc7748/) and verified against that
RFC's own published test vectors. The directory name marks it as a *standard
algorithm rather than RadiANT protocol logic* — the thing a hardware PKA
backend replaces wholesale — and not as somebody else's source.

Vendoring is normally the better call for a primitive this well studied: fewer
eyes on new cryptographic code is strictly worse, and a widely-deployed
public-domain implementation carries thousands of audits this one does not. The
plan for the phase that added it said "vendored public-domain X25519 with a
`Provenance:` line", and that was the right instinct.

What made it the wrong outcome here is what a `Provenance:` line is *for*. Its
whole value is that it is a checkable claim about where bytes came from — that
is the load-bearing element of [`decisions.md#adr-0002`](decisions.md#adr-0002),
and the reason the policy is written down before there is code to argue about.
A file reconstructed from memory and labelled "vendored public-domain" would
carry a provenance claim nobody could verify, sitting in the same repository as
claims that must hold up under scrutiny. One unverifiable line devalues every
other one.

So the file says what it is. If a genuine vendored implementation is wanted
later, it drops in behind `radiant_sec_x25519()` and nothing above it changes —
that is what the seam is for, and it is the same seam a CC310 or CRACEN PKE
backend would use.

**Read-scope note.** RFC 7748 is a free, published IETF standard with no
access restriction and no proprietary encumbrance, so it falls under the same
"interoperability specification" reasoning that permits ANT+ page layouts: a
public standard describing a mathematical construction, where there is no design
freedom to infringe.

---

## Our own licence

RadiANT is Apache-2.0. Every source file carries
`SPDX-License-Identifier: Apache-2.0`; every `radiant/*.c` additionally
carries a `Provenance:` line naming which of the permitted sources above it was
written from. `tools/ant_pages.py` and the sibling `zephyr_aerosense` project
are on the same licence, because a header shared between two projects under two
licences only gets more expensive. The reasoning is in
[`decisions.md#adr-0004`](decisions.md#adr-0004); the trademark
statement is in [`NOTICE`](../NOTICE).
