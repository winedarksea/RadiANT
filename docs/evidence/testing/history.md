# testing.md: bench results and superseded wording

Checked by: nothing — treat as narrative.

Each section below is a passage of
`docs/testing.md` as of commit a6f18c68, moved here unchanged when the page
was rewritten in present tense. Relative links are repointed to resolve from
this directory and headings inside a passage are demoted two levels; nothing
else is edited. The current procedures are in [the testing page](../../testing.md).

---

## C unit tests on Windows

Lines 134-142 of `docs/testing.md` at a6f18c68.

C unit tests used to be a different story: `native_sim` does not build on
Windows — no host C compiler, no QEMU — so `west twister` cannot run there,
and that was taken to mean the ztests in `radiant/tests/` execute only in
CI on Linux.

**That inference was wrong, and it cost the suite its first run.** The suites
touch no hardware at all: they drive the module against `tests/fake_radio.c`, a
mock HAL with a virtual clock. The board is not the thing under test — it is
merely a C runtime with a UART, and an attached DK is one that is available now.

---

## The first full twister run on Linux

Lines 161-165 of `docs/testing.md` at a6f18c68.

`native_sim` needs Linux, not GitHub. Any Linux machine can run the `ztest` job's
own command, and a rootless Ubuntu 24.04 container is enough to match its
environment without installing anything on the host. First run on 2026-11-09:
**13 scenarios, 4167 cases, all passed, in 78 s on 12 cores**, after about four
minutes of one-time setup and 3.7 GB of disk.

---

## What the first Linux twister run found

Lines 196-204 of `docs/testing.md` at a6f18c68.

What it found the first time it ran, which is the argument for it: seven suites
green, and `transfer` at 6 of 16. Ten of those failures were one cause — the
suite registered its own radio callbacks, but the transfer engine had been
redirected to post to `radiant_sched.c`, so nothing was ever armed. The
eleventh was real and in the test rather than the module: an assertion named
`RADIANT_CTRL_ACK_LAST_SEQ0` (`0xE2`) while its own comment said `0xF2`, and
`0xF2` — the complemented sequence bit, the third of the three silent failure
modes that file exists to catch — is what the engine had correctly emitted all
along.

---

## No CI job needs a secret: the sdk-ant token

Lines 208-243 of `docs/testing.md` at a6f18c68.

**As of 2026-08-20 there is no secret anywhere in either lane, including the job
that publishes.** Release artifacts are cut from the clean-room backend
([ADR 0001](../../decisions.md#adr-0001)) and the
token-gated `build-sdk-ant` job has been deleted, so a fork gets the entire
release matrix — artifacts included — rather than a skipped-build notice.

An sdk-ant build is still possible; it is just done by hand, on a bench, when an
A/B comparison is being run (`scripts/build_all.ps1 -Backend sdk_ant
-NcsVersion v3.2.4`). Nothing automated needs access to that repository.

The rest of this section is kept because it is the record of *why* delegating
that access was hard, and it becomes live again the moment anyone proposes
putting an sdk-ant build back into CI. `SDK_ANT_CHECKOUT_TOKEN` was a
**classic** PAT with `repo` scope, from an account granted access to
`ant-nrfconnect/sdk-ant`. Every cheaper option was tried and none worked:

- The automatic `GITHUB_TOKEN` is scoped to this repository alone, so it can
  never reach another organisation's private repo. A maintainer's *personal*
  access has to be delegated explicitly; that is the whole problem.
- A GitHub App token or a deploy key both need admin rights on
  `ant-nrfconnect/sdk-ant`, which individual contributors do not have.
- A fine-grained PAT works only if that organisation has opted into them.
- Under SAML SSO the PAT must additionally be authorised for the org, or the
  checkout fails **as though the repository does not exist** — a misleading
  error that reads like a bad revision rather than a permissions problem.

No network-key secret is required either, and never was: a dongle receives its
ANT+ network key from the host over `MESG_NETWORK_KEY_ID`.

**Which jobs run without a secret: all of them.** Every job in
[`.github/workflows/ci.yml`](../../../.github/workflows/ci.yml) — `host-tests`,
`ztest`, `generated-drift`, `readme-cap` and `import-smoke` — which is the
whole fast lane, and is what makes a fork's pull request green. And every job
in [`release.yml`](../../../.github/workflows/release.yml): `build-core` (which
publishes), `build-new-apps`, `build-node`, `build-treadmill` and `zero-cost`.
That lane runs only on a `v*` tag or a manual dispatch.

---

## Tier 3 before the switchover

Lines 397-402 of `docs/testing.md` at a6f18c68.

Zwift pairs a power meter, an HRM and a controllable trainer, and holds a
30-minute ride with resistance changes taking effect. Not automatable, and it
is the gate for making `radiant` the release default. Release artifacts stay
on the sdk-ant build until it passes, and the switchover is a recorded decision
in [`decisions.md#adr-0001`](../../decisions.md#adr-0001),
not a drift.

---

## Flashing the LaunchXL: the investigation

Lines 473-483 of `docs/testing.md` at a6f18c68.

Every `dslite` flash leaves COM14 — the XDS110 backchannel carrying the ANT
wire protocol — completely silent. Zero bytes, not garbage, to `ant_probe.py`
or to a raw ANT RESET frame over pyserial, on **every** image including the
null backend and a bare blink app, with the LED blinking and JTAG perfectly
healthy. It looks exactly like a firmware hang and once cost a long
investigation into an `RF_open()` hang that was never real.

`scripts/flash_ti.ps1` now pulses `xds110reset.exe` after each flash and the
problem is gone; there is nothing to do by hand and no USB replug is needed.
Two things about it are worth knowing anyway, because they are what makes it
work:

---

## The Phase C loss re-sweep

Lines 498-524 of `docs/testing.md` at a6f18c68.

`RX_BW_CODE`, `AA_FILTER_VALUE`, `AGC_REF_VALUE` and `RX_END_SLOP_US` in
`radiant_radio_cc26xx.c` are each backed by a Kconfig int/hex
(`CONFIG_RADIANT_CC26XX_RX_BW_CODE`, `..._AA_FILTER`, `..._AGC_REF`,
`..._RX_END_SLOP_US`), defaulting to the values already measured and
documented in each constant's own comment - a plain build is
byte-for-byte what it was before these existed. Sweep a rung with
`-DCONFIG_RADIANT_CC26XX_RX_END_SLOP_US=250` (etc.) on the command
line instead of editing the source and rebuilding by hand; measure loss
against a paced transmitter (`tools/ant_sim.py` or `tools/ant_sens.py`'s
master, never whatever happens to be transmitting in the room - see ADR
0014's own measurement-discipline section for why that matters) with
`tools/ant_verify.py`.

**Sweep the baseline twice, at the two ends of the sweep, or the whole thing
is unreadable.** This is not general advice, it is what the 2026-08-14 run
found: two runs of the *unchanged* default image, 80 s and ~320 packets each,
came out 1.57 % and 2.19 % — 0.62 pp apart, which is two packets. Every rung
inside that band is a tie, and the first version of this sweep (RX_END_SLOP_US,
single-pass, no control) is worth re-reading knowing it. Both re-swept
parameters turned out to be at the top of their curve already; the numbers are
in `archive/benchmarks/2026-08-13-radiant-cc26xx.json`.

Since `scripts/flash_ti.ps1` resets the backchannel itself, a rung is
`flash → start the transmitter → measure` in one unattended script, with
nobody touching the bench between rungs. That is visible in the data: mean
RSSI held within 0.9 dB across all six runs, against 5 dB of drift in the
earlier hand-replugged sweep.

---

## Tier 4: the longer-than-8-byte sub-case

Lines 535-545 of `docs/testing.md` at a6f18c68.

**The longer-than-8-byte sub-case is blocked, not skipped.** It used to read
"repeat with a longer-than-8-byte frame on air", on the grounds that such a
frame is the case most likely to upset a stock receiver's `MAXLEN` handling.
Nothing in this project can emit one. Spike B enabled advanced burst and sent
24-byte blocks; every one fragmented into three 8-byte packets, and no frame
with a payload other than eight bytes has ever been seen on air. The mechanism
that was supposed to carry them — a length byte — does not exist, so
`docs/decisions.md#adr-0005`'s extension axis 3 is withdrawn. Reinstate this check
when a non-eight-byte frame is actually captured with its control byte
decoded; until then there is nothing to test and no `MAXLEN` exposure to
measure.

---

## The bench floor: the tool measuring itself

Lines 879-897 of `docs/testing.md` at a6f18c68.

**Half of what this used to call the floor was the tool measuring itself.**
The bench sat at "about 1 %" for a long time, and the number was wrong.
`FrameReader` read from USB with a 250 ms timeout while an ANT+ power meter
transmits every 249.7 ms, so essentially every read was racing the packet it
was waiting for. libusb-win32 cancels the pending transfer when a read times
out, and a cancel landing on top of the dongle's answer loses it — the host
never sees the frame and the dongle, whose USB stack reported success, never
knows. It cost about 0.4 percentage points of invented loss and several ms of
invented jitter.

It hid for so long because a fabricated loss looks exactly like a real one in
every figure the report prints. The one thing that gave it away is that the
radio raises an `RX_FAIL` for a packet lost on the air and says nothing at all
about a packet lost after the radio already had it. Runs were losing about
twice what the radio would admit to. That comparison is now a check of its own
and fails on its own, so this cannot come back quietly.

With the timeout raised clear of the channel period, the same two boards on the
same desk measure **0.26, 0.43, 0.51 and 0.60 %** across 300 s runs, and every

---

## Common pages: 65 against 121

Lines 1004-1009 of `docs/testing.md` at a6f18c68.

- **Common pages come every 121 messages, not 65.** The generic ANT+
  common-page guidance says 65 and this tool used to enforce it, which failed
  the first certified transmitter it was ever pointed at. sdk-ant's own
  bicycle power profile settles it: `COMMON_PAGE_80_INTERVAL 119`,
  `COMMON_PAGE_81_INTERVAL 120`, commented *"Minimum: Interleave every 121
  messages"*.

---

## The heartbeat LED

Lines 1112-1115 of `docs/testing.md` at a6f18c68.

Watch that heartbeat for four seconds before concluding anything from it: it is
a 30 ms flash every 4 s now, not the 1 Hz square wave it used to be, and with
`CONFIG_ANT_DONGLE_HEARTBEAT_LED_ACTIVITY` on (the default) the gap also varies
with what is on the air. A dark LED for two seconds is the normal state.
