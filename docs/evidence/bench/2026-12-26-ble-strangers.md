# Strangers on the Bluetooth links, 2026-12-26

Checked by: nothing re-runs this record. The limits below were committed before any run.

Boards: the Bluetooth lever (`shift_lever_ble.conf`) on an nRF54L15 DK, a rear gear changer with
both radios (`ble_remote.conf`, MPSL) on a Feather nRF52840, both of 1e2c281b. The stranger is a PC
that connects by address and never pairs.

## Limits

| Step | Pass |
|---|---|
| 1. Lever and gear changer pair, 20 presses 1.5 s apart | 20 results, none refused or expired |
| 2. Reconnect: gear changer restarted, then one press, 5 times | every press runs, within its age limit |
| 3. Stranger at a paired lever that advertises, 5 tries, gear changer off the air | never connected |
| 4. Stranger at a lever in its pairing call, 3 tries | let go 3 to 4.5 s after the link is up; the lever then still pairs |
| 5. Stranger at the gear changer, no window open, 3 tries | let go 10 to 11.5 s after the link is up; it then advertises again |
| 6. Lever presses while a stranger holds the gear changer, 5 presses | 5 results |
| 7. Boards | no restart, no fault in any step |

The PC's own times include its service discovery, so a step is judged from the moment the link is up as
the PC reports it, less at most 1 s.

## Results

| Step | Measured | |
|---|---|---|
| 1 | 20 of 20 presses shifted; 36 of 40 answers in time. 12 more: 2 expired after the link was reset | **FAIL**, not from strangers, see 1 below |
| 2 | 5 of 5 first presses ran; the lever was ready after 0.56, 0.56, 0.57, 0.93 and 1.06 s | pass |
| 3 | 0 of 5 tries connected in 9 s each. The PC heard the lever at -39 to -44 dBm | pass |
| 4 | 3 of 3 tries stayed for the 25 s they were watched | **FAIL**, the limit was wrong, see 2 |
| 5 | let go 10.5, 10.7 and 11.0 s after the link was up; it advertised again each time | pass |
| 6 | 15 of 15 presses shifted; 24 of 30 answers in time | shifts pass, answers as step 1 |
| 7 | no restart, no fault | pass |

1. **Late answers, an old fault.** The lever asks for a peripheral latency of 30 at up to 15 ms, so it may listen
   only every 465 ms, and it gives an answer up after 300 ms. Over 40 presses each: 10 of 80 answers missed with
   these images, 12 with the gear changer of e792fdd6, 11 with both boards' images of 2026-12-22. Every press
   shifted; two misses in a row reset the link, and presses made just then can expire.
   Fixed the same day (4c7a066a): the lever listens at every connection event while an answer is due. The same
   count, limit set before it at 2 of 160: **0 of 160 missed**, 80 of 80 presses shifted.
2. **The pairing call has its own end, 30 s**, and the 3 s limit leaves it alone on purpose. A stranger who stands
   there can spoil that one call. The limit in the table above did not say so; it is not changed afterwards.
   That the same PC connects here in 0.2 s also shows that step 3 tested the lever and not the PC.

Found on the way: pairing the lever again with the gear changer it is already paired with never succeeded
(2 of 2). The gear changer uses the old bond, and a lever in its call ends such a link. The old pairing still works
afterwards.

Fixed the same evening. The limit, set before: every pairing joined within 15 s, in the lever's own slot, and 4 of 4
presses after it. The first build (7f494036) paired 6 of 6 times but gave the lever a second slot twice:
failed. The second (bc366a27): 7 of 7 in 5.8 to 11.9 s, four times in a row, after a restart of the gear changer,
after the lever had forgotten its key, and again; always slot 1, no slot left over.

Not tried: a phone's pairing dialog left open for 20 s, a second gear changer, an nRF52 lever.
