# RadiANT security: two payload switches, both off by default, and an identity rule

Checked by: `scripts/check_profile_registry.py` — it asserts that the reserved
page range `0x20-0x2F`, the descriptor's epoch field, the data page's mandatory
counter and the trailing tag space stay claimed in `docs/profile-registry.md`
and `docs/radiant-telemetry.md`, and that the pins in this document (the nonce's
domain byte, the v1 window set, the tag length, the epoch-advance-on-wrap rule,
the descriptor authentication frame and the common-page privacy rules, and the
compat and hostless-pairing pins that sections 7.3 to 7.7 state) are still
stated here. Section 11's pins are checked in
[radiant-security-compat.md](radiant-security-compat.md).
Where a rule is not implemented, its section says so; section 10 lists what is
deliberately not built.

The switches below constrain the page envelope — room for an epoch, a counter
and a MAC byte — so that room is reserved on every RadiANT page whether or not
a channel runs either switch. Finding it missing after the first profile
shipped would be a format break for every deployed node.

**Scope of v1: `X_AUTH` and `X_CONF`.** Both are payload transforms. Neither
touches the address path, the search policy, the RX filters or the scheduler.
`X_PRIV` — continuous per-epoch device-number rotation — is **withdrawn**, not
deferred; section 3.7
records why, so that it is not re-proposed. What replaces it is a provisioning
rule, section 4.

**Sections 1 to 10 secure RadiANT device type `0x60`. Section 11, in
[radiant-security-compat.md](radiant-security-compat.md), is the other
half** — the same primitives on an ANT+ compatibility profile, where the node
stays byte-exact to a Garmin head unit and is verifiable, and on demand private,
to a receiver holding its key. It is a separate Kconfig, off by default, and its
decision record is
`docs/decisions.md#adr-0008`.

**Section 12, in [radiant-provenance-spec.md](radiant-provenance-spec.md), is
a third, asymmetric layer: device provenance.** A device with a
manufacturer-certified P-256 key signs what it measured and the settings it
measured under, for a remote verifier that trusts no relay (the primary use
case is verified race power). It is a separate Kconfig, off by default, written
as transport-neutral objects plus an ANT carriage, and its decision record is
`docs/decisions.md#adr-0026`.

Section numbers are shared by the three files and never reused, so a citation
of "`docs/radiant-security.md` section 11" or "section 12" (the frozen
provenance vector files still carry that form) means the section in the file
that holds it now.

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

Identity is not in this table. It is not a switch and it is not a payload
transform; it is a provisioning rule, and it lives in section 4.

**One primitive.** AES-128 is the only cryptographic primitive in v1: CTR for
`X_CONF`, **AES-CMAC (RFC 4493)** for every MAC in the system, and the SP 800-108
counter-mode KDF with CMAC as its PRF for every derived key. No SHA is linked
anywhere. That saves roughly 1.4 KB, collapses the test surface to four
published vector sets (FIPS-197, RFC 4493, SP 800-38A, SP 800-108), and means
every construction here runs identically on `native_sim` and on a coin cell.

AES is not priced at "about 7 us from the nRF ECB peripheral": that figure
holds on one SoC family and is not a design input: **there is no ECB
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
— and never on anything else. A counter that advanced once per *secured
transmission* instead would fall 5 to 12 counts behind the receiver's clock
every 121-message cycle of a 0x60 node, more for every denied slot. That is
faster than the receiver's re-anchor (at most `period / 16` per verified
window) can follow, so every window would fail within 8 to 45 minutes. The
slot-index tests in `radiant/tests/src/test_sec.c` hold the counter to the
slot.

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
Nothing clamps it to zero: not `0xF3`, not the re-anchor below, not the
master's slot latch. Clamped, a receiver 10 s after boot given an epoch 1000 s
old would count from its own boot. No genuine window would verify, recordings
about 1000 s old would, and because a verified window could not move the anchor
below zero either, it would never heal. A master would count its slots from
boot the same way.
There is no separate allowance for the host's error: the slack is the fixed
128 periods around the supplied phase, and the first verified window absorbs
whatever error is left inside it.

The rule is *verified*, not *accepted*, because the anchor is what decides which
counter every later packet resolves to and whether it is a replay. Unverified
input must not move state that judges later input. A receiver that
re-anchored on every packet passing the replay check would move one or two
windows before that packet's verdict existed, and the check lets through
anything up to 128 periods behind. A keyless injector claiming `expected − 127`
would drag the clock back 127 periods per forged packet, and three such packets
would be enough for recorded genuine windows to deliver as VERIFIED again.
Claiming `expected + 127` instead would walk the clock into a counter wrap, and
the epoch advance that follows is monotone: the receiver would never hear its
real sender again.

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
  per-packet re-anchor would catch up with any delay at once, so the delay
  could grow 128 periods at a step; under the limit it grows by at most 1/16
  of a period per window the attacker gets verified.
- `X_CONF` alone has no verdict and has never re-anchored.

The cost is one 32-bit phase error per channel context. It sits in an
alignment hole, so the context does not grow, and the receive path does no
per-packet re-anchor.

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
at all.

**Tag byte index and window boundary are derived from the counter, not from
arrival order.** By arrival order, one lost packet — against a measured ~0.4%
bench loss floor — desynchronises every window after it, permanently, with no
resynchronisation procedure anywhere in the design.

Self-synchronising, with no resync state and no resync message. This works
because **W divides 256 and divides 65536**, so a byte-counter wrap and a
16-bit-counter wrap both land on a window boundary. That is the reason
`W in {2, 4, 8}` and not, say, 3 or 5, and it is written down here because it is
exactly the kind of constraint a later "let's allow W=6" would violate silently.

**W=1 is refused on a data page.** An inline 16-bit tag needs bytes `[6..7]`,
no data-page layout defines that, and a descriptor declaring a field at bit
offsets 32..39 would silently overlap it. Window encoding 0 (W=1, an inline
tag) belongs to the reliable-command page (`docs/radiant-telemetry.md` section
9, `radiant/src/profiles/radiant_profile_command.c`). `0xF1` refuses any W
outside `{2, 4, 8}`, and the telemetry descriptor parser refuses encoding 0 on
a data page.

**By default, data is delivered as `unverified` before the verdict.** A single
missing packet can prevent verification of two windows. At W=8 and 0.4%
independent loss, strict delivery would lose about 6.2% of transmitted data
(section 7.5). Immediate delivery lets the application choose how to handle
provisional readings.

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
  event as an alarm. Either way, a forged window is visible as a forged
  window rather than only as a counter.
- Without bit 4 nothing is sent, and the byte stream is identical to a build
  without the event.
- `0xF1` bit 2 is the drop-vs-deliver policy (default: deliver), and `0xF4`
  reports window verdict counters, so a host that takes no events still has an
  auditable stream.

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
sender ID and RSSI. The firmware
remembers the sender of only the last eight frames the search held: a frame
released later than that goes up under the channel's own ID and without RSSI.
At W of 5 or more under `DROP_UNVER` that is routine, since a window is
released only after the next one completes. A frame is matched to its sender
by its full 64-bit receive time, and a stack reset forgets every sender, so a
delivery never takes another frame's sender.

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
  window can be reopened and judged again. Unchecked, an injector would get a
  new guess at a window's tag with every window it sent: a chain of 2-frame
  windows, each a 16-bit guess at the one before, would cost about 2^16 x 2 =
  131,000 frames, minutes at air rate, against the 9.1 hours of section 7.5.
  So every keyed channel, scan or tracked,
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
requests, FE-C control) is its own traffic, not the secured stream. The same holds in the other order: 0xF2
(`radiant_ant_sec_key_set()`) returns `CHANNEL_IN_WRONG_STATE` on a master with host
acknowledged data or a burst still in flight: it was queued in the clear and
would otherwise go out in the clear after the key landed; the host retries
once the transfer completes. A key installed by pairing (section 7.4) is
outside that check, since pairing runs its own acknowledged exchange on the
channel. `0xF1` (`radiant_ant_sec_config()`) follows the
same rule: on a master, a `0xF1` that changes the switches, W or the page range
returns `CHANNEL_IN_WRONG_STATE`, with nothing changed, while host acknowledged
data or a burst is in flight or the master is answering a slave's burst. A
channel is only secured once `0xF1` sets a switch, so without this a transfer
accepted under the old policy would go out after the new one was acknowledged.
An identical `0xF1` and any `0xF1` to a slave are never refused (section 3.5
has what a change does to the air).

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
  block ever coinciding.** Leaving it out is the kind of omission that
  produces a scheme which passes every test and leaks the tag key.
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

One root per channel, and every other key derived from it, so a pairing
transfers exactly 16 bytes. Pinned:

```
one 16-byte root per channel, K_root

K_enc  = KDF(K_root, "enc"  || epoch)      X_CONF keystream
K_auth = KDF(K_root, "auth" || epoch)      X_AUTH spread tag, descriptor auth frame
K_id   = KDF(K_root, "id")                 identity resolution (epoch = 0)
K_cmd  = KDF(K_root, "cmd"  || epoch)      reliable-command page, compat command (11.6)
```

`0xF2 SET_KEY` installs **exactly one 16-byte value**, and everything else is
derived. Keys are write-only: there is no read arm for `0xF2` anywhere, and
`MESG_REQUEST` for `0xF2` answers `RADIANT_WIRE_INVALID_MESSAGE`. Keys and every derived
value are wiped on reset.

### 3.5 The epoch, the reboot rule, and the counter wrap

The epoch is a 32-bit key-rotation clock. It is not derived from time: nothing
rotates continuously (section 3.7), so the epoch advances only when something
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
  changes nothing and leaves the channel on its old root.
- **Compat** (`radiant_sec_compat_set_key()`) follows both rules. The on-air
  device number restarts at the provisioning one with every root actually
  installed (a same-root re-send keeps a moved one), and an install that fails
  once the old root is destroyed leaves the channel unkeyed rather than half on
  each root. A real rekey also drops the receive verdict and the Tier I / Tier
  II freshness state, so a pinned stream reads
  UNVERIFIED until new-identity evidence verifies; a same-root re-send keeps
  them.

**A policy change takes effect before `0xF1` answers.** A master builds its
next slot up to a period ahead, and that slot's bytes are also what it
acknowledges with. Left in place, a slot built before a `0xF1` that switches
`X_CONF` on, adds it to `X_AUTH` or widens the page range would put the old
policy's bytes (often the host's plaintext) on the air after the host was told
the change was made, and an acknowledgement in between would carry them too. So
a `0xF1` that changes the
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
"Non-broadcast traffic", section 3.2). This is unconditional, by owner decision: no Kconfig symbol or wire option lets the old policy's frame
through. A node that wants plaintext beside protected pages has two ways to
get it: put those pages outside the secured range, or use `X_AUTH` alone.

**A receiver drops what it heard under the old policy or epoch.** The radio
interrupt queues each secured page for the pump with only its channel and
timestamp. A `0xF1` that changes the policy, and every accepted `0xF3`, empties
that channel's queue along with its windows, under the queue's own lock.
Otherwise the pump would read a page heard under the old epoch with the new
key, and under `X_CONF` alone it would reach the host as a bogus measurement.
An identical `0xF1` and a refused `0xF3` keep the queue.

**A rekey takes back the old key's slot before `0xF2` answers.** The staged slot and the acknowledgement payload of a
keyed, secured master are ciphertext under the old root's keys: readable, and
under `X_AUTH` verifiable, by whoever holds that root, which a rekey is often
meant to revoke. A `0xF2` that installs a different root (or a different base
device number) on such a master takes both back the same way, before the
old root is destroyed and before it answers. The new root leaves the channel
pending, so nothing more goes out in the secured range until the `0xF3` that
follows. A `0xF2` re-sending the root already installed takes nothing back. A
slave, a master with no switch on (its slot is plaintext the policy already
allows) and the pairing exchange, which installs its keys inside its own
exchange on the channel, are left alone. The busy refusal comes first, so a
refused `0xF2` changes nothing. The boundary is the same as for `0xF1`: a frame
already on the air is cut short on nRF, and the TI backend's asynchronous
`RF_flushCmd` may let it complete.

**The host is the authority for the roots it installs**, by owner decision.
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
considered and not built). The obligation therefore sits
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
not migrated: a flash fault can make a record read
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
host epoched at `E` collides with no wrap at all. The node enforces this: an arm is refused (`RADIANT_NODE_IDENT_EBUSY`) while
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

**A counter wrap advances the epoch by 1, on both sides.** With the epoch
advancing only on reboot and on host command, the 16-bit counter wraps after about 4.5 hours at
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

**`0xF3` refuses a phase it cannot represent**: more
than `INT32_MAX` channel periods, or one whose whole wraps (`phase / 65536`
periods) would carry the epoch past that headroom, so `epoch + wraps` must
itself be an epoch `0xF3` would accept. The refusal comes before anything is
written, and is `RADIANT_WIRE_INVALID_PARAMETER_PROVIDED`. An accepted phase's wraps are not folded into the epoch
at `0xF3`: the first packet a receiver resolves, or the first slot a master
builds, advances them as it would after a long silence. Folding them at `0xF3`
would lose the ±128-period tolerance when the phase lands near a wrap.
`tools/ant_sec.py` refuses a phase of 2^52 µs or more before sending it, which
is past the firmware's bound at every period.

### 3.6 What the counter is, exactly, and where the invariant does not hold

"The counter" could mean a packet index within the epoch or a free-running
loss detector, and the two are not compatible. Pinned:
**the counter is the slot index within the current epoch, and it resets to
zero when the epoch advances.** Slot, not packet: it advances on every slot of
the channel, transmitted or not, secured or clear (section 3.1). A loss detector
built on it must handle the epoch reset, which is cheap because the receiver is
told the epoch, and must subtract the clear pages it heard between two data
pages (`docs/radiant-telemetry.md` section 6).

And the byte-`[1]`-is-a-counter invariant has two documented exceptions: **the descriptor's byte `[1]` is a frame index**,
and the ANT+ common pages `0x50`/`0x51`/`0x52` are byte-exact ANT+ layouts with
no counter at all. Neither is in the secured page range, neither is encrypted,
and neither carries a spread tag — which is why the secured page range is
bounded away from both (section 5.5).

### 3.7 `X_PRIV` is withdrawn, and here is why it must not be re-proposed

`X_PRIV` is a third switch: `devnum_e = trunc16(HMAC(K_id, epoch))` with
`epoch = floor(t / 128 s)`, rotating the device number continuously. It is
withdrawn as a **decision**, not a deferral.

It cannot deliver the unlinkability it would claim:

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
- Descriptor INFO bit 3 would announce "I rotate" **in the clear**.
- Below about 1 Hz it cannot work at all: a clockless receiver's only epoch
  source is the descriptor, which arrives every 121 messages — 3.8 epochs at
  0.25 Hz.

And its cost is the whole of the address path: the dual-filter guard window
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
this is the default. On a dongle the host sets the device number
(`MESG_SET_CHANNEL_ID`) and the rule is the host's. On a hostless node
`radiant_node_ident_devnum()` derives it from the per-device secret `K_dev`
(range 1 to 65535); it is not stored, so it changes only when `K_dev` does.

It applies to **ANT+ compatible device types too**, which is the population with
a real anonymity set. Bike lights are the one exception
([the registry](profile-registry.md#device-numbers-the-provisioning-rule)). Note the 16-bit birthday bound: collisions become likely
around 300 devices in range, which is a constraint ANT+ already lives with.

**How a hostless node gets `K_dev`** (`docs/decisions.md#adr-0020`). On the
first boot that finds no `K_dev` record, `radiant_node_ident_boot()` draws 16
bytes from `radiant_sec_rng()` and provisions them (key before counters, each
confirmed by read-back). The key never leaves the chip, and no factory step is
needed; a factory that writes its own key through
`radiant_node_ident_provision()` still can, and a node that finds a key never
draws. The rules that keep this from re-rolling an identity by accident:

- **Absence is believed only beside an empty store.** `RADIANT_NODE_NVM_ENOENT`
  for `K_dev` is a first boot only when no other record is present. A format
  marker (`RADIANT_NODE_NVM_KEY_FMT`), written after every other record, makes
  every record mandatory from then on.
- **Any other failure writes nothing and draws nothing.** A read error, or a set
  of present records that only a lost record explains, is
  `RADIANT_NODE_IDENT_EIO`. A stored all-zero `K_dev`, which provisioning can
  never have written, is `RADIANT_NODE_IDENT_ENOKEY` and is not repaired. In
  either case a development build falls back to the Kconfig device number with
  no transforms for that boot and logs an error on every boot; a
  `CONFIG_RADIANT_PRODUCT_STRICT` build does not return from
  `radiant_product_unit_boot()` until the identity boots, so it stays off the
  air rather than transmitting on the shared number (`apps/hrm_ble/src/main.c`).
  The next boot with a working read gets the same identity back. Re-provisioning
  on a read error would orphan every paired receiver silently. The table of
  which record sets are consistent is above `records_consistent()` in
  `radiant/src/node/radiant_node_ident.c`, and
  `test_every_combination_of_present_records` checks all 32 rows.
- **The way out of either is `radiant_node_ident_wipe()`**: it deletes `K_dev`
  first, then the counters, then the marker, so a wipe cut short is still
  refused and a second wipe finishes it. The next boot is a first boot with a
  new identity (Tier 1, below).
- **A draw that would give a bad device number is redrawn.** If the derived
  number has an alternating bit run of 8 or more for any of the checked ANT+
  device types, in either pairing-bit state, the node draws again; it draws at
  most 16 times in all; on exhaustion it keeps the last draw and the boot does
  not fail. An all-zero draw is an RNG failure and is never redrawn. A key
  already provisioned is never touched, so existing nodes keep their numbers.

The alternatives were a bench-only provision-on-first-boot switch refused in
release builds, a separate one-shot provisioning image, and a factory step
writing `K_dev` through the programmer. Each needs factory tooling, and the
last makes the key start outside the chip and leaves the factory with a secret
to keep. No protocol needs `K_dev` off the device: it feeds only the Tier 0
number and the pairing scalar, both computed on the node, and a printed or QR
key is `K_root`, a different key.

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
`apps/dongle_thread/src/factory_reset.h`) clears the store and then erases the whole partition,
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

Without a tag of its own the descriptor is unauthenticated, and it carries the
epoch, W, the transform flags, and every field's offset and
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
through the forged schema. A plain node is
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
epoch only when it is coarse real time — `docs/radiant-telemetry.md` section 6). `devnum` is the on-air device number as in the nonce;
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

`.github/workflows/release.yml` builds the dongle for
`adafruit_feather_nrf52840` twice, with and without the feature, against the
same `-DANT_RADIO=core` reference the zero-cost job uses. The same step carries
the per-symbol breakdown of past growth. Earlier measurements are in the
[size history](evidence/security/size-history.md).

| What | Last measured | What stops a release |
|---|---|---|
| `X_AUTH` + `X_CONF` + the `0xF1`–`0xF4` host surface, text | 8064 B (2026-12-26) | more than 512 B over the recorded figure |
| the same, bss | 6759 B (2026-12-26) | more than 7168 B |
| X25519 and pairing, text, on top of that | 4016 B (2026-12-19) | more than 512 B over the recorded figure |
| `CONFIG_RADIANT_SEC_COMPAT`, linked text delta | 188 B (2026-11-23) | more than 288 B |
| `CONFIG_RADIANT_SEC_COMPAT`, compiled object text | 4768 B (2026-11-23) | nothing: printed only |

**The two text figures have no ceiling** (since 2026-12-26). They are recorded in
[`scripts/security_size.toml`](../scripts/security_size.toml), with the date and
commit. Every release run prints the size and its growth. Any growth is a
warning in the run's summary, which says how to record the new figure. A jump
of more than 512 B stops the release. The old ceilings were a few bytes away, so
they would have stopped a small security fix while most of the chip's flash was
free.

**The feature's bss is nearly as large as its text (6759 B against 8064 B), so
RAM is asserted too.** Most of it
is the eight per-channel contexts and the ISR-to-pump queue
(`RADIANT_SEC_MAX_CHANNELS` × `RADIANT_SEC_W_MAX` entries). Holding a window
until its own verdict exists (section 3.2's drop policy) needs a second window
buffer in every context, and that is a security property's price, not drift.

**A new figure or a moved ceiling needs a measurement and a reason.** Say in the
commit what the bytes are for. A per-symbol breakdown is what shows the growth
is the feature (a block cipher, two modes, a KDF, a windowing state machine and
a serial surface) and not bloat.

**`CONFIG_RADIANT_SEC_COMPAT` has its own budget.** Nothing in the dongle calls
the compat entry points, so the linker leaves nearly all of it out. The ceiling
is on what is linked, because that is what a user's image carries. The size of
the compiled object is printed and has no ceiling.

**The descriptor authentication frame (section 5.3) costs a standard device
nothing it can see, and a sealed node about 1 KB.** A standard device links
none of its symbols and grows by about 20 B (the frame count and the shared
encoder's split); a sealed node carries about 1 KB of text and no extra RAM,
and seals once per epoch change in under a millisecond; a keyed receiver
carries about 670 B of text. The measured rows are in the
[size history](evidence/security/size-history.md#descriptor-authentication-frame).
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
the handoff page for that reason. A *sealed* node does not: frame 1
carries the epoch only when it is coarse real time, and a keyed receiver
recovers it from the descriptor authentication frame. The command-only node has no authentication frame to recover an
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

### 7.4 Pairing happens in the clear, and a strap cannot show a fingerprint

Key establishment is section 8. Three limits belong here:

- The X25519 exchange is **unauthenticated Diffie-Hellman** during its one
  window, and the mitigation is a short-fingerprint comparison made binding by
  a **nonce commitment** (below). A deployment that cannot display or confirm
  a fingerprint should use the out-of-band path.
- **The pairing scalar never comes from a weak on-node PRNG.** A host-attached
  node takes a 32-byte scalar from its host over `0xF5`, because the only
  entropy source on nRF54L is `psa_rng`/CRACEN and reaching it drags in
  `nrf_security` on every build. A hostless node derives it (below).
- **A strap has no screen**, so over-air enrolment's fingerprint is one-sided
  and carries no commitment (below).

**The commitment.** A fingerprint computed from the shared secret and the two
public keys alone is grindable: a man in the middle sees both real public keys
before it has to send its own, so it can generate key pairs offline until the
digits A will show equal the digits B will show, about 10^6 X25519 operations,
seconds to a minute on a laptop, inside the 60 s window. `0xF5` pairing
therefore uses the shape Bluetooth LE Secure Connections numeric comparison
uses, built from AES-CMAC with no new primitive. A is the initiator, B the
responder (the hosts decide which is which); `Na`, `Nb` are 16-byte nonces
from each host's CSPRNG, carried over `0xF5` like the scalar:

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

**The bound is per attempt, not per window.** A rational MITM never reveals a
wrong Nb, which would produce the distinct `RADIANT_PAIR_COMMIT_MISMATCH`
refusal; it withholds Nb, A's window times out silently, and the user tries
again. So four rules belong to the hosts, and the node cannot enforce any of
them:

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
  A successful unassign also ends an unfinished exchange on that channel, so a
  completion that arrives after the number is reused is refused rather than
  keying the new sensor, and a fresh `ENTER` can start at once.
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
under the pairing sub-commands. No `0xF5` sub-command installs a key without
the commit/reveal, so there is no downgrade path.

**A hostless node pairs without a host** (`docs/decisions.md#adr-0009`). A
battery strap has no host, so "the host has a real CSPRNG" is not an answer
for the node the compat layer exists to build. Its scalar is not a weak
on-node PRNG either: it is a **deterministic**
`KDF(K_dev, "pair" || pair_counter)` over a persisted monotonic counter, with
the counter advanced **before** the public key is transmitted, and an optional
PSA/CRACEN entropy backend behind a `caps` bit for parts that already link
`nrf_security`. The same node's boot counter is its epoch source where it has
no clock (section 3.5), which is the other half of the same hole.

**The scalar's precedence, and why the counter moves first.** The scalar is
host-supplied (`0xF5`) if the host gave one, else drawn from the RNG when
`caps.has_rng` is set, else `KDF(K_dev, "pair" || pair_counter)`, and all three
advance `pair_counter` first (`radiant/include/radiant/radiant_node_ident.h`).
`radiant_node_ident_pair_window_open()` increments the counter and writes it
before anything is derived; if the write fails, the node does not enter the
window. `radiant_node_ident_pair_scalar()` re-reads the stored counter and
refuses unless it matches, so no scalar exists until the advanced counter is in
NVM. Closing the window does not roll the counter back: a burnt value is
cheap, a reused one is not. Advancing only after a pairing completes would
reuse the scalar on every abandoned pairing, which is the common case: that
destroys forward secrecy and makes the pairing public key a stable identifier,
an identity Tier 2 leak by the back door. The counters are never reset
independently of `K_dev`. Not solved, and stated: rollback of the whole NVM
image by someone holding the device, nodes with no NVM, and elapsed time (a
boot epoch counts boots, not time).


**A strap gives one side of the comparison and nothing on the other.** A
hostless node can pair, but it has **no screen**, and the commitment above
assumes a person reading six digits off *two* displays. The receiver can show
its six digits; there is nothing at the sensor to compare them against. That is
not a gap a cleverer protocol closes later: the number has to be displayed
somewhere a person can read it, and the device has no somewhere.

**And over-air enrolment has no commitment either.** The six-frame set of
section 11.7.1 is one key each way with no room for the nonce round trip, so
`radiant_profile_enrol.c` calls `radiant_sec_pair_peer_uncommitted()`, a
separately named function that `0xF5` cannot reach. It is unauthenticated
Diffie-Hellman, and its fingerprint (both nonces zero, the keys ordered by
value) is a function of the two public keys only, so it is **grindable** by a
MITM exactly as a fingerprint without a commitment is, on top of being
one-sided. Read it as a check that two honest ends agree, not as a MITM
defence. What a MITM wins this way is a copy of the group root (section 11.7:
the exchange delivers the existing root rather than replacing it), not the
existing receivers' place.

What remains is a set of mitigations, and they are named as mitigations:

- the window is **bounded** — `RADIANT_SEC_PAIR_TIMEOUT_DEFAULT_S`, 60 s;
- **one pairing per window**, so the window closes on the first answer rather
  than staying open for a better one;
- a **physical trigger** at the node, so the window exists because a person
  decided it should;
- optionally **reduced transmit power** for the duration, so an attacker has to
  be in the room rather than in the car park. This is the node's to set and
  `radiant/src/profiles/radiant_profile_enrol.c` does not touch the radio; it is named so its
  absence from the module is a decision.

**The recommendation stands.** The pairing section of
`radiant/include/radiant/radiant_sec.h` — the block headed "PAIRING
HAPPENS IN THE CLEAR", immediately above `radiant_sec_pair_enter()` — says
out-of-band pairing "remains the recommended path for anything that matters:
no protocol, no attack surface during pairing at all, and no dependence on the
user actually looking". `enrol = closed` is that posture as a setting, a
printed key or a QR code genuinely defeats the attack rather than mitigating
it, and **none of this is weakened by the fact that over-air enrolment
exists.** It exists because a sealed strap otherwise has no path at all, which
is a different claim.

### 7.5 What a spread MAC costs, in numbers

Both of these are properties of the construction, not of the implementation, and
both are stated as numbers.

**Detection latency and loss amplification.** With immediate delivery a
receiver can see a whole window of forged data before its tag fails. For a
continuous stream of secured packets, verification requires all W packets of
the data window and all W packets carrying its tag in the next window.

| W | Tag length | Detection latency at 4 Hz | Sent samples missing under strict delivery at 0.4% independent loss |
|---|---|---|---|
| 2 (default) | 16 bits | 0.5–0.75 s | 1.59% |
| 4 | 32 bits | 1.0–1.75 s | 3.16% |
| 8 | 64 bits | 2.0–3.75 s | 6.21% |

The latency is a range and not a single number because the tag lags one window
(section 3.2): a forgery in window *k* is detected when window *k+1* completes,
which is W packet periods after the last packet of *k* and 2W-1 after the
first: window *k+1*'s last packet is counter *kW+2W-1*. The same range is
the drop policy's added delivery latency, and the delay before a `0xF8`
window-verdict event (section 9) can follow the packets it judges.

For independent packet loss probability `p`, the table uses
`1 - (1-p)^(2W)`. Among packets **already received**, the fraction that
cannot verify is `1 - (1-p)^(2W-1)` (5.83% at W=8). The two-window condition
is the oracle in `lossy_case()` in [test_sec.c](../radiant/tests/src/test_sec.c).
These are steady-state estimates. An isolated loss can affect up to 2W sent
samples, adjacent losses can overlap, and a session's last window has no
following tag. Use the slot measurements in section 3.2 for clear pages
and scheduler denials.

**Forgery bound.** At the default W=2 the tag is **16 bits**, the same size as
the reliable-command page's inline tag on a standard frame, which
`docs/radiant-telemetry.md` section 9 calls brute-forceable. Per window, an attacker's chance of a *verified* forgery is about 2^-16.
Injection gets one attempt per window period: a failed judgement spends W
channel periods of the receiver's guess budget (section 3.2), which allows at
most one failure per W periods after one spare, on every kind of channel. A
W=2 window at 4 Hz lasts 0.5 s, so the expected time to one verified forged
data window is 2^16 x 0.5 s, roughly **9.1 hours** (about 4.5 hours at 8 Hz),
less one window for the spare. The budget is what makes this hold on a keyed
background scan, which hears every frame on the air: without it a scan would
judge a reopened or chained window as often as an injector sent one, about
131,000 frames per expected forgery at W=2. At W=4 the chance is 2^-32, and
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
before the receiver's boot (section 3.1), and it is not clamped to boot:
clamped, a receiver whose uptime was shorter than the epoch's age would accept
recordings about that difference old and refuse the current windows.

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
number (a `try_devnum` trial). A `0xF1` does not clear it. An identical `0xF1`, such as a host's retry of one
it never saw answered, changes nothing at all: the windows in flight, the floor
and the sender's tag in progress are kept. Clearing the floor there would let a
window verified just before the retry be replayed inside the slack and verify,
and under the drop policy be delivered, a second time, and on a master the
window in progress would go out without its tag. A `0xF1` that changes the switches, W or the page range still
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

**Tier II has its own loss model.** A nominal group has `N-1` covered
messages and one dedicated tag page. Losing any of the N pages can cost
verification of the whole group. The table estimates this as `1 - (1-p)^N`
at independent loss `p`, ignoring delayed tags around common pages and
resynchronisation after a lost tag (section 11.4). Legacy receivers can
still use each clear reading they receive.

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

That is about two orders of magnitude more than an *optimised* X25519 (about
4 ms on a Cortex-M4), on purpose: the implementation uses 16-bit limbs and
schoolbook multiplication, chosen because it can be read and checked in an
afternoon, in a file whose whole purpose is to be displaceable by a hardware
PKA the day the cost matters.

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
reuses `x2, z2, x3, z3` as they die instead of keeping ten temporaries. As
locals they would make a 2,248 B frame, which overruns the dongle's 2,048 B
serial bridge thread by about 800 B, invisibly: a 4 KB ztest stack hides it,
and on nRF52840 a frame that size steps over the 32 B MPU guard rather than
tripping it. The curve's frame is 72 B and the deepest pairing chain is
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
`fe_cswap()`, called once per bit. Written as a masked XOR alone it is not
constant time on the production compiler: every caller passes 0 or 1, GCC 14.3
(Zephyr SDK 1.0.1) carries that range into the function, and at `-Os` and
`-O2`, for Cortex-M4 and M33, it turns the mask back into `cmp ip,#0 / beq`
inside the limb loop, a branch on the scalar. (GCC 12.2, SDK 0.17.0, does not.)
C semantics do not promise constant time, so they cannot hold the claim.

What holds the swap is two things together. First, a value barrier: the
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
early on small operands. No released image enables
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
are reachable from a host. This answers the fourth problem in section 2
directly: ANT+ encryption fails in practice not because it is weak but because
no application can call it.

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
  keyed receiver keeps its key on purpose.
- **The channel period must be set before the epoch.** The period is what turns
  `us_into_epoch` into a slot index. A host-supplied period that disagreed
  with the channel's would desynchronise the counter in a way that looks exactly
  like clock drift, so `0xF3` does not carry one either. `0xF3` is refused
  until the host has sent `0x43` on the channel's current assignment, before or
  after the key: the period always has a value (the assign default), so only the
  `0x43` says the host chose it. Once an epoch is set, a `0x43` that changes the
  period is refused too, since the slot counter keeps the rate `0xF3` read; the
  same period again is accepted. A `0xF2` with a different root (which ends the
  epoch) or an unassign lifts it.
- **A master's transfer must finish before its key or policy changes.** `0xF2`,
  and a `0xF1` that changes the switches, W or the page range, are refused on a
  master with host acknowledged data or a burst in flight, or one answering a
  slave's burst. That data was accepted under the old policy and would go out
  under the new one's name. Nothing is changed, and the host retries once the
  transfer completes. An identical `0xF1`, and any `0xF1` or `0xF2` to a slave,
  is not refused (section 3.2, "Non-broadcast traffic").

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

### Why not `0xE0`-`0xE4`

**sdk-ant defines `MESG_EXT_ID_0` … `MESG_EXT_ID_4` as exactly `0xE0`-`0xE4`**,
an extended-message-id block selected by `MSG_EXT_ID_MASK` (`0xE0`) and
reserved for ANT response and request messages that carry extended message
IDs. That range collides with the protocol this project claims compatibility
with, and nobody should propose it again. In the region above `0xC8` sdk-ant
uses that block and `MESG_DEBUG_ID` at `0xF0`, and nothing in `0xF1`-`0xFA`;
hence this allocation, one clear of `0xF0`.

**An ID reservation is a claim about the protocol, so only witnesses that speak
for the protocol count.** The bridge's dispatch, the IDs `tools/` defines and
the capabilities reply are accurate readings of three partial witnesses, and
none of them is ANT: the in-repo checks are necessary and never sufficient.
The [spec history](evidence/security/spec-history.md#9-host-side-the-message-ids)
records the first allocation and the argument that produced it.

Two further properties of the allocation:

- `0xF1`-`0xF5` is not confusable with the SYNC byte `0xA4` or its
  bidirectional variant `0xA5` by a resynchronising parser.
- These are requestable: `MESG_REQUEST_ID` (`0x4D`) takes a message ID as its
  argument, so `0xF4` is readable with no new mechanism. `0xF2` is not: a
  request for it answers `RADIANT_WIRE_INVALID_MESSAGE`, because keys are write-only.
  `0xF3` is write-only too and a request for it gets the same answer. The
  epoch, the expected slot index and the armed state it set read back through
  `0xF4`; the exact phase and the real-time flag are not retained after the
  firmware validates them, so a readback would need new state for no known
  consumer.

**Lib config `0xE0` is a different namespace.** The
`RADIANT_WIRE_LIB_CONFIG_ALL_EXT_FIELDS` setting — channel ID + RSSI + RX timestamp — is
a payload byte of message `0x6E`, not a message ID. The RadiANT message IDs do
not share a byte with it, but the reason they could never conflict is that the
two namespaces are unrelated, not that the numbers differ.
---

## 10. What is deliberately not being built

- **`X_PRIV` / continuous epoch rotation — rejected, not deferred.** Section 3.7
  records the reasons so it is not re-proposed: the anonymity set is empty by
  construction, five separate leaks survive it, it cannot work below about 1 Hz,
  and its entire cost sits in the mid-session rotation that delivers least.
- **Resolvable identity for *standard* device types.** A keyed RadiANT receiver
  can re-acquire across a Tier 2 re-roll; a Garmin head unit cannot, and nothing
  in an 8-byte ANT+ frame will change that. Tier 2 stays RadiANT-only and off.
- **Descriptor encryption** (section 5.2). `0xF1` bit 3 is refused: the
  descriptor has no counter, so it has no nonce. The descriptor authentication
  frame (section 5.3) is implemented.
- **A hardware AES or CMAC backend.** v1 runs software AES on every board. The
  seam is built for hardware (`CONFIG_RADIANT_SEC_BACKEND_MODES` exercises it
  in tests), and the entropy (`CONFIG_RADIANT_SEC_RNG_PSA`,
  `CONFIG_RADIANT_SEC_RNG_ENTROPY`) and provenance signing
  (`CONFIG_RADIANT_SEC_PROVENANCE_PSA`) seams already reach PSA. Expected order
  when cipher backends come: the nRF52840 ECB peripheral (block level,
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
- **Compat mode on fitness equipment `0x11`.** A compatibility target, not
  implemented: the compat layer runs on heart rate and Bicycle Power only.
- **A screen-free pairing fingerprint that solves MITM.** Section 7.4's
  mitigations bound the window; they do not close it, and nothing here may be
  described as closing it.
- **A printed key or QR code at manufacture.** It defeats MITM rather than
  mitigating it, and it is the recommendation for a product with a
  manufacturing step (section 7.4); no image or tool here produces one.
