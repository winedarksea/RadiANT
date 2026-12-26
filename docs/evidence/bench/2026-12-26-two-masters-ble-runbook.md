# Two masters beside Bluetooth: limits and bench steps

Checked by: nothing automated for the bench steps. **No run has been made**, not
even the smoke test: section 3 says what stopped it.
`tools/test_ant_two_master.py` checks the counting and the limits on made-up
data; `radiant/tests/api/src/test_two_masters.c` is the simulation.

A heart-rate strap with running dynamics (RD) is two ANT+ masters on one radio:
heart rate always, RD once a display opens it. On 2026-12-11 a strap image with
Bluetooth answered 0 of 10 acknowledged requests on its heart-rate channel with
RD open, 3 of 3 with RD closed, and 7 of 10 with RD open but no Bluetooth
([record](../device-profiles/rd-bench-2026-12-11.md)). It has not been
reproduced since. This page says how to do that with enough requests to trust.

**The chip is another one.** The fault was seen on an nRF54L15. The strap here is
an nRF52840 (section 3). The scheduler and the MPSL gate are the same source, but
the timers, the interrupt load and MPSL's own library are not. So "reproduced" on
this board is good evidence of a fault in the shared code. "Not reproduced" is
weaker: it does not clear the nRF54L15, and that run would still be needed.

## 1. Limits, set before any run

Six arms: RD **closed**, RD open at a **random** phase, and RD open at the
**shipped** phase, each on an image with and without Bluetooth. At least 100
requests an arm; the tool sends 200, 200 and 100.

The limit, from the plan: *with RD open, within 5 points of the RD-closed arm,
and no other channel worse.* The tool applies it to the Bluetooth image so:

| Check | Limit |
|---|---|
| Requests acknowledged on the first try, RD open (random, and shipped) | not more than 5 points below RD closed |
| Heart-rate broadcasts lost, RD open | not worse than RD closed |
| RD broadcasts lost | not worse than the same arm without Bluetooth |
| RD heard at all, in each RD-open arm | at least once |
| The run counts at all | 100 valid requests in every arm; 80 % acknowledged with RD closed on both images; 80 % of RD broadcasts heard in the random arm without Bluetooth; the strap itself said, after every block, that Bluetooth was on in one image and absent in the other |

"Worse" means that the 99 % interval of the difference lies wholly above zero.
Intervals come from resampling whole blocks. The image without Bluetooth is
reported beside these and does not decide the result.

**The defect counts as reproduced** if an RD-open arm is more than 5 points
below its closed arm and the 95 % interval excludes zero. The report names the
arms on its `starved` line. An arm in which RD was opened and never heard has a
line of its own: that is a result, not a loss rate.

**Silence counts, in every arm.** A block is done again only if a stick refused a
message, if the strap says RD was not open or closed as wanted, or if its
Bluetooth was not advertising. Before and after each block both sticks have to
answer a request of their own, so a silent block is the strap's, and its requests
count as not acknowledged. If a stick or the strap's console stops answering, the
run stops.

**How far to trust one run.** With a simulated strap that has no fault and loses
5 % both ways, 5 of 60 runs still failed a limit by chance. So a FAIL without a
`starved` arm needs a second run with another seed, judged together with the
first (`--report run1.json run2.json`). A starved strap was found in 15 of 15.

## 2. Why the shipped phase is an arm of its own

The strap opens RD as soon as page `0x4A` arrives, which is in the reply window
of a heart-rate slot. The first RD slot comes one period later. Both channels
have the same period and the same clock, so the RD slots stay the same few
milliseconds behind the heart-rate slots for the whole session. Random phases
almost never land there.

The simulation, two masters, 24 slots each, in steps of 0.05 to 0.1 ms near
the edges and 1 to 30 ms between:

| RD slot behind the heart-rate slot, MPSL gate's shape | Requests acknowledged | RD broadcasts sent |
|---|---|---|
| 1.3 to 1.4 ms | 12 of 12 | **0 of 24** |
| 1.45 to 4.0 ms | **0 of 12** | 24 of 24 |
| 4.05 to 4.4 ms | 12 of 12 | **12 of 24** |
| 4.45 to 5.75 ms | 12 of 12 | **0 of 24** |
| 5.8 to 240.4 ms | 12 of 12 | 24 of 24 |
| 240.5 ms and more | heart rate itself is **not sent**, except at 241.9 to 244.8 ms | 24 of 24 |

In the second row the RD transmit fits the air the heart-rate slot's grant still
holds, so it goes out, and the heart-rate reply window that would have been open
2.19 ms after the beacon is given up for it. Every slot is sent and none is
counted as missed. That is what the 2026-12-11 bench showed: 0 of 10, `missed=0
collided=0`. It is a model of MPSL's arbiter, not a measurement, and the phase of
that bench is not known.

| RD slot behind, the direct backend (no Bluetooth) | Requests acknowledged | RD broadcasts sent |
|---|---|---|
| 1.8 to 2.8 ms and 3.35 to 3.75 ms | **0 of 12** | 24 of 24 |
| 3.8 to 4.15 ms | 12 of 12 | **12 of 24** |
| 245.7 ms and more | **0 of 12**, or heart rate not sent | 24 of 24 |
| all others from 1.3 ms | 12 of 12 | 24 of 24 |

So the image without Bluetooth may do badly in the `shipped` arm too. On the
bench, look at the `shipped` rows first, and at the phase the tool measured there.

An earlier version of this page expected RD never to be sent in the shipped arm.
That came from the test radio asking for a new grant before it looked at the one
held; the real gate does it the other way round (`radiant.gate`,
`test_d2_a_transmit_with_a_refused_booking_rides_the_held_grant`).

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

A complete run takes about 20 minutes (16 to 17 simulated, at 25 s a flash). It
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
`hrm status`, which gives the device number and whether Bluetooth advertises.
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

   Expect `hrm: device #N bluetooth none up ...`, N not 0. Then prove both ways
   back, and flash the same image again after each:

   ```powershell
   python -c "import serial,time; s=serial.Serial('COM14',115200); s.dtr=True; time.sleep(1); s.write(b'\r\nhrm uf2\r\n'); time.sleep(1)"
   python -c "import sys; sys.path.insert(0,'tools'); import ant_two_master as m; m.touch_1200('COM14')"
   ```

   Each must bring the drive back. An error as the port vanishes is normal. If one
   does not, double-tap and stop: do not leave the board on that image. If both
   work, flash `feather_ble.uf2` and do the same once more.
5. **Rehearse without hardware**: `python tools\ant_two_master.py --dry-run`.
   Expect `starved ...: ble shipped`, `RESULT: FAIL`: the simulated strap has
   the fault of section 2.
6. **Smoke test, then run.**

   ```powershell
   $out = "build\img\two_master_$(Get-Date -Format yyyyMMdd_HHmm).json"
   $strap = '--strap-uf2','755972D7183A6183','--ant-image','build\img\feather_ant.uf2','--ble-image','build\img\feather_ble.uf2','--rd-port','COM5'
   python tools\ant_two_master.py @strap --smoke --out build\img\smoke.json
   python tools\ant_two_master.py @strap --out $out
   ```

   The smoke test always ends `NOT VALID`, for want of requests. Look for: requests
   acknowledged in the closed arms, RD heard in both `random` blocks, and a measured
   phase 100 ms further on in `random` than in `shipped`.

   Run the long one in the background; it needs no input. One line a block follows,
   then the report. `$out` is rewritten after every block, so a run that stops keeps
   what it measured. Exit code 0 is PASS, 1 FAIL or NOT VALID, 2 stopped early, 3
   stopped early because a stick or a port went away. `$out.flash.log` and
   `$out.console.log` hold the flash scripts' words and the strap's log.
7. **With the nRF54L15 DK as the strap** instead: save what it carries, use
   `--strap-jlink`, and put it back at the end.

   ```powershell
   .\scripts\flash_sim_jlink.ps1 -ReadbackPath build\img\l15_before.bin -Serial 1057737173
   python tools\ant_two_master.py --strap-jlink 1057737173 --log-port COM11 --ant-image build\img\strap_ant.hex --ble-image build\img\strap_ble.hex --rd-port COM5 --out $out
   .\scripts\flash_sim_jlink.ps1 -HexPath build\img\l15_before.bin -Serial 1057737173
   ```
8. **Leave the Feather on `feather_ble.uf2`.** It can reboot itself. Going back to
   the gear changer image is the coordinating session's to ask for.
9. **Record.** Copy the JSON and both logs to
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
- **"heart rate silent"** or **"strap silent"** beside a block is a result, not a
  mishap (section 1).
- The phase the tool measures comes from arrival times on two USB sticks, so it
  is good to a few milliseconds. The delay asked for is exact to about 1 ms.

## 7. If it is reproduced

Compare the `shipped` arm and the list of blocks by delay with section 2.
`test_two_masters_close_the_first_is_deaf` and
`test_two_masters_close_the_second_is_never_sent` then stand for the real defect.
They assert today's behaviour; their comments say what a fix has to change.
