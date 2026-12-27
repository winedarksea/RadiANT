# The side work of 2026-12-26 on the boards: one sitting

**The unattended part ran on 2026-12-27: [result](2026-12-27-side-work.md).** One script does it, step after
step: `tools/side_bench.py`. Its dry run and `tools/test_side_bench.py` check the steps and the limits on invented boards.

43 minutes need nobody. After that comes one visit of the owner, about 11 minutes.

## 1. Before

| Board | Is |
|---|---|
| Feather, Pro Micro (nRF52840, USB) | The boards under test. In each radio step one runs the old code and one the new, at once, and then they swap: so neither the room nor the board decides |
| nRF54L15 DK (COM10, COM11) | ANT stick on a UART, light, lever |
| nRF5340 DK, network core (COM5) | A second ANT stick. The script restores that image if it is not on it |
| Garmin stick `006` | Sender, listener and clock |

1. Merge everything first: `wip/sp-radio`, `wip/sp-small`, `wip/sp-offset` (the boards' own clocks,
   which the lever step reads) and `wip/sp-levbat`. The build script refuses a commit without them.
2. Build, 26 images, three at a time. Old is `063d47f0`, the last commit before the three radio changes.
   Each image says its own name and commit, and the sitting refuses images of more than one new commit:
   after `-Only` with another commit, build all again.

   ```powershell
   .\scripts\build_side_bench.ps1 -DryRun -New HEAD  # the rows, and whether each file is there; writes nothing
   .\scripts\build_side_bench.ps1 -New HEAD          # build\side_bench, with IMAGES
   ```
3. Take the bench lock, clear the air on 2457 MHz, close every serial terminal.
4. ```powershell
   $py = 'C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe'
   $a = '--images','build\side_bench','--out','build\side_run','--lock',$lock,'--holder',$name
   & $py tools\side_bench.py dry
   & $py tools\side_bench.py run @a --near-hex C:\wt_lr_bench\build\img\n53_net_before_20261226.hex
   ```

`$lock` is the bench lock and `$name` a text in it that says it is yours. The lock of another name, or
one of another session beside it, ends the script before it opens a port.

The same command once more goes on with what has not ended. A step that had ended runs again only by its name.

The sitting ends the pairings on these boards, and erases the nRF54L15.

## 2. The steps

In this order each board is flashed as seldom as possible. A flash takes 30 s over USB and 14 s with
J-Link. Minutes are from the dry run, which counts the times seen on 2026-12-26.

| Step | Min | For | What runs |
|---|---|---|---|
| `uart` | 1.3 | UART (h), grid (b) | nRF54L15, old then new: 15 s of 400 requests a second, on a line that carries 288 answers; then a plain 120 Hz master for 5 s |
| `matter` | 0.4 | fault mode 2 (h) | nRF54L15, erased: its console while it starts |
| `light` | 2.0 | number (e), size (f) | nRF54L15: flashed, flashed again, erased and flashed. Feather: flashed twice. Each then obeys *connect, mode 6, off* |
| `idle` | 2.5 | P5 (g) | The battery lever, paired, without a console: 200 looks over the debug probe |
| `ends` | 3.0 | P5 (g) | The gear changer goes away, comes and goes again; then a button held for 75 s |
| `press` | 8.6 | P6 (g) | 240 presses in 8 blocks, plain and battery lever, in the order A B B A, with the channel still open and from sleep |
| `ble` | 2.4 | P5 step 6 (g) | The Bluetooth battery lever, its 20 minutes cut to 30 s, three times |
| `trim` | 5.9 | trim (d) | Front gear changers on the Feather (beside Bluetooth) and the Pro Micro (without; that image first runs on the Feather). The nRF5340's stick sends each 20 trims, 6.5 s apart, while the nRF54L15 hears every beacon. Then a restart 7 s after a trim, and one at once |
| `radio ble` | 8.7 | windows (a), grid (b), dongle (f) | Both dongles beside Bluetooth. 10 openings; 120 Hz master, 5 s; eight senders tracked for 60 s, with `0xF7` page 3 before and after; two masters each for 60 s with acknowledged data both ways and bursts of 8. Then the swap, and again |
| `radio direct` | 8.0 | the same | The same without Bluetooth |
| `strap` | 6.1 | strap (c) | **Owner.** Both dongles follow the strap for 150 s, swap, 150 s |
| `ti` | 4.0 | windows on TI (a) | **Owner plugs it in.** Old then new, the Feather beside it as the control |

Longer than a minute, and why: `press`, as fewer presses do not show a few milliseconds; `trim`, as a
trim is stored only 5 s later, and about one in 18 stores erases a page; `strap`, as the old code
searches only about once in two requests.

## 3. Limits, set before any run

| Limit | Why this one |
|---|---|
| UART, new: no broken frame, and at least 200 answers a second | Whole or not at all is what was promised. Fewer answers, and the line was not full: no result. If the old code cuts none either, it is "no harm seen" and no proof |
| New grid within ±60 ppm of the stick's clock; the old one 80 to 160 ppm faster than the new (nRF54L15: 180 to 300) | Two crystals make up to 60. 1 µs a slot is 120 ppm, and 240 on the nRF54L15. If the old code is not fast, the check sees nothing: no result |
| Page 3, new: posted = ok + empty + error, ±1 | Every window has to end one way. One can be open at a reading. If the old code loses none either: no proof |
| Reception: not over 1 point less, by more than chance (99 %) | Two minutes a code show 0.7 points at 120 Hz and 1.5 at 4 Hz. TI: 2 points, as its codes run one after the other. The count begins when every sender is heard, after 5 s at least and 20 s at most. A sender that one board has not heard by then in one half counts in neither, and under 4 of the 7 slow ones there is no result |
| Two masters: not over 5 points more failures, chance under 1 in 1000 | About 320 transfers of each kind and code. 10 points more are found nine times in ten |
| 10 of 10 openings answered at once | A repeat of an active USB configuration lost 9 of 10 on Linux. Windows never did, so this shows no harm and proves nothing |
| Trims: all run, kept after 7 s, the older one back after a restart at once | What the page says |
| No more than 150 ms without a beacon | One erase stops the CPU for 85 ms, and the search after it. A held button is given up after 300 ms |
| Server started with the store refused | Before, the start failed |
| Light: one number each, two boards differ, both obey | It comes from the chip |
| Lever at rest: crystal on in at most 2 % of the looks, at most one wake a second | One short wake every 5 s is planned |
| Radio closed 10 s after a press with nobody there, 20 s after a rejoin that was cut off, by 66 s into a held button | P5: 10 s, 20 s, and 60 s + 3 s linger, and the time between two looks. It counts only when the press was seen to open the radio, and is no result when the limit falls between the last look that saw it open and the first that saw it closed |
| Press: P50 and P95 not over 2 ms later, none lost more, by more than chance (1 %) | P6. 60 presses a kind find 3 ms three times in four, 4 ms nineteen in twenty (P95: six in seven). 2 ms alone would pass more often than not. A press that a board did not tell about is left out, and at least 30 of a kind have to be left |
| Bluetooth lever: link ends each time, at least 2 of 3 presses after it shift | One press lost of three can be ordinary loss. A shift after more than 2.5 s is written down as late, not as lost |
| Strap: searches at most a third of the old ones | The model says 1 in 23 requests instead of 12 in 22. Under 5 searches with the old code, or a difference that chance explains: no result |

Changed after these limits were set, and before any run: the wait before a count was 5 s for all, and
is now 5 to 20 s. One stick searches for eight senders one after the other, and a search that takes
longer is no loss of reception. Also changed then, no number of the table among them:

- `track`, `ti`, `masters`: a sender or channel that was not heard before the count starts is left
  out of both halves. Fewer than 4 of the slow senders: no result.
- `ends`: no result when the radio was never seen to open, or closed between two looks around the
  limit. A closing that was not seen used to be a `FAIL`.
- `ble`: the 2.5 s of the table. A shift later than that used to be lost; this is the one change that
  is looser. More than one press lost or unread: no result.
- `trim`: "at once" is compared with the value held just before that trim, in up to 3 tries. A
  value of 0 before the restart, or a missing counter of `windows`: no result.
- `press`, `strap`: they too are run once more after a lone `FAIL` (below).

Changed during the sitting, no limit among them:

- The name check after a flash asks again when the start of the name was lost. A Feather that had
  just come up answered `t_feather.6153c1a6`, and the first `trim` stopped there.
- `idle`: the counters in the image are written once a second, and each time wakes the CPU. So the
  limit of one wake a second could not be held by any lever. The first run was a `FAIL` with 1.22 a
  second: 73 in 60 s, 60 of them the counters' own. These are now taken off, by the counters'
  sequence number, and `idle` is run again. Both results are reported.
- `radio ble`: 20.0 s after it was flashed over a gear changer, each dongle dropped off USB once, one
  with the old and one with the new code. The watchdog of the image before runs on through a software
  reset on an nRF52, and a dongle does not feed it (`apps/common/Kconfig.restart`). The script now
  waits for it.
- `radio ble`: the images got the options that a gear changer has beside Bluetooth
  (`RADIANT_GATE_MPSL_EXTEND`, `_TX_GROW`, `_ADAPTIVE_LEAD`, `_ADAPTIVE_LEAD_RX`), old and new alike.
  Without them the dongles heard 24 % at 120 Hz, a stick heard 143 of 600 of their beacons, and all 576
  bursts failed, with both codes. The whole step is run again with these images.
- `trim` runs after `ble`. Its front image leaves the Feather a gear count of 2, and the rear image that
  followed refused every shift (gear 4 of 2): three runs of `ble` were `FAIL` with 0 of 18 presses. The
  script now stops at such a count. The count was set to 12 again as a configuration app does, over the air.
- `masters`: more than 90 % failed with both codes is now no result. It used to be a `PASS`.

**Added after two runs of `radio ble`, before the extra one:** both passed `masters`, but together all three
kinds of transfer failed a little more often with the new code (bursts 19 to 26 %, acknowledged data to
the master 39 to 44 %, from it 17 to 20 %). The failures come in clusters by channel,
which the limit's chance does not know. So `masters` alone runs in 8 more halves, the codes in the order
A B B A A B B A over the two boards. Each half and board gives one share of failures for each kind. The new code
is worse if for any kind the mean of the 8 paired differences (new less old in one half) is over 5
points and a t test says less than 1 % chance. The two earlier runs do not count in it.

Exit code: 0 all held, 1 one broken, 2 something not measured. Of 300 dry sittings
with good boards 5 broke a limit by luck (`track` 2, `press` 2, `strap` 1), and 7 saw too few searches of
the strap. So a `FAIL` of `track`, `press`, `strap` or `masters` that stands alone is run once more, by
name, and both results are reported; `all.jsonl` keeps the first.

`light`, `trim`, `opens` and `matter` say `FAIL` also when only a reply, a log line or the PC's
tool was lost. So such a `FAIL` is looked up in `console.log` and `flash.log` first. If they show that
nothing wrong was measured, the step is run once more, and both results are reported with the reason.

## 4. The owner: one visit, about 11 minutes

Everything else has ended before, and the boards are ready.

1. Plug the CC26x2 LaunchPad into this PC. The debug probe's driver is there already.
2. Put on strap #11625, start the watch in an activity that uses it, and stay within 2 m of the
   boards. The coordinator starts `run @a strap`.
3. Keep both on for **7 minutes**, until the script says that the step has ended. The watch must
   stay in the activity: it is what asks the strap for pages.
4. Then `run @a ti` takes 4 minutes and needs nobody.

With no USB port left for the Feather, `--no-feather` before the step's name puts the nRF54L15 in its place for
`strap` and the Pro Micro for `ti`. The limits stay (added 2026-12-27, before either step had run).

Only if wanted, by hand: the Feather, with a `next.conf` image, into the Linux machine, for tools that
open a dongle twice. Windows never had that fault, so the 10 openings here only show no harm.

## 5. What this sitting cannot show

- **Erratum 191.** Its workaround runs only with the long-range coded radio, and no image of ours
  that can be flashed back over USB has that.
- **The UART stall itself.** A frame was cut only when the line stood still for a second. The
  DK has no flow control to stop it with. The emulated UART test covers it; here only a full line.
- **A full erase of an nRF52840 light.** The Feather has no debug probe here.
- **Fault mode 2 to its end:** commission, reboot, flash without the fault. It needs the Matter bench on the
  Linux machine. Here only the first start, without a fabric.
- **The lever over time:** the press after an hour, 20 minutes of a Bluetooth link, and a real button.
- **Current.** The probe shows that the crystal is off and how often the CPU wakes, and the
  estimate adds datasheet values. A meter would give the level at rest against the 10 µA of P5, the charge of a
  press, the pull-up under a held button, and all that a counter does not see: the board, the light, a
  peripheral left on. **P5 stays open until then.**

## 6. If something stops

- A step that stops is written down as *not measured*, and the next one runs. Start it again by its
  name, and it goes on with what is missing: `press` with the next press, a radio step with the next part.
- After new images the step begins again: parts of two builds are never judged together.
- After `trim` the Feather keeps a gear count of 2, and a lever step stops there ("gear 4 of 2"). Open its
  window with `eq pair app`, then `tools/ant_component_control.py --kind gear_changer --device <its number>
  --port COM5 pair:app set_parameter:16,12`.
- One answer of a board that does not come costs a press at most.
- Ctrl+C ends the sitting: a flash that runs ends first, then every stick is reset and closed.
- The Pro Micro has no button. It gets an image only after the Feather has run the very same kind, has
  said so, and has gone into its bootloader when asked. The script refuses otherwise.
- "needs a double-tap on RESET": the board was asked three times and its drive did not come. The Pro
  Micro's first flash is the one that may end so: it depends on the image that is on it now. Nothing was written.
- A copy to a drive is tried twice. After that the board waits in its bootloader, and the next step
  that needs it copies again.
- The nRF5340's network core is flashed with `nrfutil` only, the nRF54L15 with the guarded script.
- `flash.log` and `console.log` beside `rows.jsonl` have every word of the tools and boards.
- Afterwards the Feather and the Pro Micro hold a dongle image that takes the next flash over USB.
  Remove the worktrees with `git worktree remove C:\wt_sb_old` and `C:\wt_sb_new`.
