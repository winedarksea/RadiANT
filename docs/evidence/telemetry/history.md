# Telemetry envelope: how the format got here

Checked by: nothing — treat as narrative. This is a record of how
[`../../radiant-telemetry.md`](../../radiant-telemetry.md) changed. The
reference states the current format; this file keeps the reasons for the
changes, so they are not argued again. Commit hashes are on `master`.

## Section 2, clause 2: additive pages on ANT+ device types (2026-08-11)

Clause 2 used to say "nothing in this document applies to" the ANT+
compatibility profiles. That sentence blocked more than it meant to. It forbade
*adding* a page number to an ANT+ device type as well as *changing* one.
`docs/decisions/0008-antplus-additive-pages-and-compat-security.md` amended it
(commit `b77b6c5e`) to separate the two: additive pages are permitted, existing
layouts stay untouchable, and `0x79` is excluded permanently. The compat
security layer was the first user of the permission.

## Section 2, rule 3: where the bridge runs (2026-08-11)

Rule 3 used to read "the Matter/Zigbee bridge runs **on the host or the
gateway**, never over the air". That phrasing mixed up two separate things and
forbade a product the project intends to build: a combo node that runs `radiant`
and a Thread stack on one die. `docs/decisions/0010-bridge-two-planes.md` kept
"never over the air" as the invariant. It dropped "on the host or the gateway",
which only described where v1 happened to run the translation.

## Section 4: the counter invariant's exceptions

An earlier draft stated "byte `[1]` is a counter" with no exceptions. The
descriptor's frame index and the byte-exact ANT+ common pages broke it from the
start. Both exceptions were then written into the invariant, and
`docs/radiant-security.md` bounded the secured page range to `0x01..0x1F` so
that nothing relies on the counter where it does not hold.

## Section 6: the event counter became the slot index (TODO item 7, 2026-11-07)

The data-page counter used to advance only on data pages. The secured
receiver's expected counter is elapsed time over the channel period, one count
per slot. A counter that skipped the descriptor and common slots fell 5 to 12
counts behind that clock every 121-message cycle. A receiver may re-anchor only
on verified windows, so it could not keep up, and within 8 to 45 minutes nothing
on the channel verified again. Commit `56559011` redefined the counter as the
slot index.

## Section 6: frame 1's epoch (TODO items 2 and 4, 2026-11-07)

Frame 1 used to carry the epoch whenever a transform was on. On a hostless node
the epoch is the boot counter (ADR 0009), and a slowly rising number in the
clear defeats identity Tier 2. ADR 0008 had already removed the epoch from the
compat beacon and the handoff page for this reason. Commit `c5055621` added the
descriptor authentication frame and withheld the epoch unless it is coarse real
time. A keyed receiver recovers the epoch by trial-verifying the authentication
frame.

Before that, the "epoch is zero when unused" rule contradicted section 9's "a
command-only node still needs the epoch". The contradiction was settled in
favour of section 9: with no transform, the epoch is zero only when the command
page is not in use either.

## Section 6: the extension rule (item 9, 2026-11-08)

Byte `[7]` of frame 0 and byte `[3]` of frame 1 were both full. Commit
`946856dd` defined where later informational flags go: schedule-frame bits
42..47, and envelope versions 2 to 7, which a v1 receiver decodes as v1. No
version was bumped. The same commit recorded the unsecured-counter caveat
(item 15) for `radiant_profile_sched` nodes.

## Section 6: version 1 during beta

The envelope text used to say that every format in this repository is at
version 1 and stays there during beta. That is a project rule (no structure
version is bumped during beta, even for added fields), not a property of the
format; the reference now states only that the envelope is at version 1 and
what a v1 receiver accepts.

## Section 6: the schedule block and the downlink re-phase (2026-08-11)

The schedule block (commit `f91b359c`) first announced a downlink window that
nothing opened. Its text recorded that a node encoding its descriptor set once
"must announce interval 0" until the response-slot phase existed. Commit
`8c63b1e7` added that phase: `radiant_profile_sched_rephase()` rewrites one
16-bit field on the way out, and `radiant_profile_command.c` opens the window.

## Section 7: `0x27` time interval and `0x28` substance concentration

RR interval is an instantaneous duration, and class `0x10-0x2F` had no
time-interval type. The document named `0x27` as the type that would close the
gap and did **not** allocate it, because a type in the document but not in
`tools/ant_pages.py` is drift. A second, unrelated user arrived: a CGM's
reading-age field (`docs/device-profiles.md` section 4). `0x27` was then
allocated in both places, and `0x28` substance concentration landed in the same
edit. Section 11 kept a stale bullet calling `0x27` unallocated until the v1.3
docs cleanup.

## Section 7: the honest gap's resolution

An earlier version of the honest-gap paragraph rejected "a vendor cluster that
no Matter controller knows what to do with". It was right about the cluster but
left the heart-rate number with nowhere to go. ADR 0010 resolved it: values go
over MQTT, derived booleans go over Matter occupancy, and a manufacturer cluster
comes second.

## Section 9: the extended sequence (security review 2026-11-20, item 3)

The command tag used to cover only the eight-bit `seq`. A command then became
valid again once the stream had moved 192 past it. Commits `8889073d`,
`6c326212` and `3d9fafbc` added the 16-bit extended sequence under the tag, the
symmetric split, and the 1..127 accept window.

An earlier draft also asked for rate-limiting of *accepted* commands. That does
nothing against a 16-bit tag brute force, which produces 65535 rejections per
acceptance. The rule became: throttle the failures.

## Section 9 and section 11: payloads longer than 8 bytes

Section 9 used to name "the length-byte extension (extension axis 3)" as the way
to get a full-strength inline tag. Section 11 said the on-air length byte
already expressed longer payloads. Spike B part 2 (commit `83e1c9d9`) measured
byte 3 as a control byte whose low bits are not a length either, across 3,104
CRC-valid frames ([`../spike-b-results.md`](../spike-b-results.md)). Both
claims were withdrawn. ADR 0005 carries the amendment.

The long-range phase (2026-08-11, ADR 0007) then built a RadiANT-authored length
field for `RADIANT_FRAME_CFG_LR` only. That gave the command page a 64-bit tag
on an LR control channel.

## Section 11: security switches

Section 11 used to list "any security switch turned on" as not in v1, with
"Phase 7 turns them on; Phase 4 makes sure there is somewhere for them to go".
`X_AUTH` and `X_CONF` landed on 2026-08-10 (commit `f61a4bb6`) behind
`CONFIG_RADIANT_SEC`, default n, and the descriptor authentication frame on
2026-11-07. The rule that every unused reservation is zero is unchanged.

## Section 12: guard widening, and the sweep figure

Page `0x12` first carried its clock-accuracy code without using it, because
widening the guard from a handoff before the descriptor could do the same
would have made one node behave two ways. Both now go through
`radiant_channel_clock_accuracy_set()`.

The section's original latency figure came from the 24-bit address-set sweep:
32 windows on nRF, and `radiant/tests/src/test_handoff.c` printed 8.49 s to the
first slot against 0.16 s for a handoff on the mock radio's virtual clock. ADR
0022 later made the wildcard short-match search the default on both backends.
That search needs one window, and the test now checks that the handoff beats
both.

## Section 10: the sibling project

Section 10 used to say that `tools/ant_pages.py` is the shared contract with
the sibling `zephyr_aerosense` project, "so the envelope's encoders arriving
there is how that project gets a second consumer for free". The reference keeps
only the fact that the module is shared; the forecast was not something this
repository can check.
