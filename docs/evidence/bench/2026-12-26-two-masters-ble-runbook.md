# Two masters beside Bluetooth: limits and bench steps

Checked by: nothing automated for the bench steps, which **have not been run**.
`tools/test_ant_two_master.py` checks the counting and the limits on made-up
data; `radiant/tests/api/src/test_two_masters.c` is the simulation.

A heart-rate strap with running dynamics (RD) is two ANT+ masters on one radio:
heart rate always, RD once a display opens it. On 2026-12-11 a strap image with
Bluetooth answered 0 of 10 acknowledged requests on its heart-rate channel with
RD open, 3 of 3 with RD closed, and 7 of 10 with RD open but no Bluetooth
([record](../device-profiles/rd-bench-2026-12-11.md)). It has not been
reproduced since. This page says how to do that with enough requests to trust.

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
| The run counts at all | 100 valid requests in every arm, and 80 % acknowledged with RD closed on both images |

"Worse" means that the 99 % interval of the difference lies wholly above zero.
Intervals come from resampling whole blocks. The image without Bluetooth is
reported beside these and does not decide the result.

**The defect counts as reproduced** if an RD-open arm is more than 5 points
below its closed arm and the 95 % interval excludes zero. The report names the
arms on its `starved` line.

**How far to trust one run.** With a simulated strap that has no fault and loses
5 % both ways, 8 of 60 runs still failed a limit by chance. So a FAIL without a
`starved` arm needs a second run with another seed, judged together with the
first (`--report run1.json run2.json`). A starved strap was found in 15 of 15.

## 2. Why the shipped phase is an arm of its own

The strap opens RD as soon as page `0x4A` arrives, which is in the reply window
of a heart-rate slot. The first RD slot comes one period later. Both channels
have the same period and the same clock, so the RD slots stay the same few
milliseconds behind the heart-rate slots for the whole session. Random phases
almost never land there.

The simulation, two masters under the MPSL gate's shape, 24 slots each:

| RD slot behind the heart-rate slot | Requests acknowledged | RD broadcasts sent |
|---|---|---|
| 1.5 to 3.75 ms | 12 of 12 | **0 of 24** |
| 3.8 to 4.0 ms | **0 of 12** | **0 of 24** |
| 4.05 to 5.6 ms | 12 of 12 | **0 of 24** |
| 5.8 to 240.3 ms | 12 of 12 | 24 of 24 |
| 240.6 ms and more | heart rate itself is **not sent** | 24 of 24 |

In the second row the scheduler ends the heart-rate reply window 2.08 ms after
the beacon to make room for the RD transmit. The display's frame comes at
2.19 ms. The RD transmit is then refused as well. That would explain the
2026-12-11 result, but it is a model of MPSL's arbiter, not a measurement. On
the bench, look at the `shipped` rows first, and at whether RD is heard there.
The 2026-12-11 record does not say how many RD broadcasts arrived.

## 3. What is needed

| Board | Identity | Role |
|---|---|---|
| nRF54L15 DK | J-Link `1057737173`; console last on COM11 (115200, needs DTR) | the strap |
| Garmin ANT USB-m | USB serial `006` | stick on the heart-rate channel |
| Adafruit Feather nRF52840 | USB serial `755972D7183A6183`; console last on COM14 | stick on the RD channel |

**On 2026-12-26 the nRF54L15 DK was not plugged in.** Someone has to connect it
first. Nothing after that needs hands.

A complete run takes about 20 minutes (15 to 17 simulated, at 25 s a flash). It
flashes the DK ten times. Setting up and putting the boards back takes about
10 minutes more.

## 4. Build

From PowerShell, in `C:\ncs\v3.4.3`. `<repo>` is the absolute path of the
checkout. Quote the `-D` arguments: PowerShell splits at `;`.

```powershell
. <repo>\scripts\env.ps1 -NcsVersion v3.4.3
Set-Location C:\ncs\v3.4.3
west -z C:\ncs\v3.4.3\zephyr build -s <repo>\apps\hrm_ble -d <repo>\build\t2_ant -b nrf54l15dk/nrf54l15/cpuapp -p always -- -DRADIANT_BACKEND=nrf "-Dhrm_ble_EXTRA_CONF_FILE=rd.conf;rd_bench.conf"
west -z C:\ncs\v3.4.3\zephyr build -s <repo>\apps\hrm_ble -d <repo>\build\t2_ble -b nrf54l15dk/nrf54l15/cpuapp -p always -- -DRADIANT_BACKEND=nrf "-Dhrm_ble_EXTRA_CONF_FILE=ble.conf;rd.conf;rd_bench.conf"
west -z C:\ncs\v3.4.3\zephyr build -s <repo>\apps\dongle -d <repo>\build\t2_fe -b adafruit_feather_nrf52840/nrf52840/uf2 -p always -- -DANT_RADIO=core -DRADIANT_BACKEND=nrf -DEXTRA_CONF_FILE=uf2_reboot.conf
```

Copy them to `<repo>\build\img`:

| Built file | Name in `build\img` | SHA-256 of the 2026-12-26 build |
|---|---|---|
| `build\t2_ant\hrm_ble\zephyr\zephyr.hex` | `strap_ant.hex` | `a3690b5d5bb3f01afe89f5abfb0e9e569b54d767e42d2ad66e775e93713dac7f` |
| `build\t2_ble\hrm_ble\zephyr\zephyr.hex` | `strap_ble.hex` | `2b2f0dfc1b3a037df92cc67bdf25f78f65dc883e5d398941ca9307270e98d970` |
| `build\t2_fe\dongle\zephyr\zephyr.uf2` | `stick_feather.uf2` | `a9fd2e1451466b43e6c7190ae83933d842ed395c788053ead000db620a05bbe7` |

One strap image per Bluetooth setting is enough: RD opens and closes at run
time. `rd_bench.conf` lets page `0x4A` say how long the strap waits before it
opens RD, which sets the phase. With 0 the strap behaves as shipped. Never put
that option in a product.

## 5. Steps

`python` is `C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe`. Run from `<repo>`.

1. **Take the bench lock.** Look for a `bench.lock` (file or folder) under
   `%LOCALAPPDATA%\Temp\claude\**\scratchpad\`. If one is held, read who holds
   what, and wait if it names a board above. Make yours in your own scratchpad,
   never at `C:\`.
2. **Check what is attached.** COM numbers move, serials do not.

   ```powershell
   Get-PnpDevice -PresentOnly | Where-Object InstanceId -match 'VID_1366|VID_0FCF|VID_239A' | Select-Object FriendlyName, InstanceId
   ```

   Expect a `VID_1366` device ending in `001057737173`, and the Garmin stick
   (`VID_0FCF&PID_1009`). If the DK is missing, stop.
3. **Clear the air.** Ask the other sessions what they have on 2457 MHz and
   2439 MHz, and nobody may use Bluetooth with the strap. Any other
   transmitter on the bench goes into the record.
4. **Save what the DK carries**, so it can be put back:

   ```powershell
   .\scripts\flash_sim_jlink.ps1 -ReadbackPath build\img\l15_before.bin -Serial 1057737173
   ```

   Expect `Saved ...; the board was reset and is running.`
5. **Make the Feather a stick.** On 2026-12-26 it ran a gear changer image. Its
   console command reboots it into the bootloader, with no button:

   ```powershell
   python -c "import serial,time; s=serial.Serial('COM14',115200,timeout=1); s.dtr=True; time.sleep(.5); s.write(b'eq uf2\r\n'); time.sleep(1)"
   .\scripts\flash_uf2.ps1 -Uf2Path build\img\stick_feather.uf2 -VolumeLabel FTHR840BOOT -TimeoutSeconds 60
   python tools\ant_probe.py --serial 755972D7183A6183
   ```

   An error from the first line as the port vanishes is normal. The last line
   must report the stick. If the drive never appears, stop: do not try other
   images on it. If the Feather already is a stick, skip this step.
6. **Rehearse without hardware**: `python tools\ant_two_master.py --dry-run`.
   Expect `starved ...: ble shipped`, `RESULT: FAIL`: the simulated strap has
   the fault of section 2.
7. **Run.**

   ```powershell
   $out = "build\img\two_master_$(Get-Date -Format yyyyMMdd_HHmm).json"
   python tools\ant_two_master.py --ant-hex build\img\strap_ant.hex --ble-hex build\img\strap_ble.hex --log-port COM11 --out $out
   ```

   Run it in the background; it needs no input. One line a block follows, then
   the report. `$out` is rewritten after every block, so a run that stops keeps
   what it measured. Exit code 0 is PASS, 1 is FAIL or NOT VALID, 2 stopped
   early. `$out.flash.log` and `$out.console.log` hold J-Link's words and the
   strap's log.
8. **Put the boards back.**

   ```powershell
   .\scripts\flash_sim_jlink.ps1 -HexPath build\img\l15_before.bin -Serial 1057737173
   python tools\ant_probe.py --serial 755972D7183A6183 --reboot-to-bootloader
   .\scripts\flash_uf2.ps1 -Uf2Path <the Feather's earlier image> -VolumeLabel FTHR840BOOT -TimeoutSeconds 60
   ```

   The Feather's gear changer image is the coordinating session's to name. If
   it is not at hand, leave the stick image on: it can reboot itself.
9. **Record.** Copy the JSON and both logs to
   `archive/benchmarks/<date>-two-masters-ble/`, write the result beside this
   page, update TODO.md, release your lock.

## 6. Traps

- **J-Link only through `scripts\flash_sim_jlink.ps1`, always with `-Serial`.**
  A plain J-Link connect tries to update the probe and leaves it dead until it
  is replugged. Do not pipe the script into `Select-Object -First`: that kills
  J-Link half way. Copying a hex to the JLINK drive does nothing.
- **Exit code 0 is not proof of a flash.** The tool also wants `O.K.` in
  J-Link's output, and tries twice.
- **No `-Erase`.** The strap's device number is in its settings, at the same
  address in both images. The tool stops if the number changes.
- **The console port can die** with `PermissionError`. That ends the log, not
  the run. If it is dead at the start, give `--device N` with the number from
  an earlier log instead of `--log-port`.
- **Other heart-rate straps in the room** do no harm: both sticks listen for
  the strap's own number only.
- **"heart rate silent"** beside a block is a result, not a mishap (last row of
  the table in section 2).
- The phase the tool measures comes from arrival times on two USB sticks, so it
  is good to a few milliseconds. The delay asked for is exact to about 1 ms.

## 7. If it is reproduced

Compare the `shipped` arm and the list of blocks by delay with section 2. The
two expected failures in `test_two_masters.c` then stand for the real defect,
and a fix is right when both turn into passes, and this bench run passes.
