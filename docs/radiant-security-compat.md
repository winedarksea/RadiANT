# RadiANT compat security: RadiANT on an ANT+ device type

Checked by: `scripts/check_profile_registry.py` — it asserts that this section's
pins are still stated here (the compat domain byte and its subtypes, the two tag
lengths, the legal `N` and `K` sets, the derived-locator formula, the policy
default and precedence, the two-page allocation, the epoch-recovery paths and
the switch rules), and it checks the shape of any compat page rows and the
`0x79` exclusion in `docs/profile-registry.md`.

This file is section 11 of the RadiANT security specification. Sections 1 to
10, which secure RadiANT device type `0x60` and define the primitives this
section reuses, are in [radiant-security.md](radiant-security.md); section 12,
device provenance, is in [radiant-provenance-spec.md](radiant-provenance-spec.md).
Section numbers are shared by the three files, so "section 3.3" or "section 4"
below means that section of radiant-security.md.

---

## 11. Compat mode: RadiANT on an ANT+ device type

**Decided in `docs/decisions.md#adr-0008`;
this section is the spec that ADR records.** Sections 1 to 10 of
[radiant-security.md](radiant-security.md) secure RadiANT device type `0x60`.
This section covers the other half: a node that is a
byte-exact ANT+ heart-rate strap or power meter to every legacy receiver in the
room, and a verifiable — and on demand, private — RadiANT sensor to a receiver
holding its key. It is enabled by `CONFIG_RADIANT_SEC_COMPAT` (default n,
depends on `CONFIG_RADIANT_SEC`) and it is permitted on ANT+ device types by
`docs/radiant-telemetry.md` section 2 clause 2 as amended.

**The threat model.** The user sets up at home, where nobody hostile is
listening, and needs the result to hold everywhere else. That trusted setup
moment is the foundation: nothing here needs a PKI, a CA or a server, and it is
why `closed` and `physical` enrolment are the recommended paths (section
11.7). Later, two things are defended against. The **accidental** case, a
stranger's sensor on an overlapping device number feeding a false value into a
ride, is solved outright by attestation Tier I in the default configuration
(section 11.4). The **deliberate** case, someone in a gym or a race paddock
reading a rider's data from the air, is solved only where the user controls the
receiver (sections 11.5 and 11.9).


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
costs.** Fusing them makes attestation expensive enough to argue
about. Section 11.4 separates them.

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
  counter (`docs/decisions.md#adr-0009`), and a slowly
  incrementing 32-bit number broadcast every 30 s is a device fingerprint that
  survives every other privacy measure here — sitting directly beside a
  key-group hint that is epoch-derived precisely to avoid that class of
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

  Only a verified page moves the phase. The epoch and the key move on a
  verified page, or when the receiver's own clock passes a counter wrap. A page
  with a higher counter that pulls the phase earlier is trusted in full, because
  a keyless attacker cannot produce a counter the sensor has not reached yet. A
  page that would pull it later moves it by at most `SLEW` per interval, which
  is how crystal drift is tracked. A wrap advances the epoch on both sides,
  exactly as section 3.5 requires. A new `T` clears the lock.
- **40 bits of tag, not 48**, because the counter needs two bytes in-page when
  no window index is implied. 2^-40 per attempt (2^-39 before the first
  lock, where a page can be checked under two counters) against a mechanism
  rate-limited to one attempt per `T` by construction is not the weak link.

#### Tier II — data attestation. Default off.

A window CMAC over `N-1` messages, for a deployment that genuinely fears injected values rather than colliding sensors:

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
  clock.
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

**Status: library only.** Layer C (the state machine below, the command path
of §11.6 and its replay floor) is implemented in
`radiant/src/profiles/radiant_profile_private.c` and tested by
`radiant/tests/src/test_profile_private.c`, and no shipped image runs it:
nothing outside the tests calls `radiant_profile_private_attach()` or
`radiant_profile_private_on_command()`, and `apps/hrm_ble` never attaches a
compat client (`radiant_profile_hr_set_compat()` is never called). This section
and §11.6 describe the library's behaviour.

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

Six rules, each load-bearing:

- **Clear, but self-authenticating — it carries its own tag.** Tier I covers no
  payload and Tier II is off by default, so the announcement cannot lean on
  either: frame B tags frame A's full 8 transmitted bytes. It is verifiable on
  receipt, needs no window to close, and survives loss of every other packet.
  **A receiver acts on a SWITCH frame only after its tag verifies**; an
  unverified one is logged, counted and ignored, and the cost of ignoring it is
  the re-acquisition path, which is already built.
- **A replay in a later interval fails the tag; inside the interval a receiver
  refuses a move it has already followed.** The tag binds Tier I's counter, so a
  recorded pair goes on verifying until its interval ends, up to an hour. A
  receiver that has retuned therefore ignores another announcement of the same
  destination for the rest of that interval. One still counting down takes a
  further copy only if its count is lower than the last copy's and it puts the
  retune off by less than eight messages, because the node's own copies always
  count down and rounding moves the switch by at most seven. The cost: a second
  genuine switch to the same place in one interval looks the same as a replay,
  so receivers find the node by re-acquisition instead. Not covered: a receiver
  that never heard the first announcement can still be moved by a replay, and
  comes back by re-acquisition too.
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
  than N independent dropouts. Each new frame A may move the switch by a few
  messages, so the node sends none in the last eight, where its frame B would
  come too late.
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
  library; see the status note in §11.5). The tag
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

**The Kconfig symbols**, in `radiant/src/profiles/Kconfig` beside the `enrol` choice:
`RADIANT_PRIVATE_POLICY_NEVER` / `_PHYSICAL` / `_COMMAND` / `_ALWAYS`,
`RADIANT_PRIVATE_ANNOUNCE_BROADCAST` / `_SILENT`, `RADIANT_ATTEST_ID`,
`RADIANT_PRIVATE_COUNTDOWN` (K) and `RADIANT_PRIVATE_MAX_S`. The dependency
above is expressed there as `depends on`, so the refused combinations cannot be
selected, and again as a `BUILD_ASSERT` in `radiant/src/profiles/radiant_profile_private.c`, so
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
  room for the nonce commit/reveal that `0xF5` pairing now carries (section 7.4), so enrolment goes through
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
  anything that matters. Section 7.4 is the long form and is not restated here, so
  that there is one copy of it.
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
  at the price of locking out every receiver already enrolled. The additive
  design is accepted with this trade-off, by owner decision. A node whose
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

#### The collision is real on heart rate, and the receiver rule that answers it

**`0x71` and `0x72` collide on `0x78`.** A Garmin HRM-Pro (device type `0x78`,
transmission type `0xD1`) sends heart-rate pages `0x71` and `0x72` of its own,
in bursts, toggle bit included (heard on air 2026-12-11, receive-only:
`72 01 49 20 fb 96 0f 52` and its toggled copy `0xF2`, and `71 01 00 ff ..`;
bytes `[4..7]` are the heart-rate shared tail, and what bytes `[1..3]` mean is
not established). It sent no `0x70`. Every RadiANT receiver tracking that strap
hears them, and to the compat layer they are attestation pages whose tags fail.
The allocation stays where it is: the HR namespace is 7 bits and the compat
numbers must be the same on every compat profile, so moving them only moves the
collision to whichever vendor uses the new numbers.

**The rule: a failed attestation page is a forgery only from a sender that has
claimed compat.** A sender claims compat on a channel by either

- a beacon frame 0 (page `0x70`, frame index 0, version 1, reserved bits clear)
  whose key-group hint is the one the receiver's key gives at its held base
  epoch, which another vendor's page matches with probability 2^-24; or
- an attestation page that verifies.

Every attestation page is still tried, so a genuine `advertise = off` sensor
verifies and thereby claims. But a page that fails **before** the claim is
counted in `foreign` (`struct radiant_sec_compat_stats`), returns
`RADIANT_SEC_EFOREIGN`, and reports nothing: no verdict through
`radiant_sec_compat_verdict()`, no `tier1_unverified`/`tier2_unverified`, last
verdict unchanged. A page that fails **after** it is a forgery, exactly as
before. The claim says what the sender is, not which epoch it is in, so an
epoch change keeps it and only a new root (`set_key`) or releasing the channel
clears it. `radiant_profile_compat_rx()` is the page layer's half: it maps byte
`[0]` to the subtype (with the toggle bit off on `0x78` only, since `0xF1` on
`0x0B` is a manufacturer page) and hands a well-formed beacon frame 0's hint to
`radiant_sec_compat_rx_claim()`. `tools/ant_verify.py` applies the same rule.

What this costs, and why it costs nothing that matters: a forger who sends bad
attestation pages to a receiver that has heard neither a beacon nor a verified
page is counted as foreign rather than as a forger. The stream verdict is
untouched by the rule — a pinned stream that nothing has verified is
`UNVERIFIED` either way — so the forger gains nothing but anonymity in a
counter. A forger who replays the sensor's beacon first has claimed compat on
its behalf and is counted. A receiver holding the **wrong key** for a genuine
sensor also sees foreign pages, not failures: its hint does not match, which is
the honest reading (nothing on air proves that sender is compat under this key).

**Heart-rate decoding is not this layer's business.** The bridge's heart-rate
decoder reads bytes `[4..7]` of every `0x78` page, so the HRM-Pro's `0x71` and
`0x72` decode as the heart-rate pages they are. The converse is open: a
genuine RadiANT Tier I or Tier II page has tag bytes at `[4..7]`, and
`radiant_hr_adapter_decode()` reads them as heart rate today on any channel
that tracks a compat strap (`apps/dongle_thread/src/rx_tap.c` has no compat
filter). Skipping `0x71`/`0x72` there would be safe for the HRM-Pro too (every
page repeats the tail), but it is not done here.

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
