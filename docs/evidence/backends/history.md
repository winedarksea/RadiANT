# backends.md: history and superseded wording

Checked by: nothing — treat as narrative.

Each section below is a passage of
`docs/backends.md` as of commit a6f18c68, moved here unchanged when the
reference was rewritten in present tense. Relative links are repointed to
resolve from this directory, links into the bridge and security references
lose their section fragment (those sections were renumbered or moved), and
headings inside a passage are demoted two levels; nothing else is edited.
The current behaviour is in [the backends reference](../../backends.md).

Dispositions not visible from the passages themselves: the header line
"Resolved 2026-08-20." for ADR 0001 is dropped from the reference; the date is
recorded in [evidence/adr/0001.md](../adr/0001.md#switchover-2026-08-20). The
Status section's sweep-rate figure (0.970) is not in radiant-bridge.md §7.4:
it comes from `docs/backends.md` at commit d6200899 (sweep air time 94.8 %
under the gate against 97.7 % direct, no second stack), and the gate it was
read against, `min_sweep_rate_ratio`, is retired (`tools/ab_gates.toml`).

The CC26x2 timing record of 2026-11-12 is in its own file,
[cc26x2-timing-2026-11-12.md](cc26x2-timing-2026-11-12.md).

---

## Status

Lines 14-37 of `docs/backends.md` at a6f18c68.

The shipping radio is `core`; `sdk_ant` survives only as an explicit
`-DANT_RADIO=sdk_ant` A/B reference, built by hand and never by CI.

The MPSL arbitration gate
([`radiant_radio_nrf_gate_mpsl.c`](../../../radiant/src/radiant_radio_nrf_gate_mpsl.c),
`CONFIG_RADIANT_BACKEND_NRF_GATE_MPSL`, off by default) receives beside a
running SoftDevice Controller and beside an attached, transmitting OpenThread
node. It shipped with a defect that made it fail its own cost gate by a
**factor of thirty** (arbiter-only loss against the plan's 1.5 pp exit
criterion); that defect is fixed and the gate now measures near-zero arbiter
cost on its own.

With Thread attached and transmitting, coexistence measures **0.09 % loss in
the MED role and 0.30 % in SED, against 0.30 % for the same build with no
second stack** — `[gates.coexistence]` PASSES in both roles. Gate design, the
defect history and the final PASS table are in
[`radiant-bridge.md` §7.4](../../radiant-bridge.md),
specifically [§7.4.1](../../radiant-bridge.md)
and [§7.4.2](../../radiant-bridge.md).

The sweep-rate cost under the gate with no second stack is measured at 0.970
against a 0.5 floor. The same ratio with a second stack actually transmitting
is not yet measurable — see `radiant-bridge.md` §7.4.3.

---

## Radio backends: the proprietary radio before the switchover

Lines 42-55 of `docs/backends.md` at a6f18c68.

The shipping radio is `core` — the clean-room stack in `radiant/`. It has been
since 2026-08-20, when the Tier 3 Zwift acceptance passed and release artifacts
moved off the proprietary backend
([ADR 0001](../../decisions.md#adr-0001)). No secret
and no private checkout is needed to build or publish any image in this
repository.

That is the end of a specific failure mode this section used to describe: the
radio *was* Nordic's prebuilt `libant.a`, from a private, non-redistributable
repository, and the root `CMakeLists.txt` hard-failed without its headers — so
losing access to that repository meant nothing built, not even the radio-stub
build. `sdk_ant` survives as the A/B comparison reference and is selected only
by an explicit `-DANT_RADIO=sdk_ant`; it is built by hand on a bench, never by
CI, and it writes nothing to `dist\`.

---

## The sdk-ant asserts after the switchover

Lines 91-98 of `docs/backends.md` at a6f18c68.

**The shim is self-checking, for free.** If sdk-ant changes a signature the
file stops compiling; if a constant drifts the assert fires. Both checks exist
only where sdk-ant is present — exactly where they can be checked. That is why
keeping the sdk-ant backend is worth more than a fallback would be, and it is
the reason the backend survived the 2026-08-20 switchover that took it out of
CI and out of every released image. **Nothing runs those asserts automatically
any more**: they fire when somebody builds `-Backend sdk_ant` on a bench, which
is the cost of having no private repository in CI.

---

## The ANT_RADIO default

Lines 106-113 of `docs/backends.md` at a6f18c68.

- an `ANT_RADIO` cache variable (`sdk_ant` | `core` | `stub`), **defaulting to
  `core` unconditionally**, with `ANT_MODULE_DIR` defaulting to
  `$ENV{SDK_ANT_DIR}`. It used to default to `sdk_ant` whenever
  `ANT_MODULE_DIR` resolved, which made the radio a property of the *machine*
  rather than of the build: on any bench with the private checkout in place, a
  bare `west build` produced a proprietary image and the only evidence was one
  `STATUS` line. The two images enumerate identically. `sdk_ant` now has to be
  asked for by name;

---

## One nRF backend, two gates: why it is not two backends

Lines 148-165 of `docs/backends.md` at a6f18c68.

**This section used to describe two backends and it now describes one backend
with a seam in it.** The change is recorded rather than edited away, because the
reason for it is the more useful half.

The original plan was `radiant_radio_nrf.c` and `radiant_radio_nrf_mpsl.c` as
two implementations of `radiant_radio_hal.h`, selected by Kconfig. Writing the
second one made it clear that they would not have been two implementations: the
2800 lines that turn a `struct radiant_rx_req` into RADIO registers, a TIMER
compare and two (D)PPI connections are *identical* under both, and exactly one
thing differs — whether the radio is ours whenever we want it.

And the refactor that would have split them **cannot be verified by this
project's own gate.** `radiant_radio_hal.h` states at length that a `t_sync`
calibration error moves RX yield "by a few tenths of a percent, at the same
order as the bench's characterised ~0.4 % collision floor, which is precisely
the range in which a real regression is easiest to mistake for noise". An A/B
run cannot detect the most likely failure of splitting that file.

---

## The coexistence number in ab_gates.toml

Lines 235-242 of `docs/backends.md` at a6f18c68.

**That number now has somewhere to live.** It had none: `tools/ab_gates.toml`
had no coexistence entry at all, and its `[gates.loss_exact]` requires
`max_delta_pp = 0.2` — a *tighter* bar than the +0.5 pp stated here, which reads
as though this paragraph had been superseded. It has not; the two measure
different things. `loss_exact` compares two **backends** with nothing else on the
radio; coexistence compares the **same** backend with the second stack on
against off. Both exist in `ab_gates.toml` now, as `[gates.loss_exact]` and
`[gates.coexistence]`, and both must pass on a combined build.

---

## The OpenThread build assertion

Lines 251-257 of `docs/backends.md` at a6f18c68.

**`CONFIG_NET_L2_OPENTHREAD` must be as loud as `CONFIG_BT` on the direct
gate**, and for the identical reason: the 802.15.4 driver takes the RADIO
through MPSL, so a build with Thread on and the direct gate selected has two
owners and loses packets silently. `radiant/Kconfig`'s `depends on !BT ||
RADIANT_BACKEND_NRF_GATE_MPSL` is the pattern; the OpenThread half lands
with the Thread branch, because until then there is nothing in-tree that can
turn it on.

---

## HAL backends planned

Lines 509-512 of `docs/backends.md` at a6f18c68.

written so that a second backend on a completely different vendor's radio is an
addition rather than a redesign. Two are planned on nRF (direct-peripheral and
MPSL-timeslot) and one on EFR32/RAIL; a fourth, `radiant/tests/fake_radio.c`,
is what lets six core modules be developed in parallel with no hardware.

---

## Rule 5: the coded PHY in every nRF build

Lines 537-547 of `docs/backends.md` at a6f18c68.

5. **PHY is a compile-time backend property, selected — not configured — at run
   time.** RAIL's PHY comes out of a generated blob and its parameters cannot be
   set at run time; a backend therefore advertises the PHYs it was built with
   and rejects any other. Adding the long-range coded axis
   ([ADR 0007](../../decisions.md#adr-0007)) grew that list and nothing
   else — which is the claim this rule was written to make, now tested rather
   than predicted. **"Built with" is now literal on nRF**: the coded PHY is in
   the list only when `CONFIG_RADIANT_PHY_LR_CODED=y`, which is `default n`, so
   a stock ANT+ image advertises one PHY. It used to be in every nRF build's
   list whether or not anything asked for it, and the arm lead came with it —
   see the `min_arm_lead_us` row below.

---

## Rule 6: the length-field argument

Lines 557-566 of `docs/backends.md` at a6f18c68.

   This used to be argued from a length field: three bytes ahead of byte 3, and
   the nRF's fixed `S0|LENGTH|S1` layout cannot place a length field there. That
   is true of the nRF and it is not the reason, because **there is no length
   field**. Byte 3 is a control byte of six independent flags whose low bits
   read 10 on a broadcast and 2 on an in-slot frame, both carrying eight payload
   bytes (`docs/evidence/spike-b-results.md`). Both ANT configurations are
   static-length; they differ in address length and body length, and that is the
   whole of it. A backend that derives its length handling from the
   `LFLEN=8 / CRCINC=1` form inherits a **broadcast-only receiver** — see the
   required-form box in `docs/ant-radio-link.md`.

---

## The CC26x2 capability column

Lines 574-580 of `docs/backends.md` at a6f18c68.

The **CC13x2/CC26x2** column is the first one filled in from a backend that
exists and has run on hardware rather than from a datasheet
([`radiant_radio_cc26xx.c`](../../../radiant/src/radiant_radio_cc26xx.c)).
Measured against the nRF backend in one A/B/A sitting on 2026-08-13: **3.74 %
packet loss against 0.14 %**, and **better** slot timing (0.0093 ms off-grid by
the radio's own clock against 0.0120 ms). See
[ADR 0014](../../decisions.md#adr-0014).

---

## min_filter_hamming_bits

Lines 600-628 of `docs/backends.md` at a6f18c68.

**`min_filter_hamming_bits` is new, and it is new because this part made the
core deaf.** The nRF matches addresses with a comparator; the CC26x2 matches
them with a *correlator*, which scores a sliding window against a template and
fires above a threshold. Give it two templates one bit apart and every arriving
frame scores nearly equally against both — and the part resolves that by firing
on neither. Measured against a transmitter at −47 dBm sending a known
4.0049 frames per second, with one sync word set to its address and the other a
controlled distance away, out of ~30 frames each point could have received:

| distance | 1 bit | 2 bits | 4 bits | 8 bits | single word |
|---|---|---|---|---|---|
| frames | **0** | 3 | 18 | 20 | 21–24 |

`radiant_search.c` put `devnum_lo` `2k` and `2k+1` in set `k` — consecutive
integers, one bit apart, for all 128 sets. Free on the nRF, total deafness
here, and it produced no error at any layer: the window armed, the receiver
ran, the command reported an ordinary timeout, and the scheduler re-armed
forever. The core now spreads each set's pair to `k` and `k ^ 0xFF` when a
backend asks for distance, which is 8 bits apart, is an involution so the 128
sets still partition all 256 values exactly once, and keeps "which set holds
device X" arithmetic rather than a table.

The same defect has an extreme: a *tracked* window has one filter, and the
backend originally aliased `syncWord1 = syncWord0` on the reasoning that the
same word cannot match anything the window did not ask for. That is reasoning
about a comparator. Two identical templates are zero bits apart, and it cost
454 `EVENT_RX_FAIL` against one packet received.

The tracked merge honours the field too (scheduler rule 6, 2026-11-16).

---

## max_filters and max_addr_groups

Lines 645-690 of `docs/backends.md` at a6f18c68.

`max_filters` is the one to read twice. There is no wildcard field in
`struct radiant_rx_filter`, because no planned backend can express "any device
number": the shortest on-air address the nRF RADIO will match is 3 bytes, so
the third matched byte is unavoidably `devnum_lo`. Wildcard search is therefore
**core-level policy driven by the capability query** — at `max_filters == 8`,
`radiant_search.c` enumerates eight concrete addresses per window and sweeps
**32 sets** to cover all 256 values of that byte; at `max_filters == 2` the same
policy code produces **128 sets**, or picks a different strategy, with no HAL
change. Keeping the sweep in the core is also what keeps it *shared*: one sweep
serves every channel in SEARCHING at once, where a per-backend sweep would make
eight simultaneous searches take ~64 s instead of ~8 s.

Since [ADR 0022](../../decisions.md#adr-0022)
a backend can say otherwise: `radiant_rx_filter.wild_last` and
`caps.filter_wildcard_dev` let one window match every device number, and the
sweep is then one set. Both nRF (1 set instead of 32) and cc26xx (2 hardware
bytes, so 1 set instead of 128) do so by default under
`CONFIG_RADIANT_SEARCH_SHORT_MATCH`; `long_match.conf` / `ti_long_match.conf`
turn it off.

**`max_addr_groups` is the one that was missing, and its absence was a live
bug.** The nRF's eight logical addresses are not eight independent addresses:
logical 0 is `BASE0 + AP0` and logical 1..7 are `BASE1 + AP1..AP7`, so a window
expresses at most **two distinct bases**. That falls out exactly right for
search and exactly wrong for tracking:

| Format | Address | Group | Prefix | Fits |
|---|---|---|---|---|
| Search, 3-byte | `[A6 C5 devnum_lo]` | `[A6 C5]`, shared by every filter | `devnum_lo` | **8** |
| Tracking, 5-byte | `[A6 C5 dnl dnh dtype]` | `[A6 C5 dnl dnh]` — carries the device number | `dtype` | **2** |

So two tracked channels share a window only if they have the same device
number, which is to say never. Until this field existed, `radiant_sched.c` read
`max_filters` for both cases, built merged tracking windows of eight, and the
backend refused every one with `RADIANT_RADIO_ENOTSUP` — a refusal that was then
charged to whichever channel happened to be leading the merge. On a bench that
reads as one healthy sensor failing at random.

`radiant/tests/fake_radio.c` models the constraint too, and that is the
part that keeps it fixed: the preset used to advertise eight filters with no
base model at all, which is precisely why CI could not see any of this. **A mock
more capable than the hardware certifies the bug it was written to catch.**

ADR 0005's "32 sensors do not cost 32 windows" survives, with a corrected
number: sixteen windows rather than four. Merging still halves the cost; it does
not divide it by eight.

---

## The merge reach: literal overlap

Lines 710-730 of `docs/backends.md` at a6f18c68.

**It used to require literal overlap**, which reached only twice the tracked
guard (`radiant_channel_guard_us()`, 100 µs once locked) — about 200 µs.
Everything between that and the advertised lead was a **bad band**: two tracked
channels landing there could neither merge nor be armed in sequence, so the
later one was dropped deterministically every period until the two masters'
crystals drifted apart. It is invisible at one channel, which is why every loss
figure on this page and in `testing.md` missed it. Cost: about 0.96 % of slots
per channel at eight tracked sensors, against the corroborating three-channel
record of 0.43 / 1.24 / 0.41 % versus 0.139 % for one.

The band is `max(0, L − 2G)` wide for an advertised lead `L` and a locked
guard `G` of 100 µs: zero on nRF54L15 (168 µs), 128 µs on nRF52840 (328 µs),
and 256 / 416 µs on the same parts with `CONFIG_RADIANT_PHY_LR_CODED=y`
(456 / 616 µs). Lowering the lead only narrows the band; tying the reach to the
lead removes it on every part.

What it costs now: the merged window spans the dead gap between the pair rather
than only their overlap, so up to `arm_lead` of extra receive per merged pair
per period — about 0.07 % duty at 4 Hz, receive current, no airtime. Rule 4
(`RADIANT_SCHED_MERGE_SPAN_MAX_US`, 2000 µs) is unchanged and still bounds the
total span; a merged pair at Δ = 168 µs spans 368 µs.

---

## Denied tracked windows

Lines 737-749 of `docs/backends.md` at a6f18c68.

**When a pair cannot be served at all, the loser alternates** ([ADR 0024](../../decisions.md#adr-0024)).
A bounded receive that lost the last contention (expired behind another
operation, or was cut short by one) is served ahead of an earlier window that
would leave it unhearable, so neither channel loses two contended slots in a
row. The scheduler's own drops (`DONE_MISSED`, `DONE_ABORTED`) reach the host as
`EVENT_CHANNEL_COLLISION`, are charged like a denial and never count toward
`RX_FAIL_GO_TO_SEARCH`. A tracked window the arbiter refused (`DONE_DENIED`,
another radio stack took the slot) is reported the same way since 2026-11-21
(ADR 0024 amendment), still never as `RX_FAIL`; a denied master transmit stays
silent. Rule 4 caps the union only past the leader's open, so
when alternation makes the later channel the leader, the earlier one still
merges in behind it and both are heard. 0xF7 page 11 counts `slots_collided` and
`turn_yields`.

---

## EFR32

Lines 1096-1120 of `docs/backends.md` at a6f18c68.

**Three of those six were since tested for real, on different silicon.** The
CC13x2/CC26x2 backend is built, runs, and reaches all three: its timer is a
32-bit RAT that wraps every 1073 s, it has exactly two sync words and does
sweep 128 sets, and its CRC engine cannot express ANT's so the CRC is folded
into software. All three held without a HAL change. What did *not* hold was a
constraint none of the six anticipated — how far apart two simultaneously
armed addresses have to be — and
[ADR 0014](../../decisions.md#adr-0014) records what the
whole exercise cost. Anyone starting the EFR32 backend should read it first:
RAIL matches sync words with a correlator too, and
`caps.min_filter_hamming_bits` is currently 0 in the RAIL column because it is
*unmeasured*, not because it is known to be unconstrained.

**It is not built in the first pass, and the reason it is not chosen yet is a
number that has not been measured.** Silicon Labs' ~-105 dBm sensitivity figure
for the xG24 is quoted for **BLE 1M** — 1 Mbps at 250 kHz deviation. ANT is
1 Mbps at ~170 kHz deviation, a different RX filter bandwidth, so the number
does not transfer. Spike C derives the achievable figure for an ANT-compatible
PHY from the Radio Configurator and confirms it on the bench, against the
nRF52840, on the same attenuated link used for the Phase 4 baseline — same
method, same transmitter, two receivers. The result, a dBm or
attenuation-equivalent figure for the ANT PHY on both parts, is written into
this document. Committing to EFR32 on a sensitivity argument before that is
exactly the kind of assumption that costs months if the real gain is 6 dB
rather than 10.

---

## Backends that were rejected

Lines 1126-1131 of `docs/backends.md` at a6f18c68.

| Candidate | Why not |
|---|---|
| **nRF24L01+** | Not selected — though the frame mapping onto ShockBurst is what validates the whole design (the nRF24AP2 was an ANT MCU bonded to an nRF24L01+ core), and the HAL would not preclude one |
| **SX1280** (2.4 GHz LoRa) | It *can* do ANT's PHY, but its CRC engine covers payload only while ANT's CRC includes the network address, so it needs software CRC — and it lands near −93 dBm, worse than the nRF52840 already in hand, while the CSS long-range mode that makes LoRa interesting is unusable for ANT. A two-radio gateway (ANT on 2.4 GHz, LoRa sub-GHz backhaul) is an *application* of the telemetry envelope, not a backend |
| **nRF5340** | Dropped from v1 **for `sdk-ant`**, and that is now the *only* sense in which it is rejected — `radiant` **runs on it**, on the network core, verified on air. See the note below. sdk-ant needs a whole RPC subsystem for the cross-core RADIO, which is why `apps/common/ant_serial_bridge.c` branches on `CONFIG_ANT_NP_HOST` |
| **A 2 Mbps mode** | Saves ~2 µA and costs ~3 dB of sensitivity. Wrong trade for every stated goal |

---

## radiant on the nRF5340 network core

Lines 1135-1186 of `docs/backends.md` at a6f18c68.

`CONFIG_ANT_NP_HOST` is correct and unchanged for `sdk-ant`, whose protocol
library needs the RPC subsystem that name refers to.

**`radiant` no longer has that constraint. The nRF5340 DK is a working ANT+
endpoint as of 2026-08-23**, on the **network core**, built as
`apps/dongle -b nrf5340dk/nrf5340/cpunet -- -DANT_RADIO=core
-DRADIANT_BACKEND=nrf`. Measured against an nRF54L15 DK transmitting a
bicycle-power profile: channel opened, searched, acquired and **tracked
device #14871 for 60 s at 240/240 packets, −0.01 % loss**, power and cadence
decoded within 1.6 and 1.5 of nominal. That is ANT channel tracking, not the
promiscuous capture of Spike B.

The port was three things, and the reason it was small is that almost
everything in `radiant_radio_nrf.c` was already feature-detected against MDK
symbols rather than against Zephyr SoC symbols — `DPPIC_PRESENT` (the
`PUBLISH_`/`SUBSCRIBE_` endpoint layer), `RADIO_MODECNF0_RU_Msk` (fast
ramp-up), `RADIO_MODE_MODE_Nrf_1Mbit` (the ANT PHY). All three are satisfied
on this core, so none of that code needed touching:

1. **Timing constants**, the one genuinely per-series `#if` chain: a
   `SOC_COMPATIBLE_NRF53X` branch with `ARM_SETUP_US = 280`, bracketed from
   Nordic's own `nrf_802154_delayed_trx.c` figures, which rate NRF53 *slower*
   to set up a delayed operation (360/290 µs) than NRF52 (270/270) despite the
   same 64 MHz clock.
2. **`depends on … || SOC_COMPATIBLE_NRF53X`** in `radiant/Kconfig`.
3. **Transmit power**, the only genuine hardware *gap* found. This core's
   RADIO has **no positive TXPOWER setting at all** — `0dBm` and then only
   negative, where nRF52840 and nRF54L15 both carry the full +2…+8 dBm
   ladder. `RADIANT_NRF_TXP_MAX_DBM` now feeds both the table and
   `caps.tx_power_max_dbm`, because the core clamps requested power against
   caps and a caps value of 8 on a part whose ceiling is 0 would report
   success at a power never transmitted.

**That 8 dB matters when comparing loss figures.** An nRF5340 endpoint
transmits up to 8 dB weaker than a Feather at the same requested power, so a
number measured on one is not comparable with the other without accounting
for it.

**What is still not done is USB.** The USB device peripheral is a `cpuapp`
peripheral and the RADIO is a `cpunet` peripheral, so no single image holds
both, and the two board files split the board accordingly:
`nrf5340dk_nrf5340_cpuapp.conf` is USB with no radio (descriptor and
enumeration work), `nrf5340dk_nrf5340_cpunet.conf` is radio with ANT serial
out a UART. Joining them needs an IPC byte transport plus an app-core USB
bridge — the `ant_transport.h` seam is the right shape for it, but it is two
images, sysbuild wiring and a bench cycle, and it has not been attempted.

The cpunet image also needs `apps/dongle/nrf5340_appcore` programmed
alongside it: `RESET.NETWORK.FORCEOFF` and the `PIN_CNF[n].MCUSEL` grant for
uart0's pins are both application-core-only jobs. Without it the image runs
perfectly and talks to nothing.

---

## Transports: the UART row

Lines 1196-1200 of `docs/backends.md` at a6f18c68.

| Transport | Where it applies | Status |
|---|---|---|
| `USB_LEGACY` | nRF52/nRF53 — anything with a Nordic USBD peripheral | The shipping build. Verified against Zwift |
| `USB_NEXT` | Same, plus every nRF54 part that has USB at all | Verified on a Feather against a real host; DWC2 itself untested |
| `UART` | Parts with no USB device peripheral, e.g. nRF54L15 | Builds and links; not yet run on hardware |

---

## The USB serial literal

Lines 1277-1285 of `docs/backends.md` at a6f18c68.

`CONFIG_USB_DEVICE_SN` is not the serial a host sees, despite looking like it.
Zephyr's `usb_update_sn_string_descriptor()` replaces it at runtime with the
HWINFO device ID — the nRF52840's 8-byte FICR DEVICEID — so every dongle has
always had a per-unit serial. What the literal controls is how much of it
survives: Zephyr keeps the low `sizeof(SN)/2` bytes and then copies only
`strlen(SN)` characters of the hex. At the old 7-character `"ANT0001"` that
truncated a 16-character ID to `183A618`, and logged a length-mismatch warning
on every boot. It is now a 16-character placeholder, which is the width that
matches DEVICEID exactly.

---

## Build targets: the SDK version note

Lines 1312-1323 of `docs/backends.md` at a6f18c68.

> **READ THE SDK VERSION IN THESE COMMANDS AS v3.4.0.** Many of the invocations
> below still spell `C:\ncs\v3.2.4\zephyr`, from when every dongle target was an
> sdk-ant build and v3.2.4 was that library's hard constraint. Shipping images
> are cut from the clean-room backend as of 2026-08-20 and track the current
> SDK; `build_all.ps1` defaults to v3.4.0. Only `-Backend sdk_ant` still needs
> `-NcsVersion v3.2.4`, and it needs it explicitly.
>
> **The Feather target carries the RGB activity indicator.** Its release row
> applies `rgb.conf` together with `-DEXTRA_DTC_OVERLAY_FILE=rgb_feather.overlay`;
> either without the other fails the build by design. There is no longer a
> separate `feather_rgb` image — there were two Feather builds of shipping shape
> and one of them was never handed to anyone.

---

## nRF54 builds

Lines 1386-1389 of `docs/backends.md` at a6f18c68.

Two nRF54 targets exist. Neither is a product yet — cheap nRF54 dongles are not
on sale — but both build against the real `lib/nrf54l/libant.a`, which is
shipped in sdk-ant and does apply here: `SOC_NRF54LM20A` and `SOC_NRF54L15`
both select `SOC_SERIES_NRF54LX`, and that is what `ANT_LIB_DIR` keys on.

---

## Stub build: the NCS pin

Lines 1475-1483 of `docs/backends.md` at a6f18c68.

**v3.4.0 is no longer special here** — see the SDK note at the top of this
section. It used to be, and the reason is worth keeping: the stub links no
`libant.a`, so it was once the only target that did not care which NCS it got,
while every other one was an sdk-ant build pinned to **NCS v3.2.4, toolchain
bundle `fd21892d0f`**. That pin is now a property of the *comparison* build
alone, because sdk-ant v2.1.0's Kconfig keys `ANT_LIB_DIR` off
`CONFIG_SOC_SERIES_NRF52X` and Zephyr 4.4 in v3.4.0 renamed that symbol to
`CONFIG_SOC_SERIES_NRF52`, so the link goes looking for a `libant.a` that is not
there.

---

## Background scan and proximity search

Lines 1519-1566 of `docs/backends.md` at a6f18c68.

**Reachable two ways, as of 2026-08-10.** `radiant` implements background
scan at the module level through `RADIANT_SEARCH_MODE_SCAN`, and there are two
routes in from the wire. The first is ext-assign — the
`API_EXT_ASSIGN_BACKGROUND_SCAN` bit on `radiant_ant_channel_assign()`, which is what
`radiant_api.c` reads to choose `RADIANT_SEARCH_MODE_SCAN` over
`RADIANT_SEARCH_MODE_ACQUIRE` for one channel at a time. The second is
`MESG_OPEN_RX_SCAN_MODE` (`0x5B`) itself, now handled in
`apps/common/ant_serial_bridge.c`: it refuses with `RADIANT_WIRE_CLOSE_ALL_CHANNELS` unless
every channel is closed, then takes channel 0 through the same ext-assign path
in one call instead of three.

Since 2026-11-11 that reassign keeps the host's channel 0 setup, as Rev 5.1
§9.5.4.5 requires ("opens an already assigned and configured channel 0"). The
bridge reads back the type, network, channel ID, RF and period through the
existing `radiant_ant_*` getters, reassigns with the always-search bit and writes the
five back. Before, the scan ran as a wildcard slave on network 0 at RF 66, the
power-on default, so a host that had set RF 57 and the ANT+ key found nothing.
Three settings do not survive, because the backend-neutral API has no getter
for them: the inclusion/exclusion ID list, the low-priority search timeout and
the search priority. A master channel 0 is refused with
`CHANNEL_IN_WRONG_STATE`, since a master cannot scan. An unassigned channel 0
keeps the old wildcard fallback.

This was a real gap until it was closed, not a hypothetical one:
`archive/host-api/ant_dll_exports.json` records `ANT_OpenRxScanMode` as
`"zwift_uses": true` — `ZwiftApp.exe` resolves it — and the capabilities reply
`radiant` sends advertises the bit *on*, unlike `sdk_ant`/`stub`, which
report it off. A host that reads that advertisement and calls
`ANT_OpenRxScanMode` on this backend would have gotten `INVALID_MESSAGE` for a
capability it was just told existed — the exact trap
[`docs/gotchas.md`](../../gotchas.md) warns about, just not caught by
`tools/ant_features.py`, whose coverage check only walks
`ADVANCED_OPTIONS_3`; this bit lives in `ADVANCED_OPTIONS_2`. The conformance
transcript still records `MESG_OPEN_RX_SCAN_MODE` as excluded, deliberately —
see `tools/ant_conformance.py`'s `EXCLUDED` list — because opening a real
scanning channel puts the radio on air and breaks the transcript's
determinism, independent of whether the message is implemented.

**Proximity search, as of 2026-11-24.** `radiant` enforces `0x71` at the
ACQUIRE claim in `radiant_search.c` (`radiant_search_id_filter.min_rssi_dbm`,
counted in `stats.prox_rejected`), with Nordic's approximate nRF51 bin levels
(table in [`ant-serial-protocol.md`](../../ant-serial-protocol.md#proximity-search-0x71)),
and clears it on acquisition as ANT does. The capability bit and the setter
follow `caps.has_rssi`, so the advertisement and the filter cannot disagree.
The two stacks do not share a bin table: sdk-ant's bins are its own, and their
levels are not published beyond Nordic's approximate figures, so a bin is
"about the same distance" on both and not more. Before this date `radiant`
refused every non-zero threshold and did not advertise the bit.

---

## Optional features: the read side

Lines 1630-1632 of `docs/backends.md` at a6f18c68.

The read side is unconditional. Those are getters and cannot change what the
radio does. One thing they *can* do is mislead: they were misframed until
`tools/ant_features.py` compared a reply against what had been written.

---

## The tail nobody was charged for

Lines 756-789 of `docs/backends.md` at a6f18c68.

The other half of the same arithmetic, and it cost more. When `arm_next()`
truncates a background scan chunk to fit in front of a committed tracked
window, the gap it leaves is **three** things, not two: the lead the tracked
window needs to be armed, the PHY reconfiguration between them, and **the tail
of the chunk being truncated**.

That third term was missing. A receive window does not end at its `t_close` —
`t_close` is the latest acceptable `t_sync`, and `t_sync` is the end of the
*address*, so a frame arriving at the last legal instant still has its body and
CRC to deliver and the receiver stays on for them. Truncating to
`committed - lead` therefore hands the entire lead to that tail.

Measured on an nRF54L15 DK with one tracked channel and a background-scanning
channel (the extended-assign byte a fitness app sends, which is what makes the
sweep run chunks back to back): the chunk's terminal arrived **149 µs** after
its `t_close` — 112 µs of search-format tail plus the `DISABLED`→ISR path —
against a `min_arm_lead_us` of exactly 149. The tracked window was then armed
with **23 µs of its 254 µs span left**, heard nothing, and the following window
was fine. A clean `OK FAIL OK FAIL` at 50.0 % loss, matching two Zwift captures
and reproducible with `tools/ant_search_contention.py`. Charging the tail took
it to **0.0 %**.

Neither the scheduler nor the API ztest could see it: `fake_radio.c` ends an
operation at its `t_close`, and real silicon does not. So the guard is
`radiant_sched.test_a_truncated_scan_leaves_room_for_the_chunks_own_tail`,
which asserts the **schedule** — the gap between a truncated chunk's close and
the next tracked window's open — rather than the outcome a punctual mock cannot
produce.

The airtime half is derivable from the format and the scheduler computes it
(`radiant_frame_tail_us()`). Anything a backend holds *beyond* the frame is
`caps.rx_close_hold_us`, and the CC26x2 declares 508 µs of it.

---

## nRF54 builds: the hardware-verified claim

Lines 1412-1415 of `docs/backends.md` at a6f18c68.

That target is hardware-verified: reset returns the startup message,
capabilities reports the same `080800b23200fd8d0f` the USB builds do, and a
wildcard channel hears real ANT+ sensors. It proves the half the nRF52840
boards cannot — that ANT, MPSL and the clock work on nRF54L silicon.

---

## ant-radio-link.md: the "used to" passages

Three passages of `docs/ant-radio-link.md` at a6f18c68 said what the document
used to claim. The reference now states each one in present tense; the old
text, verbatim:

- Lines 501-502 (the `PCNF0 = 0` form):

  > It used to be described here as a known-good alternative, on the reading that `CRCINC=1` was
  > preferable because "it keeps the length byte a length byte". There is no length byte. It is

- Lines 554-556 (tracking's `PCNF0` row):

  > Tracking's `PCNF0` row is the Spike B correction; the `S0LEN=1, LFLEN=8, CRCINC=1` form it used to
  > carry is a broadcast-only receiver. The two configurations now differ only in address length and
  > body length, which is a simplification the bench bought rather than one anybody designed.

- Lines 791-792 (the Spike B lead):

  > **This section used to say "an open question, not an answer", and it was the single most important
  > unknown in the public record. It has run twice.** `docs/evidence/spike-b-results.md`.
