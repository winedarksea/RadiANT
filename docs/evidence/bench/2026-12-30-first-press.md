# The Bluetooth lever's first press after its link has ended: result

2026-12-30, by the [runbook](2026-12-29-first-press-runbook.md) and its limits. **With directed advertising none of 200
counted first presses was lost. The old code had lost 16 of 80, and a first change had failed its counted run with 5 of 27.**
After the real 20 minutes 3 of 3 shifted.
One lever (nRF54L15 DK) and one gear changer (Feather nRF52840, RadiANT and Bluetooth), one room, one day. In the runs of
200 and 80 the link ended after 6 s without a press, not 20 minutes.

Raw data and the SHA-256 of the images: `archive/benchmarks/2026-12-30-first-press/`
(the `.jsonl` files moved to a release asset on 2026-12-31, not uploaded yet).

## 1. The counted runs, in order

| Run | Lever and gear changer | Shifted | Lost | Not known | Verdict |
|---|---|---|---|---|---|
| `old` | Undirected advertising at 30 to 60 ms; 30 ms scan window in every 500 | 64 | **16 of 80 (20 %)** | 4 | The loss is there |
| `new` | Every 20 ms; 31.25 ms window | 22 | **5 of 27** | 1 | **FAIL** (limit: none lost). It stopped at the press not known |
| `fix` | Directed at high duty for 1.28 s, then every 20 ms; 7.5 ms window; the service's handles kept in RAM | **200** | **0 of 200** | 0 | **PASS** |
| `long` | The images of `fix`, after the real 20 minutes | **3** | **0 of 3** | 0 | **PASS**: shifted 582 to 660 ms after the press. Three presses only show that nothing special happens there |

- `old` also broke one of its limits and left one open. The links were made within 45 ms of a window's begin in 33 of 84
  presses, where 95 % were asked: the 45 ms were a wrong guess about when the first window begins. And only for 6 of the 16
  lost presses is it known that the first window went by.
- No old code ran in the same session as `fix`, and the room changes. Side by side, in the exploratory runs of
  section 3, the code before directed advertising lost 32 of 180 and directed advertising 1 of 180.

## 2. The run with directed advertising

Both images are of commit `af8e4db5`. It ran once, whole, from 21:29 to 21:59, and no row was left out.

| Limit, set before the run | Result |
|---|---|
| At most 2 of 200 lost or not known | **0** |
| None twice, none the wrong way, none more than 1.3 s after its press | **0, 0, 0**. The latest shift came after 945 ms |
| 200 presses with a known end | **200** |
| 95 % of the links within 12 ms of the one before or after, in the scan interval | **200 of 200** |

None lost in 200 means a loss under 1.5 % (95 % sure). It does not mean that none is ever lost: the exploratory runs
lost 1 of 180.

| ms | P50 | P95 | Longest |
|---|---|---|---|
| Press to link | 253 | 475 | 720 |
| Link to first write | 251 | 280 | 610 |
| Press to shift | 504 | 730 | 945 |

One link of the 200 took more than 500 ms (press 62). The gear changer had begun a link before it that was not made, and the
press shifted after 945 ms, close to the 1 s after which an input is dropped. Four links in all were begun and not made.
Afterwards the lever had made 201 links and ended 201, lost none, and neither board had restarted.

The three `long` presses were at 22:19, 22:39 and 22:59. From 22:24 to 22:57 another bench session listened to a
[scale](../index-s2-scale-20261230.md) in the same room, with somebody at the scale. It received only, after a short check of
its receivers with a test master, whose time is not recorded. So the second press, and part of the waits, ran beside it. The 200 presses were over before.

## 3. What was explored and not counted

The runbook has the tables ([section 7](2026-12-29-first-press-runbook.md#7-after-the-fail-of-2026-12-30),
[section 8](2026-12-29-first-press-runbook.md#8-directed-advertising)).

| What | Lost |
|---|---|
| Handles kept, undirected advertising, 31.25 ms window (that code's own counted run was never made) | 6 of 64 |
| The two arms in turn, blocks of 30: undirected | 32 of 180 |
| The same blocks: directed, 7.5 ms window | 1 of 180 |
| The first press after each flash in those blocks, not in the two rows above | 1 of 6 in each arm |

The runbook lists the other pairs, and the rows that its tables leave out.

### The gear changer is away when the press is made

Before the counted run, with its images. The lever was pressed while the gear changer was starting again, so directed
advertising (1.28 s) was over, or nearly, before anybody listened. Every such press expired after 1 s and did not shift, as intended. The question was
whether the link still comes within the lever's 10 s.

| How the gear changer was taken away | It scanned again, after the press | Link came | After the press |
|---|---|---|---|
| Restarted from its console | about 0.9 s | 2 of 2 | 1.4 and 3.0 s |
| Flashed with the same image | about 1.5 s | 1 of 1 | 7.5 s |
| The same | about 2.3 to 3.1 s | 8 of 8 | 2.8 to 6.1 s |

In all 11 the next press shifted over that link, the lever counted one link for each, and nothing stayed stuck. Five
ordinary first presses after them all shifted. The link that took 7.5 s was not far from the 10 s: most of the 7.5 ms windows
pass between two undirected advertisements, so now and then no link may come, and the next press calls again.

### The stack of Bluetooth's transmit thread

It had 768 bytes on the nRF52840, and overflowed in the trial with private addresses, which no product image uses. It has
1024 now in every gear changer with Bluetooth. After a pairing and the 200 presses the gear changer had used 680 bytes at
most: 344 to spare, where 768 would have left 88. The lever's (nRF54L15, not changed) had used 452 of 904. A phone was not
connected.

## 4. What changed between the runs, and when the limits were set

| When | What |
|---|---|
| 2026-12-29, before any run | The limits of `old`, `new` and `long` |
| After the FAIL | The lever keeps the service's handles. For that code a limit of 24 of 200 was set, and its run was not made. In the same commit, before directed advertising was written: at most 2 of 200 for any code that follows |
| Then (`b79ea334`) | Directed advertising, and the 7.5 ms window. In the script: 95 % of the links within 12 ms of each other |
| After the exploratory runs and having seen them, before the counted one (`24cac16d`) | The limit of 2 of 200 put into the script, and at most 2 not known in place of 4. The 12 ms now count from the link before or after, as the windows drift |
| Before the counted run (`af8e4db5`) | The stack of 1024 bytes, and comments. No limit |

## 5. Current: calculated, not measured

From datasheet figures. The gear changer's receiver is on 1.5 % of the time while no lever is linked: about 90 µA, in place of
about 375 with the 31.25 ms window. The lever spends some 0.6 mC on a press that finds its gear changer, in place of 0.1, and about
7 mC on one that nobody answers, in place of 4.

## 6. Not tested

- Several levers. While one is linked, its link events may cut into the short window in which the gear changer looks for
  another.
- A phone connected at the same time, other boards, another room, range, and a lever on a bike.
- Current, on a meter.
- Private Bluetooth addresses, but for the trial in the runbook. After pairing there, the gear changer did not find the lever
  again until it was restarted. Why is not known.
- The first press after a lever's restart, as a counted run.
- A press within 4 s after the link has ended, when the end's answer was lost: the lever cannot advertise then (runbook, section 7).
