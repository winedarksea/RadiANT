# The timing offset with real gear changers: limits and bench steps

**No counted run has been made.** Six trials ran on the evening of 2026-12-26. The first four showed
faults of the bench; they are repaired, and the last two went through (section 8). Trials never count.
`tools/test_offset_bench.py` checks the procedure and the limits on invented boards.

Two gear changers that both send 120 beacons a second on one frequency can start in
step. They then collide on every beacon for as long as they stay in step, and shifts are
lost. The timing offset (`CONFIG_RADIANT_FAST_SLOT_OFFSET`) moves each beacon by 0 to
1000 µs in a pattern of its own for each gear changer, so two of them meet only now and
then. A test rig showed that on 2026-12-18
([record](2026-12-18-fast-beacon-offset.md)). `apps/equipment` and `apps/remote` turn the
offset on since 2026-12-26. This run asks whether real gear changers and a real lever lose
nothing by it, and whether they gain what the test rig gained.

## 1. Limits, set before any run

The plan's words:

> Offset on against off in random order, on the direct and MPSL images.
>
> Limits, on against off:
> - no more lost or doubled shifts;
> - P95 no more than 3 ms worse;
> - forwarded shifts no worse;
> - displays: missed frames within 0.5 points, and total losses of track **over both
>   displays** no higher.
>
> If a limit fails, the apps stay off and I bring you the result.

"The old code" below is the image without the offset, "the new code" the one with it. MPSL
is Nordic's scheduler that shares the radio with Bluetooth; "direct" is without Bluetooth.
The names are those in `LIMITS` in the script.

| Limit | From the plan | As it is judged |
|---|---|---|
| `lost` | no more lost shifts | FAIL if there are more and chance explains it at most once in 100 |
| `doubled` | no more doubled shifts | FAIL if there are more and chance explains it at most once in 20. One or two more is NOT SHOWN, never a PASS |
| `p95` | P95 no more than 3 ms worse | Only rear shifts, only without the neighbour. FAIL if it is over 3 ms worse and chance explains it at most once in 100 |
| `forwarded` | forwarded shifts no worse | Shifts of the front, lost or late. As `lost` |
| `missed` | missed frames within 0.5 points | FAIL if over 0.5 points worse and chance explains it at most once in 100 |
| `track` | total losses of track over both displays no higher | As `lost` |
| `late` | not in the plan | A shift over 50 ms (rear) or 150 ms (front) later than 95 % of the old code's with no neighbour. As `lost` |
| `restart` | not in the plan | FAIL if a board restarts once with the new code, also in a block that is not used |
| `helps` | not in the plan | Of the shifts sent while the two gear changers' grids lie on one another, lost or late: at most a quarter of the old code's share, and chance explains it at most once in 100. Else NOT SHOWN |

All but `restart` are judged for the direct image, for the MPSL image and for both together.
`lost`, `late` and `forwarded` are also judged on the stretches without a neighbour alone: beside
it the old code loses shifts of its own, and they would hide what the new code loses. For the
same reason `missed` and `track` are also judged without the rear's display beside the neighbour.

**Changes against the plan:**

- **Chance.** Taken word for word, "no more" fails a faultless new code: in 200 simulated runs
  of one that ends the collisions, 99 % failed. So a
  limit fails only when chance hardly explains the difference. The price: small faults can
  pass (table below).
- **P95 covers part of the shifts.** The plan says "P95" and no more. Here it is the rear's
  shifts without the neighbour. Beside it the old code's own collisions raise its P95 and would
  hide a slower new code. A forwarded shift takes three times as long, and its delay is held
  only by `forwarded` and `late`. The report prints P50 and P95 of every group.
- **A fixed order, not a random one:** off on on off off on on off, first direct, then MPSL. A slow
  change of the room then hits both codes alike, and nobody can pick an order.
- **A neighbour.** The plan names only one bicycle's boards. One bicycle cannot show the
  collisions the offset is for, so a second 120 Hz gear changer was added. **Its offset is on
  when ours is, and off when ours is:** two bicycles with the new firmware against two with the
  old, arms 2 and 1 of 2026-12-18. Until 2026-12-26 it was to stay off with both codes. Then our
  offset would also have changed how fast the two slide past each other (section 2).
- **The neighbour runs 120 millionths fast on purpose,** with either code, so that the two slide
  past each other by about 112 µs a second and not by 8.5 (section 2).
- **A proof on the air before each block.** The neighbour's pattern alone would end the
  collisions, so a gear changer of ours whose offset does nothing would pass. So the stick first
  stamps 12 s of beacons of both. With the new code each has to lie on the pattern that
  `tools/gen_fast_offset_vectors.py` computes from its own number: within 45 µs rms, over 120 at
  the next best place in the pattern and over 120 from an even beat. With the old code each has to
  be even within 45 µs. If not, the script stops, and a file without the proof is NOT MEASURED.
  Stamps that the stick got wrong are left out and counted (section 7).
- **The meeting is sought, not awaited.** The script starts the neighbour again, up to 40 times,
  until the stick says that the two grids will lie on one another while a press is due. The
  same rule holds for both codes. After the segment the stick looks again. The line from the first
  look to the last says which press met the neighbour; if the last is 200 µs off, or the stick
  cannot tell, the segment is invalid.

**How chance is counted.** The sample is a *segment*, 14 presses in about 22 seconds. Each
segment of the new code has a twin of the old code: the same presses at the same times. If the
codes were equal, each difference between twins could as well have the other sign. The script
works out how often that alone gives a difference as large as the measured one. For `helps` the
sample is one press of a segment, the one nearest to the middle of the meeting, and the test is
Fisher's exact one.

**The size is fixed:** 16 blocks of 10 segments, 4 beside the neighbour and 6 without. For
each code that is 1120 presses: on each radio 224 beside the neighbour and 336 without.

**The run is NOT MEASURED,** and decides nothing, if

- blocks are missing, twice there, out of order, or of mixed images or presses;
- more than two blocks broke off, or over 5 % of the presses of one code on one radio are
  invalid;
- with the old code and no neighbour, more than 5 % of the shifts are lost, the front hears
  under 70 % of the rear's beacons, or a display hears under 70 % of its frames;
- the times scatter so much that 12 ms more would not break `p95`;
- the proof on the air is missing or bad for a block;
- nothing failed, but on one radio fewer than 8 presses of a code met the neighbour, of 16 at
  most, or under half of the old code's were lost or late. Then the neighbour does not cover the
  rear, and no result could show help.

A restart with the new code is a FAIL even then. A port that another program holds, or a board
that never answered since the script was started, is not a restart: the script stops and says
so.

**Nothing bad is dropped in silence.** The report has a line for every invalid press and
every block that broke off, with the reason. *Lost* is a press that moved nothing.
*Doubled* is one that ran twice, or ran at the other gear changer too. *Late* is above.
*Invalid* is a press the rig spoiled: a gear that could not be read, a press sent over 100 ms
late, a lever that did not count the press, a neighbour that did not send when it should, two
grids that did not end where they should.

**How far to trust a result.** 1000 simulated runs a line. The numbers put into the
simulation are guesses from the runs of 2026-12-16 to 12-23.

| Simulated new code | PASS | FAIL | NOT SHOWN | NOT MEASURED |
|---|---|---|---|---|
| Ends the collisions, costs nothing. *D* -112 with either code (section 2) | 94.9 % | 5.1 % | 0.0 % | 0.0 % |
| The same, *D* -60 with the old code | 95.0 % | 4.7 % | 0.0 % | 0.3 % |
| The same, *D* -60 with the new code | 94.2 % | 5.5 % | 0.0 % | 0.3 % |
| The first, 15 % of all frames lost in the room | 93.8 % | 5.5 % | 0.0 % | 0.7 % |
| The first, and 0.5 ms later: the offset's mean | 92.8 % | 7.2 % | 0.0 % | 0.0 % |
| The first, and 1 ms later: the offset's most | 88.2 % | 11.8 % | 0.0 % | 0.0 % |
| **Our offset does nothing,** the neighbour's works: *D* +8.5 | 0.0 % | 0.0 % | 0.0 % | 100.0 % |
| The same, if nobody had looked on the air | 0.0 % | 4.2 % | 0.0 % | 95.8 % |
| **The offset changes only the rate,** of both | 0.0 % | 0.0 % | 0.0 % | 100.0 % |
| The same, not looked | 0.0 % | 8.5 % | 91.5 % | 0.0 % |
| The same, not looked: *D* -60 new | 0.0 % | 99.9 % | 0.0 % | 0.1 % |
| The same, not looked: -200 new | 0.0 % | 6.8 % | 92.9 % | 0.3 % |
| The neighbour is too weak to cover the rear | 0.0 % | 4.9 % | 0.0 % | 95.1 % |
| Costs nothing, but both codes double 1 press in 1000 | 47.1 % | 5.2 % | 47.7 % | 0.0 % |
| Loses 1 % more presses | 71.0 % | 29.0 % | 0.0 % | 0.0 % |
| Loses 3 % more | 2.7 % | 97.1 % | 0.0 % | 0.2 % |
| Loses 5 % more | 0.1 % | 99.8 % | 0.0 % | 0.1 % |
| Loses 8 % more of the forwarded shifts | 0.4 % | 99.3 % | 0.0 % | 0.3 % |
| Doubles 1 % | 0.0 % | 98.4 % | 1.6 % | 0.0 % |
| 4 ms later | 36.4 % | 63.6 % | 0.0 % | 0.0 % |
| 6 ms later | 14.4 % | 85.6 % | 0.0 % | 0.0 % |
| One press in ten 20 ms later | 1.3 % | 98.7 % | 0.0 % | 0.0 % |
| 8.3 ms later (one beacon) | 0.5 % | 99.5 % | 0.0 % | 0.0 % |
| 8.3 ms later on one radio only | 6.8 % | 93.2 % | 0.0 % | 0.0 % |
| 4 % of the presses 0.1 to 0.6 s late | 3.0 % | 97.0 % | 0.0 % | 0.0 % |
| Displays miss 1 point more | 48.2 % | 51.8 % | 0.0 % | 0.0 % |
| Displays miss 3 points more | 0.0 % | 99.9 % | 0.0 % | 0.1 % |
| Displays lose track in one segment of five | 10.4 % | 89.6 % | 0.0 % | 0.0 % |

**The two codes that must not pass never did.** An offset of ours that does nothing, or that changes
the rate and moves no beacon, has no pattern on the air, and the proof stops the run. If nobody had
looked, the first would slide by 8.5 µs a second and not by 112, so that hardly a press would meet the
neighbour; the script stops at such a rate too. The second would show no help. The simulation takes the
proof itself for granted. On the bench it left much room, also beside Bluetooth (section 8).

The table was computed again on 2026-12-26 with the *D* of this bench. The first form of it had 20 and
140 µs a second; no line that both have moved by more than about two points, but for a neighbour too weak and
for *D* itself.

So a PASS excludes 3 % more lost shifts, 1 % doubled, one beacon more delay and 3 points more missed
frames, about nine times in ten or better. The report says beside `RESULT: PASS`:

> It does not exclude a small harm: of simulated new codes that lose 1 % more shifts a run fails 29 %,
> of those 4 ms later 64 %, of those whose displays miss 1 point more frames 52 %.
> Nor does it show that our offset would do alone: the neighbour had one too.

It may not be quoted for more.

**A faultless new code fails 5 % of the runs, and 7 to 12 % if the offset costs its designed delay,**
0 to 1 ms, on every press. What the delay adds is `p95`. Two gentler rules were tried on 500 to 600
simulated runs each, on the first form of this run. One that also asks for a mean delay of 2 ms caught
4 ms as often, but one press in ten 20 ms late only 39 % of the time, not 93 %. A mix of both brought
17 % false alarms (1 ms later) down to 11 %, and the 93 % to 82 %. So the limit stays, and a `p95` FAIL
with nothing else wrong is weak evidence.

`& $py tools\offset_bench.py simulate --rounds 1000` makes the table again;
`--bare` takes the limits word for word.

## 2. What these boards can show, and what not

Only one board of a bicycle sends 120 beacons a second: the rear gear changer. A front one in
its group sends one in 30 and listens to the rear. So the second fast sender has to be another
board. The nRF5340 DK can be it: its network core ran as a neighbour's gear changer on
2026-12-18. The Garmin stick is its clock and both displays.

### How fast the two slide past each other

Two beacons 144 µs long meet while their grids lie within 144 µs of each other. If the grids
slide by *D* µs a second, that lasts 288 / *D* seconds, and comes again after 8331 / *D* seconds.
The share of time is 288 / 8331 = 3.5 %, **whatever *D* is:** the rate decides whether the
trouble comes as a few long meetings or as many short ones.

What sets *D*, in millionths (ppm), which is also µs a second:

- **The crystals.** Two good ones of 20 ppm each are up to 40 apart. On the stick's clock the
  Feather's is 8.5 faster than the nRF5340's.
- **The old code's grid runs fast.** It sets each beacon from the time of the last one, and
  that comes out a whole number of microseconds early: 1 µs a beacon (120 ppm) on the nRF5340 and,
  measured on 2026-12-26, on the nRF52840 too; 2 µs on the nRF54L15 (240).
- **The new code's does not.** Both boards run the same library code for this; the neighbour's
  application is another one, its grid is not.

| Measured on 2026-12-26, ppm fast on the stick's clock | Old code | New code |
|---|---|---|
| The rear, Feather, direct radio | 156.0 to 156.1 | 36.0 to 36.1 |
| The rear beside Bluetooth | 139 to 147, see below | 33.9 to 36.0 |
| The neighbour | 147.5 | 27.4 |
| *D* | +8.5 | +8.7 |

So the two slide by 8.5 µs a second with either code, and that is too slow for this bench: the stick
is deaf to the second of two frames up to 0.45 ms apart, and can place two even grids only when they
are over 0.6 ms apart. From there to a meeting takes a minute, and a segment has about 20 seconds.

**So the neighbour gets a rate of its own:** `act rate -1` in its shell makes each of its periods
1 µs shorter, 120 ppm. It is a switch of the bench spike (`archive/spikes/act_latency`), and no
product image has it. *D* is then -112 with either code on the direct radio. A meeting lasts 2.6 s, comes again after
75 s, and it took 1 to 21 starts to find one, 7 on average.

Why that is fair:

- **It is the same for both codes,** and the script stops if *D* is not between 60 and 200.
- **`helps` counts one press a meeting,** one that has at least 0.25 s of the meeting still
  before it. With even beacons such a press is lost or late at any rate. With a pattern on
  either side at most 29 % of the beacons are covered, seldom several in a row.
- Such a rate is real: an nRF54L15 with the old code beside one of these boards slides by 120 more
  than their crystals do, and old beside new by the same.

What it cannot show: a **long** meeting. At 8.5 µs a second the old code loses every shift for
half a minute, and here only for the 1.6 s that a lever does not outwait. So the harm of the old code
beside a neighbour comes out too small, never too large. The new code's harm in a slow meeting is not
measured either: its pattern then meets the other's at the same few places of the cycle for
minutes, so a display can lose the rear for that long (one beacon in 30, always the same).

Beside Bluetooth the old code's rate depends on how many of its beacons the scheduler refuses,
since only a sent one comes out early: 139 ppm where 15 % were refused, 147 where 7 % were. There *D* is up to 20 more than -112.

**Can be shown:**

- What a shift does that is sent into a meeting, with the old and with the new code, on each radio.
- That our rear sends the pattern of its number with every image that has the offset.
- Collision time. The front counts the beacons it hears from the rear. A stretch between two
  presses in which it hears under half of them counts as covered. That is what the front hears,
  not a view of the air.
- Lost, doubled and late shifts of one real drivetrain beside that neighbour and without
  it, with and without the offset, direct and beside Bluetooth's scheduler.
- What the offset costs in delay, and what two 4 Hz displays miss.

**Cannot be shown:**

- **The neighbour's own shifts.** It is a bare sender with no lever. Missing for that: a second
  lever and a second gear changer that both run the apps.
- The neighbour beside Bluetooth's scheduler. The network core has only the direct radio.
- **How often two bicycles meet.** The meetings are made. By chance they take 3.5 % of the time.
- **A long meeting,** as said above.
- What a good display loses beside the neighbour. This stick is deaf for 0.45 ms after any frame, so it
  loses the rear longer than the two frames touch, with either code. The displays without a neighbour
  are not touched by that.
- **A new bicycle beside an old one.** That was arm 3 of 2026-12-18.
- How much of the help is ours. The neighbour's pattern alone would do nearly as much. That ours is
  there is shown by the stamps, not by the shifts.
- The other places where the neighbour's beacon does harm: on the lever's packet or on the
  acknowledgement, 2.2 and 3.75 ms after our beacon. They count in `lost` and `late` when they
  happen, and there the rate still has a say.
- **The pattern of the front.** In its group it sends one beacon in 30, which is never moved. That it
  follows the rear's pattern shows in the beacons it hears.
- More than two bicycles, distance, bodies, bicycles that move. The neighbour is up to
  8 dB weaker than the other boards at the same place. Put it nearer to the front and the
  lever than the rear is, but let the stick hear both.
- Presses out of standby. Here the rear is always awake.
- An active Bluetooth connection. The MPSL images advertise; no phone is connected.

## 3. What to expect

- On the air: the rear 12 to 25 µs rms off its pattern with the new code, off an even beat with the
  old, on both radios. *D* -112, alike in all blocks within 5; beside Bluetooth with the old code
  up to 20 off that.
- Old code: 14 to 16 of the 16 presses that meet the neighbour lost or late, on each radio.
- New code: 0 or 1 of 16.
- All shifts beside the neighbour: the old code loses a few percent.
  That is far more than a rider would see, since each segment holds a meeting. The new code: as
  without a neighbour, P95 some milliseconds worse.
- Displays: the plan's limit is fair again and stays. A display hears one beacon in 30, always at the
  same place of the pattern. Beside the neighbour the old code covers the rear's for the whole
  meeting, the new code in about one meeting of four. So the new code should lose track less often
  there, not more. On 2026-12-18 it was 7 losses with both offsets off, 1 with both on, and 15
  with one on. That third number was the reason to expect trouble here while the neighbour's was to
  stay off.
- Without a neighbour: no difference that can be seen, or up to 1 ms.
- Rear shifts take about 40 to 60 ms as the PC sees them. It asks every 8 ms or so, so a time is
  good to about that. Forwarded ones take about 145 ms.

If the old code's presses survive the meeting, the run is NOT MEASURED. That is no proof
against the offset: move the neighbour nearer, and start a **new** file.

## 4. What is needed

| Board | Identity | Role |
|---|---|---|
| Adafruit Feather nRF52840 | USB serial `755972D7183A6183`, drive `FTHR840BOOT` | rear gear changer |
| Pro Micro nRF52840 | USB serial `EE6986854FD72803`, drive `NICENANO` | front gear changer |
| nRF54L15 DK | J-Link `1057737173`, console last on COM11 | lever |
| nRF5340 DK | J-Link `1050006310`, console COM5 | the neighbour's gear changer |
| Garmin ANT stick | USB serial `006` | a 4 Hz display on the rear and one on the front |

**Do the [two masters run](2026-12-26-two-masters-ble-runbook.md) first.** It uses the Feather,
the Garmin stick and, as an ANT stick, the nRF5340 DK. The steps below begin where it ends: the
Feather runs a strap image that answers `hrm uf2`.

**Time** (estimated, no run has been timed): about 25 minutes of preparation, steps 1 to 8, then
about 1 hour 30 minutes without anybody: a trial of three blocks took 15 min 40 s. Each start of
the neighbour takes 1.25 s, measured. Somebody has to be at the bench for step 4 only: an image
that does not let go of its board needs a double-tap on RESET. Building takes about 25 minutes
before that and needs no board. The images of `46beb81e` are too old: they do not say whether
they advertise.

## 5. Steps

Run from `<repo>`, in one PowerShell window. `$py` is the toolchain's Python; there is no
other one on this PC.

0. **Build all images from one commit,** before going to the bench. The branches for standby
   and for two levers have to be in it.

   ```powershell
   $py = 'C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe'
   .\scripts\build_offset_bench.ps1
   ```

   It refuses a tree with changes or with files git does not know, checks each image's
   `.config`, and puts 11 images and `SHA256SUMS` into `build\offset_bench\<commit>\`. Each
   image shows its name in its shell prompt, such as `on.m.1a2b3c4d:~$`: code, radio (`d` direct,
   `m` MPSL, `x` neither), commit. The script refuses boards that do not belong together.

   **Commit of the images: `22e51d60`,** built on 2026-12-26, both gear changers proven (step 4)

   ```powershell
   $c   = '22e51d60'                          # the 8 characters
   $img = "build\offset_bench\$c"
   $day = Get-Date -Format yyyyMMdd_HHmm
   $out = "build\offset_bench\run_$day.jsonl"
   function Say($port, $line) { & $py -c "import serial,sys,time; s=serial.Serial(sys.argv[1],115200,timeout=0.5); s.dtr=True; time.sleep(1); s.write(b'\r\n'+sys.argv[2].encode()+b'\r\n'); time.sleep(2); print(s.read(9000).decode(errors='replace'))" $port $line }
   & $py tools\offset_bench.py dry            # must end with exit code 0
   $LASTEXITCODE
   ```

1. **Take the bench lock.** Look for a `bench.lock` under
   `%LOCALAPPDATA%\Temp\claude\**\scratchpad\` and read it. If it is held and names a
   board above, wait. Write yours: who, which boards, since when. Set `$lock` to its path.
2. **Check what is attached,** and note the COM ports. They move; serials do not.

   ```powershell
   & $py -c "from serial.tools import list_ports; [print(p.device, p.serial_number, p.description) for p in list_ports.comports()]"
   ```

   Set `$rear`, `$front`, `$lever` and `$near` to the ports.
3. **Clear the air on 2457 MHz.** Switch off the bike light (device type `0x23`, #23199; it was
   on the air on 2026-12-26), and any other lever, gear changer, trainer or display. Ask the
   other sessions what they send. Write down what stays on.
4. **The two gear changers, with somebody there.** Ask each for its bootloader, then let the
   script flash every image of the run once and leave it again by its own `eq uf2`:

   ```powershell
   Say $rear 'hrm uf2'          # an error as the port goes away is normal
   & $py tools\offset_bench.py prove --images $img --board rear --out build\offset_bench\prove
   Say $front 'eq uf2'
   & $py tools\offset_bench.py prove --images $img --board front --out build\offset_bench\prove
   ```

   Ten flashes, about 5 minutes. If the Feather's drive `FTHR840BOOT` does not appear after
   `hrm uf2`, or the script stops because a drive did not come back, double-tap RESET on that
   board. An image that failed so may not be used: find out why first. `run` refuses every image
   that was not proven here, so none can strand a board while nobody is there.
5. **Lever: the nRF54L15 DK.** Save what it holds, then flash. Only with this script, and without
   `-Erase`.

   ```powershell
   $l15 = "build\img\l15_before_$day.bin"
   .\scripts\flash_sim_jlink.ps1 -ReadbackPath $l15 -Serial 1057737173
   if (Select-String -Path $l15 -Pattern '(off|on)\.x\.[0-9a-f]{8}:~' -Quiet) { 'STOP: this is a bench image, not what the board held' }
   .\scripts\flash_sim_jlink.ps1 -HexPath $img\lever_off.hex -Serial 1057737173
   Say $lever 'rm status'
   ```

   The script refuses to write over a file that exists. **On a second attempt keep the `$l15` of
   the first,** and leave out the read.
6. **Neighbour: save the network core of the nRF5340 DK.** With `nrfutil` only: a J-Link tool can
   erase that core. The application core is not touched.

   ```powershell
   $env:NRFUTIL_HOME = 'C:\ncs\toolchains\5f5ef0cea0\nrfutil\home'
   $nu = 'C:\ncs\toolchains\5f5ef0cea0\nrfutil\bin\nrfutil.exe'
   $n53 = "build\img\n53_net_before_$day.hex"
   if (Test-Path $n53) { 'STOP: keep it, do not read again' } else { & $nu device read --serial-number 1050006310 --core network --address 0x01000000 --bytes 0x40000 --to-file $n53 }
   (Get-Item $n53).Length       # 720972
   ```

   This read worked on 2026-12-26 (section 8). If it is refused, stop: do not unlock or erase
   anything. **On a second attempt keep the `$n53` of the first.** `Say $near ''` shows
   `near.x.` if the board holds the bench image already; then there is nothing to save.
7. **Neighbour: flash and check it.**

   ```powershell
   & $nu device program --serial-number 1050006310 --core network --firmware $img\near.hex --options chip_erase_mode=ERASE_RANGES_TOUCHED_BY_FIRMWARE,verify=VERIFY_READ
   & $nu device reset --serial-number 1050006310
   & $py tools\offset_bench.py near --near-port $near        # 17 lines, all "ok"
   ```
8. **Pair, once.** The pairings outlive the flashes of the run.

   ```powershell
   Say $front 'eq forget'; Say $rear 'eq forget'; Say $lever 'rm forget'
   Say $rear  'eq pair remote'; Say $lever 'rm pair 67'      # the second within 60 s
   Say $front 'eq gear pair';   Say $rear  'eq gear pair'    # the front first
   Say $rear  'eq gear'                                      # member #N slot N: ready
   Say $lever 'rm press 0'; Say $rear 'eq gear'              # another gear
   Say $lever 'rm press 2'; Say $front 'eq gear'             # the front shifts
   ```

   The first press after a restart may do nothing. That is by design; press again. If the
   front is at the gear that control 2 asks for, use `rm press 3`.
9. **One block as a trial, then the run.** Close all other programs on these ports.

   ```powershell
   $a = '--images',$img,'--lever-port',$lever,'--near-port',$near,'--lock',$lock
   & $py tools\offset_bench.py run @a --trial --out build\offset_bench\trial_$day.jsonl
   ```

   About 16 minutes: one block with the old code, one with the new, and one with the new beside
   Bluetooth. Look for: three lines `on the air`, thirty lines without INVALID or RESTART, few lost in the segments marked `alone`, and in
   those marked `near` a press that met it: lost or over 200 ms with the old code. If it is not,
   the neighbour is too weak: move it now. The trial never counts.

   It stops when the two do not slide past each other by 60 to 200 µs a second. Then the
   neighbour does not hold its rate, or a board has another crystal than in section 2. Else:

   ```powershell
   & $py tools\offset_bench.py run @a --out $out
   & $py tools\offset_bench.py judge $out
   ```

   The script flashes the boards itself, warms them up and prints a line a segment. If it stops,
   read why, repair that, and start the same line again: it goes on with the block that
   broke off. After more than two of those it refuses, and a new file is needed. Keep every
   file, also of runs not used.
10. **Put the boards back.**

    ```powershell
    .\scripts\flash_sim_jlink.ps1 -HexPath $l15 -Serial 1057737173
    & $nu device program --serial-number 1050006310 --core network --firmware $n53 --options chip_erase_mode=ERASE_RANGES_TOUCHED_BY_FIRMWARE,verify=VERIFY_READ
    & $nu device reset --serial-number 1050006310
    & $py tools\ant_probe.py --port $near      # PASS: it is an ANT stick again
    ```

    The Feather and the Pro Micro end on a gear changer image that takes `eq uf2`. Leave
    them on it. Delete the two saved files
    afterwards, since they may hold pairing keys. Release the lock.
11. **Record.** Copy the `.jsonl` and both logs (`.console.log`, `.flash.log`) to
    `archive/benchmarks/<date>-timing-offset/`, write the result beside this page with the
    commit and the report word for word, and update TODO.md.

## 6. How to read the result

| Exit code | Meaning | What follows |
|---|---|---|
| 0, PASS | No limit broken, and beside the neighbour the offset was seen to help | The apps keep the offset. Claim no more than section 1 allows |
| 1, FAIL | The `FAIL` lines name the limits | The apps go back to off, and the owner gets the result. No second run to get a better one: the report shows how clear it is |
| 2, NOT MEASURED | The rig, not the offset, or the neighbour does not cover the rear. The lines say what | Repair it, or move the neighbour nearer, and start a new file |
| 2, stopped: `no proof on the air` | The rear does not send the pattern of its number, or sends one with the old code; or the neighbour does | No result, and the image may not be used. A new code without its pattern is a fault of ours: the owner gets it |
| 3, NOT SHOWN | Nothing broken, but no help seen, or one or two shifts more doubled | The owner decides, with the numbers |

A `look:` line says that the script stopped before a block began, and why, or that the console
of the lever or the neighbour went away. The debug
probe can do that alone, so it does not count as a restart. Look whether the board still runs
before you unplug it: `kernel uptime` in its shell, if the console comes back.

**Changed on 2026-12-26, before any counted run.** Trials found these faults, and no block that
counts has been run. **No limit of section 1 changed, nor those of the proof on the air.**

| What the trials showed | What it was | What changed |
|---|---|---|
| Beside Bluetooth the rear was 59 µs rms off its pattern, limit 45 | The stick: a frame followed by another after 0.45 to 0.56 ms can get the time of that other one, about 0.47 ms late. 1 to 2 % of the stamps were wrong, those of the neighbour too, on either radio. The rear itself keeps its times (section 8) | Stamps that late are left out, at most 15 %, and the report says how many. The price: a gear changer that moved up to one beacon in seven by just that much would pass, and the count would show it |
| Old code: "starts" found no meeting, or one where the press took its usual 97 ms | The same wrong stamps. Two grids 0.47 ms apart looked as if they lay on one another | Starts and last looks closer than 0.6 ms are refused |
| New code: "the two grids did not end where they should" | The same | The last look waits until the two are 0.8 ms apart |
| Hardly a meeting in 250 starts | The stick's deaf time is 0.45 ms and not 0.15, and *D* was 8.5 µs a second | The neighbour's own rate, `act rate -1` (section 2). 40 starts, not 250 |
| | The old code's grid jumps by up to 80 µs now and then while shifts run | The press that met the neighbour is found from the look before and the one after. They may differ by 200 µs from what was expected, not 100 |
| | The rear's `0x22` beacon for stock displays was counted as one of its own | No longer |

**The first whole run, on the evening of 2026-12-26, is NOT MEASURED.** All 16 blocks ran without a restart,
but beside Bluetooth 517 of 1120 presses were over 100 ms late and so invalid by the rule of section 1; direct,
14 of 1120. It was the script: after each press it reads three answers, which take 0.15 to 0.2 s, and it had left
0.08 s for that. So every press went out about 0.09 s late, and beside Bluetooth 0.10. The trials had shown
it, but the script did not print spoiled presses. Now it leaves 0.25 s, the presses are 1.45 to 1.65 s apart, not 1.3 to 1.5,
and each line tells spoiled ones. The rule stays, and the whole run is made again in a new file. The time a
lever has before its press counts as lost stays about the same (1.2 s, before 1.14).

## 7. Traps

- **An image without a working `eq uf2` strands the Feather** until somebody presses its button.
  The build script refuses one without the command, and `run` one that `prove` did not leave.
- **Never pipe `flash_sim_jlink.ps1` into `Select-Object -First`:** it kills J-Link half
  way. A plain J-Link connect can leave the DK's probe dead until it is plugged in again.
- **`eq forget` and `rm forget` remove every pairing** of that board, also those of other tests.
- **The neighbour's console** depends on the application core, which has to hand its pins to
  the network core. The image it held on 2026-12-26 does. If `act status` stays silent, another
  one is there: stop and ask.
- **The neighbour sends as soon as it has power,** as #30001 at 8 beacons a second, until the
  script sets it up. The script switches it on and off and checks the 120 beacons a second.
- **`act offset on|off` is refused while the neighbour is stopped** (`rc 21`), and the setting is
  kept all the same for the next start. The script asks for it after every start.
- **Two frames close together spoil the stick's scan.** If the second begins under 0.45 ms after
  the first, the stick does not hear it. At 0.45 to 0.56 ms it often gives the first one the time of
  the second. From 0.6 ms on both are right. The script then starts the neighbour again.
- **Do not kill the script while the stick scans,** and do not use `fo_stamps.py` before a run: the
  stick stopped answering after it on 2026-12-26 and had to be plugged in again.
- **The stick only listens,** so its transmit level does not matter. For anything that sends, use
  level 3: level 4 is the weakest on that stick.
- **A session number is no restart detector:** the gear changers keep it over a warm restart.
  The script reads `kernel uptime` of all four boards before and after every segment.

## 8. What was tried on the real boards

2026-12-26, nobody at the bench, the nRF5340 DK and the Garmin stick only. The image was
`near.hex` of `4c719900`.

| What | Result |
|---|---|
| Reading the network core back with `nrfutil` | Worked: all 262144 bytes, equal to the image on disk it was flashed from |
| Console of the network core on COM5 | Answers: the application core still hands it over |
| `offset_bench.py near`: set up, then six starts and stops | 120.1 to 120.3 beacons a second by its own count, 0 when stopped |
| `act offset on` or `off` while it is stopped | Refused, `rc 21`. The script of `4c719900` sent it then, so every segment beside the neighbour would have been invalid |
| A start with the neighbour's offset left on | The script says that it did not take its command |
| A reset of the board | Seen from `kernel uptime`; it needs its setting up again, which the script does before every block |
| COM5 held by another program | Told as that, not as a restart |
| On the air, offset off, 25 s on 2457 MHz | 118.9 frames a second heard of 120, evenly: 21.3 µs rms |
| On the air, offset on, 25 s | 118.9 a second, on the pattern of the vectors: 17.0 µs rms, the next best place in the pattern 393.5 |
| On the air, stopped, 12 s | No frame |
| Rate, on the stick's clock | Early by 147.6 µs a second with the offset off, 27.7 with it on: 120 apart |
| The old image back | Read back again, equal in every byte; it answers as an ANT stick on COM5 and followed the bike light |

**Later that day,** the same image, for the design of section 2 (receive times:
[`stamps.jsonl`](../../../archive/benchmarks/2026-12-26-offset-stamps/stamps.jsonl), in ticks of 1/32768 s):

| What | Result |
|---|---|
| Rate, three times off and on in turn, 20 s each | 147.5, 147.6 and 147.6 ppm fast with the offset off, 27.5, 27.6 and 27.6 with it on. The nominal period of the code is 36 ppm short, so the crystal is 8 slower than the stick's |
| Off its own pattern, offset on | 15 to 22 µs rms, the next best place in the pattern 392 to 394, an even beat 339 to 340 |
| Off an even beat, offset off | 15 to 18 µs rms, its own pattern 338 |
| Where the grid lies, from one second of beacons | Within 1.5 µs of the 20 s fit in most of the 1 s pieces, 4.2 at worst |
| `offset_bench.py near`, now with both proofs on the air | 17 lines, all "ok" |
| Start the neighbour, scan 1 s, go back to two displays, eight times | 1.1 to 1.25 s a start; the display counts within the first second |
| The old image back | Equal in every byte; it answers as an ANT stick on COM5 |

`archive\spikes\act_latency\tools\fo_stamps.py --dev 30003 --secs 25` made the lines on the
air. The bike light #23199 was sending at the time, and a trainer (type `0x11`) too.

**On the evening of 2026-12-26, all five boards,** nobody at the bench. Images of `1360aa12` and, for the
last two trials, `22e51d60`:

| What | Result |
|---|---|
| The rear beside Bluetooth, new code, no neighbour, 40, 150 and 100 s | 15.1 to 15.2 µs rms off its pattern, no stamp out of 29743 over 75 µs off. The same as the direct image (15.1), and half of it is the tick of the stick's clock |
| The rear beside Bluetooth, old code, 40 s | 15.4 µs rms off an even beat |
| The rear's beacons that were heard | 99 % direct. 85 % beside Bluetooth in these scans, with either code; 93 % after the lever was paired again and in the trials. [Known](2026-12-20-mpsl-120hz-master.md): the scheduler refuses the slots that Bluetooth advertising takes. Why it was 85 and then 93 was not looked into |
| The same with the neighbour, both patterns, six proofs of 12 s | Two failed, both on the *neighbour*, 70 µs rms: 27 of 1323 stamps were 0.39 to 0.51 ms late. Without those it is 15, and so is the 59 of the rear's |
| What the stick hears of two frames, by the time between their starts (the same six proofs) | Under 0.45 ms the first alone. At 0.45 to 0.55 a third of the second ones, and a third of the first ones have the time of the second. From 0.6 ms both, with the right time |
| What the front hears of the rear, old code, by where the neighbour lies (5 min, *D* -116) | Under 7 % from -160 to +160 µs, nothing in the middle of it, over 80 % from ±240 on. So the neighbour covers the rear fully, before and after it alike |
| Shifts in that run | 210, 17 lost: those that met it, and some with the neighbour 2.0 to 2.4 or 3.8 to 4.2 ms after the rear, on the lever's packet or on the acknowledgement |
| `prove`, both gear changers | All eight images let themselves be flashed away |
| Trial 5, three blocks | Three proofs passed: 15 µs rms each, *D* -111.4 to -111.7. No INVALID, no restart. Every segment beside the neighbour had a press that met it. Old code: 3 of 4 lost, one 1128 ms. New code direct: 102, 129, 191 and 192 ms; beside Bluetooth: 95, 100, 110 and 117 ms. No press lost of the 252 without a neighbour |
| Trial 6, the old code beside Bluetooth | Proof passed, *D* -120. The 4 presses that met the neighbour: 1156 ms, lost, lost, lost |
| What the front hears of the rear without a neighbour | 95 to 96 % direct. Beside Bluetooth 76 % with the old code and 72 % with the new, one block each. The run asks for 70 % with the old code |

The stamps are in `archive/benchmarks/2026-12-26-offset-bench-trials/`, with the files of the trials.

**Not tried on hardware:** the counted run, and a connected phone.
