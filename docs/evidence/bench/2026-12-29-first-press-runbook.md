# Runbook: the Bluetooth lever's first press after its link has ended

Written 2026-12-29, before any run. The result goes into a record of its own beside this page.
**The run of 2026-12-30 failed. Section 7 has the cause; section 8 has the code that came of it, and the limits for
its counted run. Sections 1 to 6 are as they were before the FAIL.**

The lever ends its Bluetooth link after 20 minutes without a press. The next press advertises, the gear changer
connects, and the shift goes over the new link. On 2026-12-27 2 of 12 such presses did nothing
([record](2026-12-27-side-work.md#5-bluetooth-lever-the-first-press-after-its-link-has-ended)).

## 1. What is thought to happen

This comes from the code and a timing model. No board has confirmed it yet.

The gear changer listens for 30 ms in every 500 ms. The lever advertised at an interval it left to its Bluetooth
controller, 30 to 60 ms, and Bluetooth adds 0 to 10 ms at random each time. So a whole window can pass between two
advertisements. The next window is 500 ms later. Then the link still has to be encrypted, the service found and the
lever joined. An input that is not written within 1 s is dropped on purpose.

So **one** missed window can be enough. `tools/first_press_bench.py model` works it out for a press at any time.
`packet` is the share of advertisements inside a window that are not received:

| Advertising interval | Window | Packet loss | A window is missed | Lost, if link to first write takes 150 / 300 / 400 ms |
|---|---|---|---|---|
| 30 ms (old) | 30 ms | 0 | 16 % | 7 / 11 / 14 % |
| 60 ms (old) | 30 ms | 0 | 57 % | 35 / 45 / 49 % |
| 20 ms | 30 ms | 0 | 0.1 % | 0.03 / 0.06 / 0.07 % |
| **20 ms (new)** | **31.25 ms** | 0 | 0 | 0 |
| **20 ms (new)** | **31.25 ms** | 1 % | 0.8 % | 0.3 / 0.5 / 0.7 % |
| **20 ms (new)** | **31.25 ms** | 3 % | 2.4 % | 0.8 / 1.6 / 2.0 % |

2 of 12 is 17 %, and chance alone allows 2 to 48 %. So it fits both old rows. It is no proof of either, and those 12
presses were not spread evenly over the scan interval. Which interval the controller picks is not known. Nor is the
time from the link to the first write: the time stamps below measure it.

**The model does not promise 200 of 200.** In most windows one advertisement is heard, so one lost packet is one
missed window. The chance that 200 presses in a row all shift, with 300 ms from the link to the first write
(assumed, not yet measured):

| Packet loss | 0.3 % | 1 % | 3 % | 5 % | 10 % |
|---|---|---|---|---|---|
| All 200 shift | about 3 of 4 | 0.37 | 0.05 | 0.006 | under 0.0001 |

So a `new` run that loses a few presses in a busy room does not show that the change is wrong. It shows that the gate,
none lost, was not met.

## 2. The change under test

- The lever advertises every 20 ms, the shortest interval Bluetooth allows for this kind of advertising. **It does
  so for the whole 10 s** that it looks for its gear changer, not only for the second an input lives: changing the
  interval means stopping and starting the advertising, which can break a link that is being made, and a link made
  after that second still serves the next press. The pairing call keeps 30 to 60 ms.
- The gear changer's window is 31.25 ms, not 30. Two advertisements are at most 30 ms apart, and a packet with its
  answer takes about 0.65 ms, so one fits into every window **that the scanner gets whole**, with about 0.6 ms to
  spare. A lost packet, or a window cut short by the component's own RadiANT radio, can still make a press wait.
  That is arithmetic. Nordic's scheduling guide (NCS v3.4.3, `nrfxlib/softdevice_controller/doc/scheduling.rst`) has a
  similar figure in another setting: a scanner that shares its radio with three connections at a 43.75 ms interval, for
  which it calls a 31.0 ms window sufficient for a 20 ms (nominal) advertiser. It says nothing about ours.
- Not changed: the accept list, the addresses, the 1 s age, and the rules for a late *released*.

Estimated cost, from about 10 µC an advertisement (datasheet currents, not measured):

- A press that finds its gear changer: about 10 advertisements in place of 4 to 7, some tens of µC more.
- A press that nobody answers: 400 advertisements in 10 s, about 4 mC. The old interval (30 to 60 ms, plus 5 ms on
  average) gave 150 to 290, 1.5 to 3 mC; which one the controller picks is not known. So 1 to 2.5 mC more. 6,700 such
  presses would take 1 to 2 % more of a CR2032.
- The gear changer's receiver is on 6.25 % of the time while its lever has no link, not 6 %: some 15 µA more.

## 3. Boards and images

| Board | Runs |
|---|---|
| nRF54L15 DK (console COM11) | The lever: battery preset, with its console |
| Feather nRF52840 (USB) | The rear gear changer, RadiANT and Bluetooth |

Nobody has to press anything. The sitting erases the nRF54L15, ends every pairing of the Feather, and needs a
Feather whose image still answers `eq uf2` (or `hrm uf2`, and so on). Its gear count has to be over 2: after a front gear changer's
image the script stops and says how to set it.

The **old** arm is the branch `wip/rr-c1-old`: the commit under test with only the two values of the change set
back (the lever's interval and the gear changer's window). So both arms have the same time stamps and everything
else. The **new** arm is `wip/rr-c1`. Build each from a clean checkout, into one folder:

```powershell
# in the checkout to be tested
git worktree add --detach C:\wt_fp_old wip/rr-c1-old
C:\wt_fp_old\scripts\build_first_press.ps1 -Arm old -Out C:\wt_rr_c1\build\first_press
.\scripts\build_first_press.ps1            -Arm new -Out C:\wt_rr_c1\build\first_press
```

## 4. The runs

```powershell
$py = 'C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe'
$a = '--images','build\first_press','--out','build\first_press_run','--lock',$lock,'--holder',$name
& $py tools\first_press_bench.py dry
& $py tools\first_press_bench.py run @a old      # 80 presses, about 16 min
& $py tools\first_press_bench.py run @a new      # 200 presses, about 40 min
& $py tools\first_press_bench.py run @a long     # 3 presses, 61 min
& $py tools\first_press_bench.py judge build\first_press_run\rows.jsonl old new long   # the whole result
```

`$lock` and `$name` are as in the [side work runbook](2026-12-27-side-work-runbook.md). The script looks at the lock
again before every press, and every 60 s of the long wait. When it is gone, the script stops. A step that stops goes on
where it was when started again by its name. If it stopped in the middle of a press, that press is unknown: the step
then ends as not measured, which uses up one of its runs (section 5).

Every row says its run, its arm and the checksums of its two images, and is numbered. `judge` passes nothing when a row
is missing, double, of another run or of another build, and names the line that is cut short or blank.

For `old` and `new` the link ends after 6 s without a press, not 20 min (`rm idle 6`). Then the script waits a random
0.3 to 3.3 s, so that presses fall evenly over the scan interval, and presses for 80 ms. 2.5 s later it reads the
gear. `long` waits the real 20 minutes, with the same
image, after one press that is not counted and only makes the link.

`rm times` on the lever says when it advertised, was connected, encrypted, had found the service, had joined, wrote
the input and was answered. `eq times` on the gear changer says when its scan began and when the link came.

Each press prints one line, and its row keeps the same numbers: the scan window that made the link (1 is the first),
how far into the window, and the time from the link to the first write. **A press lost after window 2 or later** was
not heard in time; **one lost after window 1** was held up by the steps after the link. What the log cannot tell
apart is why a window went by: a lost packet, or a window that the RadiANT radio cut. The gear changer makes a link
on the first advertisement it hears and counts none, and it is not told of a window it did not get.

## 5. Limits, set before any run

| Limit | Why this one |
|---|---|
| `old`: at least 3 of 80 lost, with at least 80 presses whose end is known | The loss has to be there first. At 7 % a run shows 3 or more 93 times in 100, at 11 % 99 times. With fewer, `new` proves nothing about this fault |
| `old`: at least 4 of 5 lost presses were not heard in the first window | This tests the cause. If the link came in the first window and the press was still lost, the time went into the steps after it, and the change is the wrong one. A lost press whose window is not known counts for neither side |
| At least 95 % of the links within 35 ms of each other, and within 45 ms of a window's begin | It shows that the windows are where the model puts them: 31.25 ms wide, and 4 ms for two clocks of whole ms and the report. Where the first window starts after the scan call is not known, hence the second figure |
| `new`: 200 of 200 ran | None in 200 means a loss under 1.5 % (95 % sure) |
| `new`: none ran twice, none the wrong way, none more than 1.3 s after its press | An input older than 1 s must not shift. 0.3 s for the write and for reading two clocks. A shift seen after the gear was read counts for the press before |
| `long`: 3 of 3 ran, by the same rules | The real wait. Three presses only show that nothing special happens there |
| `new`, `long`: no press with an unknown end | It could hide a loss. Unknown: a board did not say, the lever did not count the press, a time stamp of the link or of the write is missing, the shift seems to begin before its link, the gear does not fit between two looks, or the step stopped in the middle of the press. The step ends there, as not measured |

**What counts as a first press.** The lever numbers a press only when it has no link, and clears its time stamps then.
So a new number with a link and a write stamped after it is a first press. A press without a number may have had a
link, or came while the lever still advertised for an earlier one.
One that shifted without those stamps cannot be shown to be a first press either: both are unknown. A press that has a
number and did not shift is lost, with or without a link.

**Repeats.** The script holds to these. A `new` or `long` step that ends only with a press unknown (nothing lost, twice
or late) is *not measured*. Started again by its name, it begins at press 1: at most **3 runs in all**. If the third has
an unknown press too, the result is *not measured* and the reason for the unknown ones is looked for first. A run with a
press lost, twice or late is a FAIL: it stays in the rows, the verdict stays FAIL, and the step is not run again to get a
pass. It is reported. Only changed firmware, and so new images, may be tried after it, with another `--out`. The script knows
only its own folder: the same images with a new `--out` after a FAIL are against this rule. Keep every folder, and name
each one in the record. `old` goes on
past up to 4 unknown presses, which others replace. With more it ends as not measured, and the same 3 runs hold for it.
A step that passed is not run again either.

Exit code: 0 all held, 1 one broken, 2 not measured. A step that was asked for and counted no press is not measured.

## 6. What the result says

| Seen | Then |
|---|---|
| `old` loses, not heard in the first window; `new` 200 of 200 | Confirmed |
| `old` loses, but heard in the first window | The cause is wrong. The steps say where the time goes |
| `old` loses fewer than 3 | Not reproduced. Do not call the fault fixed |
| `new` loses a few, each after one missed window | Lost packets (section 1) or cut windows, which the log cannot tell apart. The share of missed windows measures the two together. Either more advertisements have to fall into a window (45 ms: about a third of the loss, for half as much scan current again), or directed advertising (0 of 300 lost with 7.5 ms windows on [2026-12-16](2026-12-16-act-forward.md#scanning-more-slowly-for-a-closed-link)), which does without the accept list. Both are the owner's to decide |
| `new` loses with no missed window | Another fault. Read the steps |

Not covered: other boards, several levers, a phone connected at the same time, and current.

## 7. After the FAIL of 2026-12-30

`old` lost 16 of 80. `new` lost 5 of 27 and stopped at a press with an unknown end. That FAIL stands. The change of
section 2 is right, but it was not the main cause.

**The cause**, from the logs and from exploratory runs the same day (nRF54L15 DK and Feather, one room, not counted):

| What | Finding |
|---|---|
| Windows go by | Lost packets. With the gear changer's RadiANT radio left out, a plain scan of 31.25 ms still heard nothing of the lever in 82 of 340 windows (24 %), and 16 % of single advertisements were lost at -60 dBm. One or two fall into a window. Section 1 allowed for 3 % |
| The RadiANT radio | It cuts a plain scan badly: 76 of 320 such windows heard something, in place of 258 of 340. The scan that makes links is cut far less, if at all: 27 of 182 windows gave no link with the radio, 3 of 43 without. That can be chance (one-sided 0.12), and is not settled. Nordic's guide ranks that scan above the time slots that RadiANT uses |
| Links begun and not made | 12 in 319 links with RadiANT, none in 40 without. The next link came 47 to 610 ms after. Why it can take that long is not known |
| "Links after 10 s" | Not late links. The lever ends its link, the gear changer's answer is lost, and the lever's side lives on until its 4 s run out. `rm status` says idle meanwhile. A press then cannot advertise and is not numbered. Seen in both boards' stamps: the two ends 3.6 to 4.1 s apart in 19 of about 230, and as often without RadiANT (4 of 40). On a bike it needs a press within 4 s after the 20 minutes |
| Link to first write | 430 ms (P50), of which 292 to find the service again on every link |

**The change.** The lever keeps the Control Point's handles of its component in RAM (48 bytes), with the component's
Database Hash. On the next link it reads the hash, and uses the handles if it is the same. If not, or if the
component has none, or refuses the handles, it looks for them as before. The first link after a restart always looks.

**What it can do.** A link has to come within about 700 ms, not 570: the way to the first write takes 302 ms (P50), and
presses linked after 715 and 727 ms were lost. One missed window costs 500 ms, so more than half of the presses with one
missed window are still lost. This code lost **6 of 64 (9 %; 95 % sure: 3.5 to 19 %)** in the exploratory run below, not 0.
(4 of 64 in the other run were with a further change that was taken out again.) Only more chances to be heard within
that time can bring it near 0. That is the owner's decision (section 6).

Exploratory runs with it, never counted as evidence for a limit:

| Gear changer's scan | Lost | Link after the press, P50 / P95 / max ms | Link to first write, P50 / P95 / max ms |
|---|---|---|---|
| 31.25 ms in every 500 (this code) | 6 of 64 | 284 / 822 / 1084 | 302 / 354 / 400 |
| The same, and 30 ms in every 60 for 1 s after a link not made (taken out again) | 4 of 64 | 262 / 749 / 1026 | 264 / 313 / 331 |
| 31.25 ms in every 220 (not in this code) | 0 of 64 | 136 / 271 / 433 | 276 / 318 / 355 |
| 31.25 ms in every 500, no RadiANT radio | 2 of 40 | 278 / 555 / 972 | 235 / 273 / 287 |

### The counted run that was planned for it

**It was not made: section 8 took its place, with other limits.**

Images of `build_first_press.ps1 -Arm new` from the commit under test, a new `--out`, and
`first_press_bench.py run @a fix`: 200 presses, about 35 min. The step waits until the lever's link is really down, then
0.3 to 3.3 s. It has the rules of `new` in section 5, but for these limits, set before the run:

| Limit | Why this one |
|---|---|
| At most 24 of 200 lost or not known (12 %) | The exploratory run of this code lost 6 of 64 (9 %). At a true loss of 9 % a run holds this 94 times in 100, at 10 % 86 times, at the 20 % of `old` less than once. That 20 % (16 of 80) is of an earlier run: no old code runs in the same session, and the room changes, so a pass is no proof that the change made the difference. **Nor does it show that the fault is gone** |
| None twice, none the wrong way, none more than 1.3 s after its press | As in section 5 |
| At most 4 presses with an unknown end, replaced by others | As `old`. Each also counts as a lost one in the first limit: it can be one |
| The lever says whether its link is up or down | An image without the change does not say it. The step stops there |
| At least 95 % of the links within 35 ms of each other in the scan interval | As section 5, without its second figure: the first window began 30 to 90 ms after the scan call, by build, and 45 was a guess |

If the owner chooses a way to more chances, that code gets its own run and a limit of its own: **at most 2 of 200 lost**.
At a true loss of 0.4 % a run holds this 95 times in 100, at 3 % 6 times. In `tools/first_press_bench.py` that is
`LOST_MOST["fix"] = 2`, to be set and committed before the run.

## 8. Directed advertising

The owner chose it on 2026-12-30.

**The code.** A press with no link starts directed advertising at high duty: an advertisement that names the component,
at least every 3.75 ms on each of the three channels. So one, mostly two, fall into a window of 7.5 ms, and the gear
changer listens for 7.5 ms in every 500, in place of 31.25. The controller ends such advertising after 1.28 s; an input lives 1 s. Then the
lever advertises undirected, as before, for the rest of the 10 s. A press made meanwhile gets directed advertising
again. The pairing call is as it was. Only the component joined is ever named, so a second bond, which exists only
during a call, does not matter.

**Addresses and lists**, from the open sources of the Zephyr host and controller in NCS v3.4.3 (the text of the Core
specification could not be read for this):

| Question | Answer |
|---|---|
| The lever's accept list | Not used by directed advertising (`lll_adv.c`: "filter policy shall be ignored"). Only the device that it names may answer, which is as strict |
| The gear changer's accept list | Used as before: the advertiser has to be on it, and the advertisement has to name this gear changer |
| Private (resolvable) addresses | Neither product image uses them: `CONFIG_BT_PRIVACY` is off, so both sides show their fixed identity address. That is as it was before this change |
| A component that did use one | The lever would name its identity address, which such a component may not take. It then finds the lever after 1.28 s, and that press is lost. To name a private address the lever needs `BT_LE_ADV_OPT_DIR_ADDR_RPA`, and has to read the component's Central Address Resolution characteristic first |

### Exploratory runs, 2026-12-30

nRF54L15 DK and Feather, one room, not counted. Blocks of 30 presses, the two arms in turn, both boards flashed for
each block, and the first press after a flash not counted. The control is section 7's code with its review fixes.

| | Control: 31.25 ms, undirected | 7.5 ms, directed |
|---|---|---|
| Lost | 32 of 180 (18 %) | **1 of 180 (0.6 %; 95 % sure: under 3.1 %)** |
| Lost in each block | 3, 4, 7, 5, 8, 5 | 0, 0, 0, 0, 0, 1 |
| Twice, the wrong way, late, not known | 0 | 0 |
| Advertising to link, P50 / P95 / max ms | 350 / 1019 / 1915 | 208 / 467 / 844 |
| Links after more than 500 ms | 50 | 1 |
| Link to first write, P50 / P95 / max ms | 333 / 384 / 400 | 331 / 378 / 700 |

The one lost press had missed one window: its link came after 844 ms. The control lost more than the same code had
earlier that day (6 of 64), so the room changes, and only runs side by side can be compared.

**The first press after a flash, which the table leaves out, was lost in 1 of 6 blocks in each arm.** After a restart the
lever looks for the component's handles once, which makes the way to the first write longer. So directed advertising
does not show a gain there.

| Other pairs | Lost | |
|---|---|---|
| This lever, the gear changer of before (undirected, 30 ms windows) | 0 of 25 | Links after 470 ms at most |
| The lever of before (undirected at 30 to 60 ms), this gear changer | 21 of 25, 1 not known | It linked 22 times for its 27 calls and presses, the pairing included. So a pair still links, mostly after the press has expired, and the next press then goes over the link. At least 5 found no link in their 10 s |
| Trial build: private addresses on both sides, and the option above | 1 of 40, linked after 453 ms and then held up | Links after 697 ms at most, so all by directed advertising: it works with private addresses and the gear changer's accept list. Not run side by side with another arm |

- **A lever of before needs its update together with the gear changer.** No release has this lever yet (v1.3.0 has none).
- The trial build found two things that have nothing to do with directed advertising, and that a product which turns
  privacy on has to solve first: the gear changer crashes until `CONFIG_BT_TX_PROCESSOR_STACK_SIZE` is raised (768 bytes
  are too few), and after the pairing it did not find the lever again until it was restarted, not even by its undirected
  advertising. Why is not known.
- **Left out of the tables above** (lost, of the presses made): a short first try of the two arms, control 1 of 6 and
  directed 0 of 6; a check at the end of the day, 0 of 3; and of the trial with private addresses the first tries, 8 of 8
  lost, one that made no counted press at all, and at least 3 presses made to find the cause before the 40.
- **Several levers are not covered.** While one lever is linked, its link events come every 7.5 ms and may cut into the
  7.5 ms window in which the gear changer looks for a second one. This is suspected and was not tested.

**Current, calculated and not measured.** The gear changer's receiver is on 1.5 % of the time while no lever is linked:
about 90 µA in place of 375. The lever, at about 10 µC an advertisement (section 2): some 0.6 mC for a press that finds
its gear changer in 208 ms, in place of 0.1, and about 7 mC for one that nobody answers, in place of 4. A CR2032 has some
800,000 mC.

### The counted run

Images of `build_first_press.ps1 -Arm new` from the commit under test, a new `--out`, and
`first_press_bench.py run @a fix`: 200 presses, about 35 min. One press before them, not counted, makes the first link:
after a restart the lever looks for the component's handles once. These limits were set after the exploratory runs and
before the counted one:

| Limit | Why this one |
|---|---|
| **At most 2 of 200 lost or not known** | Set in section 7, before this code was written. At a true loss of 0.4 % a run holds it 95 times in 100, at 1 % 68 times, at 3 % 6 times |
| None twice, none the wrong way, none more than 1.3 s after its press | As in section 5 |
| 200 presses with a known end; at most 2 not known are replaced by others | Each counts as a lost one in the first limit |
| The lever says whether its link is up or down | An image without section 7's change does not say it. The step stops there |
| At least 95 % of the links within 12 ms of the one before or after, in the scan interval | The window is 7.5 ms, and 4 ms are for the clocks. The windows drift by some ms in 30 presses and jumped once, by 65 ms, so not all links of a run lie together. 180 of 180 held this in the exploratory runs; links at any time would do so 1 time in 10 |

A FAIL stands, as in section 5. The step `long` (the real 20 minutes, 3 presses) follows it.
