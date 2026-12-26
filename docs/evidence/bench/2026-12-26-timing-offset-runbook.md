# The timing offset with real gear changers: limits and bench steps

**No run has been made.** `tools/offset_bench.py` has never talked to a board.
`tools/test_offset_bench.py` checks its procedure and its limits on invented boards.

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
| `p95` | P95 no more than 3 ms worse | Rear shifts, no neighbour. FAIL if it is over 3 ms worse and chance explains it at most once in 100 |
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
  of one that ends the collisions, 87 % failed. Two equal codes failed every time. So a
  limit fails only when chance hardly explains the difference. The price: small faults can
  pass (table below).
- **A fixed order, not a random one:** off on on off off on on off, first direct, then MPSL. A slow
  change of the room then hits both codes alike, and nobody can pick an order.
- **A neighbour.** The plan names only one bicycle's boards. One bicycle cannot show the
  collisions the offset is for, so a second 120 Hz gear changer was added.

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
- the times scatter so much that 12 ms more would not break `p95`.

A restart with the new code is a FAIL even then.

**Nothing bad is dropped in silence.** The report has a line for every invalid press and
every block that broke off, with the reason. *Lost* is a press that moved nothing.
*Doubled* is one that ran twice, or ran at the other gear changer too. *Late* is above.
*Invalid* is a press the rig spoiled: a gear that could not be read, a press sent over 100 ms
late, a lever that did not count the press, a neighbour that did not send when it should.

**How far to trust a result.** 1000 simulated runs a line. The numbers put into the
simulation are guesses from the runs of 2026-12-16 to 12-23.

| Simulated new code | PASS | FAIL | Other |
|---|---|---|---|
| Ends the collisions, costs nothing | 90 % | **2.3 %** | 7.5 % |
| The same, 15 % of all frames lost in the room | 87 % | 2.8 % | 10 % |
| The same, and 1 ms later, about what the offset costs by design | 82 % | **12 %** | 6.5 % |
| Equal to the old code, both collide | 0.9 % | 7.7 % | 91 % NOT SHOWN |
| Costs nothing, but both codes double 1 press in 1000 | 49 % | 2.4 % | 49 % |
| Collides twice as often | 0 % | 86 % | 14 % |
| Loses 1 % more presses | **53 %** | 14 % | 32 % |
| Loses 3 % more | 0.6 % | 89 % | 11 % |
| Loses 5 % more | 0 % | 99 % | 0.7 % |
| Loses 8 % more of the forwarded shifts | 0.2 % | 98 % | 1.6 % |
| Doubles 1 % | 0 % | 97 % | 2.6 % |
| 4 % of the presses 0.1 to 0.6 s late | 0.3 % | 96 % | 4.1 % |
| 4 ms later | **41 %** | 56 % | 2.8 % |
| 6 ms later | 19 % | 79 % | 1.3 % |
| 8.3 ms later (one beacon) | 1.8 % | 98 % | 0.1 % |
| 8.3 ms later on one radio only | 12 % | 87 % | 1.0 % |
| Displays miss 1 point more | **88 %** | 6.8 % | 5.4 % |
| Displays miss 3 points more | 0.2 % | 99.5 % | 0.3 % |
| Displays lose track in one segment of five | 33 % | 65 % | 2.4 % |

So a PASS excludes 3 % more lost shifts, one beacon more delay, and 3 points more
missed frames, about nine times in ten or better. It does **not** exclude 1 % more lost shifts,
4 ms more delay or 1 point more missed frames, and may not be quoted as if it did.
`python tools\offset_bench.py simulate --rounds 1000` makes the table again;
`--bare` takes the limits word for word.

## 2. What these boards can show, and what not

Only one board of a bicycle sends 120 beacons a second: the rear gear changer. A front one in
its group sends one in 30 and listens to the rear. So the second fast sender has to be another
board. The nRF5340 DK can be it: its network core ran as a neighbour's gear changer on
2026-12-18, with the same offset rule. The offset is switched on it at run time, so both
"bicycles" always run the same code.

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
- A neighbour with old firmware beside a new one. On 2026-12-18 that lost no press.
- More than two bicycles, distance, bodies, bicycles that move. The neighbour is up to
  8 dB weaker than the other boards at the same place. Put it nearer to the front and the
  lever than the rear is.
- Presses out of standby. Here the rear is always awake.
- An active Bluetooth connection. The MPSL images advertise; no phone is connected.

## 3. What to expect

- Old code beside the neighbour: about a third of the segments collide (9 of 36 lost presses on
  2026-12-18, 29 of 36 were affected on 2026-12-16), with 1 to 2 % of the presses lost.
- New code beside the neighbour: no segment covered, no press lost for that reason, P95
  about 2 to 3 ms worse than alone.
- Without a neighbour: no difference that can be seen, or up to 1 ms.
- Rear shifts take about 40 to 60 ms as the PC sees them. It asks every 8 ms or so, so a time is
  good to about that. Forwarded ones take about 145 ms.

If the old code never collides, `helps` and `covered` are NOT SHOWN. That is no proof
against the offset: move the neighbour nearer, and start a **new** file.

## 4. What is needed

| Board | Identity | Role |
|---|---|---|
| Adafruit Feather nRF52840 | USB serial `755972D7183A6183`, drive `FTHR840BOOT` | rear gear changer |
| Pro Micro nRF52840 | USB serial `EE6986854FD72803`, drive `NICENANO` | front gear changer |
| nRF54L15 DK | J-Link `1057737173`, console last on COM11 | lever |
| nRF5340 DK | J-Link `1050006310`, console COM5 | the neighbour's gear changer |
| Garmin ANT stick | USB serial `006` | a 4 Hz display on the rear and one on the front |

**The nRF5340 DK is also a stick of the
[two masters run](2026-12-26-two-masters-ble-runbook.md).** Do that run first, or put its
image back afterwards (step 10). That run uses the Feather and the Garmin stick too.

**Time** (estimated, no run has been timed): about 15 minutes of hands-on preparation,
steps 1 to 8, then about 85 minutes without anybody. Somebody has to be at the bench for one
thing only: the double-tap on the Feather in step 4. Building takes about 25 minutes
before that and needs no board: all 11 images were built from `46beb81e` on 2026-12-26.

## 5. Steps

`python` is `C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe`. Run from `<repo>`, in one
PowerShell window.

0. **Build all images from one commit,** before going to the bench. The branches for standby
   and for two levers have to be in it.

   ```powershell
   .\scripts\build_offset_bench.ps1
   ```

   It refuses a tree with changes, checks each image's `.config`, and puts 11 images and
   `SHA256SUMS` into `build\offset_bench\<commit>\`. Each image shows its name in its
   shell prompt, such as `on.m.1a2b3c4d:~$`: code, radio (`d` direct, `m` MPSL, `x` neither),
   commit. The script refuses boards that do not belong together.

   **Commit of the images (the runner fills this in): `________`**

   ```powershell
   $c   = '________'                          # the 8 characters
   $img = "build\offset_bench\$c"
   $out = "build\offset_bench\run_$(Get-Date -Format yyyyMMdd_HHmm).jsonl"
   function Say($port, $line) { python -c "import serial,sys,time; s=serial.Serial(sys.argv[1],115200,timeout=0.5); s.dtr=True; time.sleep(1); s.write(b'\r\n'+sys.argv[2].encode()+b'\r\n'); time.sleep(2); print(s.read(9000).decode(errors='replace'))" $port $line }
   python tools\offset_bench.py dry           # must end with exit code 0
   $LASTEXITCODE
   ```

1. **Take the bench lock.** Look for a `bench.lock` under
   `%LOCALAPPDATA%\Temp\claude\**\scratchpad\` and read it. If it is held and names a
   board above, wait. Write yours: who, which boards, since when. Set `$lock` to its path.
2. **Check what is attached,** and note the COM ports. They move; serials do not.

   ```powershell
   python -c "from serial.tools import list_ports; [print(p.device, p.serial_number, p.description) for p in list_ports.comports()]"
   ```

   Set `$rear`, `$front`, `$lever` and `$near` to the ports.
3. **Clear the air on 2457 MHz.** Switch off the bike light (device type `0x23`, #23199), and
   any other lever, gear changer or display. Ask the other sessions what they send.
   Write down what stays on.
4. **Rear: double-tap RESET on the Feather.** It holds a strap image that answers no
   command. The drive `FTHR840BOOT` appears. Then flash, and **prove the way back before
   anything else**:

   ```powershell
   .\scripts\flash_uf2.ps1 -Uf2Path $img\rear_direct_off.uf2 -VolumeLabel FTHR840BOOT -TimeoutSeconds 60
   Say $rear 'eq status'        # look the port up again first; the prompt says off.d.<commit>
   Say $rear 'eq uf2'           # an error as the port goes away is normal
   .\scripts\flash_uf2.ps1 -Uf2Path $img\rear_direct_off.uf2 -VolumeLabel FTHR840BOOT -TimeoutSeconds 60
   ```

   If the drive does not come back after `eq uf2`, stop: double-tap, and do not start the
   run. It would leave the board stuck at its first flash.
5. **Front: the Pro Micro** has held a gear changer image since 2026-12-24 and takes the command:

   ```powershell
   Say $front 'eq uf2'
   .\scripts\flash_uf2.ps1 -Uf2Path $img\front_direct_off.uf2 -VolumeLabel NICENANO -TimeoutSeconds 60
   Say $front 'eq uf2'          # the new image's way back
   .\scripts\flash_uf2.ps1 -Uf2Path $img\front_direct_off.uf2 -VolumeLabel NICENANO -TimeoutSeconds 60
   Say $front 'eq status'
   ```
6. **Lever: the nRF54L15 DK.** Save what it holds, then flash. Only with this script, and without
   `-Erase`.

   ```powershell
   .\scripts\flash_sim_jlink.ps1 -ReadbackPath build\img\l15_before.bin -Serial 1057737173
   .\scripts\flash_sim_jlink.ps1 -HexPath $img\lever_off.hex -Serial 1057737173
   Say $lever 'rm status'
   ```
7. **Neighbour: the network core of the nRF5340 DK.** With `nrfutil` only, never J-Link.
   Save the old image first and look that the file is there; the application core is not touched.

   ```powershell
   $env:NRFUTIL_HOME = 'C:\ncs\toolchains\5f5ef0cea0\nrfutil\home'
   $nu = 'C:\ncs\toolchains\5f5ef0cea0\nrfutil\bin\nrfutil.exe'
   & $nu device read --serial-number 1050006310 --core network --address 0x01000000 --bytes 0x40000 --to-file build\img\n53_net_before.hex
   & $nu device program --serial-number 1050006310 --core network --firmware $img\near.hex --options chip_erase_mode=ERASE_RANGES_TOUCHED_BY_FIRMWARE,verify=VERIFY_READ
   & $nu device reset --serial-number 1050006310
   Say $near 'act status'       # near.x.<commit>, STATUS component ...
   ```

   The read of the network core has not been tried. If it fails, do not go on unless the
   old image is at hand as a file.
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
   python tools\offset_bench.py run @a --blocks 1 --out build\offset_bench\trial.jsonl
   ```

   About 5 minutes. Look for: ten lines without INVALID or RESTART, and few lost in the
   segments marked `alone`. The trial never counts. Then:

   ```powershell
   python tools\offset_bench.py run @a --out $out
   python tools\offset_bench.py judge $out
   ```

   The script flashes the boards itself, warms them up and prints a line a segment. If it stops,
   read why, repair that, and start the same line again: it goes on with the block that
   broke off. After more than two of those it refuses, and a new file is needed. Keep every
   file, also of runs not used.
10. **Put the boards back.**

    ```powershell
    .\scripts\flash_sim_jlink.ps1 -HexPath build\img\l15_before.bin -Serial 1057737173
    & $nu device program --serial-number 1050006310 --core network --firmware build\img\n53_net_before.hex --options chip_erase_mode=ERASE_RANGES_TOUCHED_BY_FIRMWARE,verify=VERIFY_READ
    & $nu device reset --serial-number 1050006310
    ```

    The Feather and the Pro Micro end on a gear changer image that takes `eq uf2`. Leave
    them on it: the Feather's old image answers nothing. Delete the two saved files
    afterwards, since they may hold pairing keys. Release the lock.
11. **Record.** Copy the `.jsonl` and both logs (`.console.log`, `.flash.log`) to
    `archive/benchmarks/<date>-timing-offset/`, write the result beside this page with the
    commit and the report word for word, and update TODO.md.

## 6. How to read the result

| Exit code | Meaning | What follows |
|---|---|---|
| 0, PASS | No limit broken, and beside the neighbour the offset was seen to help | The apps keep the offset. Claim no more than section 1 allows |
| 1, FAIL | The `FAIL` lines name the limits | The apps go back to off, and the owner gets the result. No second run to get a better one: the report shows how clear it is |
| 2, NOT MEASURED | The rig, not the offset. The lines say what | Repair it and start a new file |
| 3, NOT SHOWN | Nothing broken, but no help seen, or one or two shifts more doubled | The owner decides, with the numbers |

A `look:` line says that the console of the lever or the neighbour went away. The debug
probe can do that alone, so it does not count as a restart. Look whether the board still runs
before you unplug it: `kernel uptime` in its shell, if the console comes back.

## 7. Traps

- **An image without `eq uf2` strands the Feather** until somebody presses its button. The
  build script refuses one.
- **Never pipe `flash_sim_jlink.ps1` into `Select-Object -First`:** it kills J-Link half
  way. A plain J-Link connect can leave the DK's probe dead until it is plugged in again.
- **`eq forget` and `rm forget` remove every pairing** of that board, also those of other tests.
- **The neighbour's console** depends on the application core, which has to hand its pins to
  the network core. If `act status` stays silent, that image does not: stop and ask.
- **The network core is reset by the step above, and starts silent.** The script switches it
  on and off and checks that it sends 120 beacons a second.
- **The stick only listens,** so its transmit level does not matter. For anything that sends, use
  level 3: level 4 is the weakest on that stick.
- **A session number is no restart detector:** the gear changers keep it over a warm restart.
  The script reads `kernel uptime` of all four boards before and after every segment.
