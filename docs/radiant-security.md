# RadiANT security: two payload switches and an identity rule, all off by default

Checked by: `scripts/check_profile_registry.py` — it asserts that the reserved
page range `0x20-0x2F`, the descriptor's epoch field, the data page's mandatory
counter and the trailing tag space stay claimed in `docs/profile-registry.md`
and `docs/radiant-telemetry.md`, and that the pins in this document (the nonce's
domain byte, the v1 window set, the tag length, the epoch-advance-on-wrap rule,
the descriptor authentication frame and the common-page privacy rules) are still
stated here. It also checks section 11's pins — the compat domain byte and its
subtypes, the two tag lengths, the legal `N` and `K` sets, the derived-locator
formula, the policy default and precedence, the two-page allocation and the
`0x79` exclusion — and the shape of any compat page rows in the registry.
Everything else in this document is narrative until the phase that implements it
lands.

This document is written ahead of the code on purpose. The switches below
constrain the page envelope — room for an epoch, a counter and a MAC byte — and
discovering that after the first profile ships means a format break for every
deployed node.

**Scope of v1: `X_AUTH` and `X_CONF`.** Both are payload transforms. Neither
touches the address path, the search policy, the RX filters or the scheduler.
`X_PRIV` — continuous per-epoch device-number rotation — was specified in the
first draft of this document and is **withdrawn**, not deferred; section 3.7
records why, so that it is not re-proposed. What replaces it is a provisioning
rule, section 4.

**Sections 1 to 10 secure RadiANT device type `0x60`. Section 11 is the other
half** — the same primitives on an ANT+ compatibility profile, where the node
stays byte-exact to a Garmin head unit and is verifiable, and on demand private,
to a receiver holding its key. It is a separate Kconfig, off by default, and its
decision record is
`docs/decisions/0008-antplus-additive-pages-and-compat-security.md`.

**Section 12 is a third, asymmetric layer: device provenance.** A device with a
manufacturer-certified P-256 key signs what it measured and the settings it
measured under, for a remote verifier that trusts no relay (the primary use
case is verified race power). It is a separate Kconfig, off by default, written
as transport-neutral objects plus an ANT carriage, and its decision record is
`docs/decisions/0026-device-provenance-decision-gate.md`.

---

## 1. Open broadcast is the default, and that is a feature

An ANT+ sensor broadcasts in the clear and anything in range can read it.
RadiANT keeps that, unchanged, as the default for every channel.

It is not a gap that we have not got round to closing. It is:

- what lets `tools/ant_scan.py` open a wildcard channel and enumerate every
  sensor in the room with no keys and no pairing ceremony;
- what lets a head unit, a phone app, or somebody else's tool consume a sensor
  it has never seen before;
- the reason the ANT+ ecosystem is interoperable at all.

At household and gym range, "anyone in the room can read my heart rate" is an
acceptable and usually desirable property. ANT+ shipped open by default and
that choice was right.

**What ANT+ got wrong was not the default. It was the thing you got when you
turned it on.**

## 2. What ANT+ encryption actually gives you

| | ANT+ single-channel encryption |
|---|---|
| Confidentiality | AES-128-CTR |
| Authentication | **none** |
| Replay protection | **none** |
| Unlinkability | **none** |
| Reachable from a Windows host | **no** |

Four problems, in increasing order of how much they matter:

1. **CTR is malleable.** Flip a bit in the ciphertext and the same bit flips in
   the plaintext. With no MAC, an attacker who knows the layout of a power page
   can inject arbitrary wattage into an encrypted stream without holding the
   key. Encryption without authentication is, for a broadcast telemetry
   protocol, worse than no encryption — it makes a forged reading look
   protected.
2. **No replay protection.** A captured frame is a valid frame forever.
3. **It does not solve the problem that actually matters.** An ANT+ sensor
   broadcasts a **fixed 16-bit device number forever**, and that number is
   typically a factory serial. Turning encryption on does not change it; it is
   outside the encrypted payload because the receiver's hardware filter has to
   match on it. So anyone can track a rider across sessions, across gyms, and
   across locations, by device number alone, whether or not the payload is
   encrypted.
4. **No Windows host can use it.** `ANT_DLL.dll` exports no encryption call at
   all — not `ANT_EncryptedChannelEnable`, not `ANT_SetCryptoKey`, none of
   them; Zwift resolves none of them either. The feature is dead code that
   costs stack RAM shared with the plain channels. `CONFIG_ANT_DONGLE_ENCRYPTION`
   in this repo is off by default for exactly that reason, and its Kconfig help
   explains it.

RadiANT does not implement ANT+'s scheme. It replaces it.

---

## 3. Two independently selectable switches, not a ladder

The correction that matters most is structural: these are **two orthogonal
per-channel switches**, and all four combinations are legal. A ladder
(none -> encrypted -> encrypted+authenticated) never reaches the combination
that turns out to be the useful one, which is `X_AUTH` alone — see section 4.

| Switch | Property | Payload cost |
|---|---|---|
| `X_CONF` | confidentiality | **0 bytes** |
| `X_AUTH` | authenticity | **1 byte/packet** |
| *(v2)* | non-forgeability among receivers | v2 |

Identity is no longer in this table. It is not a switch and it is not a payload
transform; it is a provisioning rule, and it lives in section 4.

**One primitive.** AES-128 is the only cryptographic primitive in v1: CTR for
`X_CONF`, **AES-CMAC (RFC 4493)** for every MAC in the system, and the SP 800-108
counter-mode KDF with CMAC as its PRF for every derived key. No SHA is linked
anywhere. That saves roughly 1.4 KB, collapses the test surface to four
published vector sets (FIPS-197, RFC 4493, SP 800-38A, SP 800-108), and means
every construction here runs identically on `native_sim` and on a coin cell.

The first draft priced AES at "about 7 us from the nRF ECB peripheral". That
figure holds on one SoC family and is not a design input: **there is no ECB
peripheral on nRF54L at all** — `nordic,nrf-ecb` appears in the nRF51/52/5340-
cpunet/54H/9280 devicetrees and in no `nrf54l*.dtsi` — and reaching CRACEN means
PSA/`nrf_security`. So the v1 backend is **software AES**, encrypt-only, one
shared key schedule, roughly 1.0 KB, working on every board in the matrix. The
seam above it is built for hardware from the first line (see
`radiant/include/radiant/radiant_sec.h`); no hardware backend ships in
v1.

### 3.1 `X_CONF` — confidentiality

```
K_enc  = KDF(K_root, "enc" || epoch)
stream = AES-128-CTR(K_enc, nonce_block)
ct[2..6] = pt[2..6] XOR stream[0..4]           (X_AUTH on)
ct[2..7] = pt[2..7] XOR stream[0..5]           (X_AUTH off)
```

Bytes `[0]` (page number) and `[1]` (counter) stay in the clear, because a
receiver needs the page number to tell a data page from a descriptor and needs
the counter to build the nonce. With `X_AUTH` also on, byte `[7]` is the tag
byte and is not ciphertext. Without `X_AUTH` byte `[7]` is payload (the field
area is 48 bits) and **is** ciphertext: CTR covers six bytes, not five, or a
field at bit offset 40 would go out in the clear under a schema announcing
confidentiality. That is what makes `X_CONF` cost **zero payload bytes**.

**`radiant_sec` owns byte `[1]` on a secured master channel, and the host does
not.** This is not a stylistic choice. A master retransmits its current
broadcast body every slot whether or not the application wrote a new one, so a
host-maintained counter repeats across retransmissions — and a repeated counter
under one `(epoch, devnum)` is keystream reuse, which is the one failure that
turns CTR from weak into catastrophic. The counter therefore counts *slots*,
not host writes and not transmissions.

**The counter is the sender's slot index.** `radiant_sec_tx_transform()` is
handed the slot's own instant (`t_sync`) and derives the index from it: the
first secured transform after `0xF3` latches the slot nearest the host's anchor,
and every later slot counts from there in the channel's own slot spacing. So
the counter advances on every slot — one carrying a clear page (the descriptor,
the common pages), one MPSL denied or the radio missed, a sparse node's silence
— and never on anything else. Until 2026-11-07 it advanced once per *secured
transmission*, and fell 5 to 12 counts behind the receiver's clock every
121-message cycle of a 0x60 node, more for every denied slot. The receiver may
re-anchor only on verified windows, at most `period / 16` each, which is slower
than that gap grew, so within 8 to 45 minutes every window failed (TODO item 7;
`radiant/tests/src/test_sec.c`, the slot-index tests).

**A slot posted twice resends identical bytes.** If the scheduler refuses a
transmit and the same slot is posted again, the transform returns the bytes it
built the first time, whatever the host wrote since: a second build would be a
second ciphertext under one nonce, and a second absorb into the window's MAC. A
slot earlier than one already built is refused, and nothing is transmitted.

**The counter is reconstructed from time, not from arrival history.** The
receiver knows the epoch, the epoch's time anchor and the channel period, so it
computes the slot index it *expects* now and picks the 16-bit rollover that
lands nearest to the counter byte(s) actually on the air. This is what makes the
scheme work on the three cases an arrival-history counter cannot handle at all:

- a receiver joining mid-epoch, which is the *normal* case, not an edge case;
- a gap longer than 255 slots;
- slot-aligned sparse mode, where most slots carry nothing — under `X_CONF`
  only. `X_AUTH`'s tag lags one window (section 3.2), so a sparse burst never
  carries its own tag and never verifies; sparse plus `X_AUTH` is refused in
  v1. Asynchronous sparse (period 0) has no slot clock and `0xF3` refuses it.

Drift budget: nearest-rollover resolution needs combined clock error below
±128 packet periods — ±32 s at 4 Hz, against two 50 ppm crystals diverging about
8.6 s/day — and the receiver **re-anchors its phase only on a window that
verified** (`X_AUTH`), so drift only ever accumulates across a gap in which
nothing verified.

**The anchor may lie before the receiver's boot, and normally does.** `0xF3`'s
phase is the epoch's age, and an epoch outlives a receiver's uptime: a receiver
joins a sender that has run for an hour. The anchor is
`radiant_radio_now() - us_into_epoch`, held signed, so it may be negative.
Until 2026-11-17 it was clamped to zero in three places: at `0xF3`, at the
re-anchor below, and in the master's slot latch (review 2026-11-17 item 3). A
receiver 10 s after boot, given an epoch 1000 s old, then counted from its own
boot: no genuine window ever verified, recordings about 1000 s old did, and
because a verified window could not move the anchor below zero either, it
never healed. A master given such an epoch counted its slots from boot too.
There is no separate allowance for the host's error: the slack is the fixed
128 periods around the supplied phase, and the first verified window absorbs
whatever error is left inside it.

The rule is *verified*, not *accepted*, because the anchor is what decides which
counter every later packet resolves to and whether it is a replay. Unverified
input must not move state that judges later input. Until 2026-11-06 the
receiver re-anchored on every packet that passed the replay check, one or two
windows before that packet's verdict existed, and the check lets through
anything up to 128 periods behind. A keyless injector claiming `expected − 127`
dragged the clock back 127 periods per forged packet, and three of them were
enough for recorded genuine windows to deliver as VERIFIED again. Claiming
`expected + 127` instead walked the clock into a counter wrap, and the epoch
advance that follows is monotone: the receiver never heard its real sender
again.

How it re-anchors now:

- The measurement is the last packet of each complete window, the one that
  closes it. It is taken only when the window can produce a tag. It is applied
  only when the next close judges that window VERIFIED, which means the bytes
  of that packet, its counter included, are the sender's.
- The first verified window after any reset (`0xF3`, a `try_devnum` trial, a
  wrap) is applied in full. That absorbs the host anchor's error once. A `0xF1`
  is not a reset here: it keeps the floor (section 7.6), so the window after it
  is slew-limited like any other.
- After that, each verified window moves the anchor by at most `period / 16`.
  Real drift is about 0.004 period per window (500 ppm at `W = 8`), so the
  limit never binds on genuine traffic. A test holds a sender 0.5 % off rate
  for 30 000 packets, which is 150 periods and past the slack. What the limit
  does bind is an attacker who jams the stream and replays it late. A
  per-packet re-anchor caught up with any delay at once, so the delay could
  grow 128 periods at a step. Now it grows by at most 1/16 of a period per
  window the attacker gets verified.
- `X_CONF` alone has no verdict and has never re-anchored.

The cost is one 32-bit phase error per channel context. It sits in an
alignment hole, so the context does not grow, and the per-packet re-anchor is
gone, so the receive path does less work per packet than it did.

### 3.2 `X_AUTH` — authenticity, via a spread MAC

A tag computed over a window of **W** consecutive packets, transmitted **one tag
byte per packet** in byte `[7]`, verified a whole window at a time.

**The message is pinned, because the natural reading of "MAC the payload" leaves
byte `[0]` unauthenticated — and an attacker who can flip the page number
reinterprets the same authenticated bits against a different schema.**

```
encrypt-then-MAC, always, in that order

tag = trunc_{8*W bits}( CMAC(K_auth, nonce_block || ct_0[0..6] || ct_1[0..6] || ... || ct_{W-1}[0..6]) )

where ct_i is packet i of the window as it appears on the air, including
byte [0] and byte [1], and excluding only byte [7], which carries the tag.
On a channel with X_CONF off, "ct" is the plaintext — the MAC covers what is
on the air either way.
```

`nonce_block` uses the counter of the **first packet of the window** and the
domain byte `0x02`; see section 3.3.

**Tag length is `8*W` bits** — 16 bits at W=2, 32 at W=4, 64 at W=8. It is not a
fixed 32; a W-byte tag spread one byte per packet over W packets cannot be
anything else. Section 7.5 states what that buys at each W.

**The tag transmitted in window *k* authenticates window k-1, and this is
forced rather than chosen.** Encrypt-then-MAC over a window means the tag
depends on all W packets of that window, so a sender cannot know the tag byte
belonging in the *first* packet of a window until it has built the *last* one.
The only alternatives are to delay every packet by up to W periods — which makes
telemetry stale to save a byte that was never at stake — or to build the whole
window before transmitting, which a host writing one page at a time cannot do.
So the tag lags by exactly one window:

```
window   = [ c - (c mod W), c - (c mod W) + W )
tag byte = tag_of_previous_window[ c mod W ]    where c is the packet's counter
```

Consequences, stated rather than left to be discovered:

- **Detection latency is W to 2W-1 packet periods**, a range and not W.
  Window *k*'s verdict exists when the last packet of window *k+1* arrives,
  which is W periods after the last packet of *k* and 2W-1 after its first.
  Section 7.5's table carries the numbers.
- **The first window of an epoch is verified like any other**, by the tag the
  *next* window carries. What carries nothing is the first window's own tag
  bytes: they are zeros, because there is no window -1 for them to
  authenticate. **The last window before a node goes quiet is never verified**,
  because the window that would carry its tag is never sent. Its packets stay
  `unverified` (delivered so marked by default, held and never released under
  the drop policy), which is not evidence of an attack.
- **Under the drop policy (`DROP_UNVER`) delivery latency equals detection
  latency**, W to 2W-1 packet periods, because a packet cannot be released
  before the verdict on its own window exists, and that verdict exists only
  once the next window has completed. Releasing a window on the verdict that
  happens to be computed when it closes - its predecessor's - delivers a
  forgery in it as verified on the strength of a genuine window before it.
- A window's own tag is still computed at its own boundary, so nothing about
  the self-synchronising property below changes.

**A clear slot inside a window costs that window and the one before it.**
Windows are cut from the counter, and the counter is the slot index (section
3.1), so a slot that carries a clear page — a descriptor frame, page 80 or 81 —
or carries nothing (an MPSL denial, a missed arm) is a hole in its window: the
receiver never absorbs it, so that window cannot verify. And the tag of the
window before it rides in the next window that carries secured packets, so
when that window has a hole too, its tag bytes are incomplete and the earlier
window is not verified either. Windows made entirely of clear slots are simply
skipped: the tag rides on to the next window that carries secured packets.
Nothing is ever wrongly verified; the cost is fail-safe.

What it costs a 0x60 node, measured by
`test_clear_slots_inside_a_secured_stream_do_not_desync_the_counter` and
`test_skipped_slots_do_not_desync_the_counter` (`radiant/tests/src/test_sec.c`,
20 000 slots, every window checked against the slot index): the share of
secured data pages that land in a `VERIFIED` window.

| Clear slots per 121-slot cycle | W = 2 | W = 4 | W = 8 |
|---|---|---|---|
| 12 (10 descriptor frames + pages 80/81) | 98.1 % | 94.4 % | 86.2 % |
| 5 (3 descriptor frames + pages 80/81) | 97.4 % | 93.9 % | 87.0 % |
| 1 slot in 40 denied, no clear pages | 92.3 % | — | 61.5 % |

The rest are delivered marked `unverified` (or held and dropped under
`DROP_UNVER`). The length of the clear run matters less than W, because the
cost is whole windows at each edge of the run. Denied slots are the expensive
case, because each one is a run of its own: at W = 8 a 2.5 % denial rate leaves
four pages in ten unverified, so a secured channel on an MPSL build wants the
smallest W its forgery budget (section 7.5) allows.

**Aligning each clear run to whole windows is deferred, deliberately.** It would
recover most of the cost above, but it changes the 121-message cadence copied
from certified sensors (a secured channel would need a cycle that is a multiple
of W), spends up to W−1 padding slots per cycle, couples the page scheduler to
this module's slot index, breaks for the cycle whenever an MPSL-denied slot
shifts a page already written, and cannot be enforced for a host-driven master
at all. TODO item 7a carries it.

**Tag byte index and window boundary are derived from the counter, not from
arrival order.** By arrival order, one lost packet — against a measured ~0.4%
bench loss floor — desynchronises every window after it, permanently, with no
resynchronisation procedure anywhere in the design.

Self-synchronising, with no resync state and no resync message. This works
because **W divides 256 and divides 65536**, so a byte-counter wrap and a
16-bit-counter wrap both land on a window boundary. That is the reason
`W in {2, 4, 8}` and not, say, 3 or 5, and it is written down here because it is
exactly the kind of constraint a later "let's allow W=6" would violate silently.

**W=1 is not supported in v1.** An inline 16-bit tag needs bytes `[6..7]`, no
text defines that layout, and a descriptor declaring a field at bit offsets
32..39 would silently overlap it. W=1 stays reserved for the reliable-command
page, which is not v1 either.

**An unverifiable window is delivered, marked `unverified`. It is not
discarded.** Discarding costs W packets for every one lost — a 3.2% delivered-
data loss at W=8 against a 0.4% floor — and hands an attacker a W-for-1 denial
of service, where one injected frame destroys W legitimate ones. Delivering with
a verdict costs nothing and keeps the choice with the receiver's application.

**The verdict reaches the host per window, not per message, and only if it
asks.** A packet's verdict does not exist when the packet is delivered - it
exists W to 2W-1 periods later - so a flag on the data message would have to
either delay the data by that much or always read `unverified`. Instead:

- The data path is unchanged. A secured `BROADCAST_DATA` is the same bytes, at
  the same moment, as on a channel without the event, so it costs no latency.
- `0xF1` bit 4 (`RADIANT_SEC_SW_VERDICT_EVENT`, valid only with `X_AUTH`) asks
  for one `0xF8` message per judged window: `[channel, verdict, window_start
  u16 LE, W, seq u16 LE]`, verdict 1 verified or 2 unverified. `seq` counts
  the channel's verdicts and is never reset while the channel keeps its key;
  every time the firmware throws away a window that was waiting for its
  verdict (a host `0xF1` that changes the policy, the host's `0xF3`, an epoch
  advance, a `try_devnum` candidate, a channel close or open) it spends one
  more, so a verdict that will never come is a gap, not silence. An identical
  `0xF1` throws nothing away and spends nothing. The `0xF8` is posted to the same
  queue as the data, after every packet it covers (under the drop policy, immediately after a verified window's release).
- **Only pages inside the secured range on the same channel are covered.** A
  page outside `[page_lo, page_hi]` (`0xF4` `[4..5]`) is cleartext even on an
  `X_AUTH` channel - it reaches the host as an ordinary `BROADCAST_DATA` and is
  never absorbed - so its byte `[1]` means nothing, even when it matches a
  verified window. A covered packet maps to its window by payload byte `[1]`,
  the counter's low 8 bits: `(byte1 - window_start) mod 256 < W`, unambiguous
  because W ≤ 8.
- **Matching is not enough: a host must follow this rule** (implemented by
  `VerdictResolver` in `tools/ant_sec.py`):
  1. A packet is resolved by the **first** covering `0xF8` that arrives after
     it, and is never re-resolved. `window_start` values repeat and arrive out
     of order. The replay check admits counters up to ~127 *ahead*, so a forged
     page claiming a future counter opens that window early: it is judged
     `unverified` at once, and the same `window_start` can later be judged
     `verified` for the genuine packets. A forged page claiming a window that
     has closed but not yet been judged reopens it, and that window is judged
     `unverified` twice. A host that took *any* matching verdict would credit
     the forgery with the genuine one.
  2. A gap in `seq`, an `EVENT_QUE_OVERFLOW` (`0x35`, sent as channel 0 and
     able to arrive *before* packets queued ahead of the loss) or
     `EVENT_SERIAL_QUE_OVERFLOW` (`0x34`), or a loss the host's transport
     reports, settles every packet still pending as unverified. On a gap this
     happens *before* the `0xF8` that revealed the gap is applied, so a lost
     `unverified` cannot be replaced by a later `verified`. The firmware's
     `verdict_events_dropped` (`0xF4` `[28..29]`) counts event-ring
     refusals only; a `0xF8` the
     USB bridge drops on backlog (with only a log line) and a discarded
     window show up nowhere but as `seq` gaps, so `seq` is the host's one
     reliable witness.
  3. A genuine verdict for window *k* arrives with the last packet of window
     *k+1*, at most 2W-1 periods after a packet. A packet still pending after
     that (plus transport slack) is unverified, and the deadline is checked
     before *every* `0xF8` is applied: a host that stops reading for longer
     than the deadline settles everything it held. The last window before a
     node goes quiet ends this way. So does a genuine window just before a
     run of clear-only windows: its tag rides on to the next window that
     carries secured packets, so its verdict can come later than 2W-1
     periods, and the deadline has already settled those packets as
     unverified. That fails safe - genuine data marked unverified, never a
     forgery marked verified - and costs about what the clear run already
     costs (the table above).
  4. Pending packets are settled as unverified on `CHANNEL_CLOSED`, on the
     host's own `0xF3` for the channel, on its own `0xF1` for the channel
     unless it knows that tuple is already installed, and on reset - and so
     is whatever is pending when the **first** `0xF8` after any of these (or
     after the host starts listening) arrives. An identical `0xF1` throws no
     window away and spends no `seq` (above), so flushing on it only marks
     genuine packets unverified and spends the next genuine verdict on the
     baseline. Flush on a `0xF1` that changes the switches, W or the page
     range, and on one sent while the installed tuple is uncertain - a retry
     of a `0xF1` never seen answered, which may or may not have changed it.
     The first `0xF8` after a flush only sets the `seq` baseline and binds
     nothing: a forged packet pumped just before the
     host's `0xF3` lost its window when the firmware discarded it, so no
     `unverified` will ever come for it, and it may reach the host after the
     flush. A host using `0xF8` must not filter `EVENT_CHANNEL_CLOSED`
     (`0x07`) with `MESG_EVENT_FILTER_CONFIG` (`0x79`).
- **The firmware judges a window only by a closing window after it and less
  than 256 counters on.** Normally that is the next window; windows that
  carried only clear pages are skipped by the sender's tag (above), so
  adjacency itself can't be required. A window judged by a closing window at
  or behind it (a reopen), or 256 or more counters on, is `unverified`, for
  the event and the drop policy alike. Without that check, a window left
  pending and a quiet gap of 128 periods or more let a forger send W packets
  whose counter byte aliases the pending window 256 counters on, carrying the
  captured tag bytes of the window that followed it; the tag matched and the
  forged packets were followed at once by `verified`. A
  channel close or open also discards the receive windows, the drop-policy
  holds and the not-yet-pumped packets of every keyed channel - opted in to
  `0xF8` or not - keeping its replay floor, so a window can't stay pending
  across one.
- A host that wants per-packet trust holds each covered packet until it is
  resolved; one that wants no latency uses the data at once and treats the
  event as an alarm. Either way, a forged window is now visible as a forged
  window rather than only as a counter.
- Without bit 4 nothing is sent, and the byte stream is identical to a build
  without the event.
- `0xF1` bit 2 is the drop-vs-deliver policy (default: deliver), and `0xF4`
  reports window verdict counters, so a host that takes no events still has an
  auditable stream.

This replaces an earlier promise that every secured delivery would carry its
own verdict flag, which the implementation never did: the verdict was recorded
and counted, and a forged secured page reached the host as an ordinary
`BROADCAST_DATA` (security review 2026-11-13, item 3).

**`X_AUTH` is not bypassable by message type.** The transform governs broadcast,
and on a secured channel a *non-broadcast* frame — acknowledged data, a burst —
carrying a page in the secured range is **dropped and counted**, never
delivered. Without that rule an injector simply sends a secured-range page as
acknowledged data, skips the MAC machinery entirely, and is delivered as
implicitly trusted data. Nor by how the frame was heard: the frame that
acquires or re-acquires a channel from its search, and every frame a
background-scan channel hears (a scan never leaves its search), take the same
receive path as a tracked broadcast, by their own message type: an acquiring
frame sent as acknowledged data falls under the rule above. Under `X_CONF`
they arrive decrypted and under `X_AUTH` they are judged, and held under
`DROP_UNVER`, like any other packet; a held frame is released with its own
sender ID and RSSI (security review 2026-11-14, item 1). The firmware
remembers the sender of only the last eight frames the search held: a frame
released later than that goes up under the channel's own ID and without RSSI.
At W of 5 or more under `DROP_UNVER` that is routine, since a window is
released only after the next one completes. A frame is matched to its sender
by its full 64-bit receive time, and a stack reset forgets every sender, so a
delivery never takes another frame's sender (review 2026-12-04).

**What a key on a background scan gives.** A scan is not refused a key, but
under `X_AUTH` it is of little use:

- A scan rarely hears every packet of a window and the next one, so it rarely
  completes a window. Under `DROP_UNVER` it delivers essentially nothing in the
  secured range; under the deliver policy everything in the secured range is
  unverified.
- Every frame the scan hears shares the channel's one window state. Another
  device's page in the secured range (the same device number, with a different
  device or transmission type, which the scan's wildcard admits) is absorbed
  into the sender's windows and breaks or closes them. That is a denial of
  service, not a forgery: what it sends verifies no more often than any
  keyless injection, one 2^-8W chance per judgement, and judgements are
  rationed (next item).
- A scan hears every frame on its RF channel, not one per slot, and a closed
  window can be reopened and judged again. Unchecked, an injector offered a
  new guess at a window's tag with every window it sent: a chain of 2-frame
  windows, each a 16-bit guess at the one before, cost about 2^16 x 2 =
  131,000 frames, minutes at air rate, against the 9.1 hours of section 7.5
  (security review 2026-11-22). So every keyed channel, scan or tracked,
  budgets its failed judgements: at most one per W channel periods of receive
  time, after one spare. That is the rate one frame per slot imposes on a
  tracked channel anyway, so the budget never binds there, and section 7.5's
  bound holds on a scan too. Only a comparison that ran and failed is
  charged; a genuine stream fails one only when a whole window is lost, at
  most once per 2W periods, so it never meets the budget. (The budget's
  clock is the low 32 bits of the microsecond clock; every judgement keeps
  it fresh, so only the first judgement after a silence of a whole 71.6
  minutes, or the first since the key was installed, can find a stale value
  that reads as spent, and that costs one window.) While an injector
  keeps the budget spent, a window closes `unverified` without its tag being
  compared, genuine windows included (counted in `0xF4` [14..15] like any
  other): a denial of service, and no more than the same injector already
  had by breaking the windows with its own frames.
- The key outlives a close, and a closed channel may be given a wildcard
  device number before it reopens. A keyed scan with a wildcard device number
  takes every device's secured-range pages into that one key and window
  state.

`X_CONF` alone works on a scan as on any channel: each page is decrypted on
its own.

**Non-broadcast traffic is otherwise outside the secured stream.** The rule
above is the whole of it inbound: acknowledged data and bursts on a secured
channel are not authenticated. A page outside the secured range passes through
as ordinary data, and burst continuation packets carry no page number, so they
are never checked at all. A host must treat both as unauthenticated. Outbound,
a secured master refuses host acknowledged data and bursts
(`radiant_ant_acknowledge_message_tx()` and `radiant_ant_burst_tx()` return
`CHANNEL_IN_WRONG_STATE` and nothing goes on air), because sending the host's
plaintext beside the protected stream would look like protected traffic and is
not. A secured slave is not restricted: a receiver's acknowledged data (page
requests, FE-C control) is its own traffic, not the secured stream (security
review 2026-11-13, item 11). The same holds in the other order: 0xF2
(`radiant_ant_sec_key_set()`) returns `CHANNEL_IN_WRONG_STATE` on a master with host
acknowledged data or a burst still in flight, which was accepted in the clear
and would otherwise go out in the clear after the key landed; the host retries
once the transfer completes. A key installed by pairing (section 7.4) is
outside that check, since pairing runs its own acknowledged exchange on the
channel (review 2026-11-14, item 4). `0xF1` (`radiant_ant_sec_config()`) follows the
same rule: on a master, a `0xF1` that changes the switches, W or the page range
returns `CHANNEL_IN_WRONG_STATE`, with nothing changed, while host acknowledged
data or a burst is in flight or the master is answering a slave's burst. A
channel is only secured once `0xF1` sets a switch, so without this a transfer
accepted under the old policy would go out after the new one was acknowledged.
An identical `0xF1` and any `0xF1` to a slave are never refused (review
2026-11-17, item 2; section 3.5 has what a change does to the air).

### 3.3 The pinned block layouts

Two implementations that differ here do not interoperate and the difference is
invisible until it is a field failure, so both blocks are pinned to the byte.

```
nonce_block = epoch[4 LE] || devnum[2 LE] || counter[2 LE] || dom || 0x00 x7
                dom = 0x01 CTR keystream | 0x02 spread MAC | 0x03 descriptor MAC
                (also allocated: 0x04 compat MAC, 0x05 telemetry command,
                 0x06 enrolment wrap, 0x07 provenance MAC - sections 11, 12)

kdf_block   = 0x01 || label || 0x00 || epoch[4 LE] || base_devnum[2 LE] || 0x0080
                label = "enc" | "auth" | "id" | "cmd"
```

- **The domain byte at position 8 is what stops a keystream block and a MAC
  block ever coinciding.** The first draft omitted it, and the omission is the
  kind that produces a scheme which passes every test and leaks the tag key.
- The nonce is a **full 16 bytes**, because AES-CTR consumes 16-byte blocks.
  Stating "the nonce is 8 bytes" and leaving the rest to the implementer is how
  two implementations end up with different keystreams.
- `counter` in `nonce_block` is the 16-bit slot index within the epoch. Byte
  `[1]` on the air is its low 8 bits; the high 8 bits are reconstructed from
  time (section 3.1).
- **`base_devnum` is the device number fixed at provisioning time**, not the
  current on-air one. On a Tier 2 node (section 4) it does *not* re-roll, and a
  receiver knows it from pairing rather than from the air. Binding it into the
  KDF gives each sensor under a shared household root its own keys. The nonce
  already carries the current on-air `devnum`, so this is a defence against a
  16-bit device-number collision inside a shared-root household, not the primary
  uniqueness mechanism.
- The epoch-less `"id"` label uses **`epoch = 0`** in `kdf_block`.
- `0x0080` is the SP 800-108 output length in bits, big-endian, as that
  specification requires.

### 3.4 The key hierarchy: one root per channel

The first draft named `K_id`, `K_master` and `K_cmd` plus two derived keys, with
no stated hierarchy, and no sentence anywhere saying how many bytes a pairing
transfers. Pinned:

```
one 16-byte root per channel, K_root

K_enc  = KDF(K_root, "enc"  || epoch)      X_CONF keystream
K_auth = KDF(K_root, "auth" || epoch)      X_AUTH spread tag, descriptor auth frame
K_id   = KDF(K_root, "id")                 identity resolution (epoch = 0)
K_cmd  = KDF(K_root, "cmd"  || epoch)      reliable-command page, not v1
```

`0xF2 SET_KEY` installs **exactly one 16-byte value**, and everything else is
derived. Keys are write-only: there is no read arm for `0xF2` anywhere, and
`MESG_REQUEST` for `0xF2` answers `RADIANT_WIRE_INVALID_MESSAGE`. Keys and every derived
value are wiped on reset.

### 3.5 The epoch, the reboot rule, and the counter wrap

The epoch is a 32-bit key-rotation clock. It is no longer `floor(t / 128 s)`:
nothing rotates continuously any more, so the epoch advances only when something
makes it advance.

**A reboot must advance the epoch, and this gates both switches.** The nonce is
`epoch || devnum || counter`, and a node that reboots mid-epoch and restarts its
counter from zero **reuses keystream**. With the plaintext schema broadcast in
the clear on the descriptor, that is not a weakening — it is total recovery of
both plaintexts. The same reboot also makes `K_auth` and every recorded
`(packet, tag)` pair from the previous session valid again, which is a full
replay against an `X_AUTH`-only channel. So the rule covers both switches, not
just `X_CONF`:

> **No transform enables until the host has set an epoch with `0xF3`, and `0xF3`
> rejects any epoch <= the current one.**

**Until then the channel fails closed, not open.** A channel is *keyed* once it
has a root (`0xF2`) and `X_CONF` or `X_AUTH` is switched on (`0xF1`), and
*armed* once it is keyed and has an epoch. Keyed but not armed is *pending*,
and a pending channel withholds every secured-range page it would transmit
(`radiant_sec_tx_transform()` returns `RADIANT_SEC_EUNARMED` and the slot goes
out with nothing in it) and drops every secured-range page it receives
(counted in `0xF4` `dropped_policy`). Neither direction passes a secured page
in the clear, and nothing is acknowledged from the host's plaintext buffer.
Pages outside the secured range (the descriptor and the common pages) travel
as they do on an armed channel. A host sees which state a channel is in at
`0xF4` `[30]`: bit 0 keyed, bit 1 armed.

The host sequence is therefore `0xF2`, `0xF1`, `0xF3`, and a channel opened
before the `0xF3` stays silent on its secured pages until it arrives. Later
`0xF2`s on a live channel do one of two things:

- **The same root again** (compared by a key check value, `CMAC(root, 0^16)`,
  computed only inside `set_key` and never stored or reported) **is a no-op.**
  The channel stays armed under its epoch, its windows and replay floor stay,
  and an epoch authority that follows it keeps following it. An idempotent
  re-send is neither a gap in the stream nor a reset of the gate above: an
  older or equal `0xF3` after it is still refused.
- **A different root** (or the same root under a different channel device
  number, which changes every derived key) **makes the channel pending** until
  the next `0xF3`, drops anything still queued under the old root, and resets
  the epoch gate, so that `0xF3` may carry any epoch. That is **not** the same
  as "no nonce under the new keys has been used": root A, then B, then A again
  (or number X, then Y, then X) is back on A's keys with the gate open, and
  `0xF3` accepts an epoch A already used. Only the epoch authority's persisted
  floor (below) closes that. The new root is imported before the old one is
  destroyed, so a rekey whose import fails (an opaque backend's full key store)
  changes nothing and leaves the channel on its old root (review 2026-11-22).
- **Compat** (`radiant_sec_compat_set_key()`) follows both rules. The on-air
  device number restarts at the provisioning one with every root actually
  installed (a same-root re-send keeps a moved one), and an install that fails
  once the old root is destroyed leaves the channel unkeyed rather than half on
  each root. A real rekey also drops the receive verdict and the Tier I / Tier
  II freshness state (review 2026-11-17, item 5), so a pinned stream reads
  UNVERIFIED until new-identity evidence verifies; a same-root re-send keeps
  them.

**A policy change takes effect before `0xF1` answers** (review 2026-11-17,
item 2). A master builds its next slot up to a period ahead, and that slot's
bytes are also what it acknowledges with. Until this fix a `0xF1` that switched
`X_CONF` on, added it to `X_AUTH` or widened the page range left the slot
already built in place, so the old policy's bytes (often the host's plaintext)
went on the air after the host had been told the change was made, and an
acknowledgement in between carried them too. Now a `0xF1` that changes the
switches, W or the range on a master takes back the staged slot and the
acknowledgement payload, under the same interrupt lock that installs the
policy, before it answers. That slot is then withheld, not rebuilt: its index
already has bytes, and rebuilding it would put a second ciphertext under one
nonce. The next slot is built under the new policy. A change therefore costs at
most one silent slot (two when the period is under 50 ms, the pump's
interval), and no slot index is ever used twice. The boundary is a frame
already on the air when the `0xF1` lands. The nRF backend stops the radio on
the spot, cutting that frame short. The TI backend's `RF_flushCmd` is
asynchronous and the frame may complete; this is unmeasured on TI. An
identical `0xF1` takes nothing back, and a slave's is not restricted: a
receiver stages no secured slot. A master busy with a transfer is refused (see
"Non-broadcast traffic", section 3.2). This is unconditional, by owner decision
(2026-11-17): no Kconfig symbol or wire option lets the old policy's frame
through. A node that wants plaintext beside protected pages has two ways to
get it: put those pages outside the secured range, or use `X_AUTH` alone.

**A receiver drops what it heard under the old policy or epoch** (review
2026-11-21). The radio interrupt queues each secured page for the pump with
only its channel and timestamp. A `0xF1` that changes the policy, and every
accepted `0xF3`, now empties that channel's queue along with its windows,
under the queue's own lock. Before the fix the pump read a page heard under
the old epoch with the new key, and under `X_CONF` alone it reached the host
as a bogus measurement. An identical `0xF1` and a refused `0xF3` keep the
queue.

**A rekey takes back the old key's slot before `0xF2` answers** (review
2026-11-20, item C). The staged slot and the acknowledgement payload of a
keyed, secured master are ciphertext under the old root's keys: readable, and
under `X_AUTH` verifiable, by whoever holds that root, which a rekey is often
meant to revoke. A `0xF2` that installs a different root (or a different base
device number) on such a master now takes both back the same way, before the
old root is destroyed and before it answers. The new root leaves the channel
pending, so nothing more goes out in the secured range until the `0xF3` that
follows. A `0xF2` re-sending the root already installed takes nothing back. A
slave, a master with no switch on (its slot is plaintext the policy already
allows) and the pairing exchange, which installs its keys inside its own
exchange on the channel, are left alone. The busy refusal comes first, so a
refused `0xF2` changes nothing. The boundary is the same as for `0xF1`: a frame
already on the air is cut short on nRF, and the TI backend's asynchronous
`RF_flushCmd` may let it complete.

**The host is the authority for the roots it installs** (owner, 2026-11-16).
`0xF2` and `0xF3` do not check one channel against another. A host that keys
two live channels with one root and one base device number and gives them the
same epoch puts both on the same (root, epoch, device number), which is the
two-time pad the node's arm guard exists to stop, and the firmware does not
refuse it. Only a node arm is guarded (`RADIANT_NODE_IDENT_EBUSY`, section 3.5 below).
The host supplies the root and the plaintext, so only a faulty host reaches
this; a check would cost security text for no protection against an attacker.
**A host must give every live channel a distinct root or a distinct base
device number.**

That rejection is enforceable only while a channel keeps its root and its base
device number. A SYSTEM_RESET wipes the keys and state, an unassign releases the
context, and a `0xF2` with a different root or number reopens the gate (see the
bullets above), so A -> B -> A accepts an epoch already used under A, inside one
power cycle as well as across one. The firmware keeps no record across those
three events (a RAM table of key check value, number and highest epoch was
considered in review 2026-11-22 and not built). The obligation therefore sits
with the **epoch authority** —
the host, or the node application — and is normative: *persist the last epoch
**used** and issue only epochs strictly greater than it.* "Used" is not
"issued": a counter wrap (below) moves the channel to the next epoch with no
`0xF3`, so the epoch to stay above is the one `0xF4` reports at `[6..9]`, wraps
included. An authority that persisted only what it issued hands the next boot
the epoch the last wrap already used, with the counter back at zero: the same
keystream. The recommended discharge, wherever a clock exists, is to define the
epoch as **coarse real time**, minutes since a fixed RadiANT date, and it
composes with the time-derived counter of section 3.1 because `0xF3` carries
microseconds-into-epoch as well as the ordinal. A clock alone is not enough:
two boots inside the same minute read the same epoch, so a clocked authority
still keeps the floor below. Raw `0xF3` stays available for clockless hosts.
NVM epoch ratcheting inside `radiant` is deferred; `radiant` supplies the two
mechanisms an authority needs instead.

**The reservation scheme (the hostless node, `radiant_node_ident.c`).** The node
persists `N`, the next epoch nobody has used, beside its boot counter. At boot
it takes `E = max(N, boot counter, wall-clock minutes)`, persists `N = E + 2`
with a confirmed write **before** `E` reaches `radiant`, and arms the channel
with an **epoch ceiling** of `E + 1`
(`radiant_sec_set_epoch_ceiling()`, and the compat equivalent). The first wrap
therefore has an epoch already reserved for it, and a crash right after that
wrap is covered: the next boot starts at `E + 2`. Each advance on a channel
that carries a ceiling calls the weak hook `radiant_sec_epoch_advanced()` (on
the spread-MAC surface, TX and RX alike; compat has
`radiant_sec_compat_epoch_advanced()`, which fires on TX and on a receiver's
epoch moves, and a compat context that has transmitted refuses compat RX
outright, so a reflected Tier I page cannot move its epoch). The node's
override only queues a work item, which persists `N = e + 2` and then raises
the ceiling to `e + 1`. A wrap that would pass the ceiling is refused and
secured TX is **withheld**; the refusal calls `radiant_sec_epoch_wanted()`
(compat: `radiant_sec_compat_epoch_wanted()`) with the epoch it needs, so a
catch-up of several wraps after a long silence is reserved the same way
(`N = wanted + 1`, ceiling raised to it) and TX resumes at the first slot
after the persist and the raise land; this
is not the permanent `tx_spent` state that exhausting the headroom causes. The
work item has one whole wrap to land, about 4.5 h at 4 Hz (at least 18 h on
compat, 15 days at T = 20 s), and a write that never lands fails closed
(retried with backoff, capped at 30 s). A store that **loses** `N` is refused,
not migrated (security review 2026-11-22): a flash fault can make a record read
as absent rather than as an error, and the boot counter alone is about `N / 2`,
an epoch already used. So once a store carries the format marker (written after
every other record), a boot that finds no `N` - or any other identity record
missing - returns `RADIANT_NODE_IDENT_EIO` and arms nothing; only a store an
older image wrote, with no marker, takes the boot counter as its floor, and
that boot writes `N` and the marker. `radiant_node_ident_wipe()` and a reboot
recover (a new identity, so no epoch under the old one is reused); the record
table is in `radiant_node_ident.c`.

Three rules keep the following honest. While the node follows a channel (it
carries a ceiling), `radiant` refuses anyone else's `set_epoch` there: a host
`0xF3` under the node's root would run wraps nobody reserved, and the next boot
could issue one of them again, so it is answered `CHANNEL_IN_WRONG_STATE`. A
different root (`set_key`) or a release ends the following. Re-sending the
node's own root does not: it is a no-op, so it is no way round the refusal.
Once the following ends, the hooks stop
firing there, and the work item only ever *raises* an existing ceiling (a
compare-and-swap, so it cannot re-follow a channel a re-key just let go). Only
the first arm of each kind in a boot gets `E`: every later arm, whether the
same channel again or another under the same root, takes the next unused epoch
once its reservation is durable, so no arm restarts the counter under an epoch
already used. And channels live at the same time must differ in root key or
base device number, because a wrap on one may reach an epoch a later arm took:
with `A` armed at `E`, a later arm `B` takes `E + 2`, its reservation raises
`A`'s ceiling to `E + 3`, and `A`'s second wrap lands on `E + 2`; a channel a
host epoched at `E` collides with no wrap at all. The node enforces this
(review 2026-11-14 item 2): an arm is refused (`RADIANT_NODE_IDENT_EBUSY`) while
another channel of the same kind is running (an epoch set or the node's
ceiling carried, whoever set it) under the same root (compared by key check
value) and the same base device number. A channel keyed with no epoch yet does
not count. Channels that differ in root or number are allowed, so several
secured sensors run at once. The conflict ends when the other channel is
released, which means unassigned (`radiant_ant_channel_unassign()` calls
`radiant_sec_channel_release()` and `radiant_sec_compat_channel_release()`; a
closed but still assigned channel keeps blocking) or a SYSTEM_RESET (which
calls `radiant_sec_reset()` and `radiant_sec_compat_reset()`), or when a host
replaces its root. Two live channels
under one root and one device number (two device types on one Tier 0 number, say) stay refused:
allowing them would need the device type in the key derivation or the nonce,
which v1 does not have. The same floor stops a same-minute
wall-clock reboot reusing an epoch. Epochs step by about 2 per boot, so
forward searches (compat's, the descriptor's 16-epoch span) still find them;
a scheme that spaced boots far apart, such as `boot_counter << 12`, would not.
Flash cost: one extra write per boot and about one per wrap, about 5 a day at
4 Hz continuous.

**A counter wrap advances the epoch by 1, on both sides.** The 16-bit counter
was sized against 128-second epochs, where it could not wrap. With the epoch
advancing only on reboot and on host command, it wraps after about 4.5 hours at
4 Hz and about 2.3 hours at 8 Hz — reintroducing, inside one session, exactly
the two-time pad the reboot rule exists to prevent. The receiver absorbs this
for free, because its time-derived index already carries the high bits:

```
epoch_delta = expected_index >> 16
counter     = expected_index & 0xFFFF
```

`65536` is divisible by every legal W, so window alignment survives the wrap
untouched. `0xF3` rejects epochs close to `0xFFFFFFFF` so that a wrap always has
headroom.

**`0xF3` refuses a phase it cannot represent** (review 2026-11-17 item 3): more
than `INT32_MAX` channel periods, or one whose whole wraps (`phase / 65536`
periods) would carry the epoch past that headroom, so `epoch + wraps` must
itself be an epoch `0xF3` would accept. The refusal comes before anything is
written, and is `RADIANT_WIRE_INVALID_PARAMETER_PROVIDED`. Until then such a phase was
accepted and clamped. An accepted phase's wraps are not folded into the epoch
at `0xF3`: the first packet a receiver resolves, or the first slot a master
builds, advances them as it would after a long silence. Folding them at `0xF3`
would lose the ±128-period tolerance when the phase lands near a wrap.
`tools/ant_sec.py` refuses a phase of 2^52 µs or more before sending it, which
is past the firmware's bound at every period.

### 3.6 What the counter is, exactly, and where the invariant does not hold

Two definitions of "the counter" were in circulation — a packet index within the
epoch, and a free-running loss detector — and they are not compatible. Pinned:
**the counter is the slot index within the current epoch, and it resets to
zero when the epoch advances.** Slot, not packet: it advances on every slot of
the channel, transmitted or not, secured or clear (section 3.1). A loss detector
built on it must handle the epoch reset, which is cheap because the receiver is
told the epoch, and must subtract the clear pages it heard between two data
pages (`docs/radiant-telemetry.md` section 6).

And the byte-`[1]`-is-a-counter invariant has two documented exceptions, which
the first draft did not admit: **the descriptor's byte `[1]` is a frame index**,
and the ANT+ common pages `0x50`/`0x51`/`0x52` are byte-exact ANT+ layouts with
no counter at all. Neither is in the secured page range, neither is encrypted,
and neither carries a spread tag — which is why the secured page range is
bounded away from both (section 5.5).

### 3.7 `X_PRIV` is withdrawn, and here is why it must not be re-proposed

The first draft specified a third switch: `devnum_e = trunc16(HMAC(K_id, epoch))`
with `epoch = floor(t / 128 s)`, rotating the device number continuously. It is
withdrawn as a **decision**, not a deferral.

It could not deliver the unlinkability it claimed:

- **Rotation breaks standard receivers**, so it is usable only on RadiANT-only
  device types — whose population is approximately zero. A rotating node is a
  category of one, and an anonymity set of one is not an anonymity set.
- Device type and transmission type **must stay fixed** for hardware filtering.
- Period, RF channel and schema are announced in the descriptor and are stable
  across a boundary.
- The event counter links across a boundary by `+1`, and timing phase is
  continuous through it.
- `floor(t / 128 s)` makes **every node rotate on the same global tick**, which
  is both a correlated demand spike and a linkage signal.
- Descriptor INFO bit 3 announced "I rotate" **in the clear**.
- Below about 1 Hz it cannot work at all: a clockless receiver's only epoch
  source is the descriptor, which arrives every 121 messages — 3.8 epochs at
  0.25 Hz.

And its cost was the whole of the address path: the dual-filter guard window
consuming both nRF address BASEs and blocking merged RX windows, the device ID
inclusion/exclusion list never matching again, a stale device number snapshotted
into every transfer, one dead seen-cache entry per epoch, roughly 675 phantom
devices per node per day in `tools/ant_scan.py`, and a monotone-clock
requirement a coin cell can only meet with flash writes.

**Descriptor INFO bit 3 stays reserved-must-be-zero** rather than being
documented as a rotation flag, and the descriptor's epoch field stays reserved.
Announcing a privacy posture is itself a leak, and reserving the bit keeps the
door open at zero format cost: revisiting this later is a format-compatible
change rather than a break.

### 3.8 v2, named and not specified: non-forgeability among receivers

TESLA-style delayed key disclosure. The sensor MACs packet *i* with `K_i`, and
discloses `K_i` *d* packets later; `K_i` comes from a hash chain so a receiver
can verify the disclosure against a previously authenticated element. Receivers
verify retroactively and **cannot forge**, because they learn the key only after
the window in which it would have been useful has closed.

Named here so the reserved transform-flag bit (descriptor frame 0, bit 4) and
the reserved page range `0x20-0x2F` are visibly for something. Not specified in
v1, and it is the eventual fix for limit 7.2.

---

## 4. Identity: what replaces `X_PRIV`

The cost curve of identity rotation has a cliff in it, and the cliff is
**mid-session rotation**:

| Rotation trigger | Link-layer cost | Receiver re-pairs? |
|---|---|---|
| Never (ANT+ today: a factory serial) | — | no |
| **First boot only — random, then stable** | **none** | **no** |
| Explicit user action (button, host command, factory reset) | none | yes, and the user asked for it |
| Every power-up | none | yes, every session |
| Every 128 s (`X_PRIV`) | address path, search, RX filters, scheduler, ID lists, seen cache, transfer snapshot, epoch clock, NVM ratchet | yes, constantly |

Everything above the last row is free, because **a rotation never happens while
a channel is open.** Section 3.7 lists what crossing that line costs.

### Tier 0 — random at first boot, stable thereafter. On by default

A RadiANT node derives its 16-bit device number randomly at first provisioning
and persists it. This is not a security feature; it is a correction. The number
stops being a factory serial that ties the node to a purchase record, a
warranty, or a previous owner. Sell or gift the sensor and it is genuinely a
different device.

**Zero UX change — no receiver ever loses a sensor**, which is the whole reason
this is the default. It is also not `radiant` code: device numbers are set
by the host (`MESG_SET_CHANNEL_ID`) or by the node application, so this is a
provisioning rule in `docs/profile-registry.md` plus `tools/` and `sim/`
support.

It applies to **ANT+ compatible device types too**, which is the population with
a real anonymity set. Note the 16-bit birthday bound: collisions become likely
around 300 devices in range, which is a constraint ANT+ already lives with.

### Tier 1 — re-roll on explicit user action. Opt-in, off by default

A button, a host command, or a factory reset. Receivers must re-pair, but the
user just asked for a new identity, so the loss is expected rather than
mysterious. This is the tier that covers "I am selling this" and "I am going
somewhere I would rather not be logged". On a hostless node the mechanism is
`radiant_node_ident_wipe()` followed by a reboot, which self-provisions a new
`K_dev` (ADR 0020); a product wires its own trigger to it. The wipe deletes
the records but does not erase them: on NVS the old `K_dev` stays in flash
until garbage collection reclaims its sector, so a flash dump after a wipe
can still recover it. For "I am selling this", the product must also erase
the storage partition, which takes Bluetooth bonds and Matter fabrics too.
Clearing the store is not erasing it either: on nRF54L RRAM, `zms_clear()`
writes fresh sector headers and leaves the old records in place. The
`apps/dongle_thread` bridge's factory reset (hold `sw0` for 30 s,
`src/factory_reset.h`) clears the store and then erases the whole partition,
so its pairings, fabrics and Thread credentials do not survive in a dump.

### Tier 2 — re-roll at every power-up. Opt-in, off by default, RadiANT device types only

This is the tier that answers the stalking case: a worn strap power-cycles
between rides, so a receiver planted near your house sees a different node each
time. It is also the tier that **silently loses sensors**, and that cost is
written down here rather than discovered:

- A **standard** receiver — Zwift, a Garmin head unit — must re-pair every
  session. This is stated plainly in the Kconfig help and in `docs/testing.md`.
  It is the reason Tier 2 is off by default and will stay a minority setting.
- A **RadiANT** receiver holding the key does **not** re-pair, and that is what
  makes Tier 2 tolerable at all. It wildcard-searches its device type, hears any
  candidate node, and confirms identity *cryptographically*: does `X_AUTH`
  verify under my key? "Which sensor is this" is answered by the MAC rather than
  by a number.

  Strictly, it is answered by the MAC's **key group**. A household sharing one
  root across two same-type sensors cannot tell them apart this way, so provision
  a per-sensor root where that distinction matters (section 3.3's `base_devnum`
  binding is what makes per-sensor roots cheap).

  This costs **nothing new**. It reuses `X_AUTH` and the ordinary search path,
  with no epoch, no guard window, no filter pressure and no scheduler changes,
  because resolution happens **once at acquisition** instead of every 128
  seconds.

  The implementation is one entry point, `radiant_sec_try_devnum()`: it sets the
  candidate's on-air device number and clears the receive window state, because
  a window half filled under the previous candidate and closed under this one
  produces an unverified verdict that says nothing about either. It re-derives
  **no key** — `base_devnum` is fixed at provisioning and does not re-roll — so
  a trial costs one nonce block per packet. The caller drives the ordinary
  search, calls it per candidate, and watches for `VERIFIED`.

  **The trial must be able to answer no.** A receiver that verified whatever it
  heard would "re-acquire" the first stranger to walk past, which is worse than
  re-pairing because it is silent. Both directions are asserted in
  `radiant/tests/src/test_sec.c`, along with a refusal to start a trial
  before the epoch is known — with no epoch nothing can verify, so such a trial
  would report "not my sensor" about every candidate including the right one.

This is the same insight BLE reached with *resolvable* private addresses rather
than merely random ones — but resolution at power-up granularity is vastly
cheaper than at epoch granularity, and that price difference is the entire
argument.

---

## 5. Rules that follow from open-by-default

### 5.1 Per channel, not per device

A node may broadcast heart rate in the clear on one channel and something
protected on another. The switches are per-channel state.

ANT already has per-channel encryption semantics
(`ant_crypto_channel_enable(channel, ...)`), so this matches the existing API
shape rather than inventing one — which also means the host-side messages in
section 9 take a channel number, like every other configuration message.

### 5.2 The descriptor page stays in the clear

Even when data pages do not.

Otherwise a protected node is indistinguishable from noise: it cannot be
enumerated, `tools/ant_scan.py` reports a silent hole rather than a device it
cannot read, and the operator has no way to tell a working encrypted node from
a dead one.

**Descriptor encryption is refused in v1.** It is underspecified rather than
merely unbuilt: the descriptor has no counter — byte `[1]` is a frame index —
so it has no nonce, and section 3.1's time-derived reconstruction has nothing to
reconstruct. `0xF1` bit 3 returns `RADIANT_WIRE_INVALID_PARAMETER_PROVIDED`. The
descriptor's transform bit 5 stays reserved for the version that specifies it,
and the cost it will have to state is unchanged: **the node becomes
undiscoverable to anything without the key.**

### 5.3 The descriptor is authenticated, or the MAC protects the wrong thing

The descriptor is unauthenticated in every configuration of the first draft, and
it carries the epoch, W, the transform flags, and every field's offset and
scale. Forging one descriptor frame yields **wrong readings from correctly
MAC'd packets** — the tag verifies and the numbers are still a lie.

So: a **descriptor authentication frame**, the last frame of the descriptor set,
mandatory whenever any transform bit is set.

The tag only helps if a receiver demands it. A set that drops every transform
bit carries no tag to fail, so **a receiver holding the key refuses any set
without X_CONF or X_AUTH** — wholly plain, or reserved bits only:
`radiant_profile_desc_rx_take_auth()` returns `-EBADMSG`, keeps the node's
identity, and marks the result so that `radiant_profile_desc_may_decode_data()`
refuses its data. Otherwise a peer without the key sends a plain set under the
genuine schema id and the receiver reads genuine, correctly MAC'd data pages
through the forged schema (security review 2026-11-22). A plain node is
received with the keyless `radiant_profile_desc_rx_take()`; whether a node is
keyed is the receiver's provisioning decision, never the set's.

```
[0]    0x00                        page number, like every descriptor frame
[1]    (index << 4) | (count - 1)  frame index, like every descriptor frame
[2..7] the first 6 bytes of CMAC(K_auth, msg), where

       K_auth = KDF(K_root, "auth", epoch, base_devnum)   (the spread MAC's key)
       msg    = nonce_block(epoch, devnum, counter = schema_id, dom = 0x03)
                || bodies
       bodies = bytes [2..7] of frames 0 .. n-2 of this set, in frame order,
                exactly as transmitted
```

The construction is pinned to the reading that matches the other MACs, with the
domain byte in the first block (section 3.3's nonce block). `epoch` is the
**real** epoch even when descriptor frame 1 shows zero (frame 1 carries the
epoch only when it is coarse real time — `docs/radiant-telemetry.md` section 6,
TODO item 4). `devnum` is the on-air device number as in the nonce;
`base_devnum` is the provisioned one as in the KDF, the split `radiant_sec.c`'s
`derive_keys()` already uses. Domain `0x03` separates it from the spread MAC
under the same K_auth. The bodies fix the shape of the set, so adding, dropping
or reordering a frame breaks the tag.

It costs **one slot in 121** and **zero data-page bytes**, and it is
implemented: `radiant_profile_desc_encode_auth()`, `radiant_profile_desc_auth_verify()`,
`radiant_profile_desc_auth_find_epoch()` and `radiant_profile_desc_rx_take_auth()` in
`radiant/src/profiles/radiant_profile_telemetry.c`, `radiant_profile_sched_init_auth()` and
`radiant_profile_sched_reseal()` in `radiant_profile_sched.c`, `desc_auth_tag()` in
`tools/radiant_crypto.py`, with shared vectors in `test_profiles.c` and
`tools/test_ant_pages.py`. The plain encoder still refuses every transform bit,
which keeps "no key, no transform" and keeps the sealed path out of every
standard device. Section 7.6 states what it does and does not stop; section 5.6
its cost.

### 5.4 The common pages leak more than the device number ever did, and that is fixable in one rule

**This is the highest-value item in the whole privacy discussion, it is
independent of every switch and every identity tier, and it is one rule.**

- **Page 81 broadcasts a 32-bit globally unique serial number in the clear,
  every 30 seconds or so.** A 32-bit serial is strictly more identifying than
  the 16-bit device number, it is not affected by any device-number re-roll, and
  it defeats Tier 1 and Tier 2 outright.
- **Page 82 carries a monotone operating-time counter** that survives an
  identity change *and* fingerprints a battery swap.
- Page 80 carries manufacturer, model and hardware revision.

Normative, for any node with a privacy posture — any tier, any switch setting,
including all three off:

> Page 81 is emitted with **`serial = 0xFFFFFFFF`**, the sentinel that
> `tools/ant_pages.py` already documents as "not supplied". **Page 82 is
> suppressed**, or emitted with `operating_time` zeroed. Page 80 reports a
> **generic** manufacturer, model and revision.

A node that re-rolls its device number and keeps broadcasting its serial number
has not changed identity at all; it has added a field.

### 5.5 The secured page range is bounded, and the host cannot unbound it

The transform applies to a host-set contiguous page range, **bounded to
`0x01..0x1F`**, default `0x01..0x0F`. That keeps the descriptor (`0x00`) and the
ANT+ common pages (`0x50`/`0x51`/`0x52`) in the clear **mechanically rather than
by memory**, and it stops a host setting the low bound to `0x00` and making its
own node undiscoverable by accident. A range outside `0x01..0x1F` is refused
with `RADIANT_WIRE_INVALID_PARAMETER_PROVIDED`.

### 5.6 Zero cost when off, asserted rather than intended

All of it compiles out behind Kconfig, mirroring the existing
`CONFIG_ANT_DONGLE_ENCRYPTION` pattern. A plain ANT+ dongle built without the
switches carries no AES code, no key material, no key storage and no
per-channel crypto state competing for RAM with the plain channels.

"Byte-identical on air" is too weak a gate to be worth stating alone: it needs
two boards to observe, it says nothing about flash, and it passes a build
carrying 4 KB of dead security code. The gate is a CI job that builds the same
board twice in one run — at `HEAD` and at the merge base — and asserts that the
`size -A` output is identical section by section, that the defined-symbol set is
unchanged, that no `radiant_sec` symbol exists, and that `.config` contains
`# CONFIG_RADIANT_SEC is not set`. That last check is the one people forget, and
without it the job goes green on the day someone renames the symbol.

The on-air claim is a ztest assertion against the recorded `fake_radio` TX
bodies and RX filters, not a shell script — `radiant/tests/api/src/test_api_sec.c`,
which runs in both a feature-absent and a feature-present scenario so the
comparison means something.

#### What it actually costs when it is on

Measured on `adafruit_feather_nrf52840`, against the same `-DANT_RADIO=core`
build the CI job uses as its reference:

| | text | bss |
|---|---|---|
| `X_AUTH` + `X_CONF` + the `0xF1`–`0xF4` host surface | **+5084 B** | **+5277 B** |
| the same, after review D1-1 (2026-11-06, NCS v3.4.0) | **+5712 B** | **+6301 B** |
| the same, after the verified-only re-anchor and replay floor (2026-11-06, NCS v3.4.0) | **+5720 B** | **+6301 B** |
| the same, after the slot-index counter (TODO item 7, 2026-11-07, NCS v3.4.0) | **+5948 B** | **+6493 B** |
| X25519 and pairing, on top of that | **+2812 B** | +705 B |

The slot-index row was measured against a same-day baseline of the commit before
it, which reproduced +5720 B / +6301 B exactly, so the change's own cost is
**+228 B of text and +192 B of bss**. `radiant_sec_tx_transform` grew from 350 B
to 562 B: it now derives the slot from `t_sync`, applies a wrap of more than
one epoch, and keeps the last slot's bytes for a re-post. The context grew from
536 B to 560 B (+24 B, eight channels): the slot phase (8 B), the last slot's
index and bytes (12 B) and the wrap count, less the 2 B counter they replace,
rounded to the context's 8-byte alignment.

The re-anchor row was measured against a baseline rebuilt at `645eee8`, which
gave **+5560 B**, not the +5712 B recorded for D1-1. Nobody has looked into
the 152 B difference; the commits since D1-1 touch both images. Measured
against that same-day baseline, the fix's own cost is **+160 B of text and
0 B of bss**. `rx_close_window` grew
from 280 B to 488 B because it now does the re-anchor. `radiant_sec_pump` shrank
from 820 B to 752 B because the per-packet re-anchor is gone. The two new
context fields sit in alignment holes, so the context stays at 536 B.

The largest single contributors to text are `radiant_sec_pump` (752 B, the RX
policy engine), `radiant_sec_tx_transform` (562 B), `rx_close_window` (488 B),
`encrypt_block` (344 B) and the AES `sbox` (256 B of rodata). Nothing else
exceeds 250 B (`radiant_sec_cmac_final` is 248 B). The largest single contributor to bss is the ISR-to-pump queue
at 1536 B — `RADIANT_SEC_MAX_CHANNELS` × `RADIANT_SEC_W_MAX` entries.

The second row's bss is the price of a security fix, not drift. Review D1-1
found the drop policy releasing each window on its predecessor's verdict
(section 3.2); holding a window until its own verdict exists needs a second
window buffer per channel - a 536 B context instead of 408 B, so +1024 B at
eight channels. Its text was already 5508 B before the fix (growth since the
first row that nobody recorded); the fix itself is +204 B.

**This section used to claim a 4096 B ceiling, and the feature does not fit in
it.** That number was a starting figure with no measurement behind it, asserted
from the day the Kconfig symbol existed precisely so it would be watched as it
grew. It was watched, it grew, and at the end of the work it was 988 B short.

Raising a ceiling because you hit it is normally the exact failure the gate
exists to prevent, so the reasoning is written down rather than the number
quietly edited: the breakdown above is a block cipher, two modes, a KDF, a
windowing state machine and a serial surface, with no fat in it. The guess was
low; the code is not bloated. The ceilings are now 6144 B of text and 6144 B of
bss for the transforms (bss 7168 B since D1-1, keeping its 867 B of absolute
headroom; text 6656 B since the 2026-11-13 review fixes - the epoch
reservation and master refusal (items 1 and 2) and the `0xF8` window-verdict
event (item 3), which together could not fit the 32 B of headroom left at
f02125a; measurements in `release.yml`), and a
separate 3584 B of text for pairing (4096 B since the 2026-11-13 nonce
commitment, section 7.4: 3940 B measured, breakdown in `release.yml`) — measured
figures with about 20% headroom, and the per-symbol breakdown above is what the
next change gets compared against.

**RAM is now asserted too, and never was before.** "Costs nothing when disabled"
was only ever checked in flash, and this feature turns out to cost more bss than
text. On a 256 KB part that is affordable; a budget nobody checks is how it
stops being affordable.

**`CONFIG_RADIANT_SEC_COMPAT` gets its own budget from the day the symbol
exists**, which is the correction the paragraphs above bought applied to the
next feature rather than only recorded about the last one. Section 11.4's
primitives are three pure functions over the same CMAC seam:

| symbol | text |
|---|---|
| `radiant_sec_compat_tier2_tag` | 132 B |
| `radiant_sec_compat_tier1_tag` | 66 B |
| `radiant_sec_compat_nonce_block` | 30 B |
| **total** | **228 B**, ceiling 288 |

**The linked delta is 0 B today and the CI job says so out loud**, because
nothing calls these yet and the linker never pulls the archive member in. A
ceiling on the linked delta alone would therefore be a gate that cannot fail
until somebody writes a caller, so the compiled object is measured too and that
is the number the 288 B applies to. When the emit and verify entry points land
the ceiling moves — with a per-symbol breakdown and a measurement behind the new
figure, in this table, or it does not move.

**The descriptor authentication frame (section 5.3) costs a standard device
nothing it can see, and a sealed node about 1 KB.** Measured 2026-11-07, NCS
v3.4.0:

| | text | bss/data | time |
|---|---|---|---|
| `apps/hrm_ble`, `apps/treadmill` (nrf54l15dk, `CONFIG_RADIANT_SEC=y`), against the parent commit | **+20 B** | **0 B** | — |
| a sealed node: `radiant_profile_desc_encode_auth` 398, `radiant_profile_desc_auth_tag` 224, `radiant_profile_sched_init_auth` 250, `radiant_profile_sched_reseal` 92, `check_transforms` 38 | **+1002 B** | 0 B | 497 µs per seal (7 frames), 726 µs (16 frames) |
| a keyed receiver: `radiant_profile_desc_auth_tag` 224, `radiant_profile_desc_rx_take_auth` 202, `radiant_profile_desc_auth_find_epoch` 130, `radiant_profile_desc_auth_verify` 78 | **+634 B** | 0 B | one seal's worth per trial epoch, up to 17 |

The standard devices link none of the new symbols (`nm --defined-only`); the
+20 B is `radiant_profile_desc_frame_count()` learning the authentication frame (+8),
`radiant_profile_desc_encode()` (+10) and `radiant_profile_sched_init()` (+2). The shared
encoder body and the init tail are forced inline so the split itself costs the
standard path nothing; a sealed node carries those bodies twice instead, which
is most of `radiant_profile_desc_encode_auth`'s and `radiant_profile_sched_init_auth`'s size.
A sealed node's set lives in the 16-frame buffer every node already has, so
sealing costs no RAM; `radiant_profile_sched_reseal()` uses 128 B of stack for a
scratch copy. Sizes are from the `radiant/tests` image (nRF5340 application
core, `-Os`); the times are that core, 16 calls timed on the 32768 Hz kernel
counter, and include the KDF, the CMAC over at most 106 bytes and the
encoding. A node seals once per epoch change, not per cycle.

2026-11-23, the plain-set refusal (security review 2026-11-22): a keyed
receiver grows by **+34 B** — `radiant_profile_desc_rx_take_auth` +22 and
`radiant_profile_desc_may_decode_data` +12, both measured as a standalone
Cortex-M33 `-Os` object against the parent commit. The standard devices and
every dongle image still link neither symbol (`nm --defined-only`), so the
+20 B row and the dongle's security text gate are unchanged.

---

## 6. Threat model

Stated as such, and stated to be **not the household case**. In a house, the
default open broadcast is correct and none of this should be enabled.

**In scope:**

| Adversary | Capability |
|---|---|
| Passive eavesdropper | Receives every frame in range and reads the payload |
| Passive tracker | Correlates device numbers and serial numbers across sessions, days and locations to follow a person |
| Active injector | Transmits well-formed frames impersonating a sensor, to spoof a reading or drive an actuator |

The bar is **casual snooping, not a nation-state**. Section 7.5's forgery bound
is stated in those terms and accepted in those terms.

**Out of scope:**

- **An authorized receiver.** It holds the group key. This is inherent to
  symmetric one-to-many broadcast and is exactly what the v2 tier exists to
  escape. Any document that claims otherwise is wrong about the mathematics.
- **Jamming.** A 2.4 GHz jammer denies service to every protocol in the band
  and no payload-layer design addresses it.
- **A persistent local observer within one session.** See section 7.1; this is
  what `X_PRIV` claimed and could not deliver.

**The bridge relays the active injector's frames.** `apps/dongle_thread`
republishes ANT+ broadcast as Matter attributes (occupancy, temperature,
humidity, pressure) and as MQTT values. None of that input is authenticated, so
the injector in the table above can set any of those values. A pinned channel
(`radiant-bridge.md` §10.1b) makes this easier: while the real sensor is off it
keeps searching for that sensor's channel ID with no timeout, and acquires the
first transmitter that presents it, with no pairing window and no sign in the
logs. **Do not base locks, alarms or other security automations on bridged
values.** Treat them as comfort and convenience data. `radiant-bridge.md`
§10.1c has the detail.

---

## 7. The honest limits

Stated here rather than discovered during integration.

### 7.1 There is no unlinkability against a persistent local observer

**RadiANT does not offer unlinkability, and says so. It offers an identity that
is not a factory serial and can be re-rolled at will.** That is a real,
defensible property. Claiming unlinkability from a 16-bit field sitting beside a
fixed device type would not have been.

Concretely: an observer who sees you twice inside one session links those two
sightings — a fleet catching you at km 0 and km 100 of one ride, or on entry and
exit from one gym visit. `X_PRIV` would have covered that case and nothing here
does.

Worth noting where *neither* scheme helps: an always-on mains-powered node — a
thermostat, a door sensor — never reboots, so Tier 2 gives it one identity for
months. But a stationary node is trivially linkable by RSSI and by simply always
being there, so continuous rotation buys it nothing either. **The case where the
cheap scheme is weak is the case where the expensive scheme was also useless.**

Category fingerprinting survives everything here: device type and transmission
type must stay fixed because a searching receiver matches on them, so an
observer still learns "a heart-rate sensor is here, and it left at 09:40".
Transmission timing — period and phase — is a second, weaker fingerprint.

**Known gap: a command-only `0x60` node broadcasts its boot counter.** A node
with the reliable-command page and no transform carries a non-zero epoch in
descriptor frame 1 (`docs/radiant-telemetry.md` section 6), and on a hostless
node the epoch is the boot counter (ADR 0009) — the slowly incrementing number
that defeats identity Tier 2, which ADR 0008 removed from the compat beacon and
the handoff page for that reason. A *sealed* node no longer does this: frame 1
carries the epoch only when it is coarse real time, and a keyed receiver
recovers it from the descriptor authentication frame (TODO item 4, decided
2026-11-07). The command-only node has no authentication frame to recover an
epoch from, so it keeps the fingerprint. Recorded, not fixed.

### 7.2 Any keyholder can forge

Symmetric 1:N means `X_AUTH` authenticates **someone holding the group key**,
not the sensor itself. An authorized receiver holds the same key the sensor
does, so it can produce a frame the sensor would have produced. Inherent to
one-to-many symmetric broadcast, and precisely what the v2 TESLA tier exists to
escape.

### 7.3 There is no per-receiver revocation

Cutting one receiver off means **rekeying the sensor and redistributing the new
key to everyone else**. There is no way to exclude one holder of a group key
without changing the group key.

True revocation needs a broadcast-encryption scheme — LKH, subset-difference —
whose per-message overhead is logarithmic in the group size and does not fit an
8-byte payload at any price. That is not a matter of effort; it does not fit.

Fine for a household with three receivers. An operational problem for a team, a
coaching service, or a gym with staff turnover. **Documented, not solved.**

**Section 11's enrolment path makes this gap more visible rather than less, and
that is the right way round.** Adding a receiver is cheap precisely because
every keyholder holds the same root: no epoch change, no re-keying, no
interruption, and existing receivers observe nothing. The mirror operation is
not the mirror cost. **RadiANT v1 can add a receiver in sixty seconds and can
only remove one by re-provisioning the network** — every remaining receiver,
with a new root. Anyone shipping a product should read that sentence before
choosing an enrolment posture, and it belongs here rather than in a future
issue.

### 7.4 Pairing happens in the clear, and a host-less node cannot pair over the air

Key establishment is section 8. Two limits belong here:

- The X25519 exchange is **unauthenticated Diffie-Hellman** during its one
  window, and the mitigation is a short-fingerprint comparison made binding by
  a **nonce commitment** (below). A deployment that cannot display or confirm
  a fingerprint should use the out-of-band path.
- **`0xF5` carries a host-supplied 32-byte scalar**, because the only entropy
  source on nRF54L is `psa_rng`/CRACEN and reaching it drags in `nrf_security`
  on every build. The host has a real CSPRNG; the node does not need one. The
  honest consequence: **a host-less node cannot pair this way.** Documented,
  deferred, and not worked around with a weak on-node PRNG.

**Amended 2026-11-13 — the fingerprint used to be grindable, and now carries a
commitment.** Until this date the six digits were a function of the shared
secret and the two public keys, and this section and `radiant_sec.h` said a man
in the middle "holds two different shared secrets and cannot make both match".
That was wrong for an attacker who computes. The MITM sees both real public
keys before it has to send its own, so it can generate key pairs offline until
the digits A will show equal the digits B will show: about 10^6 X25519
operations, seconds to a minute on a laptop, inside the 60 s window (security
review 2026-11-13, item 4). The old test only modelled a MITM that did not
grind.

The fix is the shape Bluetooth LE Secure Connections numeric comparison uses,
built from AES-CMAC with no new primitive. A is the initiator, B the responder
(the hosts decide which is which); `Na`, `Nb` are 16-byte nonces from each
host's CSPRNG, carried over `0xF5` like the scalar:

```
1. keys cross        PKa, PKb. EXCHANGE computes and holds the DH result;
                     it installs no key and shows no fingerprint.
2. B -> A            Cb = f4(PKb, PKa, Nb) = CMAC_Nb(PKb || PKa || 0x00)
3. A -> B            Na               (A sends it only after holding Cb)
4. B -> A            Nb               (B sends it only after receiving Na);
                     A checks f4(PKb, PKa, Nb) == Cb, and a mismatch wipes
                     the exchange
5. both show         fp = g2(PKa, PKb, Na, Nb)
                        = (CMAC_Na(PKa || PKb || Nb) mod 2^32) mod 10^6
6. both install      K_root = CMAC_PRK("RADIANT-pair-root\0" || PKa || PKb ||
                     Na || Nb), PRK = CMAC_0(DH output)
```

**The bound.** Whoever is in the middle must fix one nonce before it learns the
other side's: towards A it is bound by the commitment it sent before Na
existed, and towards B it must reveal its own Na before B reveals Nb. Whichever
order it runs the two halves in, the last value to enter one of the two
fingerprints is a fresh nonce from an honest host, so the two six-digit values
match with probability **10^-6 per user-initiated pairing attempt**. Grinding
key pairs buys nothing: the keys are fixed before the nonces that decide the
digits. `radiant/tests/src/test_sec_pair.c` keeps a nonce a laptop found in
31 s that *would* have made A show B's digits had M been free to choose it
after seeing Na, and asserts A refuses it.

*Amended after review the same day: the bound is per attempt, not per
window.* A rational MITM never reveals a wrong Nb, which would produce the
distinct `RADIANT_PAIR_COMMIT_MISMATCH` refusal; it withholds Nb, A's window
times out silently, and the user tries again. So four rules belong to the
hosts, and the node cannot enforce any of them:

- **An abort or timeout at one end while the other shows digits is a failed
  pairing.** It is never a cue to retry until the digits agree; every retry is
  another 10^-6 draw.
- **The key is live as soon as `PEER_NONCE` answers**, before the human
  compares. On a mismatch, an abort or a timeout the host must remove it
  explicitly: `LEAVE` (`radiant_sec_pair_leave()`) wipes only the exchange.
  The key goes with `radiant_sec_channel_release()`, which over the serial
  protocol is closing the channel and, after `EVENT_CHANNEL_CLOSED`, sending
  `MESG_UNASSIGN_CHANNEL` (`0x41`) and checking it answered `NO_ERROR`. An
  unassign sent before the close completes is refused, and the key stays live.
  A successful unassign also ends an unfinished exchange on that channel
  (review 2026-11-21), so a completion that arrives after the number is
  reused is refused rather than keying the new sensor, and a fresh `ENTER`
  can start at once.
- **A's host sends Na only after `PEER_COMMIT` has answered.** The node holds
  Cb from then on, but it never sees Na leave, so it cannot stop A's host
  revealing Na before the commitment is in place.
- **B's host reveals Nb only after its own `PEER_NONCE` has answered.** Nb
  never passes through B's node on its way out, so B cannot hold it back.

The node closes what it can: an all-zero nonce is refused (it is enrolment's
constant, and enrolment also has its own root label), `NONCE` is refused on a
channel with no device number, and any failure after the commitment wipes the
exchange so that a responder cannot be made to take a second Na.

The cost on the node is three AES-CMACs over at most eight blocks (about
12 µs a block in software) and no extra X25519; the host pays one more round
trip. The host sequence, byte by byte, is in `docs/ant-serial-protocol.md`
under the pairing sub-commands. There is no `0xF5` sub-command that installs a
key without the commit/reveal, so the old path is not available as a
downgrade.

**Amended 2026-08-11 — the deferral above is closed by
`docs/decisions/0009-hostless-node-identity.md`.** A battery strap has no host,
so "the host has a real CSPRNG" stops being an answer the moment the node this
whole compat layer exists to build is the node in question. The replacement is
not a weak on-node PRNG: it is a **deterministic** scalar
`KDF(K_dev, "pair" || pair_counter)` over a persisted monotonic counter, with
the counter advanced **before** the public key is transmitted, and an optional
PSA/CRACEN entropy backend behind a `caps` bit for parts that already link
`nrf_security`. The same counter is the hostless node's epoch source, which is
the other half of the same hole. Read ADR 0009 before re-arguing either.

**Amended 2026-08-11 — and the amendment above creates a limit rather than
removing one, which section 11.7's over-air enrolment now makes concrete.** A
hostless node can pair. It still has **no screen**, and the first bullet above
assumed one on both ends: "the usual short-fingerprint comparison" is a human
reading six digits off *two* displays and checking they match.

**And over-air enrolment has no commitment either** (amended 2026-11-13). The
six-frame set of section 11.7.1 is one key each way with no room for the nonce
round trip, so `radiant_profile_enrol.c` calls `radiant_sec_pair_peer_uncommitted()`,
a separately named function that `0xF5` cannot reach. It is unauthenticated
Diffie-Hellman, and its fingerprint (both nonces zero, the keys ordered by
value) is a function of the two public keys only, so it is **grindable** by a
MITM exactly as the old `0xF5` one was, on top of being one-sided. Read it as a
check that two honest ends agree, not as a MITM defence. What a MITM wins this
way is a copy of the group root (section 11.7: the exchange delivers the
existing root rather than replacing it), not the existing receivers' place.

**A strap gives one side of that comparison and nothing on the other.** The
receiver can show its six digits; there is nothing at the sensor for the user to
compare them against. That is not a gap to be closed later by a cleverer
protocol — the number has to be displayed somewhere a person can read it, and
the device has no somewhere. What remains is a set of mitigations, and they are
named as mitigations:

- the window is **bounded** — `RADIANT_SEC_PAIR_TIMEOUT_DEFAULT_S`, 60 s;
- **one pairing per window**, so the window closes on the first answer rather
  than staying open for a better one;
- a **physical trigger** at the node, so the window exists because a person
  decided it should;
- optionally **reduced transmit power** for the duration, so an attacker has to
  be in the room rather than in the car park. This is the node's to set and
  `src/profiles/radiant_profile_enrol.c` does not touch the radio; it is named so its
  absence from the module is a decision.

**And the recommendation is unchanged.** The pairing section of
`radiant/include/radiant/radiant_sec.h` — the block headed "PAIRING
HAPPENS IN THE CLEAR", immediately above `radiant_sec_pair_enter()` — already
says out-of-band pairing "remains the recommended path for anything that
matters: no protocol, no attack surface during pairing at all, and no
dependence on the user actually looking". `enrol = closed` is that posture as a
setting, a printed key or a QR code genuinely defeats the attack rather than
mitigating it, and **none of this is weakened by the fact that over-air
enrolment now exists.** It exists because a sealed strap otherwise has no path
at all, which is a different claim.

*(That block used to be cited by line number, `radiant_sec.h:230-236`. It has
moved — line 230 is now `RADIANT_SEC_X25519_BYTES` — so it is cited by its
heading here. A line-number citation into a file that grows is a citation with a
shelf life.)*

### 7.5 What a spread MAC costs, in numbers

Both of these are properties of the construction, not of the implementation, and
both are stated as numbers because the first draft stated neither.

**Detection latency and loss amplification.** W packets of forged data are
accepted before the window's tag fails, and one lost packet makes its whole
window unverifiable:

| W | Tag length | Detection latency at 4 Hz | Unverifiable fraction against a 0.4% loss floor |
|---|---|---|---|
| 2 (default) | 16 bits | 0.5–0.75 s | ~0.8% |
| 4 | 32 bits | 1.0–1.75 s | ~1.6% |
| 8 | 64 bits | 2.0–3.75 s | ~3.2% |

The latency is a range and not a single number because the tag lags one window
(section 3.2): a forgery in window *k* is detected when window *k+1* completes,
which is W packet periods after the last packet of *k* and 2W-1 after the
first. (An earlier version of this table said W+1 to 2W, one period too many at
both ends; window *k+1*'s last packet is counter *kW+2W-1*.) The same range is
the drop policy's added delivery latency, and the delay before a `0xF8`
window-verdict event (section 9) can follow the packets it judges.

The amplification factor is **W**, and it is why the default is W=2 and why an
unverifiable window is delivered rather than discarded (section 3.2). Discarding
would turn a 0.4% loss floor into a 3.2% data loss at W=8 *and* give an attacker
a W-for-1 denial of service.

**Forgery bound.** At the default W=2 the tag is **16 bits**, which is the same
size the deferred reliable-command page's inline tag is called brute-forceable
at. Per window, an attacker's chance of a *verified* forgery is about 2^-16.
Injection gets one attempt per window period: a failed judgement spends W
channel periods of the receiver's guess budget (section 3.2), which allows at
most one failure per W periods after one spare, on every kind of channel. A
W=2 window at 4 Hz lasts 0.5 s, so the expected time to one verified forged
data window is 2^16 x 0.5 s, roughly **9.1 hours** (about 4.5 hours at 8 Hz),
less one window for the spare. An earlier version said 2.3 hours, which
counted one attempt per packet at 8 Hz. And until the budget existed the 9.1
hours held only where the receiver heard one frame per slot: a keyed
background scan hears every frame on the air and judged a reopened or chained
window as often as an injector sent one, about 131,000 frames per expected
forgery at W=2 (security review 2026-11-22). At W=4 the chance is 2^-32, and
at W=8 it is 2^-64.

This is accepted under the casual-snooping bar, **for sensor data and not for
commands** — and it is said out loud rather than left to be inferred from "a
32-bit tag", which the default does not produce. It is also **wrong for anything
that actuates**: a window of forged commands is a window in which the AC turned
on. That is why the envelope's reliable-command page carries an **inline** tag
rather than a spread one, and why its idempotency rule refuses to change state
on a bad tag. See `docs/radiant-telemetry.md` section 9.

### 7.6 A joining receiver's freshness comes from its host, not from the air

Replay rejection is the time-consistency check of section 3.1: anything more
than a small slack behind the expected index is rejected. That survives receiver
reboot, which a volatile high-water mark cannot — and the *normal* case is a
receiver joining mid-stream, which a high-water mark handles by accepting a full
epoch of replay. The slack is the fixed 128 periods around the phase the host
supplied; it does not widen for the host's error. That phase may put the anchor
before the receiver's boot (section 3.1). Until 2026-11-17 the anchor was
clamped to boot there, so a receiver whose uptime was shorter than the epoch's
age accepted recordings about that difference old, and refused the current
windows.

Inside a session there is a second check alongside it, the **verified-window
floor**. Every VERIFIED verdict raises a per-channel floor to the end of the
window it judged, and a packet whose counter is below the floor is dropped and
counted in `dropped_replay`. Without it, a window that had already verified
could be replayed inside the 128-period slack, with genuine bytes and a genuine
tag, and verify a second time. With it, each window verifies at most once per
epoch. Only a verdict raises the floor. A floor that unverified packets could
raise would let one forged `expected + 127` packet blind the receiver for 32 s.
The floor is cleared only where the counter's meaning changes: a new epoch
(`0xF3`, which a new root on `0xF2` also requires, or a wrap) or a new device
number (a `try_devnum` trial). A `0xF1` does not clear it (review 2026-11-17,
item 4). An identical `0xF1`, such as a host's retry of one it never saw
answered, changes nothing at all: the windows in flight, the floor and the
sender's tag in progress are kept. Until this fix it cleared the floor, so a window verified just before the
retry could be replayed inside the slack and verify, and under the drop policy
be delivered, a second time; and on a master the window in progress went out
without its tag. A `0xF1` that changes the switches, W or the page range still
throws away the windows in flight and restarts the sender's tag, because their
boundaries or their coverage move, but keeps the floor: it is a counter value,
and a counter already verified under the old W is no less a replay under the
new one. It costs 2 B per context, in an alignment hole, and doubles as the
"has a verified window re-anchored yet" flag of section 3.1.

**A master refuses secured pages.** A master's RX shares its context with its
TX: the same epoch, the same keys. If it ran the RX path on a broadcast heard in
its reply window, one forged packet in the last ~128 slots before a wrap would
advance the shared epoch early, TX would advance again at its own wrap, and the
master would sit one epoch ahead of every receiver until a new `0xF3`. A
receiver heals from an early advance in about 32 s; a master would not. And the
nonce carries no direction, so a master's own windows reflected back to it
would verify. Both are closed the same way: a legitimate slave never sends a
secured-range broadcast on a secured channel (the port keeps a slave's
broadcast off one), so `radiant_sec_rx_ingest()` drops any secured-range
broadcast heard on a master channel, before it is queued, and counts it in
`0xF4`'s `dropped_direction` (`[26..27]`). Plain pages, the descriptor and the
common pages still flow, so slave replies keep working, and an unsecured
channel pays nothing extra: the check sits behind the armed and page-range
tests. As defence in depth the pump refuses any context that has latched TX,
so no RX path can move a transmitting context's epoch. Reflection is therefore
closed by the master refusal, **not** by a direction bit in the nonce; the
nonce layout is unchanged.

What the floor and the verified-only anchor of section 3.1 still leave open,
stated rather than fixed:

- **An early advance near the wrap.** In the last ~128 periods of an epoch (once
  per 65 536 periods, about 4.5 h at 4 Hz), one forged packet can resolve past
  65 535 and advance the receiver's epoch early. The real sender is then
  UNVERIFIED (or dropped, under the policy) until its own wrap, at most about
  32 s, and the link heals by itself: there is no permanent desync. The only way
  to prevent it is to trial-verify under both epochs, which costs two KDFs per
  forged packet. That is a compute DoS, which is worse. This is a
  receiver-only limit: a master never runs secured RX at all (below).
- **The first verified window after a reset** can still be a genuine window
  replayed up to 128 periods late. That is the existing slack, once per reset.
- **Forged packets can still close or break an open window.** That is
  equivalent to jamming, which was already true and is out of scope.
- **A jammed stream replayed late still verifies.** Its delay is limited by the
  slack at first and grows by at most `period / 16` per verified window after
  that (section 3.1). Any receiver that tracks drift can be dragged at the rate
  it tracks.

**Compat Tier I (section 11.4) has the same shape, with no host phase at all.**
A compat receiver learns the sensor's phase from the first verified Tier I page,
and from then on it refuses a page that arrives more than `2 x JITTER + SLEW`
(about 2 s at 4 Hz) later than that phase predicts. What that leaves open:

- **A fresh receiver accepts one recorded page**, or a stream of them replayed
  in order at the real rate, until it hears the genuine sensor. The page covers
  no payload and no receiver nonce, and the receiver shares no clock with the
  sensor, so nothing in the first page can show when it was sent. The first
  genuine page heals this: its counter is one no recording holds, so it pulls
  the phase earlier in one step, and every older recording is then refused.
- **A locked receiver can be dragged** later by at most `SLEW` (`T / 4096`,
  about 5 ms at T = 20 s) per interval, by an attacker who jams each page and
  replays it slightly late. That is the price of tracking crystal drift, the
  same class of limit as the spread MAC's `period / 16`.
- **A genuine page later than the slack is refused** and counted in
  `tier1_replays`. A sender's seam slips a Tier I page by at most a few slots
  (test_profile_compat.c measures it against the 4-period allowance), so this
  does not happen to a sensor built from this tree.
- **A sensor that reboots into epoch + 1** usually reads as floor replays until
  the host re-runs epoch recovery, as it always has. A receiver that only ever
  hears Tier II has no phase source at all: an 8-bit window index cannot
  supply one.

The limit: a joining receiver's freshness is anchored on the **host-supplied**
epoch via `0xF3`, not on anything it hears. Section 5.3's descriptor
authentication frame narrows that and does not remove it. What it does, plainly:

- **It stops forgery of a schema or an epoch.** A changed offset, scale, W,
  field count or frame-1 epoch fails the tag, and so does a changed transform
  bit while X_CONF or X_AUTH remains. A set with every transform bit removed
  has no tag to fail, so it is refused by rule instead: a receiver holding the
  key takes no set without X_CONF or X_AUTH (section 5.3). Either way a
  receiver does not decode data against a schema that did not verify
  (`radiant_profile_desc_may_decode_data()`).
- **It stops a replayed descriptor only against a receiver that already knows
  a newer epoch.** The epoch search runs forward only, from the last epoch the
  receiver knew, and a frame-1 epoch below it is refused outright — so a
  recording from an older epoch never verifies there. The compat epoch search
  (section 11.3) follows the same rule: it runs forward from the epoch the
  receiver holds, and it searches below that epoch, or adopts a lower one, only
  when the caller passes the re-provision flag.
- **It does not stop a replay against a receiver that knows no epoch.** A
  descriptor recorded under an old epoch verifies, genuinely, at a receiver
  searching from that epoch or below. So **a captured old descriptor still
  replays to a receiver whose host does not know the current epoch**, exactly
  as before; the host-supplied epoch is still the anchor. Stated here rather
  than implied.

### 7.7 What compat attestation costs, in numbers

The section 11 layer is measured the same way, and the two tiers land in
different places on purpose. Slot figures are at a 4 Hz profile with Tier I at
its default `T` = 20 s; the unverified fraction is against the characterised
~0.4% loss floor of `docs/evidence/spike-b-results.md`.

| Tier | slots left to legacy | unverified | latency at 4 Hz | forgery bound |
|---|---|---|---|---|
| **I only (the default), `T` = 20 s** | **98.8%** | **~0.4%** | **~20 s** | **2^-40 per attempt, 1 attempt per `T`** |
| I + II, N = 4 | 74% | ~1.6% | ~1 s | 2^-48 |
| I + II, N = 8 | 86.5% | ~3.2% | ~2 s | 2^-48 |
| I + II, N = 16 | 92.7% | ~6.2% | ~4 s | 2^-48 |
| I + II, N = 32 | 95.8% | ~12% | ~8 s | 2^-48 |

**Tier I has no amplification factor at all, because it amplifies nothing.** It
covers no payload, so a delivered Tier I page verifies whatever else was lost:
**verification rate equals page delivery rate**, independent of the interval.
That is the property a window CMAC cannot have at any length, and it is the
whole reason this tier exists.

**Tier II keeps the amplification the spread MAC's W has and multiplies it by
N.** One injected or suppressed page unverifies `N-1` legitimate ones, N is
simultaneously the airtime cost, the verification latency and the DoS
amplification factor, and deliver-as-unverified (section 3.2) is what stops that
becoming data loss. This is the honest regression against the spread tag, which
resynchronises after a loss and does not, and it is why Tier II is off by
default.

**In the default configuration a compat node spends 2.0% of its slots on
RadiANT** — 0.8% beacon plus 1.2% Tier I — against the **1.65%** ANT+ itself
already spends on common pages 80 and 81 in the same 121-message cycle. Every
deployed receiver demonstrably tolerates the larger number. That comparison is
what the compatibility claim rests on, and section 11 states the measurement
that has to confirm it.

---

## 8. Key establishment

Two paths, and the simple one is the one most deployments should use.

**Out-of-band.** A QR code on the node, an NFC tap, or a key typed in by hand.
No protocol, no code on the node beyond storing 16 bytes, and no attack surface
during pairing at all.

**X25519 over the existing acknowledged/burst path.** At pairing time the two
ends exchange public keys over an ANT burst — a burst carries 32-byte keys
comfortably — and derive the shared secret, from which `K_root` is derived. The
32-byte scalar comes from the host over `0xF5` (section 7.4).

**Measured cost: 374 ms per scalar multiplication**, on an nRF5340 application
core at 128 MHz, printed by `radiant/tests/src/test_sec_x25519.c`. A
pairing needs two — one to produce the local public key, one for the shared
secret — so roughly **0.75 s of computation per pairing**.

This paragraph previously said "roughly 4 ms on a Cortex-M4", which was wrong by
about two orders of magnitude and is worth leaving a note about rather than
quietly fixing. 4 ms is what an *optimised* X25519 costs. What is implemented
here is deliberately not that: 16-bit limbs and schoolbook multiplication,
chosen because it can be read and checked in an afternoon, in a file whose whole
purpose is to be displaceable by a hardware PKA the day the cost matters. The
number was a plausible figure for the algorithm rather than a measurement of the
code, which is exactly the kind of claim that survives review because it sounds
right.

It does not matter here, and that is why the simple implementation is the right
one: a pairing happens once, initiated by a human who is already holding two
devices. It would matter immediately if anything ever tried to re-key on a
schedule, and nothing should.

On the dongle both multiplies run under `api_lock`, so each hold stalls the RX
pump, the drain, housekeeping and other host commands for about 375 ms, and a
secured master on another channel skips about one slot. That is accepted: the
stall delays events rather than losing them (the event ring and the sec queue
are each 64 deep), pairing is rare and started by a person, and moving the
multiply outside the lock would add an unlocked window to the scalar's
lifecycle, the path that already had one scalar-reuse bug. On a slower core
(nRF52840 at 64 MHz, roughly twice as slow) re-measure with
`test_sec_host_pairing_holds_api_lock_and_its_hold_time` before enabling
`CONFIG_RADIANT_SEC_PAIRING_X25519`.

**Stack and workspace.** The ladder's seven field elements (896 B) live in one
static workspace in `radiant_x25519.c`, not on the caller's stack, and the step
reuses `x2, z2, x3, z3` as they die instead of keeping ten temporaries. Until the
2026-11-17 security review (item 1) they were all locals: a 2,248 B frame, run
by 0xF5 on the dongle's 2,048 B serial bridge thread, which overran it by about
800 B. Every test passed, because every test ran on a 4 KB ztest stack, and on
nRF52840 a frame that size steps over the 32 B MPU guard rather than tripping
it. The curve's frame is now 72 B and the deepest pairing chain is
`PEER_NONCE`'s key install (544 B on nRF52840 at `-Os`, 760 B from the bridge
thread's entry with an exception frame). The price is 896 B of RAM in pairing
builds only, and `radiant_sec_x25519()` is not re-entrant: it asserts
`api_lock` like every other thread-context entry point. A thread that pairs
reserves `RADIANT_SEC_PAIR_STACK_BYTES` (`radiant_sec.h`) below its own frames;
`ant_serial_bridge.c` checks `CONFIG_ANT_DONGLE_BRIDGE_STACK_SIZE` against it
at build time, `scripts/check_stack_budget.py` re-measures the chains from the
compiler's `.su` files in CI, and `test_sec_host_pairing_runs_on_the_bridge_stack`
runs a whole exchange on a thread of the bridge's size.

**Constant time, and what actually holds it.** The ladder runs the same field
operations for every scalar bit, and the multiply has no data-dependent branch
or table lookup. The one secret-dependent step is the conditional swap,
`fe_cswap()`, called once per bit. Until the 2026-11-20 security review (item 1)
this file claimed it was constant time because it was written as a masked XOR.
That claim was false on the production compiler: every caller passes 0 or 1,
GCC 14.3 (Zephyr SDK 1.0.1) carries that range into the function, and at `-Os`
and `-O2`, for Cortex-M4 and M33, it turned the mask back into
`cmp ip,#0 / beq` inside the limb loop, a branch on the scalar. GCC 12.2
(SDK 0.17.0) happened not to, which is why no earlier check caught it. C
semantics do not promise constant time, so they cannot hold the claim.

What holds the swap now is two things together. First, a value barrier: the
mask passes through an empty `asm` the compiler must treat as producing an
unknown value, so no range is left to turn into a select. Second, a checked
disassembly: `scripts/check_x25519_ct.py` disassembles every `fe_cswap` symbol
(it is `noinline` so the symbol exists). It fails on any IT block,
`cbz`/`cbnz`, table branch, call, or direct flag write (`msr`, `vmrs
APSR_nzcv`), and on any conditional branch other than one backward loop edge.
A forward taint pass over the function's control-flow graph must find that
loop edge's flags, and every memory address, clean of the swap argument. The
pass is an allow-list: an instruction it does not model taints everything it
names. It also requires `radiant_sec_x25519()` to call `fe_cswap` at least
four times, and five counting `fe_pack()` when that is out of line, and to
contain no IT block or `cbz`/`cbnz`. That catches a compiler inlining or
cloning the swap into the ladder, where the per-symbol rules cannot see it.

**Scope: compiler changes, not source edits.** The checker guards reviewed
source against a new compiler, new flags or a new core turning it back into
secret-dependent code. It is not a defence against adversarial edits to the
source or to hand-written asm; those go through code review. Known
limitations, all of them needing such an edit:
- a conditional `fe_cswap` call in the ladder, or a swap done some other way
  in source, is not detected;
- `msr` is failed outright rather than modelled;
- memory is a single taint cell, so flags hidden through stack spills are only
  caught coarsely. The same coarseness makes `-O0` fail closed.

Two compiler-side caveats. `-funroll-all-loops` puts a `cbz` on a public loop
counter in the ladder and trips the blunt ladder rule. An LTO build must keep
`radiant_sec_x25519` out of line, or the check fails closed with "no symbol".

It runs in three places:
- on the linked release pairing image in `release.yml`. This is the production
  check, because it uses Zephyr's real flags;
- on every push in `ci.yml`'s ztest job, compiling the file standalone with
  the SDK's GCC at `-Og`/`-Os`/`-O2`/`-O3` for Cortex-M4 and M33;
- locally, over the same matrix with GCC 14.3 and 12.2.

The standalone compile leaves out Zephyr's real flags, so it is an early
warning, not a substitute for the ELF check.

What that shows, and no more: `fe_cswap` is branch-free apart from a loop edge
whose exit test does not visibly derive from the flag, and the ladder calls it
directly. It does not prove the loop's trip count is fixed. Everything else
rests on review of straight-line code: the field arithmetic, memory access
outside the swap, the trip count and multiplier timing. The claim covers
Cortex-M4 and M33 only: their `umull` is fixed-time, while Cortex-M3's exits
early on small operands. Exposure while it was false was small: no released image enables
`CONFIG_RADIANT_SEC_PAIRING_X25519`, and each scalar is used for one exchange.
Power and EM analysis are still not claimed.

**The sensor holds one key. Every authorized receiver gets a copy.** Over-air
enrolment (section 11.7) is how a copy is handed over without a host: the X25519
key it agrees is pairwise and used only to wrap the sensor's existing root for
that one receiver, so the sensor's key, and every copy already out, stay as
they were.

That single sentence is the structural difference from BLE, and it is the
reason RadiANT can do what BLE cannot:

| | BLE | RadiANT |
|---|---|---|
| Key model | pairwise LTK per bonded peer | one group key |
| State on the sensor | grows with the number of bonded peers | **zero per-receiver state** |
| Receivers per sensor | bounded by the bond table | unbounded |
| One-to-many | emulated, or given up | native |

Zero per-receiver state on the sensor is what preserves true one-to-many
broadcast, which is the property ANT has and BLE does not, and which this whole
project exists to keep. It is also, unavoidably, why limits 7.2 and 7.3 are
true: the same absence of per-receiver state is what makes revocation
impossible.

**No design step may quietly regress this to pairwise.** If a proposal needs
per-receiver state on the sensor, it is a different protocol.

### 8.1 One invariant to carry into the pairing implementation

Not a limit of this design - a note for whoever implements the X25519 exchange
above, recorded now for the same reason section 7.4's limits are recorded now
rather than found during integration.

sdk-ant's own AES-CTR negotiation (declined for `radiant`; see section 10)
serialises key exchange across the whole device with a single global "only one
channel negotiates at a time" flag - a reasonable design if a negotiation needs
a scarce shared resource (a work queue, an ECB/crypto peripheral slot) that
cannot simply be duplicated per channel. **If the X25519 exchange in this
section ever grows the same kind of exclusivity flag, the part worth
remembering is not the flag - it is that the flag must be released on loss of
tracking, not only on completion or failure.** A channel that starts pairing,
then loses its peer mid-exchange - the sensor walked out of range, or a rider's
body blocked the link - has no completion event and no failure event to free
the flag with. Forget the release-on-loss-of-tracking path and that channel
deadlocks negotiation for every other channel on the device, permanently, with
no event anywhere to say so: `radiant_channel_on_slot_missed()` already raises
`RADIANT_CH_EVENT_RX_FAIL_GO_TO_SEARCH` after
`RADIANT_CHANNEL_RX_FAIL_TO_SEARCH` consecutive misses (see
`radiant_channel.h`), and that transition - not just an explicit "negotiation
cancelled" message - is what a negotiation-exclusivity flag would have to hook
to stay safe.

This does not apply to the design as specified above: the X25519 exchange runs
over one channel's own acknowledged/burst path with no cross-channel resource
today, so there is nothing to serialise and nothing to leak. It applies only if
a future revision adds one.

---

## 9. Host side: new `MESG_*` IDs, which ANT+ never had

Because RadiANT defines the serial protocol as well as the radio, the switches
are reachable from a host. This is the direct fix for the fourth problem in
section 2: ANT+ encryption failed in practice not because it was weak but
because no application could call it.

Every new message ID must be allocated from unclaimed ID space and recorded in
`protocol/ant_wire.yaml`, which is the authority on the numbering; this section
records what the IDs are for. The allocation below is the one in the YAML.

### Allocated IDs

| ID | Name | Purpose |
|---|---|---|
| `0xF1` | `RADIANT_WIRE_MESG_RADIANT_SEC_CONFIG_ID` | Per-channel switch bitmask (`X_CONF`/`X_AUTH`), the MAC window W, the secured page range, the drop-vs-deliver policy bit and the opt-in for `0xF8` (bit 4) |
| `0xF2` | `RADIANT_WIRE_MESG_RADIANT_SET_KEY_ID` | Install the 16-byte `K_root` for a channel. Write-only. The root already installed is a no-op; a different one leaves the channel pending until `0xF3` (section 3.5). Not checked against other channels: the host gives each live channel a distinct root or base device number (section 3.5) |
| `0xF3` | `RADIANT_WIRE_MESG_RADIANT_EPOCH_ID` | Set the epoch and its microsecond time anchor. Write-only: a request for it answers `RADIANT_WIRE_INVALID_MESSAGE`, and `0xF4` reads back the epoch and armed state |
| `0xF4` | `RADIANT_WIRE_MESG_RADIANT_SEC_STATUS_ID` | Read back (structure version at `[1]`): epoch, expected index, window verdict counters, drop counters, enrolments, and at `[30]` whether the channel is keyed and armed |
| `0xF5` | `RADIANT_WIRE_MESG_RADIANT_PAIRING_ID` | Enter/leave pairing mode; carry the host-supplied scalar and the X25519 exchange |
| `0xF6` | `RADIANT_WIRE_MESG_RADIANT_HEALTH_ID` | Not a security message: the dongle's health counters (structure version at `[0]`), allocated from the same RadiANT block |
| `0xF7` | `RADIANT_WIRE_MESG_RADIANT_DIAG_ID` | Not a security message: paged diagnostic counters (ADR 0023) |
| `0xF8` | `RADIANT_WIRE_MESG_RADIANT_SEC_VERDICT_ID` | One window's verdict, `[channel, verdict, window_start u16 LE, W, seq u16 LE]`. Sent unsolicited, but only on a channel whose `0xF1` set bit 4. Safe to act on only under the host rule in section 3.2 |
| `0xF9-0xFA` | reserved | The rest of the RadiANT family. Claim by PR against `docs/profile-registry.md` |

`0xF1` bit 3 (descriptor encryption) returns `RADIANT_WIRE_INVALID_PARAMETER_PROVIDED`
in v1; see section 5.2. Bit 4 (the `0xF8` window-verdict event) without bit 1
(`X_AUTH`) is refused the same way: only `X_AUTH` has a verdict, and accepting
it would promise events that never come. Bits 7..5 are reserved and refused. A page range outside `0x01..0x1F` is refused the same
way; see section 5.5. `0xF3` refuses an epoch less than or equal to the current
one, refuses epochs near `0xFFFFFFFF`, and refuses a phase of more than
`INT32_MAX` periods or one whose whole wraps would pass that headroom, with
nothing changed; see section 3.5. A phase longer than the dongle's uptime is
normal and accepted: the anchor then lies before its boot (section 3.1).

### The three ordering rules, and why they are refusals rather than defaults

`0xF1`–`0xF4` are implemented by `radiant/src/ant_api/radiant_ant_sec.c` behind
`CONFIG_RADIANT_SEC_HOST_MESSAGES`, and reached from the host through
`radiant_ant_sec_config()`, `radiant_ant_sec_key_set()`, `radiant_ant_sec_epoch_set()` and
`radiant_ant_sec_status_get()`. Three orderings are mandatory, and all three answer
`RADIANT_WIRE_CHANNEL_IN_WRONG_STATE` rather than guessing:

- **The channel ID must be set before the key.** `base_devnum` is bound into the
  KDF and `0xF2` does not carry it — a device number the host had to repeat
  correctly would be a second place for it to be wrong. Keying first would
  derive every sub-key under device number 0, which fails as a link that
  verifies nothing rather than as an error. Once keyed, a **master** refuses a
  `0x51` that changes its device number (the same number with a new device or
  transmission type is accepted, since neither is in the KDF or the nonce):
  it would go on the air under the new number with keys derived for the old,
  and the host could believe (root, old number) free for another channel.
  Unassign to re-number. A receiver's `0x51` is not refused: re-wildcarding a
  keyed receiver keeps its key on purpose (review 2026-11-22).
- **The channel period must be set before the epoch.** The period is what turns
  `us_into_epoch` into a slot index. A host-supplied period that disagreed
  with the channel's would desynchronise the counter in a way that looks exactly
  like clock drift, so `0xF3` does not carry one either. `0xF3` is refused
  until the host has sent `0x43` on the channel's current assignment, before or
  after the key: the period always has a value (the assign default), so only the
  `0x43` says the host chose it. Once an epoch is set, a `0x43` that changes the
  period is refused too, since the slot counter keeps the rate `0xF3` read; the
  same period again is accepted. A `0xF2` with a different root (which ends the
  epoch) or an unassign lifts it. Until review 2026-11-22 neither half was
  enforced: an unset period bound the default, and a later `0x43` left the
  counter running at the old rate.
- **A master's transfer must finish before its key or policy changes.** `0xF2`,
  and a `0xF1` that changes the switches, W or the page range, are refused on a
  master with host acknowledged data or a burst in flight, or one answering a
  slave's burst. That data was accepted under the old policy and would go out
  under the new one's name. Nothing is changed, and the host retries once the
  transfer completes. An identical `0xF1`, and any `0xF1` or `0xF2` to a slave,
  is not refused (section 3.2, "Non-broadcast traffic"; review 2026-11-14 item
  4 and review 2026-11-17 item 2).

`RADIANT_WIRE_CHANNEL_IN_WRONG_STATE` rather than `RADIANT_WIRE_INVALID_PARAMETER_PROVIDED` is
the useful distinction: the parameter is correct and arrived early, and a host
that cannot tell those apart retries the wrong thing.

### What the key path promises, and what it cannot

`0xF2` is write-only. There is no read arm anywhere, and `MESG_REQUEST` for it
is answered `RADIANT_WIRE_INVALID_MESSAGE` — the same answer a device that had never
heard of `0xF2` would give.

`apps/common/ant_serial_bridge.c` wipes its frame buffer after dispatching one, because
that buffer is static and long-lived and would otherwise hold the key until some
later message happened to overwrite it. **That wipe narrows the window and does
not close it**, and saying so is more useful than implying otherwise: the same
bytes passed through the USB stack's ring buffer and the transport buffer
beneath it, neither of which is reachable from that code, and they were in host
memory before that. A root key that has crossed a USB cable should be treated as
having been in host memory, because it has.

### `0xF4` is what makes deliver-as-unverified auditable

Section 3.2's deliver-but-mark policy only means anything if unverified cannot
be silently treated as verified. A host that does not take the `0xF8`
window-verdict events can still read the window counters here, so the failure mode "everything
looked fine because nothing was checking" is visible from outside the device.

The counters saturate rather than wrapping. A wrapped counter would let a long
noisy run look quiet, and quiet is precisely the reading these exist to
disprove — a field at `0xFFFF` means *at least* that many.

The state flags at `[30]` (bit 0 keyed, bit 1 armed) say whether a keyed
channel is running or pending (section 3.5). A pending channel's link looks
quiet from the counters alone, so without the flags a host could not tell
"waiting for `0xF3`" from "the sensor went away". A 26-, 28- or 30-byte reply
predates the field, and a reader of one cannot tell the two apart.

An unkeyed channel answers with zeros and a `clear` verdict rather than an
error. "No security on this channel" is a state a host must be able to read
without treating an ordinary channel as a fault, and a host that learns to
ignore one error learns to ignore them all.

`tools/ant_sec.py` is the host-side encoder and decoder for these and for
`0xF8` (`decode_verdict()`, `verdict_covers()`), and
`tools/ant_features.py --radiant-security` probes them against a real device —
off by default, because a stock ANT stick answers `INVALID_MESSAGE` to all four
and that noise is not informative.

### These were `0xE0`-`0xE4`, and the reason they moved is the useful part

The first allocation was `0xE0`-`0xE4`. It was wrong: **sdk-ant defines
`MESG_EXT_ID_0` … `MESG_EXT_ID_4` as exactly `0xE0`-`0xE4`**, an
extended-message-id block selected by `MSG_EXT_ID_MASK` (`0xE0`) and reserved
for ANT response and request messages that carry extended message IDs. That is
a head-on collision with the protocol this project claims compatibility with.
Nobody should re-propose that range.

The argument that produced it was:

> No message ID at or above `0xC0` appears in the dispatch in
> `apps/common/ant_serial_bridge.c`, in any ID defined in `tools/`, or in the
> capabilities reply the dongle emits.

**Every one of those checks was correct, and the conclusion was still wrong,
because this repository is not the whole protocol.** The bridge implements the
messages a host actually sends; `tools/` defines the ones our own tools use;
the capabilities reply carries no ID space at all. Three accurate readings of
three partial witnesses do not add up to a statement about ANT. The lesson
generalises past this one allocation: an ID reservation is a claim about the
protocol, so the only witnesses that count are ones that speak for the
protocol — and the repo is not one of them. The list of in-repo checks is
necessary and never sufficient.

What settled it was a witness the first allocation could not consult: the one
agent permitted to read sdk-ant. In the region above `0xC8` sdk-ant uses the
extended-ID block `0xE0`-`0xE4` and `MESG_DEBUG_ID` at `0xF0`, and nothing in
`0xF1`-`0xFA`. Hence this allocation, one clear of `0xF0`.

Two properties of the old argument survive the move and are still worth
stating:

- `0xF1`-`0xF5` is not confusable with the SYNC byte `0xA4` or its
  bidirectional variant `0xA5` by a resynchronising parser.
- These are requestable: `MESG_REQUEST_ID` (`0x4D`) takes a message ID as its
  argument, so `0xF4` is readable with no new mechanism. `0xF2` is not: a
  request for it answers `RADIANT_WIRE_INVALID_MESSAGE`, because keys are write-only.
  `0xF3` is write-only too and a request for it gets the same answer. The
  epoch, the expected slot index and the armed state it set read back through
  `0xF4`; the exact phase and the real-time flag are not retained after the
  firmware validates them, so a readback would need new state for no known
  consumer (review 2026-11-21).

**Lib config `0xE0` is a different namespace and has not moved.** The
`RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS` setting — channel ID + RSSI + RX timestamp — is
a payload byte of message `0x6E`, not a message ID, and it is unaffected by any
of the above. The RadiANT message IDs no longer share a byte with it, but the
reason they never conflicted was that the two namespaces are unrelated, not
that the numbers differ.

---

## 10. What is deliberately not being built

- **`X_PRIV` / continuous epoch rotation — rejected, not deferred.** Section 3.7
  records the reasons so it is not re-proposed: the anonymity set is empty by
  construction, five separate leaks survive it, it cannot work below about 1 Hz,
  and its entire cost sits in the mid-session rotation that delivers least.
- **Resolvable identity for *standard* device types.** A keyed RadiANT receiver
  can re-acquire across a Tier 2 re-roll; a Garmin head unit cannot, and nothing
  in an 8-byte ANT+ frame will change that. Tier 2 stays RadiANT-only and off.
- **Descriptor encryption** (section 5.2), and the *implementation* of the
  descriptor authentication frame (section 5.3) — both wait for `src/profiles/`.
- **The reliable-command page**, including its rate-limit fix: rate-limit
  *failed* tag verifications with exponential backoff. Rate-limiting *accepted*
  commands does nothing, because the attacker's traffic is 99.998% rejections.
- **Every hardware crypto backend.** The seam is built for them; none ships in
  v1. Expected order when they come: the nRF52840 ECB peripheral (block level,
  trivial), then PSA/`nrf_security` — the one that unlocks CRACEN on nRF54L
  *and* CC310 on nRF52840 through a single backend, and therefore the
  highest-value single addition — then a third-party part if one is adopted.
  Adding a backend must not touch `radiant_sec.c`; if it does, the seam is wrong.
- **Hand-optimised or assembly AES.** About 30 us saved four times a second, at
  the cost of a second implementation to test.
- **NVM epoch ratcheting**, **TESLA delayed key disclosure** (v2), and
  **per-receiver revocation** — the last stays documented as a known limit
  (7.3), not solved.
- **ANT+'s own AES-CTR scheme in `radiant`.** No Windows host can call it,
  it is malleable and unauthenticated, and it reserves stack RAM shared with the
  plain channels. `encryption.conf` and the existing sdk-ant-backed writes stay
  exactly as they are; they cost nothing while that backend exists.
- **Encrypting anything on an ANT+ compatibility channel.** There is no such
  thing, and section 11.1 says why in one sentence. Confidentiality on a compat
  profile is section 11.5's switch or it is theatre.
- **An over-air command that changes a node's compat policy.** Not deferred —
  *refused*, section 11.6.
- **Per-receiver switching.** The sensor has one stream and N listeners; "go
  private for you only" cannot exist.
- **Opportunistic attestation substitution.** The beacon's format bit and `N`
  field are specified so it is a later configuration change rather than a break;
  the implementation and its data-dependent test matrix are not in v1.
- **Speed and cadence.** `0x79` is excluded permanently — section 11.8.
  `0x7A`/`0x7B` are out of v1 pending a per-profile check, not by construction.

---

## 11. Compat mode: RadiANT on an ANT+ device type

**Decided in `docs/decisions/0008-antplus-additive-pages-and-compat-security.md`;
this section is the spec that ADR records.** Everything above secures RadiANT
device type `0x60`. This section covers the other half: a node that is a
byte-exact ANT+ heart-rate strap or power meter to every legacy receiver in the
room, and a verifiable — and on demand, private — RadiANT sensor to a receiver
holding its key. It is enabled by `CONFIG_RADIANT_SEC_COMPAT` (default n,
depends on `CONFIG_RADIANT_SEC`) and it is permitted on ANT+ device types by
`docs/radiant-telemetry.md` section 2 clause 2 as amended.

**A naming rule before anything else, because these two axes have already nearly
collided: attestation tiers are roman, identity tiers are arabic.** Tier I and
Tier II are the two attestation mechanisms in section 11.4. Tier 0, Tier 1 and
Tier 2 are the identity and provisioning tiers of section 4. They are unrelated
axes — a node can run attestation Tier I with identity Tier 0, or Tier II with
Tier 2 — and no document may use one numeral system for both.

### 11.1 Advertise, authenticate and encrypt have three different compatibility costs

This is the sentence the whole layer is downstream of:

> **Advertising is free. Authenticating a clear stream is free to legacy
> receivers and is most of the value. Encrypting is not compatible with
> anything, ever, because a ciphertext page beside the plaintext page carrying
> the same value is theatre. So confidentiality is a switch, not an addition.**

There is no "encrypted ANT+ heart-rate page". The value is either in the clear
where a Garmin head unit can read it — in which case encrypting a second copy of
it protects nothing — or it is not there at all, which means the node has
stopped being an ANT+ sensor. Section 11.5 is that stop, done deliberately and
announced.

One level down, the same cut applies again: **authenticating an identity and
authenticating a data stream are two different things with two different
costs.** Fusing them is what made the first draft's attestation expensive enough
to argue about. Section 11.4 separates them.

### 11.2 Layer A — the capability beacon

One page interleaved into the profile's **existing** 121-message common-page
rotation: one message in 121, **0.8% of slots**, ~30 s discovery latency at
4 Hz. It does not invent a cadence; it rides the one pages 80 and 81 already
established.

Two frames under one page number, on the descriptor's
`(index << 4) | (count - 1)` framing convention (`docs/radiant-telemetry.md`
section 6), so byte `[1]` is the frame index and bytes `[2..7]` are payload.

```
frame 0   [1] = 0x01
  [2]     bits 7:4 compat envelope version (v1 = 0x1)
          bit  3   pairing-available     bit 2 pairing-open
          bit  1   private-available     bit 0 attest-available
  [3]     bits 1:0 private policy: 0 never, 1 physical, 2 command, 3 always
          bits 3:2 attestation window N: 0 -> 4, 1 -> 8, 2 -> 16, 3 -> 32
          bit  4   attestation mode: 0 fixed, 1 opportunistic (not v1)
          bit  5   pending switch
          bits 7:6 reserved, must be 0
  [4..6]  key-group hint, trunc24( CMAC(K_id, epoch) ), CMAC output order
  [7]     reserved, must be 0

frame 1   [1] = 0x11
  [2]     private-mode target device type (bits 6:0); bit 7 must be 0
  [3..4]  private-mode target device number, LE
  [5..6]  private-mode target channel period, LE, counts of 1/32768 s
  [7]     reserved, must be 0
```

- **The beacon carries no epoch.** It is the field a joining receiver would most
  obviously want and it is refused: for a hostless node the epoch *is* the boot
  counter (`docs/decisions/0009-hostless-node-identity.md`), and a slowly
  incrementing 32-bit number broadcast every 30 s is a device fingerprint that
  survives every other privacy measure here — sitting directly beside a
  key-group hint that was made epoch-derived precisely to avoid that class of
  leak. Section 11.3 is how a receiver recovers it instead. The same rule
  already governs the sync-handoff page (`docs/radiant-telemetry.md` section 4).
- **The key-group hint is epoch-derived, never static.** A fixed "RadiANT, group
  ABC" byte string every 30 s is a better tracking identifier than the device
  number, which is section 3.7's whole lesson and the reason page 81's serial is
  `0xFFFFFFFF` under a privacy posture. It answers "is this one of mine" without
  trial-verifying every root, and it is the epoch anchor.
- **A node whose policy is `never` advertises `private-available = 0` and policy
  `never`, and the two must agree.** A receiver that sees them disagree treats
  the beacon as malformed. Frame 1's locator fields are zero on such a node —
  there is nowhere for it to go.
- **Frame 1's locator fields are also zero on any node with `announce =
  silent`**, whatever its policy, and the pending-switch bit is never set there.
  A keyholder derives the locator (section 11.5); an observer gets nothing.
- **Accepted leak:** the beacon's existence marks a node as RadiANT. Same class
  as device type. Noted, not fixed.

### 11.3 Epoch recovery, and its two paths

The requirement the removed field has to keep satisfying is occasional contact,
1:N: receiver A this week, receiver B next month, each possibly many boots out
of date and neither able to ask the sensor anything — a garage-door opener.

```
first contact    the epoch arrives in the pairing exchange, where a two-way channel exists
later contact    the receiver searches forward from its floor, computing
                 trunc24( CMAC(K_id, e) ) for e = floor, floor + 1, ... until it
                 matches the beacon hint; floor = max(last_seen, held epoch)
confirm          the first attestation window that verifies is a 40- or 48-bit
                 confirmation of the candidate; a 24-bit hint collision cannot survive it
re-provision     only when the caller says the sensor was re-provisioned: bounded
                 absolute scan from 0, plus a small backward probe. Bounded, never
                 an unbounded loop
```

| Receiver is behind by | CMAC ops | Time on a Cortex-M4 with AES hardware |
|---|---|---|
| 50 epochs (a season) | 50 | well under 1 ms |
| 1 000 epochs | 1 000 | ~3 ms |
| 65 536 epochs (absurd) | 65 536 | ~200 ms, one-off |

Ten sensors' keys multiply that by ten and it is still not a number anyone
notices. It is cheaper than the beacon field it replaces, and it is a one-off
cost at re-acquisition rather than a per-message one.

**An epoch is not a boot.** A hostless node reserves the epoch after the one it
uses (section 3.5), so each boot spends at least two epochs, plus one for each
further arm and each counter wrap. The forward ceiling of 65 536 epochs is
therefore about 32 000 boots. Re-provisioning clears the reservation along with
the key, so a re-provisioned node starts again near epoch 0 and the absolute
scan (0..65 536) finds it within a few candidates.

**The search never moves a receiver backwards unless asked.** A recorded beacon
and recorded Tier I pages from an old session are genuine: their hint and tags
verify under the epoch they were sent in. A search that looked below the epoch
the receiver holds would let that recording roll the receiver back, and the old
pages would then verify again. So `radiant_sec_compat_recover_*` and
`radiant_sec_compat_adopt_epoch` take a `flags` argument:

- **Without `RADIANT_SEC_COMPAT_ADOPT_REPROVISION`** only the forward phase
  runs. Once the channel holds an epoch, the search starts at
  `max(last_seen, held epoch)`, where the held epoch is the set or adopted epoch
  plus any wraps since. A miss costs 65 537 candidates. `adopt_epoch` refuses an
  epoch below the held one, and an equal one is a no-op that keeps the Tier I
  phase lock. A hint collision stays harmless: the forward search returns the
  lowest match, so a decoy lies below the real epoch, and the search resumes
  above the decoy.
- **With the flag** the search runs all three phases from `last_seen` (forward,
  then the 16-epoch backward probe, then the absolute scan), and `adopt_epoch`
  takes any epoch. Use it only when the user says the sensor was re-provisioned,
  for example after a forward search fails.

**`last_seen` is the caller's.** The firmware keeps no per-sensor last-seen
epoch. While the channel holds an epoch, that epoch is the floor, whatever
`last_seen` says. A receiver that releases the channel or reboots has no floor
until its host supplies one, and the limit in section 7.6 applies.

**Two paths, and the second is the one that otherwise gets written and never
exercised.** With `advertise = on` the receiver does a **forward search against
the key-group hint**, one CMAC per candidate. With `advertise = off` there is no
hint, so the receiver must **trial-verify candidate epochs against the
attestation tag** directly, which costs one block per candidate for Tier I and
`N` blocks for Tier II. An advertise-off node is therefore slower to re-acquire,
not undiscoverable to a keyholder. Both paths are asserted, not just the first.

### 11.4 Layer B — attested clear broadcast, in two tiers

The threat model decides which tier is which. A stranger's sensor on an
overlapping device number is an **identity** question, it is the mainstream
case, and Tier I answers it. Eavesdropping is a confidentiality question and it
is section 11.5. **Injection of forged values is in neither** — shipping the
expensive mechanism that defends against it, on by default, on every strap, was
answering a question nobody in the threat model asked.

Both tiers share one domain byte and are separated by a subtype:

```
nonce_block = epoch[4 LE] || devnum[2 LE] || counter[2 LE] || dom || sub
              || counter_hi[2 LE] || 0x00 x4
                dom = 0x01 CTR keystream | 0x02 spread MAC | 0x03 descriptor MAC
                    | 0x04 compat MAC
                    (0x05 telemetry command, 0x06 enrolment wrap,
                     0x07 provenance MAC: not compat domains)
                sub = 0x01 Tier I | 0x02 Tier II | 0x03 SWITCH/RETURN announcement
                    (0x05, 0x06 reserved for provenance, section 12)
                counter = att_counter (16 bits; counter_hi = 0), or the Tier II
                          window index (32 bits; counter_hi is its high half)
```

**The subtype is inside the nonce and not only in the page.** Without the domain
byte a compat tag and a spread tag can coincide; without the subtype *in the
MAC'd block*, a Tier I and a Tier II tag over the same counter value are
distinguished only by a page byte an attacker chooses. Section 3.3's block is
extended at position 9 rather than duplicated. Positions 10..11 carry the high
half of a 32-bit counter, which only the Tier II window index has, and
positions 12..15 stay zero.

**Section 12 takes the next domain byte and two subtype values.** Domain
`0x07` is the provenance MAC (domains `0x05` and `0x06` are the telemetry
command and the enrolment wrap, `radiant_sec.h`). Subtypes `0x05` and `0x06`
are reserved for provenance and never mean a compat tier: they are the low
nibble of provenance pages `0xF5` and `0xF6` and the direction byte of their
MAC inputs (section 12.1.9). Provenance MAC inputs are not `nonce_block`s and
are computed under per-session keys that no section 3 root derives, so the
reservation is a second fence, not the first.

#### Tier I — identity attestation. Default on.

One self-contained page every `T` seconds, **decoupled from the data rate**:

```
[0]     attestation page number, subtype nibble = I
[1..2]  attestation counter, low 16 bits, LE (monotone, derivable from time,
        carried explicitly)
[3..7]  trunc40( CMAC(K_auth, nonce_block) )
```

- **It covers no payload, and that is the point.** The page proves "this stream
  comes from the holder of `K_auth`, under this epoch" and nothing else. From
  the second verified page on it also proves **bounded lateness**: a page that
  arrives more than about 2 s later than the phase the receiver has learned is
  refused. The first page
  after first contact (a `set_epoch` or an `adopt_epoch` that changes the epoch)
  proves the epoch, not freshness; section 7.6 says why no design can do better.
  An epoch below the one the receiver holds is never that first contact unless
  the caller passes the re-provision flag (section 11.3), so an old session's
  recording cannot reopen it. Because nothing
  outside the page is covered it is **verifiable on receipt**, and a lost packet
  anywhere else costs nothing. See section 7.7.
- **`T` default 20 s, manufacturer-configurable.** At 4 Hz that is one page in
  ~81, **1.2% of slots**. `T` is in *seconds*, so a slower profile spends
  proportionally less, not more.
- **Replay is closed by the counter and the phase, not by payload coverage.**
  `att_counter` is monotone and derivable from elapsed time. A receiver is never
  told where the sensor's epoch began (a hostless strap anchors on its own
  power-up), so it **learns the phase from the air**: on first contact it takes
  the on-air 16 bits as the counter within the held epoch, and if that fails
  the tag it tries once more with the counter resolved from the held anchor
  (which is right for a receiver given the sensor's boot epoch and phase after
  the sensor's counter has wrapped). Neither try moves the epoch, the key or
  the phase unless its tag matches, and a page that fails both is counted
  once. The first verified page locks the phase at `t_sync - counter x T`.
  After that, three
  checks apply in order:
  - **the floor:** a counter at or below the last verified one is a replay;
  - **the staleness slack:** a page more than `2 x JITTER + SLEW` later than the
    lock predicts is a replay, where `JITTER` is 4 channel periods (the slot
    slip a sender's seam adds) and `SLEW` is `T / 4096`. That is about 2 s at
    4 Hz. Both refusals are counted in `tier1_replays`, never as forgeries, and
    neither refreshes the stream verdict;
  - **the tag.**

  Only a verified page moves the phase. A page with a higher counter that pulls
  the phase earlier is trusted in full, because a keyless attacker cannot
  produce a counter the sensor has not reached yet. A page that would pull it
  later moves it by at most `SLEW` per interval, which is how crystal drift is
  tracked. A wrap advances the epoch on both sides, exactly as section 3.5
  requires. A new `T` clears the lock.
- **40 bits of tag, not 48**, because the counter needs two bytes in-page now
  that no window index is implied. 2^-40 per attempt (2^-39 before the first
  lock, where a page can be checked under two counters) against a mechanism
  rate-limited to one attempt per `T` by construction is not the weak link.

#### Tier II — data attestation. Default off.

The original window CMAC, unchanged and now correctly scoped, for a deployment
that genuinely fears injected values rather than colliding sensors:

```
[0]     attestation page number, subtype nibble = II
[1]     window index, low 8 bits
[2..7]  trunc48( CMAC(K_auth, nonce_block || p_1 || p_2 || ... || p_{N-1}) )
```

- **`p_i` is the full 8 transmitted payload bytes**, in transmission order, page
  number included. That is what keeps the mechanism profile-agnostic:
  `radiant_sec_compat.c` never learns what a heart-rate page is.
- **The window is `N` consecutive transmitted messages, not `N` data
  messages**, so the tag covers the common pages, the beacon and the Tier I page
  too.
- **A tag due on message 119 or 120 is owed, not lost.** The seam never offers
  those two slots (they carry the common pages), so a tag that falls due on one
  goes in the first slot after them, and the two pages join the window it covers:
  the window is `N-1` messages, or up to `N+1` when it closes late. The receiver
  counts to the tag rather than to a fixed `N`, accepting `N-1` to `N+1`
  covered messages and treating more as a lost tag. The window index is the
  tag's own slot index over `N`, so it still resolves against the receiver's
  clock. Before this, 17 of 998 windows were lost with no packet lost
  (TODO security item 12, fixed 2026-11-08).
- **The window index is 32 bits in the nonce and 8 on the air.** A sender's
  index is its transmitted-message count since the epoch anchor over `N`, and
  nothing resets that count on a counter wrap, so an (epoch, window index) pair
  never repeats: 2^32 windows is over a century even at `N = 4` and 4 Hz. The
  receiver resolves the full index from its clock, as the nearest of +/-128
  windows to what time predicts, and all 32 bits enter the nonce (positions
  6..7 and 10..11).
- **Replay is closed by a floor.** A window index at or below the last verified
  one is refused before the tag is computed. It is counted in `tier2_replays`,
  not as a forgery, and gives no verdict; it still closes the window, so the next
  one starts clean. Only a verified window raises the floor. `set_epoch`,
  `adopt_epoch`, a configure that changes `N`, and the Tier I page that first
  locks the phase (after either of the first two or a new `T`) clear it,
  because each can move the receiver's index backwards (a first-contact lock
  can move the anchor later). Until a window
  verifies after one of those, a receiver accepts a recorded window, or a run of
  them in order, from within the +/-128-window resolution: the same
  first-contact limit as Tier I (section 7.6).
- **`N in {4, 8, 16, 32}`, default 8 when enabled**, announced in the beacon.
- **The honest regression:** a window CMAC is not self-synchronising under loss
  the way section 3.2's spread tag is, so any lost packet in the window makes it
  unverifiable. Section 7.7 has the numbers.

#### Both tiers ride one page allocation, and downgrade protection is receiver-side

The subtype nibble in byte `[0]` separates them, so the allocation stays at
**two page numbers, not three** (beacon, attestation) — see section 11.8.

Strip the beacon and a naive receiver falls back to clear. The fix is pinning,
and the machinery exists: a channel with a key installed and attestation
expected **reports UNVERIFIED rather than CLEAR** when no attestation arrives.
`CLEAR` keeps meaning "no key here". **Sensor-side advertising is a discovery aid
and never a security decision.** A receiver that completes enrolment pins that
sensor, and unpinning is a deliberate user action.

### 11.5 Layer C — the private-mode switch

**Implementation status (2026-11-14): library only, no shipped caller.** Layer C
(the state machine below, the command path of §11.6 and its replay floor) is
implemented in `radiant/src/profiles/radiant_profile_private.c` and covered by
`radiant/tests/src/test_profile_private.c`, but no shipped image runs it.
Nothing outside the tests calls `radiant_profile_private_attach()` or
`radiant_profile_private_on_command()`. `apps/hrm_ble` links `radiant_profile_compat.c` but
never attaches a compat client (`radiant_profile_hr_set_compat()` is never called), and
no transmitting app lists `radiant_profile_private.c` in its sources. The bridge and
Matter builds of `apps/dongle_thread` turn on `CONFIG_RADIANT_PROFILES`, so
there the file is compiled into the radiant library but nothing references it,
and the linker's section garbage collection drops it. What this section and
§11.6 describe is the library's behaviour, not something a deployed node does
today.

Not an extra channel. **The node stops being an ANT+ sensor and becomes a
RadiANT one.**

```
COMPAT      type 0x78 / 0x0B, clear + attested                <- steady state
   |  trigger: physical action, or an authenticated command from a paired keyholder
   |           (never an unauthenticated over-air request)
   v
ANNOUNCING  SWITCH frames in the clear over a K-message countdown, beacon
   |        promoted to 1 in 8. Skipped entirely when announce = silent
   v
PRIVATE     type 0x60, telemetry envelope, X_CONF + X_AUTH    <- existing, unmodified
   |  revert: authenticated command, physical action, bounded maximum duration,
   |          power cycle, channel close
   v
RETURNING   RETURN frames from the private channel, same countdown shape
   |        Skipped when announce = silent, and unavailable on a power cycle or crash
   v
COMPAT
```

`private_policy = always` boots straight into PRIVATE and never enters COMPAT —
that is today's `radiant_sec` node, named as a policy state so the axis is
complete.

**The switch is announced to everyone, in the clear, or 1:N is broken.** The
command comes from *one* keyholder; the stream has *N* listeners. A node that
acts on it and vanishes gives the receiver that asked a clean handover and every
other keyed receiver a dropout — a feature that works on the bench with one head
unit and fails in the room.

SWITCH and RETURN are frame indices in the **beacon page's** existing frame set,
which grows to four frames for the duration of a countdown:

```
frame 2   [1] = 0x23   SWITCH/RETURN frame A
  [2]     target device type (bits 6:0); bit 7 must be 0
  [3..4]  target device number, LE
  [5..6]  target channel period, LE
  [7]     bits 7:6 reason: 0 command, 1 physical, 2 timeout-revert, 3 reserved
          bits 5:0 countdown, in units of one promoted beacon interval
                   (8 transmitted messages)

frame 3   [1] = 0x33   SWITCH/RETURN frame B
  [2..7]  trunc48( CMAC(K_auth, nonce_block || frame_A) ), sub = 0x03,
          att_counter from Tier I
```

**Frames 0 and 1 restate the new count for the duration**, becoming `0x03` and
`0x13` rather than the steady state's `0x01` and `0x11`. That is not a second
convention: byte `[1]` is `(index << 4) | (count - 1)` and the count is the size
of the set the frame belongs to, so a set that grows to four says four in every
frame of it. It is written down because it is the obvious thing to get wrong —
the frame indices that change are the ones a reader looks at, and leaving frames
0 and 1 saying "two in this set" would tell a receiver that heard only those two
that no announcement was running.

**The countdown in frame A's byte `[7]` counts promoted beacon intervals, not
messages.** Six bits of messages would reach 63 and the longest legal countdown
is `K = 128`; six bits of eight-message intervals reaches 504. Multiply by
`8` — the promoted beacon rate, which is exactly why the countdown is expressed
in it — to get messages.

Five rules, each load-bearing:

- **Clear, but self-authenticating — it carries its own tag.** Tier I covers no
  payload and Tier II is off by default, so the announcement cannot lean on
  either: frame B tags frame A's full 8 transmitted bytes. It is verifiable on
  receipt, needs no window to close, survives loss of every other packet, and
  replays fail on the counter. **A receiver acts on a SWITCH frame only after
  its tag verifies**; an unverified one is logged, counted and ignored, and the
  cost of ignoring it is the re-acquisition path, which is already built.
- **Therefore private mode requires a key.** Without a tag the announcement is an
  unauthenticated "everybody follow me to channel X" — a one-packet herding
  attack strictly worse than the mute attack this design already refuses. See
  the dependency in section 11.6 and its one exemption.
- **The countdown is long enough to be received, and the beacon rate rises to
  meet it.** During a countdown **beacon slots are promoted to 1 in 8**, aligned
  to the attestation window. Default `K = 64` messages (~16 s at 4 Hz) gives ~8
  copies; `K in {16, 32, 64, 128}`. The airtime cost is real — ~12% of slots —
  and it is bounded to the countdown and paid only at a switch.
- **Receivers act on countdown expiry, not on receipt.** A late-joining receiver
  reads the remaining count out of the frame, so every keyed receiver retunes on
  the same message. That is what makes a handover look like a handover rather
  than N independent dropouts.
- **The return trip is announced the same way.** The revert paths that cannot
  announce — power cycle, crash — are exactly the ones where the receiver
  searches anyway, and the compat channel is what it finds.

**The switch lands on 1 M GFSK / RF 57 and moves afterwards through the ordinary
descriptor mechanism.** One change at a time. A SWITCH frame carrying target PHY
and RF index would arrive private, coded and off-57 in one step, and a keyholder
that missed it would have to search PHYs and frequencies as well as device
numbers — turning a solved re-acquisition problem into an unsolved one.

#### The locator is derived, which is what makes the announcement optional

```
private devnum = trunc16( CMAC(K_id, "priv" || epoch) ), 0x0000 excluded (ANT wildcard)
collision:       rederive with a 1-byte suffix, 0x00, 0x01, ... ; a searching
                 keyholder tries the first four before falling back to a wildcard
                 search on the private device type
```

Any holder of the root key computes where the node went from the epoch it
already has. That does three things: the SWITCH frame becomes an **optimisation
that saves a search rather than the only way to find the node**; a newly
enrolled receiver finds a node that is *already* private with no announcement to
have missed; and an observer without the key cannot predict the locator.

`devnum = per-boot` (section 11.6) derives the compat device number the same
way, under the distinct label `"boot"` rather than `"priv"`, so that a node's
compat number and its private number are never equal and never derivable from
one another.

#### `announce` is a setting, and `silent` is a supported mode

| `announce` | On air | Existing keyholders | Observer without the key |
|---|---|---|---|
| **`broadcast`** (default) | SWITCH/RETURN frames, countdown, beacon promoted to 1 in 8 | follow on the same message; gap ≈ retune time | learns X and Y are one node, cheaply |
| **`silent`** | nothing; the channel simply closes | rederive the locator and re-acquire; gap ≈ search time | timing correlation only |

**`silent` is not "the announcement failed".** No SWITCH frames, no locator
fields, no pending-switch bit, no beacon promotion. **`silent` buys
unlinkability and pays in availability; `broadcast` is the reverse. Neither is
"more secure"**, and the docs quote the measured gap rather than "a short
search".

**A close, not a mode flip on the same channel.** Keeping device type `0x0B`
alive while emitting only unknown page numbers leaves a head unit showing a
connected sensor with no data — a failure mode users report as a bug. Dropping
the channel looks like walking out of range, which users understand. **While
private, a Garmin head unit and Zwift see nothing at all.** That is the price of
confidentiality and there is no version of it that is cheaper — and it is what
the Kconfig help text says, because the person choosing this is reading
`menuconfig`.

### 11.6 Policy is configuration, and the default is that none of this happens

A RadiANT strap must be configurable as a plain, permanently-open ANT+ sensor.
That is not a degraded mode; it is the setting most straps should ship in.

| Setting | Values | Default | What a legacy receiver sees |
|---|---|---|---|
| `advertise` | off / on | **on** | one extra unknown page in 121 (0.8%) |
| `attest_id` (Tier I) | off / on, interval `T` | **on, `T` = 20 s** | one extra unknown page in ~81 at 4 Hz (**1.2%**) |
| `attest_data` (Tier II) | off / on, `N in {4, 8, 16, 32}` | **off** | when on, one page in `N` — the expensive tier |
| `private_policy` | `never` / `physical` / `command` / `always` | **`never`** | `never`: a normal sensor, forever |
| `announce` | `broadcast` / `silent` | **`broadcast`** | nothing either way; SWITCH frames are an unknown page number |
| `enrol` | `closed` / `physical` / `open-window` | **`physical`** | nothing; pairing frames are an unknown page number |
| `devnum` | `fixed` / `per-boot` | **`fixed`** | `fixed`: a normal sensor. `per-boot`: re-pairs each session |
| `period` | the target profile's permitted rates | **the profile's standard rate** | must match, or the receiver cannot track at all |

**`private_policy` defaults to never**, and the four states are:

- **`never`** — a byte-exact ANT+ sensor for its whole life. It refuses an
  authenticated switch command from a keyholder it trusts, and **counts the
  refusal**.
- **`physical`** — switches only on a physical action at the node (button,
  magnet, strap re-seat). No over-air path exists at all.
- **`command`** — physical action *or* an authenticated command from a paired
  keyholder, using the existing `RADIANT_SEC_LABEL_CMD` key. A strict superset
  of `physical`. Its bytes are below.
- **`always`** — never appears as an ANT+ sensor; boots straight onto `0x60`.

Three rules on top:

- **Policy is set out of band, never over the air.** A `never` node that a
  stranger — or a paired keyholder — can talk into becoming a `command` node has
  no policy; it has a suggestion. Downgrading `command` -> `never` is likewise
  not an over-air operation: it would be a mute attack wearing a safety hat.
- **Three surfaces, one value, one precedence rule: NVM if provisioned, else
  Kconfig; the host message writes NVM** rather than shadowing it. Kconfig gives
  the compile-time default (`RADIANT_SEC_COMPAT_POLICY_*`, default `NEVER`); a
  new host message in the shape of `0xF1`'s switch-bit byte serves a dongle or a
  bench node; the persisted value of ADR 0009 is the authority for a hostless
  strap. Three sources with an unstated precedence is a bug report waiting six
  months.
- **Attestation is independent of `private_policy` in one direction only.**
  Attestation with policy `never` is a perfectly good configuration and probably
  the most useful one here: a strap that is byte-exact ANT+ to every receiver in
  the room and provably itself to the one holding its key. The reverse is
  refused — `private_policy != never` requires `K_auth` and Tier I, because a
  `command` trigger needs an authenticated command and a `broadcast`
  announcement needs its frame-B tag. **`physical` + `silent` is the one
  exemption**: with no announcement there is nothing to forge and no over-air
  trigger to authenticate, so that combination is permitted with both tiers off
  — a button-only, manually-provisioned node whose only on-air security surface
  is the ciphertext itself.

#### The command's bytes, and the key they are under

The trigger is one inbound eight-byte message, arriving as **acknowledged
data** exactly as an enrolment frame does:

```
[0]     page number. Not examined by the receiving layer - the caller has
        already filtered on it - but COVERED BY THE TAG, so nothing an
        attacker can rewrite sits outside it
[1]     0x00 = (index 0 << 4) | (count 1 - 1): a ONE-FRAME SET on the framing
        convention of section 11.5. That is what keeps the command off a page
        number of its own, and what makes it unmistakable for an enrolment
        frame, whose count is six
[2]     the operation: 0x01 go private, 0x02 return to compat. TWO EXIST
[3..7]  trunc40( CMAC(K_cmd, nonce_block || [0..2]) ), sub = 0x04
```

- **Under `K_cmd`, not `K_auth`, and that is the whole reason the key hierarchy
  has a fourth label.** Every receiver holds `K_auth` in order to *verify* the
  node; if commands were signed with it, every receiver could mute the sensor
  for every other one. `sub = 0x04` separates it inside the block as well,
  because "it is under a different key" is a property of the deployment rather
  than of the block.
- **The counter is Tier I's, derived from time on both sides and carried
  nowhere.** A recorded command replayed into a later interval fails the tag.
  There is no counter field a sender could choose.
- **A replay inside the same interval meets a per-operation floor** (in the
  library; no shipped image calls it yet, see the status note in §11.5). The tag
  binds only (epoch, interval, operation), so a recorded command verifies again
  until its interval ends, and with `T` up to 3600 s the rate limit below does
  not cover that: the owner sends go-private, then return two minutes later, and
  a replayed go-private would mute the sensor again. The node keeps the tag of
  the last *accepted* command for each operation and refuses a byte-identical
  one (counted as `refused_replay`). The cost: the same operation cannot be
  issued twice in one interval, because two genuine copies are the same bytes
  as a replay. A retransmission while already in the target state is still
  acknowledged as idempotent. A transition that fails at commit (the countdown
  ran out but the channel would not open or close) does not arm the floor, so
  the owner can resend in the same interval; the rate limit still counts it.
  The floor lives in RAM, so a re-arm without a reboot (same epoch) clears it,
  as it clears the rate limit.
- **There is no policy operation and its absence is deliberate.** An
  unrecognised operation is counted and dropped rather than reserved for a
  later meaning, so a well-tagged message shaped like a policy change changes
  nothing. See the rejected alternatives in ADR 0008.
- **Accepted commands are rate-limited**, one per minute by default, measured
  from the last *accepted* one. That is not a defence against an attacker - the
  tag is that, and a party holding `K_cmd` is a keyholder - it is a bound on
  what one buggy or captured receiver can do to the other N-1 listeners, each
  of whom pays a countdown and a retune for every command the node takes.

**The Kconfig symbols**, in `src/profiles/Kconfig` beside the `enrol` choice:
`RADIANT_PRIVATE_POLICY_NEVER` / `_PHYSICAL` / `_COMMAND` / `_ALWAYS`,
`RADIANT_PRIVATE_ANNOUNCE_BROADCAST` / `_SILENT`, `RADIANT_ATTEST_ID`,
`RADIANT_PRIVATE_COUNTDOWN` (K) and `RADIANT_PRIVATE_MAX_S`. The dependency
above is expressed there as `depends on`, so the refused combinations cannot be
selected, and again as a `BUILD_ASSERT` in `src/profiles/radiant_profile_private.c`, so
they cannot be reached by a defconfig fragment that bypasses the choice.

**On `devnum`:** `fixed` is the default because a stable device number is a
feature users rely on — people learn their sensor's number, and seeing it is how
they know at a glance that the right device is active, which matters most in
exactly the crowded room where an unfamiliar number would be alarming.
`per-boot` is **identity Tier 2 of section 4**, already approved and opt-in, and
is not a reopening of `X_PRIV`: a re-roll at power-up costs nothing at the link
layer because a rotation never happens while a channel is open. Use section 4's
vocabulary; do not invent a third name for it.

**On `period`:** within a profile the receiver's channel period must match the
sensor's or the channel cannot open at all — a harder failure than skipping an
unknown page. The choice is from the set the target profile's document actually
permits, including its defined half- and quarter-rate variants, enumerated per
profile and registered in `docs/profile-registry.md`.

### 11.7 Layer D — adding a receiver to an existing network

A user buys a second head unit in March and must be able to add it to a strap
set up in January, without re-provisioning the first head unit and without
taking the strap apart. **Enrolment is additive and disturbs nothing**: the group
is rooted in one symmetric key, so adding a receiver means giving that receiver
the root — no epoch change, no re-keying, no interruption, and existing
receivers observe nothing. A verify-only receiver is the same operation with the
same key.

Key delivery is **over-air pairing on a physical trigger for anything without a
port, and host/USB provisioning for anything with one.** A printed key or QR
code genuinely defeats MITM rather than merely mitigating it and remains the
recommendation for a product with a manufacturing step; it is not a v1 bench
answer. The `enrol` setting picks the path:

- **`closed`** — no over-air enrolment ever. This is what
  `radiant/include/radiant/radiant_sec.h` already recommends for
  anything that matters, and that recommendation is not weakened here.
- **`physical`** (default) — a bounded window opened by a physical action,
  reusing `RADIANT_SEC_PAIR_TIMEOUT_DEFAULT_S = 60`. One pairing per window.
- **`open-window`** — a window a *current* keyholder opens with an authenticated
  command, for a node with no button and no host. Rate-limited, bounded, and the
  weakest of the three; its Kconfig help says so.

Four rules:

- **Enrolment works while the node is private.** The window opens on whichever
  channel the node is currently on — the frames are additional pages, not a
  channel change — so existing listeners keep their stream throughout. A node
  does not have to leave private mode to gain a receiver.
- **A newly enrolled receiver finds an already-private node without an
  announcement**, because the locator is derived. Enrolment therefore does not
  depend on the `announce` setting at all.
- **Enrolment is visible.** The pairing-open state is a beacon bit and a
  descriptor bit, which the receivers that already exist see over the air. A
  completed enrolment also increments a counter beside the root it delivered:
  `struct radiant_sec_stats`, which the `0xF4` report carries at `[24..25]`,
  or `struct radiant_sec_compat_stats` on a compat channel (section 11.7.2).
  That counter is read on the node that did the enrolment; other receivers
  cannot see it over the air. An enrolment the owner did not perform is the
  whole attack; making it silent would be the mistake.
- **Over-air enrolment is unauthenticated Diffie-Hellman, and its fingerprint
  protects against nothing an attacker computes.** It is one-sided, because a
  strap has no display, and it is **grindable**: the six-frame exchange has no
  room for the nonce commit/reveal that `0xF5` pairing now carries (section
  7.4, amended 2026-11-13), so enrolment goes through
  `radiant_sec_pair_peer_uncommitted()`, whose six digits are a function of the
  two public keys alone. A man in the middle who answers the window can search
  key pairs offline (about 10^6 X25519, under a minute on a laptop) until the
  receiver shows whatever digits it likes. That function is named for what it
  is and the host's `0xF5` surface cannot reach it, so the weakness stays
  confined to the over-air path.
- **What does guard enrolment is everything around the exchange**: the bounded
  window, one pairing per window, a physical trigger, the visible pairing-open
  bit and enrolment counter (rule 3), and optionally reduced TX power so the
  attacker has to be in the room. `closed` remains the recommendation for
  anything that matters. Section 7.4's amendments are the long form and are not
  restated here so that there is one copy of them.
- **The exchange delivers the root; it never replaces it.** The X25519 key the
  window agrees is pairwise and becomes nobody's root: the node uses it only to
  wrap the root its channel already holds (the compat context's on a compat or
  private node, the secured context's otherwise) and sends that, in the frames
  of section 11.7.1, after the window closes. The node's root, epoch and stream
  are untouched, so a receiver already listening keeps verifying, and the
  receiver that answered installs the same root those receivers hold. Whoever
  wins a window - including a man in the middle - gains a copy of the root, not
  the existing receivers' place; that is the reason the mitigations above
  still matter. A copy of the root is every epoch's keys, so it also opens
  traffic recorded under that root BEFORE the window, and the receivers
  already enrolled see nothing: the enrolment counter on the node is the only
  trace. Replacing the root at a window would bound that to future traffic,
  at the price of locking out every receiver already enrolled. The project
  owner accepted the additive design with this trade-off on 2026-11-14
  (security review 2026-11-13, item 6). A node whose
  channel holds no root at all has nothing to deliver and nobody to lock out,
  so its first enrolment installs the exchange's enrolment root as its first
  and delivers that. Like any new root
  it leaves that node pending (section 3.5: secured-range pages withheld and
  dropped) until an epoch is set.

The wrap, with `PKlo`/`PKhi` the two public keys ordered by value and `PRK` the
condensed DH output (section 7.4):

```
K_wrap  = CMAC_PRK("RADIANT-enrl-wrap\0" || PKlo || PKhi)
K_wrap' = CMAC_PRK("RADIANT-enrl-wmac\0" || PKlo || PKhi)
n       = nonce_block(0, 0, 0, dom = 0x06)
ct      = AES-CTR(K_wrap, n, root)                          16 bytes
wrapped = ct || trunc64( CMAC(K_wrap', n || ct) )           24 bytes
```

Both keys are fresh per exchange and each seals one root, so the constant nonce
is never reused under a key; domain byte `0x06` keeps the block apart from
every other use of section 3.3's layout. The receiver checks the tag in
constant time before it decrypts anything. A tag that fails installs nothing
and leaves the receiver waiting for the next copy, so a forged or torn delivery
does not cost it the enrolment. The receiver binds the root to its channel's
device number (for a receiver, the node's) and is pending until its epoch is
set, as after any key install: nothing secured goes out in the clear or is
accepted unverified in between. Installing a root the receiver already holds
is a no-op that keeps its epoch. In the code: the node side is
`radiant_sec_pair_peer_uncommitted()`, driven by `radiant_profile_enrol.c`; the
receiver side is `radiant_sec_pair_join()` then
`radiant_sec_pair_accept_root()`, which no application wires yet.

Removal is not the mirror of addition — section 7.3.

#### 11.7.1 The bytes: a six-frame set, in the beacon page's own set

Enrolment gets **no page number of its own**, for the reason 11.8 gives about
the 7-bit namespace and for the reason SWITCH and RETURN get none: the public
key rides the beacon page's existing frame set as six additional frames, and
the set grows from two to eight for the duration of the window.

```
frames 0, 1   the ordinary beacon (11.2), with the pairing-open bit set and
              byte [1] restating the new count: 0x07 and 0x17, not 0x01/0x11
frames 2..7   [1] = ((2 + k) << 4) | 0x07,  k = 0..5
              [2..7]  bytes 6k .. 6k+5 of the 36-byte enrolment set
```

The 36-byte set is **32 bytes of X25519 public key followed by a 4-byte set
check**, `trunc32( CMAC(all-zero key, pubkey) )`. Six frames of six payload
bytes is exactly 36, so there is no spare byte and nothing whose meaning is
undecided.

**The set check is integrity, not authentication**, and the distinction is what
it is for. There is no shared secret during pairing, so an attacker who rewrites
the key rewrites the check with it — that attack is the man in the middle and
the fingerprint is what answers it. What the check catches is the failure the
framing convention cannot: byte `[1]` says *which frame* this is and never
*which key it belongs to*, so a receiver that joined as one window closed and
another opened would otherwise splice two halves into a key neither end holds,
derive a shared secret that is simply wrong, and see no error anywhere. Four
bytes make that a rejected set instead of a silent one.

**The beacon rate is promoted to 1 in 8 for the duration**, the same rate
11.5's countdown uses, and here it is arithmetic rather than symmetry: at the
steady one-frame-per-121-message cadence an eight-frame set needs four minutes
at 4 Hz, and a 60-second window would close having transmitted a quarter of a
public key. At 1 in 8 the set goes out in 16 s and repeats three times inside
the window. The cost is 12.4% of slots, bounded by the window, and paid only
while a user is holding a button. Messages 119 and 120 are never displaced, so
the common-page interleave is untouched.

**A node with `advertise = off` has no beacon frames, so its set is the six
enrolment frames alone** — count 6, indices 0..5 — and it carries no
pairing-open bit because it has no capability field to carry one in. The window
is still visible: the frames themselves are.

**The peer answers over ANT acknowledged data**, six eight-byte payloads
carrying **its own** six-frame set — count is always 6 and the indices are 0..5,
because the receiver has no beacon set to extend. Acknowledged rather than
broadcast so the peer learns each frame arrived; six independent exchanges
rather than a burst because a burst fails whole and these frames are
individually indexed and idempotent, so a lost frame costs a retransmission
rather than a key. Nothing new is built for this: `radiant_transfer_on_data()`
already acknowledges an inbound packet inside the measured 1.55 ms turnaround
and hands the payload up through `radiant_transfer_ops::rx_data`.

**The root follows in four frames, once the window has closed.** Once the
peer's set completes, the window closes (one pairing per window), the
pairing-open bit drops, and the set shrinks to six:

```
frames 0, 1   the ordinary beacon, pairing-open bit clear, count 6: 0x05, 0x15
frames 2..5   [1] = ((2 + k) << 4) | 0x05,  k = 0..3
              [2..7]  bytes 6k .. 6k+5 of the 24-byte wrapped root
```

Four frames of six bytes is exactly the 24-byte wrapped root (11.7), so again
there is no spare byte. There is no set check: the tag covers every byte, and a
set spliced from two deliveries fails it. A node with `advertise = off` sends
the four frames alone, count 4, indices 0..3. The block goes out three times
(each frame three times, counted in frames sent rather than time), the same
three passes the window's set gets; at the promoted rate a six-frame set takes
48 messages, about 36 s of the 12.4% cost at 4 Hz, paid only after an
enrolment. Then the set is the plain beacon again. Nothing acknowledges it; a
receiver that missed every pass needs another window. A new window is refused
while a delivery runs.

**The count tells the two sets apart.** A node with a beacon sends 8 frames
during the window and 6 while delivering; one without sends 6, then 4. A
receiver learns which kind of node it faces from the window, since it cannot
answer before it has the node's key, so the count it then waits for is
unambiguous. A set misread anyway fails its own check, the set check or the
tag, and installs nothing.

**The interlock, recorded before it bites.** Layer C's SWITCH and RETURN frames
are pinned at indices 2 and 3 (11.5), which is where the enrolment block also
starts. A countdown and an enrolment window (or its delivery) must not run at
once, and whichever arrives second is refused. There is one client of that
frame set today; the arbitration belongs to the phase that adds the second.

#### 11.7.2 The counter, and where a host can read it

A completed enrolment increments `enrolments` in the stats of the context whose
root it concerns. For `0xF5` that is `radiant_sec_pair_peer_nonce()` installing
its key. For this window it is the node sealing its root for delivery
(`radiant_sec_pair_peer_uncommitted()`, once the peer's key is accepted) and
the receiver installing it (`radiant_sec_pair_accept_root()`). So it counts
pairings that took rather than pairings that were attempted: a refused
small-order peer key, a commitment that does not open, or a wrapped root whose
tag fails leaves it alone. It counts the `0xF5` host exchange and the over-air
window alike, because from the group's point of view they are one event.

**Where it lives follows the root.** A secured channel's root counts in
`struct radiant_sec_stats`. A compat channel's root, which is what a compat or
private node delivers, counts in `struct radiant_sec_compat_stats`
(`radiant_sec_compat_get_stats()`), so a compat-only node is never given a
secured context just to hold the number. A node whose first root came from the
window counts in `struct radiant_sec_stats`, because that is where the root
went. The `0xF4` report described next carries only the first.

**A host reads it from the `0xF4` report, at `[24..25]`** (u16 LE, saturating
rather than wrapping, like every other `0xF4` counter). `0xF4` carries a
structure version at `[1]`, and fields are only ever added at the end, so an
offset is never reused and a later field does not break a reader. The version
stays 1 throughout the beta whatever is added: a reader tells which fields a
reply carries from its length. Version 1 is the first to carry `enrolments`. On the device itself,
`radiant_sec_get_stats()` reads the same counter.

**The reader is a host on the node that did the enrolment.** The counter is not
transmitted, so the other receivers in the group cannot see it over the air.
What they can see is the pairing-open beacon and descriptor bit while a window
is open (section 11.7, rule 3).

### 11.8 The page allocation, and the conventions the checker enforces

Page numbers are a **per-profile namespace**, and heart rate is the tight one:
byte 0's high bit is a page-change toggle, so its page numbers are 7-bit and
nothing >= `0x80` is expressible. Two numbers are needed and they must be **the
same numbers in every compat profile**, so a receiver has one rule.

- **The allocation is exactly two page numbers, not three.** SWITCH and RETURN
  do not get their own number: they are frame indices in the beacon page's
  existing frame set (section 11.5), displacing ordinary beacon frames for the
  duration of a countdown. The two attestation subtypes ride one contiguous,
  nibble-aligned attestation claim rather than two independently verified
  numbers. A third page number is recorded and rejected on the 7-bit namespace
  alone; nothing else about the design would change.
- **`device type 0x79 can never carry an additional page`**, permanently — it
  has no page-number byte, so an inserted page decodes as speed and cadence and
  steps four accumulators. `0x7A`/`0x7B` are checked individually before either
  is included.
- The numbers themselves are confirmed against each profile document and
  registered in `docs/profile-registry.md`, where every compat row carries the
  token **`RadiANT compat`** in its Name column so the allocation cannot
  silently drift. `scripts/check_profile_registry.py` asserts the arity, the
  7-bit bound, the cross-profile agreement and the `0x79` exclusion.

**The confirmed allocation is `0x70` beacon, `0x71`-`0x72` attestation**, the
same numbers on `0x0B` and `0x78`. The attestation claim is a **contiguous,
nibble-aligned pair** rather than a single number, and that follows from the
pins above rather than relaxing them: byte `[0]` is the page number, the subtype
nibble lives in byte `[0]`, and neither tier has a spare bit anywhere else —
Tier I spends `[1..2]` on the counter and `[3..7]` on a 40-bit tag, Tier II
spends `[1]` on the window index and `[2..7]` on a 48-bit tag. So the page byte
is `0x70 | sub`, derived from the same nibble the nonce carries at position 9,
and the two tiers cannot share one byte-`[0]` value. What "two page numbers, not
three" refuses is a **third independent claim** — a Tier II page allocated
elsewhere in the namespace and verified on its own terms — and that stays
refused. `0x73`, which subtype `0x03` would imply, never appears on air at all:
the announcement rides the beacon page's frames 2 and 3, which is precisely how
the third number is avoided.

Two risks recorded rather than solved: a manufacturer-specific page number is
only unique per manufacturer id, so collision with a vendor's private page on
`0x0B` is possible — mitigated by the beacon's version field and by the
attestation MAC failing closed; and the heart-rate toggle-bit sequence must not
be disturbed by inserted pages, which is **a bench question against a real head
unit, not a documentation question**.

**Provenance (section 12) is a separate allocation and the two-number rule does
not cover it.** It uses `0xF5` and `0xF6` (`0xF0 | sub`, subtypes 5 and 6), in
the manufacturer-specific range `0xE0`-`0xFF` that only **non-toggle** device
types can express. Bicycle Power (`0x0B`) and FE-C (`0x11`) carry both pages.
Weight Scale (`0x77`) carries `0xF6` for standalone objects. Heart rate's
page byte cannot carry these allocations.
Their registry rows carry the token **`RadiANT provenance`** rather than
`RadiANT compat`, and the checker's rule for them is the range and the
non-toggle type, not the 7-bit bound. A provenance channel and a compat channel
are mutually exclusive in v1: `0x0B`'s one scheduler client seam cannot carry
both, and a device configured with both on one channel refuses at init.

### 11.9 What compat mode does not defend against

- **Injected values, unless Tier II is on.** Tier I proves who is speaking, not
  what they said. That is the threat model's answer, not an oversight.
- **A recorded Tier II window at first contact.** Tier II's replay floor
  (section 11.4) starts empty after `set_epoch`, `adopt_epoch`, a change of `N`,
  or the first Tier I lock, so the first window a receiver verifies
  after one of those may be a recording from the last +/-128 windows. Once one
  window verifies, every window at or below it is refused.
- **A watched switch. `Tier 2 unlinkability does not survive a switch that an
  observer watches`** — a passive observer present at the moment learns that
  compat device number X and private device number Y are the same node. It would
  learn the same from the timing of one disappearing as the other appears, so
  the announcement does not create the linkage; it makes it cheap. `silent`
  narrows it to timing correlation and does not remove the fact that the node
  was visibly an ANT+ sensor before the switch.
- **Confidentiality on someone else's receiver.** The honest sentence, and it
  belongs in the README rather than buried here: **RadiANT gives integrity
  everywhere and confidentiality wherever you own the other end.** A rider with
  their own head unit or their own PC running Zwift through a RadiANT dongle
  gets full privacy; a rider on a gym's equipment does not, and cannot, because
  those receivers only understand ANT+.
- **Jamming and channel flooding.** Attestation lets a receiver ignore a forged
  sensor; it cannot stop a hostile transmitter occupying the RF channel.
  Availability against an active attacker is out of scope for any design that
  lives inside ANT.

---

## 12. Device provenance: signed statements and verifier sessions

**Decided in `docs/decisions/0026-device-provenance-decision-gate.md`; this
section is the spec that ADR records.** Sections 1 to 11 are symmetric: every
keyholder can forge, so none of them can show a third party where a number came
from. This section is asymmetric. A device holding a manufacturer-certified
P-256 key signs what it measured, and a remote verifier (in the primary use
case, a virtual-race server) checks it through relays it does not trust: the
rider's dongle and game client. It is enabled by
`CONFIG_RADIANT_SEC_PROVENANCE` (default n, depends on `CONFIG_RADIANT_SEC`).
`security.conf` does not enable it.

**Naming.** This layer is **provenance**, never "attestation": section 11's
attestation tiers and `RADIANT_ATTEST_ID` already own that word.

**Two layers, so a second carriage adds a section and not a second spec.**

- **12.1 and 12.2 are transport-neutral.** The certificate, the statements,
  the close, the domain labels, the session keys, the MAC inputs, the full tag
  before truncation, the device's observable timing rules and the verifier's
  rules. Nothing in them names an ANT page, a slot or a frame.
- **12.3 is the ANT carriage.** Page numbers, request and response frames,
  truncation of the tag to 32 bits, transfer states, rate limits, the FE-C and
  Bicycle Power slot rules, and airtime.
- **12.4 is the reference host interfaces** (relay to scorer, scorer to race
  server), which nothing on the air depends on.
- **12.7 is the Bluetooth LE carriage.** The GATT link carries the same
  signed objects and supplies whole checkpoint fields to the verifier.

**Device timing rules are stated as observable behaviour** (when a value is
latched, when a time is taken), never in terms of RadiANT's scheduler, so a
manufacturer on another ANT stack can implement this section from the text.

**Normative words.** *Shall* and *never* are requirements a test can fail.
*Reference* marks a value the race server or verifier uses by default and a
platform may change in its policy. **Provisional** marks a value set before the
bench (ADR 0026): every provisional value is a Kconfig default or a verifier
policy value. **None is a wire field and none sits inside a frozen vector.**

**Worked examples are generated, not written here.** Every example byte string
for this section (a complete session open, a retransmission, each object, each
MAC input, the candidate-generator cases) is generated by the codec in
`tools/ant_provenance.py` into `tools/vectors/provenance/examples.md`
([the directory's README](../tools/vectors/provenance/README.md)). That file
is provisional until vector set 1 is frozen; after that a wire change needs
the owner. Where prose and generated example disagree, the prose is
normative and the example is a bug. **A vector whose content depends on a
provisional value carries that value as an explicit input** (the
reconstruction bound, the floor T and admission budget that decide a granted
T, `F`, a policy window): the vector states the value it was generated with,
so phase C moving a default never changes a frozen vector's content.

**Conventions used throughout 12.1 to 12.4.**

- Integers in every object, MAC input and carriage frame (12.3: the page `u16`
  fields, the RESEND mask) are **little-endian** unless stated.
  Public keys and signatures are big-endian, as SEC 1 encodes them.
- `||` is concatenation. `u8`, `u16`, `u32` are unsigned; `s8` is two's
  complement. A field named *reserved* is zero when sent, and a receiver
  rejects the object if it is not zero.
- "Page `0xF5`" and "message `0xF5`" are different things: the first is an ANT
  data page, the second a host serial message (section 9). This section always
  writes which one.
- `SHA-256` is FIPS 180-4. `ECDSA` is FIPS 186-5 on P-256 with SHA-256; a
  signature is **raw `r || s`, 64 bytes, big-endian, no DER**. Devices sign
  deterministically (RFC 6979); a verifier accepts any valid signature, so a
  backend without RFC 6979 is wire-compatible. A verifier rejects a signature
  whose `r` or `s` is outside `[1, n - 1]`, checked as received, never reduced
  modulo `n` first. No low-S rule is applied (12.1.1 says why that is safe).
  `ECDH` is SEC 1 on P-256; the shared secret `Z` is the 32-byte big-endian
  x-coordinate.
- **Every public key is validated before use, on both sides.** A verifier
  decompresses each root, batch, device and device-ephemeral key (SEC 1
  2.3.4: prefix `0x02`/`0x03`, `x < p`, a square root exists) and rejects
  one that fails or is the identity; the device validates the verifier's
  64-byte key (12.1.6). `HKDF` is RFC 5869 with SHA-256.
  `CMAC` is AES-128-CMAC (NIST SP 800-38B), the same primitive section 3 uses.

### 12.1 Transport-neutral objects

#### 12.1.1 Identifiers and hashes

```
channel_id        = devnum[u16] || devtype[u8] || txtype[u8]          4 B
                      devtype with the pairing bit (bit 7) clear
key_id(pub)       = SHA-256(compressed pub)[0..7]                      8 B
key_fingerprint   = SHA-256(compressed device pub)                    32 B
cert_hash         = SHA-256(label_cert || cert[0..55])                32 B
batch_hash        = SHA-256(label_batch || batch[0..55])              32 B
statement_hash    = SHA-256(TBS)    for any statement or close        32 B
```

- **Every hash of a signed object covers the signed bytes and excludes the
  signature.** ECDSA signatures are malleable (`s` and `n - s` both verify). A
  hash over the signature would give one certificate two hashes, so a
  revocation by certificate hash, or the one-entrant rule, could be dodged by
  flipping `s` on the air; and an opening-statement hash over the signature
  would let a relay split the session key derivation. Excluding the signature
  closes all three, which is why no low-S rule is needed.
- **Identity is the certificate's device key.** A channel ID is an attribute
  the device signs, never an identity on its own. The one-entrant rule
  (12.2.9) keys on `key_fingerprint`, so a superseded and a reissued
  certificate for one key count as one device.
- **The full four-byte channel ID is signed**, including the transmission type
  and its extended device-number nibble. A verifier takes the serving channel
  ID from the channel it heard; it never guesses one.

#### 12.1.2 Domain labels

Every signature and the session KDF start from a **32-byte label**: the ASCII
text below, padded with `0x00` to exactly 32 bytes. One table, so no two
object kinds can share a signing input.

| Name | Text (then `0x00` to 32 B) | Signs or derives |
|---|---|---|
| `label_cert` | `RadiANT pv1 certificate` | device certificate (12.1.3) |
| `label_batch` | `RadiANT pv1 batch certificate` | batch certificate (12.1.3) |
| `label_stmt` | `RadiANT pv1 statement` | plain or session-opening statement, vouch = 0 |
| `label_stmt_neg` | `RadiANT pv1 negative statement` | plain or session-opening statement, vouch != 0 |
| `label_close` | `RadiANT pv1 close` | signed close, no vouch bit ever set in the session |
| `label_close_neg` | `RadiANT pv1 negative close` | signed close, any vouch bit set now or since open |
| `label_revoke` | `RadiANT pv1 revocation list` | revocation list (12.1.12) |
| `label_kdf` | `RadiANT pv1 session kdf` | HKDF salt (12.1.7) |
| `label_rekey` | `RadiANT pv1 rekey endorsement` | **reserved**: re-key endorsement, KMU phase (12.1.12) |
| `label_rollover` | `RadiANT pv1 root rollover` | root rollover (12.1.12) |

- **A negative object fails closed.** A verifier that knows only the positive
  labels cannot verify a negative statement or close, because the label is
  inside the signed bytes.
- **The re-key label is reserved in v1.** No v1 device produces it and a v1
  verifier never accepts a signature under it as anything (12.1.13). It is
  pinned now so the KMU phase adds no label.
- **The rollover label is accepted only on a root rollover object**, and only
  by the registry check (12.1.12). Over the air, and as any certificate,
  statement or close, a v1 verifier rejects it like every label that does not
  belong to the object it is checking.

#### 12.1.3 Certificate and batch certificate

The device certificate is **exactly 120 bytes**: 56 signed bytes, then the
issuer's signature over `label_cert || cert[0..55]`.

| Offset | Size | Field | Rule |
|---|---|---|---|
| 0 | 1 | version | `0x01` (beta: structure versions stay at 1) |
| 1 | 1 | assurance level | 12.1.4 table; must not exceed the batch's maximum |
| 2 | 8 | issuer key id | `key_id` of the batch key that signed it |
| 10 | 2 | manufacturer id | ANT manufacturer id; `255` = development |
| 12 | 2 | model | manufacturer's model number |
| 14 | 1 | hardware revision | manufacturer's |
| 15 | 1 | permitted-profile set | bitmask, 12.1.4; at least one bit set |
| 16 | 4 | serial | the ANT serial number (the one page 81 carries) |
| 20 | 2 | issue date | days since 2000-01-01 UTC |
| 22 | 1 | equipment type | 12.1.4 |
| 23 | 33 | device public key | compressed SEC 1 (`0x02`/`0x03` prefix) |
| 56 | 64 | issuer signature | ECDSA by the batch key over `label_cert || cert[0..55]` |

The **batch certificate** uses the same 120-byte layout under `label_batch`,
signed by a root key, with these meanings:

| Field | Batch meaning |
|---|---|
| assurance level | the **maximum** level a device certificate under this batch may carry |
| issuer key id | `key_id` of the root that signed it |
| manufacturer id | must equal the root's registered manufacturer id |
| model | `0` = any model; otherwise every device certificate under it must carry this model |
| hardware revision | reserved |
| permitted-profile set | the profiles this batch may issue; at least one bit set; a device certificate's set must be a subset |
| serial | the manufacturer's batch number (informational) |
| equipment type | `0` = any; otherwise every device certificate under it must carry this type |
| device public key | the batch public key |

**Chain rules (a verifier shall apply every one; any failure rejects the
chain):**

1. The root is one the verifier trusts for that manufacturer id, inside its
   validity period, judged on race time (12.2.9). A root may issue only for
   its own manufacturer id.
2. The batch verifies under the root named by its issuer key id, under
   `label_batch`; its manufacturer id equals the root's.
3. The device certificate verifies under the batch named by its issuer key id,
   under `label_cert`; its manufacturer id equals the batch's; its assurance
   level is at most the batch's maximum; its permitted-profile set is a subset
   of the batch's; model and equipment type match where the batch names them.
4. Every reserved value (12.1.13) is rejected: a version other than 1, an
   assurance level above 3, a permitted-profile bit that is not defined, an
   equipment type that is not defined.
5. No revocation in force names the device key fingerprint, the device or
   batch certificate hash, or the batch key id, for the interval being judged (12.1.12), and the
   root is still in the verifier's pinned set.
6. Competition mode rejects every chain through the RadiANT demo root, whatever
   manufacturer id or assurance level it claims, and every chain in which any
   key, at any position (root, batch or device), equals a published
   development key: every key whose private part the repository publishes
   (the demo root and demo batch keys, the development fixtures, the worked
   examples and the test vectors). The verifier keeps one table of them. A
   development-fixture mode for testing may report that a chain would pass
   as a fixture, but the chain is still rejected and never eligible.

- **Batch certificates are not sent on the air.** The registry delivers them;
  they are root-signed, so the registry is only the courier.
- **A certificate can be replaced without changing the device key.** The
  device keeps its key; the new certificate must carry the same device public
  key or the device refuses it at boot (12.1.8, "Boot check"). The verifier
  falls back to fetching the certificate when a statement does not verify under
  the one it holds.
- **The certificate is a permanent identifier given to any radio that asks.**
  That is a stated privacy cost, not a defect.

#### 12.1.4 Enumerations

**Assurance level** (self-declared; the batch maximum bounds it):

| Value | Meaning |
|---|---|
| 0 | development: software key, debug port open. **Every image this repository builds** |
| 1 | software key, debug access locked by the manufacturer |
| 2 | key in non-exportable hardware key storage |
| 3 | level 2, plus secure boot and anti-rollback (the conditions under which re-key is sound) |
| 4..255 | reserved, rejected |

**Permitted-profile set** (bitmask, one bit per ANT device type the device may
sign a channel ID for):

| Bit | Device type |
|---|---|
| 0 | `0x0B` Bicycle Power |
| 1 | `0x11` Fitness Equipment (FE-C; trainers and treadmills) |
| 2 | `0x77` Weight Scale |
| 3..7 | reserved, rejected |

**Equipment type** (certificate) and **class** (manifest byte 0) share one
numbering:

| Value | Name | Manifest layout |
|---|---|---|
| 1 | trainer | power class (12.1.5) |
| 2 | power meter | power class (12.1.5) |
| 3 | treadmill | time and distance class (12.1.5) |
| 4 | weight scale | weight class (12.1.5) |
| 0, 5..255 | reserved, rejected | |

A statement's class shall equal its certificate's equipment type.
An equipment certificate for class 4 permits only `0x77`. A mixed batch may
issue both scale and power-class certificates.

**Measurement source** (manifest byte 2). Bits 3..0 are the source; bits 5..4
are upstream provenance for a relayed source; bits 7..6 are reserved.

| Source | Meaning |
|---|---|
| 1 | trainer internal, measured (a strain or torque sensor) |
| 2 | trainer internal, modelled (power estimated from speed, a brake model or a resistance curve) |
| 3 | crank, dual-sided |
| 4 | crank, single-sided doubled |
| 5 | pedal, dual-sided |
| 6 | pedal, single-sided doubled |
| 7 | hub |
| 8 | external meter relayed by a trainer |
| 9 | treadmill, belt measured |
| 10 | treadmill, modelled from the motor command |
| 11 | scale, directly measured (vouch bit 0 identifies a simulator) |
| 0, 12..15 | reserved, rejected |

Upstream provenance (bits 5..4): `0` not relayed (every source but 8), `1`
relayed, upstream has no provenance, `2` relayed, unknown. `3` is reserved. In
v1 a relayed source is always 1 or 2.

**Sources permitted per class.** A statement whose source is not in its
class's row is rejected as malformed, whatever the policy says:

| Class | Permitted sources | Accumulator |
|---|---|---|
| 1 trainer | 1, 2, 8 | joules |
| 2 power meter | 3, 4, 5, 6, 7 | joules |
| 3 treadmill | 9, 10 | centimetres |
| 4 weight scale | 11 | centi-kg in the low 16 bits |

**A verifier interprets the accumulator by class and never otherwise.** A
policy names the classes it permits (a power race permits 1 and 2), and a
statement whose class is not permitted is ineligible with that reason. A
treadmill's centimetres are never read as joules.

**Reported-power kind** (settings record byte 0): `0` as measured, `1`
smoothed by a user-switchable setting, `2` the control setpoint reported in
place of a measurement, `3..255` reserved. A change is a settings change and
bumps the epoch (12.1.8).

- **The kind is a fixed configuration value, set at boot.** A device that in
  any mode can report the control setpoint in place of a measurement (a
  trainer whose ERG mode reports the target) signs kind `2` at all times; a
  device that measures power in every mode signs kind `0`. A control-mode
  change never toggles it, so no over-the-air control page can bump the
  epoch through it. (`apps/trainer` and `apps/smart_trainer`: kind `2`,
  fixed.)
- **The time and distance class follows its source the same way:** a
  treadmill whose source is `10` (modelled from the motor command) signs
  reported-speed kind `2`; source `9` (belt measured) signs kind `0`. The
  treadmill simulator therefore signs kind `2`.

**Vouch** (manifest byte 1). One bit per reason. **A statement with any bit set
is negative** and is signed under the negative label.

| Bit | Reason | Class |
|---|---|---|
| 0 | simulated source (no physical measurement exists; every simulator in this repository) | standing |
| 1 | source not measured by this device and not declared as relayed | standing |
| 2 | `dev_norm` outside the manufacturer's limit (beyond +/-64) | recoverable |
| 3 | a triggered calibration produced a value outside the manufacturer's range | recoverable |
| 4 | sensor fault that can clear | recoverable |
| 5 | tare taken while loaded (weight class only) | standing |
| 6, 7 | reserved | |

- The policy file gives each bit its rule. **Reference: a recoverable bit
  excludes the span (12.2.7); a standing bit refuses the session in
  competition mode.**
- Bits 6 and 7 are reserved. Bit 5 is reserved on all other classes and in
  session close tails.
- A device with vouch != 0 still serves statements and opens sessions; they
  carry the negative label. Bench work needs that, and the simulated apps
  (`apps/trainer`, `apps/power_meter`, `apps/smart_trainer`, `apps/scale`, and
  `apps/treadmill` with provenance) always set bit 0.
- **A vouch floor.** A simulated device carries bit 0 as a floor that no
  settings change, shell command or hook can clear, and its measurement
  source is fixed: nothing at run time can change it. Commands that alter
  signed state (a settings change, a calibration, a `dev_norm` sample) exist
  only in test images, under a test-only Kconfig that defaults to n and is
  never set in a shipping configuration.
- **No generic memory, kernel or key-storage shell in a provenance image.**
  The floor covers Zephyr's generic shells too: every provenance image sets
  `CONFIG_DEVMEM_SHELL=n` (it writes any address, the measurement side's
  state among them), and turns `DATE_SHELL`, `DEVICE_SHELL` and
  `KERNEL_SHELL` off unless the image needs one and says why. The flash,
  flash map, settings and file system shells, which read (and the flash
  shell writes) the storage that holds the device key, are refused at build
  time with provenance. The release build asserts `DEVMEM_SHELL` is not set
  in every provenance row.

**Per-field status** (settings record byte 6), two bits per field, field 0 in
bits 1..0: field 0 left gain, field 1 right gain, field 2 crank length, field
3 reserved (`0`). Values: `0` factory default, `1` user-adjusted (reported), `2`
unavailable, `3` reserved.

**Calibration state** (settings record byte 7): bit 0 auto-zero supported, bit
1 auto-zero on, bits 4..2 last calibration method (`0` none or unknown, `1`
factory, `2` spindown, `3` manual zero, `4` automatic, `5..7` reserved), bit 5
**the last calibration was requested over the air** (by an unauthenticated
ANT calibration page, from any radio), bits 7..6 reserved.

- **A device keeps ANT's calibration behaviour** (follow the profile): it
  honours a calibration request from any radio. **Over-the-air calibration is
  rate-limited:** a request that arrives within 10 s of the last calibration
  the device performed is answered with that calibration's stored result; it
  performs no new calibration, changes no setting and bumps no epoch. So a
  nearby radio can bump the epoch through calibration at most once per 10 s.
  The device reports a calibration it performs on such a request as over the
  air, so a verifier can tell a rider-triggered or foreign
  calibration from one made through the device's own controls, and policy can
  treat it differently. **A policy must never treat an over-the-air calibration
  more leniently than a local one**: the rider's own radio can send it. This is
  a denial path, listed in 12.6.

#### 12.1.5 The manifest and the measurement settings record

Every statement and every close carries one **manifest**, 54 bytes, latched
in one step (12.1.8). All fields travel.

| Offset | Size | Field | Rule |
|---|---|---|---|
| 0 | 1 | class | 12.1.4 |
| 1 | 1 | vouch | 12.1.4 |
| 2 | 1 | measurement source | 12.1.4 |
| 3 | 4 | provenance boot counter | `u32`, persisted; +1 at every boot before any channel opens |
| 7 | 4 | statement counter | `u32`, signed objects (statements and closes) since this boot, +1 each |
| 11 | 8 | firmware id | major `u8`, minor `u8`, patch `u8`, variant `u8`, build id `u32`; compared byte for byte by a blocklist |
| 19 | 4 | tick | `u32`, the tick this manifest is latched at (12.1.8). In class 4, the device time at which the reading became stable, in 1/64-second units (C64) |
| 23 | 4 | accumulator or reading | `u32` modulo 2^32 for energy in joules or distance in centimetres. In class 4, weight in centi-kg (`u16`), followed by two zero bytes |
| 27 | 4 | sibling channel ID | `channel_id` of the device's other channel; all zero when there is none |
| 31 | 19 | measurement settings record | below. Class 4 uses bytes 31–53 as one record |
| 50 | 4 | class tail | reserved in classes 1–3 |

- **The serving channel's device type shall be in the certificate's
  permitted-profile set**; a statement served on any other type is rejected.
- **The sibling channel ID travels.** A verifier listening on the serving
  channel alone cannot know whether a sibling exists or what its transmission
  type is, and must not guess one to check a signature. When non-zero, its
  device type shall be in the certificate's permitted-profile set and differ
  from the serving channel's.
- **Statement counter: a signing-order sanity check, never an arrival-order
  rule.** For one device key and one boot counter, no two different signed
  objects (statements and closes) may carry the same statement counter; a
  verifier that holds two such objects rejects both and reports a device fault.
  Objects can arrive out of signing order (a close that needs a RESEND
  completes after a later statement; a statement suspended behind a close
  completes after it), so a lower counter arriving after a higher one is
  accepted if it is otherwise valid. Within one session, the opening statement's
  counter is the lowest and the close's the highest; an object outside that
  order for its session is rejected. The counter restarts at every boot:
  the first signed object after each boot carries counter 1. A failed
  signature consumes its counter value, so gaps occur, and a verifier accepts
  them.
- **A failed signature is retried once, at once.** The device signs the same
  request again with the next counter value. If the retry also fails, the
  request goes unanswered, and the verifier's next request carries the next
  value (set 1's calibration-age-and-counter scenario shows the retry). A
  close whose signature fails twice frees its slot with no terminal notice
  and no close (12.1.10).
- **The firmware id is self-reported.** It blocklists unmodified firmware only;
  modified firmware can report any id.
- **Variant and build id.** The variant byte comes from one central registry
  (`RADIANT_PROFILE_PROV_VARIANT_*`: trainer 1, power meter 2, treadmill 3,
  weight scale 4, smart trainer 5). The build id is a Kconfig value
  (`CONFIG_PROV_GLUE_BUILD_ID`, default 0).
- **A sibling can name only a type a certificate can permit** (`0x0B` or
  `0x11`, 12.1.4). A treadmill with an SDM master (`0x7C`) therefore has no
  manifest a verifier accepts: Milestone 1's treadmill provenance build is FE-C
  only, and provenance together with SDM is refused at build time. An SDM
  sibling is reserved for Milestone 2. The cost is that a receiver which
  pairs only with a foot pod does not see the provenance treadmill.

**Measurement settings record**, 19 bytes for classes 1–3:

| Offset | Size | Field | Power class | Time and distance class |
|---|---|---|---|---|
| 0 | 1 | reported-power kind | 12.1.4 | reported-speed kind, same values |
| 1 | 2 | left gain | `u16`, unity = 10000 | speed (belt) gain, unity = 10000 |
| 3 | 2 | right gain | `u16`, unity = 10000; `0xFFFF` and status 2 on a single-channel device | `0xFFFF`, status 2 |
| 5 | 1 | crank length | ANT+ unit: 110 mm + 0.5 mm per step (0..253); `0xFF` unavailable; `0xFE` reserved | `0xFF`, status 2 |
| 6 | 1 | per-field status | 12.1.4 | 12.1.4 |
| 7 | 1 | calibration state | 12.1.4 | 12.1.4 |
| 8 | 2 | calibration age | below | below |
| 10 | 1 | `dev_norm` | `s8`; +/-64 is the manufacturer's limit; `-128` unavailable | `-128` |
| 11 | 1 | `dev_norm` movement threshold | `u8`, `dev_norm` units; the value this firmware enforces | `0` |
| 12 | 1 | epoch reference `dev_norm` | `s8`, the value at the last epoch bump; `-128` unavailable | `-128` |
| 13 | 2 | state epoch | `u16` modulo 2^16, since boot | same |
| 15 | 4 | first affected tick | `u32`, the first tick of the current epoch | same |

- **Dual-sided power is `left_gain x left_watts + right_gain x right_watts`.**
  The two gains are never multiplied together, and a verifier needs both.
- **Crank length is user-set on crank and pedal meters** by design. Policy
  compares it with the rider's registered equipment, not with a factory value.
  The encoding and the two sentinels are the Bicycle Power profile's crank
  parameters subpage (`D00001086` Rev 5.1): value = (length - 110 mm) / 0.5 mm,
  110.0 to 236.5 mm; `0xFF` invalid; `0xFE` is what a display sends to request
  auto crank length, so it is never a reported value and is rejected here.
- **Unavailable is a sentinel, never zero:** `-128` for `dev_norm` and its
  reference, `0xFFFF` for calibration age and a gain, `0xFF` for crank length,
  and status 2 for the gains and crank length. **A sentinel and its status
  agree:** a gain or the crank length carries its sentinel exactly when its
  status is 2; disagreement is malformed.
- **In the time and distance class the last column's fixed values are
  required**; any other value is malformed.
- **Calibration age** is defined on the clocks the device has, since it has no
  wall clock and its tick restarts at boot. Bit 15 selects the clock:
  - bit 15 = 0: a calibration in this boot; bits 14..0 are **ticks** since it,
    saturating at `0x7FFE`;
  - bit 15 = 1: a calibration before this boot; bits 14..0 are **boots** since
    it (provenance boot counter now minus the value stored with the
    calibration result), saturating at `0x7FFE`;
  - `0xFFFF` is unavailable. A device that keeps calibration in RAM only
    reports unavailable after a reboot.
  - `0x7FFF` is reserved; a record carrying it is malformed.
  - The boot counter is stored with the calibration result the device already
    persists, so this costs no flash write under an open channel.
  - A request answered from the stored result (12.1.4, within 10 s) is not a
    calibration: the age and the calibration state keep running from the
    calibration the device last performed.
- `dev_norm` and calibration age drift continuously, so statements report them
  and the checkpoint MAC does not cover them (12.1.9). Movement is computed in
  16 bits (`-64` to `+64` is a step of 128) and a sentinel never enters the
  arithmetic.

**The time and distance class is pinned now (treadmill).** Its manifest is
the layout above with the accumulator in centimetres and the settings fields
re-read as the last column. Phase 9 integrates it; it reopens no frozen
vector. Checkpoints and the final page carry its accumulator exactly as the
power class carries energy (12.1.9; on ANT the low 16 bits cover 655.36 m);
the reconstruction bound (12.2.1) for this class is a speed, not a power.

**Weight scale (class 4)** uses the following little-endian fields in plain
statements. The sibling channel ID is all zero. The weight uses the page 1
encoding. `0xFFFE` (computing) and `0xFFFF` (failed) require a negative label.

| Manifest offset | Size | Field |
|---|---|---|
| 31 | 4 | C64 device time at acceptance of the nonce-bearing request |
| 35 | 4 | Weighing counter since power-on, starting at 1 for the first reading |
| 39 | 4 | C64 device time of the unloaded power-on zero |
| 43 | 2 | Stable duration in C64 at signing, saturating at `0xFFFF` |
| 45 | 1 | Flags. Bit 0 records unloading between readings. Bit 1 records unloaded zero at power-on. Bit 2 records loaded tare. Bits 3–7 are reserved |
| 46 | 1 | Calibration method |
| 47 | 2 | Calibration age using the calibration age encoding above |
| 49 | 1 | Resolution in centi-kg |
| 50 | 1 | Empty threshold in centi-kg |
| 51 | 2 | Settings epoch, incremented for each calibration |
| 53 | 1 | Reserved, zero |

Class 4 signs weight, timing and settings. The legacy body composition
pages are outside the signed object. The verifier checks the certified
channel, signature and challenge nonce, along with the reading's stability,
unloaded zero, loaded tare, weighing counter, unloading between readings
(except the first after boot), and calibration settings. The signed reading
must exceed the empty threshold. Under age-cap policy the reading may be
stable before the request. Under strict policy it must become stable after
the device accepts the request. Device time differences use modular C64
arithmetic within half a wrap.

#### 12.1.6 Statements

A statement is the device's signature over a fixed-length **to-be-signed**
string `TBS`. Some signed fields travel in the object; the rest the verifier
already holds.

```
TBS_plain = label || cert_hash || serving_channel_id || subtype=0x00
            || op=0x02 || nonce[16] || manifest[54]

TBS_open  = label || cert_hash || serving_channel_id || subtype=0x01
            || op=0x04 || verifier_pub_xy[64] || context_hash[15]
            || manifest[54] || device_eph_pub[33] || session_byte

TBS_close = close_label || cert_hash || serving_channel_id || subtype=0x02
            || op=0x05 || open_hash[32] || manifest[54] || close_tail[9]

label       = label_stmt if manifest.vouch == 0 else label_stmt_neg
close_label = label_close if manifest.vouch == 0 and vouch_since_open == 0
              else label_close_neg
session_byte = slot (bit 0) | granted T code (bits 2..1) | reserved (bits 7..3)
```

What travels (the statement object; 12.3.5 frames it):

| Subtype | Object bytes | Size |
|---|---|---|
| `0x00` plain | `manifest || signature` | 118 B |
| `0x01` session-opening | `manifest || device_eph_pub || session_byte || signature` | 152 B |
| `0x02` session close | `manifest || close_tail || signature` | 127 B |
| `0x03` | reserved (a later close with trace digest) | |

What the verifier holds and never receives: the certificate hash, the serving
channel ID, the request op, its own nonce or verifier key, the context hash and
the opening-statement hash. **The device's ephemeral key travels compressed
(33 B); the verifier's travels as 64 bytes `X || Y`**, so the device never
decompresses a point and prepends `0x04` before importing it. The asymmetry is
deliberate.

- **Subtype and op are inside the signature.** A plain statement, an opening
  statement and a close can never be taken for one another, even with an
  identical manifest.
- **The manifest's tick is the last tick latched before signing**, and every
  value in it is as of that tick (12.1.8), never as of signing.
- **The context hash** is the first 15 bytes of a SHA-256 the server computes
  over its own record of race, entrant, declared power-source channel ID,
  server time **and a fresh 16-byte server nonce** (12.4.5 gives the reference
  preimage). The device signs it without interpreting it, so the signed open
  and close are bound to a race for a third party. The time inside it is the
  server's claim. The nonce makes the context hash unpredictable, which the
  opening bracket needs (below).
- **The verifier key is a fresh single-use ephemeral P-256 key for every
  session open**, never reused across riders, races or retries. It is the
  session's 256-bit challenge: with a reused key a recorded opening statement,
  its checkpoints and its close replay cleanly. The device refuses the open
  (the carriage's malformed answer, 12.3.5) when the key is not on the curve or
  is the identity.
- **The GET_STATEMENT nonce is fresh and unpredictable for every request:**
  16 bytes from the server's random source (or a hash over entrant, context
  and at least 128 bits of fresh randomness), never reused.
- **The request a bracket is anchored on carries unpredictable bits.** The
  opening and re-anchor brackets (12.2.5) start at the first send of the last
  request frame. A relay could otherwise forge that frame early and make the
  device sign before the server sent it. So every carriage shall put at least
  32 bits that only the server can know into the request's last frame (on ANT,
  40 bits of the context hash for an open and 40 bits of the nonce for a
  statement, 12.3.3), and a device can only accept that frame after the server
  released it.
- `open_hash = statement_hash(TBS_open)` of the session's opening statement.

#### 12.1.7 Session keys

```
Z      = ECDH(device_eph_priv, verifier_pub)      32 B x-coordinate
PRK    = HKDF-Extract(salt = label_kdf[32], IKM = Z)
OKM    = HKDF-Expand(PRK, info = open_hash[32], L = 32)
K_d2v  = OKM[0..15]     device to verifier: checkpoints and notices
K_v2d  = OKM[16..31]    verifier to device: session control
```

- **`info` is the opening-statement hash, which excludes the signature**, so
  flipping `s` to `n - s` on the air yields the same keys.
- **The two directions have separate keys**, so nothing the device sends can
  be replayed to it as a control frame.
- **When each key is usable.** `K_d2v` is usable from the signing of the
  opening statement (the slot is still opening), so state notices raised
  during the opening statement's first pass can be sent. `K_v2d` stays
  unusable until the session is open (the first pass has ended).
- **Session keys and session state are RAM only.** A reboot ends every session.
- `device_eph_priv` is fresh per session and is destroyed when the session
  ends. Every key is destroyed then, except that `K_v2d` is kept, alone, while
  the session's close is held, so the server can release the slot (12.1.10
  rule 7), and is destroyed early if failed releases reach `F_dev`.

#### 12.1.8 The device clock, the latch, the epoch (observable rules)

**One clock.** The device keeps one monotonic counter `C64` at 64 Hz since
boot, at least 64 bits wide internally. It is derived from the same monotonic
count of the device's one low-frequency timer that times its measurement
updates, expressed in 1/32768 s and scaled from the absolute count so that
differences telescope. That timer need not run at 32,768 Hz: the nRF54L15
kernel tick is 31,250 Hz.

```
device_time = C64 mod 2^32          (1/64 s units)
tick        = (C64 >> 7) mod 2^32   (2 s units)
```

- Bits 7..31 of every device time equal the low 25 bits of the tick at that
  instant, across the 32-bit wrap of device time. A device with two separate
  timers fails this, and the echo and the tick grid drift apart.
- `C64` restarts at 0 at every boot, no earlier than the previous boot
  stopped: the server ends the previous boot's sessions from the opening's
  tick (R185, 12.2.6). A hardware counter that survives a reset must be
  rebased at boot. RadiANT's nodes derive `C64` from Zephyr's kernel
  uptime, which starts at 0 on every boot: the nRF52 RTC driver clears the
  RTC at init, and the nRF54L GRTC, which software does not clear, is
  rebased by its driver at init.
- A **tick boundary** `B(n)` is the instant `C64` reaches `128 x n`.

**Energy.** The device credits energy in exactly one place: each
**measurement update** (each time it recomputes the power it broadcasts)
carries a power `P` and the interval `dt` that power covers, measured on the
same hardware clock. The device accumulates `P x dt` in **watts x
(1/32768 s), in at least 64 bits**, and converts to joules (floor of the
accumulator divided by 32768) only when it latches.

- `dt` is the interval the value covers: measured elapsed time for a periodic
  update (never a nominal constant: 8182/32768 s is not 0.25 s), the
  revolution's duration on an event-driven meter (coasting credits nothing).
- The legacy profile accumulators (FE-C page 25, Bicycle Power page `0x10`)
  are fed by the same update, so the verified and legacy streams cannot
  diverge. On a dual-profile device one update feeds both channels and energy
  advances once. A treadmill's legacy page 16 distance and elapsed time come
  from the same measured update as its signed distance (the build without
  provenance stays byte-identical).
- A time and distance device credits distance the same way (speed x `dt`, in
  centimetres x 1/32768 s).

**`E(X)`, the accumulator at an instant.** For an instant `X`, `E(X)` is the
sum, over every measurement update the device has processed when it takes the
latch, of `P` times the part of that update's covered interval that lies at or
before `X`, converted to whole joules (or centimetres) modulo 2^32.

**When each value is latched. This is the rule a manufacturer implements.**
**The latch has no timer of its own.** It runs at events the device already
has. Each device states its **nominal update period `U`**: the longest interval
between measurement updates while it is measuring (a periodic device: its
update period; an event-driven meter: a manufacturer figure, at most 2 s). The
latch instant for boundary `B(n)` is **the earliest of**:

1. **the first measurement update whose covered interval ends at or after
   `B(n)`**, taken before that update's own processing of anything else;
2. **while at least one session is open** (12.1.10: from the signing of its
   opening statement; a held close is not a session) **and no measurement update has ended at
   or after `B(n)` by `B(n) + U`** (judged on the updates the device has
   processed; the device is coasting, or its updates have paused), **the first
   transmit event the device performs on the serving
   channel at or after `B(n) + U`** (the channel's periodic broadcast, which
   happens whether or not provenance exists);
3. **signing a statement** (plain or session-opening, whether or not a session
   is open): before taking the manifest the device latches every boundary
   already crossed. For the last boundary `B(n)` crossed, when no update has
   covered it yet, the device waits for the covering update **for at most
   `min(U, 1 s)` after `B(n)`**, so the wait never reaches the next boundary;
   if none arrives by then it latches `B(n)` with the energy credited so far.
   The wait may overrun `min(U, 1 s)` by the device's scheduling granularity
   (at most 20 ms on RadiANT's devices); it never reaches the next boundary.
   **A close never waits:** it latches at acceptance (owner, ninth round),
   below;
4. **a settings change**: before applying a change to any settings field,
   vouch or source, the device latches every boundary already crossed, whether
   or not a session is open, at that instant (with no update since a boundary,
   by the energy rule below). **`dev_norm` and calibration age are not
   settings fields** here or in epoch rule 1: they drift (12.1.5). A
   `dev_norm` sample that bumps the epoch (a change of vouch bit 2, or a drift
   past the threshold, epoch rule 5) first latches every boundary
   already crossed, as a settings change does; a sample that does not bump
   the epoch latches nothing.

- **What is captured.** The latch captures `E(B(n))` together with the whole
  manifest state (tick `n`, epoch, first affected tick, settings, vouch and
  source) in one step. Taken at point 1, the straddling update is apportioned
  at the boundary, so **a device that is measuring latches exact energy**.
  Taken at point 2 or 4 with no update since the boundary, `E(B(n))` is the
  energy credited by the updates processed so far.
- **Residual placement error.** Points 2, 3 (when its wait expires) and 4 can
  leave energy on the wrong side of a boundary, and only the energy of one
  update in progress at the latch: on an event-driven meter, the part before
  `B(n)` of a revolution not yet ended (at most one revolution, `g_rev`); on a
  measuring periodic device at a settings change, at most one update period's
  energy, `P x U` (**the setting is applied at once, never delayed** for the
  latch); on any device, nothing while it is coasting, since its power is zero.
  That energy is credited to the next interval, never lost; totals are exact.
  12.2.1 states the verifier's bound. **A close is a latch point of the same
  kind** (below): it latches every crossed boundary without a wait, so the
  other slot's checkpoint at that boundary may be short by up to one update's
  energy, with no epoch bump. That is inside the same `g_event >= U` bound.
- If one event crosses several boundaries, each is latched in order.
- **The walk is bounded.** Every latch point walks at most the last 8 crossed
  boundaries (`RADIANT_PROFILE_PROV_LATCH_WALK`), whether or not a session is
  open. Boundaries skipped in a gap with no updates carry flat energy; an open
  session sees them as lost checkpoints.
- **Free with no verifier.** Point 2 does nothing while no session is open,
  point 3 happens only on a request, and point 4 is an event the device already
  has. A device with provenance compiled in and no verifier present therefore
  wakes no more often than it does with provenance compiled out.
- **A coasting or stationary device still latches.** A crank-event meter that
  is not pedalled sends no measurement update. Such meters serve no provenance
  in M1 (12.3.12), but the rule holds for any device whose updates stop, but while a session is open it
  latches at its broadcasts (point 2) and before signing (point 3). So its
  opening statement names a current tick, its checkpoints keep flowing at the
  session's T through a coast, a re-anchor statement fetched mid-coast is
  current, and an entrant on a stationary meter in the pen still gets a
  verified checkpoint and becomes ready (12.2.6).
- **A statement's tick is recent.** With point 3 the tick a statement names is
  the last boundary before the device took its manifest, at most one tick
  (2 s) earlier, and the device takes the manifest after accepting the
  request's last frame. 12.2.5 widens the opening and re-anchor brackets by one
  tick plus one channel period, which covers it.
- **Settings changes.** A change is applied after every boundary already
  crossed has been latched (point 4). Its first affected tick is the first
  boundary after it is applied. A manifest latched at tick `n` never pairs
  tick-`n` energy with settings applied after `B(n)`. **`dev_norm` is the
  exception:** a manifest latched later at `B(n)` may carry a `dev_norm`
  sampled after `B(n)`. That value is within the threshold of the epoch
  reference (a sample past it would have latched `B(n)` first) and moves no
  energy.
- **At most one epoch bump per tick boundary.** Every change applied between
  two consecutive boundaries is one bump, with one first affected tick. So the
  epoch advances by at most one per 2 s, a 16-bit epoch cannot wrap inside any
  gap the verifier evaluates (32 intervals of at most 16 s is 256 ticks), and
  a burst of changes costs one notice.
- **Statements** report the manifest of the last tick latched before signing,
  which point 3 makes the last boundary before signing.
- **Time echo.** The device time in an echo is `C64` taken **when the device
  accepts the session control frame**: no earlier than the frame's reception,
  no later than the start of the device's next transmission on that channel,
  and never at the echo's transmission.
- **Close.** The moment the device accepts a close it latches every boundary
  already crossed, **with no wait** (unlike point 3), then `device_time` and `E(X)` at that instant `X`,
  from the updates processed so far, and the session ends. The echo for the
  close and the final page carry that device time and that energy; the signed
  close carries both. Energy credited by a later update (the in-progress update
  period) falls after the close. **The close's own latch raises no checkpoint
  and no state notice for the closing session**, even at a grid tick or a new
  epoch; the final page and the signed close carry the epoch. **The close's manifest is the state in effect
  at acceptance**: settings, vouch and epoch include every change applied
  before acceptance, so its first affected tick can be one above its tick
  (a change applied after the last boundary).

**Every signed or MACed accumulator is the one latched at the instant it
names:** the tick for statements and checkpoints, the acceptance instant for
the close. A checkpoint or statement never reports the value at signing or
transmit time.

**The state epoch** (`u16` modulo 2^16, since boot) bumps, with first affected
tick as above and at most once per tick boundary, on:

1. any change to a settings field (not `dev_norm` or calibration age, point 4
   above), the vouch byte or the measurement source. A change to how the
   device derives its reported power (for example its update mode) is a
   settings change even when no record field changes;
2. any triggered calibration (manual zero offset, spindown, calibration reset),
   whether requested through the device's own controls or over the air. An
   over-the-air request answered from the stored result (within 10 s of the
   last calibration performed, 12.1.4) performs none and bumps nothing;
3. auto-zero switched on or off;
4. `dev_norm` becoming unavailable, or available again;
5. `dev_norm` moving more than the signed movement threshold from the epoch
   reference value (the value at the last bump), in one step or by
   accumulated small corrections and drift. Movement is measured from the
   reference, not from the previous sample, so a run of sub-threshold steps
   cannot hide.

`dev_norm` crossing the manufacturer's limit sets vouch bit 2, which bumps the
epoch by rule 1. **While `dev_norm` is unavailable, vouch bit 2 is left
unchanged**; the change of availability bumps the epoch by rule 4.
Movement inside the threshold does not bump, so between statements the
checkpoints alone bound `dev_norm` to the signed reference value plus or
minus the threshold, with or without a close. **An interval from tick
`a` to tick `b` is clean under epoch `e` only if both ends carry `e` and `a` is
at or after `e`'s first affected tick**; a gain spike restored inside one
interval still taints it.

**Boot check.** At boot a device with provenance enabled checks that the
stored certificate's public key equals the stored device key. "Certificate
present, key absent" and a mismatch both **disable provenance and report it**
(through the device's own console); the ANT channels run as normal, and the
disabled device behaves on the air exactly as one with provenance compiled
out. Keygen, the key write and the boot-counter increment happen before any
channel opens; **no flash write ever happens under an open channel.**

#### 12.1.9 Session messages, MAC inputs and the tag

Six device-to-verifier messages and one verifier-to-device message exist.
Each has a fixed-length MAC input starting with a domain byte and a direction
byte.

```
dom = 0x07                 provenance MAC, RADIANT_SEC_DOM_PROVENANCE_MAC
                           (section 3.3's domain list)
dir = 0x05                 device to verifier, under K_d2v
                           (RADIANT_SEC_COMPAT_SUBTYPE_PROV_D2V)
dir = 0x06                 verifier to device, under K_v2d
                           (RADIANT_SEC_COMPAT_SUBTYPE_PROV_V2D)

checkpoint  = dom || 0x05 || 0x00 || slot || tick[u32] || T_code[u8]
              || accumulator[u32] || epoch[u16]                        15 B
state       = dom || 0x05 || 0x01 || slot || eff_tick[u32] || epoch[u16] 10 B
t_change    = dom || 0x05 || 0x02 || slot || eff_tick[u32]
              || granted_T_code[u8] || refused[u8] || end_reason[u8]
              || counter[u32]                                          15 B
echo        = dom || 0x05 || 0x03 || slot || counter[u32]
              || device_time[u32]                                      12 B
final       = dom || 0x05 || 0x04 || slot || counter[u32]
              || device_time[u32] || accumulator[u32] || epoch[u16]    18 B
control     = dom || 0x06 || sub_op[u8] || slot || T_code[u8]
              || counter[u32]                                           9 B

tag = AES-128-CMAC(key, input)            the full 128-bit tag
```

- `slot` is `0x00` or `0x01`. `refused` is `0x00` or `0x01`. `T_code` and
  `granted_T_code` are 2-bit T codes, 0..3.
  `end_reason` is `0x00` except in a terminal notice (below).
- **The tag is defined as the full 128-bit CMAC.** A carriage may send a
  prefix of it (its leftmost bits); 12.3.7 says what the ANT carriage keeps.
  A carriage that sends more needs no new definition.
- **The verifier's rules (12.2) are written for a carriage that delivers only
  part of each field.** For every message a carriage states how many low bits
  of each field it carries; the verifier reconstructs the rest by the rules
  of 12.2.1. A carriage that carries a field whole leaves exactly one
  candidate for it.
- **Vouch, source class and settings are not in the checkpoint MAC.** Every
  change to them bumps the epoch, and statements bind the epoch to their
  values. With them in, genuine pages would fail after a missed notice.
- **The full 32-bit tick is in the checkpoint MAC**, so a page replayed one
  index wrap later fails.
- **The start notice is a T-change notice with counter 0**, which no control
  frame carries (the counter starts at 1). A delayed T-change notice, or the
  start notice, can therefore never confirm a pending set T.

**What each message means:**

- **Checkpoint.** Exists only at a tick divisible by `2^c` for the session's
  T code `c` (interval `2^c` ticks: 2, 4, 8 or 16 s), counted since boot. Its
  index is `tick >> c`. The accumulator and epoch are the ones latched at that
  tick. The whole message, tag included, is computed at the latch; the
  carriage only copies a finished page.
- **State notice.** Raised at the latch where a new epoch is first seen, for
  every session open then (12.1.10): its effective tick is the epoch's first
  affected tick. **State notices coalesce:** a session holds at most one
  queued state notice. A newer one replaces the copies of an older one not
  yet sent, and gets its full set of first-time copies (12.3.7). So the backlog cannot grow
  without bound, and the verifier's epoch base never lags by more than its
  epoch candidates cover.
- **T-change notice.** Answers a set T, granted or refused, with the effective
  tick (for a grant, the first boundary of the new T after the request; for a
  refusal, 12.1.10 "Set T") and the full counter of the set T it answers.
  **A slot holds at most one queued T-change notice:** a newer one replaces
  an older one not yet sent and gets its full set of copies. A pending
  T-change notice is never cleared until posted. **Start notice:** the same layout, counter 0,
  `refused = 0`, `granted_T_code` = the session's T code, effective tick = the
  tick of the session's first checkpoint.
- **Time echo.** Answers an accepted keepalive or close, with that frame's full
  counter and the device time at which it was accepted. **A slot holds at
  most one queued first-time keepalive echo:** a newer echo replaces an older
  one not yet sent and gets its full first-time copies. Only a keepalive
  echo replaces a pending reply; a close's echo and final page are never
  replaced.
- **Final page.** Answers a close: the close's counter, its device time, the
  accumulator latched at acceptance and the epoch in force then.
- **Terminal notice.** Sent when a session ends other than by a close, so the
  server can tell the end from a relay dropout: the T-change layout with
  `end_reason` `0x01` (`F_dev` reached), `0x02` (idle timeout) or `0x03`
  (8 h lifetime), `refused = 0`, `granted_T_code` = the session's T code,
  effective tick = the last tick latched, and `counter = 0xFFFFFFFF`, which
  no control frame carries. It is the session's last message; the device
  then destroys the keys. `end_reason` values `0x04` to `0xFF` are reserved. A verified terminal
  notice with reason `0x01` gives the verdict "verification denied" from that
  instant; reasons `0x02` and `0x03` end the session with no finding. A notice
  carrying a reserved `end_reason` is not evaluated, costs nothing, and is
  reported.

#### 12.1.10 Session control

**Session control** is one message per control frame, verified under `K_v2d`.
A carriage carries `slot`, `sub_op`, `T_code`, the low `k_c` bits of the
counter and a prefix of the tag (ANT: `k_c = 3` and 32 bits, 12.3.3).

| `sub_op` | Name | Effect |
|---|---|---|
| 0 | keepalive | answered by a time echo |
| 1 | close | latch, end the session, answer with echo, final page and signed close |
| 2 | set T | answered by a T-change notice |
| 3 | spare | **dropped before its MAC is evaluated**: no counter advance, no reply, nothing charged to `F_dev` |

`T_code` is meaningful only for set T; the sender sets it to 0 otherwise. It is
inside the MAC either way, and the device ignores its value for keepalive and
close.

**Counter rules (device):**

1. The counter is 32 bits and starts at 1. The device keeps the last accepted
   counter `n_last` (0 at open) and a "nothing accepted yet" flag.
2. **One candidate, window 8.** For a received low-`k_c` value `v`, the
   candidate counter is the smallest `n > n_last` with `n mod 2^k_c == v`; a
   carriage that carries the whole counter gives `n` directly. The candidate
   is evaluated only if `n <= n_last + 8`. The device evaluates the MAC once,
   for that candidate. **A candidate of `0xFFFFFFFF` or above is never
   evaluated**: the frame is dropped (`0xFFFFFFFF` is the terminal notice's
   counter, 12.1.9).
3. **A duplicate has no effect.** A frame whose carried content, tag included,
   equals that of the last accepted frame is a duplicate: no MAC evaluation,
   no counter change, no charge. A duplicate keepalive re-sends the stored
   echo unchanged; a duplicate set T re-sends its stored T-change notice; a
   duplicate close re-sends the stored echo and final page (the session is
   gone, so nothing is re-latched). All re-sends are rate-limited. The
   comparison covers the whole content because after seven lost frames the
   next frame has the same counter bits as the last accepted one. The rule is
   off until something is accepted. **A frame's carried content is the
   message as the carriage carries it**: slot, sub-op, T code, counter bits and
   tag (on ANT, the five payload bytes, 12.3.3). A carriage field outside the
   message, such as ANT's transfer id, is not content, so a duplicate under a
   new transfer id is still a duplicate.
4. **Failed verifications count against a per-session cap `F_dev`**
   (provisional default 64, reference range 64 to 128). At the cap the slot
   ends. The chance that any forged control frame is accepted is then at most
   `F_dev x 2^-32` per session (about 1.5e-8 at 64), whatever the session's
   length. An accepted forgery ends or changes a session, which the server then
   sees fail; it cannot make an interval verify.
5. **A close is never refused.** It is accepted in every transfer state, it
   latches at acceptance (12.1.8), and it cancels only the set T grants whose
   effective tick `C64 >> 7` has not yet reached. A grant already reached
   stays in force for the tail (the schedule rule below), and the verifier
   keeps it as a candidate. Each session closes once.
6. **A control frame naming a slot with no open session** is dropped before any
   MAC evaluation: no reply, no charge, nothing changes. **While that slot's
   close is held it evaluates only two frames:** an exact duplicate of the
   close that ended the session (rule 3), and a close frame carrying the
   release's counter bits (rule 7). Every other frame naming that slot is
   dropped before any MAC, with no charge. **Between a close's acceptance
   and its signature** every control frame for that slot is dropped at no
   charge, a duplicate of the close included; once the close is held, the
   two exceptions above apply.
7. **Release.** While its close is held the device keeps that session's
   `K_v2d`, `n_last`, the close's carried content, its stored echo and final
   page, and its failure count (and nothing else). A close frame for that slot
   whose counter is **exactly the close's counter plus one** (no window),
   verifying under `K_v2d`, **releases the slot**: the held close is dropped
   and the slot is free at once. It has no reply. The server sends a release
   once the close has been received complete and its echo and final page have
   verified, or a short settle wait (reference 10 s) after the close verified,
   whichever comes first, and **never sends a close under a new counter except
   as that release**.
   - **`F_dev` spans the close.** Failed releases count against `F_dev`
     (rule 4) together with the session's failures before its close. When the
     count reaches `F_dev`, the close stays held, `K_v2d` is destroyed, and
     exact duplicates of the close are still answered from the stored echo and
     final page.
   - **A release after reuse.** A repeated release that arrives after the slot
     is reused is evaluated against the new session, as any frame is, and
     costs at most one failure.

**Server rules for the counter:**

- **The server stays at most six counters ahead** of the last one the device
  has confirmed by an echo, a T-change notice or a close. Past that it repeats
  **its most recently sent frame**, never an older unconfirmed one. The device
  may already have accepted later counters, and an older frame would then
  fail its MAC and be charged against `F_dev`. Eight unconfirmed advances would leave the device's window
  and lock the control channel until the idle timeout.
- **One set T at a time.** The server sends no second set T while the first is
  unconfirmed, sends no set T before the session's first checkpoint verifies,
  and sends no set T while a granted T's effective tick is later than the
  verifier's tick base `b` (12.2.1), so T has at most two candidates. It clears "unconfirmed" only on:
  1. a verified T-change notice for that counter, granted or refused;
  2. a checkpoint that verifies under the new T;
  3. a checkpoint that verifies under the old T at a tick more than one new-T
     interval after the device time in a verified echo for a *later* keepalive.
  An old-T checkpoint alone proves nothing: without the notice the server does
  not know the effective tick, and the relay can hold the frame past any
  timeout. Until one of the three events the server may repeat the same set T
  **while it is its most recently sent frame**, and keepalives continue.

**Session lifetime (device):** at most `_SESSIONS` concurrent sessions
(provisional default 2, at most 2: the slot is one bit). A session ends at its
close, at **300 s idle** (since the last accepted control frame, or since the
open), at **8 h** after the open, at `F_dev`, or at reboot. A session that ends
at the idle timeout, the lifetime or `F_dev` sends a terminal notice (12.1.9);
one that ends at a reboot sends nothing.

- **A close that cannot be signed fails closed.** When the device's close
  check refuses the close's manifest (a class or sibling fault) or its close
  latch faults, nothing is signed: the slot ends with a terminal notice,
  `end_reason` `0x01` ("verification denied"). A close whose signature fails
  twice (12.1.5) frees the slot with no terminal notice and no close.

- **When a session is open.** A session is open from the signing of its
  opening statement until it ends; a held close is not a session. This is
  "open" for latch point 2 (12.1.8), and "the open" from which the idle
  timeout and the lifetime run is that signing.
- **State notices start at the signing.** A session's state notices are raised
  from the signing of its opening statement. A notice raised during the
  opening statement's first pass queues like any other notice.

- **A closed slot stays unavailable while its close is held** (5 min,
  12.3.6), unless the server releases it (rule 7), so no successor session can
  overwrite that close or be confused with it, and a request for that close can
  only return it. Without a release, that slot cannot open a new session for up
  to 5 min, and a device with every slot closed in that time answers every open
  with SLOTS_FULL. **With `_SESSIONS = 1`, back-to-back races on one device
  need the release**: without it the next race's open waits up to 5 min after
  the previous close. A nearby radio can also hold slots by opening its own
  sessions (within the open rate limit) and closing them without a release;
  that is denial, already accepted (12.6).
- **A slot ended by a terminal notice** (idle timeout, lifetime, `F_dev`)
  stays unavailable until the notice's last copy has been sent, so a
  successor's verifier never receives it.
- **Freeing a slot drops its queue.** When a slot is released (rule 7), its
  held close expires, or its session ends by a terminal notice, the device drops
  every queued page of that slot except the terminal notice's remaining
  copies. No successor verifier receives the old session's pages.
- **A server closes every session it abandons** (a rider who leaves, a
  replaced session, a server restart it can recover from), then releases it.
  The trade: closing and releasing frees the slot at once; closing without a
  release holds it 5 min; abandoning without a close costs the device its
  checkpoint share until the idle timeout, up to 300 s (on FE-C at T = 16 s,
  1.6 % of slots and part of the checkpoint budget, which can make the device
  refuse or raise the T of a new open meanwhile), then frees it after the
  terminal notice.
- **Opens are refused with SLOTS_FULL** when no slot is free or when admission
  (below) cannot fit even T code 3. Nothing else changes.

**Admission (provisional).** The device grants
`granted_T = max(requested_T, floor_T)` and, if the sessions' checkpoint load
would then exceed its checkpoint budget, raises T to the smallest code that
fits; if T code 3 does not fit, the open is refused with SLOTS_FULL.
`floor_T` and the budget are per carriage (12.3.11, 12.3.12). A set T is
granted exactly or refused (`refused = 1`, `granted_T_code` = the current T
code, below). **The granted T is signed** (opening statement) or MACed
(T-change notice), so a relay cannot lower it unseen. **Until a granted T takes
effect, its session counts at the larger of its old and new loads**, both for
admission of an open and for a set T.

**Set T.** A granted T takes effect at the first boundary of the new T after
the request (its effective tick); checkpoints at the old T continue until then.

- **Grants form a schedule** of (effective tick, T code) transitions. A new
  grant replaces only grants whose effective tick `C64 >> 7` has not yet
  reached. A grant whose effective tick has passed but which has not yet been
  latched still applies, as announced, to the boundaries it covers. **The
  device never breaks an announced grant.**
- **The schedule holds at most two grants:** the reached-but-unlatched grant
  and one pending. A set T that would need a third is refused, naming the
  latest grant's code; no announced grant is broken.
- **A refusal names the current T code**: the code of the latest grant,
  whether in effect or pending. Its effective tick is that grant's own
  effective tick while the grant is pending; otherwise it is the first
  boundary, after the request, of the T code the notice names.

#### 12.1.11 The signed close

`close_tail`, 9 bytes, follows the manifest in the close object:

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `session_byte` (slot in bit 0; bits 7..1 reserved) |
| 1 | 4 | close device time: `device_time` at acceptance |
| 5 | 1 | lowest `dev_norm` since open (`s8`, available values only; `-128` if never available) |
| 6 | 1 | highest `dev_norm` since open (same) |
| 7 | 1 | flags: bit 0 `dev_norm` was unavailable at some time since open; bits 7..1 reserved |
| 8 | 1 | vouch since open: the vouch byte of the opening statement's manifest, ORed with every vouch bit set at any time since open |

- The manifest's tick and accumulator are the values latched at acceptance
  (tick = `C64 >> 7` at that instant), the same instant as the echo and the
  final page. Its settings, vouch and epoch are those in effect at acceptance
  (12.1.8); a verifier accepts a close whose first affected tick is at most
  its tick plus one.
- **"Since open" in bytes 5 to 8 runs from the opening manifest's tick**, not
  from the open's acceptance or signing. It includes vouch bits set and
  cleared again before the open was accepted, and every `dev_norm` value since
  that tick. Otherwise a bit set and cleared between `B(n)` and acceptance
  would reach neither the open nor the close, although the open's accumulator
  covers that span.
- The opening-statement hash is signed (`TBS_close`) but not sent.
- **A close with any vouch bit set now, or in `vouch since open`, is signed
  under `label_close_neg`.** An offline checker holding only the open and the
  close sees a negative state that came and went, but not for how long: it
  reports "negative state occurred, duration unknown".
- **The `dev_norm` range is exact**; the unavailable flag keeps a sentinel from
  vanishing or replacing a real minimum. The `dev_norm` value in effect at a
  boundary is folded into the range before a sample that bumps no epoch
  overwrites it.
- **A verifier rejects a close as malformed** when exactly one end of its
  `dev_norm` range is `-128`; when the lowest is above the highest; when both
  are `-128` (never available) without the unavailable flag; or when a vouch
  bit set in its manifest is not set in vouch since open. 12.2.7 adds the
  checks against the session ("The close").
- **The close is the ECDSA anchor for the ride total.** With the opening
  statement it is checkable offline by a third party. It is also the only
  record of the session's calibration, `dev_norm` range and vouch since open,
  so a session without a verified close is never eligible (12.2.6).

#### 12.1.12 Revocation lists, root rollover, re-key endorsement

**Revocation list** (published by a manufacturer, signed by one of its roots):

```
header  = version[u8]=1 || manufacturer_id[u16] || sequence[u32]
          || issued[u32 unix s] || signer_key_id[8] || count[u16]      21 B
entry   = kind[u8] || effective[u32 unix s] || identifier[32]          37 B
list    = header || entry x count || signature[64]
          signature = ECDSA(root, label_revoke || header || entries)
```

| `kind` | Identifier | Revokes |
|---|---|---|
| 1 | device key fingerprint | every certificate for that key, including one reissued later |
| 2 | certificate hash (device `cert_hash` or batch `batch_hash`) | that certificate only (superseded or misissued); a revoked batch certificate takes down no other batch certificate for the same key, and chains through it fail |
| 3 | batch key id (8 B, then 24 zero bytes) | the batch key: every batch certificate for it and every device certificate whose issuer key id is it. A verifier that was never served that batch certificate applies it all the same |
| 4 | root key id (8 B, then 24 zero bytes) | **reported, not applied by the list** (rule 4) |
| 0, 5..255 | unknown: **the entry is skipped and reported**; the list's other entries still apply | |

The 24 padding bytes after a kind 3 or kind 4 identifier are reserved and
zero. Non-zero padding makes the entry malformed, and **a list holding a
malformed entry is rejected whole and reported**: the list is signed, so a
malformed entry means a bad signer or a bug.

**Acceptance rules (a verifier shall apply every one):**

1. **The signer is a root that is, or has been, in the platform's pin set for
   the list's manufacturer id**, and whose validity period had begun on the
   verifier's own clock (never on the issue time the signer wrote). Otherwise
   the whole list is ignored and reported. A list whose version is not 1 is
   ignored and reported. The verifier records when it first applied each list.
   **A list that passes stays applied** after its signer's validity ends, after
   the signer is rotated out, and after the signer is unpinned for compromise:
   revocation only denies, so keeping it fails closed.
2. **A list's entries apply only to chains under its manufacturer id.** An
   identifier that happens to match an object of another manufacturer revokes
   nothing there.
3. **Accumulate only, in any order, at any time.** The verifier's revocation
   set is the union of the kind 1 to 3 entries of every list that passes rule
   1. Nothing un-revokes: a later list that omits an entry does not lift it, and
   **no revocation is ever dropped automatically**. Because no list can change
   the pin history (rule 4), and rule 1 depends only on that history, a list's
   acceptance depends on no other list and on no expiry, so **two verifiers
   holding the same lists and the same pin history agree, whatever order and
   whenever they applied them**.
   - **Withdrawal** is only an explicit, recorded platform action naming the
     entries it lifts (a misissued revocation, say). It names each entry by its
     list (the hash of the list's signing input, without the signature) and
     the entry's kind and identifier, and lifts only that entry: the same
     identifier in any other list still applies. Receipts record every
     withdrawal they relied on. A list's identity everywhere (state, receipts,
     withdrawals) is the hash of its signing input, so a malleated signature is
     the same list.
4. **Roots are revoked only by the platform's pin set, never by a list.** A
   kind 4 entry is reported to the platform, which removes the root from its
   pins if it agrees (root compromise is the platform's to handle). So a stolen
   root cannot shield itself by revoking its sibling roots first, and a
   compromised root is out of the verifier's trust for chains as soon as the
   platform unpins it, while the revocations it published before stay (rule 1).
5. **Sequence numbers never block a list.** The sequence is reported (and is
   what "stale data" policy is judged on), but a list is applied whatever its
   sequence. A stolen root that publishes sequence `0xFFFFFFFF` cannot freeze
   later genuine lists; it can only add revocations, which is denial, not
   forgery.
   - **Freshness** ("stale data" policy) is judged per manufacturer, and fails
     closed. In competition mode the policy names a minimum sequence for
     every pinned manufacturer. The data is fresh only when the verifier holds
     **every** sequence number from 1 to at least that minimum, each from a
     list that passed rule 1 and was signed by a root in the current pin set
     **inside its validity period** (begun and not ended) on the verifier's
     clock. Lists are not cumulative, so "the latest list" alone proves
     nothing, and lists from an unpinned, expired or not-yet-valid root still
     revoke (rule 1) but never count toward freshness. After a root is
     rotated out, the manufacturer re-signs its earlier sequence numbers under
     the successor (same sequence, same or more entries, a different signer),
     and the registry accepts a repeated sequence from a different root of
     the same manufacturer. A gap, or a manufacturer with no minimum, is
     stale. A minimum of 0, stated explicitly, means the manufacturer has
     published no list and none is required. The receipt records the
     sequences held and any gap.
   - A competition policy never pins a published development key (rule 6 of
     12.1.3); such a policy is refused at load.
   - In competition mode, a list the verifier was given (on the command line,
     from the registry or from saved state) **for a manufacturer in the
     policy's pin history** that is not applied (malformed, a bad signature,
     or a signer in the pin history whose validity has not begun on the
     verifier's clock) makes **that manufacturer's chains** fail with a
     recorded reason, never a silent pass (a list too short to name its
     manufacturer fails every chain). A list given explicitly on the command
     line that is not applied, for any reason, fails the run. A registry
     list's manufacturer is the registry entry's, and a header that disagrees
     makes the list malformed. Ignored and reported, failing nothing: a
     registry or state list for a manufacturer the policy has never pinned.
     For a manufacturer in the pin history: a list signed by a root not in the
     pin history **is applied** when a rollover chain the verifier holds
     authenticates that root under a root in the pin history (revocation only
     denies, so applying it is safe; this covers a successor not yet
     re-pinned), and otherwise fails that manufacturer's chains (an
     unauthenticated signer may be a damaged or withheld revocation); a list
     whose version is not 1 fails that manufacturer's chains (a verifier that
     cannot read a manufacturer's revocations cannot vouch for its chains).
     **Two lists with the same sequence from different roots** of one
     manufacturer: when a rollover chain runs from one root to the other, the
     successor's list carries every entry of the outgoing root's list; when no
     rollover relates them, or rollovers run both ways (A to B and B to A, so
     the direction is ambiguous), both lists carry the same entries. File
     order never decides. The registry checks this. A competition policy cannot
     downgrade stale data to a report: stale data makes chains of that
     manufacturer ineligible. Saved revocation state is never dropped or rewritten
     away: a stored list for a manufacturer in the policy's pin history that
     cannot be restored is a configuration error; a stored list for a
     manufacturer the policy has never pinned is kept in the state, ignored
     and reported.
6. **The demo root never signs a revocation list or a rollover in competition
   mode**: such an object is ignored.
7. **Effective time is judged on race time, per interval.** A revocation
   applies to each checkpoint interval whose server-time placement is at or
   after its effective time; intervals before it stand. A session open or close
   after the effective time is rejected. The race time is the server's (the
   context hash's), because the device has no wall clock.

- **There is no issue-date cutoff.** A compromised batch or root key signs any
  date it likes, so recovery is reissue: the manufacturer reissues device
  certificates for the same device keys from its own production records of
  (serial, device public key), under a new batch key. A kind-3 entry revokes
  the old batch key, so a reissued batch certificate for that same key does not
  revive it.
- Stale revocation data (rule 5) makes a manufacturer's chains ineligible in
  competition mode; demo mode only reports it.

**Root rollover** (registry check only, never on the air):

```
rollover = manufacturer_id[u16] || outgoing_key_id[8] || successor_pub[33]
           || not_before[u32 unix s] || not_after[u32 unix s] || signature[64]
           signature = ECDSA(outgoing root, label_rollover || all fields above)
```

A planned rotation publishes the successor signed by the outgoing root, so a
platform can verify the handover before re-pinning. **The check:** the
signature verifies under `label_rollover` and no other label; the outgoing key
id names a root in the verifier's pinned set **for that same manufacturer
id**, inside its validity period on the verifier's own clock; the successor key is a
valid point and differs from the outgoing root's key; `not_before <
not_after`; and in competition mode neither the outgoing root nor the
successor is a published development key (rule 6 of 12.1.3). A compromised root's handover cannot be trusted;
platforms re-pin out of band.

**Re-key endorsement (reserved, KMU phase).** Layout pinned now so the KMU
phase adds nothing to v1:

```
rekey = new_device_pub[33] || serial[u32] || firmware_id[8]
        || rekey_counter[u32] || signature[64]
        signature = ECDSA(endorsement key, label_rekey || all fields above)
```

The endorsement key is generated at manufacture in non-exportable hardware key
storage, used for nothing else, and never sent on the air or published. Re-key
is sound only with that key, secure boot and anti-rollback. **No image in this
repository can re-key soundly**, and a v1 verifier never accepts this object.

#### 12.1.13 Reserved values and how a v1 verifier treats them

Every value below is **rejected** by a v1 verifier until a later milestone
defines it. Each costs nothing now and needs no version change later.

| Value | Where | Defined by |
|---|---|---|
| vouch bits 6, 7 | manifest, close tail | a later revision |
| `end_reason` `0x04`..`0xFF` | terminal notice | a later revision |
| `label_rekey` | any signature | KMU phase |
| `label_rollover` on anything but a rollover object | any signature | (registry use only) |
| statement subtype `0x03` | `TBS` (and the carriage's object header) | a later close with trace digest |
| session control sub-op 3 | control frame | a later revision (authenticated admission) |
| any request op not in 12.3.3 | request frame | a later revision |
| every field marked reserved, every enum value marked reserved | anywhere | |

A device answers an unknown op with the carriage's not-supported answer
(ANT: status NOT_SUPPORTED, 12.3.5) and nothing else, and drops a spare
sub-op before its MAC (12.1.10). **v1 pins these
two refusals so authenticated admission can be added without a version
change.**

### 12.2 Verifier and race server rules (transport-neutral)

These are the rules the truncated tag depends on. They are **normative for the
reference verifier and race server** (`tools/ant_provenance*.py`,
`tools/ant_race_server.py`) and for any verifier that claims this section. A
platform's own policy may change a *reference* value; it may not drop a rule.

Ride totals are anchored by ECDSA statements at open and close. Checkpoints
prove how the total is distributed in time. A single forged checkpoint could
only move energy between two neighbouring intervals; the next genuine checkpoint
restores the cumulative total.

**Carriage parameters.** A carriage delivers only the low bits of some
fields. The rules below are written with these widths; each carriage states
them (the ANT values are in brackets and in 12.3.7):

| Symbol | Field | ANT |
|---|---|---|
| `k_i` | checkpoint index (`tick >> c`) | 5 |
| `k_e` | checkpoint epoch | 1 |
| `k_a` | checkpoint and final-page accumulator | 16 |
| `k_f` | final-page epoch | 4 |
| `k_n` | notice effective tick | 14 |
| `k_s` | state-notice epoch | 6 |
| `k_d` | echo device time | 17 |
| `k_c` | control and echo counter | 3 |
| `k_t` | tag | 32 |

A field carried whole has one candidate, and the rule for it reduces to "use
the value received".

#### 12.2.1 The candidate generator (pinned)

For every received checkpoint the verifier tries **exactly these candidates, in
this order, and stops at the first that verifies**. It never evaluates more.

**State it keeps per session:**

- the **tick base** `b`: the tick of the last verified checkpoint or plain
  statement, whichever is later. A statement counts only when its tick is
  later than `b` and not before `t_A`. Before either, `b` is the start-notice
  base below, and before that the opening statement's tick;
- the **accumulator base** (`t_A`, `A_b`): the tick and accumulator of the last
  verified checkpoint or statement, whichever is later. After the start notice
  `b` and `t_A` differ: `b` comes from the notice, (`t_A`, `A_b`) stay the
  opening statement's;
- the **epoch base** `e_b`: the epoch of the last verified checkpoint or
  statement, raised by a verified state notice for ticks at or after its
  effective tick (below);
- the granted T code `c` (and `c'` while a set T is unconfirmed, or while a
  verified grant's effective tick is later than `b`), and the time mapping
  (12.2.5).

The steps:

1. **T, outermost.** `c`, then `c'` while there is one. Each T gives its
   own single tick, or none. **After a verified grant** (a T-change notice
   with `refused = 0`) the old T yields only ticks before the grant's
   effective tick and the granted T only ticks at or after it. A grant that a
   close did not cancel (12.1.10 rule 5) stays a candidate for the tail.
2. **Tick, at most one per T.** Let `L` be the latest tick the page can carry:
   `floor(D_hi(arrival) / 128)`, where `D_hi` is the upper edge of the mapping
   at the page's arrival time. For T code `c`, let
   `n = floor(L / 2^c) - floor(b / 2^c)`.
   - If `n >= 2^k_i`, this T yields **no candidate**.
   - Otherwise the tick is the smallest `t > b` with `t mod 2^c == 0` and
     `(t >> c) mod 2^k_i ==` the received index bits. If `t > L`, this T yields
     no candidate.
   - **If no T yields a candidate the page is not evaluated** and costs
     nothing; if at least one T reached its span (`n >= 2^k_i`), the verifier
     re-anchors (12.2.3) and buffers the page. **The verifier also re-anchors
     when one candidate T has reached its span and another still yields a
     tick.** It buffers the page rather than evaluating it under the remaining T
     alone. So a dropout of 64 s or more across a set T never stalls the session
     or charges genuine pages.
3. **Epoch.** `e1` = the smallest `e >= e_b` (modulo 2^16) with
   `e mod 2^k_e ==` the received epoch bits; then `e2 = e1 + 2^k_e`.
4. **Accumulator.** `A1 = A_b + ((v - A_b) mod 2^k_a)` for received low bits
   `v`: the smallest increase matching them, **zero included** (a coasting
   rider adds nothing). Then `A2 = A1 + 2^k_a`, tried **only if** the average it
   implies over the real accumulator span, `(A2 - A_b) / ((t - t_A) x 2 s)`, is
   below the reconstruction bound for a gap of `(t - t_A) x 2 s`.

So **at most C = 2 x 2 x 2 = 8 evaluations per page**, by construction.

- **The reconstruction bound never removes the first candidate.** `A1` is
  always tried, whatever power it implies: a 2 s interval at 2,400 W is a
  genuine page. The bound only prunes `A2`, sits above what any rider can
  average over that gap length, and is never tightened for policy reasons.
  **Reference, provisional, falling with gap length:** power class 2,000 W for
  gaps up to 60 s, 1,500 W up to 300 s, 1,000 W beyond; time and distance class
  10 m/s at every length. So a 64 s gap averaging 1,100 W verifies on the wrap
  candidate.
- **The opening gap on FE-C under commands.** The first checkpoint's gap runs
  from the opening statement's tick, which is up to one tick plus one channel
  period older than the manifest (12.1.8), through the opening statement's
  transfer (about 70 s under 1 Hz commands), to the first checkpoint, which
  waits for the start notice and then for the next grid tick (up to 16 s at
  T = 16 s): **about 88 s in the worst case.** Under the reference bound the
  two-wrap test (12.2.3) triggers only above 87.4 s (131,072 J / 1,500 W), so
  the typical opening needs no re-anchor and the worst case needs **exactly
  one**: the re-anchor statement's tick becomes the base, the buffered
  checkpoints after it are a single interval apart, and nothing loops.
- **Residual placement error (12.1.8).** A checkpoint latched at a transmit
  event, at a statement whose wait expired, or at a settings change can be
  short by the energy of one update in progress, and the next checkpoint long by
  the same: at most `P x g_rev` on an event-driven meter, and at most `P x U` on
  a periodic device at a settings change. **The reference policy keeps
  `g_event >= U` for every source class** (a periodic trainer's `U` is a
  fraction of `g_sched`; an event-driven meter's `U` is at most its revolution
  cap), so the residual always lies inside the event term of 12.2.7. A device
  that is measuring, with no settings change, latches exact energy, and the
  total is never affected.
- **On success** `b` and `t_A` become `t`, `A_b` the verified accumulator, `e_b`
  the verified epoch, and the T the verified one.
- **The start notice sets the tick base once.** The first verified start
  notice, while no checkpoint of the session has verified, sets
  `b = t0 - 2^c` for its effective tick `t0`, so the announced tick is the
  first candidate and an honest first checkpoint verifies there on its first
  try. It never moves `b` backwards, and a later copy changes nothing. **A
  start notice whose `granted_T_code` is not the opening statement's T code
  sets nothing.**

**Notices.**

- **Effective tick:** the unique full tick congruent to the received `k_n` bits
  in `(L + 8 - 2^k_n, L + 8]` (a T change's or start notice's effective tick
  can be up to 8 ticks ahead of arrival).
- **State notice epoch:** the unique value congruent to its `k_s` bits in a
  window chosen by the notice's own effective tick: `[e_b - 63, e_b]` when that
  tick is at or before `t_A` (the tick `e_b` belongs to), otherwise
  `[e_b - 32, e_b + 31]`. So a late copy
  that arrives after a newer epoch verified still resolves to its own epoch,
  never 64 too high. **A verified state notice** records
  (epoch `E`, effective tick `t_e`) and, for every checkpoint whose candidate
  tick is at or after `t_e`, raises `e_b` to `E` if it is below. It does not
  move `b` or the accumulator base.
- **T-change notice counter.** A T-change notice with `end_reason = 0` is
  evaluated against at most three counters, in this order: the pending set T's
  counter, if one is pending; the counter of the most recent set T that was
  confirmed by a checkpoint while its own notice never verified, until a later
  T-change notice verifies; and 0, while the start notice has not verified.
  With none of the three the notice is not evaluated. A delayed notice for an
  earlier set T therefore never confirms the pending one (its counter differs).
- **Terminal notice** (`end_reason != 0`): one candidate, counter
  `0xFFFFFFFF`. A terminal notice buffered before the session's opening
  statement has verified is not evaluated and costs nothing: before
  admission it can only be the slot predecessor's (the device never sends a
  successor its predecessor's terminal notice once admitted, 12.1.10).
- **Echo:** its `k_c` counter bits select one counter among the last eight the
  server sent in that session (eight consecutive counters are distinct modulo
  8). If that counter was not a keepalive or a close (a release is neither),
  or is older than the last eight, the echo is not evaluated. Each counter keeps its own first-send
  time, so an echo for keepalive `k` that arrives after `k + 1` was sent still
  verifies. Device time: the unique value congruent to its `k_d` bits in
  `(D_hi(arrival) - 2^k_d, D_hi(arrival)]`.
- **Final page:** counter = the close's; device time = the one in the verified
  echo for that counter, so it is evaluated only after that echo verifies;
  epoch = the unique value congruent to its `k_f` bits in `[e_b, e_b + 15]`;
  accumulator `A1`, then `A2` under the bound over the span from `t_A` to the
  close's device time. At most two evaluations; a final page whose gap could
  hold two wraps is not evaluated (12.2.7, "The close").
- **A notice whose resolved fields form no MAC input of 12.1.9 is not
  evaluated and costs nothing** (an effective tick outside 0 to 2^32 - 1, a
  refused start notice, a terminal notice with `refused = 1`).

#### 12.2.2 Failure budgets

- **Termination counts pages that fail every candidate**, checkpoints and
  notices alike (echo, final page and terminal notice included), up to **`F`
  per session** (provisional reference 16). A genuine page that verifies on a
  later candidate spends nothing. When `F` is exhausted the session ends with
  the verdict **"verification denied"**, never "mismatch": a nearby radio can
  cause it.
- **Across reopens a race-wide cap `R` per entrant** (provisional reference 64)
  replaces `F`, so reopening every 30 s buys nothing. **`R` denies at once:**
  when it is exhausted, every session of that entrant is "verification
  denied", including sessions opened later and the entrant's other slot, and
  no page of theirs is evaluated again. **The scope is every session open or
  not yet closed when `R` is exhausted, and every later one.** A session
  whose close had already verified keeps its verdict and ride total: its
  segments were verified with genuine CMACs, and erasing them would let a
  nearby radio wipe a finished ride.
- **The bound.** Each wholly failed page gave a forger at most C tries, so the
  chance that any forged page is accepted is at most `F x C x 2^-k_t` per
  session and `R x C x 2^-k_t` per entrant per race (on ANT about 3.0e-8 and
  1.2e-7 at the references). The device's own bound is `F_dev x 2^-k_t`
  (12.1.10). Both are multiplied by the field size for an event-wide figure.
- **Each page is charged at most once.** A byte-identical copy of a page that
  already verified, or that already failed every candidate, is not evaluated
  again and costs nothing (notices are repeated on purpose). A page that
  wholly failed is **not re-evaluated after a re-anchor**; it was charged once
  and stays failed.
- **Pages the verifier does not evaluate cost nothing:** pages with no
  candidate (12.2.1), notices that form no MAC input (12.2.1), pages buffered
  and later dropped as older than a new base, and duplicates.
- **A relay's word buys nothing.** Every page the verifier evaluates is charged
  the same whatever the relay says about it. A "repaired" or "suspect" label
  from the rider's side never earns a free evaluation. A correctly repaired page
  verifies and costs nothing; a false repair is one wholly failed page.

#### 12.2.3 Re-anchor, buffering and fetches

- **Re-anchor early.** After two consecutive wholly failed pages, or when no T
  yields a tick and at least one T reached the index span (12.2.1 step 2), or
  when the gap could hold two accumulator wraps, the verifier fetches a fresh
  plain statement instead of spending more budget. The two-wrap test uses the
  real accumulator span: `(t - t_A) x 2 s x reconstruction_bound(that gap) >=
  2 x 2^k_a` (131,072 J on ANT), with `t` the page's own candidate tick (the
  largest over the T codes), never the latest tick at arrival. The statement's
  tick, accumulator and epoch become the new bases. **A re-anchor may use a
  statement already in flight**; its bracket is anchored on that fetch's first
  send.
- **A wide mapping is not a reason to re-anchor.** When the mapping interval
  alone is as wide as the index span (64 s at T = 2 s on ANT, for the shortest
  candidate T), a fresh statement changes nothing and would loop. **While the
  mapping interval is as wide as the index span, the verifier evaluates no
  checkpoint.** It buffers them and tightens once with a keepalive. If the
  interval stays that wide, the pages are not evaluated and their intervals are
  "resolution not met" until it narrows. That verdict applies per interval,
  never to the whole ride.
- **Buffering starts when the server sends the session open**, and again at
  every re-anchor. Arriving pages are kept with their arrival times (a few dozen
  pages) and replayed in arrival order once keys or the new base exist, start
  notice first, each judged against its own arrival time. **While re-anchoring
  or tightening, the verifier buffers every page except time echoes, which it
  judges on arrival once the session keys exist.**
- **Dropped as older than the base.** When a re-anchor statement becomes the
  new base, a buffered page that arrived more than one tick plus one channel
  period before the first send of its GET_STATEMENT's last frame is older than
  the base. It is dropped at no cost.
- **The relay must deliver pages in order.** A page that arrives after a later
  page from the same session has verified is judged like any other; it can
  only fail or be dropped as older than the base, never move a base back.
- **A new epoch seen without its notice is fetched for.** When a checkpoint
  verifies under an epoch above the one the last statement reported, and no
  verified state notice announced it (every copy was lost), the server queues a
  statement fetch exactly as for a notice (12.2.4).
- **Bookkeeping is bounded.** The verifier's list of unresolved pages keeps
  one entry per distinct page on every path, is bounded, and exposes an
  overflow flag; its record of unresolved pages seen is bounded the same way.

**Object fetches** (statements, certificates and closes, over a carriage that
repairs by RESEND, 12.3.5):

- **A received frame 0 is checked at once:** its kind, subtype and length.
  A bad frame 0 is dropped like any unauthenticated frame, never kept as a
  partial object. A frame count the server cannot compute is guarded, and no
  RESEND names a frame index of 32 or more (an object over 32 frames is
  malformed and dropped).
- **RESEND naming and pacing.** An early RESEND names only frames behind the
  last frame received, never unsent first-pass frames (the device counts
  every RESEND toward its cap, 12.3.10). A gap is quiet only after
  max(3 s, 2 x the observed frame interval); a tail RESEND waits
  max(20 s, 3 x the interval). No new RESEND goes out while the previous
  one's queued frames may still be draining: (queued + 1) x interval + two
  round trips. On FE-C under 1 Hz commands a frame takes about 2.7 s
  (12.3.14), so a RESEND every 3 s would outrun the device.
- **Fetch timeout.** The reference race server sets the verifier's fetch
  timeout to 330 s (provisional); the verifier library's default stays 150 s
  (vector set 2 pins it). On FE-C under 1 Hz commands and loss, an honest
  fetch can outlast 150 s. An object that gets no new frame for
  `object_timeout_s` (reference 90 s, provisional), or for 90 s after its
  RESEND cap is reached, is still abandoned.
- **A status never ends a fetch.** An unauthenticated status (12.3.5) never
  ends or abandons an opening, a session or a fetch; it only paces retries,
  with a RATE_LIMITED detail honoured up to a policy cap (reference 60 s,
  provisional). Only timeouts abandon. An unauthenticated NOT_HELD or
  RATE_LIMITED reply to a RESEND for anything but a close never moves that
  repair to its RESEND cap; a close past its bound (12.2.6) keeps that jump.
- **A close fetch.** A close object that fails its signature is discarded and
  its frames fetched again while inside the close bound (12.2.6): a forged
  frame cannot end the fetch. With two slots, a close RESEND names the slot
  that holds that close; NOT_HELD for a named slot makes the next RESEND name
  the other waiting slot, and a status never shortens the RESEND pacing. A
  close is attributed to a session only after its signature verifies against
  that session's opening (its open hash).
- **A certificate that fails its chain is a failed fetch:** discarded and
  fetched again. After `object_timeout_s` (90 s) with none accepted it is
  given up and treated as no certificate: the entrant is "no provenance" and
  is probed again (12.3.13). A certificate the server already keeps resumes.
  A failed chain never marks sessions that already verified. A **genuine
  refusal** is one where a batch the server holds verifies the certificate
  under its claimed issuer and the chain is refused for any policy reason
  (revoked, withdrawn, a development key, or any other). **It is final only
  once proven:** one of the server's stored opening statements (each bound to
  its open's verifier key and context hash) verifies under the refused
  certificate's key. Until then the entrant is re-probed every `reprobe_s`
  (60 s, as for "no provenance", 12.3.13), so a certificate a nearby radio
  injects in the pen cannot refuse the rider. An honest device whose
  certificate is revoked is therefore never final in the pen either: it is
  re-probed every 60 s, never opens a session, and its receipt reads "no
  accepted certificate" (not eligible). After a session has verified, a
  genuine refusal stops new sessions but does not mark the receipt refused.
- **At most `cert_checks_per_fetch` certificate objects are checked per
  fetch window** (reference 8, provisional); further ones are dropped
  unchecked, so injected certificates cannot buy unbounded signature work.
  The window resets when a certificate is accepted, on a "no provenance"
  re-probe, and on a refetch after a refused opening statement.
- **One entrant's fault stays with that entrant.** An exception while
  handling one entrant fails closed for that entrant only, and is logged; it
  never stops the server polling the others.

#### 12.2.4 Settings, notices and statement fetches

- **A missed epoch** (a gap, or a change and restore between two checkpoints)
  makes a **changed or unknown settings span** from the last checkpoint that
  verified under the old epoch. **It ends at the first affected tick reported
  by the next statement fetched for it**, when that statement is positive and in
  policy; it never runs to the end of the ride because a notice was lost. The
  span under any epoch that statement skipped stays changed or unknown for
  good.
- **After a verified state notice, or an epoch seen as in 12.2.3, the server
  fetches a fresh statement.** Until one verifies, the span is "changed,
  settings pending".
- **Fetches are coalesced:** at most one statement fetch in flight and one
  queued. A notice that arrives meanwhile is recorded with its epoch and
  effective tick and asks for nothing more; the queued fetch reports the latest
  epoch. Every observed transition stays on the receipt; coalescing never
  upgrades an unreported epoch.
- **Settings eligibility is judged apart from energy agreement.** Every signed
  settings field (class, source, reported-power kind, each gain, crank length,
  calibration method, age and whether it came over the air, `dev_norm`,
  firmware id) is checked against the policy at the opening statement and every
  later statement. A field out of policy before the session opened produces no
  notice and no epoch change; the receipt still reports **"energy agrees,
  settings ineligible"** with the field, its signed value and the permitted
  range. When the receipt also carries an energy reason, the settings reason
  reads **"settings ineligible"** alone (R184). A field the policy requires that the device marks unavailable is
  ineligible for that reason. A class the policy does not permit is
  ineligible, and its accumulator is never compared with scored watts.
- **Calibration bound without a close:** checkpoints bound `dev_norm` to the
  epoch's signed reference value plus or minus the signed threshold. Where the
  policy limit needs the exact extrema, or is tighter than that band,
  calibration is **unknown for the session** unless the close arrives.
- **Unknown is never eligible where policy needs the value.** Under a policy
  that limits `dev_norm`, a closed session whose close reports `dev_norm`
  unavailable is not eligible. **A `dev_norm` limit applies only to classes
  that carry `dev_norm`:** class 3 (time and distance) always reports it
  unavailable, and this rule does not apply to it.
- **Power is `delta_accumulator / delta_t` between verified checkpoints**,
  never an instantaneous field. The receipt says "verified energy per T-second
  device interval" and never claims shape inside an interval; for an
  event-driven meter it adds that energy is credited per event.

#### 12.2.5 Time mapping

The mapping from device time to server time is **an interval with a stated
half-width `u`**, never a point.

- **Server times come from a monotonic clock**, anchored to wall time once, so
  a time-sync step cannot move a bound.
- **Upper side: only observations of device time bound it.** A verified
  checkpoint bounds its tick's boundary by the page's arrival (the device
  latched it no earlier than the boundary and sent it after); a verified echo or
  final page bounds its device time by its arrival. **A notice's effective
  tick is not an observation and never bounds the mapping**: a T change's or
  start notice's effective tick lies ahead of when the notice was sent, and a
  relay that held the open and released the start notice early would otherwise
  pull the mapping. The arrival of a notice bounds only the instant it was sent,
  which the notice does not carry. **The arrival of a verified opening or
  plain statement bounds the mapping from above:** the tick it names was
  latched before the statement was sent.
- **Lower side, the time echo:** the echoed device time lies between the
  server's **first send** of that keepalive and the echo's arrival. A repeat of
  keepalive `n` never moves the lower bound; a fresh bracket takes a new
  keepalive with the next counter.
- **The opening bracket** is anchored on the first send of the open's last
  request frame, which carries at least 32 unpredictable server bits (12.1.6),
  so the device cannot have accepted it earlier. The opening statement names a
  tick at most one tick plus one channel period before the device took its
  manifest (12.1.8), so this bracket is **widened on the early side by one tick
  plus one channel period** (2 s + 0.25 s on ANT). A retry of the last frame
  never moves the anchor. **Every re-anchor statement** uses the same rule, on
  the first send of its GET_STATEMENT's last frame. The first keepalive echo
  gives the first tight bracket.
- The server intersects the bounds and **widens each by the policy drift bound
  as it ages**, so an old bound loosens on its own.
- **An empty interval is a fault, not a reset:** the verdict is **"clock out of
  policy"** for the session. An honest delaying relay cannot produce one. A
  device clock running slow past the drift bound empties it. **A device clock
  running fast past the drift bound** cannot: nothing beyond `D_hi` verifies,
  so it shows as echoes that fail on their only candidate and checkpoints with
  no candidate, and the verdict is "verification denied" through `F`.
- **A relay that delays either direction widens the interval. It cannot move
  it.**
- **`u` too large:** when `u` is too large for a decisive window, the energy
  result stands and its placement in race time is "resolution not met".
- **Placement in the race span is decided on the certain side** of each
  point's mapping interval, never its midpoint. A point counts as at or after
  the finish only if its interval's low side is at or after the finish, and
  as at or before the gun only if its high side is at or before the gun. A
  window or boundary whose placement `u` exceeds the policy's resolution
  bound (`resolution_u_s`, provisional) is "resolution not met". An
  asymmetric relay delay moves a midpoint; it cannot move the certain side.
- **Keepalives:** every 120 s (reference), several in the pen before the gun,
  and once more shortly before a decisive window.

#### 12.2.6 Sessions, coverage and recovery

- **Open at pairing or warm-up.** The server keeps each entrant's certificate,
  so a returning device skips the fetch, and falls back to fetching it when a
  statement does not verify under the kept one.
- **Ready for verified start** (server state, no wire change) means all four:
  the opening statement verified under an accepted certificate; its settings are
  in policy and no vouch bit is set; a checkpoint has verified; a keepalive
  echo has given a tight bracket. The receipt records when the entrant became
  ready and whether that was before the gun. **A stationary or coasting device
  becomes ready like any other**: it latches at its broadcasts while the
  session is open (12.1.8), so checkpoints arrive with zero energy increase and
  verify on their first candidate.
- **Not covered.** Race time with no verified session is "not covered", with
  its seconds. Efforts inside it are "effort not verified" and standing is
  unchanged until the uncovered time, together with excluded time (12.2.7:
  one budget), totals the eligibility threshold; the ride is then **"not
  verified: coverage insufficient"** and not eligible, which is not a finding
  against the rider. Energy since boot in an opening statement is not placed in
  time.
- **A relay outage shorter than the idle timeout** keeps the session (with a
  keepalive every 120 s, an outage of up to 180 s always survives). The gap is
  one merged interval, with a re-anchor where 12.2.3 asks for one.
- **A session ended by the device** sends a terminal notice (12.1.9). Reason
  `F_dev` is "verification denied" from then on; idle timeout and lifetime end
  the session with no finding. A session that stops with no terminal notice
  and no close is treated as a relay outage until the idle timeout has passed,
  then as ended.
- **Reopen after a denial or an idle end.** A session that is "verification
  denied" (`F_dev` reached, or `F` exhausted) or has a clock fault is closed
  and released like any session the server abandons, and contributes nothing
  to any chain: no point of it is credited. A session the server ends because
  the device's idle timeout has passed with no echo (the last confirmation
  plus the idle timeout, an idle margin of `idle_margin_s`, reference 15 s,
  and a round trip) is lost. Either
  way the entrant then has fewer live sessions than the server wants, and the
  server opens a new one, subject to the same conditions as any open: not
  once `R` is exhausted, not while the entrant is refused, left, has no
  certificate or is "no provenance", not while another object request is in
  flight or an opening is still running, and not while a close is settling
  (the next open waits for the release, at most the policy's
  `open_after_close_s`, reference 60 s). The new session joins the old one's
  chain only by the chain rule above.
- **A session lost in the same boot is reopened.** The old session's last
  verified checkpoint and the new opening statement bracket one merged
  interval: its total is verified, its placement is "resolution not met", and it
  is not "not covered". The server checks that the boot counter is unchanged
  and that the tick advanced consistently with the mapping.
- **A reboot** restarts the accumulator. The span is "not covered" and the
  **reboot is flagged** (the boot counter rose between two sessions of one
  entrant in one race).
- **A seen reboot ends the old session (R155, R185).** A verified opening
  under the same key with a higher boot counter proves the earlier boot's
  sessions are over once that boot began. Their life and close bounds end at
  the later boot's latest possible start, `boot_hi = A - D + widen(D)`: `A`
  is the later opening's arrival on the server's clock, `D = tick x
  us_per_tick` the span its signed tick has counted since boot (the tick
  restarts at 0, 12.1.8), and `widen(D)` the drift bound over that span
  (12.2.5). A relay that delays the opening only moves `boot_hi` later. Never
  use the later session's creation: the server reopens only at the old
  session's idle end, so creation can fall after the gun, and the device can
  reboot while an open request is in flight. The cap applies to every
  session of a lower boot counter under the key that was created before it,
  takes the earliest of several later boots, and also shortens bounds
  already latched (R157; the latched bounds are kept uncapped, so a cap
  withdrawn later gives them back). A later boot whose clock goes out of
  policy has no `boot_hi` (the bound trusts the drift bound), so its cap is
  withdrawn. A cap is not applied, or is withdrawn, while any session of the
  earlier boot under the key has a verified point placed after it on a
  mapping in policy: the earlier boot was still running, so two devices
  share the key (R111), not a reboot. The caps are recomputed from the
  evidence held at every poll, before any session is ended, so a cap comes
  and goes with that evidence (a clock fault, a mapping that tightens); a
  session ended as rebooted that its current cap no longer ends is
  relabelled. Once the entrant's receipt has been served final (at a time
  no later than the server's clock), caps no longer change (a final
  receipt never changes, R157): a reboot proof that verifies later is
  logged and not applied. Each open in flight records the first arrival of
  every distinct opening object offered to it, the entrant keeps up to 16
  objects (making room from opens no longer in flight), and an open keeps
  the first object that passes the cheap check, so a replayed or forged
  object never moves `A`. Objects that fail under a fetched certificate,
  and those of opens that verified or ended, are dropped. An honest
  power-cycle more than about a minute
  before the gun then costs nothing. **Cost that remains:** a power-cycle
  sends no terminal notice, so the entrant reopens only at the old session's
  idle end, up to about 315 s after the reboot, and coverage resumes at the
  new session's first verified point some 35 s later. A power-cycle in about
  the last minute before the gun (52 s in the reference simulation, at the
  worst echo phase), or during the race, can still leave more race time
  uncovered than the R154 budget.
- **Chains.** Sessions join one chain only when they share the device key
  (its fingerprint), the boot counter, and a tick that advanced consistently
  with the mapping. A different key for the same entrant starts a new chain,
  is flagged on the receipt, and in competition mode makes the ride
  ineligible. An accumulator is never unwrapped across a key change.
  Revocation is applied per certificate, to the intervals that certificate
  served. The server keeps one alignment per chain (12.2.7).
- **A recoverable vouch bit at open:** the session opens, the entrant is not
  ready, and becomes ready at the first positive statement. **A standing vouch
  bit:** the session is refused in competition mode.
- **The server closes every session it abandons** (12.1.10).
- **Missing close: fail closed.** For energy accounting, coverage is verified
  up to the last valid checkpoint and the tail is unverified. For eligibility
  and "scored power verified", a session without a verified signed close
  (the close never delivered, the session expired, the close transfer
  truncated or absent while its echo and final page verified) gives: not
  scored power verified, reason "no signed close"; calibration "unknown";
  and, since unknown calibration is never eligible (the close manifest is the
  only record of the session's calibration, `dev_norm` range and last
  statement fields), **the ride is not eligible**. Starving or dropping a
  close can therefore deny verification but never yield it. In detail:
  - **A session's race coverage is its own life:** its verified point
    placements, credited as coverage credits them, and while live up to now.
    It is never cut at another session's creation, so concurrent slots,
    abandoned or decoy openings and paced re-openings do not shorten it. Race
    time credited through a bridge (a reopened session's merged interval)
    belongs to the session before the bridge: an unclosed predecessor whose
    bridge or own life reaches race time counts. A session that is not live
    extends to the latest moment the device could still hold it (its last
    confirmed accept plus the idle timeout for each counter the server was
    ahead), not only to its last point's arrival. A reopened session's
    earlier, unclosed session counts the same way for the race time it
    covers.
  - **Close still due.** While a close could still arrive, the receipt is
    "preliminary", not final. The bound is anchored on device-accept
    evidence, not on the server's latest repeat: last confirmed accept +
    (close counter - last confirmed counter) x the idle timeout + an idle
    margin (`idle_margin_s`, reference 15 s) + the close hold (5 min) + a
    round trip. Past it the closing
    session ends; no endless repeat keeps a receipt preliminary.
  - **Bounds are evaluated on every poll**, whether or not the relay is
    connected, and a session past its bound ends.
  - **A final receipt never changes.** It is latched: no later echo, close or
    reconnection re-anchors a bound already passed. A signed close arriving
    after the bound is reported "late" (and recorded only if it verifies
    against its own session's opening); it lifts neither eligibility nor
    "scored power verified".
- **A closed session** judges only its own close echo and final page. A
  budget charge in that state ends its judging without changing its verdict
  (the finish is then "resolution not met"), and a page it does not want
  falls through to the slot's opening session. A closed session also ends
  when the close hold (5 min from signing) has passed.
- **Thin race evidence is not eligible.** A ride whose race span has fewer
  than two judged race points in any session chain is not eligible, reason
  "race not covered", not only not "scored power verified". Race time with no
  session at all (including between a close and a rejoin) counts against the
  same eligibility budget as excluded time (12.2.7); beyond it the ride is not
  eligible, reason "race not covered". A straddle "mismatch" at
  the gun or finish is an eligibility reason.
- **Close at the line.** The server sends the close the moment the rider
  finishes. The echo and final page bound the finish, a second or two later;
  the signed close follows.

#### 12.2.7 Scored-stream rules

**Origin and source.**

- **Origin is two receipt fields, set by the server's configuration of the
  input, never read from the stream:** *obtained from* (the platform directly,
  or through the rider) and *produced as* (the platform's live scoring feed; an
  export the platform confirms derives from it; a client-made recording the
  platform hosts; platform aggregates; unknown). 12.4.4 gives the reference
  feed.
- **"Scored power verified" is reserved** for the first two production
  methods, obtained from the platform. It means the scored energy agrees with
  the authenticated meter within the stated tolerance in every window, and the
  meter's signed settings satisfy the policy. It is an agreement claim, not a
  claim about which device produced each scored sample.
- **What "scored power verified" requires, all of it** (the receipt field;
  eligibility is a separate field):
  - the ride is eligible (an ineligible receipt never claims it);
  - at least one judged window, and every judged window in the race
    "verified", except as the next two points allow;
  - a window whose only discrepancy is "under-scored" counts toward it,
    provided no window of any length or nesting over-credits beyond its
    allowance (the verdict and the ride's total under-scored joules stay on
    the receipt);
  - a crank-meter window within the crank hold allowance (below, "Held
    values") counts toward it;
  - no window "pending": while any is, the field is false and the receipt is
    marked `preliminary`;
  - an accepted, unrevoked chain, an accepted feed, and no one-key or
    key-change flag (12.2.6, 12.2.9);
  - coverage not insufficient; start and finish each bounded by a verified
    point on the far side (no unbounded line, so a live receipt with no
    finish or no gun claims it false); no not-covered span inside the race
    span; and a verified signed close for every session covering race time
    (12.2.6);
  - every straddle's race side passes the same unscored, pending,
    excluded-settings, source and late checks as a window, and counts toward
    `unscored` and `preliminary`;
  - the feed's scoring method is the one the authenticated class implies
    (12.4.4).
  A timing "resolution not met" on a window that is not decisive is reported
  but does not block it (below). The short-window set-aside of the
  eligibility rule never applies to it.
- **Milestone 1 scores only the reference live scoring feed.** Every other
  production method is refused by name, and competition mode refuses anything
  obtained through the rider. A stream that labels itself the reference feed
  but arrives on a rider-side input is refused.
- **Source is three receipt fields:** the authenticated meter (certificate and
  signed channel IDs), the channel the scoring side reported, and the energy
  comparison. The reported channel is not evidence of origin. When it names
  neither the session's channel nor its sibling, the interval is "unverified
  source"; when it matches, the receipt says "reported source matches" and the
  claim rests on the energy comparison; when it names a link the server cannot
  match (Bluetooth, a file), the receipt says **"source not identified"** and
  the check is energy only.

**Windows and the allowance.**

- **Mismatch is judged over sliding windows** (reference: every doubling from
  one checkpoint interval to 64 s, then 5 min, 20 min and the whole ride), each
  bounded by verified checkpoints.
- **A window fails at an offset** when the scored energy there exceeds the
  verified energy by more than its allowance:
  `allowance = E_event + f x E_verified(window)`, with `f` the policy fraction
  (reference 2 %) and `E_event = g_event x P_event`:
  - `g_event = max(g_sched, g_rev)`. `g_sched` is the scorer's longest
    scheduled gap between fresh values for the session's authenticated channel
    type and the scorer's `method` (reference: FE-C instantaneous 1.25 s, FE-C
    accumulated 1.25 s, since page 25 comes every 1.25 s under 1 Hz
    commands; Bicycle Power 0.75 s); it follows the authenticated
    session and the server's configuration, **never the channel type the relay
    reported**. `g_rev` is one revolution on a crank-event meter, **capped by
    policy per source class** (the verified stream carries no cadence, so an
    uncapped term would take it from the untrusted side). **A hold is never
    part of the allowance.**
  - `P_event` is a **verified-side figure**: the highest verified average power
    of any checkpoint interval overlapping the window **or adjacent to it on
    either side** (the edge allowance), never above the policy's
    event power cap (reference 2,000 W). At the finish nothing beyond the
    line raises it: no race window takes the finish straddle's interval as
    its edge neighbour, and the finish straddle's own `P_event` takes its own
    interval and its race-side neighbour (an honest crank finish just after a
    checkpoint under-reads a 1.3 s interval). At the gun the straddle
    interval may serve as a neighbour. Nothing the scored side reports can
    raise it, so a single forged sample of 2,000 W or 14 kW enlarges no
    allowance: it is excess, reported in every window that holds it.
- **One alignment per chain** (12.2.6): the server carries the set of offsets
  still feasible from checkpoint to checkpoint, widened by the drift bound and
  intersected with the mapping interval, and removes every offset at which a
  window ending there fails. An empty set is the mismatch, reported at the
  window that emptied it. What the offset can absorb in a window is the
  highest scored energy over the feasible offsets less the lowest.
  - **Straddles are judged at the chain's alignment, jointly with the windows
    that meet their line:** at each offset, that offset's straddle excess is
    added and the straddle's mismatch is judged at the same offset. Judging a
    straddle and its windows at opposite ends of the alignment is forbidden.
  - **The gun straddle** is judged at the offsets that survive every window
    starting at the first point inside the race, widened for drift back to
    that point: the alignment is intersected with the straddle's passing
    offsets, and a later empty set is a mismatch (even when the emptying
    window also meets the finish). When no window meets the line at the
    first point, the alignment comes from the first point that has one.
    **The finish straddle** uses the offsets surviving every window ending at
    the last point; its narrowing is smoothed backward, so segments at
    intermediate lines use the fully constrained alignment.
  - **Segment and decisive spans** are judged at the joint, drift-bounded
    alignment where they end (the smoothed one-alignment path), not at the
    chain's final alignment.
- **Window coverage invariant.** For each window length `L` not longer than
  the race, every interval between consecutive race points, and the race side
  of each straddle, lies inside at least one judged window of length `L` (or
  of the shortest length at least the interval, when the interval itself
  exceeds `L`; an interval longer than `L` counts as its own window of length
  `L`). Windows are anchored at every point, both starting and ending there,
  the first and last race points included. Sliding windows contain only
  points certainly inside the race. The server asserts this on every receipt;
  a violation is an internal error that fails closed (not eligible, not
  "scored power verified", reason "window coverage").
- **Resolution not met.** Policy states the inflation each decisive window
  must be able to detect (`detect_fraction` x `E_verified`, reference 10 %,
  provisional). When the allowance, plus what the offset can absorb, plus
  both straddles' far-side bounds (`far_max_j`, "Gaps, lines and deadlines"
  below), exceeds it, the window is "resolution not met (timing)", never
  verified. **The receipt states the smallest inflation the tolerances can
  detect at each window length.**
  - **The timing test applies to decisive windows only.** Every other
    window is still judged for pending, unscored, revoked, excluded
    settings, mismatch, placement `u` and late; a timing "resolution not
    met" on a window that is not decisive is reported, does not block
    "scored power verified" and never affects eligibility. (With timing on
    every 16 s window, honest variable-power rides never verify.)
  - **A decisive window also fails** with "resolution not met" when a
    required T change was undelivered or refused (the check covers its two
    straddle intervals as well as its inner points), when `u` is above the
    bound, or when a decisive straddle is longer than 2 x the required T
    (2 x the T in effect when none is required): "resolution not met
    (boundary)".
  - **The cost, accepted for Milestone 1:** an honest decisive window shorter
    than about 300 s is "resolution not met (timing)" at the default
    T = 16 s, and a 100 s window still is at a required T = 4 s (8 s
    straddles, `far_max_j` about 4 kJ against a 10 % budget). A 300 s
    decisive window at a required T = 4 s verifies. A race that wants a
    short decisive window requires T = 2 s or uses a longer window. Phase C
    tunes `detect_fraction` and the minimum decisive window.
- **Under-scored.** Scored energy below verified energy by more than the
  allowance is "under-scored", reported for leagues with category ceilings,
  never a mismatch. It does not block "scored power verified" (above).

**Held values.**

- The feed marks every sample fresh or held. A window with over-credit reports
  the over-credit in joules, the held seconds in it, and the range the held
  samples could carry: at most the energy scored on held samples, at least the
  over-credit less the energy scored on fresh ones.
- The verdict is decided on the **excess beyond the allowance**: held-value
  over-credit when the energy scored on held samples covers that excess,
  mismatch (with the held seconds noted) otherwise. Neither is ever verified.
- **The mark never decides standing.** In the reference competition policy
  both verdicts carry the same consequence. A platform whose scorer
  establishes a hold from records the rider cannot shape may exempt it; the
  reference scorer's pages come through the rider's relay, so the reference
  never grants that exception.
- **Crank hold allowance (for "scored power verified" only).** On an
  event-driven source (the power meter class) only, a "held-value
  over-credit" window counts toward "scored power verified" when its
  over-credit is at most min(1 kJ, 2.5 s x `P_event`) and the ride's total
  forgiven over-credit is at most 2 kJ per race hour (all provisional). The
  joules charged against the hourly cap are the distinct over-allowance
  joules across all window lengths, with no device time counted twice; the
  receipt reports that figure and the joules per hour. The window's verdict
  stays "held-value over-credit" with its joules, never relabelled
  "verified", and eligibility rules are unchanged. The alignment and the
  start pass keep the offsets the allowance accepts, so a held window at the
  first race point does not empty the gun alignment; it may therefore decide
  eligibility at the first race point (crank only, at most once per ride
  within the per-window limit, an accepted residual: race starts are
  honestly spiky). Honest crank rides in the corpus needed 43 to 1,366 J/h.

**Eligibility.**

- **Eligibility is decided by four things only:** the certificate chain and
  revocations; settings eligibility; **sustained** energy disagreement over
  a window at or above the **eligibility threshold** (reference, provisional:
  5 min; 20 min and the whole ride are always above it); and unscored time.
  The race evidence rules of 12.2.6 (a verified signed close, two judged
  race points per chain, coverage) and the line and gap bounds below are
  conditions on all four.
- **Bounds on intervals (eligibility).** A gun or finish straddle longer
  than 64 s (`eligibility_straddle_s`, provisional) makes the ride not
  eligible, with a reason that names the line. Inside the race, time in an
  interval between verified points longer than the maximum gap counts as
  excluded time against the eligibility threshold. Without this, a long
  straddle or gap imported far-side or hidden energy into an eligible ride
  (a 224 s finish straddle moved 27 kJ).
- **An ambiguous first point leaves no race time unjudged.** When a chain's
  first kept point may lie on either side of the gun (its mapping interval's
  low side is before the gun and its high side after), the interval from that
  point to the next is judged as the start straddle, with every straddle
  bound (over 64 s: "straddle too long", not eligible). At each offset its
  race side begins at max(gun, the near point placed at that offset), not at
  the gun: the time before that is already uncovered (below), so honest late
  joiners on a slow relay stay eligible. Where no point is
  certainly before the gun, the time from the gun to the first point
  certainly after it also counts in the shared budget below, with no second
  counted twice. This is not a start gate against honest spikes: it closes an
  eligibility gap of 200 to 535 kJ.
- **Unscored time fails closed.** A window that contains unscored time
  (12.4.4) cannot be verified positive: it is ineligible, never a pass.
- **Sustained, not one event.** A window at or above the threshold decides
  eligibility on its **sustained excess**: its excess (scored less verified)
  less a **set-aside amount**, counted from zero. It is ineligible when that
  sustained excess is above its allowance at every feasible offset.
  - The set-aside amount is the largest excess found in any stretch inside the
    window of length at most the **set-aside span**, **2 x the granted T in
    device seconds** (provisional; never "two checkpoint intervals", which a
    relay could stretch by dropping checkpoints), and **never more than
    2 s x `P_event`** (at most 4 kJ at the 2,000 W cap).
  - So one honest hold, one dropout or one short burst never decides
    eligibility on its own; it is reported, with its verdict and joules, in its
    short windows. A large excess is set aside only up to the cap, so it still
    fails. Repeated bursts, each set aside in its own 5 min window, add up in
    the 20 min and whole-ride windows, which set aside only one.
- **Below the threshold every discrepancy other than unscored time is "effort
  not verified"**, with its joules and possible cause, and standing is
  unchanged. A platform may set a lower threshold; the reference does not
  until the honest-ride gate shows its false-ineligibility rate.
- **A span under a recoverable vouch bit or an unreported epoch costs that
  span**, from the last checkpoint verified under the clean epoch before it to
  the first affected tick of the clean epoch after it, as a positive statement
  reports it. A lost recovery notice cannot shorten it. The ride is
  settings-ineligible on this ground only when excluded time totals the
  eligibility threshold.
- **One budget.** Uncovered race time, settings-excluded time and long-gap
  excluded time share one budget against the eligibility threshold (300 s,
  and 60 s where a platform sets that), with no device time counted twice.
  Separate budgets let a 264 s hole at the start stay eligible beside other
  excluded time. `require_verified_start` keeps its default (off). The
  reason is "long gaps: excluded time" when long gaps are part of it, and
  "excluded time: not covered and settings" when there are none.

**Worked checks** (Bicycle Power trainer source, `g_sched` 0.75 s, `f` 2 %,
reference policy; "allowance" is `E_event + f x E_verified`; "set aside" is
`min(largest excess in 2T, 2 s x P_event)`):

- **Case 8, short burst.** A 15 s sprint, 800 W true and 880 W scored, inside
  an honest hour at 250 W: 1,200 J excess.
  - T = 2 s: its 16 s window has verified 12,250 J and allowance 0.75 s x
    800 W + 245 J = 845 J, so **mismatch** with 1,200 J. In its 5 min window
    (verified about 83,250 J): set aside `min(4 s x 80 W, 1,600 J)` = 320 J,
    sustained 880 J against an allowance of 600 + 1,665 = 2,265 J. Eligibility
    unchanged: **"effort not verified"**.
  - T = 16 s: the 16 s interval holding it averages 766 W. Set aside
    `min(1,200 J, 2 s x 766 W = 1,531 J)` = 1,200 J, sustained 0. Same outcome.
- **Case 9, honest hold.** A 2 s dropout across a step from 800 W to 250 W,
  the scorer holding 800 W: 1,100 J over-credit. Its 16 s window: allowance
  600 + 168 = 768 J, excess 1,100 J, held samples scored 1,600 J, which covers
  the excess beyond the allowance: **held-value over-credit**, 1,100 J. Its 5
  min window: set aside `min(1,100, 1,600)` = 1,100 J, sustained 0: eligibility
  unchanged, "effort not verified". **The 800 W to 80 W hold** (1,440 J): set
  aside `min(1,440, 1,600)` = 1,440 J, sustained 0, passes. Four such holds in
  one 20 min window: 4,400 J less 1,100 J against an allowance near 6.6 kJ,
  passes. The same hour with only scattered 5 to 8 % loss stays verified.
- **Case 17, sticky watts** (T = 2 s). A crank-event meter, 1 s surges at
  800 W then 3 s coasting with the scorer holding 800 W through each coast (as
  the case configures it): every 4 s, 800 J verified and 3,200 J scored. Every
  window reports held-value over-credit. 5 min window: excess about 180 kJ, set
  aside at most 2 s x 400 W = 800 J, sustained about 179 kJ against an
  allowance of about 2 kJ: **ineligible**, the same consequence a mismatch
  would carry.
- **Case 20, flag flipped.** The case 9 trace with the scorer's marks changed:
  "mismatch" instead of "held-value over-credit", same joules, same set-aside,
  same "effort not verified", same eligibility.
- **Case 22, sustained inflation** (T = 16 s). 5 % for 5 min at 250 W: 3,750 J
  excess. Set aside `min(5 % x 250 W x 32 s = 400 J, 2 s x 250 W = 500 J)` =
  400 J. Sustained 3,350 J against an allowance of 188 + 1,500 = 1,688 J:
  **ineligible**. The same 5 % for 60 s only: 750 J, mismatch in its 64 s window
  (allowance 188 + 320 = 508 J); in its 5 min window 750 - 400 = 350 J, under
  the allowance: "effort not verified".
- **A hard final effort.** The last 30 s scored at 1,500 W while the meter
  verified 500 W: 30 kJ excess. `P_event` is 500 W, so the set-aside is capped
  at 1,000 J; sustained 29 kJ against a 5 min allowance of about 375 +
  1,650 = 2,025 J: **ineligible**.
- **Repeated sprints more than 5 min apart.** 15 s at 1,000 W scored against
  800 W verified, every 6 min, at T = 2 s: 3,000 J each. Each 5 min window:
  set aside 800 J, sustained 2,200 J against about 2,265 J, so each burst alone
  is "effort not verified". Every 20 min window holds three or four: 12,000 J
  less 800 J (or 9,000 J less 800 J for three) against an allowance of about
  7.1 to 7.3 kJ: **ineligible**. Smaller repeated bursts whose total stays inside the 2 %
  fraction of the 20 min and whole-ride windows are reported per burst and do
  not cost eligibility; that is the tolerance, stated.
- **A forged sample.** One scored sample of 14 kW for 1 s, 14 kJ excess, in a
  stretch verified at 250 W: set aside at most 500 J, sustained 13.5 kJ:
  **ineligible**. `P_event` comes from the verified side, so the forged sample
  widens no allowance and buys no set-aside.

**Gaps, lines and deadlines.**

- **Gaps are under the rider's control.** A merged interval longer than the
  policy's maximum gap is "resolution not met". A race may mark decisive
  windows with a required T; an undelivered or refused T change there gets the
  same verdict. **T = 16 s is the default**; a lower T is offered only on a
  topology and serving channel that passed the radio regression gate.
- **Straddles.** The interval holding a line (the gun, an intermediate line,
  the finish) is a **straddle**, judged only as its own boundary window. Its
  race-side scored energy may not exceed the interval's verified total plus
  the ordinary tolerance; exceeding it is a mismatch. No further
  allowance is added on top of the full interval total, and scored energy on the far side
  of the line is not counted. The race side is also capped at the physical
  **boundary ceiling** (`boundary_ceiling_w`, reference 2,500 W, provisional)
  x its race-side seconds; energy above the cap is a straddle mismatch. **The
  time after the line runs from the scored crossing**, not from the server's
  send. The boundary ceiling is a short-duration figure, separate from the
  reconstruction bound.
  - **Its race-side excess is carried** (clipped at 0) into every window
    that meets its line, at every length, at each offset of the alignment
    (above).
  - **When the straddle's `u` is above `resolution_u_s`**, its race-side
    scored energy for the eligibility check is the largest over the feasible
    offsets, not the least. A `u` that large needs a relay delay no honest
    relay produces.
  - **A line's far-side bound (`far_max_j`) enters a window's timing test
    only where the line bounds the compared span:** a window, effort or
    segment that starts or ends at that line. A window that merely contains
    an intermediate line takes nothing from it (the reference feed scores
    straight across it), and the sustained-excess allowance never takes a
    line's far-side bound. The literal reading let four
    intermediate lines hide a 5 % five-minute inflation.
  - **The far-side move is an accepted residual for Milestone 1.** Energy
    may move across a gun, finish or intermediate line by up to the
    straddle's verified total, bounded by the straddle length times the
    rider's power there, and the receipt reports it per line and per segment
    as `far_max_j`. 12.6 and the platform note give the measured figures.
- **Straddle length bounds.** For "scored power verified" a straddle longer
  than `boundary_resolution_s` (reference 32 s, provisional) is "resolution
  not met (boundary)". At the finish the bound is tighter:
  min(`boundary_resolution_s`, 2 x the T in effect at the far point +
  `dense_finish_margin_s`), the margin 4 s (provisional), so 12 s at
  T = 4 s and 32 s, as before, at T = 16 s. The gun keeps
  `boundary_resolution_s` (race starts are honestly spiky; the boundary
  ceiling bounds the gun). For eligibility, a straddle over 64 s makes the
  ride not eligible (above).
- **Line densification.** The server requests T = 4 s (`line_t_code` 1,
  provisional) from 40 s before the gun to 40 s after it, and from 40 s
  before the expected finish until the rider's finish is recorded, through
  the ordinary set-T schedule (12.1.10). It never requests a T coarser than
  the race's own, and returns to the race's default T afterwards (not to
  16 s). If the device refuses the line T (FE-C with two slots open, for
  instance), the server requests the finest T the device budget admits
  (T = 8 s for two-slot FE-C) and never re-requests a refused T in the same
  line window. Densification waits while another of the entrant's sessions
  is opening (an opening statement must not queue behind T-change notices)
  and while the relay has been silent for more than 2 x the session's T +
  `line_silence_margin_s` (4 s, provisional). Each of these only leaves the
  race's own T in place, so the outcome is never looser than without
  densification: a relay that drops set T or silences the uplink to dodge it
  lands on the 32 s bound. The platform supplies the scheduled gun and
  expected finish times.
- **A finish is bounded only by a latch after the line:** the final page, or an
  ordinary checkpoint if the close never arrives. When the final page did not
  verify but the signed close did, **the close bounds the finish**: its tick
  and accumulator are latched at acceptance, the same instant as the final
  page, and the receipt says "verified (bounded by close)", reporting the
  final page's own status apart. Without any bound the receipt marks the
  span from the last point's **low** placement (the longest possible span)
  to the line as unverified, and scales the most energy that could hide
  there with that span, never with T alone.
- **Late delivery.** A policy deadline separates live standing from the final
  result; data arriving after it is "late". The deadline is
  `late_deadline_s` (reference 600 s, provisional) after the rider's finish,
  or after the race end when the rider has none. A window or straddle whose
  points would otherwise verify, and one of which arrived after the deadline,
  gets the verdict "late" instead of "verified" (on other verdicts lateness
  is a secondary field). A late window does not count as verified, so the
  ride is not "scored power verified"; lateness alone never changes
  eligibility.

**The close.**

- **Close checks.** Beyond the malformed checks of 12.1.11, a close is rejected
  (and reported) if any of these holds:
  - its `dev_norm` range excludes the opening manifest's or its own manifest's
    `dev_norm`;
  - its accumulator is below the last verified checkpoint's;
  - its tick is past `D_hi`;
  - its statement counter is not above the latest statement counter of that
    boot verified in that session (a later statement of another session may
    arrive first, 12.1.5);
  - the server never sent a close for that session.
- **A close is not evaluated on a session that is already denied or has a
  clock fault.** Session verdicts combine as the worst verdict.
- **A final page far from `t_A` is not evaluated.** A final page whose gap
  from `t_A` could hold two wraps, by the 12.2.3 test, is not evaluated. Only
  `A1` and `A2` exist, and evaluating it without charging would give free
  tries. The finish is then "resolution not met", never a charge.

#### 12.2.8 Verdicts, the power curve and the receipt

Every scored interval gets one verdict: verified, unverified source, mismatch,
under-scored, changed or unknown settings, settings not vouched, not covered,
resolution not met (with its cause: interval length, gap, boundary or timing
uncertainty), held-value over-credit, effort not verified, late, verification
denied, revoked (12.1.12), clock out of policy, or no closure. Two ride-level
fields sit beside them: energy coverage and calibration eligibility. Beside
those the receipt carries "eligible" with its reasons (among them "no signed
close", "race not covered", "no verified session" (race evidence),
"certificate refused (unproven)" (chain: a pen entrant whose refusal is not
yet proven, 12.2.3), a straddle mismatch or over-long straddle naming its
line, and "window coverage"), "scored power verified" (12.2.7),
`preliminary`, the per-line and per-segment `far_max_j`, the under-scored
joules, the crank hold allowance's forgiven joules and joules per hour, and
the "no provenance" verdict when it applies (12.3.13). A standing-vouch
refusal and a certificate refusal are kept separately: the receipt's
provenance block shows `certificate_refused` (a proven refusal, 12.2.3),
`certificate_refused_unproven` (a genuine refusal not yet proven) and
`vouch_refused`, each when it applies.

**The verified power curve** is stated for 5 s, 15 s, 1 min, 5 min and
20 min, each as a range, from verified energy alone, and labelled a property
of the device trace (never a verdict about what a game scored):

- a **run** is a sequence of consecutive verified checkpoint intervals that
  crosses no merged interval longer than the maximum gap, no changed or unknown
  settings span, no not-vouched or not-covered span, and no session boundary;
- **lower bound** for duration `D`: the most energy in any run whose length is
  at most `D`, divided by `D`;
- **upper bound**: the most energy in any run whose length is at least `D` and
  at most `D` plus two of its intervals (the shortest run that can contain a
  window of length `D`), divided by `D`;
- a duration shorter than the checkpoint interval is not reported, and the
  receipt says when an excluded span removed part of the trace.

**The receipt records** the policy version, every revocation list used
(manufacturer id and sequence), the scored-stream origin fields, and the
challenge binding: race, entrant and declared power-source channel ID (the
context hash preimage).

#### 12.2.9 Trust, identity and modes

- **One device key, one entrant.** The server flags any device public key that
  serves different entrants in overlapping race time **within one event** (the
  set of races the server is configured to treat as one event), whichever
  certificate each session presented. Several sessions for one entrant (both
  slots, or a trainer's two channels) are accepted. **The overlap is judged in
  race time** (gun to finish), not session time; with no gun the race span
  is the whole ride (fail closed), and with no finish and no end it runs to
  the last verified point. A one-key flag blocks "scored power verified" and
  makes the ride ineligible; both entrants' receipts
  name each other, and the platform resolves the flag (12.6), the server
  picks no winner.
- **Revocations and root validity are judged on race time**, the server's
  time, per interval (12.1.12).
- **Demo mode** may report "valid development signature". **Competition mode**
  requires an explicit policy file, takes no trust or policy default from the
  registry, and rejects every chain, revocation list and rollover through the
  demo root.
- **The evidence bundle** for a third party keeps what was signed but never
  sent: the certificate and its batch chain, the opening and close statements,
  the server's ephemeral public key, the context hash with its preimage, and
  both channel IDs.

### 12.3 The ANT carriage

#### 12.3.1 Pages

| Page | Direction | Use |
|---|---|---|
| `0xF6` (`0xF0` &#124; 6) | inbound **acknowledged** frames | request frames (12.3.2) |
| `0xF6` | outbound **broadcast** frames | response frames: objects and status (12.3.5) |
| `0xF5` (`0xF0` &#124; 5) | outbound broadcast | session pages: checkpoints and notices (12.3.7) |

- **The same two numbers on `0x11` (FE-C) and `0x0B` (Bicycle Power).** Both
  profiles are non-toggle, so the manufacturer-specific range is `0xE0`-`0xFF`
  (`docs/device-profiles.md` 3.4); nothing in the registry is allocated there
  on either type. Their rows in `docs/profile-registry.md`, carrying the
  token `RadiANT provenance` (section 11.8), are added by package 1c.
- **The low nibble is the subtype**, as in section 11's `0x70 | sub`, and it
  equals the direction byte of the MAC input that the page carries (12.1.9):
  `0x05` device to verifier (`RADIANT_SEC_COMPAT_SUBTYPE_PROV_D2V`), `0x06`
  verifier to device (`RADIANT_SEC_COMPAT_SUBTYPE_PROV_V2D`).
- **Weight Scale (`0x77`) carries only `0xF6`** (12.3.15). Heart rate's
  7-bit page number cannot carry either page (11.8).
- **No bursts.** Requests are acknowledged frames; objects are broadcast
  frames. Neither FE-C application handles inbound bursts, and a burst fails
  whole.
- A vendor's private use of `0xF5`/`0xF6` on these types is unknowable. A
  collision fails closed: a foreign page does not verify.

#### 12.3.2 Request frames

```
[0] 0xF6
[1] index (bits 7..4) | count - 1 (bits 3..0)
[2] op (bits 7..4)    | transfer id (bits 3..0)
[3..7] five payload bytes
```

- **The op and transfer id repeat in every frame**, so frames from interleaved
  requesters cannot be merged.
- **The count must be the same in every frame of a request and must equal the
  op's frame count** (12.3.3). A frame whose count disagrees, or whose index
  is not below the count, is malformed.
- A requester uses a **new transfer id for every new request**.

#### 12.3.3 Ops

| Op | Name | Frames | Payload, concatenated in index order |
|---|---|---|---|
| 0 | reserved | | answered NOT_SUPPORTED (detail 0) |
| 1 | GET_CERT | 1 | 5 reserved bytes. Also the probe (12.3.13) |
| 2 | GET_STATEMENT | 4 | 4 reserved bytes, then the nonce (16 B), so the last frame carries 40 nonce bits |
| 3 | RESEND | 1 | `[0]` kind (bits 7..6), transfer toggle (bit 5), slot (bit 4: closes, and kind 1 with H = 1; else 0), H held opening statement (bit 3, kind 1 only), reserved (bits 2..0); `[1..4]` missing-frame mask `u32`, bit `i` = frame `i` missing |
| 4 | OPEN_SESSION | 16 | verifier key `X || Y` (64 B), T byte (T code in bits 1..0, bits 7..2 reserved), context hash (15 B): exactly 80 bytes; the last frame carries context-hash bytes 10..14 (40 unpredictable bits, 12.1.6) |
| 5 | SESSION_CTL | 1 | `[0]` slot (bit 7), sub-op (bits 6..5), T code (bits 4..3), counter low 3 (bits 2..0); `[1..4]` the tag's first four bytes (12.3.7) |
| 6..15 | reserved | | answered NOT_SUPPORTED (detail 0), no other effect |

- **Reserved bits and bytes are checked.** A request with a non-zero reserved
  bit or byte is answered NOT_SUPPORTED (detail 1) and has no other effect.
- **RESEND works the same for certificates, statements and closes.** It names
  the object by (kind, toggle), and a close also by slot, so a RESEND for a
  close can never be served from a statement with the same toggle, nor from
  another session's close (a slot is not reused while its close is held,
  12.3.6). **Kind 1 with H = 1** names that slot's held opening statement
  (12.3.6), the slot bit being the slot number as for a close; **kind 1 with
  H = 0** names the shared buffer's object. An exact repeat of the object's
  last RESEND (same transfer id and payload, sent again after a lost ACK) is
  ignored and counts once toward the RESEND cap.
  **A RESEND of a held close is outside the RESEND cap** (12.3.10), so four
  unauthenticated frames cannot deny a signed close; it stays subject to the
  request-frame bucket.
- **A malformed RESEND** (NOT_SUPPORTED, detail 1, no other effect, so not
  counted toward the RESEND cap): kind 2 (a status is not an object); H set
  with a kind other than 1; the slot bit set with kind 0, or with kind 1 and
  H = 0 (a reserved bit set); an empty missing-frame mask. Mask bits naming
  frames beyond the named object's frame count are ignored; a mask that names
  no frame of the object counts as empty.

#### 12.3.4 Reassembly (multi-frame requests)

- **Reassembly is idempotent.** The device keeps a received-frame mask per
  (op, transfer id) and accepts duplicate frames (a lost ACK makes the sender
  repeat one).
- **One 80-byte reassembly buffer.** Only a frame with index 0 opens it. A
  frame of a different (op, transfer id) arriving while it is open gets BUSY.
- **One-frame requests (GET_CERT, RESEND, SESSION_CTL) never use the buffer**,
  so a half-sent OPEN_SESSION cannot refuse a keepalive or a close.
- **A partial request is dropped 10 s after its first frame.** A duplicate
  frame does not restart the timer, so occupancy stays bounded.
- **After a multi-frame request completes** (GET_STATEMENT, OPEN_SESSION),
  frames with the same (op, transfer id) are acknowledged by the link layer
  and ignored for 10 s; a late repeat of the final frame creates nothing. A
  multi-frame request the device refuses enters this ignore list too.
- **One-frame requests never enter the ignore list.** SESSION_CTL at 4 Hz
  wraps its 4-bit transfer id inside 10 s. A repeated RESEND or GET_CERT is
  handled by its exact-repeat rule (12.3.3, below). If RESENDs entered the
  list, 16 unauthenticated RESENDs, one per transfer id, could block every
  honest repair of a held close for 10 s at a time.
- **BUSY in a transfer state (12.3.6) is decided when a request completes**,
  not at its first frame.
- **An exact repeat of the one-frame request that started the object being
  sent or held** (same op, transfer id and payload) is ignored; it never starts
  a second transfer. This holds for GET_CERT during HOLDING whoever sent the
  repeat; a verifier recovers by its retry policy.

#### 12.3.5 Response frames and status

```
[0] 0xF6
[1] kind (bits 7..6) | transfer toggle (bit 5) | frame index (bits 4..0)
[2..7] six bytes
```

| Kind | Object |
|---|---|
| 0 | certificate (120 B) |
| 1 | statement (plain or session-opening) |
| 2 | status (one frame) |
| 3 | session close |

- **Frame 0 starts with a two-byte header:** object length in bytes (`u8`,
  header excluded) and subtype (`0x00` for a certificate, the statement
  subtype for a statement, `0x02` for a close). Then the object bytes, six per
  frame (four in frame 0). The last frame is padded with `0x00`; padding is not
  signed and a receiver ignores it. At most 32 frames (190 object bytes).
- Sizes: certificate 21 frames, plain statement 20, close 22, session-opening
  statement 26.
- **One transfer toggle is shared by kinds 0, 1 and 3.** The first object
  after boot carries toggle 0. Every accepted request that starts a transfer
  of a new object flips it; a RESEND or a repeat of the same object never
  does.
- **Each frame is sent once, in index order.** Loss is repaired by RESEND, which
  re-sends the frames its mask names, in index order, subject to the next
  rule.
- **A RESEND never delays a first pass.** While an object's first pass has
  unsent frames, those frames go first, in index order. Frames a RESEND names
  are sent after the first pass ends. When a RESEND arrives during the first
  pass, the named frames already sent are queued behind the pass. The named
  frames not yet sent are ignored, because the pass sends them anyway, and
  they are not reordered.
  Otherwise one unauthenticated RESEND per slot naming frame 0 would hold a
  signed close in its first pass for ever, and its hold would never start.

**Status frame** (kind 2, toggle 0, index 0): `[2]` status, `[3]` op and
transfer id of the request answered (the request frame's byte `[2]`), `[4]`
detail, `[5..7]` reserved.

**One status buffer.** A newer status replaces one not yet sent. The status
limit (12.3.10, at most one per 2 s) counts statuses posted to this buffer,
not frames sent. A request that would post a status within 2 s of the last
posted one gets none.

| Status | Name | Detail |
|---|---|---|
| 1 | BUSY | 0 |
| 2 | NOT_SUPPORTED | 0 unknown op; 1 malformed (reserved bits, count mismatch, an index not below the count, a malformed RESEND, a verifier key off the curve or the identity); 2 object not held (RESEND) |
| 3 | SLOTS_FULL | 0 |
| 4 | RATE_LIMITED | seconds until a retry can succeed, saturating at 255; 255 for a RESEND past its cap (12.3.10) |
| 0, 5..255 | reserved | |

**Status frames are unauthenticated and advisory.** A verifier never changes
security state on one; it only retries or reports. It never ends or abandons
an opening, a session or a fetch on one, and honours a RATE_LIMITED detail
only up to a policy cap (12.2.3).

**Detail values not listed are reserved.** A sender never sends one. A
receiver acts on the status code alone and ignores an unknown detail (forward
compatibility); the frame is not malformed.

#### 12.3.6 Transfer states

- **IDLE, SENDING, HOLDING.** One object at a time per device. HOLDING keeps a
  sent object for RESEND.
- **The device is SENDING** during any object's first pass (a close's
  included), while a statement is being signed, and while an accepted close
  is not yet signed.
- **A new request gets BUSY during SENDING and pre-empts HOLDING at once**, so a
  session open never waits out the previous object's hold. "A new request"
  means one the device accepts (it completes reassembly and is not refused as
  malformed, BUSY, RATE_LIMITED or SLOTS_FULL); the pre-emption happens at
  acceptance, before any signing or ECDH work it starts. A refused request
  leaves the held object. For OPEN_SESSION, the curve and identity check is
  part of the first refusal check, malformed (12.3.10 gives the order), so
  an open is accepted before the manifest is taken and before any ECDH or signature work. An
  open that fails the curve check is malformed (NOT_SUPPORTED, detail 1) and
  leaves the held object.
- **A RESEND is not a new request.** It is never BUSY and never pre-empts
  anything. The frames it names join the object's waiting frames in index
  order, subject to 12.3.5 (a RESEND never delays a first pass). An exact
  repeat of the object's last RESEND is ignored (12.3.3).
- **The hold ends 30 s after the object's last emitted frame** (provisional;
  every RESEND emission restarts it), **with a hard cap of 5 min** from the
  object's first frame.
- **A close is the exception, twice:**
  - *Held:* each slot keeps its own close in its own buffer until 5 min
    after its signing completes, or until its first pass ends if that is
    later, so a signed close is never dropped before it has been sent whole.
    A
    RESEND naming that slot is served from there even after another object
    pre-empted it. One shared buffer would let a second session, which anyone
    can open, overwrite the first one's close. **The slot is not reused while
    its close is held** (12.1.10), so no successor session in that slot can
    displace it.
  - *Requested:* a session-control close is authenticated, so it is never
    BUSY. It pre-empts an object being sent, except another slot's close, which
    it queues behind; and its signature is outside the signature rate limit.
  - *Two closes:* a close's first pass ranks before any RESEND frames of the
    other slot's close. RESEND frames of the two held closes are sent
    alternately, one frame from each, when both have frames waiting. So
    unauthenticated RESENDs of one held close, which the RESEND cap does not
    limit, can neither push the other close's first pass past its hold nor
    starve its repair.
- **The opening statement is also held per slot**, like a close, in a
  statement buffer of its own. Another request does not evict it. It uses
  the general hold above (30 s after its last emitted frame, capped at 5 min),
  not the close's 5 min hold, and is also released when its slot's session
  ends or the slot is released (12.1.10 rule 7). A RESEND with kind 1, H = 1
  and that slot (12.3.3) is served from it.
- **A pre-empted object is suspended, not dropped.** When a close pre-empts an
  object in SENDING (a certificate, a statement, or the other slot's opening
  statement), the device sends the close, then **resumes the suspended object
  from its next unsent frame**. So the other slot's opening statement still
  completes its first pass, and its start notice and checkpoints follow. While
  an object is suspended the device is in SENDING (new requests get BUSY). An
  object in HOLDING that a new request pre-empts is dropped; a RESEND for it
  gets NOT_SUPPORTED, detail 2.
- **Order after an accepted close:** the time echo and the final page first
  (each sent up to three times), then the close object (kind 3).
- **No checkpoints before the verifier can check them.** A slot emits no
  checkpoint while its opening statement's first pass is being sent. When that
  first pass ends, the device sends the **start notice**, then checkpoints.

#### 12.3.7 Session pages (`0xF5`) and truncation

**The 32-bit tag on the air is the first four bytes of the full CMAC**
(12.1.9), in output order, in bytes `[4..7]` of every session page and in
bytes `[1..4]` of the session-control payload.

**Checkpoint:**

```
[0] 0xF5
[1] kind=0 (bit 7) | slot (bit 6) | epoch lsb (bit 5) | index low 5 (bits 4..0)
[2..3] accumulator low 16 bits, u16
[4..7] tag[0..3]
```

**Notice:** byte `[1]` = kind 1 (bit 7), slot (bit 6), type (bits 5..4), and the
top four bits of a 20-bit value `V` (bits 3..0); bytes `[2..3]` = the low 16
bits of `V`, `u16`; bytes `[4..7]` = tag.

| Type | Notice | `V` (bit 19 first) |
|---|---|---|
| 0 | state change | epoch low 6 (19..14), effective tick low 14 (13..0) |
| 1 | T change, start notice and terminal notice | refused (19), `granted_T_code` (18..17), `end_reason` (16..14; 0 = T change or start notice, 1..3 = terminal notice, 4..7 reserved), effective tick low 14 (13..0) |
| 2 | time echo | counter low 3 (19..17), device time low 17 (16..0) |
| 3 | final page | epoch low 4 (19..16), accumulator low 16 (15..0) |

Fourteen tick bits cover 9.1 h, longer than a session; seventeen device-time
bits cover 34 min, which the mapping resolves (12.2.1).

**Carriage parameters (12.2):** `k_i = 5`, `k_e = 1`, `k_a = 16`, `k_f = 4`,
`k_n = 14`, `k_s = 6`, `k_d = 17`, `k_c = 3`, `k_t = 32`. The index span is
32 intervals (64 s at T = 2 s, 512 s at T = 16 s).

**Repeats.** A checkpoint is sent once. A state notice, a T-change notice, the
start notice and a terminal notice are each sent **3 or 4 times**; a time echo
**2 or 3 times**; a final page **1 to 3 times**. A duplicate keepalive, set T
or close re-sends its stored reply (rate-limited, 12.3.10).

**If no slot frees before a slot's next latch, the older checkpoint is
dropped.** Totals are cumulative, so a lost page only merges two intervals.

**A claim never pairs old payload bytes with a new tag.** The device hands the
finished 8-byte page over in one step (a two-buffer swap or equivalent); a
claim racing the latch sends either the old page or the new one, whole.

#### 12.3.8 Sharing inside provenance

- **Checkpoints first, but not strictly.** While any notice or transfer frame
  is pending it gets **at least one provenance slot in three**, so a close or a
  notice cannot starve behind checkpoints. The share counts transmitted
  provenance pages. Checkpoints are sent earliest posted first.
- Within that share: first-time time echoes and final pages first, then other
  first-time notices, then a close's object frames, then status frames, then
  held opening statements' frames, then the shared object's frames, and **re-sent replies to duplicate control
  frames last**, so a radio replaying a valid control frame can never
  starve a transfer (and 12.3.10 caps those re-sends anyway).
- **A notice's repeats (12.3.7) are first-time copies**, not re-sent replies,
  and the copies of pending notices of one rank are sent round robin.
- **One queued state notice per session** (12.1.9). A newer state notice
  replaces the older one's unsent copies and is queued with all of its own.
  Likewise one queued first-time keepalive echo and one queued T-change
  notice per slot (12.1.9).
- **Keepalive echoes do not starve the rest.** After a keepalive echo page,
  the next provenance page from the echo, notice and transfer ranks goes to a
  waiting notice, close, status or opening-statement frame if one is queued
  (alternation), so a session holder's valid keepalives on one slot cannot
  hold off the other slot's start notice, notices, signed close or opening
  statement. The turn lasts while a keepalive echo is still queued; a
  checkpoint in between leaves it unchanged. During a turn a waiting notice,
  close, status or opening frame may go ahead of a queued close echo or final
  page (one page per keepalive echo). A close's own echo and final page
  never start a turn and rank first outside one: they are one bounded reply
  per session. (A full round robin over slots was withdrawn for Milestone 1,
  since it would change frozen set 1 vectors; 12.6 states the residual.)
- **Nothing is dropped at a full queue.** A state notice, T-change notice,
  echo, or close echo or final page that meets a full queue stays pending and
  is posted at the next poll, as the start notice already is.
- **This does not fit beside T = 2 s on every carriage:** while a transfer or
  notice is pending, a 2 s session can merge some intervals. The server keeps
  its own transfers out of decisive windows.

#### 12.3.9 Page 71 and the request intercept

- **A provenance request never touches page 71 on a device with provenance
  enabled.** Request frames are taken before the device's control-page
  handling, so page 71's "last command" and its sequence are unchanged by
  provenance traffic, and its latency is affected only through slot 3 sharing
  (12.3.11).
- **A device with provenance compiled out, or disabled at boot** (12.1.8, "Boot
  check"), handles page `0xF6` as any unknown acknowledged page: on FE-C it
  answers with page 71 reporting the command not supported; on Bicycle Power it
  sends nothing.
- **A dual-profile trainer's non-serving channel** (FE-C when it serves on
  `0x0B`) **stays byte-identical to the same device with provenance off**: it
  carries no provenance page, takes no request intercept, and treats page
  `0xF6` exactly as the provenance-off device does (page 71 "not supported").
  A verifier that gets that answer on FE-C from a device that also broadcasts
  `0x0B` with the same device number probes the `0x0B` channel; a statement
  served there names the FE-C channel as its sibling.

#### 12.3.10 Rate limits (requests are unauthenticated)

Provisional device defaults (Kconfig); none is a wire field.

| Limit | Default | When exceeded |
|---|---|---|
| request frames processed (**SESSION_CTL is exempt**, so a close is never refused) | token bucket, burst 16, refill 8 per second | the frame is ignored (the link layer has already acknowledged it) |
| signatures (plain and session-opening statements) | at most one per 10 s; **a close is exempt** | RATE_LIMITED |
| session opens | at most one per 30 s | RATE_LIMITED |
| RESEND | at most 4 per object (an exact repeat counts once); **a RESEND of a held close is exempt** (the request-frame bucket still applies) | RATE_LIMITED, detail 255 |
| keepalives that pass the keyless checks (below) | at most 4 per second per slot | the excess is dropped before any CMAC work and counted; never a reason to end the session |
| re-sent replies to duplicate keepalive, set T or close | at most one per 4 s per slot | the duplicate is ignored |
| status frames | at most one per 2 s | the request is ignored, unanswered |

A valid keepalive replayed at 4 Hz therefore costs at most one re-sent echo
every 4 s; a radio replaying the last valid frame cannot hold provenance slots.
**Accepted set T frames count toward the same per-slot limit** as keepalives.

**A limit written "at most one per `t`"** allows the next event at exactly
`t` after the previous one.

**The keepalive limit is keyless.** It counts a slot's keepalive frames that
pass the checks needing no key: the slot has an open session (12.1.10 rule
6), the spare sub-op drop, and the duplicate check against the last accepted
keepalive (rule 3). They are counted before the CMAC is computed. Forged
frames can therefore use up the allowance; that only denies verification,
no more than jamming the return slots, which are already full at 4 Hz.

**OPEN_SESSION refusal order.** Malformed (the curve and identity check
included), then BUSY, then SLOTS_FULL, then RATE_LIMITED, whose detail is
the larger of the open-window wait and the signature-window wait. Admission
(12.1.10) is a query and changes nothing.

**What spends a window.** An open that is malformed, or whose verifier key is
off the curve or the identity, is refused before any ECDH or signature work
and spends no window; the curve check comes before the manifest is taken. An
open that reaches ECDH spends the open window. The signature window is spent
only when a signature is computed.

#### 12.3.11 FE-C (`0x11`) carriage

FE-C sends its pages in a five-message group: slots 0 and 1 page 16, slots 2
and 3 the equipment page (25 on a trainer, 19 on a treadmill), slot 4 the
settings pages, with a common-page group at the profile's cadence. Slot 3 is
the only slot that may be pre-empted, because slot 2 carries the equipment page
when slot 3 is taken.

**Definitions.** A message is one transmitted broadcast of the channel. An
**available slot 3** is group slot 3 of a group that is not the common-page
group (in the common-page group slot 3 carries page 80). The three **classes**
competing for slot 3 are page 71 (command status), on-request pages (page 70
requests) and provenance. A class is **pending** from the instant it has a page
to send until that page is sent. "Page 71 waits `w` messages" means `w`
messages are transmitted after it becomes pending and before it is sent.

**The rules (normative for an FE-C device serving provenance):**

- **F1, slot 3 only.** In every group, slots 0, 1, 2 and 4 carry exactly what
  they carry with provenance off, and a common-page group carries no provenance
  page. A provenance page appears only in an available slot 3, where it
  replaces the equipment page as page 71 does. Every FE-C interleave minimum
  then holds with every available slot 3 taken.
- **F2, two-way sharing when idle.** While provenance has nothing pending, a
  sole FE-C reply gets the next available slot 3. If both replies are pending,
  the slot goes to the class that took the earlier turn, with page 71 winning
  the initial tie. Track the last FE-C reply independently of provenance so a
  device with no verifier transmits exactly as one with provenance compiled out.
- **F3, round robin while provenance is pending.** Each available slot 3 goes
  to the first pending class after the class that took the previous available
  slot 3, in the cyclic order page 71, on-request, provenance. A slot whose
  write the radio refuses counts as taken by the class it was given to. A
  refused provenance page stays pending; a refused page 71 or on-request page
  is treated exactly as with provenance off (consumed when encoded), as F2
  requires. An available slot 3 that no class takes (the
  equipment page, nothing pending) leaves the order where it was. After init
  the first round starts with page 71. The order is kept while the provenance
  source is detached and re-attached, and does not move while none is
  attached (F2 applies then). A body handed to slot 3 as provenance that is not
  a provenance page (byte 0 below `0xE0`) is refused and counts as nothing
  pending for that slot.
- **F1 is an on-air property.** A device meets it by running the slot choice,
  the radio write and the write's verdict as one serialised step. A slot whose
  write the radio refuses is rewritten with that slot's own page before the
  next message leaves, so a refused slot 4 never repeats slot 3's provenance
  page.
- **F4, FE-C reply bounds.** Each continuously pending FE-C reply class waits
  at most 14 messages, plus five for an intervening common-page group. In the
  worst case it becomes pending just after an available slot 3. The next
  available slots 3 are 5, 10 and 15 messages later; by F3
  the other two classes take at most the first two, so the reply goes in
  the 15th message, after 14. With provenance idle, F2 gives each reply class
  at most 9 waiting messages under contention and 4 when it is the sole pending
  class, plus five for an intervening common group in either case.
- **F5, provenance's share.** While provenance is pending it gets at least one
  of every three consecutive available slots 3 (F3). Under a controller
  commanding about once every 1.3 s (Zwift, measured 2026-11-28) page 71 is
  pending almost always, and provenance gets about every second available
  slot 3; without F3, page 71 alone took every slot 3 in the ride.
- **Floor T 4 s (provisional);** checkpoint budget 0.25 checkpoint pages per
  second (provisional), counted as `sum over sessions of 1 / 2^(c+1)`. A
  session at T = 2 s needs 12.5 % of slots, more than FE-C can give under 1 Hz
  commands.
- **Costs** (FE-C serving only): under contention, page 71's worst wait rises
  from 9 messages (14 across a common-page group) to 14 messages (19 across a
  common-page group) while provenance is pending. A verifier's acknowledged
  frames collide with a second controller's about one time in four, and Zwift does not retry
  a command. Under frequent commands while provenance is pending, some page 71
  statuses are superseded by the next command before they are sent: the same
  single status slot as with provenance off, only with a longer wait.
- **What a test of F1 to F5 asserts** (2a): with no provenance pending, output
  byte-identical to provenance off over the existing 264-message test; with
  every available slot 3 claimed, every FE-C minimum held and no provenance
  page outside an available slot 3; page 71 never waiting more than 14
  messages (19 across a common group), under a command every 1.3 s; provenance
  getting at least one of every three available slots 3 while pending; a slot
  whose write the radio refuses counted as taken by its class, with a refused
  provenance page still pending and a refused page 71 or on-request page
  handled as with provenance off.

#### 12.3.12 Bicycle Power (`0x0B`) carriage, and the interleave derivation

**A dual-profile trainer serves provenance on `0x0B`** (ADR 0026); its FE-C
channel then carries no provenance page and stays byte-identical. A
standalone power meter serves on `0x0B`. The rules below derive the
power-only rotation, which is time-synchronous. A crank-torque meter is
event-synchronous: the profile ([MD_PWR_003]) forbids event-synchronous
power-only updates, so it rotates `0x12, 0x12, 0x12, 0x10`. **In M1 it serves
no provenance**, and a verifier's probe reports "no provenance". A
derivation for that rotation is reserved for a later milestone. Floor T 2 s; checkpoint budget 0.5625
checkpoint pages per second (provisional: a 2 s and a 16 s session together).

**Definitions, used by the rules and by their tests:**

- A **slot** is one channel period of the master, 8182/32768 s (about
  0.2497 s). Slots are numbered consecutively; the profile's 121-message cycle
  numbers them `m = 0..120`, with page 80 at `m = 119` and page 81 at
  `m = 120`.
- The rules are stated over the page the device **schedules** for each slot.
  A slot whose transmission does not happen (the radio denied it, as at a
  two-master crossing, ADR 0024) counts as a slot that carried no page `0x10`
  and no provenance page; it costs the same with provenance off, and the
  bounds below are for scheduled pages.
- A slot whose **write the radio refuses** transmits the previous buffer again.
  A refused provenance page counts as not sent. A provenance page that the
  radio repeats because of a refused write counts as a provenance page in that
  slot for C1, so on the air two provenance pages are never within four slots,
  repeats included.
- A **provenance page** is any page `0xF5` or `0xF6` scheduled on the channel
  (session page, object frame or status frame).
- **Back to back** is two provenance pages in consecutive slots.
- The **power-page gap** is the time between the starts of two consecutive
  slots scheduled with page `0x10`: the slot difference times 8182/32768 s.
  Loss on the air is not part of it.
- A **calibration exchange** lasts from a calibration request's arrival until
  three slots after the last calibration-response page, and at most 2 s after
  the request's arrival. A request arriving within 10 s of the start of the
  previous exchange is answered as usual (C3 keeps the response's slot; within
  10 s of the last calibration performed, with its stored result, 12.1.4) but
  starts no new exchange. Calibration requests are unauthenticated, so this
  bounds what a stream of them can deny: provenance is silent at most 2 s in
  every 10 s, which fails safe (verification denied, never given). A device
  may count both limits in whole slots from the first slot after the request
  (8 slots for the 2 s, 41 slots for the 10 s); the difference is under one
  slot.
- The derivation covers a **power-only rotation** (page `0x10` is the main
  page). A device whose rotation includes the torque pages `0x11`, `0x12` or
  `0x20` shall not serve provenance on `0x0B` until a derivation for that
  rotation exists.

**The Bicycle Power profile's transmission rules this rests on**
(`D00001086` Rev 5.1, Table 7-2 and section 14; facts only):

- **P1.** Page `0x10` is the default broadcast page of a power-only sensor,
  sent **at least twice in every four messages**.
- **P2.** Pages 80 and 81 are required, each **at least once every 121
  messages** (the profile's 30.25 s; 30.21 s at this period). Page 82 is
  optional, at least once every 61 messages when sent.
- **P3.** Calibration responses (page 1, `0xAC`/`0xAF`) are broadcast in
  answer to an acknowledged request; the display repeats the request until it
  is acknowledged and waits for the response. The profile sets no response
  deadline: a sensor may keep sending power pages until its result is ready.

**The rules (normative for a `0x0B` device serving provenance):**

- **C1, the cap.** In any four consecutive slots at most one carries a
  provenance page. C1 implies never back to back: two provenance pages are at
  least four slots apart.
- **C2, twice in four.** Provenance never makes a window of four consecutive
  slots carry fewer than two page `0x10`. Outside a calibration exchange (C4)
  every such window holds at least two, whenever the same device with
  provenance off would hold them. With pages 80 and 81 adjacent this means **no
  provenance page in slots `m = 117, 118, 0, 1`**; with page 82 enabled it also
  means **no provenance page within three slots before or after a page 82**.
  C2 restricts provenance pages only.
- **C3, every other page keeps its slot.** Pages 80, 81 and 82 and calibration
  responses are scheduled in exactly the slots they take with provenance off;
  provenance only ever replaces a page `0x10`. So page 82's schedule is the
  provenance-off schedule, and a device with provenance compiled in and no
  verifier transmits exactly as one with it compiled out.
- **C4, calibration first.** During a calibration exchange no provenance page
  is scheduled. The response goes in the slot it would take with provenance
  off.
- **C5, a refused or withdrawn claim leaks no slot.** A slot the provenance
  claim does not take carries what it would carry with provenance off.

**What follows (the proof).** Items 1 to 3 hold outside a calibration exchange
and for scheduled pages; during an exchange provenance is silent (C4) and the
channel is exactly the provenance-off channel.

1. **Gap.** Both neighbours of a provenance page carry page `0x10`: not
   another provenance page (C1), not page 80 or 81 (C2 excludes `m = 118` and
   `m = 0`, the slots next to them), and not page 82 (C2 excludes three slots
   either side of it). A provenance page can share a window with one of pages
   80 and 81 (`m = 116` with page 80, `m = 2` with page 81) but never with
   both, and never with a page 82. So a provenance page is a run of one slot
   without page `0x10`, it never joins or lengthens another run, and the
   longest run is whatever the provenance-off channel already has: the 80/81
   pair, two slots. The power-page gap is therefore never longer than the
   provenance-off run's, at most three slots (**0.749 s, under the 1.00 s
   ceiling** ADR 0026 states) wherever that run has none longer (a provenance
   page alone: two slots, 0.499 s). **One exception: calibration page 1.**
   A calibration copy outside an exchange can sit next to a provenance page.
   This happens at an exchange's first slot when the request arrives after
   the provenance page was sent, or when a request opens no exchange (C4).
   The two pages then form a run of two slots. That run is never longer than
   the 80/81 pair's, never joins it (copies avoid `m = 117..1`), and page
   `0x10` stays twice in every four slots, so the 0.749 s bound holds.
2. **Page `0x10` rate.** In each 121-message cycle the provenance pages lie in
   `m = 2..116` (C2) at least four apart (C1): at most 29 per cycle
   (`m = 2, 6, ..., 114`), and the cycle boundary keeps the spacing (114 to the
   next cycle's 2 is 9 slots).
   - **Without page 82:** at most 31 of 121 slots are not page `0x10`, so page
     `0x10` runs at **at least 90/121 x 32768/8182 = 2.979 Hz over a whole
     cycle**, and at **at least 3/4 x 32768/8182 = 3.004 Hz over any stretch
     of whole four-slot windows that does not include the 80/81 pair**.
   - **With page 82 at its most frequent (once every 61 messages, two per
     cycle):** provenance still takes at most 29 slots, so at most
     29 + 2 + 2 = 33 slots of 121 are not page `0x10`, and page `0x10` runs at **at least 88/121 x
     32768/8182 = 2.913 Hz over a cycle**. This is a bound; the provenance
     share drops, page `0x10` does not.
   - In every four-slot window page `0x10` is at least two (P1).
3. **Provenance throughput.** At most 29/121 of slots (24.0 %), 0.960 pages
   per second, fewer with page 82. The 2026-11-28 ride saw 24.4 % under C1
   alone.
4. **Pages 80 and 81.** Unchanged in position, every 121 messages (30.21 s),
   within P2 (C3).
5. **Calibration page 1.** A calibration response copy is scheduled only
   where page `0x10` stays twice in every four slots, with provenance on or
   off (C3). That excludes `m = 117, 118, 0, 1` and the three slots either
   side of a page 82. **The slot a copy is due in is never offered to
   provenance**, inside or outside an exchange, so provenance adds **zero
   slots** of delay to a calibration response. The response's own delay
   after it is ready is at most nine slots (2.25 s) without page 82, the same
   with provenance on or off. C4 bounds only how long provenance stays silent
   around an exchange: unauthenticated requests can deny at most 2 s of
   provenance in every 10 s.
6. **The ride's 1.00 s.** The 2026-11-28 spike applied C1 only. A provenance
   page next to the 80/81 pair then made three slots without page `0x10`, a
   1.00 s gap, and a window with one page `0x10` in four, which P1 does not
   allow. C2 removes that case.

**Known issue, out of scope.** On master today, with page 82 enabled, page 82
can land next to the 80/81 pair and give a window with one page `0x10` in four
with provenance off. That is a property of the power profile's page 82
placement, not of provenance; C3 keeps it exactly as it is.

**What a test of these rules asserts** (2b, over at least 10,000 slots with
the provenance claim asking for every slot, with and without page 82): no
window of four slots with more than one provenance page; no two in consecutive
slots; no provenance page in `m = 117, 118, 0, 1` or within three slots of a
page 82; every non-`0x10` page other than provenance in the slot it takes in a
provenance-off run of the same length; every window of four with at least two
page `0x10` wherever the provenance-off run has two; no power-page gap above
the provenance-off run's longest, and none above three slots (so none above
1.00 s) where that run has none above three; 29 provenance pages in every
saturated cycle
without page 82; with a calibration exchange, the response in the same slot as
in the provenance-off run and no provenance page until three slots after the
last response, the exchange ending at most 2 s after the request and a
request within 10 s of the previous exchange's start starting none; every
declined claim (C5) carrying what the provenance-off run carries; a provenance
page repeated by a refused write counted against C1.

#### 12.3.13 Discovery: the probe and "no provenance"

Verifiers discover by probe; there is no beacon bit.

- **GET_CERT is the probe.** A provenance device answers with the certificate.
- A provenance-off FE-C device answers page 71 "not supported" (12.3.9):
  **distinguishable from silence**, so the verifier reports "no provenance".
- A provenance-off `0x0B` device sends nothing. The verifier sends **6
  probes, 2 s apart (reference)**, and with no answer reports "no
  provenance".
- **Through the reference relay, FE-C is judged by the six probes alone:**
  page 71 is not forwarded as a 12.4.2 `rx` record, so the "not supported"
  answer is not visible there.
- **The verdict is not permanent.** It clears on a new `hello` and is probed
  again while the rider is in the pen or the race. A probe the relay reports
  as link-layer "failed" is not silence; after six failed probes in a row the
  server waits `reprobe_s` (reference 60 s, provisional) before the next
  round. The receipt shows the verdict when it applies.

#### 12.3.14 Airtime (computed, not measured)

| State | FE-C | `0x0B` |
|---|---|---|
| No verifier | 0 % | 0 % |
| Transfer active | up to 18.5 %, slot 3 only | up to 24.0 % (C1, C2) |
| One session, T = 16 / 8 / 4 / 2 s | 1.6 / 3.1 / 6.3 / (12.5) % | 1.6 / 3.1 / 6.3 / 12.5 % |

| Object | Frames | FE-C, no commands (~1.35 s a frame) | FE-C, ~1 Hz commands (~2.7 s) | `0x0B` (~1.04 s) |
|---|---|---|---|---|
| Statement | 20 | ~27 s | ~54 s | ~21 s |
| Close | 22 | ~30 s | ~59 s | ~23 s |
| Certificate (first contact) | 21 | ~28 s | ~57 s | ~22 s |
| Session-opening statement | 26 | ~35 s | ~70 s | ~27 s |

The `0x0B` column is with no session active. A pending notice or a checkpoint
share lengthens each row (12.3.8). Phase C measures every figure.

#### 12.3.15 Weight Scale (`0x77`) carriage

A scale serves GET_CERT, GET_STATEMENT and RESEND over `0xF6`. A valid
OPEN_SESSION or SESSION_CTL receives `NOT_SUPPORTED` with detail zero and
leaves the scale's provenance state untouched. The scale receives
acknowledged requests and broadcasts every response. Status travels on
`0xF6`. The exchange uses no session traffic or command status page.

The scale has four 250 ms slots per second. The Weight Scale profile's
pattern (`D00000961` section 6.3) is counted in messages on the air, `0xF6`
frames included: page 1 at least every fourth message, and a common page
at least once in every 21, alternating 80 and 81 so that each is sent once
in 42. `0xF6` may use up to every second slot, and only a slot the profile
schedule reports free (`radiant_profile_scale_slot_free`), giving close to
two object frames per second. A
20-frame statement takes about 10 s and a 21-frame certificate takes about
10.5 s before the effects of common-page reservations, signing, request
frames and RESEND. The profile has no controller traffic.

**Waiting for a reading.** A GET_STATEMENT accepted with no stable
reading held is not refused: the device records the acceptance time
(manifest offset 31) and waits up to 20 s for a reading before it signs,
answering other requests BUSY meanwhile, as during any signing. This is
what lets strict freshness work: the rider steps on after the challenge.
The reference simulator also waits until a reading has been stable for 2 s.
It is a class-4 rule, separate from the energy latch wait of 12.1.8,
which a scale does not have.

**A held reading.** A completed reading stays held after the rider steps
off, as the profile requires (`D00000961` section 3.3: the scale keeps
broadcasting its result for a developer-chosen time), and stays signable.
Its stable duration (offset 43) ends at the step-off. A new step-on, a load
change, an unstable reading, a zero or a calibration ends the held reading;
stepping off before a reading completed broadcasts `0xFFFF`.

The scale extends its awake period when it accepts a provenance request
and while an object is queued for transmission. The reference simulator
holds the channel awake for 30 s after recent activity and caps one wake
at 120 s. The hold accommodates RESEND.
The relay sends page 58 as an acknowledged frame once per observed wake
when page 1 advertises user profile exchange. Its `0xFFFF` profile ID and
display capability bit 7 request weight-only operation.

### 12.4 Reference host interfaces

Nothing on the air depends on this section. It pins what the reference relay,
scorer and race server exchange, so that the scorer and the verifier are
independent components and the origin rule (12.2.7) is enforced by
configuration. Every stream is UTF-8 JSON Lines (one JSON object per line,
`\n` separated), over any reliable ordered transport. A **channel** is written
`{"dev":<u16>,"type":<u8>,"tt":<u8>}`, decimal integers, `type` without the
pairing bit.

**Record rules, every stream:**

- Unknown keys are ignored (forward compatibility) and a duplicate key is
  malformed, at every nesting level, including inside the `ch` channel
  object.
- The millisecond fields `rt`, `t0` and `dt` are JSON integers; `t0 >= 0`,
  `dt > 0`, `w >= 0`.
- Hex: writers emit lower case; readers accept either case for byte fields.
  An odd-length hex token is malformed. The context-hash nonce is the one
  exception (12.4.5).
- **A malformed record is dropped, counted, and consumes no `seq`.**

#### 12.4.1 Entrant binding

The race server issues each entrant a **connection token**: a per-entrant
secret of at least 128 random bits, given out of band at registration. It is a
secret, so it travels **only over a confidential, server-authenticated
transport** (TLS or equivalent); the relay's connections to the race server
and to the scorer both use one. The reference relay's plaintext option
(`--insecure-plaintext`) is accepted only for loopback: every resolved
address must be loopback (or the connected peer is checked), never the name
`localhost` alone.

- Every relay connection opens with the token and a **role**: `provenance`
  (to the race server, 12.4.2) or `legacy` (to the scorer, 12.4.3). The token
  binds the connection to an entrant; it does not make the relay trusted. The
  scorer checks tokens against the race server's issued set.
- **One connection per (token, role).** A new connection with a token already
  bound in that role **replaces** the old one: only the holder of the secret
  can rebind, and the server closes the old connection. The gap between them is
  a relay outage (12.2.6). An unknown token is refused.
- Each `hello` starts a new sequence space: the sequence space belongs to the
  connection. A refused `hello` (an unknown token, or one issued to another
  entrant) leaves any existing binding and its sequence space untouched; only
  a `hello` carrying the entrant's own token rebinds.

#### 12.4.2 Relay to race server: provenance frames

The relay (`tools/ant_race_relay.py`) runs on the rider's side and is
untrusted. It carries the server's request frames to the device and the
device's provenance pages back.

```
relay -> server  {"rec":"hello","v":1,"role":"provenance","token":"<hex>",
                  "relay":"<free text>"}
server -> relay  {"rec":"send","id":<u32>,"ch":<channel>,"p":"<16 hex digits>"}
relay -> server  {"rec":"sent","id":<u32>,"result":"acked"|"failed","rt":<relay ms>}
relay -> server  {"rec":"rx","seq":<u32>,"ch":<channel>,"p":"<16 hex digits>",
                  "rt":<relay ms>}
```

- `send` asks the relay to send one acknowledged frame (a request frame) on
  the named channel; `sent` reports the link layer's result. The server's
  **first send** of a frame (12.2.5) is the time it issued the first `send`
  with that frame's bytes.
- `rx` forwards one received broadcast page `0xF5` or `0xF6` from the named
  channel. `seq` starts at 0 after `hello` and increases by one per record.
- **The server stamps every `rx` and `sent` with its own monotonic clock at
  arrival.** `rt` is the relay's claim and never places anything in time. A
  record whose `seq` is not above the last processed is dropped and counted;
  a jump is relay-side loss.

#### 12.4.3 Relay to scorer: forwarded legacy pages

The relay forwards every legacy broadcast page it hears, **unjudged**, on a
separate connection to the scorer, opened with the same token and role
`legacy`.

```
{"rec":"hello","v":1,"role":"legacy","token":"<hex>","relay":"<free text>"}
{"rec":"page","seq":<u32>,"ch":<channel>,"p":"<16 hex digits>","rt":<relay ms u32, optional>}
```

- `seq` starts at 0 after `hello` and increases by one per forwarded page. The
  scorer processes records in arrival order, **drops a record whose `seq` is
  not above the last one it processed** (counted as out of order), and records
  a jump as relay-side loss. In Milestone 1 both counters are reported outside
  the feed.
- **One scorer per entrant.** A valid token issued to another entrant is
  refused. Scoring and hold state belong to the entrant and survive
  reconnects: each `hello` is a new connection and sequence space, but does
  not reset them, and a reconnect emits no second `feed` record.
- The scorer **stamps each page with the race server's monotonic clock at
  arrival**. The reference scorer runs on the race server's host and reads the
  same monotonic clock; a scorer elsewhere receives its clock offset from the
  race server over its authenticated input and states it in its `feed` record.
  `rt` is a `u32` and is never used to place a page in time.
- Provenance pages are not part of this stream (12.4.2).
- Nothing in this stream is evidence of origin. The reported channel is
  whatever the relay says.

#### 12.4.4 Scorer to race server: the scored feed

The scorer (`tools/ant_race_scorer.py`) runs server-side, derives scored watts
from the forwarded pages the way a game does, and shares no code path with the
verifier. It reaches the server over an input the server configures and
authenticates.

```
{"rec":"feed","v":1,"declared":"reference live scoring feed",
 "method":"instantaneous"|"accumulated","entrant":"<id>",
 "clock_offset_ms":<int, 0 on the server's host>}
{"rec":"sample","seq":<u32>,"t0":<server ms>,"dt":<ms>,"w":<int watts>,
 "fresh":true|false,"ch":<channel>}
```

- A sample says the scorer scored `w` watts over `[t0, t0 + dt)`, integer
  milliseconds on the race server's clock. `fresh` is false when the scorer
  held the last value. `ch` is the reported channel.
- **Reference scorer behaviour (not an allowance):** a scored value is fresh
  for one channel period of the scored channel after its arrival (250 ms
  default); a page that arrives within one period plus the jitter tolerance
  of the previous fresh value continues the fresh span, with no held sample
  between. It then holds the last value, marked `fresh: false`, until the
  next fresh value, for at most 2 s counted from the end of that fresh span,
  and then scores 0 W, still `fresh: false`, as a game does when a sensor
  drops out. (So case 9's 2 s dropout carries 1,600 J on held samples, and on
  FE-C instantaneous the scheduled slot-3 gaps appear as held samples, as
  expected.) The server takes no allowance from this; a hold is judged as
  over-credit (12.2.7).
- **The scorer advances on its own clock:** during a relay silence it emits
  the held and 0 W samples without waiting for the next record.
- **A span with no valid scored samples is unscored** (12.2.7: a window that
  contains it is ineligible, never a pass).
- **A fresh value** is a page whose event count changed. FE-C instantaneous
  power `0xFFF` is a lost page; in accumulated mode it also drops the
  baseline.
- **Accumulated method:** the average power between two fresh pages (the
  accumulated-power difference over the event-count difference) is assigned
  back over the span between their arrivals, as fresh. A span longer
  than the accumulated horizon (reference 20 s, provisional), or one with a
  lost baseline, is scored as a hold instead. The hold is the instantaneous
  one: one fresh period, then at most 2 s held, then 0 W. **After a span with
  no average, the new baseline is held at the new page's instantaneous
  power**, never at a stale earlier average marked fresh. **No accumulated
  average spans the finish line** beyond the hold: the platform tells the
  scorer when the entrant crossed it (`Scorer.finish_line()` in the
  reference); across the gun an average may span the line (inside the gun
  straddle's `far_max_j`).
- **The method follows the authenticated class.** Time-synchronous sources
  (FE-C class 1 and the `0x0B` trainer) are scored with the accumulated
  method; crank-event sources (the power meter class) stay instantaneous. A
  feed whose method differs from the one the authenticated class implies
  never gets "scored power verified" (12.2.7).
- **The two origin fields are set by the server's configuration of the input
  the feed arrives on, never read from the feed.** The server accepts a feed
  only when `declared` equals the production method configured for that input,
  and refuses any other with that reason. A feed declaring itself the reference
  feed on a rider-side input is refused.
- **Feed refusal, in order.** The first header on an input is judged; a
  repeated header is ignored and counted. It is refused, with the first
  reason that applies, when: it names another entrant; its
  `clock_offset_ms` differs from the offset the server configured for that
  input (the scorer must state the offset the server gave it, 0 on the
  server's host); it labels itself the reference feed on a rider-side input;
  the input's production method is not the live scoring feed (not scored in
  Milestone 1); `declared` differs from the input's configured method; the
  input is obtained through the rider, in competition mode; the input is
  obtained through the rider at all (not evidence). Samples on an input
  whose header is missing or refused are dropped and counted. A refused feed
  scores nothing: the receipt names the reason, the ride is not "scored
  power verified" and not eligible.
- **The event term follows the server's configuration** of the input and the
  authenticated session: the channel type used for `g_sched` is the session's,
  never a sample's `ch`, and `P_event` is verified-side (12.2.7).

#### 12.4.5 The context hash preimage (reference)

```
context_hash = SHA-256(preimage)[0..14]
preimage     = RFC 8785 (JCS) JSON: keys sorted at every nesting level
               (inside "channel" too), no whitespace, strings raw UTF-8
               with only JCS's mandatory escapes:
               {"channel":<channel>,"entrant":"<id>","nonce":"<32 hex digits>",
                "race":"<id>","server_time":<unix ms>}
```

`nonce` is 16 fresh random bytes per open, so the context hash, and the open's
last request frame, are unpredictable (12.1.6). It is written as 32 lower-case
hex digits; a nonce with an upper-case digit is malformed. The server keeps
the preimage in the evidence bundle (12.2.9). A platform may use its own
preimage, provided it holds at least 128 fresh random bits; the device never
interprets it.

#### 12.4.6 Weigh-in and W/kg receipts

Configure an entrant's `scale_channel` and the race's
`weigh_in_window_us`. The race server's `request_weigh_in(entrant, now)`
starts a one-off exchange on that channel. An optional `scale_cert` skips
the initial certificate fetch. The server derives the 16-byte challenge from
SHA-256 over `radiant-weigh-in/1` followed by a zero byte, 32 random bytes,
and the compact JSON array `[race, entrant, server_time_us]`. The challenge
is the first 16 digest bytes. Server times are monotonic microseconds.

`weigh_in_receipt(entrant)` reports whether the current challenge's reading
authenticated and satisfied policy. It carries the reading, device timing,
calibration epoch, calibration age with the clock it is on, and server
receipt time. Calibration age has a limit per clock (owner, 2026-12-01):
`max_calibration_age_ticks` for a calibration in this boot and
`max_calibration_age_boots` for one before it; both default to the
saturated value, so any age verifies, and an unavailable age (`0xFFFF`)
never does. The empty threshold policy defaults to at most 0.10 kg. The
league accepts a verified
receipt completed within its window. For readings stable before the request,
the server uses the first send time and the signed stable-to-request delta
to bound whether stability could predate the window. The event registry
tracks accepted weighing counters per device key and boot.

`wkg_receipt(entrant, kind=..., index=...)` combines an accepted weigh-in with one
window, segment, or decisive interval from the final, eligible race receipt.
Power is the interval's verified joules divided by its elapsed device
seconds. The receipt includes weight and watts per kilogram from the
signed weigh-in.

- **W/kg calculated from the signed weigh-in** when the platform supplies
  no effective race weight.
- **in-game weight below weigh-in** when the platform's weight is below the
  weigh-in by more than the race's configured centi-kg tolerance. The
  receipt reports both weights and their ratios.
- **verified W/kg** when both receipts pass and the platform evidence meets
  the weight comparison. `record_platform_weight` accepts the platform's own
  record for this race, including confirmation that it directly applied the
  accepted weigh-in. Relay messages carry no platform weight input.

A signed weigh-in attests to the certified scale's reading. A league's
video can provide rider identity and show the weighing conditions, including
the floor, support, clothing and any objects held. The signed receipt makes
no body-composition claims.

### 12.5 Provisional values

Each is a Kconfig default or a verifier policy value, never a wire field or a
value inside a frozen vector; a vector that depends on one names the value it
was generated with (ADR 0026 lists which bench run settles each).

| Value | Default | Kind |
|---|---|---|
| default-on in `apps/trainer`, `apps/power_meter` and `apps/smart_trainer` (every preset, BLE included) | nRF54L15 and nRF52840 | Kconfig |
| PSA key slots in a provenance image | 4; 20 with BLE SMP (Zephyr's generic 16 plus provenance's 4) | Kconfig |
| FE-C floor T | 4 s | Kconfig |
| `0x0B` floor T | 2 s | Kconfig |
| default T requested by the server | 16 s | policy |
| `_SESSIONS` and the admission rule | 2; 12.1.10 | Kconfig |
| checkpoint budget | FE-C 0.25, `0x0B` 0.5625 checkpoint pages per second | Kconfig |
| `F_dev` | 64 | Kconfig |
| `F`, `R` | 16, 64 | policy |
| reconstruction bound | power: 2,000 W to 60 s, 1,500 W to 300 s, 1,000 W beyond; time and distance: 10 m/s | policy |
| event power cap on `P_event`; set-aside span and cap | 2,000 W; 2 x granted T, at most 2 s x `P_event` | policy |
| reference scorer's hold limit (behaviour, 12.4.4; not an allowance) | 2 s | reference scorer |
| reference scorer's jitter tolerance on the fresh span (12.4.4) | 25 % of the channel period (62 ms at 4 Hz) | reference scorer policy |
| `g_sched` per channel type and method | FE-C instantaneous 1.25 s, accumulated 1.25 s; Bicycle Power 0.75 s | policy |
| reference scorer's accumulated horizon (12.4.4) | 20 s | reference scorer policy |
| eligibility threshold, windows, tolerance fraction, maximum gap, drift bound, revolution cap, late-delivery deadline | 5 min; 12.2.7; 2 %; 64 s; set at the bench; 1.2 s per crank source; 600 s | policy |
| boundary ceiling (straddle race-side cap, 12.2.7) | 2,500 W | policy |
| `detect_fraction` and the minimum decisive window | 10 %; set at the bench | policy |
| placement bound `resolution_u_s`; straddle bound `boundary_resolution_s` | 1.5 s; 32 s | policy |
| finish straddle bound under a finer T: `dense_finish_margin_s` | 4 s (bound 2 x T + 4 s, at most 32 s) | policy |
| eligibility straddle bound | 64 s | policy |
| line densification: T, span, silence margin | 4 s; gun - 40 s to gun + 40 s, expected finish - 40 s to the recorded finish; 2 x T + 4 s | policy |
| crank hold allowance | per window min(1 kJ, 2.5 s x `P_event`); 2 kJ per race hour | policy |
| RESEND pacing (12.2.3) | quiet gap max(3 s, 2 x frame interval); tail max(20 s, 3 x interval); drain (queued + 1) x interval + 2 round trips | policy |
| race server fetch timeout | 330 s (verifier library default 150 s, pinned in set 2) | policy |
| object timeout (no new frame, or after the RESEND cap) `object_timeout_s` | 90 s | policy |
| open after an unreleased close `open_after_close_s` | 60 s | policy |
| idle margin `idle_margin_s` (12.2.6 bounds) | 15 s | policy |
| certificate objects checked per fetch window `cert_checks_per_fetch` | 8 | policy |
| release settle wait (12.1.10) | 10 s | policy |
| RATE_LIMITED honoured up to | 60 s | policy |
| "no provenance" re-probe wait | 60 s | policy |
| honest-ride corpus gate (54 rides; every ride eligible at 300 s and 60 s) | at least 80 % "scored power verified" | release test constant |
| hold time | 30 s after the last frame | Kconfig |
| rate limits | 12.3.10 | Kconfig |
| "no provenance" probe count | 6, 2 s apart | policy |

### 12.6 What this section does not prove

Stated so that no receipt claims more:

- who is riding; physical cheats; measurement accuracy; an in-range but
  dishonest calibration; that the signed gain is the one the measurement
  pipeline applied (the repository's devices are simulated);
- which physical device supplied each scored sample, and that the game scored
  the verified source, unless the scored stream is the platform's own scoring
  feed or a confirmed export of it;
- instantaneous power, speed and incline, and shape inside one interval;
  placement in race time finer than `u`; which side of a line the energy in a
  boundary interval fell on;
- anything from checkpoints to a third party (only the signed open and close
  are third-party evidence), or from a verifier on the rider's machine;
- anything when the device key is extractable: **every image this repository
  builds is development grade**, and the demo root's private key is public;
- availability where a nearby radio is hostile. **Denial, never forgery.** A
  nearby radio can:
  - hold both session slots, by opening and closing its own sessions within the
    open rate limit (a closed slot stays unavailable while its close is held);
  - hold the transfer share within the rate limits, evict a held object, or
    spoof pages until a budget ends the session;
  - **send ANT calibration requests**, which the device honours as the profile
    requires, at most one new calibration per 10 s (a request inside that
    window gets the stored result, 12.1.4): each calibration bumps the epoch,
    costs a notice and a statement fetch, and leaves a span "changed, settings
    pending" until a statement reports it; a manual zero taken under load can
    move the reported power until the next calibration. The device reports
    these calibrations as over the air (12.1.4), and the excluded-span cap
    (12.2.7) bounds what they cost the ride: they can make it "settings
    ineligible: excluded time", never verified with wrong settings and never
    "verification denied";
  - an established session's close is protected (a RESEND of a held close is
    outside the RESEND cap, 12.3.10); an open, a re-anchor and a
    statement fetch are not, until authenticated admission exists. Nothing
    here removes plain RF interference;
  - hold the other session slot (valid keepalives or set T within the
    per-slot limit), or send a RESEND stream for a held close, and so delay
    this slot's certificate, plain statements and other lower-ranked pages
    under the strict rank (12.3.8); a steady set T stream within the limit
    can keep the other slot's close and opening statement unsent. No
    stronger than jamming the return slots, and since a session without a
    verified close is never eligible (12.2.6), it denies verification and
    never yields it. Carriage fairness is revisited after Milestone 1;
  - **inject another device's genuine but refused certificate** while the
    server fetches the victim's certificate. It never refuses the victim for
    good: a refusal is final only once a stored opening statement verifies
    under that certificate's key, which needs that other device's key
    (12.2.3). But replaying a refused certificate in the pen can hold the
    victim out of a session, a 60 s re-probe each time, bounded at
    `cert_checks_per_fetch` (8) chain checks per window. Mid-race it only
    stops new sessions;
  - **flag a rider's device as used by two entrants** (12.2.9): an attacker
    within radio range of the victim's trainer, with a genuine session of
    their own on it, makes both receipts carry the one-key flag. In a remote
    race that needs a shared room. Accepted as denial: the flag protects
    against two entrants scoring one device, both receipts name each other,
    and **the platform resolves the flag**; the server picks no winner.
- **A hostile relay can deny, too.** The rider's own relay can hold a signed
  session so the device answers SLOTS_FULL for up to 300 s (the idle
  timeout); denial only. An RF-only dropout in the pen is carried as a live
  session up to its life bound (12.2.6, about 35 min) before the session
  ends; accepted.
- **Which certified device the rider pedals.** A relay can carry the
  provenance of a different certified device than the one the rider is
  using: provenance proves what a genuine device measured and that the
  scored stream agreed with it, not that the rider was the one producing it
  (the first bullet of this list), and the agreement check limits what the
  scored stream can claim to what that device verified.
- **Accepted scoring residuals, with measured figures** (the platform note,
  `docs/provenance-platform-note.md`, gives each with its source):
  - **energy across a line.** The race side of a gun, finish or
    intermediate straddle may carry up to the straddle's verified total,
    bounded by the straddle length times the rider's power and reported as
    `far_max_j` (12.2.7). Measured: 19 kJ across the gun after a genuine
    900 W pre-gun effort and one dropped checkpoint, 6 kJ into a 60 s
    segment, and 12.0 kJ across the finish with the relay holding the close
    20 s at 900 W (reported `far_max_j` 18.9 kJ), before line
    densification; with it, a held close moves at most 9.9 kJ at T = 4 s
    (at most 15.9 kJ for two-slot FE-C at T = 8 s). A server-requested short T
    ahead of every line is a follow-up after Milestone 1;
  - **at the gun**, before the boundary ceiling, a bad phase moved +17.3 to
    +23.9 kJ (inside the gun straddle's `far_max_j`). With the 2,500 W
    ceiling, the most that keeps "scored power verified" is +18.7 kJ (7.8 s
    race side); +15.9 to 17.3 kJ at 11.8 s, +12.3 kJ at 15.8 s, +9.7 kJ at
    3.8 s, where 6.5 kW scored is now a straddle mismatch. With a delaying
    relay the worst gun figure that keeps "scored power verified" is
    +19.3 kJ at 2.2 s up-link delay (+14.2 kJ at 3.8 s race side), and
    +20.9 kJ at 6 s delay keeps the ride eligible but not verified;
  - **at the finish with set T withheld** (so the 32 s bound stands),
    +17.6 kJ (a 31.4 s straddle, 11.8 s race side). Where densification ran
    the finish stays at most 9.9 kJ (T = 4 s) or 15.9 kJ (two-slot FE-C,
    T = 8 s). The gun and finish figures are each once per ride and inside
    the straddle's `far_max_j`;
  - **one crank hold at the first race point** may decide eligibility, at
    most once per ride within min(1 kJ, 2.5 s x `P_event`) (12.2.7);
  - **an honest cost, open for a later decision:** an honest 900 W sprint
    from the gun on a relay with an up-link delay of 4 s or more is a start
    straddle mismatch (not eligible). It comes from the wide-placement rule
    (a straddle whose `u` is above the bound takes the largest race-side
    energy over the feasible offsets, 12.2.7). Relaxing that at the start
    line loosens a security rule, so it is left for the owner after the
    bench;
  - **a short burst inflated in the last 4 s interval before the finish**
    keeps "scored power verified" with +0.4 to +0.9 kJ over a race run at
    T = 16 s, once per ride (densified intervals see a burst's full power
    where a 16 s interval averaged it).
- **Accepted verifier residuals** (vector set 2 states them with figures).
  Each can charge an honest page once; neither can make a page verify:
  - four or more epoch bumps inside one checkpoint interval with every copy
    of their state notices lost; with state notices coalescing (12.1.9) and
    over-the-air calibration rate-limited (12.1.4), an attacker cannot reach
    it;
  - a mapping width plus a relay hold that together reach the index span; only
    the rider's own relay can cause it.

### 12.7 Bluetooth LE carriage

The BLE peripheral exposes one provenance GATT service. The central writes
requests with response and subscribes to object notifications. The service
can share a connection with the equipment's fitness profile. The central
acts as the untrusted relay and forwards objects to the verifier.

Certificates, statements and signed closes use the encodings and signature
domains in 12.1. Session keys, the MAC inputs, the time echo and the close
latch follow the same rules. The BLE checkpoint carries the complete tick,
accumulator and epoch, and the first eight bytes of the CMAC. The verifier
has one candidate for each complete field. ATT MTU limits segment the
transfer independently of the ANT slot schedule and recovery bitmask.

A complete request costs the 12.3.10 request-frame bucket once. A
multi-frame request costs four tokens, a single-frame request one, and
SESSION_CTL none. A refused request fails at the link and changes no device
state. The device sends each queued session notice once, without ANT's
repeat copies.

The [BLE carriage reference](provenance-ble-carriage.md) gives the wire
layout, manufacturer integration and bench procedure.
