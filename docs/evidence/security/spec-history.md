# Security specification, sections 1 to 10: how the text got here

Checked by: nothing — treat as narrative. This is a record of how
[`../../radiant-security.md`](../../radiant-security.md) changed. When the
reference was rewritten to state current behaviour only, every passage about an
earlier draft, a review finding or the fix it led to moved here verbatim, under
the section it came from. The reference states the rules; this file keeps why
they changed, so they are not argued again. Review identifiers (for example
"security review 2026-11-13, item 4") match the commit messages and the
comments in `.github/workflows/release.yml`. Section and line references inside
the passages are to the document as it stood then.

## 3 Two independently selectable switches

The first draft priced AES at "about 7 us from the nRF ECB peripheral". That
figure holds on one SoC family and is not a design input:

## 3.1 `X_CONF` — confidentiality

…— and never on anything else. Until 2026-11-07 it advanced once per *secured
transmission*, and fell 5 to 12 counts behind the receiver's clock every
121-message cycle of a 0x60 node, more for every denied slot. The receiver may
re-anchor only on verified windows, at most `period / 16` each, which is slower
than that gap grew, so within 8 to 45 minutes every window failed (TODO item 7;
`radiant/tests/src/test_sec.c`, the slot-index tests).

Until 2026-11-17 it was clamped to zero in three places: at `0xF3`, at the
re-anchor below, and in the master's slot latch (review 2026-11-17 item 3). A
receiver 10 s after boot, given an epoch 1000 s old, then counted from its own
boot: no genuine window ever verified, recordings about 1000 s old did, and
because a verified window could not move the anchor below zero either, it
never healed. A master given such an epoch counted its slots from boot too.

…input must not move state that judges later input. Until 2026-11-06 the
receiver re-anchored on every packet that passed the replay check, one or two
windows before that packet's verdict existed, and the check lets through
anything up to 128 periods behind. A keyless injector claiming `expected − 127`
dragged the clock back 127 periods per forged packet, and three of them were
enough for recorded genuine windows to deliver as VERIFIED again. Claiming
`expected + 127` instead walked the clock into a counter wrap, and the epoch
advance that follows is monotone: the receiver never heard its real sender
again.

…alignment hole, so the context does not grow, and the per-packet re-anchor is
gone, so the receive path does less work per packet than it did.

## 3.2 `X_AUTH` — authenticity, via a spread MAC

**Aligning each clear run to whole windows is deferred, deliberately.** It would
recover most of the cost above, but it changes the 121-message cadence copied
from certified sensors (a secured channel would need a cycle that is a multiple
of W), spends up to W−1 padding slots per cycle, couples the page scheduler to
this module's slot index, breaks for the cycle whenever an MPSL-denied slot
shifts a page already written, and cannot be enforced for a host-driven master
at all. TODO item 7a carries it.

This replaces an earlier promise that every secured delivery would carry its
own verdict flag, which the implementation never did: the verdict was recorded
and counted, and a forged secured page reached the host as an ordinary
`BROADCAST_DATA` (security review 2026-11-13, item 3).

…window can be reopened and judged again. Unchecked, an injector offered a
  new guess at a window's tag with every window it sent: a chain of 2-frame
  windows, each a 16-bit guess at the one before, cost about 2^16 x 2 =
  131,000 frames, minutes at air rate, against the 9.1 hours of section 7.5
  (security review 2026-11-22). So every keyed channel, scan or tracked,…

## 3.3 The pinned block layouts

…block ever coinciding.** The first draft omitted it, and the omission is the
  kind that produces a scheme which passes every test and leaks the tag key.

## 3.4 The key hierarchy

The first draft named `K_id`, `K_master` and `K_cmd` plus two derived keys, with
no stated hierarchy, and no sentence anywhere saying how many bytes a pairing
transfers. Pinned:

## 3.5 The epoch, the reboot rule, and the counter wrap

**A policy change takes effect before `0xF1` answers** (review 2026-11-17,
item 2). A master builds its next slot up to a period ahead, and that slot's
bytes are also what it acknowledges with. Until this fix a `0xF1` that switched
`X_CONF` on, added it to `X_AUTH` or widened the page range left the slot
already built in place, so the old policy's bytes (often the host's plaintext)
went on the air after the host had been told the change was made, and an
acknowledgement in between carried them too. Now a `0xF1` that changes the…

**A receiver drops what it heard under the old policy or epoch** (review
2026-11-21). The radio interrupt queues each secured page for the pump with
only its channel and timestamp. A `0xF1` that changes the policy, and every
accepted `0xF3`, now empties that channel's queue along with its windows,
under the queue's own lock. Before the fix the pump read a page heard under
the old epoch with the new key, and under `X_CONF` alone it reached the host
as a bogus measurement. An identical `0xF1` and a refused `0xF3` keep the
queue.

**`0xF3` refuses a phase it cannot represent** (review 2026-11-17 item 3): more
than…

The refusal comes before anything is
written, and is `RADIANT_WIRE_INVALID_PARAMETER_PROVIDED`. Until then such a phase was
accepted and clamped. An accepted phase's…

## 3.6 What the counter is

Two definitions of "the counter" were in circulation — a packet index within the
epoch, and a free-running loss detector — and they are not compatible. Pinned:

And the byte-`[1]`-is-a-counter invariant has two documented exceptions, which
the first draft did not admit:

## 5.3 The descriptor authentication frame

The descriptor is unauthenticated in every configuration of the first draft, and
it carries the epoch,…

…`docs/radiant-telemetry.md` section 6,
TODO item 4).

## 7.1 No unlinkability against a persistent local observer

A *sealed* node no longer does this: frame 1
carries the epoch only when it is coarse real time, and a keyed receiver
recovers it from the descriptor authentication frame (TODO item 4, decided
2026-11-07).

## 7.4 Pairing in the clear (the amendment stack)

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
`docs/decisions.md#adr-0009`.** A battery strap has no host,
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

## 7.5 What a spread MAC costs

Both of these are properties of the construction, not of the implementation, and
both are stated as numbers because the first draft stated neither.

…first. (An earlier version of this table said W+1 to 2W, one period too many at
both ends; window *k+1*'s last packet is counter *kW+2W-1*.) The same range is…

…less one window for the spare. An earlier version said 2.3 hours, which
counted one attempt per packet at 8 Hz. And until the budget existed the 9.1
hours held only where the receiver heard one frame per slot: a keyed
background scan hears every frame on the air and judged a reopened or chained
window as often as an injector sent one, about 131,000 frames per expected
forgery at W=2 (security review 2026-11-22). At W=4…

## 7.6 A joining receiver's freshness

…before the receiver's boot (section 3.1). Until 2026-11-17 the anchor was
clamped to boot there, so a receiver whose uptime was shorter than the epoch's
age accepted recordings about that difference old, and refused the current
windows.

A `0xF1` does not clear it (review 2026-11-17,
item 4). An identical `0xF1`, such as a host's retry of one it never saw
answered, changes nothing at all: the windows in flight, the floor and the
sender's tag in progress are kept. Until this fix it cleared the floor, so a window verified just before the
retry could be replayed inside the slack and verify, and under the drop policy
be delivered, a second time; and on a master the window in progress went out
without its tag.

## 8 Key establishment (X25519)

This paragraph previously said "roughly 4 ms on a Cortex-M4", which was wrong by
about two orders of magnitude and is worth leaving a note about rather than
quietly fixing. 4 ms is what an *optimised* X25519 costs. What is implemented
here is deliberately not that: 16-bit limbs and schoolbook multiplication,
chosen because it can be read and checked in an afternoon, in a file whose whole
purpose is to be displaceable by a hardware PKA the day the cost matters. The
number was a plausible figure for the algorithm rather than a measurement of the
code, which is exactly the kind of claim that survives review because it sounds
right.

…reuses `x2, z2, x3, z3` as they die instead of keeping ten temporaries. Until the
2026-11-17 security review (item 1) they were all locals: a 2,248 B frame, run
by 0xF5 on the dongle's 2,048 B serial bridge thread, which overran it by about
800 B. Every test passed, because every test ran on a 4 KB ztest stack, and on
nRF52840 a frame that size steps over the 32 B MPU guard rather than tripping
it. The curve's frame is now 72 B…

…`fe_cswap()`, called once per bit. Until the 2026-11-20 security review (item 1)
this file claimed it was constant time because it was written as a masked XOR.
That claim was false on the production compiler: every caller passes 0 or 1,
GCC 14.3 (Zephyr SDK 1.0.1) carries that range into the function, and at `-Os`
and `-O2`, for Cortex-M4 and M33, it turned the mask back into
`cmp ip,#0 / beq` inside the limb loop, a branch on the scalar. GCC 12.2
(SDK 0.17.0) happened not to, which is why no earlier check caught it. C
semantics do not promise constant time, so they cannot hold the claim.

What holds the swap now is two things together.

…early on small operands. Exposure while it was false was small: no released image enables
`CONFIG_RADIANT_SEC_PAIRING_X25519`, and each scalar is used for one exchange.

## 9 Host side: the message IDs

A `0xF2` with a different root (which ends the
  epoch) or an unassign lifts it. Until review 2026-11-22 neither half was
  enforced: an unset period bound the default, and a later `0x43` left the
  counter running at the old rate.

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

## Review and decision tags removed from the reference

Each row is a rule the reference still states, with the review item or
decision that introduced it. The tag was dropped from the reference text.

| Section | Rule | Source |
|---|---|---|
| §3.2 | A frame a search or scan held is released with its own sender ID and RSSI | security review 2026-11-14, item 1 |
| §3.2 | A held frame is matched to its sender by its 64-bit receive time | review 2026-12-04 |
| §3.2 | A secured slave's acknowledged data and bursts are not restricted | security review 2026-11-13, item 11 |
| §3.2 | A key installed by pairing is outside the in-flight-transfer refusal | review 2026-11-14, item 4 |
| §3.2 | A master refuses a policy-changing `0xF1` while a transfer is in flight | review 2026-11-17, item 2 |
| §3.5 | The new root is imported before the old one is destroyed | review 2026-11-22 |
| §3.5 | A compat rekey drops the receive verdict and the Tier I / Tier II freshness state | review 2026-11-17, item 5 |
| §3.5 | A policy change is unconditional: no option lets the old policy's frame through | owner decision 2026-11-17 |
| §3.5 | A rekey takes back the old key's staged slot before `0xF2` answers | review 2026-11-20, item C |
| §3.5 | The host is the authority for the roots it installs | owner 2026-11-16 |
| §3.5 | No cross-power-cycle record of roots and epochs is kept | review 2026-11-22 |
| §3.5 | A store that loses `N` is refused, not migrated | security review 2026-11-22 |
| §3.5 | A node arm is refused while another channel runs under the same root and number | review 2026-11-14, item 2 |
| §5.3 | A receiver holding the key refuses a descriptor set without X_CONF or X_AUTH | security review 2026-11-22 |
| §9 | A keyed master refuses a `0x51` that changes its device number | review 2026-11-22 |
| §9 | A master's transfer must finish before its key or policy changes | review 2026-11-14, item 4; review 2026-11-17, item 2 |
