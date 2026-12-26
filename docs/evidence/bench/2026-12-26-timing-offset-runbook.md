# The timing offset with real gear changers: limits and bench steps

**No run has been made.** The part of `tools/offset_bench.py` that drives the neighbour ran on
its real board on 2026-12-26 (section 8). The rest of the script has never talked to a board:
`tools/test_offset_bench.py` checks its procedure and its limits on invented ones.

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
| `helps` | not in the plan | Beside the neighbour, fewer shifts lost or late than with the old code; chance explains it at most once in 20. Else NOT SHOWN |
| `covered` | not in the plan | The same for the time in which the neighbour covers the rear's beacons |

All but `restart`, `helps` and `covered` are judged for the direct image, for the MPSL
image and for both together. `lost`, `late` and `forwarded` are also judged on the
stretches without a neighbour alone: beside it the old code loses shifts of its own, and
they would hide what the new code loses.

**Changes against the plan:**

- **Chance.** Taken word for word, "no more" fails a faultless new code: in 200 simulated runs
  of one that ends the collisions, 96 % failed, and 99 % of two equal codes. So a
  limit fails only when chance hardly explains the difference. The price: small faults can
  pass (table below).
- **P95 covers part of the shifts.** The plan says "P95" and no more. Here it is the rear's
  shifts without the neighbour. Beside it the old code's own collisions raise its P95 and would
  hide a slower new code. A forwarded shift takes three times as long, and its delay is held
  only by `forwarded` and `late`. The report prints P50 and P95 of every group.
- **A fixed order, not a random one:** off on on off off on on off, first direct, then MPSL. A slow
  change of the room then hits both codes alike, and nobody can pick an order.
- **A neighbour.** The plan names only one bicycle's boards. One bicycle cannot show the
  collisions the offset is for, so a second 120 Hz gear changer was added. **Its own offset is
  off with both codes.** One gear changer that moves its beacons is enough to end the collisions
  (2026-12-18, arm 3). If the neighbour's were on, ours could do nothing and still pass.

**How chance is counted.** The sample is a *segment*, 14 presses in about 20 seconds. The
neighbour restarts at a random moment before each one, because two gear changers keep the
place they start with. Each segment of the new code has a twin of the old code: the
same presses at the same times beside the same kind of neighbour. If the codes were equal,
each difference between twins could as well have the other sign. The script works out how
often that alone gives a difference as large as the measured one.

**The size is fixed:** 16 blocks of 10 segments, 6 beside the neighbour and 4 without. For
each code that is 1120 presses: on each radio 336 beside the neighbour and 224 without.

**The run is NOT MEASURED,** and decides nothing, if

- blocks are missing, twice there, out of order, or of mixed images or presses;
- more than two blocks broke off, or over 5 % of the presses of one code on one radio are
  invalid;
- with the old code and no neighbour, more than 5 % of the shifts are lost, the front hears
  under 70 % of the rear's beacons, or a display hears under 70 % of its frames;
- the times scatter so much that 12 ms more would not break `p95`;
- nothing failed, but the old code met the neighbour in fewer than 5 of its 48 segments beside
  it. "Met" means: in two or more of the 14 stretches the front heard under half of the rear's
  beacons. No result could then show help.

A restart with the new code is a FAIL even then. A port that another program holds, or a board
that never answered since the script was started, is not a restart: the script stops and says
so.

**Nothing bad is dropped in silence.** The report has a line for every invalid press and
every block that broke off, with the reason. *Lost* is a press that moved nothing.
*Doubled* is one that ran twice, or ran at the other gear changer too. *Late* is above.
*Invalid* is a press the rig spoiled: a gear that could not be read, a press sent over 100 ms
late, a lever that did not count the press, a neighbour that did not send when it should.

**How far to trust a result.** 1000 simulated runs a line. The numbers put into the
simulation are guesses from the runs of 2026-12-16 to 12-23.

| Simulated new code | PASS | FAIL | NOT SHOWN | NOT MEASURED |
|---|---|---|---|---|
| Ends the collisions, costs nothing | 88 % | **5.3 %** | 6.4 % | 0.3 % |
| The same, 15 % of all frames lost in the room | 86 % | **5.1 %** | 6.1 % | 2.9 % |
| The same as the first, and 0.5 ms later: the offset's mean | 84 % | **9.8 %** | 6.1 % | 0.2 % |
| The same, and 1 ms later: the offset's most | 79 % | **15 %** | 5.9 % | 0.2 % |
| **The offset does nothing:** both codes collide | 1.2 % | 10 % | 89 % | 0.1 % |
| Costs nothing, but both codes double 1 press in 1000 | 46 % | 5.4 % | 48 % | 0.3 % |
| The two gear changers never meet | 0.0 % | 6.0 % | 0.0 % | 94 % |
| Costs nothing, but displays lose track twice as often beside the neighbour (section 3) | 62 % | **32 %** | 5.9 % | 0.5 % |
| Collides twice as often | 0.0 % | 83 % | 16 % | 0.4 % |
| Loses 1 % more presses | **52 %** | 18 % | 29 % | 1.2 % |
| Loses 3 % more | 2.0 % | 88 % | 9.9 % | 0.1 % |
| Loses 5 % more | 0.0 % | 99.6 % | 0.0 % | 0.4 % |
| Loses 8 % more of the forwarded shifts | 0.5 % | 98 % | 1.2 % | 0.5 % |
| Doubles 1 % | 0.0 % | 98 % | 1.5 % | 0.3 % |
| 4 ms later | **37 %** | 60 % | 2.9 % | 0.1 % |
| 6 ms later | **16 %** | 83 % | 1.5 % | 0.1 % |
| One press in ten 20 ms later | 7.9 % | 91 % | 0.8 % | 0.4 % |
| 8.3 ms later (one beacon) | 0.9 % | 99 % | 0.0 % | 0.1 % |
| 8.3 ms later on one radio only | 11 % | 89 % | 0.6 % | 0.1 % |
| 4 % of the presses 0.1 to 0.6 s late | 0.4 % | 96 % | 3.9 % | 0.2 % |
| Displays miss 1 point more | **50 %** | 46 % | 2.5 % | 0.6 % |
| Displays miss 3 points more | 0.0 % | 99.6 % | 0.0 % | 0.4 % |
| Displays lose track in one segment of five | **29 %** | 68 % | 2.4 % | 0.3 % |

So a PASS excludes 3 % more lost shifts, 1 % doubled, one beacon more delay on both radios, and
3 points more missed frames, about nine times in ten or better. The report says beside `RESULT: PASS`:

> It does not exclude a small harm: of simulated new codes that lose 1 % more shifts a run fails 18 %,
> of those 4 ms later 60 %, of those whose displays miss 1 point more frames 46 %.
> Nor does it show that the pattern is what helps.

It may not be quoted for more.

**A faultless new code fails 5 % of the runs, and 10 to 15 % if the offset costs its designed
delay,** 0 to 1 ms, on every press. What the delay adds is `p95`. Two gentler rules were tried on 500
to 600 simulated runs each. One that also asks for a mean delay of 2 ms caught 4 ms as often as now
(57 %), but one press in ten 20 ms late only 39 % of the time, not 93 %. A mix of both rules
brought the 17 % false alarms of those runs (1 ms later) down to 11 %, and the 93 % to 82 %. So
the limit stays, and a `p95` FAIL with nothing else wrong is weak evidence.

`& $py tools\offset_bench.py simulate --rounds 1000` makes the table again;
`--bare` takes the limits word for word.

## 2. What these boards can show, and what not

Only one board of a bicycle sends 120 beacons a second: the rear gear changer. A front one in
its group sends one in 30 and listens to the rear. So the second fast sender has to be another
board. The nRF5340 DK can be it: its network core ran as a neighbour's gear changer on
2026-12-18. Its offset stays off, so it is a bicycle with old firmware, with both codes.

**Can be shown:**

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
- Two bicycles that both have the offset. On 2026-12-18 that lost no press either.
- **Whether it is the pattern that helps.** The offset's code also keeps the exact beacon rate,
  while a gear changer without it runs a little fast: by 120 µs a second on the nRF5340
  (section 8), by 240 on an nRF54L15 on 2026-12-18. So the two slide past each other even without a
  pattern. An offset that is not switched on at all is caught (table above); one that keeps the
  rate and does not move the beacons may pass. `fo_stamps.py` shows the pattern (section 8).
- More than two bicycles, distance, bodies, bicycles that move. The neighbour is up to
  8 dB weaker than the other boards at the same place. Put it nearer to the front and the
  lever than the rear is.
- Presses out of standby. Here the rear is always awake.
- An active Bluetooth connection. The MPSL images advertise; no phone is connected.

## 3. What to expect

- Old code beside the neighbour: about a third of the segments collide (9 of 36 lost presses on
  2026-12-18, 29 of 36 were affected on 2026-12-16), with 1 to 2 % of the presses lost.
- New code beside the neighbour, which sends evenly: no segment covered for long, no press lost
  for that reason, P95 about 2 to 3 ms worse than alone (arm 3 of 2026-12-18: 0 of 1515 lost).
- Displays beside the neighbour: as many frames missed with either code, since the beacon they
  hear is never moved. **Losses of track may double with the new code.** The two beacons
  then slide past each other, so more segments get a short gap in place of a few with a long
  one. On 2026-12-18 the display of the even gear changer lost track 15 times beside a moving
  one, 7 times beside an even one; the other display never did. If that happens here, `track`
  fails in about a third of the runs though the shifts gain. The `track` and `missed` lines give
  the counts without a neighbour too: if those are equal, the FAIL is this effect. The limit is
  the plan's and stays.
- Without a neighbour: no difference that can be seen, or up to 1 ms.
- Rear shifts take about 40 to 60 ms as the PC sees them. It asks every 8 ms or so, so a time is
  good to about that. Forwarded ones take about 145 ms.

If the old code hardly ever collides, the run is NOT MEASURED. That is no proof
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
about 85 minutes without anybody. Somebody has to be at the bench for step 4 only: an image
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

   **Commit of the images (the runner fills this in): `________`**

   ```powershell
   $c   = '________'                          # the 8 characters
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
   & $py tools\offset_bench.py near --near-port $near        # 15 lines, all "ok"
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
   & $py tools\offset_bench.py run @a --blocks 1 --out build\offset_bench\trial_$day.jsonl
   ```

   About 5 minutes. Look for: ten lines without INVALID or RESTART, and few lost in the
   segments marked `alone`. The trial never counts. Then:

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
| 2, NOT MEASURED | The rig, not the offset, or the two gear changers never met. The lines say what | Repair it, or move the neighbour nearer, and start a new file |
| 3, NOT SHOWN | Nothing broken, but no help seen, or one or two shifts more doubled | The owner decides, with the numbers |

A `look:` line says that the script stopped before a block began, and why, or that the console
of the lever or the neighbour went away. The debug
probe can do that alone, so it does not count as a restart. Look whether the board still runs
before you unplug it: `kernel uptime` in its shell, if the console comes back.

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

`archive\spikes\act_latency\tools\fo_stamps.py --dev 30003 --secs 25` made the lines on the
air. The bike light #23199 was sending at the time, and a trainer (type `0x11`) too.

**Not tried on hardware:** the rear, the front and the lever with these images, `prove`, `run`,
the two 4 Hz displays, whether the images advertise, and a collision of the neighbour with
anything.
