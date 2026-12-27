# Two masters beside Bluetooth: before and after the fix

Checked by: `python tools/ant_two_master.py --report` on the two raw files of each part
gives its table and verdict again.

**In short:** as shipped and with Bluetooth, the strap answered 0 of 200 requests before the
fix and [180 of 200 with it](#with-the-fix), as many as with the second channel closed.

2026-12-26, by the [runbook](2026-12-26-two-masters-ble-runbook.md) and its limits,
which were set before the run. **FAIL: the fault of 2026-12-11 is reproduced.** With
Bluetooth, a strap whose running dynamics (RD) channel opened where the shipped code
put it answered no request at all on its heart-rate channel.

- **Strap:** nRF54L15 DK (J-Link `1057737173`), `apps/hrm_ble` with `rd_bench.conf`.
  SHA-256 of the images: `a601ddec...` without Bluetooth, `6829a7dc...` with it (in full in
  the raw files).
- **Listening:** a Garmin ANT USB-m on heart rate (2457 MHz), an nRF5340 DK as a
  RadiANT stick on RD (2439 MHz).
- **Raw data:** `archive/benchmarks/2026-12-26-two-masters-ble/`. The console output of
  the two runs is tracked; its README has the hashes of the JSON files and logs, which
  are kept out of git.

## Result

Both runs together, 2000 requests, no void block:

| Image | RD channel | Requests acknowledged | Heart-rate messages lost | RD messages lost |
|---|---|---|---|---|
| Bluetooth | closed | 396 of 400 | 1.3 % | |
| Bluetooth | open at a random phase | 374 of 400 | 2.9 % | 1.3 % |
| Bluetooth | open as shipped | **0 of 200** | 1.3 % | 0.7 % |
| none | closed | 397 of 400 | 0.8 % | |
| none | open at a random phase | 399 of 400 | 0.8 % | 0.1 % |
| none | open as shipped | 180 of 200 | 1.0 % | 0.0 % |

Two limits failed:

1. **Requests acknowledged, shipped phase:** 99 points below RD closed (99 % interval
   97.7 to 100.3).
2. **RD messages lost, random phase:** 1.2 points more than without Bluetooth (0.4 to
   2.0).

The random arm passed the first limit: 5.5 points below RD closed, but the interval,
-3.2 to 14.2, holds zero.

## Cause of the first

The simulation of runbook section 2 predicts it. RD was measured 1.4 to 4.9 ms behind
heart rate (good to a few milliseconds). From 1.45 to 4.0 ms the RD transmit goes out in
the air the heart-rate slot still holds, and the window in which heart rate would hear an
answer is given up for it. Both channels have one period and one clock, so it is so in
every slot. All messages are sent and none is counted as missed, which is what the
strap reported.

Also as predicted: with RD 244.6 ms behind, 0 of 10. Without Bluetooth the shipped
arm is partly deaf (180 of 200, some blocks 5 or 6 of 10): the simulation has two
narrow deaf bands there, 1.8 to 2.8 and 3.35 to 3.75 ms.

## The block at 230 ms

One block of the random arm with Bluetooth, RD measured 230.0 ms behind, had 2 of 10
requests acknowledged and 17 of 27 heart-rate messages heard. The simulation has no bad
phase near there. **It was not the fault above, and probably the radio link on
2457 MHz. What disturbed it cannot be told from the data.**

- **Not a phase that is always bad.** The other run has a block at 231.5 ms, also with
  Bluetooth: 10 of 10, and 18 of 19 messages heard. Without Bluetooth, 229.0 and
  230.8 ms: 10 of 10 each.
- **Not deafness of the strap.** In 3 of the 8 failed requests the strap sent the page
  that was asked for: it had heard the request, and its acknowledgement did not arrive.
  A deaf strap sends no answer (0 of 200 in the shipped arm). And in the
  deaf bands every heart-rate message goes out, where here ten did not arrive.
- **Not Bluetooth advertising alone.** The strap advertises once a second, so at most 7
  times in those 6.4 s, and each time at another place in the heart-rate period. That
  cannot take 10 slots of 27.
- **Heart rate only.** All 27 RD messages arrived, on another frequency and another stick.

The strap's own count of refused slots would settle whether it sent all 27. It is
printed every 30 s, and the board was flashed again before the next print.

Without this block the random arm with Bluetooth has 372 of 390 (95.4 %), ten of the
18 missing in the block at 244.6 ms. It was not left out of the result.

## The second failed limit

With Bluetooth the strap counted 85 slots refused by the Bluetooth side in 40 of its
30 s reports, and without Bluetooth none in 27. That is 0.9 to 1.7 % of the slots it
asked for, about the 1.2 points. Heart rate alone also lost
more with Bluetooth than without (1.3 against 0.8 %). So this is probably the price of
advertising once a second beside ANT, and not of the second master. It was not tested
by itself.

## With the fix

The same day, the same boards and sticks, by runbook section 8, whose limits were
committed before the run (7cdfbdb3). The strap now places RD itself
([ADR 0024](../../decisions.md#adr-0024) decision 6). Images: `5c92f5c7...` with Bluetooth, `05f4b194...`
without. Two runs, 2000 requests:

| Image | RD channel | Requests acknowledged | Heart-rate messages lost | RD messages lost |
|---|---|---|---|---|
| Bluetooth | closed | 364 of 400 | 8.1 % | |
| Bluetooth | opened at a random moment | 377 of 400 | 7.4 % | 1.5 % |
| Bluetooth | open as shipped | **180 of 200** | 7.7 % | 1.4 % |
| none | closed | 323 of 400 | 13.4 % | |
| none | opened at a random moment | 327 of 400 | 10.0 % | 0.0 % |
| none | open as shipped | 166 of 200 | 13.2 % | 0.0 % |

- **The fault is gone.** Shipped, with Bluetooth: 1.0 point below RD closed (99 %
  interval -4.9 to +6.9).
- **The phase is where the core puts it:** 116.9 to 126.1 ms in all 60 blocks with
  RD open, inside the 115 to 131 ms asked for.
- **One limit failed, so the verdict of the tool is FAIL:** RD messages lost with
  Bluetooth, 1.5 points (random) and 1.4 points (shipped) more than without.
  The limit allows no loss that is clear of zero. This was expected, and decided before the run not to count against
  the fix: the loss was there before it (1.3 %), and is about what
  the Bluetooth side refuses ([above](#the-second-failed-limit)). The owner accepted on
  2026-12-26 the about 1.5 points higher loss of the running-dynamics channel beside
  Bluetooth.
- **The room was worse than in the first part.** Heart rate lost 7 to 13 % in every
  arm, also with RD closed, against about 1 % before. Three disturbances of 20 to 60 s, all in
  parts without Bluetooth, took much of it; the RD stick lost nothing then. The
  cause is not known. RD closed and no Bluetooth reached 80.8 % of its requests, just above the
  80 % below which a run does not count. The arms were mixed at random, so the
  comparison stands, but it is less sharp than the first.

## Not covered

- One transmitter chip, and one pair of sticks.
- The nRF52840 with Bluetooth, a phone connected, other advertising intervals.
- Who else was on 2457 MHz: no third receiver listened.
