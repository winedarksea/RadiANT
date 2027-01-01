# The ANT serial protocol

Checked by: `scripts/gen_ant_wire.py --check`

<!-- SPDX-License-Identifier: Apache-2.0 -->

This is the host-to-dongle protocol: the bytes that cross a USB bulk endpoint,
or a UART on a part with no USB peripheral. It is implemented by
[`apps/common/ant_serial_bridge.c`](../apps/common/ant_serial_bridge.c) on the device side and
by the five tools in [`tools/`](../tools/) on the host side. Nothing here
describes the on-air link layer; that lives in `docs/ant-radio-link.md`.

Every constant below comes from
[`protocol/ant_wire.yaml`](../protocol/ant_wire.yaml) and is rendered from it
into three places at once: `radiant/include/radiant/radiant_wire.h`, `tools/ant_wire.py`, and the
generated region at the bottom of this file. Edit the YAML and re-run the
generator; nothing else.

The naming authority is the *ANT Message Protocol and Usage Rev 5.1*
(D00000652), which is free to download and requires no login. Values were
extracted from this repository, not from sdk-ant's headers — see *Provenance*.

---

## Framing

Every message, in both directions, is the same five-part frame:

```
[SYNC] [LEN] [ID] [payload: LEN bytes] [XOR]
```

- **SYNC** is `0xA4`. It is the only byte the parser resynchronises on, so a
  stream that loses framing recovers at the next `0xA4` — which means a payload
  byte that happens to be `0xA4` can start a false frame. The checksum is what
  throws that frame away again.
- **LEN** counts the payload only, and the payload almost always begins with a
  channel number. `LEN` therefore counts that channel byte. Total frame length
  is `LEN + 4`.
- **ID** is the message identifier, tabulated below.
- **XOR** is the checksum. See the next section; it is the single most
  expensive thing in this document to get wrong.

There is no escaping, no bit stuffing and no length-prefixed transport framing
underneath. On USB the frames are simply concatenated into bulk transfers and a
frame may span two of them, which is why every host-side reader here is a
reassembling state machine rather than a `read()` that expects one message.
In the host-to-device direction a split frame's pieces must follow each other
within 20 ms (see the idle-gap rule below).

**The largest legal frame is 42 bytes**, from a LEN byte at its maximum of 38.
Size every buffer from that. There are two ways to get it wrong and both are
quiet. Reasoning from the longest message a *host* sends — one info-type byte
plus 19 of encryption user data — gives 20, and a `msg_body[20]` makes
`handle_burst()` compute `size = 19`, fail its `size % 8` check, and reject
every 24-byte advanced-burst packet without a word. Reasoning from
`MESG_MAX_SIZE` gives 41, which is one short, because the LEN byte is allowed
to count a channel byte that `MESG_MAX_DATA_SIZE` does not — so a full
extended-data message writes its checksum one past the end of the buffer, from
sdk-ant's work-queue thread. `src/usb_ant_class.c:30` and
`src/usb_ant_class_next.c:55` both independently state the 42.

**What the dongle's parser does with a damaged host frame** (since 2026-11-16,
on every transport; UART and USB share `process_byte()` in
`apps/common/ant_serial_bridge.c`):

- **A LEN of 39-255 is dropped without an answer** and counted in 0xF6
  `host_desync`. The parser hunts for the next SYNC. Before, it stored the first
  38 payload bytes and dispatched a truncated frame, which was usually answered
  INVALID_MESSAGE. No legal host frame is that long. On a UART the usual cause
  is a lost LEN byte, which makes the message id the length (0x42 → 66 bytes):
  the old parser then swallowed the host's next several commands and every
  resend of them. `tools/ant_conformance.py` records this as an intentional
  divergence for `frame/malformed-oversize`.
- **A failed checksum byte of `0xA4` starts a new frame,** as a `0xA4` in the
  LEN position already did. When a short frame loses a byte, the next frame's
  SYNC arrives in the checksum position. That frame is now parsed rather than
  hunted past.
- 0xF6 `uart_rx_overruns` counts the receiver-overrun events (at least one lost
  host byte each, at most one per ISR pass) behind most such damage on a UART
  transport (archive/benchmarks/2026-11-16-ti-cmd-stall/).

**A partial host frame is abandoned after 20 ms of silence** (unreleased, on
every transport; `CONFIG_ANT_DONGLE_HOST_FRAME_GAP_MS`, default 20, range
0-1000, 0 turns it off). If the host stops part way through a frame and its
next byte arrives more than 20 ms later and is a SYNC (`0xA4`) - or a SYNC
arrives within the 4 bytes after it, while the partial frame is still open -
that SYNC starts a fresh frame: the partial one is dropped without an answer
and counted once in 0xF6 `host_desync`. The case this exists for is a host
program that dies mid-write.
Windows does not reset the device when the next program opens it, and a UART
has no reset at all, so without the rule the next program's first command
(typically `RESET_SYSTEM`) was eaten as the tail of the dead program's frame
and never answered (`tools/bench_midframe_reopen.py`). A USB bus reset or
re-configuration abandons a partial frame the same way, whatever the timing.

What this asks of a host: **send each host-to-device frame in one write**, or,
if a frame must be split across writes or transfers, keep the pieces less than
20 ms apart. Every host known to work with this dongle already sends one frame
per transfer. The dongle stamps the silence when its receive callback or
interrupt handles each chunk, so a dongle that is busy parsing, or is holding
the host off with USB NAKs while its buffer drains, never takes queued bytes or
its own refusal for host silence. A stalled dongle CPU (a flash erase) can
delay a stamp and fake a gap inside one frame; the SYNC condition is what keeps
that from cutting the frame, unless one of the next 4 continuation bytes
happens to be `0xA4`. Not covered: a host that dies mid-frame while the dongle is holding it
off with NAKs; the re-arm after the drain hides its silence. The ANT documents give no number for this. They mention a serial
error (0xAE) for a frame that arrived too slowly; this firmware sends none and
drops the partial frame silently.

## The checksum rule, worked

**The XOR covers every byte from SYNC through the last payload byte,
inclusive.**

This is the one deliberate duplication between `README.md` and `docs/` in this
project, and it is deliberate because its absence cost a week. The parser once
seeded its running XOR at `0` instead of at the SYNC byte it had just consumed.
Every checksum it computed was off by exactly `0xA4`, so every frame a real
host sent was dropped without a word and every frame the dongle sent was
rejected at the other end. Nothing else looked wrong — the device enumerated,
bound its driver, and Zwift listed it as present. It simply never executed a
single command.

The reason a test suite cannot save you here is that the host-side tools had
the *same* bug. Two implementations that both omit SYNC agree with each other
perfectly, and with nobody else. Every green test was two wrong implementations
shaking hands.

Worked, on the shortest message with a guaranteed reply — *request
capabilities*, payload `[channel 0x00, requested id 0x54]`:

```
byte:      A4    02    4D    00    54
running:   A4 -> A6 -> EB -> EB -> BF
           ^     ^     ^     ^     ^
           SYNC  LEN   ID    ch    req id
```

- `0xA4 ^ 0x02 = 0xA6`
- `0xA6 ^ 0x4D = 0xEB`
- `0xEB ^ 0x00 = 0xEB`
- `0xEB ^ 0x54 = 0xBF`

The frame on the wire is `a4 02 4d 00 54 bf`.

Omit the SYNC byte and you compute `0x02 ^ 0x4D ^ 0x00 ^ 0x54 = 0x1B` instead.
Note that `0xBF ^ 0x1B = 0xA4`: **the error is always exactly the SYNC byte**,
in every frame, in both directions. If you are debugging a dongle that answers
nothing at all, XOR the checksum you computed against the one on the wire
before you look anywhere else.

The reference implementation is `checksum()` in
[`tools/ant_wire.py`](../tools/ant_wire.py), and the same three lines appear as
`running_xor` in the bridge's `process_byte()`.

## Request and response

The protocol has three shapes of exchange, and confusing them is the second
most common way to misread a capture.

1. **Command, acknowledged.** The host sends a configuration message; the
   dongle answers with `MESG_RESPONSE_EVENT` (`0x40`) carrying
   `[channel, the command's own id, code]`. Code `0x00` is
   `RESPONSE_NO_ERROR`; anything else is a refusal.
2. **Request, answered with data.** The host sends `MESG_REQUEST` (`0x4D`) with
   `[index, wanted id]` and the dongle replies with the message that was asked
   for. A refusal comes back as a `0x40` naming `0x4D`, not the wanted id.
   For several messages the leading `index` byte is **not a channel**: it is a
   selective-data-update mask number, an encryption info type, or `0`/`1`
   selecting advanced-burst capabilities versus current configuration.
3. **Unsolicited channel event.** A `0x40` whose *middle* byte is
   `MESG_EVENT_ID` (`0x01`) rather than a message id. Byte 2 is then an event
   code, not a response code, and the two share one number space. A reader that
   does not check the middle byte will report `EVENT_TX` (`0x03`) as a reply to
   message `0x03`.

`MESG_SYSTEM_RESET` (`0x4A`) is the exception to (1): it is answered by
`MESG_STARTUP_MESG` (`0x6F`) and no `0x40` at all. It resets the ANT *stack*,
not the MCU — every host library opens a session with it and then keeps using
the same USB handle, so rebooting here makes that handle stale at the exact
point every session begins.

## Extended receive messages

By default a received broadcast is anonymous: `[channel, data[8]]` and nothing
more, so you can hear a sensor but not name it. `MESG_ANTLIB_CONFIG` (`0x6E`)
turns on up to three extra fields, appended after the payload behind a single
flag byte at offset 9.

The fields always arrive in the same order — channel id, RSSI, receive
timestamp — but **each is present only if its flag bit is set**, so an offset is
only correct relative to which of the earlier fields turned up. Reading RSSI at
a fixed offset works right up until a run is made without the channel id, and
then quietly reports the device number as a signal strength.

Two settings matter in practice:

- **`0x80`** — device id only. What `ant_scan.py` and `ant_session.py` ask for:
  enough to name a sensor, nothing else.
- **`0xE0`** — channel id **and** RSSI **and** receive timestamp. What
  `ant_verify.py` asks for, and what `radiant` must assemble. The timestamp is
  16 bits of the radio's own 32768 Hz counter, so it wraps every two seconds —
  and it is the only clock on this path that is not the host's. It reads
  0.009 ms of timing error where the host clock reads 2.6 ms, which is why the
  A/B timing gate is read against it and not against arrival times.

Sending `0x6E` with a zero configuration byte clears all of them; there is no
separate clear message on the wire.

The RSSI field is three bytes: measurement type (`0x20` = dBm), the RSSI as a
signed dBm, and the **threshold configuration value**, the proximity threshold
in force as a signed dBm (ANT Message Protocol and Usage Rev 5.1, section
7.1.1.2.3; AN16 RSSI Extended Information, section 4.3.3). With proximity
search off it is -128 (`0x80`), the documents' "off" value (AN16 section 4.3.3,
worked example `[20][DD][80]`). `radiant` sent `0x00` there until 2026-11-25,
when the owner ruled to follow the ANT documents. The only host code in this
repository that reads the byte is the bench tool `tools/ant_prox_onair.py`,
which checks it.

## Proximity search (`0x71`)

`MESG_PROX_SEARCH_CONFIG` is `[channel, threshold]` in the Message Protocol
(Rev 5.1, section 9.5.2.22), which defines no third byte. The bridge also
accepts `[channel, threshold, custom]`, as it has since build 1: hosts that
model Nordic's API send Nordic's custom threshold there. The third byte is
used only with threshold `0x80` and ignored with any other threshold; a
two-byte `0x80` arrives with custom 0 and is refused. Android's ANT service
sends five bytes, all zero after the channel
([trace](../archive/benchmarks/2026-11-11-android-host-trace/README.md)); a
Garmin USB-m accepts that, and so does the bridge, ignoring the last two.

- **threshold 0** turns it off. **1..10** are bins, **1 the closest**
  (strongest signal). A bin accepts any frame at or above its level. 11 and up
  are refused (`INVALID_PARAMETER_PROVIDED`); the protocol gives the range as
  0..10 and publishes nothing for anything else, so refusing is this stack's
  choice.
- **One-shot** (Rev 5.1 sections 6.4 and 9.5.2.22; AN12 Proximity Search,
  section 4): a successful acquisition clears the threshold, a search timeout
  keeps it, and a background-scanning channel keeps it. A host re-sends `0x71`
  before every search that needs it. Tracking never filters on it: once
  acquired, distance does not matter.
- **When it applies.** `0x71` is accepted on any assigned channel. Sent to a
  channel that is already searching, it applies to that search from the next
  frame. Sent while tracking, it is stored for the next search. That is how a
  host keeps a floor across `EVENT_RX_FAIL_GO_TO_SEARCH`: the acquisition
  cleared the last threshold, so a wildcard re-search would otherwise take the
  first device heard, at any distance.
- It does not apply to continuous scanning (Rev 5.1, section 6.4), and
  `radiant` enforces it at the ACQUIRE claim only. A frame below the threshold,
  or one with no RSSI at all, cannot acquire the channel and does not use up
  the frame for another searching channel.
- The capability bit (`advanced_options_2`, `0x10`) is set, and a non-zero
  threshold is accepted, only on a radio that reports RSSI on search frames.
  Elsewhere the threshold is refused rather than stored and never run.

The levels `radiant` uses for the bins are Nordic's published approximate
nRF51 figures (S212 SoftDevice API documentation, `PROXIMITY_THRESHOLD_1..10`).
The Message Protocol (section 6.4) publishes no table and says the bins do not
map to distances, so treat these as a radio's approximate levels, not a
calibrated range:

| Bin | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 |
|---|---|---|---|---|---|---|---|---|---|---|
| Minimum RSSI (dBm) | -44 | -48 | -52 | -56 | -60 | -64 | -68 | -72 | -76 | -80 |

Nordic's custom form is threshold `0x80` plus the custom byte, through
`radiant_ant_prox_search_set()` or the optional third byte of `0x71`. Its
encoding is unpublished, and `radiant` reads it as a positive magnitude, so 60
is -60 dBm `[inferred]`; 0 and values above 127 are refused.

## Burst

`MESG_BURST_DATA` (`0x50`) and `MESG_ADV_BURST_DATA` (`0x72`) stream a transfer
as a run of frames. Byte 0 of the payload is not a channel number:

```
bit:  7     6  5     4  3  2  1  0
      last  sequence  channel (5 bits)
```

Five bits of channel is why **32 channels is the serial protocol's natural
ceiling**, and why `radiant` is sized for 32 from the first line rather than
retrofitted later.

There is no per-packet acknowledgement on success — like a real stick, the host
learns the outcome once from `EVENT_TRANSFER_TX_COMPLETED` or `_TX_FAILED`. The
device side holds a single 24-byte block behind a semaphore released only by
`EVENT_TRANSFER_NEXT_DATA_BLOCK`, `_TX_COMPLETED` or `_TX_FAILED`. That event is
consumed internally and never reaches the wire; a stack that fails to raise it
exactly once per accepted block stalls host bursts by 1000 ms per packet.

## Capabilities

`MESG_CAPABILITIES` (`0x54`) is what a host reads to decide what it is talking
to. Two things about it are easy to get wrong and are worth stating before the
decode:

**It reports what the ANT *stack* can do, not what the bridge implements.**
Those are separate lists and nothing keeps them in step. A bit that is
advertised and unimplemented is a trap: the host reads the bit, sends the
message, gets `INVALID_MESSAGE` back, and gives up.
[`tools/ant_features.py`](../tools/ant_features.py) exists to walk every
optional bit and probe the message behind it, and it knows which mismatches are
deliberate.

**The mismatches that remain are deliberate.** High duty search and encryption
are advertised and not bridged. Clearing those bits would make this dongle
report something a real ANTUSB-m does not, and hosts read these bytes to decide
what they are talking to — reporting an ANTUSB-m's capabilities and declining
the message is closer to the device being impersonated than reporting
capabilities no ANTUSB-m has ever reported.

The reply this firmware gives on nRF52840 over USB is `080800b23200fd8d0f`; no
capture of the nRF54L15-over-UART reply is recorded. It is decoded byte by byte and bit by bit
in the generated section below — generated, so that it cannot drift away from
the constants the firmware is built with. Two of its zeros are load-bearing:
scan mode and LED are both reported **off**, which is exactly why a host that
holds `ANT_OpenRxScanMode` and `ANT_EnableLED` never sends `0x5B` or `0x68`.

## Provenance, and the clean-room boundary

This is a clean-room rebuild, and the boundary is expressed as read scope
rather than as a promise. Every constant in `protocol/ant_wire.yaml` carries a
`source` tag recording where it came from:

| Tag | Means |
|---|---|
| `bridge` | a visible use site in `apps/common/ant_serial_bridge.c`, usually with the value stated in its own prose comment |
| `stub` | [`apps/common/ant_radio_stub.c`](../apps/common/ant_radio_stub.c) — `src/ant_stub.c` before the Wave 2 rename |
| `tools` | one of the five Python tools, which hand-duplicated these values independently of the firmware |
| `readme` | `README.md`, including its decoded examples |
| `observed` | read off a real reply from real hardware |
| `rev5.1 sec ...` | the free spec, which is the naming authority |
| `inferred` | forced by arithmetic or by an adjacent value in one of the above |

sdk-ant's headers were not opened while writing the YAML. Where that leaves a
value genuinely unrecoverable, the entry is marked `verify: sdk-ant-shim` and
**no macro is emitted**. `apps/common/ant_radio_sdk_ant.c` is the one translation unit
permitted to include both `radiant_wire.h` and sdk-ant's `ant_parameters.h`; it
recovers the value, `BUILD_ASSERT`s it, and the number comes back here
afterwards. Inventing a plausible number would be worse than leaving the hole,
because a wrong dispatch id fails silently and a missing macro fails at compile
time.

## Why this file is generated, and not cross-checked

The obvious alternative is a CI test that compares `radiant/include/radiant/radiant_wire.h` against
`tools/ant_wire.py`. It is worse in four ways. It costs the same to write. It
leaves two files to hand-edit, so the duplication survives and only the
disagreement is caught. It is structurally blind to a constant that exists on
one side only, which is the commonest way the two drift.

And decisively: **it would have passed during the checksum bug.** Both sides
had `SYNC = 0xA4` and agreed perfectly. That bug was in a *rule*, not in a
constant, and no amount of constant-comparison reaches it.

What does reach rule-level drift is a third implementation that neither side
wrote. Two are available and both run in CI without hardware: golden frame
vectors in `tools/test_ant_wire.py` taken from Garmin's own `Device0.txt` (via
`ANT_SetDebugLogDirectory`), and the `.antser` captures replayed by
`tools/test_ant_golden.py`. Generation is for making one number appear in three
places without anyone typing it three times. That is all it claims, and the
claim is checked by `scripts/gen_ant_wire.py --check`.

One thing stays out of the generator on purpose:
[`tools/ant_pages.py`](../tools/ant_pages.py). Its constants are ANT+ *profile*
semantics with real reasoning attached, it is the shared contract with the
`zephyr_aerosense` project, and it already has tests. `ant_scan.py`'s
`ANT_PLUS_KEY` stays where it is too — that is a network key, not a protocol
constant.

---

<!-- BEGIN GENERATED: ant_wire (scripts/gen_ant_wire.py) -->

*Everything from here to the end marker is generated from `protocol/ant_wire.yaml`. Edit the YAML, not this section.*

## Framing constants

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_SYNC_TX` | `0xA4` | SYNC byte on every frame the host sends and on every frame this dongle sends. The only value the parser resynchronises on. | bridge |
| `RADIANT_WIRE_SYNC_RX` | `0xA5` | Alternate SYNC used by the bidirectional/asynchronous serial variants of the protocol. Never emitted or accepted by this dongle; recorded so a parser can recognise and reject it. | rev5.1 sec 7.1 + verify:sdk-ant-shim |
| `RADIANT_WIRE_MSG_OVERHEAD` | `4` | Bytes of frame around the payload: SYNC + LEN + ID + checksum. Total frame length is LEN + 4. | bridge |
| `RADIANT_WIRE_MAX_SIZE_VALUE` | `38` | Largest value the LEN byte may carry. src/usb_ant_class.c:30 states it outright - 'a size byte's worth of body at its MESG_MAX_SIZE_VALUE maximum of 38' - and both USB class files size their frame buffer from the resulting 42. An earlier draft of this file said 20, reasoning from the encryption path: one info-type byte plus ENCRYPTION_USER_DATA_SIZE fills exactly 20, and ant_features.py calls that 'the longest message the parser ever sees'. That is the longest message the *host* sends, not the ceiling. An advanced-burst data message is one channel byte plus ADV_BURST_BLOCK_MAX, so LEN reaches 25 on its own, and an extended receive message adds a flag byte plus three appended fields on top of a payload. Sizing msg_body[] from 20 makes handle_burst() see size = 19, fail its size % 8 check, and silently reject every 24-byte burst packet. | src/usb_ant_class.c:30 |
| `RADIANT_WIRE_MAX_DATA_SIZE` | `37` | MAX_SIZE_VALUE minus the leading channel/index byte that almost every message carries. | src/usb_ant_class.c:30, bridge |
| `RADIANT_WIRE_MESG_MAX_SIZE` | `41` | MAX_DATA_SIZE + MSG_OVERHEAD, and a trap: it is one byte SHORT of the largest frame that can legally arrive, because the LEN byte is allowed to reach MAX_SIZE_VALUE, which counts the channel byte that MAX_DATA_SIZE does not. A full extended-data message sized from this writes its checksum one past the end of the buffer and hands the USB layer a length one over it - from sdk-ant's work queue thread. Size buffers from MAX_FRAME_SIZE, never from this. | bridge |
| `RADIANT_WIRE_MAX_FRAME_SIZE` | `42` | MAX_SIZE_VALUE + MSG_OVERHEAD. The correct buffer size, and the 42 both USB class files independently quote. | src/usb_ant_class.c:30, src/usb_ant_class_next.c:55 |
| `RADIANT_WIRE_ANT_MAX_PAYLOAD_SIZE` | `8` | An ANT data payload: 8 bytes, on air and on the wire. Also the width of a selective-data-update mask. | stub |
| `RADIANT_WIRE_CHANNEL_NUM_SIZE` | `1` | The leading channel-number byte. Several reply sizes are written as <payload> + CHANNEL_NUM_SIZE precisely because the reply leads with an index that is not part of the data. | bridge |
| `RADIANT_WIRE_ADV_BURST_BLOCK_MAX` | `24` | Largest advanced-burst block in one serial frame. Plain burst carries 8; advanced burst carries 8, 16 or 24. | bridge |

## Messages

`dir` is `h2d` host to dongle, `d2h` dongle to host, `both`, or `marker` for an identifier that is a field inside another message rather than a frame of its own. `len` is the LEN byte, so it counts the leading channel or index byte where the message has one. `br` is whether `dispatch()` in `apps/common/ant_serial_bridge.c` implements it today.

| ID | Name | dir | len | br | Reply | Meaning | Provenance |
|---|---|---|---|---|---|---|---|
| `0x00` | `RADIANT_WIRE_MESG_INVALID_ID` | marker |  | no | - | Reserved: never a valid message id. | rev5.1 sec 9.3 + verify:sdk-ant-shim |
| `0x01` | `RADIANT_WIRE_MESG_EVENT_ID` | marker |  | yes | - | Not a frame. Byte 1 of a RESPONSE_EVENT payload is 0x01 when the message is an unsolicited channel event rather than a reply to a command; the event code is byte 2. | bridge, tools (ant_wire.MESG_EVENT_ID) |
| `0x3E` | `RADIANT_WIRE_MESG_VERSION_ID` | d2h | 20 | yes | - | Null-padded ASCII version string, MESG_VERSION_SIZE bytes. Requested with MESG_REQUEST. A stub build answers STUB0.01B00, which is deliberately not a real ANT version string. | tools |
| `0x40` | `RADIANT_WIRE_MESG_RESPONSE_EVENT_ID` | d2h | 3 | yes | - | [channel, message id or 0x01, code]. Every command gets one, and every channel event arrives as one with 0x01 in the middle byte. | bridge |
| `0x41` | `RADIANT_WIRE_MESG_UNASSIGN_CHANNEL_ID` | h2d | 1 | yes | `MESG_RESPONSE_EVENT_ID` | [channel]. Refused with CHANNEL_IN_WRONG_STATE until the channel has actually closed - a close is asynchronous. | tools |
| `0x42` | `RADIANT_WIRE_MESG_ASSIGN_CHANNEL_ID` | h2d | 3..4 | yes | `MESG_RESPONSE_EVENT_ID` | [channel, channel type, network, (extended assignment)]. The fourth byte is optional and defaults to 0x00. | bridge, tools |
| `0x43` | `RADIANT_WIRE_MESG_CHANNEL_MESG_PERIOD_ID` | both | 3 | yes | - | [channel, period lo, period hi] in 1/32768 s counts. 8070 is the ANT+ heart-rate period, 8182 the power period. | bridge, tools |
| `0x44` | `RADIANT_WIRE_MESG_CHANNEL_SEARCH_TIMEOUT_ID` | h2d | 2 | yes | `MESG_RESPONSE_EVENT_ID` | [channel, timeout] in 2.5 s increments; 0xFF means never time out. | bridge, tools |
| `0x45` | `RADIANT_WIRE_MESG_CHANNEL_RADIO_FREQ_ID` | both | 2 | yes | - | [channel, offset from 2400 MHz]. ANT+ is 57, i.e. 2457 MHz. | bridge, tools |
| `0x46` | `RADIANT_WIRE_MESG_NETWORK_KEY_ID` | h2d | 9 | yes | `MESG_RESPONSE_EVENT_ID` | [network number, key[8]]. The key travels host to dongle, which is why no build of this firmware needs a network-key secret. | bridge, tools |
| `0x47` | `RADIANT_WIRE_MESG_RADIO_TX_POWER_ID` | h2d | 2 | yes | `MESG_RESPONSE_EVENT_ID` | [filler, level]. Device-wide transmit power - what ANT_SetTransmitPower() sends, and what Zwift calls while setting up a search. Answering it with INVALID_MESSAGE stalls the search. | bridge, readme |
| `0x48` | `RADIANT_WIRE_MESG_RADIO_CW_MODE_ID` | h2d | 3 | no | - | Continuous-wave test transmit. Not bridged. | rev5.1 sec 9.5, host-api |
| `0x49` | `RADIANT_WIRE_MESG_SEARCH_WAVEFORM_ID` | h2d | 3 | yes | `MESG_RESPONSE_EVENT_ID` | [channel, waveform lo, waveform hi]. Search duty cycle. | bridge |
| `0x4A` | `RADIANT_WIRE_MESG_SYSTEM_RESET_ID` | h2d | 1 | yes | `MESG_STARTUP_MESG_ID` | Resets the ANT protocol stack, NOT the MCU. Answered with the startup message and no RESPONSE_EVENT. Rebooting here drops the device off the bus and every host session begins with this. | bridge, tools |
| `0x4B` | `RADIANT_WIRE_MESG_OPEN_CHANNEL_ID` | h2d | 1 | yes | `MESG_RESPONSE_EVENT_ID` | [channel]. | bridge, tools |
| `0x4C` | `RADIANT_WIRE_MESG_CLOSE_CHANNEL_ID` | h2d | 1 | yes | `MESG_RESPONSE_EVENT_ID` | [channel]. Asynchronous: the channel is not free until EVENT_CHANNEL_CLOSED arrives. | bridge, tools |
| `0x4D` | `RADIANT_WIRE_MESG_REQUEST_ID` | h2d | 2 | yes | - | [channel or index, requested message id]. The reply is the requested message; a refusal is a RESPONSE_EVENT naming 0x4D. For several messages the first byte is not a channel at all - it is a mask number, an encryption info type, or 0/1 for advanced burst capabilities/configuration. | bridge, tools |
| `0x4E` | `RADIANT_WIRE_MESG_BROADCAST_DATA_ID` | both | 9..20 | yes | - | [channel, data[8]] outbound. Inbound it may carry the extended fields after the payload - see ext_flags. | bridge, tools |
| `0x4F` | `RADIANT_WIRE_MESG_ACKNOWLEDGED_DATA_ID` | both | 9..20 | yes | - | [channel, data[8]]. The message a host sends to set trainer resistance; the outcome arrives later as EVENT_TRANSFER_TX_COMPLETED or EVENT_TRANSFER_TX_FAILED. | bridge, tools |
| `0x50` | `RADIANT_WIRE_MESG_BURST_DATA_ID` | both | 9 | yes | - | [seq<<5 \| channel, data[8]], bit 7 of byte 0 marks the last packet. Only bits 0-4 are the channel number, which is why 32 channels is the serial protocol's natural ceiling. No per-packet acknowledgement on success. | bridge, tools |
| `0x51` | `RADIANT_WIRE_MESG_CHANNEL_ID_ID` | both | 5 | yes | - | [channel, device number lo, device number hi, device type, transmission type]. All-zero is the wildcard that matches anything. | bridge, tools |
| `0x52` | `RADIANT_WIRE_MESG_CHANNEL_STATUS_ID` | d2h | 2 | yes | - | [channel, status]. Requested with MESG_REQUEST. | bridge, tools |
| `0x53` | `RADIANT_WIRE_MESG_RADIO_CW_INIT_ID` | h2d |  | no | - | Enter continuous-wave test mode. Not bridged. | rev5.1 sec 9.5, host-api |
| `0x54` | `RADIANT_WIRE_MESG_CAPABILITIES_ID` | d2h | 9 | yes | - | What the ANT *stack* can do - a superset of what the bridge implements. Requested with MESG_REQUEST. See the capabilities section for the byte and bit layout, and for the exact reply this firmware gives. | bridge, observed |
| `0x58` | `RADIANT_WIRE_MESG_CHANNEL_CRC_MODE_ID` | both | 2 | yes | `MESG_RESPONSE_EVENT_ID` | [filler, mode] on the way in, [channel, mode] on the way back. Dispatched at apps/common/ant_serial_bridge.c and requested in handle_request(). A Nordic extension: not in Rev 5.1, and no witness inside this repository - the id was recovered by the Wave 2 shim and is BUILD_ASSERTed in apps/common/ant_radio_sdk_ant.c. | sdk-ant-shim + verify:sdk-ant-shim |
| `0x59` | `RADIANT_WIRE_MESG_ID_LIST_ADD_ID` | h2d | 6 | yes | `MESG_RESPONSE_EVENT_ID` | [channel, device number lo, device number hi, device type, transmission type, list index]. | bridge |
| `0x5A` | `RADIANT_WIRE_MESG_ID_LIST_CONFIG_ID` | h2d | 3 | yes | `MESG_RESPONSE_EVENT_ID` | [channel, list size, include/exclude flag]. | bridge |
| `0x5B` | `RADIANT_WIRE_MESG_OPEN_RX_SCAN_MODE_ID` | h2d | 1..2 | yes | `MESG_RESPONSE_EVENT_ID` | Background scanning. Bridged as of 2026-08-10: refuses with RADIANT_WIRE_CLOSE_ALL_CHANNELS unless every channel is closed, then opens channel 0 as a background-scan slave - the same mechanism MESG_ASSIGN_CHANNEL's extended byte already reaches, one message at a time. Rev 5.1 sec 9.5.4.5 scans with channel 0 as the host assigned and configured it, so an assigned channel 0 keeps its type, network, channel ID, RF and period across the reassign (its ID list, low-priority timeout and search priority return to defaults); a master channel 0 is refused with CHANNEL_IN_WRONG_STATE. An unassigned channel 0 becomes a wildcard slave on network 0 at the default RF, as before. The optional synchronous-channel-packets-only byte is accepted and ignored; reporting everything is a superset of the restricted subset. radiant backend only - the capabilities reply advertises this on radiant and OFF elsewhere, which is why a host with the call (ANT_OpenRxScanMode) sends it only there. | bridge |
| `0x5D` | `RADIANT_WIRE_MESG_EXT_BROADCAST_DATA_ID` | d2h | 13 | no | - | Legacy extended broadcast: channel id inline instead of behind a flag byte. Superseded by MESG_ANTLIB_CONFIG's flag mechanism; this dongle never emits it. | rev5.1 sec 9.5, host-api |
| `0x5E` | `RADIANT_WIRE_MESG_EXT_ACKNOWLEDGED_DATA_ID` | both | 13 | no | - | Legacy extended acknowledged data. See MESG_EXT_BROADCAST_DATA_ID. | rev5.1 sec 9.5, host-api |
| `0x5F` | `RADIANT_WIRE_MESG_EXT_BURST_DATA_ID` | both | 13 | no | - | Legacy extended burst data. See MESG_EXT_BROADCAST_DATA_ID. | rev5.1 sec 9.5, host-api |
| `0x60` | `RADIANT_WIRE_MESG_CHANNEL_RADIO_TX_POWER_ID` | h2d | 2 | yes | `MESG_RESPONSE_EVENT_ID` | [channel, level] or [channel, level, custom]. Per-channel transmit power. Only takes on an assigned channel, so the bridge holds the requested level and reapplies it after each successful assign. The third byte is an extension of this firmware's and is read only when the level carries RADIO_TX_POWER_LVL_CUSTOM: that level names a raw radio register value and there is nowhere else on the wire to put one, so without it the custom level silently means register 0. No retail stick sends three bytes and none needs to - a two-byte message means exactly what it always did. | bridge, readme |
| `0x61` | `RADIANT_WIRE_MESG_GET_SERIAL_NUM_ID` | both |  | yes | - | The device serial number. Asked for with MESG_REQUEST and answered with this id carrying a 4-byte little-endian serial. Zwift asks for it right after its SYSTEM_RESET. A bare 0x61 frame sent as a command does nothing and is answered INVALID_MESSAGE, as the conformance transcripts pin. The serial comes from radiant_ant_serial_number_get(). A backend that has none (sdk-ant) refuses the request with INVALID_MESSAGE and does not set CAPABILITIES_SERIAL_NUMBER_ENABLED. REQUEST REPLY, a different shape from the command above: 4 bytes (RADIANT_WIRE_MESG_SERIAL_NUM_SIZE), selected by nothing - there is only one shape. One shape. The Garmin stick's reply in that capture is a40461069f52000a, i.e. LEN 4 and serial 0x00529F06 sent low byte first. | rev5.1 sec 9.5, observed captures/zwift-20261111-193805.pcap + verify:sdk-ant-shim |
| `0x63` | `RADIANT_WIRE_MESG_SET_LP_SEARCH_TIMEOUT_ID` | h2d | 2 | yes | `MESG_RESPONSE_EVENT_ID` | [channel, timeout]. Low-priority search timeout, in 2.5 s increments. | bridge |
| `0x65` | `RADIANT_WIRE_MESG_SERIAL_NUM_SET_CHANNEL_ID_ID` | h2d | 3 | no | - | Set the channel's device number from the device's own serial number. Implied by the ANT_DLL export ANT_SetSerialNumChannelId, which the archive's export table left unmapped. Not bridged. Both neighbours in the id sequence are confirmed by that same export table (0x63 ANT_SetLowPriorityChannelSearchTimeout, 0x66 ANT_RxExtMesgsEnable), which is the corroboration this value rests on. | rev5.1 sec 9.5 + verify:sdk-ant-shim |
| `0x66` | `RADIANT_WIRE_MESG_RX_EXT_MESGS_ENABLE_ID` | h2d | 2 | yes | `MESG_RESPONSE_EVENT_ID` | [filler, enable]. The older, narrower way of asking for the channel id on every received message; the bridge maps it onto lib config bit MESG_OUT_INC_DEVICE_ID. Hosts still send it instead of 0x6E, and without it every broadcast arrives anonymous. | bridge |
| `0x68` | `RADIANT_WIRE_MESG_ENABLE_LED_FLASH_ID` | h2d | 2 | no | - | Not bridged, and the LED capability bit is reported OFF - which is why a host that has ANT_EnableLED never sends it. | readme |
| `0x6D` | `RADIANT_WIRE_MESG_XTAL_ENABLE_ID` | h2d | 1 | no | - | Force the crystal oscillator on. Implied by the ANT_DLL export ANT_CrystalEnable, which Zwift resolves and the archive's export table left unmapped. Not bridged. The adjacent 0x6E is confirmed by that export table (ANT_LibConfigCustom), which is the corroboration this value rests on. | rev5.1 sec 9.5 + verify:sdk-ant-shim |
| `0x6E` | `RADIANT_WIRE_MESG_ANTLIB_CONFIG_ID` | both | 2 | yes | - | [filler, config bits]. Sets the extended output fields to exactly these bits, replacing the previous value (so 0xE0 then 0x80 leaves 0x80). Zero clears everything - there is no separate clear message on the wire. 0xE0 is channel id + RSSI + RX timestamp; 0x80 is device id only. An unknown bit is refused with no side effect. | bridge, tools |
| `0x6F` | `RADIANT_WIRE_MESG_STARTUP_MESG_ID` | d2h | 1 | yes | - | [reason]. Sent once after the stack has reset. A host that does not see this concludes the dongle is dead. | bridge, tools |
| `0x70` | `RADIANT_WIRE_MESG_AUTO_FREQ_CONFIG_ID` | h2d | 4 | yes | `MESG_RESPONSE_EVENT_ID` | [channel, freq0, freq1, freq2]. Frequency-agility hop table. | bridge |
| `0x71` | `RADIANT_WIRE_MESG_PROX_SEARCH_CONFIG_ID` | h2d | 2..5 | yes | `MESG_RESPONSE_EVENT_ID` | [channel, threshold, (custom threshold)]. Proximity search: only acquire something close by. threshold 0 is off, 1..10 are bins, 1 the closest (bin n accepts a frame at or above -44 - 4 (n - 1) dBm on radiant, Nordic's approximate nRF51 figures; the Message Protocol publishes no table); 11 and up are refused except 0x80. One-shot: an acquisition clears it, a search timeout keeps it. The Message Protocol defines two bytes; the optional third is Nordic's custom threshold, used only when threshold is 0x80 (a positive magnitude, 60 = -60 dBm, inferred) and ignored otherwise. Android's ANT service sends five bytes (observed, all zero after the channel); the last two are ignored. | bridge, rev5.1 sec 9.5.2.22 + sec 6.4 |
| `0x72` | `RADIANT_WIRE_MESG_ADV_BURST_DATA_ID` | both | 9..25 | yes | - | Same header byte as MESG_BURST_DATA, but 8, 16 or 24 data bytes. Accepting this while never bridging 0x78 gives a dongle that takes 24-byte host blocks and can never send one. | bridge, readme |
| `0x74` | `RADIANT_WIRE_MESG_EVENT_BUFFERING_CONFIG_ID` | h2d | 6 | no | - | Not bridged - sdk-ant exposes no API for it - and correspondingly NOT advertised in the capabilities reply. The one advanced-options-3 bit that is honestly zero. | tools, readme |
| `0x75` | `RADIANT_WIRE_MESG_SET_SEARCH_CH_PRIORITY_ID` | both | 2 | yes | - | [channel, priority]. | bridge, rev5.1 sec 9.5 + verify:sdk-ant-shim |
| `0x76` | `RADIANT_WIRE_MESG_SET_128BIT_NETWORK_KEY_ID` | h2d | 17 | no | - | [network number, key[16]]. Not bridged, and listed because it carries a key: the host trace, the parser-buffer wipe and the Zwift shim's log mask everything after the network number. Rev 5.1 sec 9.5.2.25 (ANT_Set128BitNetworkKey). | rev5.1 sec 9.5.2.25 |
| `0x77` | `RADIANT_WIRE_MESG_HIGH_DUTY_SEARCH_MODE_ID` | h2d | 2 | no | - | Advertised in the capabilities reply and deliberately not bridged: sdk-ant has no single-chip API for it. Clearing the bit instead would make this dongle report something no ANTUSB-m reports. | tools, readme |
| `0x78` | `RADIANT_WIRE_MESG_CONFIG_ADV_BURST_ID` | both | 9..12 | yes | - | [filler, enable, rf payload size, required modes, 0, 0, optional modes, 0, 0, (stall lo, stall hi, retry extension)]. Requesting it with index 0 returns capabilities, with index 1 the current configuration - and the reply drops the enable byte the command carried. REQUEST REPLY, a different shape from the command above: 0x00 -> 4 bytes (RADIANT_WIRE_MESG_CONFIG_ADV_BURST_REQ_CAPABILITIES_SIZE); 0x01 -> 10 bytes (RADIANT_WIRE_MESG_CONFIG_ADV_BURST_REQ_CONFIG_SIZE), selected by byte 0 of the MESG_REQUEST that asked, which the reply does not repeat. apps/common/ant_serial_bridge.c picks the reply length from byte 0 of the MESG_REQUEST - `ch ? ..._REQ_CONFIG_SIZE : ..._REQ_CAPABILITIES_SIZE` - and neither reply repeats that byte, so nothing in the reply says which of the two it is. Pairing it with the request that drew it is the only way to know, and that is a fact about this message rather than a limitation of any reader. | bridge, tools |
| `0x79` | `RADIANT_WIRE_MESG_EVENT_FILTER_CONFIG_ID` | both | 2..3 | yes | - | Command is [filler, filter lo, filter hi] (Rev 5.1 sec 9.5.2.28), the same shape as the reply. The legacy two-byte [filter lo, filter hi] form, with no filler, is still accepted because the committed conformance transcripts send it; a three-byte command is always read as the filler form. Bit N filters channel event code N+1 (codes 1..16; ANT Message Protocol and Usage Rev 5.1 sec 9.5.2.28 / 9.5.7.9 / 9.5.6.1), so 0x0001 is EVENT_RX_SEARCH_TIMEOUT, 0x0002 EVENT_RX_FAIL, 0x0004 EVENT_TX and so on up to 0x0200 EVENT_TRANSFER_TX_START. RadiANT applies it at delivery to the host, after its own accounting; 0, the default, passes everything. TRANSFER_TX_COMPLETED / TX_FAILED still release the burst buffer internally when filtered. REQUEST REPLY, a different shape from the command above: 3 bytes (RADIANT_WIRE_MESG_EVENT_FILTER_CONFIG_REQ_SIZE), selected by nothing - there is only one shape. One shape, one byte longer than the command. The `2..3` on payload_len above is the union of the two and predates this field; it is left as it stands because tools/ant_conformance.py derives its malformed-short and malformed-long cases from those bounds, so narrowing it would change the generated case set and the committed Tier 1 reference transcript would stop being reproducible. The reply side is exact here regardless, which is where the asymmetry actually shows. | bridge, tools |
| `0x7A` | `RADIANT_WIRE_MESG_SDU_CONFIG_ID` | h2d | 2 | yes | `MESG_RESPONSE_EVENT_ID` | [channel, mask config]. Binds one of the masks to a channel; INVALID_SDU_MASK (0xFF) turns selective updates back off. | bridge, tools |
| `0x7B` | `RADIANT_WIRE_MESG_SDU_SET_MASK_ID` | both | 9 | yes | - | [mask index, mask[8]]. byte 0 is a mask number, not a channel. The reply has the same shape, which is why its size is ANT_MAX_PAYLOAD_SIZE + CHANNEL_NUM_SIZE. | bridge, tools |
| `0x7C` | `RADIANT_WIRE_MESG_USER_CONFIG_PAGE_ID` | h2d | var | no | - | User NVM configuration page. No sdk-ant API; not bridged. Implied by the ANT_DLL export ANT_ConfigUserNVM, which the archive's export table left unmapped. Both neighbours are confirmed by that table (0x7B ANT_SetSelectiveDataUpdateMask, 0x7D-0x7F encryption), which is the corroboration this value rests on. | rev5.1 sec 9.5 + verify:sdk-ant-shim |
| `0x7D` | `RADIANT_WIRE_MESG_ENCRYPT_ENABLE_ID` | both | 4 | yes | - | Write [channel, mode, key number, decimation rate] - compiled out unless CONFIG_ANT_DONGLE_ENCRYPTION. The read side is always bridged: requesting it with an ENCRYPTION_INFO_GET_* index returns [info type, data...], the info type echoed at byte 0. REQUEST REPLY, a different shape from the command above: 0x00 -> 2 bytes (RADIANT_WIRE_MESG_CONFIG_ENCRYPT_REQ_CAPABILITIES_SIZE); 0x01 -> 5 bytes (RADIANT_WIRE_MESG_CONFIG_ENCRYPT_REQ_CONFIG_ID_SIZE); 0x02 -> 20 bytes (RADIANT_WIRE_MESG_CONFIG_ENCRYPT_REQ_CONFIG_USER_DATA_SIZE), selected by the info type the reply echoes at byte 0. Three reply shapes behind one id, and the reply says which it is: the ENCRYPTION_INFO_GET_* type is echoed at byte 0, so a reader with no memory of the request can still check the length exactly. An index that is not one of these three is refused with a RESPONSE_EVENT naming 0x4D rather than answered with a 0x7D - the reply-size switch has no default that could send a zero-length frame, which is what case 4d-request-encrypt-enable-3 pins. | bridge, tools |
| `0x7E` | `RADIANT_WIRE_MESG_SET_ENCRYPT_KEY_ID` | h2d | 17 | yes | `MESG_RESPONSE_EVENT_ID` | [key number, key[16]]. That the key is 128 bits is stated in prose only; no size constant names it. | bridge, tools |
| `0x7F` | `RADIANT_WIRE_MESG_SET_ENCRYPT_INFO_ID` | h2d | 2..20 | yes | `MESG_RESPONSE_EVENT_ID` | [info type, data...]. How much data depends on the type, and the length must be checked against it here - the stack reads a fixed count per type with nothing to bound it. RNG seed is refused on purpose: no size for it is documented anywhere. | bridge, tools |
| `0x81` | `RADIANT_WIRE_MESG_ACTIVE_SEARCH_SHARING_ID` | both | 2 | yes | - | [channel, cycles]. | bridge, rev5.1 sec 9.5 + verify:sdk-ant-shim |
| `0x83` | `RADIANT_WIRE_MESG_CRYPTO_KEY_NVM_OP_ID` | h2d | 3..18 | no | - | [operation, NVM key index, volatile key index] to load (operation 0x00), [operation, NVM key index, key[16]] to store (0x01). Not bridged, and listed because a store carries a key: the host trace, the parser-buffer wipe and the Zwift shim's log mask everything after the NVM key index, whatever the operation byte says. Rev 5.1 sec 9.5.2.36 (System_CryptoKeyNVMOp). | rev5.1 sec 9.5.2.36 |
| `0x89` | `RADIANT_WIRE_MESG_ECS_ENABLE_ID` | h2d | 2 | yes | `MESG_RESPONSE_EVENT_ID` | [filler, enable]. Enhanced channel spacing. A Nordic extension: not in Rev 5.1, and no witness inside this repository - the id was recovered by the Wave 2 shim and is BUILD_ASSERTed in apps/common/ant_radio_sdk_ant.c. | sdk-ant-shim + verify:sdk-ant-shim |
| `0x8C` | `RADIANT_WIRE_MESG_PENDING_TRANSMIT_CLEAR_ID` | both | 2 | yes | `MESG_RESPONSE_EVENT_ID` | [channel] to clear, [channel, pending] on request. A Nordic extension: not in Rev 5.1, and no witness inside this repository - the id was recovered by the Wave 2 shim and is BUILD_ASSERTed in apps/common/ant_radio_sdk_ant.c. Note that the *request* form of this id replies with MESG_PENDING_TRANSMIT_GET_SIZE bytes, which is a separate constant from MESG_PENDING_TRANSMIT_CLEAR's own 1-byte command payload. | sdk-ant-shim + verify:sdk-ant-shim |
| `0xAE` | `RADIANT_WIRE_MESG_SERIAL_ERROR_ID` | d2h | 1 | no | - | Serial-layer error: bad checksum, bad length, or a frame that arrived too slowly. This firmware drops malformed frames silently instead - recorded so a host-side parser can name the byte. | rev5.1 sec 7.4 + verify:sdk-ant-shim |
| **unresolved** | `RADIANT_WIRE_MESG_RSSI_SEARCH_THRESHOLD_ID` | h2d | 2 | no | - | Proximity search threshold expressed in RSSI rather than in the proximity bins MESG_PROX_SEARCH_CONFIG (0x71) uses. Implied by the ANT_DLL export ANT_RSSI_SetSearchThreshold. Believed to sit in the 0xC0 block of AP2-era extension messages, but no value in that block is corroborated by anything in this repository - the whole host-callable API in archive/host-api/ant_dll_exports.json tops out at 0x7B - so no number is recorded here. The Wave 2 shim looked and came back empty as well: sdk-ant v2.1.0's headers define no such id, so this stays unresolved rather than merely unverified. | host-api + verify:sdk-ant-shim |
| `0xC6` | `RADIANT_WIRE_MESG_SERIAL_NUM_EXT_ID` | d2h | 5 | yes | - | Requestable with MESG_REQUEST. A real Garmin stick answers it with the same 4-byte little-endian serial as MESG_GET_SERIAL_NUM followed by one 0x00 byte, and Zwift asks for it right after asking for 0x61. The name is this project's own and describes only the observed shape. It is deliberately not a vendor header name, because no header was consulted (ADR 0002), and the meaning of the fifth byte is unknown, so this firmware always sends 0x00 there. It answers only when radiant_ant_serial_number_get() does, and otherwise refuses with INVALID_MESSAGE, exactly like 0x61. It sits in the AP2-era 0xC0-0xC7 block described under radiant_messages; it is the only id in that block seen on the wire (0xC5 and 0xC7 are pinned from the public document, and neither is bridged). | observed captures/zwift-20261111-193805.pcap (request a4024d00c62d, reply a405c6069f520000ac) |
| `0xC5` | `RADIANT_WIRE_MESG_SLEEP_ID` | h2d | 1 | no | - | [filler]. Put the device into its deep-sleep state. Implied by the ANT_DLL export ANT_SleepMessage, which Zwift resolves; the id is from the public message protocol document. Not bridged: a USB dongle has no SLEEP/MSGRDY line to wake it again. | ANT Message Protocol and Usage Rev 5.1 sec 9.5.4.6 + verify:sdk-ant-shim |
| `0xC7` | `RADIANT_WIRE_MESG_SET_USB_DESCRIPTOR_STRING_ID` | h2d | 1..32 | no | - | [string number 0..3, characters...]. Rewrites a USB descriptor string (0 = VID/PID, 1 manufacturer, 2 product, 3 serial) on devices that store them. Not bridged: the descriptors here are fixed at build time. | ANT Message Protocol and Usage Rev 5.1 sec 9.5.2.37 |

## Request and response share an id

**A message id is not a message.** `MESG_REQUEST` (`0x4D`) names an id, and what comes back is a frame carrying that same id with a payload no host ever sends. For most messages the two shapes happen to coincide and one `len` describes both. For the messages below they do not, and reading the `len` column as if it covered the reply is how a perfectly conformant transcript comes to look inconsistent — `0x78` takes a 9..12-byte command and answers a request with 4 bytes; `0x7D` takes a 4-byte command and answers with 2, 5 or 20.

The `selector` column is the part worth reading twice, because it is the difference between a reply a reader can check on its own and one it can only check in context:

- `reply_byte_0` — the reply echoes the info type it is answering at byte 0, so it is self-describing.
- `request_index` — byte 0 of the `MESG_REQUEST` picked the shape and the reply does not repeat it. The shape can only be pinned by pairing the reply with the request that drew it, which is a fact about the message and not a limitation of any particular reader.
- `none` — one shape; the reply simply differs from the command.

| ID | Name | Command | Selector | Reply | Length | Size constant |
|---|---|---|---|---|---|---|
| `0x61` | `RADIANT_WIRE_MESG_GET_SERIAL_NUM_ID` |  | `none` | - | 4 | `RADIANT_WIRE_MESG_SERIAL_NUM_SIZE` |
| `0x78` | `RADIANT_WIRE_MESG_CONFIG_ADV_BURST_ID` | 9..12 | `request_index` | `0x00` | 4 | `RADIANT_WIRE_MESG_CONFIG_ADV_BURST_REQ_CAPABILITIES_SIZE` |
|  |  |  |  | `0x01` | 10 | `RADIANT_WIRE_MESG_CONFIG_ADV_BURST_REQ_CONFIG_SIZE` |
| `0x79` | `RADIANT_WIRE_MESG_EVENT_FILTER_CONFIG_ID` | 2..3 | `none` | - | 3 | `RADIANT_WIRE_MESG_EVENT_FILTER_CONFIG_REQ_SIZE` |
| `0x7D` | `RADIANT_WIRE_MESG_ENCRYPT_ENABLE_ID` | 4 | `reply_byte_0` | `0x00` | 2 | `RADIANT_WIRE_MESG_CONFIG_ENCRYPT_REQ_CAPABILITIES_SIZE` |
|  |  |  |  | `0x01` | 5 | `RADIANT_WIRE_MESG_CONFIG_ENCRYPT_REQ_CONFIG_ID_SIZE` |
|  |  |  |  | `0x02` | 20 | `RADIANT_WIRE_MESG_CONFIG_ENCRYPT_REQ_CONFIG_USER_DATA_SIZE` |

Every length above is *named*, not written: it resolves to an entry in **Reply sizes** below, which is where the bridge's own LEN byte is recorded together with the prose explaining it. One number, one place. The side effect is worth stating — those constants used to be witnessed only by the firmware that emits them, and are now checked against real bytes every time `tools/test_ant_golden.py` replays a transcript.

## Reply sizes

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_MESG_RESPONSE_EVENT_SIZE` | 3 | [channel, message id, code]. | bridge |
| `RADIANT_WIRE_MESG_STARTUP_MESG_SIZE` | 1 | [reason]. | bridge |
| `RADIANT_WIRE_MESG_CAPABILITIES_SIZE` | 9 | Nine bytes, confirmed by the observed reply 080800b23200fd8d0f. | observed |
| `RADIANT_WIRE_MESG_SERIAL_NUM_SIZE` | 4 | [serial, 4 bytes little-endian], the reply to a request for 0x61. Confirmed by a real Garmin stick's reply a40461069f52000a in captures/zwift-20261111-193805.pcap. | observed |
| `RADIANT_WIRE_MESG_SERIAL_NUM_EXT_SIZE` | 5 | [serial, 4 bytes little-endian, 0x00], the reply to a request for 0xC6. Confirmed by the same stick's a405c6069f520000ac. | observed |
| `RADIANT_WIRE_MESG_VERSION_SIZE` | 20 | Null-padded version string. apps/common/ant_radio_stub.c calls it a 20-byte payload; nothing in this repository shows the reply on the wire. | stub + verify:sdk-ant-shim |
| `RADIANT_WIRE_MESG_CHANNEL_STATUS_SIZE` | 2 | [channel, status]. | inferred + verify:sdk-ant-shim |
| `RADIANT_WIRE_MESG_CHANNEL_ID_SIZE` | 5 | [channel, number lo, number hi, device type, transmission type]. | bridge |
| `RADIANT_WIRE_MESG_CHANNEL_MESG_PERIOD_SIZE` | 3 | [channel, period lo, period hi]. | bridge |
| `RADIANT_WIRE_MESG_CHANNEL_RADIO_FREQ_SIZE` | 2 | [channel, frequency]. | bridge |
| `RADIANT_WIRE_MESG_CHANNEL_CRC_MODE_SIZE` | 2 | [channel, mode]. | inferred + verify:sdk-ant-shim |
| `RADIANT_WIRE_MESG_SET_SEARCH_CH_PRIORITY_SIZE` | 2 | [channel, priority]. | inferred + verify:sdk-ant-shim |
| `RADIANT_WIRE_MESG_PENDING_TRANSMIT_GET_SIZE` | 2 | [channel, pending]. | inferred + verify:sdk-ant-shim |
| `RADIANT_WIRE_MESG_ANTLIB_CONFIG_SIZE` | 2 | [filler, config bits]. | bridge |
| `RADIANT_WIRE_MESG_ACTIVE_SEARCH_SHARING_REQ_SIZE` | 2 | [channel, cycles]. | inferred + verify:sdk-ant-shim |
| `RADIANT_WIRE_MESG_EVENT_FILTER_CONFIG_REQ_SIZE` | 3 | [filler, filter lo, filter hi] - one byte longer than the command that set it. | bridge, tools |
| `RADIANT_WIRE_MESG_CONFIG_ADV_BURST_REQ_CONFIG_SIZE` | 10 | [size, required, 0, 0, optional, 0, 0, stall lo, stall hi, retry]. The 11-byte configuration minus the enable byte the command carried. | stub, tools |
| `RADIANT_WIRE_MESG_CONFIG_ADV_BURST_REQ_CAPABILITIES_SIZE` | 4 | The advanced-burst capabilities reply: byte 0 is a maximum packet size code, byte 1 is a supported-modes bitfield, bytes 2 and 3 are reserved and zero. Not visible in this repository - ant_features.py reads only the first two bytes and prints the rest as hex, and no captured reply is committed - so it was recovered by the Wave 2 shim and is BUILD_ASSERTed in apps/common/ant_radio_sdk_ant.c. It had to be: this one is the LEN byte on a reply the bridge composes, so no local substitute is legitimate, and while it was unresolved the capabilities form of the request declined. Used at apps/common/ant_radio_stub.c:254, where it bounds the memset; the #ifdef on this name that stood in for it there now resolves, so the fallback has been removed. OPEN (2026-12-14): Rev 5.1 sec 9.5.7.7 (p.123) lays this reply out as a message-type byte, a max-packet-length byte and 3 feature bytes - 5, not 4. A capture of a retail stick answering this request would settle it and replace the shim as the source. | sdk-ant-shim + verify:sdk-ant-shim |
| `RADIANT_WIRE_MESG_CONFIG_ENCRYPT_REQ_CAPABILITIES_SIZE` | 2 | [info type, supported mode]. | bridge |
| `RADIANT_WIRE_MESG_CONFIG_ENCRYPT_REQ_CONFIG_ID_SIZE` | 5 | [info type, crypto id[4]]. | bridge |
| `RADIANT_WIRE_MESG_CONFIG_ENCRYPT_REQ_CONFIG_USER_DATA_SIZE` | 20 | [info type, custom user data[19]]. The longest frame body the parser ever sees. | bridge, tools |

## Channel types

Byte 1 of MESG_ASSIGN_CHANNEL.

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_CHANNEL_TYPE_SLAVE` | `0x00` | Bidirectional receive. What every host opens to hear a sensor. | tools (ant_verify) |
| `RADIANT_WIRE_CHANNEL_TYPE_MASTER` | `0x10` | Bidirectional transmit. What ant_sim.py asks for to make this dongle impersonate a sensor. | tools (ant_sim) |
| `RADIANT_WIRE_CHANNEL_TYPE_SHARED_SLAVE` | `0x20` | Shared bidirectional receive (rev5.1 sec 5.6, sec 8.2). The shared address is payload byte 0 when transmission type bits 1:0 are 10, else bytes 0-1. RadiANT releases a master frame only when that address is the slave's own or 0, and answers (broadcast or held acknowledged write) only its own. The slave's own address is the first bytes of the host's last broadcast or acknowledged write; before one, only address 0 gets through. Acknowledged data for all slaves is delivered unacknowledged. A shared slave may not originate a burst (CHANNEL_IN_WRONG_STATE). | rev5.1 sec 5.2.1 + verify:sdk-ant-shim |
| `RADIANT_WIRE_CHANNEL_TYPE_SHARED_MASTER` | `0x30` | Shared bidirectional transmit. Radio behaviour is a bidirectional master's: the host writes each slave's address into the payload, and every slave's reply is heard. | rev5.1 sec 5.2.1 + verify:sdk-ant-shim |
| `RADIANT_WIRE_CHANNEL_TYPE_SLAVE_RX_ONLY` | `0x40` | Receive only - never transmits, so it cannot acknowledge. | rev5.1 sec 5.2.1 + verify:sdk-ant-shim |
| `RADIANT_WIRE_CHANNEL_TYPE_MASTER_TX_ONLY` | `0x50` | Transmit only - never opens a receive window. | rev5.1 sec 5.2.1 + verify:sdk-ant-shim |

## Extended assignment

Optional byte 3 of MESG_ASSIGN_CHANNEL. The bridge passes it straight through.

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_EXT_PARAM_ALWAYS_SEARCH` | `0x01` | Background scanning enable. | rev5.1 sec 5.2.1 + verify:sdk-ant-shim |
| `RADIANT_WIRE_EXT_PARAM_FREQUENCY_AGILITY` | `0x04` | Frequency agility enable. ANT+ profiles forbid it. | rev5.1 sec 5.2.1 + verify:sdk-ant-shim |
| `RADIANT_WIRE_EXT_PARAM_AUTO_SHARED_SLAVE` | `0x08` | Automatic shared-slave address management. | rev5.1 sec 5.2.1 + verify:sdk-ant-shim |
| `RADIANT_WIRE_EXT_PARAM_FAST_INITIATION_MODE` | `0x10` | Fast channel initiation. | readme |
| `RADIANT_WIRE_EXT_PARAM_ASYNC_TX_MODE` | `0x20` | Asynchronous transmission channel. | readme |

## Channel status

Low two bits of byte 1 of a MESG_CHANNEL_STATUS reply.

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_STATUS_UNASSIGNED_CHANNEL` | `0x00` | No channel type or network set. | stub |
| `RADIANT_WIRE_STATUS_ASSIGNED_CHANNEL` | `0x01` | Assigned but not open. Assigning again is refused with CHANNEL_IN_WRONG_STATE, which is why every host opens a session with a system reset. | rev5.1 sec 9.5.7.1 + verify:sdk-ant-shim |
| `RADIANT_WIRE_STATUS_SEARCHING_CHANNEL` | `0x02` | Open and searching. | rev5.1 sec 9.5.7.1 + verify:sdk-ant-shim |
| `RADIANT_WIRE_STATUS_TRACKING_CHANNEL` | `0x03` | Open and tracking a master. | rev5.1 sec 9.5.7.1 + verify:sdk-ant-shim |
| `RADIANT_WIRE_STATUS_CHANNEL_STATE_MASK` | `0x03` | The bits above; the rest of the byte carries network number and channel type. | rev5.1 sec 9.5.7.1 + verify:sdk-ant-shim |

## Radio transmit power levels

Byte 1 of MESG_RADIO_TX_POWER (device-wide) and byte 1 of MESG_CHANNEL_RADIO_TX_POWER (per channel). The dBm figures are the levels a retail ANT stick exposes; what a given radio actually emits is a property of the part.

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_RADIO_TX_POWER_LVL_0` | `0x00` | -20 dBm. A deliberate request to be quiet - a bike shop, or a race paddock with forty trainers in one room. | bridge |
| `RADIANT_WIRE_RADIO_TX_POWER_LVL_1` | `0x01` | -12 dBm. | bridge |
| `RADIANT_WIRE_RADIO_TX_POWER_LVL_2` | `0x02` | -4 dBm. | bridge |
| `RADIANT_WIRE_RADIO_TX_POWER_LVL_3` | `0x03` | 0 dBm. The ANT default. Honoured as a true 0 dBm when a host sends it explicitly; a host that never sets power gets the bridge's boosted default instead (CONFIG_ANT_DONGLE_TX_POWER_BOOST), not this. | bridge |
| `RADIANT_WIRE_RADIO_TX_POWER_LVL_4` | `0x04` | +4 dBm. The ceiling on the nRF51422 inside the stick being impersonated, so a host asking for it is asking for everything the hardware has - with the boost on, the bridge raises it to the part's maximum. | bridge |
| `RADIANT_WIRE_RADIO_TX_POWER_LVL_5` | `0x05` | +8 dBm. No host will ever request it by name, because no retail stick has ever had it. The radiant backend accepts it on every part and rounds it to the part's ceiling (+8 nRF52840/nRF54L15, +4 nRF52832, 0 nRF5340 net core, +5 CC26xx); sdk-ant accepts it only on the nRF52820, nRF52833 and nRF52840. | bridge |
| `RADIANT_WIRE_RADIO_TX_POWER_LVL_CUSTOM` | `0x80` | Names a raw register value rather than a level, so it is passed through untouched. | bridge |

## Library configuration bits

Byte 1 of MESG_ANTLIB_CONFIG. Each bit appends one field to every received data message; the fields arrive in bit order behind a flag byte. Sending 0x00 clears all of them - there is no separate clear message on the wire.

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_LIB_CONFIG_RADIO_CONFIG_ALWAYS` | `0x01` | Reconfigure the radio on every event rather than only on change. | rev5.1 sec 9.5.2.9 + verify:sdk-ant-shim |
| `RADIANT_WIRE_LIB_CONFIG_MESG_OUT_INC_TIME_STAMP` | `0x20` | Append the receive timestamp: 16 bits of the radio's own 32768 Hz counter, so it wraps every two seconds. The only clock on the path that is not the host's - it reads 0.009 ms of timing error where the host clock reads 2.6 ms. | tools (ant_verify) |
| `RADIANT_WIRE_LIB_CONFIG_MESG_OUT_INC_RSSI` | `0x40` | Append RSSI. The difference between a packet lost to a collision and one lost to a fade. | tools (ant_verify) |
| `RADIANT_WIRE_LIB_CONFIG_MESG_OUT_INC_DEVICE_ID` | `0x80` | Append the channel id. Without it every broadcast arrives anonymous and no sensor can be named. This is also what MESG_RX_EXT_MESGS_ENABLE maps onto. | bridge, tools |
| `RADIANT_WIRE_LIB_CONFIG_DEVICE_ID_ONLY` | `0x80` | Alias: the narrow setting ant_scan.py and ant_session.py use - identity, nothing else. | tools |
| `RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS` | `0xE0` | Channel id + RSSI + RX timestamp, all three. What ant_verify.py asks for, and what radiant must assemble: the timestamp is the figure the timing gate is read against. | tools (ant_verify) |
| `RADIANT_WIRE_LIB_CONFIG_MASK_ALL` | `0xFF` | Passed to the clear path when a host sends 0x6E with a zero config byte. | bridge + verify:sdk-ant-shim |

## Extended message flag bits

Byte 9 of a received data message - immediately after the 8-byte payload - when any lib config bit is set. The fields follow in a fixed order, but each is present only if its flag bit is set, so an offset is only correct relative to which of the earlier ones turned up. Reading RSSI at a fixed offset works right up until a run is made without the channel id, and then quietly reports the device number as a signal strength.

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_EXT_FLAG_CHANNEL_ID` | `0x80` | 4 bytes follow: device number lo, device number hi, device type (bit 7 is the pairing bit), transmission type. | tools (ant_verify, ant_scan) |
| `RADIANT_WIRE_EXT_FLAG_RSSI` | `0x40` | 3 bytes follow: measurement type, value, threshold configuration. The last is a signed dBm: the proximity threshold in force (rev5.1 sec 7.1.1.2.3, AN16 sec 4.3.3). With proximity search off it is -128 (0x80), as those documents give. | tools (ant_verify) |
| `RADIANT_WIRE_EXT_FLAG_RX_TIMESTAMP` | `0x20` | 2 bytes follow: the 32768 Hz receive timestamp, little endian. | tools (ant_verify) |

## RSSI measurement types

Byte 0 of the RSSI extended field.

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_RSSI_MEASUREMENT_TYPE_DBM` | `0x20` | The one measurement type that carries dBm. Anything else is a proprietary scale, and a number on an unknown scale is worse than no number. | tools (ant_verify) |

## Startup message reasons

The single payload byte of MESG_STARTUP_MESG. Zero is not a bit: it means a power-on reset with no other flag set.

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_STARTUP_POWER_ON_RESET` | `0x00` | Power-on. Sent unsolicited at boot by UART builds only (ant_serial_bridge_announce_boot()) for power-on, brown-out, VBUS, wake from System OFF, or a cause that could not be read (apps/common/ant_reset_cause.h). Never in answer to MESG_SYSTEM_RESET, which reports STARTUP_COMMAND_RESET. | bridge, tools (ant_probe) |
| `RADIANT_WIRE_STARTUP_HARDWARE_RESET_LINE` | `0x01` | Hardware reset line. Sent at boot by UART builds for a reset pin or debugger (CTRL-AP) reset. | bridge, tools (ant_probe) |
| `RADIANT_WIRE_STARTUP_WATCH_DOG_RESET` | `0x02` | Watchdog. Sent at boot by UART builds for a watchdog, CPU lockup or software reset - the firmware reset itself, which is how a fatal error reboots. A debugger's flash-and-reset also arrives as a software reset on nRF, so a fresh flash reports this too. | bridge, tools (ant_probe) |
| `RADIANT_WIRE_STARTUP_COMMAND_RESET` | `0x20` | Reset by MESG_SYSTEM_RESET. What this firmware reports for every reset the host asks for; the arm of dispatch() that handles MESG_SYSTEM_RESET is the only sender of this reason (the boot STARTUP above carries a hardware cause instead, and is never sent on USB builds). It sent 0x00 until 2026-08-20, which told hosts the stick had cold-booted and defeated the one thing this byte is watched for - telling an unexpected reset apart from the host's own. The basis for 0x20 is the free spec: Rev 5.1 sec 9.5.3.1 (p.93) names bit 5 COMMAND_RESET. No observed retail-stick capture of this frame exists here, and the 0x20 frame vectors are tagged hand, not observed. | rev5.1 sec 9.5.3.1, tools (ant_probe) |
| `RADIANT_WIRE_STARTUP_SYNCHRONOUS_RESET` | `0x40` | Synchronous serial reset. | tools (ant_probe) |
| `RADIANT_WIRE_STARTUP_SUSPEND_RESET` | `0x80` | Resume from suspend. | tools (ant_probe) |

## Channel event codes

Byte 2 of a RESPONSE_EVENT whose byte 1 is MESG_EVENT_ID (0x01). These arrive unsolicited; the response codes below arrive in answer to a command. They share one number space.

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_EVENT_RX_SEARCH_TIMEOUT` | `0x01` | The search window expired without finding a master. | tools (ant_session) |
| `RADIANT_WIRE_EVENT_RX_FAIL` | `0x02` | A receive slot came and went with nothing valid in it. This is the event that makes loss accounting possible: the radio reports one for every packet lost on the air and nothing at all for one lost in the host, so a run that loses more than it can account for is losing it locally. | tools (ant_session, ant_verify) |
| `RADIANT_WIRE_EVENT_TX` | `0x03` | A payload has gone on the air; load the next one. ant_sim.py paces itself on this rather than on a host timer. | tools (ant_session, ant_sim) |
| `RADIANT_WIRE_EVENT_TRANSFER_RX_FAILED` | `0x04` | An inbound burst did not complete. RadiANT raises it once per multi-packet burst that ends before its last packet was acknowledged: the peer stopped or went back to broadcasting, the acknowledgement repeats ran out, the channel closed (before EVENT_CHANNEL_CLOSED) or dropped to search. Never for acknowledged data. | tools (ant_session) |
| `RADIANT_WIRE_EVENT_TRANSFER_TX_COMPLETED` | `0x05` | Acknowledged data or a burst was acknowledged by the far end. Also releases the bridge's single burst block. | bridge, tools |
| `RADIANT_WIRE_EVENT_TRANSFER_TX_FAILED` | `0x06` | It went out and nothing acknowledged it. Also releases the burst block. | bridge, tools |
| `RADIANT_WIRE_EVENT_CHANNEL_CLOSED` | `0x07` | The channel is now free to unassign. A close is asynchronous, so unassigning before this arrives is refused. | bridge, tools |
| `RADIANT_WIRE_EVENT_RX_FAIL_GO_TO_SEARCH` | `0x08` | Enough consecutive misses that the channel has dropped back into search. | tools (ant_session) |
| `RADIANT_WIRE_EVENT_CHANNEL_COLLISION` | `0x09` | Two channels wanted the radio at the same instant, or another radio stack took the slot (a tracked window the arbiter refused). The loss is the receiver's own, not the sensor's, so it is never also reported as RX_FAIL. RadiANT also raises it on a master whose transmit slot its own scheduling skipped (expired behind another channel's operation, or cut short); that slot gets no EVENT_TX. A master transmit the arbiter denied to another radio stack stays silent. | tools (ant_session) |
| `RADIANT_WIRE_EVENT_TRANSFER_TX_START` | `0x0A` | Progress, not an outcome - keep waiting. RadiANT raises it once per outbound multi-packet burst, when packet 0 first goes on the air; not for acknowledged data, a one-packet burst or a retry. | tools (ant_session) |
| `RADIANT_WIRE_EVENT_RX_DATA_OVERFLOW` | `0x0B` | Data was blocked because the application is servicing events too slowly to keep up, distinct from EVENT_QUE_OVERFLOW (0x35): this is a host that stopped draining, that is a queue sized too small. We do not raise this today - see the sdk-ant comparison report - but the wire byte belongs in the table regardless of whether anything emits it, so a host that ever does see it decodes something other than an unknown event code. | rev5.1 sec 9.5.6 |
| `RADIANT_WIRE_EVENT_TRANSFER_NEXT_DATA_BLOCK` | `0x11` | The stack has finished with the burst block it was handed and the next may overwrite it. The bridge consumes this internally and never puts it on the wire: a real stick frames bursts itself. If radiant fails to raise it exactly once per accepted block, host bursts stall 1000 ms per packet. | bridge, rev5.1 sec 9.5.6 + verify:sdk-ant-shim |

## Response codes

Byte 2 of a RESPONSE_EVENT answering a command. Same number space as the event codes.

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_RESPONSE_NO_ERROR` | `0x00` | Accepted. A host that gets anything else for a message it needs gives up, and says nothing useful about which one. | bridge, tools |
| `RADIANT_WIRE_CHANNEL_IN_WRONG_STATE` | `0x15` | The commonest real-world refusal: assigning a channel a previous run left assigned, or unassigning one that has not finished closing. | rev5.1 sec 9.5.6 + verify:sdk-ant-shim |
| `RADIANT_WIRE_CHANNEL_NOT_OPENED` | `0x16` | Data was sent on a channel that is not open. | rev5.1 sec 9.5.6 + verify:sdk-ant-shim |
| `RADIANT_WIRE_CHANNEL_ID_NOT_SET` | `0x18` | Opened before MESG_CHANNEL_ID. | rev5.1 sec 9.5.6 + verify:sdk-ant-shim |
| `RADIANT_WIRE_CLOSE_ALL_CHANNELS` | `0x19` | Scan mode requires every other channel closed. | rev5.1 sec 9.5.6 + verify:sdk-ant-shim |
| `RADIANT_WIRE_TRANSFER_IN_PROGRESS` | `0x1F` | A transfer this host started (burst or acknowledged) is still running on this channel. The bridge answers with this when the host outruns the single burst block. | bridge, rev5.1 sec 9.5.6 + verify:sdk-ant-shim |
| `RADIANT_WIRE_TRANSFER_SEQUENCE_NUMBER_ERROR` | `0x20` | Burst packets arrived out of order. | rev5.1 sec 9.5.6 + verify:sdk-ant-shim |
| `RADIANT_WIRE_TRANSFER_IN_ERROR` | `0x21` | Burst aborted. | rev5.1 sec 9.5.6 + verify:sdk-ant-shim |
| `RADIANT_WIRE_TRANSFER_BUSY` | `0x22` | The channel is busy with another transfer. Distinct from TRANSFER_IN_PROGRESS (0x1F), which is what this bridge answers when the host outruns its single burst block. | rev5.1 sec 9.5.6 + verify:sdk-ant-shim |
| `RADIANT_WIRE_MESSAGE_SIZE_EXCEEDS_LIMIT` | `0x27` | Payload longer than the message allows. | rev5.1 sec 9.5.6 + verify:sdk-ant-shim |
| `RADIANT_WIRE_INVALID_MESSAGE` | `0x28` | The dispatcher does not implement this message, or its body was too short to run, or (0x46, 0xF1, 0xF2, 0xF3, 0xF5) not the exact length the message declares. Distinguishing 'the bridge refused it' from 'the stack refused it' is exactly this code: anything else means the message was decoded and handed on. | bridge, tools |
| `RADIANT_WIRE_INVALID_NETWORK_NUMBER` | `0x29` | Network number above the maximum the capabilities reply advertises. | rev5.1 sec 9.5.6 + verify:sdk-ant-shim |
| `RADIANT_WIRE_INVALID_LIST_ID` | `0x30` | Inclusion/exclusion list index out of range. | rev5.1 sec 9.5.6 + verify:sdk-ant-shim |
| `RADIANT_WIRE_INVALID_SCAN_TX_CHANNEL` | `0x31` | Transmit attempted on a channel other than 0 in scan mode. | rev5.1 sec 9.5.6 + verify:sdk-ant-shim |
| `RADIANT_WIRE_INVALID_PARAMETER_PROVIDED` | `0x33` | The stack decoded the message and disliked a value. Measured example: MESG_SET_ENCRYPT_KEY answers 51 when CONFIG_ANT_ENCRYPTED_CHANNELS is 0, because the valid key index range is then empty. | readme, tools |
| `RADIANT_WIRE_EVENT_SERIAL_QUE_OVERFLOW` | `0x34` | The host is sending faster than the serial layer drains. | rev5.1 sec 9.5.6 + verify:sdk-ant-shim |
| `RADIANT_WIRE_EVENT_QUE_OVERFLOW` | `0x35` | The event queue overflowed - events were dropped. | rev5.1 sec 9.5.6 + verify:sdk-ant-shim |
| `RADIANT_WIRE_RADIANT_PAIR_COMMIT_MISMATCH` | `0xF5` | NOT ANT - ours, answering MESG_RADIANT_PAIRING (0xF5) only, and numbered after it, far above every ANT response code this repository knows (the highest is 0xAE). The initiator's PEER_NONCE revealed a nonce that does not open the responder's commitment: the signature of a man in the middle that tried to choose its nonce after seeing the initiator's. Kept apart from INVALID_PARAMETER_PROVIDED, which an out-of-order sub-command gets, so a host can tell an attack from a sequencing bug. The exchange has been wiped and nothing installed; tell the user the pairing failed and do not retry silently. | Security review 2026-11-13 item 4 (docs/radiant-security.md sec 7.4) |

## Advanced burst configuration

Fields of MESG_CONFIG_ADV_BURST.

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_ADV_BURST_MODE_DISABLE` | `0x00` | Enable byte: off. The shipping default. | tools (ant_features) |
| `RADIANT_WIRE_ADV_BURST_MODE_ENABLE` | `0x01` | Enable byte: on. | tools (ant_features) |
| `RADIANT_WIRE_ADV_BURST_MODES_SIZE_8_BYTES` | `0x01` | RF payload size code: 8 bytes. The capabilities form reports this as the maximum packet size, and the core and stub backends send every packet on air at this size. ANT Message Protocol and Usage Rev 5.1: sec 9.5.7.7 p.123 defines the capability maximum as a size the device can send or receive; sec 9.5.2.27 pp.82-83 lets a device with limited buffering set a smaller maximum packet size. | inferred + verify:sdk-ant-shim |
| `RADIANT_WIRE_ADV_BURST_MODES_SIZE_16_BYTES` | `0x02` | RF payload size code: 16 bytes. Accepted by config set as a host block; the core and stub backends fragment it into 8-byte packets on air. Not advertised. | inferred + verify:sdk-ant-shim |
| `RADIANT_WIRE_ADV_BURST_MODES_SIZE_24_BYTES` | `0x03` | RF payload size code: 24 bytes. Accepted by config set as a host block (ant_features.py configures it); the core and stub backends fragment it into 8-byte packets on air. Not advertised. | stub, tools |
| `RADIANT_WIRE_ADV_BURST_MODES_FREQ_HOP` | `0x01` | Optional-modes bit: frequency hopping. | stub, tools |

## Selective data update

Values of the mask-config byte of MESG_SDU_CONFIG.

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_INVALID_SDU_MASK` | `0xFF` | Detaches a channel from every mask - the way to turn selective updates back off. | stub, tools |
| `RADIANT_WIRE_SDU_MASK_ACK_CONFIG_BIT` | `0x80` | Set alongside a mask number to apply the mask to acknowledged data as well as broadcast. The radio backend masks it off before range-checking the mask number. Rev 5.1 sec 9.5.2.29 (p.84) defines bit 7 of the selected-data byte as "filter broadcast and acknowledged messages"; the optional sdk-ant backend also BUILD_ASSERTs it in apps/common/ant_radio_sdk_ant.c. Note that it shares its value with INVALID_SDU_MASK's top bit, which is why the mask number must be range-checked after the bit is cleared and not before. Used at apps/common/ant_radio_stub.c:587; the local placeholder that stood in for it there guessed the value correctly and has been retired. | rev5.1 sec 9.5.2.29 + verify:sdk-ant-shim |

## Encryption

Info types and modes for MESG_ENCRYPT_ENABLE / MESG_SET_ENCRYPT_INFO. The set and get info types do not line up: set 0 is the crypto id and get 0 is the supported mode, so a round trip writes with one number and reads with the next. That is not a bug in the tools.

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_ENCRYPTION_DISABLED_MODE` | `0x00` | Channel encryption off. | tools (ant_features) |
| `RADIANT_WIRE_ENCRYPTION_INFO_SET_CRYPTO_ID` | `0x00` | Write: 4-byte crypto id. | tools (ant_features) |
| `RADIANT_WIRE_ENCRYPTION_INFO_SET_CUSTOM_USER_DATA` | `0x01` | Write: 19 bytes of custom user data. | tools (ant_features) |
| `RADIANT_WIRE_ENCRYPTION_INFO_SET_RNG_SEED` | `0x02` | Write: RNG seed. Deliberately refused by this bridge - sdk-ant calls it platform specific and defines no size for it anywhere, and the stack does not take its randomness from the host in any case. Refusing beats guessing a length. | bridge, tools |
| `RADIANT_WIRE_ENCRYPTION_INFO_GET_SUPPORTED_MODE` | `0x00` | Read: the supported encryption mode. | tools (ant_features) |
| `RADIANT_WIRE_ENCRYPTION_INFO_GET_CRYPTO_ID` | `0x01` | Read: the 4-byte crypto id. | tools (ant_features) |
| `RADIANT_WIRE_ENCRYPTION_INFO_GET_CUSTOM_USER_DATA` | `0x02` | Read: the 19 bytes of custom user data. | tools (ant_features) |
| `RADIANT_WIRE_ENCRYPTION_USER_DATA_SIZE` | `19` | Bytes of custom user data. One info-type byte plus these fills MAX_SIZE_VALUE exactly. | stub, tools |
| `RADIANT_WIRE_ENCRYPTION_KEY_SIZE` | `16` | 128-bit key. No sdk-ant constant names this; it is stated only in the prose of ant_crypto_key_set(), which takes a bare pointer. | bridge, stub |
| `RADIANT_WIRE_MAX_SUPPORTED_ENCRYPTION_MODE` | `0x02` | The value a backend answers an ENCRYPTION_INFO_GET_SUPPORTED_MODE request with, and the upper bound it range-checks a channel-enable against. It is the highest of the encryption modes above - user-data request - rather than an independent number. Not visible in this repository, so it was recovered by the Wave 2 shim and is BUILD_ASSERTed in apps/common/ant_radio_sdk_ant.c. Used at apps/common/ant_radio_stub.c:278 and :541; the local placeholder that stood in for it there guessed 1 and was wrong, which is why a stub build's answer to ENCRYPTION_INFO_GET_SUPPORTED_MODE changed when it retired. | sdk-ant-shim + verify:sdk-ant-shim |

## Burst header byte

Byte 0 of MESG_BURST_DATA / MESG_ADV_BURST_DATA / the legacy MESG_EXT_BURST_DATA. Not a channel number on its own: it is three fields packed into one byte, and the five-bit channel field is the ONLY place in the serial protocol where a channel number is squeezed below eight bits. Every other channel byte on the wire - including byte 0 of a RESPONSE_EVENT, which echoes whatever the command carried - is a plain uint8. Applying the five-bit ceiling to those is a category error: case frame/sync-in-payload deliberately sends channel 0xA4 in an antlib-config command so that a SYNC byte lands inside the payload, and the dongle correctly echoes 0xA4 back in a 0x40.

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_BURST_HEADER_CHANNEL_MASK` | `0x1F` | Channel number. Five bits - which is why 32 channels is the serial protocol's natural ceiling, and why radiant is sized for 32 from the first line. Because the field is five bits wide, a header on the wire cannot express a channel above 31 at all; what a burst header CAN address that the device does not have is a channel above the count in byte 0 of the capabilities reply, and that is the bound worth checking on a transcript. | bridge |
| `RADIANT_WIRE_BURST_HEADER_SEQ_SHIFT` | `5` | Sequence number occupies bits 5-6. | bridge |
| `RADIANT_WIRE_BURST_HEADER_SEQ_MASK` | `0x03` | Sequence number after shifting: 0-3, wrapping. | bridge |
| `RADIANT_WIRE_BURST_HEADER_LAST` | `0x80` | Bit 7: this is the last packet of the transfer. | bridge, tools |

## RadiANT pairing sub-commands

Byte [1] of MESG_RADIANT_PAIRING (0xF5). NOT ANT protocol - ours. Sub-commands rather than seven message ids because they are one conversation with an order: enter, supply a scalar, exchange keys, commit to and reveal nonces, leave. Separate ids would let a host skip a step and get a state error it could not localise; here an out-of-order sub-command is refused with RADIANT_WIRE_INVALID_PARAMETER_PROVIDED and changes nothing. The reply echoes the sub-command in the same byte, because a public key, a commitment and a fingerprint are all 'some bytes after a channel byte' otherwise. Host sequence, A = initiator, B = responder, each host driving its own end and carrying the values in brackets over the air: both ENTER, SCALAR (-> own key), [keys cross], EXCHANGE. Then B: NONCE(role 1, Nb) -> Cb, [Cb to A]. A: NONCE(role 0, Na), PEER_COMMIT(Cb), and only then [Na to B]. B: PEER_NONCE(Na) -> fp, and only then [Nb to A]. A: PEER_NONCE(Nb) -> fp, or a refusal if Nb does not open Cb, which wipes A's exchange. Both humans compare the two fps. A must not send Na before PEER_COMMIT has been answered, and B must not send Nb before its PEER_NONCE: the two waits are the protocol (docs/radiant-security.md sec 7.4). An abort or timeout at one end while the other shows digits is a failed pairing: remove the installed key (close the channel; after EVENT_CHANNEL_CLOSED send MESG_UNASSIGN_CHANNEL and check it answered NO_ERROR) and start again. Argument lengths are exact; ENTER's timeout byte is optional.

| Constant | Value | Meaning | Provenance |
|---|---|---|---|
| `RADIANT_WIRE_RADIANT_PAIR_LEAVE` | `0x00` | Leave pairing mode and wipe the exchange state, including any scalar the host supplied. Does not remove a key PEER_NONCE installed; close the channel and unassign it for that. | K4 (docs/radiant-security.md sec 7.4 and 8) |
| `RADIANT_WIRE_RADIANT_PAIR_ENTER` | `0x01` | Enter pairing mode, timeout in seconds at [2]. Zero means the 60 s default and NEVER 'forever': a node in pairing mode accepts a key from whoever asks, so one forgotten command must not leave it open indefinitely. | K4 (docs/radiant-security.md sec 7.4 and 8) |
| `RADIANT_WIRE_RADIANT_PAIR_SCALAR` | `0x02` | Supply the host's 32-byte X25519 private scalar at [2..33]. The reply carries the local public key from [2]. The scalar comes from the host because no dongle image turns on a radiant_sec_rng() backend (CONFIG_RADIANT_SEC_RNG_PSA or _ENTROPY, which node builds use for ADR 0020); the honest consequence is that a host-less node cannot pair this way. | K4 (docs/radiant-security.md sec 7.4 and 8) |
| `RADIANT_WIRE_RADIANT_PAIR_EXCHANGE` | `0x03` | The Diffie-Hellman half, against the peer's 32-byte public key at [2..33]. The reply is [channel, 0x03] and nothing else: no key is installed and no fingerprint exists until the nonces have crossed (0x04-0x06). Spends the scalar, so a retry is refused. A small-order peer key is refused with the scalar left usable: the result becomes a root key, so accepting one would let anyone able to inject a packet fix the group key to a value they already know. | K4 (docs/radiant-security.md sec 7.4 and 8) |
| `RADIANT_WIRE_RADIANT_PAIR_NONCE` | `0x04` | Supply this end's role at [2] (0 initiator A, 1 responder B) and its 16-byte nonce at [3..18], from the host's CSPRNG like the scalar; all zeros is refused. After EXCHANGE, once, and only on a channel with a device number (else CHANNEL_IN_WRONG_STATE). A responder's reply carries its commitment Cb = CMAC_Nb(PKb \|\| PKa \|\| 0x00) at [2..17], which the host sends to A; an initiator's reply is [channel, 0x04]. | Security review 2026-11-13 item 4 (docs/radiant-security.md sec 7.4) |
| `RADIANT_WIRE_RADIANT_PAIR_PEER_COMMIT` | `0x05` | Initiator only: the responder's 16-byte commitment Cb at [2..17], after NONCE. A's host reveals Na over the air only after this has been answered. | Security review 2026-11-13 item 4 (docs/radiant-security.md sec 7.4) |
| `RADIANT_WIRE_RADIANT_PAIR_PEER_NONCE` | `0x06` | The peer's 16-byte nonce at [2..17]. On the initiator it must open the commitment from PEER_COMMIT; if it does not, the exchange is wiped and the reply is RADIANT_WIRE_RADIANT_PAIR_COMMIT_MISMATCH (0xF5), distinct from the INVALID_PARAMETER_PROVIDED an out-of-order call gets. An all-zero nonce is refused. Then the root key is derived from the DH result, both public keys and both nonces, and installed, and the reply carries the six-digit comparison fingerprint (CMAC_Na(PKa \|\| PKb \|\| Nb) mod 2^32 mod 10^6) as a u24 LE from [2]. The key is LIVE from this answer, before the humans compare; on a mismatch, an abort or a timeout at either end, the host removes it: close the channel, and after EVENT_CHANNEL_CLOSED send MESG_UNASSIGN_CHANNEL (0x41) and check it answered NO_ERROR - an unassign sent before the close completes is refused and the key stays live. LEAVE wipes the exchange but not the installed key. A responder's host reveals Nb only after this answers; the node cannot enforce that. | Security review 2026-11-13 item 4 (docs/radiant-security.md sec 7.4) |

## Capabilities reply, decoded

`MESG_CAPABILITIES` (`0x54`) carries 9 bytes. This firmware on nRF52840 over USB. No capture of the nRF54L15 over UART reply is recorded.

```
A4 09 54 08 08 00 B2 32 00 FD 8D 0F 06
^  ^  ^                             ^
|  |  |                             `- XOR checksum, SYNC included
|  |  `- MESG_CAPABILITIES_ID
|  `- LEN = 9
`- SYNC
```

| Byte | Value | Field | Meaning |
|---|---|---|---|
| 0 | `0x08` | `max_channels` | Simultaneous ANT channels the stack has allocated. |
| 1 | `0x08` | `max_networks` | Network keys the stack can hold. |
| 2 | `0x00` | `standard_options` | Negative capabilities: a set bit means the feature is ABSENT. |
| 3 | `0xB2` | `advanced_options` | Positive capabilities from here on: a set bit means present. |
| 4 | `0x32` | `advanced_options_2` | - |
| 5 | `0x00` | `max_sensrcore_channels` | SensRcore scripting channels. Zero everywhere here. |
| 6 | `0xFD` | `advanced_options_3` | The tech-bulletin features. This is the byte ant_features.py walks. |
| 7 | `0x8D` | `advanced_options_4` | Observed as 0x8D on this firmware. The bit names are not recoverable from this repository - K1 left them blank rather than guess - so they were recovered by the Wave 2 shim and are BUILD_ASSERTed in apps/common/ant_radio_sdk_ant.c. Seven of the eight are named below; bit 0x80 is set in the observed reply and has no name in the source the shim could check, so it is left unnamed for the same reason the whole byte used to be. |
| 8 | `0x0F` | `advanced_options_5` | Observed as 0x0F. Three of the four set bits are named below, recovered the same way as byte 7; bit 0x08 is set in the observed reply and has no name in the source the shim could check. |

Bit by bit, for every byte that is a bitfield:

**Byte 0, `max_channels` = `0x08` (`0b00001000`)**

Not a bitfield: the value is 8.

**Byte 1, `max_networks` = `0x08` (`0b00001000`)**

Not a bitfield: the value is 8.

**Byte 2, `standard_options` = `0x00` (`0b00000000`)**

| Bit | Mask | Name | Set? | Meaning |
|---|---|---|---|---|
| 0 | `0x01` | `RADIANT_WIRE_CAPABILITIES_NO_RECEIVE_CHANNELS` | no | Cannot receive. |
| 1 | `0x02` | `RADIANT_WIRE_CAPABILITIES_NO_TRANSMIT_CHANNELS` | no | Cannot transmit. |
| 2 | `0x04` | `RADIANT_WIRE_CAPABILITIES_NO_RECEIVE_MESSAGES` | no | No receive messages. |
| 3 | `0x08` | `RADIANT_WIRE_CAPABILITIES_NO_TRANSMIT_MESSAGES` | no | No transmit messages. |
| 4 | `0x10` | `RADIANT_WIRE_CAPABILITIES_NO_ACKD_MESSAGES` | no | No acknowledged data. |
| 5 | `0x20` | `RADIANT_WIRE_CAPABILITIES_NO_BURST_MESSAGES` | no | No burst. |

**Byte 3, `advanced_options` = `0xB2` (`0b10110010`)**

| Bit | Mask | Name | Set? | Meaning |
|---|---|---|---|---|
| 1 | `0x02` | `RADIANT_WIRE_CAPABILITIES_NETWORK_ENABLED` | **yes** | MESG_NETWORK_KEY is supported. |
| 3 | `0x08` | `RADIANT_WIRE_CAPABILITIES_SERIAL_NUMBER_ENABLED` | no | The device has a readable serial number. |
| 4 | `0x10` | `RADIANT_WIRE_CAPABILITIES_PER_CHANNEL_TX_POWER_ENABLED` | **yes** | MESG_CHANNEL_RADIO_TX_POWER (0x60) is supported. |
| 5 | `0x20` | `RADIANT_WIRE_CAPABILITIES_LOW_PRIORITY_SEARCH_ENABLED` | **yes** | MESG_SET_LP_SEARCH_TIMEOUT is supported. |
| 6 | `0x40` | `RADIANT_WIRE_CAPABILITIES_SCRIPT_ENABLED` | no | SensRcore scripting. |
| 7 | `0x80` | `RADIANT_WIRE_CAPABILITIES_SEARCH_LIST_ENABLED` | **yes** | Inclusion/exclusion lists (0x59, 0x5A). |

**Byte 4, `advanced_options_2` = `0x32` (`0b00110010`)**

| Bit | Mask | Name | Set? | Meaning |
|---|---|---|---|---|
| 0 | `0x01` | `RADIANT_WIRE_CAPABILITIES_LED_ENABLED` | no | MESG_ENABLE_LED_FLASH. Reported OFF here, which is why a host that has ANT_EnableLED never sends 0x68. |
| 1 | `0x02` | `RADIANT_WIRE_CAPABILITIES_EXT_MESSAGE_ENABLED` | **yes** | Extended output fields - the whole lib config mechanism. |
| 2 | `0x04` | `RADIANT_WIRE_CAPABILITIES_SCAN_MODE_ENABLED` | no | MESG_OPEN_RX_SCAN_MODE. Reported OFF in this generated reply, which is why a host that has ANT_OpenRxScanMode never sends 0x5B on this build. radiant reports the bit on instead, and as of 2026-08-10 0x5B is bridged there to match - see the 0x5B message row and docs/backends.md. |
| 4 | `0x10` | `RADIANT_WIRE_CAPABILITIES_PROX_SEARCH_ENABLED` | **yes** | MESG_PROX_SEARCH_CONFIG. radiant sets it where the radio reports RSSI, which is where the threshold is enforced. |
| 5 | `0x20` | `RADIANT_WIRE_CAPABILITIES_EXT_ASSIGN_ENABLED` | **yes** | The optional fourth byte of MESG_ASSIGN_CHANNEL. |
| 6 | `0x40` | `RADIANT_WIRE_CAPABILITIES_FS_ANTFS_ENABLED` | no | ANT-FS file system. |
| 7 | `0x80` | `RADIANT_WIRE_CAPABILITIES_FIT1_ENABLED` | no | FIT1 support. |

**Byte 5, `max_sensrcore_channels` = `0x00` (`0b00000000`)**

Not a bitfield: the value is 0.

**Byte 6, `advanced_options_3` = `0xFD` (`0b11111101`)**

| Bit | Mask | Name | Set? | Meaning |
|---|---|---|---|---|
| 0 | `0x01` | `RADIANT_WIRE_CAPABILITIES_ADVANCED_BURST_ENABLED` | **yes** | MESG_CONFIG_ADV_BURST (0x78). The capabilities form of 0x78 reports 8 bytes as the maximum packet size. On the core and stub backends, packets on air are 8 bytes; host blocks (16/24) are accepted and fragmented. sdk-ant passes the SoftDevice's reply through. ANT Message Protocol and Usage Rev 5.1: sec 9.5.7.7 p.123, sec 9.5.2.27 pp.82-83. |
| 1 | `0x02` | `RADIANT_WIRE_CAPABILITIES_EVENT_BUFFERING_ENABLED` | no | MESG_EVENT_BUFFERING_CONFIG (0x74). The one bit this firmware honestly reports as zero, because sdk-ant has no API for it. |
| 2 | `0x04` | `RADIANT_WIRE_CAPABILITIES_EVENT_FILTERING_ENABLED` | **yes** | MESG_EVENT_FILTER_CONFIG (0x79). RadiANT honours it. |
| 3 | `0x08` | `RADIANT_WIRE_CAPABILITIES_HIGH_DUTY_SEARCH_ENABLED` | **yes** | MESG_HIGH_DUTY_SEARCH_MODE (0x77). Advertised and not bridged, on purpose - see the README. |
| 4 | `0x10` | `RADIANT_WIRE_CAPABILITIES_SEARCH_SHARING_ENABLED` | **yes** | MESG_ACTIVE_SEARCH_SHARING (0x81). The sdk-ant reference sets it; RadiANT reports 0 (the command is accepted and stored, nothing acts on it). |
| 5 | `0x20` | `RADIANT_WIRE_CAPABILITIES_RADIO_COEX_CONFIG_ENABLED` | **yes** | Radio coexistence configuration. No host API reaches it. |
| 6 | `0x40` | `RADIANT_WIRE_CAPABILITIES_SELECTIVE_DATA_UPDATE_ENABLED` | **yes** | MESG_SDU_CONFIG / MESG_SDU_SET_MASK (0x7A, 0x7B). The sdk-ant reference sets it; RadiANT reports 0 (accepted and stored, never applied). |
| 7 | `0x80` | `RADIANT_WIRE_CAPABILITIES_ENCRYPTED_CHANNEL_ENABLED` | **yes** | Single-channel encryption (0x7D-0x7F). Advertised whether or not the write side was compiled in: the bit describes what the radio layer can do, not what the bridge chose to expose. The sdk-ant reference sets it; RadiANT reports 0, because it declines AES-CTR (enable is refused). |

**Byte 7, `advanced_options_4` = `0x8D` (`0b10001101`)**

| Bit | Mask | Name | Set? | Meaning |
|---|---|---|---|---|
| 0 | `0x01` | `RADIANT_WIRE_CAPABILITIES_RFACTIVE_NOTIFICATION_ENABLED` | **yes** | RF-active notification: an event when the time to the next synchronous RF activity exceeds a configured threshold. Set in the observed reply. |
| 1 | `0x02` | `RADIANT_WIRE_CAPABILITIES_DATA_FILTERING_ENABLED` | no | Data filtering. Clear in the observed reply. |
| 2 | `0x04` | `RADIANT_WIRE_CAPABILITIES_SEARCH_UPLINK_ENABLED` | **yes** | Search uplink. Set in the observed reply. |
| 3 | `0x08` | `RADIANT_WIRE_CAPABILITIES_GROUP_TRANSMITTER_INITIATION_ENABLED` | **yes** | Group transmitter initiation - the master-side meaning of the channel search timeout. Set in the observed reply. |
| 4 | `0x10` | `RADIANT_WIRE_CAPABILITIES_TIME_BASE_ENABLED` | no | Extended time base: a 4-byte RTC timestamp instead of the 2-byte ANT one. Clear in the observed reply. |
| 5 | `0x20` | `RADIANT_WIRE_CAPABILITIES_TIME_SYNC_ENABLED` | no | Time sync. Clear in the observed reply. |
| 6 | `0x40` | `RADIANT_WIRE_CAPABILITIES_PA_LNA_SUPPORT_ENABLED` | no | External PA/LNA GPIO control during radio events. Clear in the observed reply. |
| - | `0x80` | *(unnamed)* | **yes** | Set in the observed reply and not named by any constant in this file. |

**Byte 8, `advanced_options_5` = `0x0F` (`0b00001111`)**

| Bit | Mask | Name | Set? | Meaning |
|---|---|---|---|---|
| 0 | `0x01` | `RADIANT_WIRE_CAPABILITIES_CHANNEL_START_OFFSET_ENABLED` | **yes** | Channel start offset - the second parameter of radiant_ant_channel_open_with_offset(). Set in the observed reply, which is the capability behind the offset form existing at all. |
| 1 | `0x02` | `RADIANT_WIRE_CAPABILITIES_SEARCHING_CHANNEL_UPLINK_ENABLED` | **yes** | Background searching channel uplink. Set in the observed reply. |
| 2 | `0x04` | `RADIANT_WIRE_CAPABILITIES_ID_MATCH_FIX_ON_SHARED_CHANNEL_RXBURST` | **yes** | ID-match fix for a shared-channel RX burst transfer. Set in the observed reply. |
| - | `0x08` | *(unnamed)* | **yes** | Set in the observed reply and not named by any constant in this file. |

## RadiANT extension messages

**These are ours, not Garmin's.** They are not in Rev 5.1, no ANT device answers them and no ANT host sends them. They are recorded before anything implements them so the id space is reserved rather than argued about later, and they are kept in their own table so that "an ANT message" and "a RadiANT message" cannot be confused. `tools/ant_wire.py` exposes them as `RADIANT_MESSAGES`, deliberately not in `MESSAGES`. Semantics belong to `docs/radiant-security.md`; only the numbering is decided here.

**These ids were first proposed at `0xE0`–`0xE4` and moved.** sdk-ant defines `MESG_EXT_ID_0` … `MESG_EXT_ID_4` as exactly `0xE0`–`0xE4` — an extended-message-id block selected by `MSG_EXT_ID_MASK` (`0xE0`) and reserved for ANT response and request messages that use extended message ids. Do not re-propose that range.

**Lib config `0xE0` (`RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS` — channel id + RSSI + RX timestamp) is a third, unrelated namespace, and it has not moved.** One is the ID field of a frame; the other is a payload byte of message `0x6E`. Nothing relates them, and nothing ever did — the byte they used to share was a coincidence, not a connection.

| ID | Name | dir | len | Meaning |
|---|---|---|---|---|
| `0xF1` | `RADIANT_WIRE_MESG_RADIANT_SEC_CONFIG_ID` | h2d | 5 | Configure the two payload transforms on one channel. [0] channel; [1] switch bitmask - bit 0 X_CONF, bit 1 X_AUTH, bit 2 drop an unverified window instead of delivering it (default 0, deliver), bit 3 encrypt the descriptor set (REFUSED in v1 with RADIANT_WIRE_INVALID_PARAMETER_PROVIDED - the descriptor has no counter and therefore no nonce), bit 4 send one MESG_RADIANT_SEC_VERDICT (0xF8) per judged window (valid only with bit 1, X_AUTH; refused with RADIANT_WIRE_INVALID_PARAMETER_PROVIDED otherwise), bits 7..5 reserved must be 0; [2] MAC window W, the literal 2, 4 or 8 (W=1 is reserved for the reliable-command page); [3] secured page range low and [4] high, both bounded to 0x01..0x1F so the descriptor and the ANT+ common pages stay in the clear mechanically rather than by memory. The two switches are independent, not a ladder: X_AUTH alone is the most useful setting in the table. On a MASTER, a tuple different from the installed one is REFUSED with RADIANT_WIRE_CHANNEL_IN_WRONG_STATE, changing nothing, while host acknowledged data or a burst is in flight or the master is answering a slave's burst; the host retries once it completes, as for 0xF2. An accepted change takes back the slot and acknowledgement payload already built, so the new policy is the one on the air when this answers, at the cost of at most one silent slot. An identical tuple, and any tuple to a slave, is never refused. An identical tuple (a retry) changes nothing: windows in flight, the replay floor and the sender's tag in progress are kept. A change discards the windows in flight and restarts the sender's tag but keeps the replay floor (docs/radiant-security.md sec 3.2, 3.5 and 7.6). |
| `0xF2` | `RADIANT_WIRE_MESG_RADIANT_SET_KEY_ID` | h2d | 18 | Install the one 16-byte root key for a channel. [0] channel; [1] key length in bits, 128 and nothing else in v1; [2..17] the key. Everything else - K_enc, K_auth, K_id, K_cmd - is derived from it, so a pairing moves exactly sixteen bytes. WRITE ONLY: there is no read arm anywhere, and MESG_REQUEST for 0xF2 answers RADIANT_WIRE_INVALID_MESSAGE rather than a key. NOT checked against other channels: the host gives each live channel a distinct root or base device number, or two channels given one epoch by 0xF3 share a keystream (docs/radiant-security.md sec 3.5). On a MASTER, REFUSED with RADIANT_WIRE_CHANNEL_IN_WRONG_STATE while host acknowledged data or a burst is in flight. A different root (a real rekey) on a keyed, secured master takes back the slot and acknowledgement payload built under the old key before this answers, as a changed 0xF1 does; the channel is then pending until 0xF3. The root already installed (a retry) changes nothing. A failed import changes nothing either: the new root is imported before the old one is destroyed. Once keyed, a MASTER refuses a 0x51 that changes its device number (CHANNEL_IN_WRONG_STATE; unassign to re-number), since the number is bound into the keys and the nonce. On TI the take-back's RF_flushCmd is asynchronous, so a frame already on the air may complete. |
| `0xF3` | `RADIANT_WIRE_MESG_RADIANT_EPOCH_ID` | h2d | 14 | Set the epoch and its time anchor. [0] channel; [1] flags, bit 0 = the epoch is coarse real time (minutes since the RadiANT date) rather than a bare ordinal; [2..5] epoch (u32 LE); [6..13] microseconds into that epoch (u64 LE), which is the phase a receiver derives the slot counter from rather than from arrival history; it may exceed the dongle's uptime (the anchor then lies before its boot). REFUSES an epoch less than or equal to the current one, refuses epochs near 0xFFFFFFFF so a counter wrap always has headroom, and refuses a phase of more than INT32_MAX channel periods or whose whole wraps would pass that headroom, changing nothing. REFUSED with RADIANT_WIRE_CHANNEL_IN_WRONG_STATE until the host has set the channel period with 0x43 on this assignment (the assign default does not count); once an epoch is set, a 0x43 that changes the period is refused the same way, until a different root or an unassign. No transform enables until this has been set after a reset: a reboot that restarts the counter under an unchanged epoch is a two-time pad for X_CONF and a full session replay against X_AUTH. WRITE ONLY: MESG_REQUEST for 0xF3 answers RADIANT_WIRE_INVALID_MESSAGE. The epoch, the expected slot index and the armed state read back through 0xF4; the exact phase and the real-time flag are not retained, so nothing could echo them. |
| `0xF4` | `RADIANT_WIRE_MESG_RADIANT_SEC_STATUS_ID` | d2h | 31 | Per-channel security state, requested with MESG_REQUEST (0x4D). [0] channel; [1] structure version, 1; [2] switches currently active, as in 0xF1; [3] W; [4] page range low; [5] high; [6..9] epoch (u32 LE); [10..11] the expected slot index, low 16 bits (u16 LE); [12..13] windows verified; [14..15] windows unverified; [16..17] non-broadcast frames dropped for carrying a secured-range page; [18..19] frames dropped as replay or time-inconsistent; [20..21] windows dropped by the deliver policy, plus secured-range pages dropped while the channel is pending (bit 0 of [30] set, bit 1 clear); [22] epoch advances since the key was installed (u8, saturating); [23] the most recent verdict - 0 clear, 1 verified, 2 unverified; [24..25] enrolments, the pairings on this channel that took (the 0xF5 host exchange and the over-air enrolment window alike; attempts that were refused are not counted); [26..27] secured-range broadcasts a master channel heard and refused (a legitimate slave never sends one on a secured channel, so each is a forgery or the master's own window reflected back; docs/radiant-security.md sec 7.6); [28..29] 0xF8 window-verdict events the firmware's event queue refused (ring refusals only: a 0xF8 the USB bridge drops on backlog, and a window discarded before its verdict, show only as 0xF8 seq gaps); [30] state flags - bit 0 keyed (a root and X_CONF or X_AUTH on), bit 1 armed (keyed and an epoch set); keyed without armed is PENDING, after a 0xF2 that installed a new root and before the 0xF3 that follows it, and a pending channel withholds secured-range pages on TX and drops them on RX rather than passing them in the clear (a 0xF2 re-sending the root already installed changes nothing). A 26-, 28- or 30-byte body is the same version without the later fields. All counters are u16 LE and saturate rather than wrapping. An unkeyed channel answers zeros and a clear verdict, with the version still set. VERSIONING: fields are only ever added at the end and an offset is never reused. The structure version stays 1 throughout the beta, whatever is added, so a reader tells which fields exist from the body length and treats the version as nothing more than a sanity check. A reader refuses a body shorter than it needs, and decodes the fields it knows from a longer body. This exists so a host that does not take the 0xF8 window-verdict events still has an auditable stream: deliver-as-unverified only means something if unverified cannot be silently treated as verified. The enrolment counter is readable by a host on the node that did the enrolment; other receivers cannot see it over the air. |
| `0xF5` | `RADIANT_WIRE_MESG_RADIANT_PAIRING_ID` | both | 2..34 | Drive the in-the-clear pairing exchange. [0] channel; [1] sub-command; the argument starts at [2] - 0x00 leave pairing mode, 0x01 enter it with a timeout in seconds at [2] (0 means the 60 s default), 0x02 the host's 32-byte X25519 scalar at [2..33], 0x03 the peer's 32-byte public key at [2..33] (DH only, nothing installed), 0x04 role at [2] and this end's 16-byte nonce at [3..18], 0x05 the responder's 16-byte commitment at [2..17], 0x06 the peer's 16-byte nonce at [2..17]. The reply echoes the channel and sub-command at [0..1] and carries, from [2], the local public key (0x02), the responder's commitment (0x04 as responder) or the comparison fingerprint as a u24 LE (0x06). The fingerprint exists only after a commit/reveal of nonces, so a man in the middle cannot grind key pairs until both ends show the same digits; the sequence is under the radiant_pairing enum. THE SCALAR COMES FROM THE HOST because no dongle image turns on a radiant_sec_rng() backend (CONFIG_RADIANT_SEC_RNG_PSA or _ENTROPY, which node builds use for ADR 0020); the honest consequence is that a host-less node cannot pair this way. Pairing in the clear is structural rather than an oversight - see docs/radiant-security.md section 7.4. |
| `0xF6` | `RADIANT_WIRE_MESG_RADIANT_HEALTH_ID` | d2h | 30..36 | What the dongle threw away, requested with MESG_REQUEST (0x4D). Request-only: 0xF6 is never emitted unsolicited, so a host that never asks sees a byte stream identical to a build without it. (The one RadiANT message that is sent unsolicited, 0xF8, is sent only to a host that opted in through 0xF1 bit 4.) [0] structure version, 1; [1] flags, bit 0 = at least one counter has saturated, so the whole set is a floor rather than a total; [2..3] ANT events dropped because the USB TX queue was full; [4] deepest that queue has been, in frames, out of ANT_TX_QUEUE_DEPTH; [5] deepest the radio event queue has been, out of its own depth; [6..7] event-queue overflow marks; [8..9] times bulk-OUT was left unarmed for host backpressure; [10..11] malformed network-key requests (since ADR 0029 every well-formed key is accepted, so a core build reads 0); [12..13] scheduler windows missed; [14..15] failed; [16..17] denied by the arbiter; [18..19] burst transfers that hit the 1000 ms back-pressure stall; [20..21] search windows the pump declined to post WHILE a channel was still searching and its slot was held for something else, which is discovery work outstanding that could not get on the air; [22..23] bytes discarded by the host-frame parser while hunting for SYNC (0xA4), i.e. framing lost outright, plus one per partial frame abandoned at a stream boundary (a new USB session, or a SYNC after host silence mid-frame longer than CONFIG_ANT_DONGLE_HOST_FRAME_GAP_MS, default 20 ms); [24..25] frames that reached a full, in-range XOR checksum and failed it - framed but corrupt, kept apart from [22..23] on purpose (one points at a host out of step, the other at a noisy link); [26..27] radio RX events whose channel op was no longer the one that channel owned by the time they were processed; [28..29] USB bulk-IN transfers that never completed within their timeout, i.e. the host stopped polling. [30..31] OPTIONAL, sets_advanced_uncovered: sets of the MPSL sweep that finished their dwell having listened to fewer than all phases of the channel period, measured only on a build with CONFIG_RADIANT_SEARCH_COVERAGE (which an MPSL build enabling these health counters takes on). UNLIKE the rest it clamps at 65534 WITHOUT setting the flag in [1]: it climbs for as long as a search runs, and a flag set by it would mark every other field a floor for the reason given below. [32..33] OPTIONAL, uart_rx_overruns: receiver-overrun events on a UART transport (the driver reported UART_ERROR_OVERRUN), each at least one lost host byte. The hardware flag is sticky until read, so it adds at most 1 per ISR pass however many bytes were lost: a floor on lost bytes, not a count. Measured only on a UART transport whose driver reports overruns (cc13xx_cc26xx, nRF UARTE); host_desync/host_csum move with it. It saturates like the rest (flag in [1]) but at 65534. [34..35] OPTIONAL, native_keys: network keys given a RadiANT-native address (ADR 0029), i.e. private networks only RadiANT devices hear; measured only where the radiant runtime maps keys (CONFIG_RADIANT_ANT_HEALTH_HOOK). Saturates like [32..33]. NOT MEASURED: an optional field this build or transport cannot measure reads 0xFFFF (never 0, which would claim none), and a measured count never reaches 0xFFFF. Firmware since 2026-12-09 always answers 36 bytes, from 2026-11-16 34 bytes; earlier firmware answered 30 bytes, or 32 with coverage, leaving absent fields out instead. A reader treats an absent field and 0xFFFF alike. All the others are u16 LE and all saturate rather than wrap, which is what the flag in [1] is for: it distinguishes 65535 from 65535-and-counting. VERSIONING: fields are only ever added at the end and an offset is never reused. The structure version stays 1 throughout the beta, whatever is added, so a reader tells which fields exist from the body length and treats the version as nothing more than a sanity check. A reader refuses a body shorter than it needs, and decodes the fields it knows from a longer body. THE OTHER HALF OF [20..21] IS DELIBERATELY ABSENT. A decline because NO channel was searching is discovery having succeeded, not failed, and it is not loss - and the pump runs about 31 times a second regardless, so such a field would climb forever on an idle dongle and saturate in about 35 minutes. Measured on the first hardware read of this reply: 231 within nine seconds of boot with no channel ever opened. Since saturation sets the flag in [1], that one field would have made every OTHER field on the board read as a floor. It was carried by the SWEEP debug log line, which was retired with that instrument; the reason this field is absent from the reply stands on its own. WHY THIS EXISTS. tools/ab_gates.toml's unexplained_loss.max = 0 is a SITTING INVALIDATOR rather than a gate: a hole with no RX_FAIL means the loss happened on the host or inside the dongle, and loss_accounting() cannot tell those two apart. A firmware-side witness splits that bucket. That check has already caught 0.4 pp of imaginary loss once; a second source makes it sharper. And on a Feather - no debugger, the board most people flash - the LOG_WRN that is the only record of a drop today does not exist at all. DEPTHS 32 AND 64 ARE NOT THE ANSWER TO A NON-ZERO [2..3]. At 3103 msg/s a 64-byte frame arrives every ~322 us, so depth 32 is about 10 ms of buffer. If the host stops reading for longer than that, a deeper queue converts a drop into LATENCY - the wrong trade for a protocol whose whole value is a 0.345 ms p50. |
| `0xF7` | `RADIANT_WIRE_MESG_RADIANT_DIAG_ID` | d2h | 36 | Diagnostic counters, one page per request: MESG_REQUEST (0x4D) with the page number in the channel byte. Request-only and answered only by a build with CONFIG_RADIANT_DIAG_COUNTERS (on the dongles, CONFIG_ANT_DONGLE_DIAG); a page this build does not have answers INVALID_PARAMETER_PROVIDED. Every page has the same shape: [0] page; [1] structure version, 1; [2] flags, bit 0 = a field on this page reads 0xFFFFFFFF, i.e. not measured on this build or backend (never 0, which means zero); [3] backend id, 0 null, 1 nRF, 2 cc26xx, 0xFF the test fake; [4..35] eight u32 LE counters that WRAP rather than saturate - read a before/after pair and take the difference. Pages: 0 api (scheduler dones, missed, failed, denied; slots missed, denied; receive events; transfers failed for no ack); 1 a master's turnaround window (posted, refused, skipped, dropped because no longer tracking, done OK, done MISSED, done otherwise, frames heard in it); 2 burst continuation (blocks submitted, late, host turnaround min and max in us, transmit slots expired in the scheduler, the smallest transmit margin in us as an i32, scheduler arm refusals, scheduler misses); 3 and 4 the backend table (radiant_radio_diag_get(): RX posted, refused, terminals OK, empty, error, command-status errors, the last such status, hardware sync matches; software-address mismatches, window-test drops, CRC fails, decoy-sync hits, hardware not-OK/ignored, buffer-full, longest receive drain in us, smallest arm lead in us); 5 and 6 radiant_search_stats (windows, sets advanced, sweeps, frames OK, CRC fails, acquisitions, scan reports, timeouts; cache steers, cache acquisitions, permit refusals, RSSI refusals, decode failures, bad filter index, late events, sets advanced uncovered); 7 the search/track hand-off, ADR 0022 gate 3 (search frames in flight at a chunk's hardware close and at an abort, search frames ending within 300 us of the close - these three from the backend table, 0xFFFFFFFF where it cannot see them; bounded receive windows armed opening past their start, the largest such lateness in us, bounded windows expired while a scan chunk held the radio; transmits and receive windows refused because their start compare was written behind the counter, from the backend table, 0xFFFFFFFF on backends without that check; reserved and 0xFFFFFFFF until 2026-11-14); 8 timing, worst cases since boot except the two counts (frames in the longest receive drain, longest work on one receive entry with the core callback excluded, longest software CRC, longest synchronous receive callback - all in us, 0xFFFFFFFF on backends without a drain loop such as nRF; longest scheduler pass with interrupts off in us, most pass steps in one pass, passes over 100 us; receive drains over 250 us); 9 pass breakdown, worst cases since boot except the last (per pass: expiry sweep, arm decision, backend arm calls, done callbacks, book_ahead - in us on the core's cycle counter, 0xFFFFFFFF where it does not run; the pass's now to the backend's now at its early arm check in us; the smallest slack at that check on an accepted arm in us as an i32, 0x7FFFFFFF until the first; arms that check refused ETIME); 10 receive integrity (CRC frames repaired, unrepairable, repairs refuted, repairs implausible - 0xFFFFFFFF without CRC repair; frames the nRF late-ISR guard dropped; worst nRF END-interrupt lateness in us; longest cc26xx rx_t_sync and longest match plus copies of one receive entry in us); 11 scheduler contention (windows merged, operations preempted, windows replanned, arm refusals other than busy, transmits armed, stale events; tracked slots the scheduler dropped and reported as EVENT_CHANNEL_COLLISION; receives let go to alternate the loser, ADR 0024); 12 page 11's stale events by site (receive events carrying a frame for a retired operation, other receive events for one, frames with a filter index the window did not have, transmit events, energy detect events - 0xFFFFFFFF without ED scan; three reserved, 0xFFFFFFFF); 13 slave acknowledged-data outcomes (transfers the watchdog terminated; held commands that expired with no opener while tracking or, if accepted in search, while still searching, that failed because the channel dropped to search, that were sent from the reacquiring frame; transfers failed on a wrong acknowledgement, transfers the engine or radio refused to start; two reserved, 0xFFFFFFFF). VERSIONING: pinned at 1; a field's meaning never changes and a new meaning is a new page. docs/decisions.md#adr-0023 has the reasoning and radiant/include/radiant/radiant_diag.h the layout. |
| `0xF8` | `RADIANT_WIRE_MESG_RADIANT_SEC_VERDICT_ID` | d2h | 7 | One window's verdict on a secured channel, sent unsolicited, but ONLY on a channel whose 0xF1 set bit 4 (with X_AUTH); without that bit the byte stream is identical to a build without this message. [0] channel; [1] verdict - 1 verified, 2 unverified (never 0; any other value is refused by a reader); [2..3] window_start, the 16-bit counter of the window's first packet (u16 LE); [4] W, 2, 4 or 8; [5..6] seq (u16 LE), this channel's verdict count: one more per verdict, never reset while the channel keeps its key, and one more again whenever the firmware throws away a window that was waiting for its verdict (a host 0xF1 that changes the policy, the host's 0xF3, an epoch advance, a new device-number candidate, a channel close or open), so any verdict that will never come shows as a gap. VERSIONING: as 0xF4, fields are only appended and a reader decodes the fields it knows from a longer body. The window covers counters window_start .. window_start+W-1. COVERAGE: a verdict covers only BROADCAST_DATA on the same channel whose page byte [0] is inside the secured range (0xF4 [4..5]); a page outside it is cleartext, never judged, whatever its byte [1]. A covered packet maps to the window by payload byte [1], the counter's low 8 bits: (byte1 - window_start) mod 256 < W, unambiguous since W <= 8. Sent after every packet it covers, in the same queue; under the drop policy (0xF1 bit 2) a verified window's held packets are released immediately before it. Data delivery is unchanged by this bit. THE HOST RULE, which is what makes the event safe to act on: (1) a packet is resolved by the FIRST covering 0xF8 that arrives after it, and is never re-resolved by a later one - window_start values repeat and arrive out of order (a forged packet with a past or future counter reopens or opens a window, giving that window an UNVERIFIED and later, for the genuine packets, possibly a VERIFIED; only the first one after a packet is that packet's); (2) a seq gap, EVENT_QUE_OVERFLOW (0x35, sent as channel 0 but meaning every channel, and it can arrive BEFORE packets queued ahead of the loss) or EVENT_SERIAL_QUE_OVERFLOW (0x34), or any loss the host's own transport reports makes every packet still pending unverified (on every channel for the two events) - settled BEFORE the 0xF8 that revealed a gap is applied, so a lost UNVERIFIED cannot be replaced by a later VERIFIED for the same window_start; (3) a genuine verdict for window k comes on the last packet of window k+1, so a packet pending longer than 2W-1 channel periods (plus transport slack) is unverified, and this deadline is checked before EVERY 0xF8 is applied - a host that stops reading for longer than it settles everything it held. A genuine window just before a run of clear-only windows is judged later than that (its tag rides on to the next window with secured packets), so the deadline settles its packets unverified first: fail-safe, genuine data marked unverified, never the reverse; (4) pending packets are settled unverified on CHANNEL_CLOSED, on the host's own 0xF3 for the channel, on its own 0xF1 for the channel unless it knows that tuple is already installed, and on reset. An identical 0xF1 throws nothing away and spends no seq, so a flush on it only marks genuine packets unverified; a 0xF1 that changes the policy, or one sent while the host is unsure which tuple is installed (a retry of an unanswered 0xF1 that may have changed it), is flushed. Also settled is everything pending when the first 0xF8 after any of these (or after the host starts listening) arrives: that first verdict only sets the seq baseline and binds nothing, because packets still in flight from before the flush may be judged by no verdict at all. A host using 0xF8 must not filter EVENT_CHANNEL_CLOSED (0x07) with MESG_EVENT_FILTER_CONFIG (0x79). tools/ant_sec.py VerdictResolver implements this rule. |
| `0xF9-0xFA` | *(reserved)* | - | - | Held for the rest of the RadiANT family. Claim by PR against docs/profile-registry.md, same process as a device type. |

### Non-collision, checked

The first allocation reasoned that nothing at or above `0xC0` appears in the bridge's dispatch, in any `tools/` definition, or in the capabilities reply. Every one of those checks was correct, and the conclusion was still wrong: **this repository is not the whole protocol.** A message id is a claim about ANT, and the witnesses below only enumerate what this repo happens to know. That is the generalisable lesson, and it applies to every future allocation — the list is necessary, never sufficient.

Every witness available was checked:

- `apps/common/ant_serial_bridge.c` `dispatch()` and `handle_request()` — highest id `0xC6`.
- Every `MESG_*` definition in `tools/ant_wire.py` — highest `0xC7`.
- `archive/host-api/ant_dll_exports.json`, taken from the real PE export directory of `ANT_DLL.dll` — 36 distinct message ids, highest `0x7B`. The entire host-callable ANT API tops out there.
- The capabilities reply — carries no id space at all, so nothing in it can collide.
- Rev 5.1's message table — highest ids known are the encryption block `0x7D`–`0x7F`, active search sharing `0x81`, NVM crypto key ops around `0x83`, the serial-layer `0xAE`–`0xAF` and port-IO `0xB4`–`0xB5` messages, and an AP2-era extension block around `0xC0`–`0xC7` (RSSI search threshold, sleep, Garmin ESN, USB info). `0xC6` in that block is now pinned by observation (a real stick answers a request for it), which leaves the range claim intact.
- **sdk-ant itself**, read by the one agent permitted to open it — the extended-id block `MESG_EXT_ID_0` … `MESG_EXT_ID_4` at `0xE0`–`0xE4`, and `MESG_DEBUG_ID` at `0xF0`. Nothing else at or above `0xC8`, and nothing at all in `0xF1`–`0xFA`. This is the witness the first allocation could not consult, and it is the one that moved these ids.

**`0xF1`–`0xF5` is therefore the allocation**, one clear of sdk-ant's `0xF0`, `0x11` clear of the top of the extended-id block and `0x2A` clear of the top of the AP2-era block. The honest limit is on the Rev 5.1 bullet: it is recall of the public message table rather than a citation, which is exactly why the `0xC0` block is stated as a *range* and why `MESG_RSSI_SEARCH_THRESHOLD_ID` and `MESG_SLEEP_ID` carry no value in this file. `0xF1`–`0xF5` is also not confusable with SYNC (`0xA4`/`0xA5`) by a resynchronising parser — which an id of `0xA4` genuinely would be.

## `ANT_DLL` exports with no message id

Host-library entry points that must correspond to *some* serial message, where neither this repository nor Rev 5.1 names the id. Nothing is invented for them. Listed so the gap is visible, and so the `null` `mesg_id` fields in `archive/host-api/ant_dll_exports.json` read as researched rather than unfinished. `_RTO` variants are the same call with a response timeout and are not listed separately.

| Export | Note |
|---|---|
| `ANT_NVM_Clear` | User NVM. sdk-ant exposes no API for any of these six, so none can be bridged whatever their ids turn out to be. |
| `ANT_NVM_Dump` | User NVM. |
| `ANT_NVM_EndSector` | User NVM. |
| `ANT_NVM_Lock` | User NVM. |
| `ANT_NVM_SetDefaultSector` | User NVM. |
| `ANT_NVM_Write` | User NVM. |

## Unresolved constants

These are used at a visible site in this repository but their numeric value is not recoverable from it, and Rev 5.1 does not name them either. No macro is emitted for any of them. `apps/common/ant_radio_sdk_ant.c` is the one translation unit permitted to include both `radiant_wire.h` and sdk-ant's `ant_parameters.h`; it recovers each value and `BUILD_ASSERT`s it, and the value comes back here afterwards. Inventing a number would be worse than leaving the hole, because a wrong dispatch id fails silently and a missing macro fails at compile time.

**The rule for consuming these: an unresolved constant may never appear in a file that builds without sdk-ant.** `ant_radio_sdk_ant.c` may `#define` it from sdk-ant, because sdk-ant is present by construction there. `ant_radio_stub.c` and `radiant/**` may not, because the whole point of those builds is that sdk-ant is absent. Where the value never reaches the wire in a direction we originate, a file-local substitute is correct and the `Blocks` column says so; where it *is* a byte we transmit, there is no substitute and the message stays unimplemented until the shim resolves it.

| Constant | Section | Blocks | Why it is unresolved | Provenance |
|---|---|---|---|---|
| `MESG_RSSI_SEARCH_THRESHOLD_ID` | messages | nothing - not bridged | Proximity search threshold expressed in RSSI rather than in the proximity bins MESG_PROX_SEARCH_CONFIG (0x71) uses. Implied by the ANT_DLL export ANT_RSSI_SetSearchThreshold. Believed to sit in the 0xC0 block of AP2-era extension messages, but no value in that block is corroborated by anything in this repository - the whole host-callable API in archive/host-api/ant_dll_exports.json tops out at 0x7B - so no number is recorded here. The Wave 2 shim looked and came back empty as well: sdk-ant v2.1.0's headers define no such id, so this stays unresolved rather than merely unverified. | host-api + verify:sdk-ant-shim |

## Provenance summary

239 constants in total. 74 carry a `verify: sdk-ant-shim` flag, meaning no file in this repository witnesses the value and the Wave 2 shim's `BUILD_ASSERT` block is what confirms it. 1 of those are unresolved outright.

| Source | Constants |
|---|---|
| ADR 0023 | 1 |
| ANT Message Protocol and Usage Rev 5.1 sec 9.5.2.37 | 1 |
| ANT Message Protocol and Usage Rev 5.1 sec 9.5.4.6 | 1 |
| K4 (docs/radiant-security.md sec 3 and 9) | 1 |
| K4 (docs/radiant-security.md sec 3.2 and 9) | 1 |
| K4 (docs/radiant-security.md sec 3.4 and 9) | 1 |
| K4 (docs/radiant-security.md sec 3.5 and 9) | 1 |
| K4 (docs/radiant-security.md sec 7.4 and 8) | 4 |
| K4 (docs/radiant-security.md sec 7.4, 8 and 9) | 1 |
| Phase 1.4; tools/ab_gates.toml unexplained_loss | 1 |
| Security review 2026-11-13 item 3 (docs/radiant-security.md sec 3.2 and 9) | 1 |
| Security review 2026-11-13 item 4 (docs/radiant-security.md sec 7.4) | 4 |
| bridge | 32 |
| bridge, observed | 1 |
| bridge, readme | 3 |
| bridge, rev5.1 sec 9.5 | 2 |
| bridge, rev5.1 sec 9.5.2.22 + sec 6.4 | 1 |
| bridge, rev5.1 sec 9.5.6 | 2 |
| bridge, stub | 1 |
| bridge, tools | 33 |
| bridge, tools (ant_probe) | 3 |
| bridge, tools (ant_wire.MESG_EVENT_ID) | 1 |
| host-api | 1 |
| inferred | 7 |
| observed | 3 |
| observed captures/zwift-20261111-193805.pcap (request a4024d00c62d, reply a405c6069f520000ac) | 1 |
| readme | 4 |
| readme, tools | 1 |
| rev5.1 sec 5.2.1 | 7 |
| rev5.1 sec 7.1 | 1 |
| rev5.1 sec 7.4 | 1 |
| rev5.1 sec 9.3 | 1 |
| rev5.1 sec 9.5 | 3 |
| rev5.1 sec 9.5, host-api | 5 |
| rev5.1 sec 9.5, observed captures/zwift-20261111-193805.pcap | 1 |
| rev5.1 sec 9.5.2.25 | 1 |
| rev5.1 sec 9.5.2.29 | 1 |
| rev5.1 sec 9.5.2.36 | 1 |
| rev5.1 sec 9.5.2.9 | 1 |
| rev5.1 sec 9.5.3.1, tools (ant_probe) | 1 |
| rev5.1 sec 9.5.6 | 14 |
| rev5.1 sec 9.5.7.1 | 4 |
| rev5.1 sec 9.5.7.4 | 12 |
| sdk-ant-shim | 14 |
| src/usb_ant_class.c:30 | 1 |
| src/usb_ant_class.c:30, bridge | 1 |
| src/usb_ant_class.c:30, src/usb_ant_class_next.c:55 | 1 |
| stub | 9 |
| stub, readme | 1 |
| stub, tools | 9 |
| tools | 3 |
| tools (ant_features) | 10 |
| tools (ant_probe) | 2 |
| tools (ant_session) | 5 |
| tools (ant_session, ant_sim) | 1 |
| tools (ant_session, ant_verify) | 1 |
| tools (ant_sim) | 1 |
| tools (ant_verify) | 7 |
| tools (ant_verify, ant_scan) | 1 |
| tools, readme | 4 |

<!-- END GENERATED: ant_wire -->
