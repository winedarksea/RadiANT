# Equipment Component Service: bench runbook (written 2026-12-19)

Checked by: nothing re-runs this page. It is the plan for the EC plan's
Phase 7 sitting (blocks B0-B9), written before the sitting. The images it
names are built by `scripts/build_all.ps1 -Only "ec_*"`, which asserts each
image's `.config` and stages it. Record the results in
`docs/evidence/bench/<sitting date>-ecomp.md` and put the raw files (JSON,
console logs, captures) under `archive/benchmarks/<sitting date>-ecomp/`.

Pass limits are written here, before the run, as in the
[fast-beacon record](2026-12-18-fast-beacon-offset.md). Where the plan sets
no gate (brake latency, gear changer latency), the step records figures
only. The room's loss floor is 5-8 % per packet and drifts, so every gate
compares against a **control in the same window or the next one**, never
against an old number.

## 0. Before the sitting

1. **Build the images on the final master**, from a clean tree:

   ```powershell
   . .\scripts\env.ps1 -NcsVersion v3.4.3
   .\scripts\build_all.ps1 -Only "ec_*"
   ```

   The images land in `build\ecomp_<sha>\` (`<sha>` is HEAD's; a
   `-dirty` suffix means the tree had changes, so do not bench those):

   | Folder | What | Use |
   |---|---|---|
   | `mpsl\` | components on `dual.conf` (RadiANT + BLE on the MPSL gate, grant extension on, the adaptive lead on the standby-grid kinds) and the controller dongle | B1-B9 if B0 passes |
   | `direct\` | the same components on `ant.conf`: RadiANT only, direct nRF backend, no MPSL gate, so no BLE | B1-B9 if B0 fails |
   | `common\` | images B0 does not decide: the levers, the bike light, B0's A/B dongle pair | always |
   | `manifest.csv` | each row's board, overlays, flash and RAM bytes, SHA-256 | quote the SHA-256 in the record |

   A full run is about 95 builds. `-Only "ec_bench_*"` rebuilds only the
   bench images.
2. **Take the bench lock.** One session on the bench at a time. Look for
   another session's `bench.lock` under
   `%LOCALAPPDATA%\Temp\claude\**\scratchpad\`; if there is none, take yours:

   ```powershell
   $lock = Join-Path $scratchpad 'bench.lock'
   New-Item -ItemType Directory $lock -ErrorAction Stop | Out-Null   # atomic: fails if held
   Set-Content (Join-Path $lock 'owner') "ecomp-bench $(Get-Date -Format s)"
   # ... the sitting ...
   if ((Get-Content (Join-Path $lock 'owner')) -like 'ecomp-bench*') { Remove-Item -Recurse $lock }
   ```

   Never put the lock at `C:\` (the harness refuses to delete it there).
   Automated steps are pre-approved while you hold the lock. Steps that need
   the owner's hands (marked **HANDS** below) are batched and asked with
   AskUserQuestion, set up first so that one answer covers the batch.
3. **Check the COM ports and serials** with
   `Get-PnpDevice -PresentOnly -Class Ports` and `tools\ant_probe.py
   --serial <SN>`: the numbers below are the last ones recorded, and they
   move.
4. **Prerequisites the build cannot check:**
   - The bench network is the Bluefin OTBR's `RadiANT-Test` on channel 25
     (not `bench_thread.conf`'s `radiant-p4` on 26), with Mosquitto in the
     `radiant-mqtt` podman container on Bluefin, reached at Bluefin's OMR
     (off-mesh routable) address, port 1883. Build the dongle with the
     git-ignored `apps/dongle_thread/network.conf` for that network, last in
     the list so it wins:
     `-DEXTRA_CONF_FILE=thread.conf;bridge.conf;bench_thread.conf;ecomp.conf;bench_ecomp.conf;network.conf`.
     `network.conf` sets the dataset and `CONFIG_ANT_DONGLE_MQTT_BROKER`
     (the OMR address). The broker is off-mesh, so the dongle needs a SLAAC
     address from the border router's OMR prefix: `bridge.conf` enables
     `CONFIG_OPENTHREAD_SLAAC` since 2026-12-20 (before that, `network.conf`
     had to). Subscribe on Bluefin with a time limit, so nothing is left
     running: `podman exec radiant-mqtt timeout 60 mosquitto_sub -t 'radiant/radiant0/#' -v`.
   - Bleak and paho-mqtt in the git-ignored `build\pydeps`:
     `python -m pip install --target build/pydeps bleak paho-mqtt`.
   - Python is `C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe` (written
     `python` below).

## 1. Boards

| Board | Identity (last recorded) | Role in this sitting | Flash with |
|---|---|---|---|
| nRF54L15 DK | J-Link 1057737173; COM10 (VCOM0) the ANT host UART; COM11 (VCOM1, needs DTR) the shell (`eq ...` on an equipment image) and the dongle's log | B0's dongle under test and 120 Hz master; then the **controller dongle** (`mpsl\ec_bench_mpsl_l15_dongle.hex`); in B7 the third component and in B8 the lever | `scripts\flash_sim_jlink.ps1 -HexPath <hex> -Serial 1057737173` (add `-Erase` when the application changes; it wipes the bindings and keys) |
| Adafruit Feather nRF52840 | 755972D7183A6183; COM14 | component A in every block | UF2: the first flash needs a **RESET double-tap (HANDS)**; afterwards `eq uf2` on its console reboots it to `FTHR840BOOT`, then `scripts\flash_uf2.ps1 -Uf2Path <uf2> -TimeoutSeconds 60` |
| Pro Micro (nice!nano clone, crystal) | EE6986854FD72803; COM12 | component B (B4, B7, B8) and a spare lever | from its dongle image: `python tools\ant_probe.py --serial EE6986854FD72803 --reboot-to-bootloader`; from an equipment or remote image: `eq uf2` / `rm uf2`; then `scripts\flash_uf2.ps1 -Uf2Path <uf2> -VolumeLabel NICENANO -TimeoutSeconds 60`. USB-reboot images only (it has no button) |
| nRF52 DK (nRF52832) | J-Link 1050377268; COM15 | the bike light (B2) | `scripts\flash_sim_jlink.ps1 -HexPath common\ec_bench_common_nrf52dk_bike_light.hex -Serial 1050377268 -Device nRF52832_xxAA` |
| Garmin ANT USB-m | serial `006` (0FCF:1009) | B0's burst peer; the PC's RadiANT controller and observer (`ant_component_control.py`, `ant_scan_rate.py`) | not flashed. Power level 3 is 0 dBm; 4 is its weakest |
| TI LaunchXL-CC26x2R1 | XDS110 L1100TY2; ANT COM3 at 57600 | the simulator stick: speed sensor (B3), heart rate (B5), the six sims of B6 and B9 | its dongle image as it is; `tools\ant_sim.py --port COM3 --baud 57600 ...` |
| nRF5340 DK | J-Link 1050006310 | Bluefin's OTBR radio | untouched |
| Phone with nRF Connect | | B1, B6 | **HANDS** |
| Windows BLE | | `tools\ble_component.py` (B1) | remove an old bond in Settings first (a stale bond reads as "Unreachable") |

Not used: the XIAO nRF54LM20A keeps its Matter identity (a full hex would
overwrite the factory data at `0x1F0000`), and the nRF52840 Dongle stays the
Matter controller's HCI on Bluefin.

After the sitting, put the Feather and the Pro Micro back on their stick
images (`dist\radiant_dongle_*.uf2` of the current release) and record what
each board carries in the bench-state memory.

## 2. Where each image goes

`<set>` is `mpsl` or `direct`, chosen by B0. File names are the build rows;
the Feather and Pro Micro images are `.uf2`, the DK images `.hex`.

| Block | nRF54L15 DK | Feather | Pro Micro | Other |
|---|---|---|---|---|
| B0 | `common\ec_bench_common_b0_direct_l15`, then `common\ec_bench_common_b0_mpsl_l15`; then `<set>\ec_bench_<set>_l15_shifting_rear` (both sets, for the A/B) | - | - | Garmin |
| B1 | controller dongle | `<set>\..._feather_fan_three_speed` | - | Garmin, phone, Windows BLE |
| B2 | controller dongle | `..._feather_brake_lever` | - | nRF52 DK bike light |
| B3 | controller dongle | `..._feather_aero_panel`, then `..._feather_aero_panel_speed` | - | TI speed sim |
| B4 | controller dongle | `..._feather_tire_wheel_pump` (front) | `..._promicro_tire_deflate_vent` (rear) | - |
| B5 | controller dongle | `..._feather_fan_three_speed` | - | TI HR sim |
| B6 | controller dongle | `..._feather_strength_lpt` | - | TI six sims, phone, Garmin |
| B7 | `<set>\ec_bench_<set>_l15_suspension_shock` (powered off for the missing member) | `..._feather_dropper_powered` | `..._promicro_suspension_fork` | Garmin as controller |
| B8 | `common\ec_bench_common_l15_shift_lever`, then `common\ec_bench_common_l15_lever_ble` | `..._feather_shifting_rear_link` | `..._promicro_shifting_front_link` | - |
| B9 | controller dongle | strength or fan | tire or suspension | TI sims, a Zwift-style multi-search on the Garmin |

The controller dongle exists only in `mpsl\` (Thread needs the MPSL gate).
**If B0 fails**, the PC is the controller instead
(`tools\ant_component_control.py` on the Garmin), and the steps that only
the dongle can do (the brake-light relay, MQTT automation, the fan sink,
MQTT groups) are recorded as *not run: B0 failed*, not as failures.

Every component and lever has a shell on its console (115200, DTR on; for
example `python -m serial.tools.miniterm COM14 115200 --dtr 1`). The boards
have no button driver, so the shell stands for the buttons: `eq pair app`
or `eq pair remote` opens a component's pairing window, `rm pair <type hex>`
pairs a lever, `rm press <control> [ms]` presses a lever control, and
`eq gear pair` stands for the gear changer's 3 s hold. That leaves few
**HANDS** steps: the first Feather double-tap, power cycles, the phone and
the Garmin Varia.

Conventions in the commands: `$s = 'build\ecomp_<sha>'`, `$set = 'mpsl'` or
`'direct'`, `$raw = 'archive\benchmarks\<sitting date>-ecomp'`, the dongle's
bridge id `radiant0`, and `<uuid>` the binding uuid the dongle logs and
publishes for each component.

## 3. The blocks, in order

### B0 Core: MPSL bursts and the 120 Hz master (decides the image set)

No hands. The two dongle images are the same application
(`apps/dongle_thread`, UART ANT dongle) with one difference: the MPSL gate
with grant extension (`gate.conf` + `CONFIG_RADIANT_GATE_MPSL_EXTEND=y`)
or the direct backend.

1. Flash `common\ec_bench_common_b0_direct_l15.hex` (add `-Erase`).
2. Outbound, the DK as burst master and the Garmin as slave, 100 bursts of
   3 packets (a page 32 command), then of 2 (a tagged answer):

   ```powershell
   python tools\ant_ack_pair.py --master-port COM10 --slave-serial 006 `
       --master-bursts 100 --burst-packets 3 --json-bursts $raw\b0_direct_out3.json
   python tools\ant_ack_pair.py --master-port COM10 --slave-serial 006 `
       --master-bursts 100 --burst-packets 2 --json-bursts $raw\b0_direct_out2.json
   ```
3. Inbound, the Garmin as burst master and the DK as slave:

   ```powershell
   python tools\ant_ack_pair.py --master-serial 006 --slave-port COM10 `
       --master-bursts 100 --burst-packets 3 --json-bursts $raw\b0_direct_in3.json
   python tools\ant_ack_pair.py --master-serial 006 --slave-port COM10 `
       --master-bursts 100 --burst-packets 2 --json-bursts $raw\b0_direct_in2.json
   ```
4. Flash `common\ec_bench_common_b0_mpsl_l15.hex` and repeat 2 and 3 into
   `b0_mpsl_*.json`. Then run the direct image's four arms once more, so
   each MPSL arm has a control on both sides of it in time.
5. The 120 Hz master: flash `mpsl\ec_bench_mpsl_l15_shifting_rear.hex`,
   wake it (`eq gear wake` on COM11; `eq gear` must show the awake grid),
   and count its frames on the Garmin for 60 s:

   ```powershell
   python tools\ant_scan_rate.py --serial 006 --seconds 60 `
       --track <devnum>:0x67:273 --json $raw\b0_mpsl_120hz_idle.json
   ```

   `<devnum>` is the one `eq status` prints. Repeat with a phone connected
   to the component (**HANDS**: nRF Connect, connect, subscribe to Gear
   Changer Data) into `b0_mpsl_120hz_ble.json`. Then flash
   `direct\ec_bench_direct_l15_shifting_rear.hex` and run the same 60 s
   into `b0_direct_120hz.json` as the control.

**B0 passes** (choose `mpsl`) if all of these hold:

- every MPSL burst arm delivers at least 95 of 100 bursts, and no fewer
  than its direct control minus 5;
- no MPSL arm shows a burst that the slave received in part and the master
  reported as completed (the JSON's per-burst result against the slave's
  received packets);
- the 120 Hz MPSL master's frames received, idle and with the phone
  connected, are at least 90 % of the direct control's in the same 60 s
  window length.

Otherwise choose `direct`, take `CONFIG_RADIANT_GATE_MPSL_EXTEND` (and
`ADAPTIVE_LEAD` through `EQUIPMENT_MPSL_FAST_MASTER`) back out of
`apps/equipment/dual.conf` and `apps/dongle_thread/ecomp.conf` afterwards
(owner ruling 21), and leave TODO.md's MPSL burst item open with the
result. A pass closes that item.

### B1 Pairing and security

Set up: flash the controller dongle on the DK (`-Erase`) and
`<set>\..._feather_fan_three_speed.uf2` on the Feather (**HANDS**: the
first double-tap of RESET).

1. **RadiANT pairing, PC as controller** (role head unit). On the Feather:
   `eq pair app`; then

   ```powershell
   python tools\ant_component_control.py --serial 006 --kind fan --device <devnum> pair:app
   python tools\ant_component_control.py --serial 006 --kind fan --device <devnum> `
       get_parameter:6 status
   ```

   The tool sends Request Control itself before a command; an explicit
   `request_control` step is refused as a second request.
2. **RadiANT pairing, dongle as controller** (role coordinator, a second
   slot). On the Feather `eq pair app`, then
   `mosquitto_pub -h <broker> -t radiant/radiant0/<uuid>/act/set -m "pair coordinator"`
   while `mosquitto_sub -h <broker> -t 'radiant/radiant0/#' -v` records to
   `$raw\b1_mqtt.log`. `act/result` must show `pair accepted`, then
   `completed`; `eq sessions` on the Feather shows two slots with the two
   roles.

   How the dongle comes to track the fan at all: the bridge's pairing
   window opens at boot (`CONFIG_ANT_DONGLE_PAIRING_WINDOW_AT_BOOT`) and
   binds the first component of each kind it hears. So the Feather must be
   beaconing before the dongle boots, or reboot the dongle after it is
   (a `-Erase` flash forgets the binding). `act/set` is refused until the
   binding exists.

   Before 2026-12-20 this step passed only while the dongle's own pairing
   window was still open: beside Thread the MPSL gate refuses every grant
   extension, so a burst past its first packet had air only inside a
   scan's tail. The dongle now books the air of a 3-packet burst in each
   window of a component's channel (`radiant_ant_channel_burst_air_set()`).
3. **BLE conformance run** (MPSL set only). `eq pair app` on the Feather,
   then within the window:

   ```powershell
   python tools\ble_component.py --address <Feather BLE address> --kind fan
   ```

   Every check PASS or a SKIP with its stated reason. Then **HANDS**: the
   phone with nRF Connect bonds in a new window (`eq pair app`) and reads
   Fan Data; a legacy-pairing attempt (nRF Connect, "LE Secure Connections"
   off) must be refused.
4. **Replay refused.** No CLI step replays a burst. Use the tool's Python
   interface in a short script kept with the raw data: a
   `ComponentSession` on a `StickLink` sends one command (it completes),
   then `link.send()` sends the same 24 burst bytes again. The component
   must not run the copy (its counter is not above the last accepted,
   actuator 14.1): no second run in `eq status`. While the counter is among the
   last four it accepted, it answers with the first result (actuator 6); after
   four more commands, no answer. (Corrected 2026-12-29: this step said "no answer".)
5. **Bad-tag flood, no lockout.** The same script sends 1000 page 32
   bursts with a wrong tag as fast as the stick takes them, then one good
   command: the good one completes (no lockout; verification is capped at
   200/s, not locked), and page 53 record type 1 (from `query:page=53`)
   shows the failed-tag count.
6. **Two controllers, two radios.** With the dongle's slot (RadiANT) and
   the phone's bond (BLE) both live, command the fan from each; the
   component's page 1 shows who holds control, and a command from the
   lower role is refused while the higher role holds it.
7. **A removed bond cannot reconnect.** `remove_controller:<phone slot>`
   from the PC; the phone (**HANDS**) tries to reconnect and must fail
   encryption.

Records only; each step is PASS or FAIL against the spec section it names
in `docs/radiant-actuator.md` (10.2, 22, 28).

### B2 Brake

Flash `..._feather_brake_lever.uf2` on the Feather and the bike light on the
nRF52 DK. Bind both on the dongle: reset the DK (the window opens at boot),
or press sw0 (**HANDS**). Connect the light:
`mosquitto_pub ... -t radiant/radiant0/<light uuid>/light/set -m connect`.
Then turn it on: `... /<light uuid>/light/set -m "mode 1"` (`light status`
on its console must say mode 1, not 0). The light powers up in mode 0
(`CONFIG_BIKE_LIGHT_INITIAL_MODE`), connect keeps the mode, and a light in
mode 0 takes a page 34 force and stays dark (docs/device-profiles.md, Bike
Lights): sitting b2_s1a, 2026-12-21, relayed to a light in mode 0 and saw
`page 34 off` throughout. Pair the brake: `eq pair app`, then
`... /<brake uuid>/act/set -m "pair"`. The brake image must be built without
`CONFIG_EQUIPMENT_BRAKE_SIM` (scripts/build_all.ps1 turns it off for the
bench rows): with it the lever also toggles itself every 2 s.

1. `eq brake lever on` / `eq brake lever off` (and `eq brake apply on|off`
   for engagement) drive the lever: apply and release 20 times, 2-5 s
   apart.
2. The bike light must go to its brake state within the relay's rules (the
   four rules of future-components 3.8) on every application. Record the
   edge-to-LED time once, with the Feather's console timestamp of the edge
   and the light's console timestamp of the override. **No gate.**
3. **HANDS (optional)**: a Garmin Varia as the light, with page 34. Record
   whether it follows the override.

### B3 Aero

Flash `..._feather_aero_panel.uf2`, pair it to the dongle, and start the TI
speed sensor:
`python tools\ant_sim.py --port COM3 --baud 57600 --profile bike-speed --speed <km/h> --seconds 120`,
one run per speed (each ends by itself; never kill a sim).

1. The automation on MQTT. With the sim on air, open a window for the speed
   sensor alone (`CONFIG_ANT_DONGLE_BIKE_SPEED`, on in `bench_ecomp.conf`
   since 2026-12-21; an older dongle image has no row for `0x7B` and answers
   `unknown_profile`):
   `mosquitto_pub -h <broker> -t radiant/radiant0/pairing/set -m "open bike_speed"`.
   `pairing/result` says `open bike_speed ok`, and the sensor's topics
   appear under its own uuid, the speed in m/s as field key `3`
   (`radiant/radiant0/<speed uuid>/3`). It is the sim's if the dongle's log
   names device 14871 (`ant_sim.py`'s default `--device-number`).

   ```powershell
   python tools\example_aero_automation.py --broker <broker> --bridge radiant0 `
       --panel <panel uuid> --speed-uuid <speed uuid> --speed-field 3 `
       --high 35 --low 28 --seconds 300
   ```

   The thresholds are km/h, as `ant_sim.py --speed` is (the tool converts
   the topic's m/s), and both use a 2105 mm wheel, so 35/28 work as they
   stand. Run the sim at 25, 38 and 25 km/h, not at 28 or 35 exactly: the
   sensor's 1/1024 s event time makes those 28.01 and 34.95, on the wrong
   side of each threshold. Above 35 the panel stows, at
   or below 28 it deploys, with command reason `0x21`, at most one command
   per dwell. Between two sim runs the sensor is silent, its status goes
   *offline*, and the automation sends nothing.
2. Flash `..._feather_aero_panel_speed.uf2` (the panel hears the speed
   sensor directly). **It takes the first `0x7B` sensor it hears**, unless
   `CONFIG_EQUIPMENT_AERO_SPEED_DEVNUM` pins one: on 2026-12-21 it took a
   stranger's stopped sensor. Build it with
   `-Dequipment_CONFIG_EQUIPMENT_AERO_SPEED_DEVNUM=14871`, the sim's default
   number. First check that it follows the sim: after `eq aero mode auto`
   it deploys at 36 km/h and stows at 15 (`eq aero`; a stopped sensor also
   counts values there, so the count alone proves nothing). Stop the sim:
   within the stale time the panel falls back (`eq aero` shows the
   fallback).
3. Lock across a power cycle: `lock` from the PC, then **HANDS**: unplug and
   replug the Feather. It comes back locked and re-locks.

### B4 Tire

Flash `..._feather_tire_wheel_pump.uf2` (front: reference device 6, the
wheel-driven pump, inflates only) and `..._promicro_tire_deflate_vent.uf2`
(rear: device 7, the vent, deflates only). Pair both to the dongle. Give the
pump wheel speed (`eq tire wheel 50`, 5 m/s): it waits for 3 m/s or more.

1. A "Cobbles" preset through the dongle's group:

   ```powershell
   mosquitto_pub ... -t radiant/radiant0/act/group/1/set -m "members <front> <rear>"
   mosquitto_pub ... -t radiant/radiant0/act/group/1/set -m "preset 1 <front>=set_pressure 1800;<rear>=set_pressure 1600"
   mosquitto_pub ... -t radiant/radiant0/act/group/1/set -m "apply 1"
   ```

   with both tires read at 2400 hPa first (`eq tire read 2400` on each).
   "Cobbles" lowers both: the rear deflates and completes, the front
   refuses (it cannot deflate), and the group outcome is *partially
   completed* (`act/group/1/result`).
2. The other direction: set both to 1600 hPa, then a preset 2 raising both
   to 2200 (`preset 2 <front>=set_pressure 2200;<rear>=set_pressure 2200`,
   `apply 2`). The front inflates and completes, the rear refuses: again
   *partially completed*. Together the two show each tire refusing its
   missing direction.

### B5 Fan

Flash `..._feather_fan_three_speed.uf2`; pair it on the dongle as its head
unit. Start the TI heart-rate sim and bind it on the dongle.

1. Step the sim's heart rate through rest, zone 2 and zone 3, one run per
   step (each ends by itself; never kill a sim):
   `python tools\ant_sim.py --port COM3 --baud 57600 --profile heart-rate --bpm <70|130|165> --seconds 120`.
   The fan's speed follows the bridge rule (radiant-bridge 8.4a).
2. Override: shorten the fan's override timeout with
   `set_parameter:<override timeout>,60` from the PC, then `eq fan speed 100`
   on the Feather (its own buttons). The dongle's commands are refused until
   the timeout, then followed again.
3. Stop after T: power the dongle DK off (`flash_sim_jlink.ps1` cannot do
   it; **HANDS**: the DK's power switch). The fan stops after
   `CONFIG_EQUIPMENT_FAN_COMM_LOSS_T_S` (30 s).

### B6 Strength

*Rewritten 2026-12-29: page 2, not page 33, and the gate counts what the
sender transmitted.*

Flash `..._feather_strength_lpt.uf2`; pair it on the dongle. Start six sims
on the TI: `python tools\ant_sim.py --port COM3 --baud 57600 --profile power
--profile heart-rate --profile csc --profile bike-speed --profile
bike-cadence --profile sdm --seconds 420`.

1. **600 attempts at 120 a minute** (`docs/radiant-strength.md` 4.6), 5
   minutes, sets of 10 with no rest between them, the Garmin listening:

   ```powershell
   python tools\ant_strength_accept.py --port <Feather console> `
       --log $raw\b6_console.log --stick 006 --received $raw\b6_received.txt
   ```

   - **Pass** (exit 0): the radio transmitted the head page (page 2) of
     every one of the 600 attempts. The sender logs each from its transmit
     path, not from what it queued.
   - **Fail** (exit 1): an attempt whose page 2 never went on the air.
   - **No verdict** (exit 2): the run did not finish or did not hold 120 a
     minute (a gap over 750 ms between two attempts, or more than 6 attempts
     late by 150 ms), the console log lost lines, or the tool itself failed.
     Run it again.

   The totals also give `log_us`, the longest log call in the radio
   callback (30 us steps). Record it.

   What the Garmin did not hear is **radio loss**, printed apart and not
   gated: at this rate a head page can go out only once. Record the figure.
2. **History over RadiANT, paired controller only.** A reply holds at most
   32 pages, so ask for the last five attempts (25 pages on this device).
   `<last>` is the run's last attempt ID, `last=` on the totals line. With
   the component's app window open (`eq pair app`):

   ```powershell
   python tools\ant_component_control.py --serial 006 --kind strength `
       --keys $raw\b6_keys.json pair:app history:op=ge,from=<last-4>,filter=attempt
   ```

   All five come back, stored (page 2 byte 5 bit 6). Then `eq forget` on the
   component and run `history:...` again with the same key file (without
   `pair:app`): the component no longer knows the key, so no record comes
   back. Pair it on the dongle again if a later step needs it.
3. **History over Bluetooth** (MPSL set, `mpsl\` images; **HANDS**: the
   phone).

   **First without a bond.** `eq forget` removes the component's bonds (step
   2 ran it). Remove the component from the phone's paired devices too, and
   do not open the app window. If a PC is used instead, remove it in Windows
   Bluetooth settings and check that `Get-PnpDevice` lists no
   `BTHLE\DEV_<address>` for it: Windows keeps a bond when the board has
   lost its keys, and that shows as *Unreachable*, which is not this check.
   Connect, subscribe to Attempt Data, Set Data and RACP (note whether each
   subscription is taken), and write
   `01 01 10` to RACP. The write is refused (and any pairing the phone then
   offers fails), and no record arrives.

   **Then bonded** (`eq pair app`, pair the phone). Subscribe again and write
   `01 01 10` to RACP (report all attempts), then `01 01 11` (all sets). The
   store holds at most 64 attempts, so these are the run's last ones: IDs
   without a gap, ending at `<last>`, and RACP answers *success*. One case
   is left to the host suite `ble_ecomp`, since nobody has made it with a phone
   here: a link that is encrypted but not bonded. There the write is taken and
   RACP answers *op code not supported*, with no record. On a phone without
   any pairing the link is not encrypted, so the write itself is refused.
4. **MTU 23** (MPSL set; **HANDS**). Leave the phone's MTU at 23. After
   `eq strength rep`, the Attempt record arrives in more than one
   notification (flags bit 0 *more data*, then the last without it); after
   `eq strength end`, so does the Set record. There is **no Live Data
   characteristic**: this device does not declare feature bit 22, and only
   a device that does has one.

### B7 Dropper and suspension

Flash `..._feather_dropper_powered.uf2`, `..._promicro_suspension_fork.uf2`
and `<set>\ec_bench_<set>_l15_suspension_shock.hex` on the DK (the dongle
is not needed here: the PC is the controller). Pair all three to the PC,
then power the DK off (**HANDS**) so the shock is the missing member.

1. The three-component preset as a group:

   ```powershell
   python tools\ant_component_control.py --serial 006 --kind dropper --device <post> pair:app
   python tools\ant_component_control.py --serial 006 --kind suspension --device <fork>,<shock> ...
   ```

   The member that is off reports *member missing* (unknown), and the
   group is never *completed* over it.
2. **One member on the other radio**: no host tool drives a group across
   both radios, so the fork is commanded over BLE alone (the phone or
   `ble_component.py`) in the same window, and its latency is recorded
   beside the RadiANT members'.
3. Latency classes re-measured with the other radio busy: the post's
   release press-to-page-1 time with the phone connected and writing every
   20 ms. Figures only.

### B8 Gear changer

Flash `..._feather_shifting_rear_link.uf2` (rear primary, forwarding link,
the `0x22` leader, and on the MPSL set the BLE lever central),
`..._promicro_shifting_front_link.uf2` (front), and
`common\ec_bench_common_l15_shift_lever.hex` on the DK.

1. Group the two by their buttons: `eq gear pair` on the front, then on the
   rear (front first). `eq gear` shows *grouped* on both.
2. The `ri` lever: `rm pair 67` on the lever inside the rear's window, then
   `rm press <control>` 200 times; record press-to-acknowledgement times.
   **No gate.** A front shift press is forwarded by the rear (`eq gear` on
   the front shows the forwarded shift).
3. Standby wake: leave the group idle until both drop to the standby grid,
   then one press; record the wake time.
4. The BLE lever (MPSL set only): flash
   `common\ec_bench_common_l15_lever_ble.hex`, `rm pair` against the rear's
   remote window (`eq pair remote`), and repeat step 2's presses.
5. **Two bikes, the 0-1 ms per-slot offset**: `apps/equipment` does not use
   `CONFIG_RADIANT_FAST_SLOT_OFFSET`, so this runs on the spike rig of
   [2026-12-18](2026-12-18-fast-beacon-offset.md)
   (`archive/spikes/act_latency/tools/act_offset.py`) against the
   [2026-12-16 baseline](2026-12-16-two-pairs.md). That record's verdict
   was *do not adopt* on one 4 Hz observer event; rerun only if the owner
   asks for it.

### B9 Coexistence

All the kinds the boards can carry at once (the Feather, the Pro Micro and
the DK as dongle: three components), the TI's six sims, and a Zwift-style
multi-search on the Garmin (`python tools\ant_ack_pair.py --master-port
COM10 --slave-trans-type 0 --zwift-load --gate` is the existing Zwift-load
runner; it needs the DK as a UART dongle, so run it in the B0 slot with the
components on air, or use `tools\ant_scan_rate.py --serial 006 --reopen
4.5` for the multi-search load). No kind loses its guarantees: each block's
pass rule is checked again, in the busy room, for the kinds on air.

The plan asks for all eight kinds at once; the bench has three component
boards. Running eight needs more boards (OWNER: see TODO.md).

## 4. After the sitting

- Release the bench lock (owner check as above).
- Write `docs/evidence/bench/<sitting date>-ecomp.md`: per block PASS/FAIL
  against the limits above, or figures where there is no gate; the image set
  B0 chose; each image's SHA-256 from `manifest.csv`.
- Raw files under `archive/benchmarks/<sitting date>-ecomp/`.
- Restore the Feather and the Pro Micro stick images and the nRF52 DK's
  dongle image; record the board state in the bench-state memory.
- TODO.md: close the MPSL burst item if B0 passed; add what failed.
