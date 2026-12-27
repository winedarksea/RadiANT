# Two masters beside Bluetooth: limits and bench steps

Checked by: nothing automated for the bench steps. **Run once, on 2026-12-26, with
the nRF54L15 DK as the strap: FAIL, the fault is reproduced**
([result](2026-12-26-two-masters-ble.md)). Sections 1 to 7 are as they were for that
run. Section 8 says what differs for the run with the fix.
`tools/test_ant_two_master.py` checks the counting and the limits on made-up
data; `radiant/tests/api/src/test_two_masters.c` is the simulation.

A heart-rate strap with running dynamics (RD) is two ANT+ masters on one radio:
heart rate always, RD once a display opens it. On 2026-12-11 a strap image with
Bluetooth answered 0 of 10 acknowledged requests on its heart-rate channel with
RD open, 3 of 3 with RD closed, and 7 of 10 with RD open but no Bluetooth
([record](../device-profiles/rd-bench-2026-12-11.md)). This page says how to
reproduce that with enough requests to trust.

**With the Feather as the strap the chip is another one.** The fault was seen on an
nRF54L15, and the Feather is an nRF52840 (section 3). The scheduler and the MPSL gate are the same source, but
the timers, the interrupt load and MPSL's own library are not. So "reproduced" on
this board is good evidence of a fault in the shared code. "Not reproduced" is
weaker: it does not clear the nRF54L15, and that run would still be needed.

## 1. Limits, set before any run

Six arms: RD **closed**, RD open at a **random** phase, and RD open at the
**shipped** phase, each on an image with and without Bluetooth.

**The sample is fixed: two runs with different seeds, always both, judged
together** (`--report run1.json run2.json`). That is 400 requests in each closed
and random arm and 200 in each shipped one. The tool says NOT VALID to less. A run
that looks good or bad on its own changes nothing, and there is no third.

The plan's limit: *with RD open, within 5 points of the RD-closed arm, and no
other channel worse.* The tool applies it to the Bluetooth image so:

| Check | It fails when |
|---|---|
| Requests acknowledged on the first try, RD open (random, and shipped) | they are more than 5 points below RD closed, **and** the 99 % interval of the difference lies wholly below zero |
| Heart-rate broadcasts lost, RD open | the 99 % interval of the difference to RD closed lies wholly above zero |
| RD broadcasts lost | the same, against the same arm without Bluetooth |
| RD heard at all, in each RD-open arm | never |
| The strap restarted by itself (Bluetooth image) | once |
| RD closed by itself during a block (Bluetooth image) | in more than one block of an arm |

**The first limit is not quite the plan's.** The plan names 5 points and no
interval. On this many requests chance alone moves the difference by more than 5
points now and then, so the interval was added. The price: a real shortfall of 6 or
8 points can pass. The report says beside each check how much worse it could still
be, and a PASS may claim no more than that.

The intervals take the spread between whole blocks, with Student's t for their
number. The image without Bluetooth is reported beside these and does not decide.

The result is **NOT VALID**, and decides nothing, if an arm lacks requests; if
fewer than 80 % were acknowledged with RD closed on either image, or fewer than
80 % of RD broadcasts heard in the random arm without Bluetooth; if the image
*without* Bluetooth restarts or closes RD; if the strap did not say after every
block that Bluetooth was on in one image and absent in the other; or if too many
blocks were void.

**Void blocks cannot hide a fault.** A block is void, and done again, only if a stick
refused a message, or the strap says that RD was not open or closed as wanted, that
Bluetooth stopped, or that it restarted. An arm may lose one block to each cause and
two in all. Restarts and RD closing are the strap's own doing under the load that is
tested (it closes RD when it no longer hears the display), so with Bluetooth they
are a FAIL and not a gap in the data.

**Silence counts, in every arm.** Before and after each block both sticks have to
answer a request of their own, so a silent block is the strap's, and its requests
count as not acknowledged. If a stick or the strap's console stops answering, the
run stops.

**The defect counts as reproduced** if an RD-open arm fails the first check. The
report names the arms on its `starved` line. An arm in which RD was opened and never
heard has a line of its own: that is a result, not a loss rate.

**How far to trust a result.** From 400 simulated results a line. "Loss" is the
share of messages lost each way; the shares missed are of what the strap would
otherwise have heard.

| Simulated strap | 5 % loss | 10 % loss |
|---|---|---|
| No fault: FAIL by chance | 3.0 % | 2.5 % |
| Deaf with RD open, as on 2026-12-11: FAIL | 100 % | 100 % (300 results) |
| The fault of section 2, shipped arm only: FAIL | 100 % | 99.8 %, the rest NOT VALID |
| Misses 12 % in both RD-open arms (about 10 points): FAIL | 99.5 % | 91.5 % |
| Misses 15 % (at 5 % loss) or 18 % (at 10 %) in the shipped arm only: FAIL | 96.8 % | 94.0 % |

So a fault of 10 points in both arms, or of 15 in the shipped arm alone, is found
nine times in ten. The false FAILs are chance: six intervals of 99 %, each with half
a percent on the side that fails. Three in four came from the four checks of lost
broadcasts. A FAIL is not run again for that; the report shows how clear it is. In the
simulation messages are lost at random. A room where the loss comes and goes will do
worse, which is why the two images take turns.

## 2. Why the shipped phase is an arm of its own

The strap opens RD as soon as page `0x4A` arrives, which is in the reply window
of a heart-rate slot. The first RD slot comes one period later. Both channels
have the same period and the same clock, so the RD slots stay the same few
milliseconds behind the heart-rate slots for the whole session. Random phases
almost never land there.

The simulation, two masters, 24 slots each, in steps of 0.05 ms up to 40 ms
(7.5 ms on the direct backend) and above 238 ms, and 1 ms between. `radiant.api`, `test_two_masters_by_phase`, holds
both sides of every edge of the two tables, for a phase the application asks for
(section 8 has the one row that has changed since):

| RD slot behind the heart-rate slot, MPSL gate's shape | Requests acknowledged | RD broadcasts sent |
|---|---|---|
| 0.05 to 1.4 ms | 12 of 12 | **0 of 24** |
| 1.45 to 4.0 ms | **0 of 12** | 24 of 24 |
| 4.05 to 4.55 ms | 12 of 12 | **12 of 24** |
| 4.6 to 5.95 ms | 12 of 12 | **0 of 24** |
| 6.0 to 240.25 ms, but for the next row | 12 of 12 | 24 of 24 |
| 26.6 to 27.05 ms | **0 of 12** | 24 of 24 |
| 240.3 to 241.7 ms | heart rate itself is **not sent** | 24 of 24 |
| 241.75 to 244.8 ms | **0 of 12** | 24 of 24 |
| 244.85 to 246.25 ms | heart rate itself is **not sent** | 24 of 24 |

In the second row the RD transmit fits the air the heart-rate slot's grant still
holds, so it goes out, and the heart-rate reply window that would have been open
2.19 ms after the beacon is given up for it. Every slot is sent and none is
counted as missed. That is what the 2026-12-11 bench showed: 0 of 10, `missed=0
collided=0`. At 241.75 ms and more the heart-rate slot is the one that follows, and
its own reply window ends past the air RD's grant holds. At 26.6 ms the scheduler
does not open the heart-rate reply window at all: it arms the RD slot behind it
straight away, to have its full 24.6 ms of notice.

It is a model of MPSL's arbiter, not a measurement, and the phase of that bench is
not known. MPSL keeps up to 0.4 ms between two timeslots, which the table leaves
out: with it, RD is not sent up to 6.35 ms, and heart rate not from 239.9 ms.

| RD slot behind, the direct backend (no Bluetooth) | Requests acknowledged | RD broadcasts sent |
|---|---|---|
| 0.05 to 0.4 ms | 12 of 12 | **0 of 24** |
| 1.8 to 2.8 ms and 3.35 to 3.75 ms | **0 of 12** | 24 of 24 |
| 3.8 to 4.15 ms | 12 of 12 | **12 of 24** |
| 245.7 to 245.8 ms | **0 of 12** | 24 of 24 |
| 245.85 to 246.25 ms | heart rate itself is **not sent** | 24 of 24 |
| all others | 12 of 12 | 24 of 24 |

So the image without Bluetooth may do badly in the `shipped` arm too. On the
bench, look at the `shipped` rows first, and at the phase the tool measured there.

An earlier version of this page expected RD never to be sent in the shipped arm.
That came from the test radio asking for a new grant before it looked at the one
held; the real gate does it the other way round (`radiant.gate`,
`test_d2_a_transmit_with_a_refused_booking_rides_the_held_grant` and
`test_d2_held_air_is_asked_first_and_to_the_frames_end`).

## 3. What is needed

| Board | Identity | Role |
|---|---|---|
| Adafruit Feather nRF52840 | USB serial `755972D7183A6183`; console last on COM14 | the strap |
| Garmin ANT USB-m | USB serial `006` | stick on the heart-rate channel |
| nRF5340 DK, a RadiANT stick already | COM5 at 115200. Do not flash it, and do not open it with J-Link | stick on the RD channel |

**Somebody has to double-tap RESET on the Feather first.** On 2026-12-26 it took a
first image by command, one with the null radio backend. That was a mistake: with
that backend the scheduler's thread never sleeps, the shell below it never runs,
and `hrm uf2` does nothing. The board shows its USB port and answers nothing. The
images below have a second way back that needs no thread (step 4), and
the build refuses a null radio on this board. **Neither way has been tried on the
board yet**, so step 4 comes while somebody is there.

What was tried on the bench that day: the gear changer's `eq uf2` and the copy over
UF2 worked, and both sticks opened their channels and answered through the tool.
The Garmin stick also heard an ANT device of type 0x23 (a bike light) on 2457 MHz.

A result takes about 35 minutes: two runs of 17 (simulated, at 25 s a flash). Each
flashes the strap ten times. The smoke test takes about 2 minutes.

The nRF54L15 DK (J-Link `1057737173`, console last on COM11) can be the strap
instead, when it is plugged in: section 5, step 7.

## 4. Build

From PowerShell, in `C:\ncs\v3.4.3`. `<repo>` is the absolute path of the
checkout. Quote the `-D` arguments: PowerShell splits at `;`.

```powershell
. <repo>\scripts\env.ps1 -NcsVersion v3.4.3
Set-Location C:\ncs\v3.4.3
$b = 'adafruit_feather_nrf52840/nrf52840/uf2'
west -z C:\ncs\v3.4.3\zephyr build -s <repo>\apps\hrm_ble -d <repo>\build\f_ant -b $b -p always -- -DRADIANT_BACKEND=nrf "-Dhrm_ble_EXTRA_CONF_FILE=rd.conf;rd_bench.conf"
west -z C:\ncs\v3.4.3\zephyr build -s <repo>\apps\hrm_ble -d <repo>\build\f_ble -b $b -p always -- -DRADIANT_BACKEND=nrf "-Dhrm_ble_EXTRA_CONF_FILE=ble.conf;rd.conf;rd_bench.conf"
```

Copy `build\f_ant\hrm_ble\zephyr\zephyr.uf2` to `build\img\feather_ant.uf2`, and
`f_ble`'s to `feather_ble.uf2`. Before a flash, each `.config` must have
`CONFIG_RADIANT_BACKEND_NRF=y`, `CONFIG_HRM_UF2_REBOOT=y`,
`CONFIG_UART_LINE_CTRL=y` and `CONFIG_FLASH_LOAD_OFFSET=0x26000`.

For the nRF54L15 DK: `-b nrf54l15dk/nrf54l15/cpuapp`, and take `zephyr.hex`.

One strap image per Bluetooth setting is enough: RD opens and closes at run
time. `rd_bench.conf` lets page `0x4A` say how long the strap waits before it
opens RD, which sets the phase; with 0 the strap behaves as shipped. It also adds
`hrm status`, which gives the device number, whether Bluetooth advertises, how often
it began to, and the uptime.
Never put those options in a product.

## 5. Steps

`python` is `C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe`. Run from `<repo>`.

1. **Take the bench lock.** Look for a `bench.lock` (file or folder) under
   `%LOCALAPPDATA%\Temp\claude\**\scratchpad\`. If one is held, read who holds
   what, and wait if it names a board above. Make yours in your own scratchpad,
   never at `C:\`.
2. **Check what is attached.** COM numbers move, serials do not.

   ```powershell
   Get-PnpDevice -PresentOnly | Where-Object InstanceId -match 'VID_1366|VID_0FCF|VID_239A|VID_2FE3' | Select-Object FriendlyName, InstanceId
   ```
3. **Clear the air.** Ask the other sessions what they have on 2457 MHz and
   2439 MHz, and nobody may use Bluetooth with the strap. Any other
   transmitter on the bench goes into the record.
4. **First image, with somebody at the board.** Double-tap RESET; the drive
   `FTHR840BOOT` appears. Then

   ```powershell
   .\scripts\flash_uf2.ps1 -Uf2Path build\img\feather_ant.uf2 -VolumeLabel FTHR840BOOT -TimeoutSeconds 60
   python -c "import serial,time; s=serial.Serial('COM14',115200,timeout=2); s.dtr=True; time.sleep(1); s.write(b'\r\nhrm status\r\n'); time.sleep(1); print(s.read(4000).decode(errors='replace'))"
   ```

   Expect `hrm: device #N bluetooth none starts 0 up ...`, N not 0. Then prove both ways
   back, and flash the same image again after each:

   ```powershell
   python -c "import serial,time; s=serial.Serial('COM14',115200); s.dtr=True; time.sleep(1); s.write(b'\r\nhrm uf2\r\n'); time.sleep(1)"
   python -c "import sys; sys.path.insert(0,'tools'); import ant_two_master as m; m.touch_1200('COM14')"
   ```

   Each must bring the drive back. An error as the port vanishes is normal. If one
   does not, double-tap and stop: do not leave the board on that image. If both
   work, flash `feather_ble.uf2` and do the same once more. It should say
   `bluetooth advertising starts 1`, and still 1 a minute later.
5. **Rehearse without hardware**: `python tools\ant_two_master.py --dry-run`.
   Expect `starved ...: ble shipped`, `RESULT: FAIL`: the simulated strap has
   the fault of section 2.
6. **Smoke test, then run.**

   ```powershell
   $out = "build\img\two_master_$(Get-Date -Format yyyyMMdd_HHmm)"
   $strap = '--strap-uf2','755972D7183A6183','--ant-image','build\img\feather_ant.uf2','--ble-image','build\img\feather_ble.uf2','--rd-port','COM5'
   python tools\ant_two_master.py @strap --smoke --out build\img\smoke.json
   python tools\ant_two_master.py @strap --out "$out-1.json"
   python tools\ant_two_master.py @strap --out "$out-2.json"
   python tools\ant_two_master.py --report "$out-1.json" "$out-2.json"
   ```

   The smoke test ends `NOT VALID`, for want of requests (or `FAIL`, if the strap
   restarted). Look for: requests acknowledged in the closed arms, RD heard in both
   `random` blocks, and a measured phase 100 ms further on in `random` than in
   `shipped`.

   Run the long ones in the background; they need no input. Each ends `NOT VALID`,
   being half of a result. One line a block follows, then the report. The JSON is
   rewritten after every block, so a run that stops keeps what it measured. Exit
   code 0 is PASS, 1 FAIL or NOT VALID, 2 stopped early or refused by `--report`, 3
   stopped early because a stick or a port went away. `<out>.flash.log` and
   `<out>.console.log` hold the flash scripts' words and the strap's log.

   `--report` takes the two runs of one result only. It refuses a smoke or dry run, a
   run that stopped early, a third file, the same seed twice, and two runs with
   different images, device number or set-up.

   **A run that stopped early is done again whole, but look first why.** "The
   strap's USB port is gone" is what a crash looks like: the image ends in the
   bootloader (the drive `FTHR840BOOT` is there). That is a fault of the strap:
   the result is FAIL, although the tool can only say that the run stopped. Record it,
   and find the cause before the next run. Never repeat runs until one happens to
   finish. Keep every file, also of runs not used.
7. **With the nRF54L15 DK as the strap** instead: save what it carries, use
   `--strap-jlink`, and put it back at the end. The script does not write over a file
   that exists. On a second attempt keep the first one's file, and leave out the read.

   ```powershell
   $l15 = "build\img\l15_before_$(Get-Date -Format yyyyMMdd_HHmm).bin"
   .\scripts\flash_sim_jlink.ps1 -ReadbackPath $l15 -Serial 1057737173
   python tools\ant_two_master.py --strap-jlink 1057737173 --log-port COM11 --ant-image build\img\strap_ant.hex --ble-image build\img\strap_ble.hex --rd-port COM5 --out "$out-1.json"
   .\scripts\flash_sim_jlink.ps1 -HexPath $l15 -Serial 1057737173
   ```
8. **Leave the Feather on `feather_ble.uf2`.** It can reboot itself. Going back to
   the gear changer image is the coordinating session's to ask for.
9. **Record.** Copy every JSON and its logs to
   `archive/benchmarks/<date>-two-masters-ble/`, write the result beside this
   page, update TODO.md, release your lock.

## 6. Traps

- **An image for the Feather that cannot reboot itself is lost** until its button
  is pressed. The build refuses one without `hrm uf2`. An image that crashes ends
  in the bootloader. One that hangs with interrupts off does not come back.
- **J-Link only through `scripts\flash_sim_jlink.ps1`, always with `-Serial`.**
  A plain J-Link connect tries to update the probe and leaves it dead until it
  is replugged. Do not pipe the script into `Select-Object -First`: that kills
  J-Link half way. Copying a hex to the JLINK drive does nothing.
- **Exit code 0 is not proof of a flash.** With J-Link the tool also wants `O.K.`
  in the output, and tries twice. With either it asks the strap afterwards for its
  Bluetooth state, which differs between the images.
- **No `-Erase`.** The strap's device number is in its settings, at the same
  address in both images. The tool stops if the number changes.
- **The console port can die** with `PermissionError`. The tool cannot do without
  it: nothing else says whether Bluetooth runs. The run stops there.
- **Other heart-rate straps in the room** do no harm: both sticks listen for
  the strap's own number only.
- **"Bluetooth on" is the strap's own word.** The tool asks for its state after each block,
  and for the count of times advertising began, so a stop inside a block is seen once
  advertising is back. Neither says that every advertising packet went out: MPSL may
  give its air to ANT, and no board here listens for it.
- **"heart rate silent"** or **"strap silent"** beside a block is a result, not a
  mishap (section 1).
- The phase the tool measures comes from arrival times on two USB sticks, so it
  is good to a few milliseconds. The delay asked for is exact to about 1 ms.

## 7. If it is reproduced

Compare the `shipped` arm and the list of blocks by delay with section 2.
It was: the `shipped` arm is in the second row of the first table.

## 8. The run with the fix

The strap's radio core now chooses the phase itself
([ADR 0024](../../decisions.md#adr-0024) decision 6). RD opens half a period behind
heart rate, whatever the moment of its open.

**The six arms still test it.** `delay_ms` still says when the strap opens RD, and
`shipped` still means 0, no bench wait. Neither says where the RD slots land any more.

| | Before the fix | With it |
|---|---|---|
| Phase measured, `shipped` | 1.4 to 4.9 ms | about 123 ms |
| Phase measured, `random` | the delay and 2 to 5 ms | about 123 ms, at every delay |
| Requests acknowledged, `shipped` with Bluetooth | 0 of 200 | as with RD closed |

- **Smoke test:** in place of "100 ms further on in `random`", every block with RD open
  must show a phase of 115 to 131 ms: half of the 246.3 ms period, 2 ms for the
  steps the core chooses in, and the few milliseconds the tool's stamps are off.
- **The limits of section 1 stay as they are**, and one more, which makes them
  stricter, was added on 2026-12-26 before the run: a block with RD open and a measured
  phase outside 115 to 131 ms is a FAIL. The tool does not check it; read the `phase`
  column.
- **The last limit of the result may fail again** ("RD broadcasts lost, against the same
  arm without Bluetooth", +1.2 points). The likely cause is the advertising, not the
  phase. Decided before the run: it is not loosened, and a miss is reported as a FAIL.
  If it is the only miss, it does not count against the fix, which is for the requests,
  but stays open as a finding of its own.
- **The rehearsal** (`--dry-run`) simulates the strap before the fix, so its FAIL
  still only shows that the tool finds the fault.
- The two tables of section 2 hold for a phase the application asks for, but for one
  row: at 26.6 to 27.05 ms 12 of 12 requests are now acknowledged
  ([ADR 0021](../../decisions.md#adr-0021) decision 19). No arm goes there any more,
  so this run says nothing about it.
