# Mixed-brand strength training review

Recommendations for the [first draft](radiant-strength.md), 2026-12-14.
These are proposed decisions and acceptance tests. The airtime figures are
message counts under the draft's assumptions. No hardware results are implied.

## What two receivers should agree on

A watch joins midway through a set over RadiANT. A phone connects over BLE
after the set ends. The dongle hears both. All three should agree on which
attempts counted, which set they belong to, the load they describe and what
is missing. After recovery the dongle should export the set once.

Keep kind 6, one provisional type `0x66`, the common service, FIT exercise
codes and 1/16 kg. Keep resistance control out of v1. Start at 8 Hz for
testing. Freeze the following contracts before freezing page numbers.

## 1. Make every attempt recoverable by identity (§§2, 4.2, 4.6, 6)

Suppose A ends with attempt 255 and B starts with attempt 0. A delayed
page 3 for 255 arrives while page 1 shows B. No rep page identifies A.
Even perfect set totals cannot reconstruct the boundary when an attempt
was uncounted. After another 256 attempts the same page key recurs.

- Give each component a stable identity that a paired bridge can resolve
  across radios. Within it, use the common boot session ID and separate
  monotonically increasing set and attempt IDs. Keep the boot session
  separate from the athlete's workout. Never merge two independent sensors
  by exercise, timestamps or matching counters alone.
- Allocate a set ID at start and an attempt ID on each finalized attempt,
  including failed and uncounted ones. Represent “none yet” explicitly.
  Each attempt names its parent set. Each closed set gives its first
  attempt ID, total attempts and counted reps. Define the empty case.
  Count exactly those attempts with the not-counted bit clear. Specify
  whether failure requires that bit. Keep partial and assisted independent.
- Use full IDs for storage, BLE, history requests and bridge output. If
  retaining short radio counters, publish a periodic full-ID anchor and
  an explicit set-to-attempt range. Bound how long a fragment may be joined.
  Give history replies their own full-ID context, distinguishable from
  live traffic by passive listeners. A new anchor alone cannot disambiguate
  simultaneous live and replay fragments sharing a low byte.
- On an ambiguous gap, discard unresolved joins and request the range.
  On reboot, clear pending joins. Report expired records and incomplete
  groups explicitly. Preserve the original IDs on replay. A duplicate
  fills missing fields and never increments the total. Conflicting copies
  should produce a diagnostic. Page 8 owns the final counted total.

Specify page 70 and RACP together. Name the record type, ID range, supported
operators, completion status and behavior if retention advances mid-read.
Define a finite retention limit in attempts as well as sets. A saturated
252 count cannot delimit a history transfer. Keep public live reception
simple. For shared gym equipment, scope replay to the current workout and
clear public access on handoff. The previous user's set can otherwise be
retrieved by someone who arrived after they left.

## 2. Budget for continuous use (§§4.1, 4.6)

With pages 2–6 enabled, two copies cost ten transmissions per attempt.

| Time per attempt | Slots at 8 Hz | Slots after ten transmissions |
|---|---:|---:|
| 1 s | 8 | −2 |
| 1.5 s | 12 | 2 |
| 2 s | 16 | 6 |

The 16-message deadline permits a burst but cannot fix a sustained
shortfall. At 1.5 seconds, reserving half the slots for page 1 leaves
six slots for everything else. A full set close adds eight transmissions.

Guarantee a bounded gap for page 1 and a first copy of the attempt identity,
flags and MCV when supported. Reserve capacity for discovery, closing sets
and responses. Send extra metrics and repeats in remaining slots. Drop stale
live samples first. Recover omitted detail from history. Publish the fastest
supported cadence, maximum delay and queue overflow behavior for each
guarantee. Include the cost of the identity scheme in the schedule.

## 3. Write a binding that works at small BLE MTUs (§6)

Pages 2–6 contain 29 meaningful bytes after removing page numbers, repeated
IDs and the reserved byte. Adding one sequence byte and flags already
exceeds the 20-byte value budget at ATT MTU 23. The
[Bluetooth ATT specification, §3.4.7.1](https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/Core-61/out/en/host/attribute-protocol--att-.html)
limits a notification value to ATT_MTU minus three bytes.

Apply the [dual-radio guideline, §3](radiant-dual-radio.md) More Data
rule. Publish byte offsets, presence masks, field order, fragment identity,
index, final flag, stored flag, timeout and retry behavior. Give extensions
a length so old decoders can skip them. Send a current snapshot on subscribe.
Provide vectors at MTU 23 and at an MTU large enough for a complete record.
Keep BLE-only curves outside the common summary parity test.

## 4. Define what the numbers mean (§§3, 4.2–4.5, 8.2)

- **Load.** Two handles at 20 kg each can produce a log of 20 or 40 kg.
  Declare total versus per side, the measurement point, and whether the
  number is entered mass, selected stack mass, commanded equivalent or
  measured resistance. Define balance by quantity and interval. Preserve
  asymmetric loads explicitly. Never infer equal sides from missing data.
  For a drop set, retain per-attempt loads and mark the set load variable.
  Export a single weight only under a documented conversion policy.
- **Velocity.** Specify the eligible attempts, missing-value behavior,
  tie-break, rounding and zero denominator for page 11 and velocity loss.
  Proposed default: counted attempts with valid MCV, earliest fastest
  on ties, last eligible for the numerator, round once to nearest percent
  with halves up. If the reference is zero, report unavailable. Declare
  the reference rule with the record or a stable configuration revision.
  Keep angular speed separate when linear travel cannot be determined.
- **Measurement method.** Declare movement axis, start threshold, pause
  criterion and partial-ROM threshold alongside method and mount. Report
  whether power uses measured force or a model based on entered mass.
  Bit 19 alone cannot tell a coaching app whether two results are comparable.
- **Time.** For automatic sets, use first movement through last attempt
  end. Timeout confirms closure and belongs to rest. Define manual start
  and end boundaries, command precedence and the effect of a mid-rep edit.
  Carry start time in session ticks, tick scale, wrap rules and an anchor
  from ticks to receiver time with known uncertainty. Mark unanchored
  history explicitly. Never date a stored set by its reception time.
- **Export.** Replace the lossless claim in §3.1 with a mapping that marks
  exact, derived and omitted fields. Android's
  [ExerciseSegment](https://developer.android.com/reference/kotlin/androidx/health/connect/client/records/ExerciseSegment)
  requires start and end instants and permits multiple segments per set.
  Define zero-based exercise-local indices separately from file ordering.
  Expand rest-before into a separate rest record when required, using the
  active set start as the end of rest. Leave unknown rest unfilled.
  Preserve original exercise codes when the destination has a coarser type.

## 5. Give implementers one conformance table (§§1.3, 4, 5, 7)

Resolve mandatory configuration in §1.3 and the page map versus optional
configuration for classes 1 and 4 in §5. Include class 6. Define a passive
reporting baseline with automatic or local set boundaries, then advertise
individual supported commands. Separate the capability to accept load from
whether a load is currently known. Specify how a ROM-only device sends
page 2 and when bit 16 requires page 11. Give each optional group a presence
rule so a receiver can distinguish unsupported, legitimately absent and lost.

Rename configuration Set Load to **Record External Load**. Give it a
distinct opcode and explicit effective attempt. Reserve separate opcodes
for any future physical resistance command. A v1 logging client must never
change physical resistance, including on a later machine.
In the v2 sketch, remove inhibit from the mode list in §7.3 so the
independent lock in §7.4 has a single meaning across mode changes.

## Release test

Have two independent implementations consume the same published byte
fixtures. Compare their normalized records and missing-field states.

| Fixture | Required observation |
|---|---|
| A has attempts 254 and 255, with 255 uncounted. B begins at 256. Replay A during B. | A has two attempts and one counted rep. B has one. Late details attach to A. |
| Lose page 3, duplicate page 8, join mid-set, then recover over BLE. | One set, initially incomplete, then complete. No duplicate rep or set. |
| Reboot with a partial record, reuse sequence zero, then request expired history. | No cross-session join. Explicit unavailable result. |
| Counted MCVs 500, 600 and 450 mm/s, with an intervening uncounted 800. | Fastest 600, mean rounded to 517 mm/s, loss 25% using fastest or 10% using first. |
| Split a full rep at MTU 23, lose a middle fragment, then replay. | No fabricated fields. Recovered summary matches the large-MTU and RadiANT decodes. |
| Run 60 one-second attempts with all metrics, set transitions, discovery and a history reader. | Measure page 1 gaps, summary latency, queue depth and recovery completeness against published bounds. |

The first prototype should demonstrate the first two rows end to end with
a passive sensor, a watch-style receiver and a bridge. That exercises the
highest-risk interoperability decisions before adding more measurements.
