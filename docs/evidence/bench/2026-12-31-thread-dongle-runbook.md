# Thread dongle with ADR 0021 decisions 14 and 15: runbook

Written before any run, so the limits below are fixed. Results go in a dated
record next to this file, failures included. A limit changed later is changed
here first, with its reason, and the old result stays on record.

Owner ruling 99 (2026-12-22): the Thread dongle must be bench-tested with
[ADR 0021](../../decisions.md) decisions 14 and 15 before any release. No record
of such a run was found, so 1.4.0 waits for this one.

**Changed on 2026-12-31, after two runs and before the third.** Run 1 ended at its first
radio part with nothing measured. Run 2 is a **FAIL** by the limits it was started with,
and stays one. It showed four mistakes in this plan, corrected below:

1. **The control was the wrong part.** Decision 14 changed bursts (and messages on a
   secured channel). A single acknowledged message already waited for its master's frame
   before it: the old image answered 224 of 233 openers (96.1 %) in `mixed`. The
   control is now `burst`, with a burst image from before decision 14.
2. **A single message waits for 3 of the master's slots, not 16**
   (`RADIANT_API_ACK_OPENER_PERIODS`, older than decision 14). With a master that opens in
   half of its slots at random, one in eight meets three openers and is given up. Run 2
   missed the 90 % limit by that: 245 of 274 (89.4 %), with 23 of the 29 failures given up so.
   The limit stays 90 %, of the messages that had a chance. One that fails before its
   full wait always counts.
3. **The room in `master`.** The dongle, as a master, books the slot after an exchange
   before its host can write and sends the last payload again (Rev 5.1 p. 109). The tool
   took the numbers that were never sent for slots the listener lost (30 %). It now
   counts slots in which the listener heard no frame.
4. **The tool's own reset of the dongle.** The dongle's own channels come back 1 s after a
   host's reset, and a strap is stale after 2 s without a frame. Marks within 5 s of a
   reset are now reported apart; later ones still fail the part. It is older than decision
   14: 3 of 12 resets gave a mark on the image from before it, and 3 of 12 on the new one.
5. **The simulated strap is off the air for the burst parts.** Found after run 2, where 182
   of 187 bursts to the dongle failed: with one tracked sensor beside the link nearly every
   burst of several packets **to** the dongle fails, on the image from before decision 14
   as well (1 of 66 got through, against 52 of 61 without the strap; new image 2 of 61).
   Single messages are not affected. It is a fault of its own, in images with
   `CONFIG_RADIANT_GATE_MPSL_EXTEND` only, which no released image has. See `TODO.md`.

Added after a review of the tool, each of them stricter: messages the dongle's stack
refused are judged (they were dropped), its acknowledged messages are compared with what
the master's stick received, the strap must be seen tracked in `track`, a subscription
without a report fails, a crash while commissioning fails, and the time limit there is for
one attempt, whose number is printed. In `burst` a stalled packet (1 s without a buffer)
counts as refused and not as a full queue. A median signal strength is printed for the
dongle and the listener.

**Changed on 2026-12-31, after the control of run 3 and before its repeat: the control
lasts 20 minutes, not 4.** In run 3 it answered 0 of 15 openers while a message waited.
That is the fault, but fewer than the 50 openers asked for, so the part is "not
measured". The cause is the fault itself: without decision 14 a burst does not wait, it
goes out into the next slot, so an opener seldom meets one (15 in 4 minutes, against 99
on the new image). The limit (30 %) and the 50 openers stay. Only the control is
repeated, by its name, with `--seconds 1200`; run 3's other parts stand as they are.

**The same again, before a second repeat: 45 minutes.** The 20 minutes gave 0 of 40, still
not 50; about 2 openers a minute meet a burst there, not the 4 counted on. Nothing else
changes, and all three readings go in the record.

Tool: `tools/thread_dongle_bench.py`. Images: `scripts/build_thread_bench.ps1`.
The judge and the link's programs are tested without hardware in
`tools/test_thread_dongle_bench.py`.

## What the decisions can break here

**Decision 14** is in the shared core and in every image, with no option. When the
dongle is a slave and has a message of its own, that message now waits for the
master's frame. If that frame opens an exchange, the dongle answers it first and
sends its own in a later slot, after at most 16. What could go wrong beside Thread:

| Risk | Shown by |
|---|---|
| The master's exchange still goes unanswered, because Thread took the radio time of the answer or of the wait | `mixed`: openers answered while a message waits, against openers with none waiting |
| The dongle's own message is lost or comes far too late | `mixed`: its own messages acknowledged |
| A master that opens in **every** slot holds the message for ever, or the host never hears of it | `every`: an end within 17 slots |
| The wait goes on when Thread is lost and searches | `outage`: the same limit while the border router is away |
| The longer listening costs Thread its messages, or the reverse | pings and the attached state in all parts; slots lost in `track` and `mixed` |
| A burst's first packet waits the same way: **this is what decision 14 changed** | `burst`, on its own image (below), against the same image from before it |

The Matter bridge itself sends only for running dynamics
(`CONFIG_ANT_DONGLE_RD_REQUEST`, off by default). Everything else is sent by a host
on the ANT wire, and that is how this test sends.

**Decision 15** (a shorter lead before a master's own slot) is **not in the Thread
dongle**. It is compiled only with `CONFIG_RADIANT_GATE_MPSL_ADAPTIVE_LEAD`. Only
`apps/equipment` and the `bench_ble` configuration set that; without it
`API_OWN_SLOT_LEAD_US` in `radiant/src/ant_api/radiant_ant.c` is the backend's fixed
lead, as before. Two checks, neither on air:

- the build script refuses a Thread image whose `.config` has the option;
- it builds one Thread image from the commit before decision 15 (`cebdacdd`) and
  one from decision 15 (`bdb16f1b`), in the same folder. Done on 2026-12-31: both have
  315,616 bytes and differ in 3, all in the text of the build time. The code is equal.

The dongle can still be a **master**, when a host opens such a channel. The part
`master` shows that this works beside Thread. It does not test decision 15.

## Images

nRF54L15 DK, NCS v3.4.3, commit `a3f156e1`. Its firmware is that of `63e985f2`; it
only adds the build script. Each image says `tb-<name>.<commit>` in its boot line, and
the tool goes on only when it reads the right one. Files and `IMAGES` are in
`build/tb`, not in git.

| Image | What it is | SHA-256 |
|---|---|---|
| `new.hex` | the Matter bridge: `thread.conf;matter.conf;health.conf` | `85e2b83857fe95cd69c6d4d20513983fc1dfe49766b1f45c6e1d4c45f83fbd53` |
| `old.hex` | the same from `02123d1a`, the commit before decision 14 (it has 15) | `9da8c819eb988832bd3ef82c825a427fba395a06f43420593d4c3519c6e4a15d` |
| `burst.hex` | the MQTT bridge that controls components (`ecomp.conf`), for bursts | `8e9f222cd06ae57f37a220d7948c88988ac984401b24f2dcf533ca199cde95ec` |
| `oldburst.hex` | the same from `02123d1a`, before decision 14: the control | `3f81515884c0a567b84ca9c8eaa7caf3eed5ba072b0d411c3f6e3c1160da8291` |
| `listener.uf2` | the plain dongle, for the Feather (runs 1 and 2) | `d03111a0c5d0dd20114344965ecca798533d2d1ecb8ea16edce04f063f47afdf` |

- `new` and `old` have `CONFIG_ANT_DONGLE_PROFILES_EXTRA=n`, so that Discovery looks
  for heart-rate straps only. A real trainer is on air in this house.
- **Why a third image.** The Matter image does not ask MPSL for more time during a
  burst (`CONFIG_RADIANT_GATE_MPSL_EXTEND`), and bursts of several packets are known
  to fail there, before decision 14 too. Of the Thread builds only `ecomp.conf` has it.
- **The burst image is flashed without an erase** and keeps the settings store: same
  partition, same store, same key storage in both builds. OpenThread should then
  join the bench network from the stored dataset, but this was only read from the
  builds. If it stays detached, the bursts still count; the tool says for that part
  whether Thread was attached, and the record must say so too. The build script's
  `-Network` puts the border router's network into the image instead.

**What this shows for the released XIAO image.** That image (`ship-xiao-matter`) is for
the nRF54LM20A and does not run on this DK. Shared with the DK's are the ANT core, the
MPSL gate, Thread and the Matter bridge. **Not** shown: its chip, board, clock and
antenna, MCUboot and updates, the factory data, the RGB light, the release's log level,
and the extra profiles. A PASS here is a PASS of the shared code, not of that file.

## Boards

| Board | Role |
|---|---|
| nRF54L15 DK (J-Link 1057737173; COM11 log, COM10 ANT wire) | the Thread dongle under test |
| Garmin stick, serial 006 | the master that opens exchanges; the slave in `master` |
| nRF52 DK, COM15 (in runs 1 and 2 the Feather, `755972D7183A6183`) | only listens: what the room loses. Channel type `0x40`, it never sends |
| Pro Micro, `EE6986854FD72803` | a simulated strap, #41211, which Discovery binds |
| Linux machine with the nRF5340 DK and the nRF52840 Dongle | border router and its radio; Matter controller and its Bluetooth |

Four of the PC's USB ports are used. The PB-03F and the CH572 are not needed.

- **The nRF5340 DK is the border router's radio.** Before the run, on 2026-12-31, it held a bench
  image, and the radio's images of 2026-11-30 were written to both its cores again, with
  `nrfjprog` on the Linux machine, pages only, and verified. **This tool never flashes or
  debugs it.** The tool has one probe serial, the
  nRF54L15's, and flashes only through `scripts/flash_sim_jlink.ps1`.
- **The real trainer.** Every channel is opened with its full channel ID, never with a
  wildcard. The tool sends to device #41312, type `0x51`, only.
- The machine's address, the controller's commands and the node id stay in a rig file
  outside git (`--rig-example` prints one with placeholders).

## What a person must do

1. Switch on the Linux machine, with the nRF5340 DK and the nRF52840 Dongle plugged in,
   and leave it reachable from the PC.
2. Plug the nRF54L15 DK, Garmin stick, Pro Micro and nRF52 DK into the PC. Pro Micro
   within about 20 cm of the nRF54L15 DK, the others 0.5 to 2 m away.

That is all, if nothing goes wrong. Perhaps: replugging a stick that hangs. Nobody has to stay.

## Steps

About 70 minutes: 20 to prepare, 50 for the run.

1. **Take the bench lock.** The tool refuses to run without it.
2. **The listener.** The nRF52 DK with `radiant_dongle_nrf52dk.hex` of `63e985f2`
   (`970a5f49e17b7dbae17189114cba1e3f8ac104f75ad050588a686bd904d94efe`), by
   `scripts/flash_sim_jlink.ps1`; its port is `listener` in the rig file.
3. **The rig file**: `--rig-example > build/tb/rig.json`, then fill it in. Every
   commissioning after an erase needs a **node id never used before**: the border
   router keeps the old one's address record for two hours. The commissioning must
   carry the border router's own Thread dataset.
4. **`check`**: all sticks answer, the log port opens, the border router is the leader,
   its Bluetooth adapter is there. It resets the sticks and changes nothing else.
5. **Try the rig file, not counted**, with an `--out` of its own: `flash new --erase`,
   then `commission`. Compare `read` and `subscribe` in `remote.log` with the patterns
   `worn` and `report` of the rig file, and correct those if the controller words it
   differently. No limit may be changed here. Then take the next node id.
6. **`all`**, with a new `--out`. It does all of the following and then judges:

| Part | Image | What happens | Time |
|---|---|---|---|
| `commission` | new, after an erase | commissioned over Bluetooth, Discovery switched on over Thread, strap bound and read | 3 min |
| `track` | new | the dongle tracks a 4 Hz master and the strap; a Matter subscription runs | 6 min |
| `mixed` | new | the master opens in half of its slots; the dongle sends acknowledged messages at random moments | 6 min |
| `every` | new | the master opens in every slot | 2 min |
| `master` | new | the dongle as the master: 60 s sending, 60 s receiving | 3 min |
| `outage`, `back` | new | the border router's Thread stops for 20 s under the link, then the way back | 3 to 8 min |
| `burst` | burst | the master opens with messages and bursts; the dongle sends bursts | 5 min |
| `burst` | **oldburst** | the control (45 min, see above; `all` still gives it 4) | 5 min |
| `burst` | burst | the second run, after the control | 5 min |
| `attach` | new | flashed again without an erase: attached, and the controller reads it; left on the board | 1 min |

Pings of 64 bytes go to the dongle twice a second in every part but `outage`. `judge`
gives the verdict again from the files alone.

## Limits

"Chosen" means that no record gives the figure.

| Figure | Limit | From |
|---|---|---|
| Restarts and fault lines in the log | 0 | |
| Event queue overflows, dropped sends, burst stalls | 0 more | health counters |
| Dongle detached outside `outage` | 0 times | |
| Commissioned | within 60 s | 11.8 to 21.8 s in five earlier runs |
| Discovery switch, strap bound, its value at the controller | all three | |
| `track`: slots lost, above the listener's | at most 2 points | +0.84 points on a Garmin stick with a subscription, 2026-12-05 |
| `track`: strap reported stale, later than 5 s after a host reset; subscription | 0 times; runs to its end | 0 stale since the fix of 2026-11-26 |
| `mixed`: slots lost, above the listener's | at most 3 points | chosen: the above and room for its own messages |
| `mixed`, `every`, `burst`: openers answered while the dongle's message waits | at least 90 % | 97 % of commands through on this board beside Thread (292 of 302, 212 of 218) |
| `mixed`, `burst`: and against openers with none waiting | at most 5 points worse | chosen |
| `mixed`, `burst`: opener and own message lost in one slot | at most 10 % of the openers met | chosen; without decision 14 it is nearly all of them |
| `mixed`, `burst`: the dongle's own acknowledged, of those not given up after a full wait in which the master opened in every slot | at least 90 % | 58 and 59 of 60, 2026-11-14 |
| `mixed`, `every`, `burst`, `outage`: the host is told how each message ended | all, within 17 slots and 1 s | 16 slots in the code, and the one it ends in |
| `burst`: the master's bursts, waiting against not | at most 15 points worse | chosen, wide: about 60 bursts on one side |
| `mixed`, `every`: the dongle's messages its stack refused | at most 5 % of those tried | chosen; 0.4 to 5 % in run 2 |
| `burst`: the same, with stalled packets | at most 35 % | chosen from two trial minutes (21 and 24 %): no burst is taken while one is received |
| `mixed`: acknowledged messages that the master's stick received | at least 98 % | chosen |
| `master`: each direction | at least 90 % | 57 to 60 of 60, 2026-11-14 |
| Pings lost, all parts on `new` | at most 2 % | 0 of 60 and 0 of 120, twice each |
| Attached after a restart | within 60 s | 0.1 to 0.23 s; wide, a new parent may be needed |
| Reachable and leader again after the outage | within 300 s | chosen: the child's timeout is 240 s |
| **Control**: `burst` on `oldburst`, openers answered while a message waits | at most 30 % | 36 of 239 with the fault, ADR 0021 |

`every` has no limit on how many of the dongle's messages get through. With an opener
in every slot, giving up after 16 is the design.

**How often the limits are wrong by chance.** The judge was run on 300 made-up runs a
row, with every frame lost at random:

| Frames lost | `mixed` fails falsely | `burst` fails falsely |
|---|---|---|
| 1 % | 0 | 0 |
| 2.5 % | 0 | 1 % |
| 4 % | 8 % | 12 % |

At 4 % it is nearly always the 90 % for the dongle's own messages. The old behaviour
passed in none of 300 runs in `mixed`, `every` or `burst`. Losses on air are not
random like that, so these are estimates.

## PASS, FAIL, not measured, stop

- **PASS** (exit 0): every row is within its limit, `burst` twice, and the control shows
  the fault.
- **FAIL** (exit 1): any limit missed. **A failed part stays failed**; repeating it does
  not undo it. The cause is then looked for, and 1.4.0 is not tagged.
- **Not measured** (exit 2) is no PASS, and 1.4.0 is not tagged on it either. It is:
  - the listener lost more than 5 % of the slots: the radio limits of that part say
    nothing. This never excuses a crash, a full queue, a detach or a host not told;
  - too few openers, messages or pings (`NEEDS` in the tool);
  - the control did **not** show the fault: then the test cannot tell the images apart,
    and `burst` proves nothing about decision 14;
  - a stick or the machine went away.

  Such a part may be repeated by its name, and only the repeat counts.
- **Stop** (exit 3): the lock is missing, a board or the border router does not answer, a
  checksum or boot line is wrong, commissioning fails, or the dongle crashes. After a
  crash the board stays as it is, and `console.log` is read first.

A failure in `burst` counts: it is the image that sends bursts in use. If `burst` alone
cannot be measured, say so and leave the decision to the owner.

## How the rig is left

- Dongle: `new`, joined to the bench network. nRF52 DK: the plain dongle. The gear
  changer's bench image has to be flashed again for lever tests.
- Pro Micro: the tool ends the simulated strap and resets the stick, also after an error.
  A simulator that is killed would leave the strap on air.
- Border router: running and leader. If the tool dies in `outage`, run `thread_start` of
  the rig file by hand and check that `state` says leader.
- The test node may be removed at the controller. Results: copied from `--out`, without
  the rig file, addresses or dataset. Release the lock.

## Not covered

- The XIAO's own image (above). It needs a short run of its own on that board.
- Bytes and times on air: there is no sniffer. "Answered" is what the two ends report.
- Bursts on the Matter image, masters faster than 4 Hz beside Thread, range, a phone or
  Home Assistant, several Thread children, and hours of running.
