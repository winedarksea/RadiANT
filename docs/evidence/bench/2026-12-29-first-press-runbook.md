# Runbook: the Bluetooth lever's first press after its link has ended

Written 2026-12-29, before any run. The result goes into a record of its own beside this page.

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
missed window. At 1 % packet loss 200 presses in a row all shift in only about 1 try of 3; at 0.3 % about 3 of 4.

## 2. The change under test

- The lever advertises every 20 ms, the shortest interval Bluetooth allows for this kind of advertising, for the
  10 s it looks for its gear changer. The pairing call keeps 30 to 60 ms.
- The gear changer's window is 31.25 ms, not 30. Two advertisements are at most 30 ms apart, and the packet and the
  answer have to fit too. Nordic's scheduling guide names 31.0 ms for this case.
- Not changed: the accept list, the addresses, the 1 s age, and the rules for a late *released*.

Estimated cost, from about 10 µC an advertisement (datasheet currents, not measured): a press that finds its gear
changer costs about the same as before, 10 advertisements. One that finds nobody costs about 4 mC, not 3 mC. 6,700
of those would take 1 % more of a CR2032. The gear changer's receiver is on 6.25 % of the time while its lever has no
link, not 6 %: some 15 µA more.

## 3. Boards and images

| Board | Runs |
|---|---|
| nRF54L15 DK (console COM11) | The lever: battery preset, with its console |
| Feather nRF52840 (USB) | The rear gear changer, RadiANT and Bluetooth |

Nobody has to press anything. The sitting erases the nRF54L15, ends every pairing of the Feather, and needs a
Feather whose image still answers `eq uf2` (or `hrm uf2`, and so on). Its gear count has to be over 2: after a front gear changer's
image the script stops and says how to set it.

The old arm is the commit with only the time stamps, the new arm the commit to be tested. Build each from a clean
checkout, into one folder:

```powershell
# in the checkout to be tested
git worktree add --detach C:\wt_fp_old 6521bd88
C:\wt_fp_old\scripts\build_first_press.ps1 -Arm old -Out C:\wt_rr_c1\build\first_press
.\scripts\build_first_press.ps1            -Arm new -Out C:\wt_rr_c1\build\first_press
```

`6521bd88` is the commit named "Bluetooth lever: time stamps for a first press, and a bench for it".

## 4. The runs

```powershell
$py = 'C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe'
$a = '--images','build\first_press','--out','build\first_press_run','--lock',$lock,'--holder',$name
& $py tools\first_press_bench.py dry
& $py tools\first_press_bench.py run @a old      # 80 presses, about 16 min
& $py tools\first_press_bench.py run @a new      # 200 presses, about 40 min
& $py tools\first_press_bench.py run @a long     # 3 presses, 61 min
```

`$lock` and `$name` are as in the [side work runbook](2026-12-27-side-work-runbook.md). A step that stops goes on
where it was when started again by its name.

For `old` and `new` the link ends after 6 s without a press, not 20 min (`rm idle 6`). Then the script waits a random
0.3 to 3.3 s, so that presses fall evenly over the scan interval, and presses for 80 ms. 2.5 s later it reads the
gear. `long` waits the real 20 minutes, with the same
image, after one press that is not counted and only makes the link.

`rm times` on the lever says when it advertised, was connected, encrypted, had found the service, had joined, wrote
the input and was answered. `eq times` on the gear changer says when its scan began and when the link came.

## 5. Limits, set before any run

| Limit | Why this one |
|---|---|
| `old`: at least 3 of 80 lost | The loss has to be there first. At 7 % a run shows 3 or more 93 times in 100, at 11 % 99 times. With fewer, `new` proves nothing about this fault |
| `old`: at least 4 of 5 lost presses were not heard in the first window | This tests the cause. If the link came in the first window and the press was still lost, the time went into the steps after it, and the change is the wrong one |
| At least 95 % of the links are made within 45 ms of a window's begin | It shows that the windows are where the model puts them. 31 ms, and time for the report |
| `new`: 200 of 200 ran | None in 200 means a loss under 1.5 % (95 % sure) |
| `new`: none ran twice, none the wrong way, none more than 1.3 s after its press | An input older than 1 s must not shift. 0.3 s for the write and for reading two clocks. A shift seen after the gear was read counts for the press before |
| `long`: 3 of 3 ran, by the same rules | The real wait. Three presses only show that nothing special happens there |
| At most 4 presses not read, else no result | One could hide a loss. They are replaced by others, and reported |

Exit code: 0 all held, 1 one broken, 2 not measured. A failed run is not repeated to get a pass. It is reported, and
a new run needs a new change or a new reason written here.

## 6. What the result says

| Seen | Then |
|---|---|
| `old` loses, not heard in the first window; `new` 200 of 200 | Confirmed |
| `old` loses, but heard in the first window | The cause is wrong. The steps say where the time goes |
| `old` loses fewer than 3 | Not reproduced. Do not call the fault fixed |
| `new` loses a few, each after one missed window | Packet loss, section 1. The share of missed windows measures it. Either more advertisements have to fall into a window (45 ms: about a third of the loss, for half as much scan current again), or directed advertising (0 of 300 lost with 7.5 ms windows on [2026-12-16](2026-12-16-act-forward.md#scanning-more-slowly-for-a-closed-link)), which does without the accept list. Both are the owner's to decide |
| `new` loses with no missed window | Another fault. Read the steps |

Not covered: other boards, several levers, a phone connected at the same time, and current.
