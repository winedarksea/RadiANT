# PB-03F: can one-bit CRC repair be made to stop accepting wrong data?

2026-12-25, offline, from recordings of `rx_bench` made the night before and
that morning. No product code changed.

**Result: leave repair out of the PB-03F product.** For heart rate it can be
improved: checking that a repaired frame can follow the last clean one keeps
every good repair seen (316 of 316) and refuses both known wrong ones. But that
works for heart rate only, it has not run on the board, and the PB-03F product
is a light, which reads no strap and whose acknowledged commands are never
repaired. A PB-03F product that reads straps should look at this again: with a
stock-type sender repair was worth 3.8 dB, not 1 dB.

## Data

| Recording | What | Repaired |
|---|---|---|
| `scr1`..`scr6` | 6 x 30 min, simulated strap #12345 (nRF52 DK, Nrf_1Mbit) | 221, 2 wrong |
| `screen1_cut` | 27 min of the same, stopped by a USB fault | 68, 0 wrong |
| `strap1`, `strap2` | 2 x 5 min, a real strap #8265 | 29, 0 wrong |
| `rx1` | 12 min of numbered pages at six powers | 28, 0 wrong |

The recordings stay on the bench machine. What was sent is known for every
failed frame: from the Garmin stick, or, where the stick missed it, from the
clean frames either side. It has to have the right CRC, so the bits that were
wrong are known. `analyse.py` does this; its output is `results.txt`.

## Why two wrong frames passed

Each had three wrong bits (ones heard as zeros, in the 24 ones of bytes d1-d3).
Those three and one more bit make the CRC's own polynomial, bits +0, +4, +11
and +16, so to the CRC they look exactly like that fourth bit alone. The repair
flipped it, which made a fourth wrong bit:

| Window | Wrong bits | "Repaired" bit |
|---|---|---|
| scr2 5165 | 33, 37, 44 | 49 |
| scr5 5347 | 38, 42, 54 | 49 |

The transmission type and control byte were untouched, and the payload check
only refuses a heart rate above 240.

- Three wrong bits anywhere in the 96 look like one bit 1 time in 138; 1 in 220
  also passes the type and control checks. Inside `FF FF FF` it is 1 in 47. The
  "1 in 341" of `radiant_crc_repair.h` and Kconfig is the mean over all odd
  syndromes, and too low for three bits.
- Seen: 2 of 358 frames with 3 or more wrong bits, odd [0.2 %, 2.0 %].

## How often

Two are too few for a rate, so each failed frame's errors were also put back at
other places of the same kind in the same frame, 400 times or more ("moved").

| | Simulated strap, 3.46 h | Real strap, 0.17 h |
|---|---|---|
| Wrong repairs seen, an hour | 0.58 [0.07, 2.09] | 0 [0, 22] |
| Wrong, of repairs | 0.7 % [0.2, 2.5] | 0 of 29 [0, 11.7] |
| Wrong an hour, moved | 0.12 +- 0.04 | 0.40 +- 0.28 |
| Wrong heart rate an hour, moved | 0.03 | 0.07 |
| Usable windows that repair adds | 0.57 points | 1.35 points |

Moved, 0.43 wrong were expected in the 3.46 h where 2 were seen: a 7 % chance,
so the moved rates may be too low by a few times. A wrong heart rate every 15
to 30 hours of listening is the estimate for repair as it is.

## Checks tried

Good repairs kept, and wrong ones an hour by the moved errors:

| Check | Kept, simulated | Kept, real | Known bad passed | Wrong/h, simulated | Wrong/h, real |
|---|---|---|---|---|---|
| As today | 287/287 | 29/29 | 2 | 0.124 | 0.400 |
| Never change the payload | 63/287 | 4/29 | 0 | 0.020 | 0.108 |
| Run: the repaired bit must equal both neighbours | 274/287 | 27/29 | 0 | 0.018 | 0.124 |
| Still: bytes unchanged in 8 clean frames stay | 287/287 | 29/29 | 0 | 0.001 | 0.012 |
| Same payload as the last clean frame | 147/287 | 12/29 | 0 | 0 | 0 |
| Heart rate: page bytes, beat time, count and rate can follow the last clean frame | 287/287 | 29/29 | 0 | 0.001 | 0 |
| The same, and the next clean frame agrees (0.25 s late) | 287/287 | 23/29 | 0 | 0.001 | 0 |
| Run + heart rate | 274/287 | 27/29 | 0 | 0 | 0 |

A 0 is none in the draws, not never. A wrong rate within 10 bpm of the last can
still pass the heart-rate check.

- **Run** has a cause: this receiver's lone errors fall inside runs of equal
  bits (301 of 316 one-bit errors; half of the bits sent are there). It needs
  no state and no profile. Over random data (encrypted, say) with errors
  anywhere it still lets 25 % of the wrong three-bit repairs through. Whether
  nRF or TI receivers err the same way is not known.
- **Still** and **heart rate** were thought of after the two failures, which
  sit in constant bytes, so refusing those two proves little. The moved errors
  and the real strap are the better evidence. The simulated strap's constant
  rate and page flatter both.
- **Never change the payload** is not safe: three wrong payload bits can look
  like one bit of the CRC.
- **Signal strength and frequency offset** do not tell a one-bit frame from one
  with 3 to 7 wrong bits (0.48 and 0.56 where 0.5 is a coin; strap 0.67, 0.62).
- **A limit on repairs in a row** would have refused neither: both wrong ones
  had a clean frame right before and right after.

Where they would live, sizes from a sketch built for a Cortex-M0 at -Os:
*run* in `radiant_crc_repair.c` (70 B flash, no RAM); *still* in the channel
layer (last payload and eight counters, about 16 B of RAM a channel);
*heart rate* beside `radiant_profile_sanity.c` (186 B flash, about 44 B of RAM a
channel, plus the call and the update), and once more for every other profile.

## Range

`rx1`, at 5 % loss: repair is worth 3.8 dB [2.5, 5.5] with an Nrf_1Mbit sender
and 1.0 dB [0.3, 2.1] with a Ble_1Mbit one. `rx1.json` does not hold the bytes
heard, so rules cannot be replayed on it. Dropping repairs at random
(`rx1_db.py`, one fit for both modulations, so its full gain differs a little):

| Repairs kept | Nrf_1Mbit | Ble_1Mbit |
|---|---|---|
| 28 of 28 | 3.4 dB | 1.3 dB |
| 27 | 3.3 dB | 1.3 dB |
| 14 | 1.7 dB | 0.7 dB |

## nRF and TI

`CONFIG_RADIANT_CRC_REPAIR` is off in the library and on in `apps/dongle` and
`apps/dongle_ti`, with the payload check. They run the same repair, so the same
three-bit errors get through. Their on-air records have 50 repairs and 0 wrong
[0, 7 %], too few to show it. Neither kept the bytes of failed frames, so their
rate cannot be worked out from them.

Later the same day those two got a check like *still*:
`../2026-12-25-dongle-crc-repair-check`.
