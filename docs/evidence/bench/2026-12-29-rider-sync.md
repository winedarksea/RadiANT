# Bike lights: rider sync on the bench, 2026-12-29 and 12-30

The limits were written first, in [2026-12-29-lights-runbook.md](2026-12-29-lights-runbook.md), "Rider sync". The test numbers
are the ones there. **In step** means within 4 ms, judged on the wires from the end of each flash.

**Result.** The runs found two faults in rider sync, both now fixed, and one stack that was too small in the nRF52 light with or without
sync, now larger and measured again. On the fixed images (11944d86) three lights came in step and held it in every counted run in which a network formed. In the comparison of joins
one start of 24 formed none, and 3 of 69 lights joined late (without sync: none, and 2 of 72). Missed
limits there: the nRF52 DK's work queue had 40 B of stack left (limit 128 B; 1,064 B with the larger one), the CH572 and PB-03F count some late or missed frames, and
the ride-like run steps while a network is being connected. Tests 1, 5a and 7 passed on earlier images, 4c in part, and none of them was repeated on the fixed ones.

## Setup

| Light | Number | Edge input | Runs from |
|---|---|---|---|
| nRF52 DK | #65409 | D2 | flash |
| CH572 | #27782 | D3 | flash; keeps its mode over a reset |
| PB-03F | #23199 | D4 | RAM, `PHY62XX_ROM_RAM=ON`, with the console; keeps no mode |

An nRF5340 DK captured the edges. A Garmin USB-m stick was the head unit and the listener. All on one desk: no range, no
crowd, and other 2.4 GHz traffic was not controlled.

| Images | Commit | Used for |
|---|---|---|
| A | 81fd7c20 (`wip/rr-l4`) | 1, 2a-2e |
| B | f7c3ec04 (`wip/rr-l4-def`), CH572 and PB-03F; the nRF52 DK's from A, its code is the same | 3, 4, 5a, 5b, 6, 7, 9a |
| C | 1404daea (`wip/rr-marker`), CH572 only; the others from B | 9c |
| D | 11944d86 (`wip/rr-step`), all three; contains C's fix | 5b, 5c, 11, 6b, 4a, 4b, 2a-2d shortened, 3, 8 |
| E | built from the working tree just before e69c272e (`wip/rr-wq`), with the same Kconfig value (`.config` checked: 2048); nRF52 DK only, the others from D | the nRF part of 3 again |
| without sync | e712c859, all three | the other half of 8 |

## Images A

| Test | Limit | Measured | |
|---|---|---|---|
| 1 ROM_RAM check image, about 19 min: two networks of 8 min, as secondary and as main, alone, presses, modes, brake, off | 0 blocks changed | 0 at every reading | pass |
| 2a one light joins two, 24 starts | in step in 30 s, the two do not move | 24 of 24, slowest 25.6 s; no switches or trips in the two | pass |
| 2b all three start, 5 times | in step in 60 s | 5 of 5, slowest 25.4 s | pass |
| 2c holding, modes 6, 7, 63 | P99 4 ms, maximum 20 ms | P99 at most 2.1 ms, maximum 4.94 ms (one flash over 4 ms: CH572, mode 7) | pass, with a gap |
| 2d one light in another mode | as 2c | P99 at most 2.42 ms, maximum 3.69 ms | pass |
| 2e every flash of 2a-2d | lengths as in the runbook | none outside, but for the 1.5 s the capture lost in 2c, mode 7 | pass, with that gap |

- The capture of mode 7 in 2c lost 36 lines (1.5 s) on the PC's side; the capture board dropped none. It misses the "no gaps" limit
  and was not repeated.
- In test 1 a stored mode was seen only as "wakes up in 7". The console image does not keep it over a reset.
- Stack used: PB-03F 2,008 of 2,088 B, CH572 1,640 of 2,208 B. The PB-03F's 80 B left were too few; images B have more.

## Images B: two faults

| Test | Limit | Measured | |
|---|---|---|---|
| 4a nRF52 DK, PB-03F as main, modes 6, 7, 63 | run B's | P99 at most 3.5 ms, maximum 5.0 ms | pass |
| 4a CH572 as main, mode 6 | run B's | maximum 5.2 ms | pass |
| **4a CH572 as main, modes 7 and 63** | run B's | **both secondaries one flash about 124 ms late, once in each run** (at 280 s and 323 s) | **fail** |
| 4b the 0x24 slots of the main | elapsed time, within 2 | within 2 in all nine runs, `failed` 0 | pass |
| 4b `late` and `missed` of the main do not grow | 0 | CH572 `late` +9 to +11 in each run; PB-03F `missed` +7 in mode 7 | **fail** |
| 4c the main's 0x24 slot after its 0x23 slot | 62.3 ms +-2 | 61.7 to 63.8 ms in 9 networks, but one of the PB-03F's two did not form fully (the stick lost a light), so that light has 1 of 2 | **pass for the nRF52 DK and CH572; PB-03F incomplete** |
| 5a A2 and Reset | their limits | relock at most 2.8 s | pass |
| 5b nRF52 DK lost as main | unconnected in 35 s, in step 60 s later | 32.6 s; 26.3 s | pass |
| **5b CH572 lost as main** | the same | 32.6 s; **not in step in 60 s**; one nRF flash cut to 56 ms | **fail** |
| **6** 40 starts of three lights | none late by 2 s | **6 of 111 lights needed the mode sent again; 3 starts formed no network** | **fail** |
| 7 sync off, each light once | under 6 ms/min, no beacon; on again in step in 30 s | 0.2, 3.0, 0.2 ms/min (PB-03F, nRF52 DK, CH572); no beacons; 27.1, 4.9, 1.2 s | pass |
| 9a listener on the CH572's 0x24, mode 7 | 30 min; finds the cause of 4a | stopped after 5 min; a flash 124.4 ms late again; the cause found, below | **fail**, as 4a |

`late` on the CH572 means that a receive window opened over 20 us late, not that a frame was sent late. In 4a with the CH572 as main in
mode 6, the PB-03F sent only 98.56 % of its 0x23 frames (`missed` 42); in the other runs 99.8 % or more.

**Fault 1, a clock marker one message old.** The CH572's main loop was late, so the radio sent the page of the slot before
once more. When that page is the clock marker (`0xF8`), its count is 1 too low and both secondaries follow it until the next
marker, two flashes later. In 9a the marker of slot 2291 went out again in slot 2292, and both secondaries were 124.3 to 124.4 ms late just
then. No step came without such a marker. 9a stopped after one matched marker, not the two planned: the script took the two late
flashes of one marker for two matches. The cause was accepted on that one. 6 frames were sent twice in 2,508 slots, about 70 an hour.

**Fault 2, a step on leaving a network.** A light that leaves a network goes from the main's message grid to its own, and its
flashes stepped by +49.9 ms and +41.7 ms. Rider sync took that for a fault. Two in 10 min open its breaker, which turns
sync off in that light for 30 min. All three lights tripped at least once.

**The six late lights of test 6:** PB-03F 4 times, nRF52 DK and CH572 once each. The PB-03F's breaker had closed by about 02:42, so
its sync was active. For the other two it is not known: each tripped once between 02:45 and 03:11, and the state was not logged in
between.

**What did not run on B:** 5b for the PB-03F and 5c (the stick lost a light, no network formed, and the script stopped); 6b, 8 and 9b, by
decision after fault 2.

## Image C: fault 1 fixed

**9c**, CH572 as main for 60 min, sync on: **pass**. 29,326 of 29,368 slots heard, 3,663 markers. No marker one message old, no page
in two slots running beyond the two a request is built for, page order wrong in 0 of 3,621 stretches (41 left out). No step over
40 ms, maximum offset 6.4 ms, P99 3.2 ms, no trips. The count rose by one extra three times: each is the sub-message part
going from 255 to 0, which is right. `late` 169, `txfail` 18 and `missed` 6 over the hour.

## Images D: both faults fixed

| Test | Limit | Measured | |
|---|---|---|---|
| 5b the main lost for good, each light once | unconnected in 35 s, all in step 60 s later | at most 32.6 s; in step 0.6, 0.0, 0.4 s later (nRF52 DK, CH572, PB-03F lost); no `large`, no trips | pass |
| 5c two as a network, the third alone 5 min, each once | in step in 60 s, then as 2c | 13.3, 15.3, 3.1 s (nRF52 DK, CH572, PB-03F alone); P99 at most 2.9 ms, maximum 3.8 ms | pass |
| 11 four networks in 10 min: `large`, trips | 0 | 0 in every light, no switches | pass |
| 11 no step over 20 ms | none | none when a network ends; **180 to 640 ms at each of the four connects** | **limit missed**, below |
| 6b joins, sync on and off in turn, 24 starts each | none: a comparison | below | - |
| 4a each light as main, modes 6, 7, 63 | run B's | 9 of 9; P99 at most 3.2 ms, maximum 7.3 ms (CH572 as main, mode 7); no `large`, no trips | pass |
| 4b the main's 0x24 slots | elapsed time, within 2 | within 2 in all nine, `failed` 0 | pass |
| 4b `late` and `missed` of the main do not grow | 0 | in modes 6, 7, 63: CH572 `late` +33, +40, +39 and `missed` 0, +2, 0; PB-03F `missed` +2, +4, +3 | **limit missed** |
| 2a again, 8 starts | in step in 30 s | 8 of 8, slowest 18.2 s; the two others did not switch | pass |
| 2b again, 2 starts of all three | in step in 60 s | 23.1 s and 17.1 s | pass |
| 2c again, mode 7, 10 min; 2d again, modes 63, 6 and 7 together, 5 min | P99 4 ms, maximum 20 ms | P99 1.9 ms in both, maximum 3.9 ms; no `large`, no trips | pass |
| 3 PB-03F stack peak | at most 1,870 B (rule for on by default) | 1,396 B of 3,408 B | pass |
| 3 unused stack, PB-03F and CH572 | 256 B | 2,012 B; 604 B of 2,176 B | pass |
| **3 unused stack, nRF52 DK, each thread** | 128 B | **`sysworkq` 40 B of 1,024 B**; the others 256 B or more | **fail** |
| 3 no false resets | none | none seen | pass |
| 8 frames sent, with sync against without | at most 0.2 points fewer | at most 0.1 points fewer | pass |
| 8 frames heard by a secondary | at most 3 points fewer | at most 0.1 points fewer | pass |

- **2a again:** three starts each for the nRF52 DK and the CH572, two for the PB-03F. The script saw no restart in the CH572's three: it
  looks for 1.2 s of dark, and these were 0.5 to 0.9 s. Its counters show that it restarted each time. The three were judged by hand from the same captures:
  in step after 9.1, 15.9 and 18.2 s. The script's own five took at most 16.4 s.
- **5b, PB-03F:** the first try formed no network, because the stick connected none of the lights. The second try is the one in the table.
- **11, the steps:** at each connect every light shows one steady flash of 0.6 to 1.3 s, and the next flash is in step again. The connect
  page asks for mode 1 (steady) before the script asks for mode 63, so this is read as the head unit's order and not as rider sync. The limit
  did not allow for it.
- **6b:** sync on: 1 start without a network, 3 of 69 lights late by 2 s (the PB-03F each time), median 7.6 s to connect. Sync off: 0, 2 of 72 (nRF52 DK
  and CH572 once each), 4.1 s. Waits of 25 to 57 s came in both. Sync is not shown to be the cause of late lights. For the PB-03F it is not
  ruled out either; there are too few cases.

**The CH572's `late`.** It counts a frame or a listening window whose timer interrupt ran later than the limit
(`rs_alarm_isr`, `radiant_radio_simple.c`). A late window still opens; a late frame is not sent and counts in `txfail`.

| Image of the CH572 | Read at | Radio frames sent / not sent | `late` | Worst |
|---|---|---|---|---|
| B, f7c3ec04 | 02:24:31 | 67,355 / 2 | 255 | 56 us |
| D, 11944d86 | 07:29:05 | 64,288 / 25 | 684 | 186 us |

These are totals since the light's start, over different mixes of tests, so they are not a clean comparison. 25 in about 64,300 frames is
0.04 %. A likely cause, **not confirmed**: `CONFIG_RADIANT_MASTER_LATE_WRITE` books the 0x24 slot again with interrupts off when the loop
answers late. Image C has it too and gave 169 in 60 min, about 17 in 6 min: more than B's 9 to 11, less than D's 33 to 40. So it
may not be all of it.
The owner accepted the level of `late` and `missed` as a known limit on 2026-12-30.

**The nRF52 DK's work queue (3).** `sysworkq` had 40 B of 1,024 B never used, 32 min after start, with networks, mode changes and brakes. The image without sync had 56 B left in test 8, 22 min after start. So
rider sync is not the main reason; the light without it misses the limit too, and the version already pushed has the same 1,024 B. The other threads with sync: `radiant_event` 336 B,
`led_thread` 792 B, `shell_uart` 1,012 B, `logging` 568 B, `idle` 256 B, interrupts 1,092 B. No crash or restart was seen. On images B the list was cut
off before this thread, so it was missed there.

**The repeat with a larger queue: pass.** The FAIL above stands for 11944d86. Image E has 2,048 B for this queue and is otherwise 11944d86. It ran
for 31 min from its start: 8 networks, each light as main at least twice, with mode changes, brakes and presses. The lowest figures of nine readings:

| Thread | Stack | Never used |
|---|---|---|
| `sysworkq` | 2,048 B | 1,064 B (984 B used, as before) |
| `radiant_event` | 1,280 B | 336 B |
| `led_thread` | 1,024 B | 792 B |
| `shell_uart` | 2,048 B | 1,012 B |
| `logging` | 768 B | 568 B |
| `idle` | 320 B | 256 B |
| interrupts (`IRQ 00`) | 2,048 B | 936 B |

The queue's figure was the same from the second network on. The interrupt stack went from 1,092 to 980 to 936 B, the lowest seen on it with sync;
the image without sync had 988 B. No breaker opened. The PB-03F joined the fifth network over 35 s late and the head unit script ended with an
error; its log was overwritten, so the reason is not known. The CH572's edges were not captured: its output now drives the board's LED.

**Test 8, mode 7, about 6 min for each light as main (the runbook asked for 4).** "Without" is the older light without rider sync, e712c859.

| Main | Light | 0x23 sent, with / without | 0x24 sent as main, with / without | 0x24 heard, with / without |
|---|---|---|---|---|
| nRF52 DK | nRF52 DK | 100.00 / 100.00 % | 100.00 / 100.00 % | - |
| | CH572 | 99.89 / 99.96 % | - | 56.12 / 56.17 % |
| | PB-03F | 99.93 / 100.00 % | - | 56.26 / 56.27 % |
| CH572 | CH572 | 99.89 / 99.98 % | 99.95 / 100.01 % | - |
| | nRF52 DK | 99.99 / 100.00 % | - | 56.21 / 56.27 % |
| | PB-03F | 99.96 / 99.98 % | - | 56.24 / 56.25 % |
| PB-03F | PB-03F | 99.97 / 99.98 % | 100.01 / 100.01 % | - |
| | nRF52 DK | 99.94 / 100.02 % | - | 56.26 / 56.26 % |
| | CH572 | 99.97 / 100.01 % | - | 56.23 / 56.13 % |

A secondary listens in 9 of 16 slots (56.25 %) and sends in the others. The two arms ran an hour apart, not in turn. In the runs without sync the CH572's `late`, worst
and `txfail` were 0 at the start and the end, as secondary, main and secondary (16,807 frames), and `missed` was 0 on both ports.

**Stack times.** The PB-03F's peak is over all runs on images D: about 1 h in networks without a restart (4a), as main and as secondary, and
about 1 h alone, added up over restarts, with mode changes, brakes and presses.

## For the owner, not done

These need hands or parts that were not on the bench, or were left out:

- a capture of rider sync on the PB-03F image without a console: started from its flash on 12-30, it was in step by eye
  ([hands-on checks](2026-12-30-hands-on.md#h3-pb-03f-light));
- CH572 `O 2` and `O 3`: off and wake with the default `O 1` worked on 12-30, with the image of 11944d86
  ([hands-on checks](2026-12-30-hands-on.md#h1-ch572-light-with-a-console));
- two nRF lights;
- a head unit (an Edge) with synced lights;
- distance, a crowd and more than three riders;
- a stored mode on the PB-03F's `ROM_RAM=ON` image.

