# Mixed-brand shifting review

Recommendations for the [first draft](radiant-shifting.md), 2026-12-14.
These are proposed decisions and test cases. No hardware results are implied.

## What a rider should be able to count on

Pair a compatible control to an installed, calibrated gear changer using
buttons alone. Tap once for one step in the assigned direction. Tap twice
quickly for two steps if there is room. Swap a 12-speed rear for a configured
11-speed rear and pair again. The rider uses the same controls and the lever
needs no new gear table.

Keep the split in §§3.1–3.4. The lever reports intent, the changer owns
indexing and protection, and gear zero is easiest. Keep stock ANT+ Shifting
for observers. Existing proprietary levers would need a compatible
implementation or adapter. Radio compatibility cannot establish mechanical
fit or calibrate the drivetrain.

## 1. Make pairing produce a usable assignment

Sections 3.4–3.6, 4, 5.6 and 11 leave several ways for two conforming
products to pair without delivering the desired shift.

- Select **one mandatory lever link** after Phase 0B, including discovery,
  wake, pairing, input delivery and results. Require it at both ends.
  Identical commands on disjoint radios cannot provide interoperability.
- Require every shifting lever to expose at least one assignable shift
  control. Give each control a stable local ID and a suggested function.
  Store the assignment by (paired slot, control ID) at the changer. Two
  identical pods can then do different things. Side is a hint. Preserve
  auxiliary controls unless the rider explicitly assigns them.
- Default to harder/easier on the **directly paired** changer, front or
  rear. A dedicated front pair works directly on a front. For an unmatched
  layout, offer a button-only way to teach harder and easier individually.
  For example, select a direction on the changer, press the desired control,
  then confirm locally. Suppress shifts throughout setup. Never silently
  turn a dedicated front button into a rear shift.
- A single button can provide one direction. A second pod can supply the
  other. Offer toggle only on a known two-position target. Show whether the
  result is one direction, both directions, or no usable assignment. Keep
  "paired", "ready to shift" and "needs calibration" distinct.
- Have the changer return the resolved assignments, including target and
  supported gestures. Cache the control description at pairing, refresh on
  revision change, and avoid sending full maker and battery metadata on the
  first press after a restart. Specify the record encoding and bounds.
  A function bitmap cannot distinguish two controls with the same default.
- Preserve existing assignments when a lever joins, sleeps or leaves.
  Make a changed layout an explicit setup action. Reserve capacity for two
  rider remotes and a configuration path even when a coordinator is present.
  Separate ownership from permissions so the first lever has rider rights
  and a subsequent physical configuration window can admit an app.

## 2. Make fast taps and lost packets predictable

The most important change is in §5.4. Start in gear 4. Press harder at
0 ms and again at 70 ms, with the first move still underway. Starting the
second step from the last gear reached can request 5 twice. Between gears
the reported position may even be unavailable.

**Proposed exception to [actuator §6](radiant-actuator.md)** for manual
steps. Keep one active move and one pending tap per changer in the first
prototype. Resolve the pending tap against the accepted target. In the
example, show current 4, moving toward 5, requested 6. Finish 5 before
starting 6. Preserve a separate result for each tap. Check limits against
the target, and recheck age, authority and protection before starting each
move. Report busy if the pending slot is full. Measure how often riders hit
that limit before fixing the depth.

If a tap reverses a pending step, cancel that step and consume the tap.
Otherwise finish
the active step at a valid gear and apply the reverse step if still fresh.
Stop, fault, loss of position or failure of the first move clears dependent
work with explicit results. Never accumulate hold repeats while busy.
Keep explicit absolute requests subject to the common supersession rule.

**Define a press independently of packet delivery** (§§3.3–3.5, 5.4).

1. Identify a gesture by slot, session, control ID and press ID. Each new
   edge or keep-alive gets its own delivery sequence. Retries retain that
   sequence. Require BLE request sequences for relative inputs too. Specify
   wrap and retirement rules. A counter gap alone proves nothing because
   actuator §6 reserves counters in blocks of 64.
2. Only a fresh press starts a gesture. A fresh matching held message
   renews it. A release ends only that gesture. Ignore orphan holds, late
   releases and duplicates for motion and timeout renewal. A new press on
   the same control replaces any old hold. End holds on session change.
3. Make repeat conditional on fresh held evidence, including at least one
   held message after the hold delay. Specify a common timing preset and
   cap. Test release loss just before a repeat and publish the maximum
   extra steps. For a stricter bound, require a new held sample for each
   repeat, never spending one sample twice. Apply expiry to Adjust too.
4. Specify quick taps under reordering. If release can overtake a lost
   press, the increasing counter can exclude its retry. Test a compact
   release carrying the original press ID and age that can complete one
   still-fresh missed tap, with duplicate suppression and no hold. Compare
   against ordered delivery before freezing the wire format.

Outside a configured chord, process separate controls in receiver arrival
order, breaking ties by slot then control ID. Two harder presses count as
two taps. A new directional tap ends any previous directional repeat on
that target. A delayed keep-alive cannot reclaim it.

Distinguish retained sleep from a restart. Retaining a session does not
make a sleeping radio hear a press. Declare whether the lever can wake the
changer and whether that press is captured. If the session changes, allow
resubmission only for an unambiguously unexecuted, still-fresh press.
Never replay an uncertain move into a new session.

## 3. Give each input exactly one route

Direct pairing is sufficient for independent front and rear controls.
For a coordinated two-changer layout, require a primary capable of routing
and a member capable of accepting the route. Expose this distinction at
setup. A trim-only group cannot deliver a front command from the rear.
If the lever also has a direct front pairing, select one route per control.
Never try the other route merely because a reply was lost.

For a rider shift forwarded by the primary, define how the member recognizes
delegated rider authority. The ordinary coordinator role ranks below a
rider in [actuator §8](radiant-actuator.md). Limit delegation to the paired
primary and mapped rider actions. Carry the remaining time budget, reuse the
same downstream request on retry, and return the member's terminal result
to the origin. A missing member means no front shift and no substitute rear
shift. Define a member-side two-position toggle so stale public telemetry
does not determine the destination.

**Make the two-button chord a selected layout** (§3.5). Enable it for an
explicit pair of controls and a reachable two-position front. An unrelated
sprint pod must never complete the chord. Consume both presses and their
holds until released. Define the timing boundary at the primary, including
what happens if the first press was already released. Keep the layout
stable when a dedicated front lever joins. Offer a direct layout with no
chord wait for riders who prefer immediate rear shifts.

## 4. Test the rider experience before freezing the pages

Replace the §11 test that a pairing "shifts it" with expected outcomes.
Run independent lever and changer implementations against the same traces.
Swap makers on each end, then add a third maker's front derailleur. Compare
targets, actual motion starts, terminal results and reported gears.

| Trial | Required observation |
|---|---|
| Pair two identical one-button pods in either order | Teach opposite directions without an app. Removing one preserves the other. |
| Pair a four-button lever to a lone rear, then add a front | Rear works immediately. Unassigned front controls are visible. Enabling routing produces one front move per tap. |
| Directly pair to a front, rear and hub in turn | Harder raises the ratio on each. At the limit there is no motion and exactly one refusal per tap. |
| Two fast taps from 4, then repeat one gear below maximum | Reach 6 in the first run. In the second, reach maximum and report one limit refusal. |
| Lose the response, repeat the press, lose release, deliver an old hold | A short tap yields one step. An expired gesture never restarts. |
| Chord just inside and outside the window, then add a third pod | Inside gives only one front change. Outside gives independent inputs. Third pod cannot trigger a front change. |
| Drop the downstream reply after the front moved | No second toggle. Report the recovered result or uncertainty, never invented success. |
| Swap lever battery, then restart changer, then wake from sleep | No phantom shift. Record first-press outcome and delay separately for each case. |
| Stale rear state while front trim is active | Neutral trim, no inferred front shift. Resume only on fresh valid state. |

Use the [shared latency definition](radiant-dual-radio.md) from physical
input to actuator interface. Target class B (P95 ≤ 50 ms) for awake direct
taps. Report chord-enabled rear taps, forwarded front shifts, and first
press after sleep separately, with all waits included. Record P99, missed
inputs, extra steps, wrong direction, time to settled gear and radio energy
per trial. Include busy radios and nearby pairs. Any duplicate or wrong
direction fails the trace. Use the measurements to choose the chord window,
repeat timing, expiry and queue depth. A low percentile among successful
shifts alone can hide missed presses.
