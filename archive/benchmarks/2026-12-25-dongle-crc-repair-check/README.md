# One-bit CRC repair on the dongles: refuse what the clean frames contradict

2026-12-25, offline. The study in `../2026-12-25-phy62xx-crc-repair` found that
CRC repair, on in `apps/dongle` and `apps/dongle_ti`, can hand the host wrong
data: three wrong bits look like one 1 time in 138, and the repair adds a
fourth. The owner asked for a stricter check, not for repair to be switched
off. This is the check and what it keeps and refuses. **It has not run on the
air.**

## The rule

`radiant_crc_repair.h`, "The payload history". From clean broadcasts only, for
each of the last few pages of a channel (byte 0 without its top bit, which some
profiles toggle): the last payload, and for how many of that page's frames in a
row each byte has held its value. A repaired payload is accepted if

- it is the last clean payload of its page over again, or
- every byte that held its value for 8 frames still does, and there are at least
  3 such bytes (byte 0 is one).

The whole payload is compared, wherever the repaired bit was. The checks before
it (broadcast, control byte, transmission type, power and heart rate limits)
stay. A channel's history is dropped at every acquisition (an open, a reassign,
a loss) and at every open. A refused repair is a lost frame, as without repair,
and is counted in `0xF7` page 13 field 6.

The study's own rule compared the last 8 clean frames whatever their page. It
had three gaps: pages that alternate leave nothing to compare, it accepted a
payload in which nothing stands still, so an encrypted one always, and it refused
a page that had just changed.

## Recorded errors

PB-03F recordings, each decision made by the stack's own C (`replay.c`):

| | Simulated strap, 3.0 h | Real strap, 0.17 h |
|---|---|---|
| Good repairs kept | 219 of 219 [98.3, 100 %] | 27 of 29 [78, 98 %] |
| Known wrong repairs | 2 of 2 refused | none |
| Wrong an hour, moved errors, before | 0.11 +- 0.04 | 0.44 +- 0.26 |
| Wrong an hour, moved errors, now | 0.0008 +- 0.0016 | 0.008 +- 0.011 |

"Moved": each failed frame's errors put back at other places of the same kind,
400 and 1500 times. The study saw more wrong repairs (2) than this method
expects (0.4), so the rates may be a few times higher; the ratio is the better
number. The two good ones refused came right after a loss. Both straps send
`FF FF FF` in bytes 1-3, which is the easy case.

## Real payloads, errors put in

Broadcasts that Zwift rides recorded, and two old captures. A one-bit error is
kept or not by the payload alone; the 648 three-bit errors that pass every older
check are tried one by one. Held-out streams:

| Device type | Frames | One-bit repairs kept (by stream) | Wrong three-bit ones that still pass |
|---|---|---|---|
| Heart rate, a strap that sends the last beat too | 10,953 | 51 % (45-57) | 3.2 % |
| Power | 13,338 | 51 % (15-99) | 2.1 % |
| Trainer (FE-C) | 9,432 | 73 % (61-96) | 7.3 % |
| Speed `0x7B` | 337 | 89 % | 12.5 % |
| Shifting | 542 | 95 % | 10.2 % |
| Foot pod | 581 | 96 % | 1.2 % |
| Radar | 3,299 | 96 % (95-98) | 0.8 % |
| Bike light | 331 | 98 % | 0 |
| Controls | 994 | 99 % | 0 |
| Speed and cadence `0x79`, made up | 4,000 | 2 % | 0.1 % |
| Random, and random behind a page number | 8,000 | 0 | 0 |

So page rotation alone costs little; new data in nearly every byte costs half.
A repeat of the page's last clean payload is always kept, so what is refused
always carries something new, or is on a page not heard yet.

- **Encrypted payloads get no repair.** That costs all of what repair adds: 0.6
  points of usable windows with the simulated strap, 1.4 with the real one, and
  1 to 4 dB of range by the study.
- **`0x79`** has no page number in byte 0, so it is treated the same.

Errors in the shares above are spread evenly over the frame. The PB-03F's own
errors favour runs of equal bits, which is why far fewer pass in the first table.
Whether nRF and TI receivers err like that is not known.

## What was chosen on what

8 frames is the study's number. 3 bytes and 6 pages a channel were chosen on
`scr1`-`scr3`, `strap1` and the rides before 12 November (`fit-*`); 4 to 12
frames made little difference. The rest was held out, but was looked at once, for 2
and 3 bytes, before 3 was settled. Of the two known wrong frames, `scr2`'s is in
the first set, `scr5`'s in the second.

**2 bytes instead of 3** (`RADIANT_CRC_REPAIR_STILL_BYTES`) is the other
reasonable choice. It keeps 85 % of heart-rate repairs, 72 % of power and 96 % of
trainer ones, and lets 38 %, 17 % and 18 % of the wrong ones through. 3 was
taken because the point is that wrong data becomes rare. Counting bytes that
moved only a little as evidence was tried too: it kept more heart-rate repairs
and let more wrong power ones through, so it was left out.

## Cost

Sizes from the `size` tool, commit 1ca3b5af against this change:

| Build | Flash (text + data) | RAM (data + bss) | RAM used after |
|---|---|---|---|
| `apps/dongle`, Feather nRF52840 | 110100 -> 110648 (+548) | +520 | 62340 B |
| `apps/dongle`, nRF52832 DK | 89808 -> 90352 (+544) | +520 | 46852 B, 71.5 % |
| `apps/dongle_ti`, CC26x2R1 LaunchPad | 99788 -> 100332 (+544) | +520 | 51076 B, 62.4 % |
| PB-03F `rx_bench` (runs from RAM) | 41616 -> 42104 (+488) | +528 bss | 49408 B, 83.3 % |

The "RAM used after" column is the linker's figure. The security size gate
moves from 8064 to 8068 bytes of 8092; no gate is exceeded. The time the check
adds to the receive interrupt has not been measured.

One table of 32 pages serves all 32 channels (516 bytes), at most 6 pages a
channel. When it is full the page heard longest ago gives way, and its next
repairs are refused.

## Repeat it

The recordings (`scr*`, `strap*`) and rides stay on the bench machine.
`streams.py` makes `streams.json` from the rides; `replay.py` needs gcc.
`results.txt` has the commands and their output.

## On the air

Not done. With a sensor at the edge of range on a build with
`diag_counters.conf`, and a second receiver as reference: page 10
`crc_repaired` still rises, page 13 `xfer_crc_repair_unproven` rises with it at
about the shares above (nearly none for an `FF FF FF` strap after its first
seconds, about half for the others), and no repaired payload differs from the
reference. At close range both stay at 0.
