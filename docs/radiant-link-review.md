# Improving RadiANT links while preserving ANT+ interoperability

Checked by: nothing — treat as narrative.

Engineering review, 2026-12-16, against revision `333246fd`. The experiments
below are proposals. This report makes no wire allocations or changes to
[existing decisions](decisions.md).

**Test timing and frequency diversity on fast controllers first.** The
strongest evidence is a pair of gear changers that repeatedly collided on
one frequency. For larger messages, choose the transport by who needs the
data and how long it stays useful. Extending burst mode helps one recipient
retrieve a complete object. It does little for the rider waiting for a shift
or several displays listening to the same sensor.

## Suggested priorities

Effort estimates include interoperability testing. Later experiments depend
on the earlier results and the needs of a specific device.

| Priority | Experiment | Expected benefit | Effort |
|---:|---|---|---|
| 1 | Mix 120 and 104 Hz controllers | Shorter runs of collisions | Low |
| 2 | Choose a frequency at pairing | Spread nearby drivetrains across the band | Low–medium |
| 3 | Move after sustained interference | Recover when the original choice becomes poor | Medium |
| 4 | Broadcast fragments with optional parity | Recover a sample independently at each display | Medium |
| 5 | Extend MPSL radio grants for bursts | Complete short bursts while BLE is active | Medium–high |
| 6 | Prototype native 2 Mbit/s frames | Carry more data per transmission | Medium–high |
| 7 | Verify ANT advanced burst on air | Establish interoperability with capable peers | High |
| 8 | Revisit deterministic hopping | Limit exposure to persistent interference | High |

## Compatibility in both directions

A RadiANT receiver must continue to hear existing sensors. A conventional
ANT+ head unit must still receive the standard output from a RadiANT sensor
in open mode with no pairing app, capability exchange or secondary channel.
Preserve each [profile's](device-profiles.md) frequency rules, PHY, period,
page rotation, counters and reverse-channel behaviour. Keep ordinary heart
rate on RF 57 (2457 MHz). Give optional traffic a separate airtime budget
and shed it first when the radio is busy.

There is a useful precedent in the [HRM-Pro capture](evidence/device-profiles/rd-hrm-pro-onair-2026-12-11.md).
Heart rate continued on RF 57 while running dynamics moved among frequencies.
The strap also sent HR pages `0x71` and `0x72`, which overlap RadiANT's
compatibility allocation. A page number alone is poor evidence of native support.

For a new feature, publish a versioned native profile, its discovery path,
an unambiguous association with the source sensor, fallback behaviour and
test vectors in the [public registry](profile-registry.md) and linked spec.
Observers should be able to join midstream. For an open sensor with an
optional native stream, the receiver uses the features it understands.

| Stream | Stock ANT+ display | Basic RadiANT display | RadiANT display with the extension |
|---|---|---|---|
| Standard HR, power, speed or cadence | Read | Read | Read |
| Native eight-byte pages | Ignore | Read known profiles | Read known profiles |
| Optional parity or alternate PHY | Ignore | Keep standard data | Use if supported, fall back on loss |

One sensor can serve many passive observers without tracking them. One
receiver can follow many independent sensors without a connection to each.
Bound memory per source and the total number of incomplete samples.

Keep the basic build small enough for inexpensive sensors. Measure flash,
RAM and charge with each option disabled and enabled. Maintain an openly
implementable baseline under the [clean-room policy](decisions.md#adr-0002).
This engineering review makes no licensing or certification determination.

### Private groups and open receivers

Keep legacy reception independent of transmit policy. For a wearable, test a
physical choice to broadcast openly and a private mode that sends one encrypted
stream to all enrolled displays. Stop every public copy of the reading before
indicating privacy. A stock ANT+ display then loses the stream. No extra
connection or acknowledgement is needed per display in either mode.

Measure **age at verification** as well as age at reception. At 4 Hz the
existing 64-bit spread tag adds 2–3.75 s even on a perfect link. Compare it
with an independently authenticated two-frame heart-rate sample. The
[EU product review](radiant-eu-review.md) covers the proposed experiment,
what the current firmware lacks and how to test transitions across both radios.

## What the bench establishes

**Nearby transmitters.** With six simulated sensors and two 120 Hz drivetrains
on one frequency, the wired pair lost 2 of 200 presses and its 99th percentile
latency (P99) reached 775.4 ms. Moving the second pair to RF 66 gave 0 of
200 lost and 15.5 ms P99.
The [two-pair experiment](evidence/bench/2026-12-14-act-0b-transport.md#several-pairs-and-sensors-on-air)
supports separating nearby fast transmitters. It cannot predict performance
among 200 cyclists or establish RF 66 as a suitable default.

**Indoor interference.** The [four-frequency comparison](evidence/adr/0012.md)
found similar loss across the band in one sitting. There was no clear gain
from leaving RF 57 there. A controlled test needs measured Wi-Fi traffic
and a repeatable sensor signal level. Counting visible access points says
little about how much airtime they occupy.

**Sharing the local radio.** The [lever test](evidence/bench/2026-12-15-act-link.md#quiet)
favours a held BLE link for quiet command latency and component radio time.
The RadiANT lever consumed no idle radio time between presses. The
[forwarding test](evidence/bench/2026-12-16-act-forward.md#connection-event-length)
found that shortening BLE event reservations helped both links and corrected
the earlier busy-link estimate. Forwarding timed the answer, whereas the
lever test timed execution. The PC stood in for a phone. Radio-on time alone
does not establish battery life. Keep the [dual-radio default](radiant-dual-radio.md#55-pairing-a-controller-with-a-component)
and report local scheduling losses separately from missed packets using
[ADR 0024](decisions.md#adr-0024).

BLE has three primary advertising channels and 37 general-purpose channels.
Channel Selection Algorithm #2 selects from a channel map. The central's
policy for updating that map varies by implementation. A connected device
need not use all 37 channels. BLE also supports connectionless periodic
advertising with scheduled responses. See the [Bluetooth Link Layer specification](https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/Core-62/out/en/low-energy-controller/link-layer-specification.html)
and [Bluetooth LE primer, sections 7.8.3–7.8.4](https://www.bluetooth.com/bluetooth-le-primer/).
Compare connected delivery, reconnect time and passive broadcast reception
separately. Neither a BLE nor a RadiANT advantage at a race start has been
established here.

## First experiment — break up repeated collisions

Two equal-period transmitters can stay aligned through many retries. Try a
second awake period that divides the existing [8190-count observer period](../radiant/include/radiant/radiant_profile_standby.h)
exactly. The clock runs at 32,768 counts per second.

| Awake period in counts | Approximate rate | Slots per observer period | Mean wait for a beacon |
|---:|---:|---:|---:|
| 273 (current) | 120 Hz | 30 | 4.17 ms |
| 315 | 104 Hz | 26 | 4.81 ms |
| 390 | 84 Hz | 21 | 5.95 ms |
| 455 | 72 Hz | 18 | 6.94 ms |

For uniformly timed presses with no missed beacons, switching to 315 counts
adds **0.64 ms** to the mean wait and reduces the beacon count by about 13%.
The [timing model below](#timing-model)
found at most two consecutive overlapping exchanges for 273 against 315,
whereas equal periods can overlap indefinitely. This concerns the length of
a collision run. Two bikes choosing the same period can still collide.

Changing the period requires agreement at pairing, including the forwarding
member. Derive page rotation and standby spacing from the selected divisor.
Keep a stable observer phase across sleep transitions and test late joiners.
Matching the period alone does not preserve phase. The
[standby experiment](evidence/bench/2026-12-14-act-0b-transport.md#standby-beacon-2026-12-15)
already found an observer losing sync on entry to standby.
These are proposed changes to the [shifting draft](radiant-shifting.md#51-channel)
only. Leave ANT+ timing alone.

**Timing alone cannot solve crowding.** Using the [144 µs standard frame](../radiant/tests/src/test_lr.c),
200 riders each sending six 4 Hz streams demand 0.6912 seconds of transmission
per second on one frequency. At 120 Hz, 200 awake gear changers alone demand
3.456 seconds per second. These are sums of offered airtime before replies,
overlap, signal capture or spatial reuse. They are neither loss predictions
nor a claim that every nearby bike uses RadiANT control. Keep fast beacons
off when no paired device needs them.

### Select a frequency before considering hopping

1. Test choosing a native operating frequency at pairing. Spread equally
   good choices across bikes. Keep discovery predictable and make sure a
   sleeping remote can find its component on the first press. A bike paired
   at home may meet different interference at the start line.
2. If sustained interference remains, test the [ADR 0012](decisions.md#adr-0012)
   announced move. Feed the [selector](../radiant/include/radiant/radiant_profile_freq.h)
   the highest mean power across scan windows and the noise floor for each
   frequency. Keep its 6 dB margin. Compare signal strength, consecutive losses,
   missing acknowledgements and periodic collisions before and after a move.
   Exclude scheduler denials from RF loss. The existing announcement
   is unauthenticated. For controllers, authenticate the change, account for
   sleepers that miss it and test bounded recovery on the old and new channels
   before allowing migration.
3. Reopen the decision on per-event hopping only if those measures leave a
   reproducible problem. Derive the frequency from the source identity,
   shared slot schedule, event counter and versioned channel map. Advance
   the counter even on missed slots. Lost synchronization, map updates and
   late joins would add work. Different frequencies also prevent the receiver
   from [merging windows](decisions.md#adr-0005) across sensors.

### Several controllers answering one device

Keep rider input in one authenticated frame with replay protection. Prefer
BLE when both parts support it. For synchronized RadiANT controllers, test
the idea behind BLE Periodic Advertising with Responses (PAwR). A component
announces distinct reply slots so two remotes pressing together need no
separate live connections. Compare against one shared slot with bounded
retries and duplicate suppression. Measure missed or duplicate actions,
latency and the cost of listening through empty slots.

RadiANT's [scheduled receive windows](radiant-telemetry.md#response-slots--when-the-node-is-listening-which-is-the-whole-of-the-latency)
use 31.25 ms interval increments and require explicit arming. Faster slots
need a new schedule. A sleeping lever still needs its first beacon.

## Larger messages

### One sample for many listeners

Prefer cumulative counters and independently useful snapshots for live data.
Where a full sample matters, such as a pressure map, try three equal data
fragments and a fourth containing their bitwise XOR. Any three reconstruct
the sample. Identify the source, sample generation and fragment index, allow
for metadata within each eight-byte page, expire incomplete samples and
verify integrity before publishing. No listener acknowledges the broadcast.

At independent fragment loss probability `p`, three required fragments arrive
with probability `(1-p)^3`. Adding parity raises that to
`(1-p)^4 + 4p(1-p)^3`. At 5% loss this gives **85.74% versus 98.60%**
completion for one-third more transmissions. To limit correlated losses,
test interleaving fragments in time or across frequencies on a shared schedule.
At 4 Hz, the fourth consecutive fragment already arrives 750 ms after the
first. Compare parity, selective repetition and sending a fresh sample at
equal airtime. Count usable samples delivered **before their deadline**.
Keep parity out of time-critical rider inputs.

### One complete object for one peer

The [transfer engine](../radiant/include/radiant/radiant_transfer.h) splits
16- and 24-byte host blocks into eight-byte radio packets. Each packet
requires an acknowledgement. The [measured cadence](ant-radio-link.md#timing--all-three-numbers-measured-and-two-more)
of about 3.11 ms gives roughly 20.6 kbit/s before setup, retries and object
metadata. Acknowledgements from multiple observers would contend.

The [command bench](evidence/bench/2026-12-14-act-0b-transport.md#results)
found longer tails with two- and three-packet bursts on the direct backend.
All 80 multi-packet attempts failed under Nordic's multiprotocol scheduler
(MPSL). First address [grant extension and refusal](../TODO.md#mpsl) in both
directions. Abort cleanly when denied, resume at a segment boundary and
protect ordinary HR, power and FE-C traffic. [ADR 0030](decisions.md#adr-0030)
provides a design precedent for a temporary transfer channel and selective
segment retries. Its ANT transfer path is still incomplete.

Treat [true 16- or 24-byte ANT radio packets](../TODO.md#bursts-and-acknowledged-transfers)
as a separate interoperability investigation. At an unchanged 3.11 ms per
exchange, 8, 16 and 24 bytes would yield about 20.6, 41.2 and 61.7 kbit/s
respectively. Only the eight-byte cadence was measured. Capture the packet
length and timing between two capable peers under the clean-room rules
before changing advertised support.

### A future native 2 Mbit/s experiment

If fragment overhead dominates, compare a separate 2 Mbit/s frame with
eight-byte broadcasts at equal useful payload. Assuming ten overhead bytes,
24, 32 and 64 payload bytes would occupy **136, 168 and 296 µs** respectively,
against 144 µs for eight bytes at 1 Mbit/s. These estimates exclude ramp,
retuning, receive guards and retries. A 24-byte payload could fit the
[actuator command trailer](radiant-actuator.md#101-radiant-the-command-tag)
(slot, full counter and 64-bit tag) with 11 bytes left for the command.
The [radio HAL](../radiant/include/radiant/radiant_radio_hal.h) lacks this PHY.
The existing [coded long-range format](decisions.md#adr-0007) supports up
to 36 payload bytes at a much higher airtime cost. A new PHY needs a design
decision, capability discovery, range and coexistence measurements, and
fallback for cheaper hardware. Never infer a length field in an ANT frame.

## Bench plan and decision criteria

1. **Isolate timing from frequency.** Repeat the wired two-pair test with
   273/273, 315/315 and 273/315 counts, first sharing a frequency and then
   separated. Swap the wired role. Sweep starting phase, repeat with six
   sensors, and add a busy BLE link with short event reservations. Count
   lost, expired and duplicate actions separately from retry frames. Report
   press-to-execution P50/P95/P99, longest outage and charge at each end.
   Advance mixed periods only if they reduce long outages over both equal-rate
   controls while meeting the [shifting latency preference](radiant-shifting.md#8-latency-power-and-the-transport).
2. **Verify both legacy directions.** Run stock sensors into RadiANT and
   RadiANT sensors into a stock receiver simultaneously. Alternate the
   extension off/on/off in the same placement. Check profile values, page
   cadence, discovery, recovery after standby and FE-C command completion.
   Reject a change that degrades the baseline beyond repeat-run variation.
3. **Measure scale and freshness.** Vary transmitter and listener counts
   independently. Log actual transmissions and per-receiver gaps, age of
   the latest usable sample, longest stale interval and time to recover
   after a forced outage. Repeat under controlled Wi-Fi load and with a real
   phone. Include simultaneous controller replies and late joins. Compare
   BLE advertising and connected delivery separately at the same sample rate.
4. **Exercise bulk transfers under load.** Test both directions, direct and
   MPSL, with forced grant refusals and concurrent sensors. Check byte-for-byte
   recovery, throughput, energy per completed object and background traffic.
   Publish the results with sample counts, run order and firmware revisions
   in [bench evidence](evidence/README.md) before changing defaults.

## Timing model

This standalone Python calculation sweeps the second transmitter's phase
in 1 µs steps. It assumes both bikes attempt a complete exchange every
awake slot. The [nominal timings](../radiant/include/radiant/radiant_transfer.h)
place the beacon, reply and acknowledgement at 0, 2190 and 3750 µs.
Any overlap of two 144 µs packets marks the whole opportunity. Two common
periods include runs spanning the boundary.

```python
from math import ceil

def longest_run(a, b):
    # Work in units of 1/512 us so one clock count is exactly 15625 units.
    period = b * 15625
    width = 144 * 512
    events = (0, 2190, 3750)
    offsets = {(x - y) * 512 for x in events for y in events}
    slots = 8190 // a
    worst = 0
    for phase in range(ceil(period / 512)):
        run = 0
        for i in range(2 * slots):
            t = i * a * 15625 - phase * 512
            hit = any(0 < (t + d + width) % period < 2 * width for d in offsets)
            run = run + 1 if hit else 0
            worst = max(worst, run)
    return "continuous" if worst >= slots else worst

for pair in [(273, 273), (273, 315), (315, 273), (273, 390)]:
    print(pair, longest_run(*pair))  # continuous, 2, 2, 2
```

This model predicts overlap opportunities for two ideal clocks. It omits
clock drift, radio capture, scheduler denials, actual retry timing and other
transmitters. Hardware tests must determine how many commands miss a deadline.
