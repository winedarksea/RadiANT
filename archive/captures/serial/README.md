# `archive/captures/serial/` — `.antser` host&harr;dongle byte traces

Checked by: `tools/test_ant_golden.py`, which replays every `.antser` here in
the CI `host-tests` job and re-hashes it against the summary of the same
basename in `archive/benchmarks/`.

**Status (2026-11-12): three conformance transcripts, all hashed. The two
radiant ones compare equal again (`--compare` masks the serial bytes; see "The
cc26xx re-record, 2026-11-12").**

| File | Recorded from | Summary in `archive/benchmarks/`? |
|---|---|---|
| `conformance-cc26xx.antser` | LAUNCHXL-CC26X2R1 (CC2652R) over the XDS110 backchannel at 57600, re-recorded 2026-12-09 at master 887c5553 (before that 2026-11-12; originally the CC2652P dongle, 2026-08-21) | **yes** — `conformance-cc26xx.json`, updated the same day |
| `conformance-nrf-radiant.antser` | Pro Micro (nRF52840, `EE6986854FD72803`), `apps/dongle` over USB, re-recorded 2026-12-09 at master 887c5553 (before that 2026-11-12; earlier the nRF54L15 DK over UART, originally an nRF52840) | **yes** — `conformance-nrf-radiant.json`, added the same day |
| `conformance-sdk-ant.antser` | the sdk-ant build (the Tier 1 reference) | yes |

**The hash check silently skips a transcript that has no summary.**
`test_the_transcript_is_still_the_one_that_was_recorded` does `continue` when
it cannot find one, and then only asserts that it checked *at least one* file.
So for as long as `conformance-sdk-ant.json` was the only summary, the other
two transcripts could have been edited to anything and the suite stayed green.
`conformance-cc26xx.json` and `conformance-nrf-radiant.json` close that: every
transcript here now has a summary.

**Why cc26xx was re-recorded, and what it says about the other two.** The
2026-08-20 fix to `send_startup()` (reason byte `0x00` -> `0x20`, see
`apps/common/ant_serial_bridge.c`) changes one frame that every case repeats.
Diffing the re-record against the committed file found **289 differing records
of exactly two kinds**:

    288x  - < a4016f00ca            ->  - < a4016f20ea
      1x  - < a40954200300ba2600d5000192 -> - < a40954200300b22600d500019a

The first is that fix. **The second is not, and predates it**: advanced-options
`0xba` -> `0xb2` is bit `0x08`, `CAPABILITIES_SERIAL_NUMBER_ENABLED`, which
`antr_capabilities_get()` stopped advertising when that claim was found to be
unbacked. So the committed cc26xx baseline had *already* been stale for one
landed fix before anyone diffed it — which is what an unhashed, never-re-run
reference decays into.

The transcript is byte-reproducible: two independent recordings of the same
board minutes apart both hash to
`15705b5a0827ee54b9c17232b53351911ce244bbfd3631dc4c83980b89b78bf6`.

**The nRF re-record, 2026-11-06.** `conformance-nrf-radiant.antser` was
re-recorded from `apps/dongle` at the v1.2.0 release candidate on the nRF54L15
DK over UART (`--port`), which flashes unattended where the nRF52840 Dongle
needs a DFU press. Its diff against the old file is exactly the two kinds above
(288 startup frames, 1 capabilities frame), two recordings hash identically,
and the hash is the cc26xx one: a different chip and radio HAL produce the same
bytes, so a `--compare` of the two radiant transcripts now passes.
`conformance-sdk-ant.antser` is deliberately left alone: it can only be
recorded while a working sdk-ant build exists, so it is a frozen record of what
the bridge did on 2026-08-09, not a statement about today's firmware. Read a
diff against it accordingly — the startup frame and the capabilities byte above
are expected differences, not regressions.

**The nRF re-record, 2026-11-09.** Re-recorded on the nRF54L15 DK from the
integrated image, after `advanced_options_3` stopped advertising search sharing,
selective data update and encrypted channel, whose commands are only stored. The
diff against the 2026-11-06 file is one record, the capabilities reply:

    - < a40954200300b22600d500019a  ->  - < a40954200300b226000500014a

`conformance-cc26xx.antser` still has `0xd5` and needs a CC2652 to re-record, so
a `--compare` of the two radiant transcripts reports this one record until then.
The 2026-11-06 statement that the two hashes match describes that date only.

**The nRF re-record, 2026-11-11.** Re-recorded on the Pro Micro over USB after
the bridge started answering `MESG_REQUEST` for `0x61` and `0xC6` with the
board's serial number. Two recordings hash identically
(`077192e9…eb13`). The diff against the 2026-11-09 L15/UART file is:

    4d-request-capabilities-0:  < a40954200300b226000500014a -> < a40954200300ba260005000142
    + 4d-request-get-serial-num-0/valid   < a404610328d74f72      (serial 0x4FD72803)
    + 4d-request-serial-num-ext-0/valid   < a405c60328d74f00d4
    and every record after those two shifted, because --compare is positional

Every case before them is byte-identical, so the nRF52840 over USB and the
nRF54L15 over UART still answer the same bytes. The serial bytes are the
board's own, so this transcript's hash is specific to this Pro Micro. `--compare`
masks the serial (and the checksum) of 0x61/0xC6 replies, so two boards still
compare equal.

**The nRF re-record, 2026-11-11 (later).** Re-recorded on the same Pro Micro
over USB at the end of `fix/spec-rev51-gaps`. Three recordings, the last two
from a clean start, hash identically (`3104ad79…fe0c`; the first carried a
stale close-channel reply from the previous bench script and is discarded).
The text diff against the earlier 2026-11-11 file is:

    78-config-adv-burst/... capabilities:  < a4047803010000da -> < a4047803000000db
    + ten cases c5-sleep/* and c7-set-usb-descriptor-string/*, each refused
      with INVALID_MESSAGE (0x28)

The first is advanced burst no longer advertising frequency hopping. The second
is `protocol/ant_wire.yaml` pinning `MESG_SLEEP_ID` at 0xC5 and Set USB
Descriptor String at 0xC7 from the public Rev 5.1 document: the case generator
probes every id with a value, so the transcript now also shows that both are
unbridged. Nothing else changed byte for byte. That includes 0x79 (its legacy
2-byte form is what the cases send) and 0x6E (its replies are the same). `--compare`
against the cc26xx transcript is positional, so it now also reports those
ten inserted cases until cc26xx is re-recorded.

**The cc26xx re-record, 2026-11-12.** Re-recorded on the LAUNCHXL-CC26X2R1
(`apps/dongle_ti`, arm 1, master 412d379) over COM11 at 57600. Against the
2026-08-21 CC2652P file the diff is exactly what the three nRF re-records above
predicted:

    4d-request-capabilities-0:  < a40954200300b22600d500019a -> < a40954200300ba260005000142
    78-config-adv-burst/... capabilities:  < a4047803010000da -> < a4047803000000db
    + 4d-request-get-serial-num-0/valid   < a4046107f9c626df      (serial 0x26C6F907)
    + 4d-request-serial-num-ext-0/valid   < a405c607f9c6260079
    + ten cases c5-sleep/* and c7-set-usb-descriptor-string/*, each refused
      with INVALID_MESSAGE (0x28)

`ant_conformance.py --compare conformance-nrf-radiant.antser
conformance-cc26xx.antser` reports 0 differing records of 1319 and exits 0.

**Both re-recorded 2026-12-09 (8 networks, ADR 0029).** Release-row images
from master 887c5553 (`build/worktree_archive_20261209/wt_net8_ff6b0e06/`): Pro
Micro `radiant_dongle_promicro.uf2`, LaunchXL
`radiant_dongle_cc26x2r1_launchxl.hex`. Each file changed in the same five
cases, two from the 8-network work and three from earlier changes that the
2026-11-12 files predated:

    4d-request-capabilities-0   max_networks 03 -> 08 (ADR 0029 part A), and
                                advanced_options_2 0x26 -> 0x36, prox search
                                (merged 2026-11-25)
    46-network-key/malformed-param-ff   INVALID_PARAMETER_PROVIDED -> NO_ERROR:
                                any key is accepted (ADR 0029)
    46-network-key/malformed-long       NO_ERROR -> INVALID_MESSAGE: exact 0x46
                                length (5c327a23, 2026-11-24)
    71-prox-search-config/malformed-long  NO_ERROR -> INVALID_MESSAGE: the
                                0x71 length rule of the same series
    4d-request-config-adv-burst-0  packet byte 03 -> 01 (79b736ae, 2026-12-08:
                                advertise the 8-byte packets sent on air)

Two Pro Micro recordings hash identically (sha256 4b7a600f…aa23; cc26xx
7fddbf81…a8f2), and `--compare` of the two new files again reports 0 differing
records (1318 records, 296 cases).

This was also the first on-hardware check of the TI serial-number path. The
serial is the low four bytes of the chip's IEEE MAC: hwinfo is built with
`ALWAYS_USE_FACTORY_DEFAULT` and `USE_IEEE_MAC`, so it reads FCFG1
`MAC_15_4_0` and ignores CCFG. A read-only DSS read of this chip gave
`MAC_15_4_0 = 0x26C6F907`, `MAC_15_4_1 = 0x00124B00` (EUI-64
00:12:4B:00:26:C6:F9:07, TI's OUI), with CCFG's `IEEE_MAC_0/1` erased, so the
wire serial `07 f9 c6 26` (little-endian 0x26C6F907) is that word. As with the
Pro Micro's, this transcript's hash is specific to this board.

Where [`../radio/`](../radio/) records what went over the air, this records
what went over USB: the `0xA4`-framed serial protocol, byte for byte, in both
directions. It is the layer `src/ant_serial_bridge.c` implements and
`protocol/ant_wire.yaml` describes, and it is the layer the checksum bug lived
in.

## Why this exists at all

Because a test written by the people who wrote the code cannot catch a mistake
in the *rule* both sides implement.

The parser seeded `running_xor = 0` instead of the `0xA4` SYNC byte it had just
consumed, so every checksum was off by exactly `0xA4` and every frame a real
host sent was dropped without a word. `tools/ant_probe.py` made the identical
mistake in `frame()`. Firmware and tools agreed perfectly with each other and
with nothing else in the world; the whole suite passed — probe, scan, eight
channels, real sensors, ack and burst — and Zwift listed the dongle and never
executed a single command.

A constant-for-constant cross-check between `src/ant_wire.h` and
`tools/ant_wire.py` **would have passed too**. Both sides had `SYNC = 0xA4` and
agreed. The bug was in a rule, not a constant.

What catches a rule is a third implementation neither side wrote. `ANT_DLL.dll`
exports `ANT_SetDebugLogDirectory` (ordinal 132 — see
[`../../host-api/`](../../host-api/)), and the `Device0.txt` it writes is
Garmin's own account of Garmin's own `Tx`/`Rx` bytes. Normalised, that becomes
the fixture set here.

## The format — proposed contract

`tools/ant_trace.py` is owned by the Wave 1 `tools-new` agent, not by this
archive. **The shape below is the contract this directory is specified
against**; if that agent chooses differently, this file is what should change
to match, and the capture set below still applies.

Line-oriented ASCII, mirroring `.antcap`'s design rules — one `sscanf` per
line, deliberately not JSON, `#` for comments, first line the header:

```
# ant serial capture v1: <seconds|-> <dir> <framed message, hex>
# tools/ant_trace.py from Device0.txt, Zwift 1.x, 2026-08-08
0.000000 > a4014a00ef
0.014200 < a4016f20fa
0.014850 > a4024d005400bf
```

| Field | Meaning |
|---|---|
| `<seconds>` | `%.6f` relative to the first record, **or the single character `-`** |
| `<dir>` | `>` host to dongle (`Tx`), `<` dongle to host (`Rx`) |
| `<hex>` | The **complete** frame: SYNC, length, message id, payload, checksum. Lowercase, no separators |

Three decisions in that, each with a reason:

**The whole frame, including SYNC and checksum.** A capture that stores the
decoded payload cannot catch a framing bug, which is the only class of bug this
file exists for. Store the bytes that were on the wire.

**Direction is a column, not two files.** Ordering across directions is the
thing under test — a reply that arrives before the command that caused it, or
an unsolicited event interleaved into a request/response pair, is invisible if
the two directions are recorded separately.

**The timestamp may be literally `-`, and for conformance runs it must be.**
Tier 1's acceptance criterion is that two `.antser` files are **byte-identical**
(`docs/testing.md`). Real timestamps never repeat, so a transcript carrying
them can never be diffed. `tools/ant_conformance.py` therefore writes `-` in
that column: a conformance transcript is a statement about bytes and ordering,
not about timing. `tools/ant_trace.py` writes real timestamps, because a trace
lifted from `Device0.txt` has them and the inter-frame timing is part of what
makes it worth keeping. Parsers accept both; a diff-based test simply requires
both sides to have been produced in the same mode.

### On `Device0.txt`'s own format

**Not documented here, because no sample was to hand when this was written and
guessing at it would be worse than saying so.** Absorbing whatever shape it
actually has is `tools/ant_trace.py`'s entire job, and the first thing that
agent should do is capture one and write the real line format into this
section. What is known from `docs/gotchas.md` is only that it contains Garmin's
`Tx`/`Rx` bytes in a form a human can XOR by hand.

## How one is produced

Two sources, and both belong here.

**1. From a real host, via `ANT_DLL.dll`.** Call `ANT_SetDebugLogDirectory`
before `ANT_Init`, run a session, then normalise:

```powershell
python tools\ant_trace.py <dir>\Device0.txt --out zwift-pairing.antser
```

This is the one that is worth the most and is the most perishable: it needs a
Windows machine, an installed ANT driver, `ANT_DLL.dll`, and an application
that drives a real session. Every one of those is a dependency on somebody
else's software continuing to exist.

**2. From our own conformance run**, which needs one board and no radio:

```powershell
python tools\ant_conformance.py --serial <suffix> --out sdk-ant.antser
python tools\ant_conformance.py --serial <suffix> --out core.antser
fc /b sdk-ant.antser core.antser     # byte-identical is the pass
```

## What to record — the bench session's shopping list

| File | Source | What it pins down |
|---|---|---|
| `zwift-pairing.antser` | `Device0.txt`, Zwift pairing a power meter, an HRM and a trainer | The message sequence a real fitness app opens with, in order, including `ANT_SetTransmitPower` (`0x47`) — the message whose absence stalled the search |
| `zwift-erg.antser` | `Device0.txt`, a ride with resistance changes | Acknowledged data in anger. This is how Zwift sets trainer resistance, and it is on the critical path for Spike B |
| `conformance-sdk-ant.antser` | `tools/ant_conformance.py` against the sdk-ant build | **The Tier 1 reference.** Every message `dispatch()` implements, valid and malformed, with the reply framing, the response codes, the error mapping and the leading-index-byte shapes |

The third one is the A/B baseline for the entire Tier 1 gate and is as
perishable as the performance numbers in [`../../benchmarks/`](../../benchmarks/):
it can only be recorded while a working sdk-ant build exists. Record it early.

Also worth capturing while a host is in the room, cheap and not otherwise
recoverable: the **capabilities reply** a genuine ANT USB-m returns, next to
ours. `docs/ant-serial-protocol.md` decodes our `080800b23200fd8d0f` bit by
bit; having the real stick's alongside is what would settle any future argument
about a capability bit.

## Where these end up

`tools/test_ant_golden.py`, in the CI `host-tests` job — the one job that needs
no secret and therefore runs on forks. Together with the golden frame vectors
in `tools/test_ant_wire.py`, these are the third implementation. They are the
reason `scripts/gen_ant_wire.py` generates constants rather than cross-checking
them: generation makes one number appear in three places, and only a foreign
transcript checks the rules.
