# Battery builds

How to build `apps/power_meter`, `apps/hrm_ble` and the shift levers of
`apps/remote` for a coin cell, what the battery preset turns off, how the apps
sleep when nobody uses them, and how to estimate the current without a meter.
Written for a firmware engineer who is turning one of these apps into a battery
device. The levers have a section of their own, 11.

Every current on this page is an **estimate**. It comes from software counters
multiplied by datasheet currents, never from a current meter. Measure your own
board before you quote a battery life.

## 1. The preset

Each app has a `lowpower.conf` and a preset symbol it sets:

| App | Preset symbol | What the symbol changes |
|---|---|---|
| `apps/power_meter` | `CONFIG_POWER_METER_BATTERY` | `POWER_METER_IDLE_SLEEP_S` 0 → 120, `POWER_METER_SIM_BUTTON` on, `RADIANT_NRF_LOW_POWER` implied |
| `apps/hrm_ble` | `CONFIG_HRM_BATTERY` | `HRM_OFF_BODY_STANDBY` on (grace `HRM_OFF_BODY_GRACE_S` = 15 s), `HRM_NODE_TICK_MS` 100 → 500, `HRM_SENSOR_SIM_CONTACT_BUTTON` on, `RADIANT_NRF_LOW_POWER` implied |
| `apps/remote` | `CONFIG_REMOTE_BATTERY` | `RADIANT_NRF_LOW_POWER` implied |

These are defaults. A product can override any of them in its own fragment.

The `lowpower.conf` files also turn these off:

| Symbol | Why |
|---|---|
| `CONFIG_LOG`, `CONFIG_CONSOLE`, `CONFIG_UART_CONSOLE` | nothing to print to |
| `CONFIG_SERIAL` | No UART driver is linked, so no UARTE is ever enabled. An enabled UARTE can keep the high-frequency clock running, which costs more than the radio does at four messages a second. The board overlays need no change |
| `CONFIG_SHELL` (power meter and levers) | The rider is driven by sw0 alone. `prov cert` cannot be typed (see section 4). A lever has its buttons; [its README](../apps/remote/README.md#between-presses-and-on-a-battery) lists what they cannot do |

`printk()` still compiles and goes nowhere.

`CONFIG_RADIANT_NRF_LOW_POWER` is reached through an `imply`, the same way
`radiant/samples/hr_transmitter`'s `HR_TX_RELEASE_HFXO` reaches it. It turns on
wherever its dependencies hold. Elsewhere it stays off, with no Kconfig error:

| Build | `RADIANT_NRF_LOW_POWER` | What it does |
|---|---|---|
| Direct backend (no BLE), nRF54L15 or nRF52840 with the 32 kHz crystal | on | Releases the HFXO and stops the radio TIMER between slots: two LF-timed wake edges per slot |
| `hrm_ble` with `ble.conf` (MPSL gate), nRF54L15 | on | Drops the backend's boot-time HFXO request and stops its TIMER between MPSL timeslots. MPSL starts the crystal for each timeslot |
| `hrm_ble` with `ble.conf`, nRF52840 | **off** | The MPSL gate's low-power path needs the GRTC, which only the nRF54L has. Standby, the slow tick and the console-free image still apply. The radio TIMER and HFXO stay on |
| The Bluetooth lever (null RadiANT backend) | does not exist | Nothing to release: the Bluetooth controller starts the crystal for each of its events |
| No 32 kHz crystal (RC or HFXO-synthesised LF clock) | off | The asleep timebase needs the crystal |

The bench gates for the option passed under the owner's ruling of 2026-11-19
(ADR 0025): G1 on the nRF54L15 direct backend, B5 on the nRF52840 (a Pro Micro,
on the equal-power rerun) and G4 on the nRF54L15 MPSL build with BLE connected
for an hour. See section 7 for the one accepted residual.

### The sw0 sense overlay

Each app has `boards/sense_wake_<board>.overlay` for the nRF54L15 DK and the
nRF52840 DK. **Build the preset with it.** It puts sw0 in its GPIO port's
`sense-edge-mask`. The edge is then detected through the pin's SENSE and the
GPIOTE PORT event, which runs with no high-frequency clock. Without the overlay,
Zephyr's `gpio_nrfx` takes a GPIOTE IN channel for the pin. An armed IN channel
keeps the 16 MHz clock (HFINT, or the nRF54L PERI domain clock) requested, which
costs tens of µA on a coin cell.

The boot log says which path the pin took (`PORT/SENSE edge` or `GPIOTE IN
channel`). The levers' overlays do the same for all four buttons, and their log does not
say which path it was. With no console, read the pin's SENSE field over SWD:
`power_meter_sw0_sense` or `hrm_sim_sw0_sense` (0 means an IN channel took the
pin; 2 or 3 means SENSE). The power-diag HFXO fields **cannot** tell the two
paths apart, because the IN channel holds HFINT, not the HFXO.

On your own board, add your wake pin to its port's `sense-edge-mask` in the
same way.

### Commands

The fragment and the overlay are both **image-scoped**. The prefix is the
application directory's basename, which is how sysbuild names the image:

```powershell
# power meter, nRF54L15 DK
west build -b nrf54l15dk/nrf54l15/cpuapp apps/power_meter -- -DRADIANT_BACKEND=nrf `
    -Dpower_meter_EXTRA_CONF_FILE=lowpower.conf `
    -Dpower_meter_EXTRA_DTC_OVERLAY_FILE=boards/sense_wake_nrf54l15dk_nrf54l15_cpuapp.overlay

# heart-rate node, ANT+ only, nRF52840 DK
west build -b nrf52840dk/nrf52840 apps/hrm_ble -- -DRADIANT_BACKEND=nrf `
    -Dhrm_ble_EXTRA_CONF_FILE=lowpower.conf `
    -Dhrm_ble_EXTRA_DTC_OVERLAY_FILE=boards/sense_wake_nrf52840dk_nrf52840.overlay

# heart-rate node, ANT+ and BLE, nRF54L15 DK
west build -b nrf54l15dk/nrf54l15/cpuapp apps/hrm_ble -- -DRADIANT_BACKEND=nrf `
    -Dhrm_ble_EXTRA_CONF_FILE="ble.conf;lowpower.conf" `
    -Dhrm_ble_EXTRA_DTC_OVERLAY_FILE=boards/sense_wake_nrf54l15dk_nrf54l15_cpuapp.overlay
```

Use the prefixed form. On NCS v3.4.0 a plain `-DEXTRA_DTC_OVERLAY_FILE` (or
`-DEXTRA_CONF_FILE`) also reaches the default image, but only when no prefixed
value for the same variable is given (`zephyr_get()` falls back to the global
value for the main image). If you mix the two forms for one variable, the plain
one is dropped without a message. Read the result back from
`build/<dir>/<app>/zephyr/.config` and `zephyr.dts`; `scripts/build_all.ps1`
does this for every row (section 9).

### The regulator

The nRF52840 DK and the nRF54L15 DK both turn the DC/DC converter on in their
board devicetree (`reg1` and `vregmain`, `regulator-initial-mode =
<NRF5X_REG_MODE_DCDC>`), so the DK builds need nothing. `build_all.ps1` reads it
back from `zephyr.dts` on the battery rows.

On a custom board, DC/DC needs its inductor fitted, and you set it in your board
devicetree. On the nRF52840 that is `&reg1 { regulator-initial-mode =
<NRF5X_REG_MODE_DCDC>; };` (`reg0` is the high-voltage stage, which you only
need with VDDH supply). `radiant/samples/hr_transmitter/dcdc_promicro.overlay`
is a worked example. It also explains why REG0 was left alone on the Pro Micro
clones. Without the inductors the chip does not run.

### Bench fragments

Put these after `lowpower.conf`, in this order:

| Fragment | App | Adds |
|---|---|---|
| `power_diag_quiet.conf` | both | `CONFIG_RADIANT_POWER_DIAG` with no log line, and the tracing hooks for CPU load and wake rate. Read over SWD (section 6). With the HFXO release it also brings `radiant_nrf_lp_stats` |
| `power_diag.conf` | `hrm_ble` | The same, with a `power dt_ms=...` log line every 10 s. Needs `console_on.conf` after it |
| `console_on.conf` | both | Log, serial and console back on (and the shell, on the power meter). The UART then costs current of its own, so a number taken with it is not the battery build's number |

## 2. Power meter idle sleep

`CONFIG_POWER_METER_IDLE_SLEEP_S` (120 s in the preset; 0 = never):

- **Idle** means power is 0, or, in CRANK mode, cadence is 0, without a break
  for N seconds.
- **Sleep.** The meter credits the interval in progress and closes its channel.
  It never closes while provenance still has frames to send. A refused close is
  retried. Once `EVENT_CHANNEL_CLOSED` arrives, it stops its work item: no
  update tick, no radio, nothing scheduled. The log says `idle 120 s: closing`,
  then `asleep: channel closed; sw0 or `meter` wakes`.
- **Wake** on sw0 (`POWER_METER_SIM_BUTTON`) or on a shell `meter` command that
  leaves the rider moving. The channel is unassigned and set up again before it
  reopens, as at a mode switch. Its first slot carries the unwritten buffer
  (zeros), not the last page sent before the sleep. The sleep credits no
  energy. A `meter mode` request made while asleep is applied at the wake.
- In CRANK mode the meter looks once per revolution, so at a very low cadence
  the close can come up to one revolution late.

The meter still boots pedalling at 200 W at 90 rpm. In the battery build, sw0
stops the simulated rider, and the meter sleeps 120 s later.

A real power meter would wake on its own motion sensor (an accelerometer's
interrupt or a reed switch) instead of sw0. Give that pin a `sense-edge-mask`
entry as well.

## 3. Heart-rate off-body standby

`CONFIG_HRM_OFF_BODY_STANDBY` (on in the preset):

- With the strap off the chest, the source reports contact lost. Both radios
  report an invalid heart rate at once: ANT+ byte 7 = 0 with a frozen event
  count, and BLE "contact supported, not detected" with a rate of 0, at 1 Hz.
- After `HRM_OFF_BODY_GRACE_S` (15 s, to within one node tick) the node logs
  `off-body standby: no skin contact for 15 s`. It closes the ANT+ channel,
  disconnects BLE collectors, stops advertising, stops the node tick and
  suspends the heart-rate source. Only the source's contact detection keeps
  running.
- Contact back (`off-body standby ends: skin contact back`) restarts all of
  it. The first valid rate follows the source's first fresh report.
- Page 1's cumulative operating time does not count standby. The HRM profile
  defines it as the time the monitor has been active.
- The simulator loses contact only through sw0 (`HRM_SENSOR_SIM_CONTACT_BUTTON`)
  or the timed toggle (`HRM_SENSOR_SIM_CONTACT_TOGGLE_S`). That is why the
  preset turns the button on: without it a standby build never loses contact and
  never sleeps.
- A real source must implement `suspend`/`resume` in `struct hrm_sensor_api`
  and report a regain from its own interrupt (a lead-off comparator) or timer,
  because `poll()` is not called in standby. A source with a `poll()` and no
  `suspend()` is refused standby at boot, and the log says so.
  See `apps/hrm_ble/src/hrm_sensor.h`.

The 500 ms node tick cuts the tick from 10 to 2 wakes a second. BLE still
notifies at exactly 1 Hz, and contact loss is still immediate. A rate that
nobody refreshes goes invalid on ANT+ 3.0-3.5 s after the last report, instead
of 3.0-3.1 s.

### BLE advertising in the battery build

While no central is connected, the node advertises at
`CONFIG_HRM_BLE_ADV_INTERVAL_MS`, 1000 ms by default. In standby it does not
advertise at all. The 1 s interval is the coexistence policy: shortening it
takes air from ANT+ (`docs/hrm-reference-design.md` section 7).

What advertising costs against the ANT+-only node is **not yet measured**.
Bench gate P1 (section 8) measures it. If it turns out to be a large share of
the node's current, the next step is a slow-advertising fallback after N seconds
unconnected. That is an open decision in `TODO.md`. Until then, the interval
stays at 1 s.

### The scale's Bluetooth build

`apps/scale` has no battery preset, but its Bluetooth build (`ble.conf`) follows
the same idea. It advertises every second while it is awake (30 s after the last
activity, at most 120 s), while a pairing window is open, and while it holds a
reading for a phone that has not connected yet
(`CONFIG_RADIANT_BLE_WSS_HOLD_S`, 5 minutes). Then it stops until the next
weigh-in. A connected phone keeps its link, which costs current for as long as it
stays connected. The current has not been measured in any of these states.

## 4. Provenance in the battery power meter

Device provenance stays on in the battery build. It runs no cryptography per
update, so it costs flash and RAM, not current. Provisioning needs the shell
(`provenance pubkey`, `prov cert <hex>`), which the battery build does not have:

1. Flash the console build (no `lowpower.conf`) and provision the unit.
2. Flash the battery build **without erasing the storage partition**. The
   provenance records live in the settings store, and a full erase removes
   them.

## 5. Where the current goes

The reference point is the nRF54L15 `hr_transmitter`, direct backend, HFXO
release on, at 4.06 messages a second as a bidirectional master. G1 arm B
estimated **~40 µA** for the parts the counters see, with the CPU at ~12.6 µA.
Since then the API thread wakes only for work or a deadline, which takes ~4 µA
off (measured 2026-12-06: 45.7 to 29.4 wakes/s, CPU 5.0 to 3.4 ‰,
[record](../archive/benchmarks/2026-12-06-p56-lp-gate/README.md)). The power meter has the
same shape (one master, 8182-count period, 250 ms tick). The heart-rate node has
the same shape plus its node tick.

| Term | µA (estimate) | Cause |
|---|---|---|
| CPU active, 3.4 ‰ at 128 MHz | ~8.8 | ~29 wakes/s: 5 per slot from the low-power path's edges and HFXO callback, slot listens, power-diag |
| CONSTLAT + HFXO | ~9.3 + ~3.2 | Both follow the HFXO request: 4.15 ms per slot |
| Radio RX | 8.8 | the bidirectional master's listen after each transmit |
| Radio TX at 0 dBm, floor | 2.9 + 2.9 | physics |

`archive/benchmarks/2026-12-05-lp-timeline/README.md` breaks the 4.15 ms
request down. The reply window after each transmit dominates it (2.44 ms of
listen and wait), not the 0.9 ms HFXO start-up lead. It also lists the changes
that could cut it, with their risks.

On the MPSL build, Gate G4 estimated ~38 µA for the parts the counters see, with
BLE connected at a 1 s interval. The SoftDevice Controller's own events and
MPSL's ramp are not in that number.

The UART console, when left on, is likely the largest single term. Its current
is not in any datasheet row the estimator uses. This is why the preset drops it.

## 6. Measuring without a meter

There is no current meter on this bench. Two tools turn software counters into
a labelled estimate.

**`scripts/jlink_peek.ps1`** samples a **running** nRF target over the J-Link,
read-only (it never halts or resets it). It reads the clock status registers N
times at randomised intervals, giving the HFXO-running fraction and, on the
nRF54L15, CONSTLAT, each with a 95 % Wilson interval. It also dumps
`radiant_power_diag` before and after the run. `-ExtraSymbol <name>` adds one
RAM byte to every sample, for example `meter_asleep` or `hrm_sim_sw0_sense`.
Keep `2 * JitterMs` at or above 247 ms so the samples do not phase-lock to the
ANT+ slot grid. Read the script's header before first use. It guards against
a J-Link firmware auto-update that bricks the nRF54L15 DK's probe, and it
refuses TI targets.

**`tools/ant_power_est.py`** turns the two snapshots and the sampled duty into a
per-component estimate. Each current is cited from the vendor's product
specification. Components it cannot cite are listed as UNKNOWN and left out of
the total.

```powershell
# image: <app> + lowpower.conf + power_diag_quiet.conf (+ the sense overlay)
.\scripts\jlink_peek.ps1 -Preset nrf54l15 -Serial <probe> -Samples 200 `
    -ElfPath build\<dir>\<app>\zephyr\zephyr.elf -Decode -Json pd.json
python tools\ant_power_est.py --board nrf54l15dk pd.json
# nRF52840 DK: -Preset nrf52840, --board nrf52840
# from power_diag.conf log lines instead: --log console.txt --uart-on
```

Use the NCS toolchain's Python. Notes:

- The struct layout and its torn-read protocol are in
  `radiant/include/radiant/radiant_power_diag.h`.
- On the MPSL build `hfxo_req_us` is only the backend's own request (boot, then
  none). The ANT+ side's duty there is `radiant_nrf_lp_stats.slot_awake_us`.
  The sampled XO.STAT fraction is the whole chip's, BLE included, so use it to
  see what BLE adds.
- The estimate leans high: CPU and radio time are added as if they never
  overlapped, and the HFXO start transient is not modelled.
- Compare arms taken in the same sitting. The room's ANT loss floor (5-8 %) and
  its drift void a single A/B/A.

## 7. The accepted TI residual

Gate G1 (nRF54L15, direct backend, HFXO release on) passed every power and
timing criterion. On air, the TI CC2652 receiver lost slightly more packets with
the release on than with it off. After the CRC-repair delivery fix, the
remaining excess was ~0.3-0.4 percentage points, all of it TI-only RX_FAIL. The
Pro Micro receiver showed no excess. On 2026-11-19 the owner ruled G1 a PASS with
this TI-only excess accepted, as TI receiver sensitivity (no FREQ_TRIM sweep was
done). Archives: `archive/benchmarks/2026-11-18-power-g1/` and
`2026-11-19-power-g1-rejudge/`; ADR 0025.

The untested hypothesis is that the carrier has not fully settled after each
slot's fresh HFXO start, and that the TI's receiver is more frequency-sensitive.
Shortening `CONFIG_RADIANT_NRF_LP_HFXO_STARTUP_US` could therefore make it worse.
Bench gate P2 checks that a battery build shows no excess beyond this residual.

## 8. Bench recipes

**Never flash a battery image on the Pro Micro.** A battery image has no USB,
so the board can no longer be rebooted into its bootloader from the host, and
getting back needs the RST double-tap. Any Pro Micro battery row stays
build-only. The DKs are flashed over J-Link only.

Write each gate's pass criteria down before the sitting. Judge loss against
same-window controls (the Garmin USB-m stick as the reference and a TI
receiver), never against a number from another day.

### P1: preset power

Boards: nRF54L15 DK and nRF52840 DK, each app. For `hrm_ble`: ANT+ only, then
BLE unconnected, then BLE connected (`scripts/ble_central.ps1 -Mode connect`).

1. Build the arm: `lowpower.conf;power_diag_quiet.conf` (BLE:
   `ble.conf;lowpower.conf;power_diag_quiet.conf`) with the sense overlay. The
   console baseline is the same without `lowpower.conf`, plus
   `power_diag_quiet.conf;console_on.conf`.
2. Let it run 60 s, then run `jlink_peek.ps1` with 200 samples and
   `ant_power_est.py` as in section 6.
3. Record: estimated µA, HFXO duty (counter and sampled), CONSTLAT fraction,
   CPU ‰, idle entries/s (the wake rate).
4. **BLE advertising share:** the difference between BLE unconnected and the
   ANT+-only arm on the same board, in the sampled HFXO fraction, CPU ‰ and
   wakes/s. Add a third arm with `CONFIG_HRM_BLE_ADV_INTERVAL_MS=10000` in a
   scratch fragment, so the per-advertisement cost can be separated from the
   MPSL build's fixed cost. Record the result in `TODO.md`'s slow-advertising
   item.

Pass: the battery build lands in G1's ~40 µA class or better, against the
console-on baseline.

### P2: on-air loss

Same images as P1. Same-window A/B/A of the battery build against its console
build, received by the Garmin USB-m stick and a TI receiver at once. Pass: no
loss excess beyond the accepted TI residual (section 7).

### P3: power meter idle sleep

nRF54L15 DK, `pm_l15_lp_bench` (`lowpower.conf;power_diag_quiet.conf;console_on.conf`
plus the sense overlay). Collectors: the Garmin stick and a TI receiver on 0x0B.

1. Boot. Check `sw0: PORT/SENSE edge, low power (SENSE=3)` and the first pages
   at both collectors.
2. Press sw0 (the rider stops). After 120 s: `idle 120 s: closing`, then
   `asleep: channel closed`.
3. Asleep: `jlink_peek.ps1 -ExtraSymbol meter_asleep` reads 1; HFXO about 0;
   energy and update counts unchanged across the sleep (`meter` prints them).
4. Press sw0 again: `awake: ...`; the first page at the Garmin and TI within two
   periods plus reacquisition. The first slot carries zeros. No energy is
   credited for the sleep.
5. Repeat in CRANK mode, with `meter mode crank` sent while asleep.
6. `meter power=0` while asleep must not wake it; `meter power=150 cadence=80`
   must.

Pass: channel closed and HFXO released; wake rate at most about 1 per 60 s
(the API thread's idle wait, `CONFIG_RADIANT_API_IDLE_WAKE_MS`: with the channel
closed it keeps no 50 ms tick), plus whatever the console adds; wake to
first page in ≤ 2 periods plus reacquisition; no energy credited across the
sleep.

### P4: heart-rate standby

nRF54L15 DK, `ble.conf;lowpower.conf;power_diag.conf;console_on.conf` plus the
sense overlay (`node_ble_lp_pd`). Collectors: the Garmin stick and a TI receiver
on HR page 0, and `scripts/ble_central.ps1 -Mode connect`. If the central reports
the node unreachable after a reflash, Windows still holds the old bond: unpair it
through WinRT first.

1. Connect the central; both collectors show a valid HR.
2. Press sw0 (contact lost): invalid HR on both radios within 1 s.
3. At 15 s ± 0.5 s: `off-body standby: no skin contact for 15 s`, BLE
   disconnect, ANT+ lost at both collectors, and no advertisements for 90 s
   (nRF Connect Mobile; the Windows stack does not show advertising timing).
4. Press sw0 again: ANT+ and BLE reacquire. Record the time to the first valid
   HR on each. Page 1's operating time has not advanced across the standby.
5. Repeat with `ble.conf;ble_suppress.conf;lowpower.conf;...`.
6. Control: contact lost for less than 15 s does not enter standby.

### P5: a lever between presses

An ammeter or a power profiler in the DK's current measurement header, with the debugger
unplugged. Without a meter, do steps 1 and 2 with `jlink_peek.ps1` and
`ant_power_est.py` as in section 6 (the RadiANT lever only, with
`power_diag_quiet.conf`): it shows whether the crystal is off and how often the CPU
wakes.

1. Flash `ec_rm_shift_lever_lp_<board>`. Pair it with a gear changer: two buttons held
   for 3 s, with the component's window open. Wait 30 s: the light is off.
2. The mean current over 60 s. It should show one short wake every 5 s and one more every
   60 s.
3. One press, and the charge until the current is back at that level (the channel stays
   open for 3 s). Ten times.
4. Switch the gear changer off and press once: the level of step 2 comes back within
   10 s.
5. Restart the gear changer, press once, and switch it off within a second. The level of
   step 2 comes back within 20 s. This is the rejoin that had no end before.
6. The same with `ec_rm_lever_ble_lp_<board>`: unpaired, then while its link is up and
   quiet, then 20 minutes later when the link has ended. Then press once: it must shift.
   Leave it alone for an hour and press once more: it must shift again.
7. Hold one button down, on each lever, with a clamp or tape. The RadiANT lever: 60 s later its
   radio is off, and only the pull-up of that button is above step 2. The Bluetooth lever: the
   same 20 minutes after the press. The gear changer goes back to standby by its own rule. Let
   go: nothing shifts. Press: it shifts.
8. Repeat step 2 with `ec_rm_shift_lever_<board>` (console on, no preset) as the baseline.

Pass, fixed here before any run: step 2 under 10 µA, no step that stays above it for good
(step 7: above it by more than the pull-up), and every press of steps 3, 6 and 7 shifts.

### P6: a lever's press latency and loss

`tools/two_lever_bench.py run` measures it with a gear changer and two levers on USB: the
rows named `lone` have the time from the press to the shift, and whether it ran. It types
`rm press`, so both arms need the shell.

1. Arm A: `ec_rm_shift_lever_<board>` on both levers. Arm B:
   `ec_rm_shift_lever_lp_bench_<board>` on both. The same board type in both arms. Each
   arm a second time with `CONFIG_REMOTE_LINGER_MS=0` in a scratch `.conf`, so that every
   press comes out of the sleep and opens the channel anew.
2. Blocks in the order A B B A A B, one `run --code new` each, into a file per block.
   Compare the P50 and P95 of the `lone` times, and how many presses did not run.
3. By hand, once: a real button after an hour without a touch, 20 times.

Pass, fixed here before any run: B's P50 and P95 no more than 2 ms above A's, no more
presses lost than in A by more than chance, and every press of step 3 shifts. An awake
gear changer sends every 8.3 ms, and arm B may let the crystal go between two of those
messages. If B loses more, that is the first thing to look at.

## 9. Build rows

`scripts/build_all.ps1` builds the battery rows and reads back, from `.config`:
`RADIANT_NRF_LOW_POWER` in both directions, `SERIAL` and `LOG` off (and `SHELL`
on the power meter), the preset's defaults. From `zephyr.dts` it reads back the
sw0 `sense-edge-mask` and the DC/DC main stage.

| Row (`-Only`) | Board | Fragments | `RADIANT_NRF_LOW_POWER` |
|---|---|---|---|
| `pm_l15`, `pm_52840dk` | both DKs | none (shell build) | off |
| `pm_l15_lp`, `pm_52840_lp` | both DKs | `lowpower.conf` | on |
| `pm_l15_lp_bench` | nRF54L15 DK | `lowpower.conf;power_diag_quiet.conf;console_on.conf` | on |
| `node_lp`, `node_lp_52840` | both DKs | `lowpower.conf` | on |
| `node_lp_pdq` | nRF54L15 DK | `lowpower.conf;power_diag_quiet.conf` | on |
| `node_ble_lp` | nRF54L15 DK | `ble.conf;lowpower.conf` | on (MPSL) |
| `node_ble_lp_pdq` | nRF54L15 DK | `ble.conf;lowpower.conf;power_diag_quiet.conf` | on (MPSL) |
| `node_ble_lp_pd` | nRF54L15 DK | `ble.conf;lowpower.conf;power_diag.conf;console_on.conf` | on (MPSL) |
| `node_ble_lp_52840` | nRF52840 DK | `ble.conf;lowpower.conf` | **off** (no GRTC) |
| `ec_rm_shift_lever_lp_l15`, `_52840` | both DKs | `shift_lever_four_button.conf;lowpower.conf` | on |
| `ec_rm_shift_lever_lp_bench_l15`, `_52840` | both DKs | the same, `power_diag_quiet.conf;console_on.conf` | on |
| `ec_rm_lever_ble_lp_l15`, `_52840` | both DKs | `shift_lever_ble.conf;lowpower.conf` | does not exist |

Every battery row also carries the board's sense overlay. `sample.yaml` in each
app lists the plain battery builds for twister.

## 10. Leaving a slot empty when nothing changed

This is guidance for sensor makers, not a protocol rule. Neither app does it.

> A broadcast-only sensor may occasionally leave a slot empty when its page
> would repeat unchanged data. Receivers treat this as packet loss. Never leave
> two consecutive slots empty, or more than one in three. Prefer closing the
> channel and sleeping when the data stays unchanged.

The receiver is not told, so every empty slot uses up some of its tolerance for
real packet loss. A RadiANT receiver goes back to searching after 8 misses in a
row (`RADIANT_CHANNEL_RX_FAIL_TO_SEARCH`). Other receivers' limits have not been
measured. For a 4 Hz sensor:

- **Skip only true repeats.** The page is identical to the last one sent, and
  has already been repeated for about 3 s. A receiver detects a stopped wheel or
  crank from repeated frames, so it needs those first.
- **Send, send, skip; never every other slot.** A display may listen to only
  every 2nd or 4th slot. With alternate slots empty, it could land on the empty
  ones every time.
- **Send in the next slot when anything changes.**
- **Never skip a page the profile requires** (common pages 80, 81 and 82, for
  example), or a slot while a command or pairing is in progress. A two-way
  sensor listens only after it transmits, so an empty slot cannot receive.
- **Never skip on an authenticated channel.** With `X_AUTH`, one missing frame
  costs the verification of its own window and of the one before it
  ([radiant-security.md](radiant-security.md) section 3.2).

| Pattern while nothing changes | Current (estimate) | Time between channel drops at 8 % loss (estimate) |
|---|---|---|
| Every slot | ~40 µA | effectively never |
| Skip 1 in 3 | ~32 µA | more than a day |
| Skip every other slot (do not use) | ~27 µA | ~3.6 h |

The currents scale the per-slot part of the section 5 reference point. The drop
times assume independent losses. Neither has been measured.

The saving is small and applies only while the data is frozen, which is when
sleep (sections 2 and 3) saves far more. Empty slots also count as loss in any
link-quality figure. The RadiANT core cannot leave a slot empty on request: a
master with no new page sends its last one again.

A sensor that needs less than one message every 2 s is a different case. See
sparse mode in [radiant-telemetry.md](radiant-telemetry.md) section 8.

## 11. The shift levers

`apps/remote` with `lowpower.conf` (its README has the commands). A lever is asleep nearly
all the time: a press opens the RadiANT channel, or starts Bluetooth advertising, and it
closes again. So the current between presses decides the battery life, with the charge of a
press.

In every build, not only this one, the lever's thread sleeps while no channel or link is
open and nothing has a time. Before, it looked at its flags 50 times a second. What is left
between presses:

| Wake | RadiANT lever | Bluetooth lever |
|---|---|---|
| The lever's thread, and one item on the system work queue: together they feed the watchdog | every 5 s | every 5 s |
| The radio library's thread (`CONFIG_RADIANT_API_IDLE_WAKE_MS`) | every 60 s | none |
| The Bluetooth controller | none | none, when it neither advertises nor has a link |
| The 32 kHz counter's overflow | nRF52840: every 512 s | the same |
| A button | its edge and, 15 ms later, its debounce. While a hold can still pair or forget, every 25 ms | the same |

**Estimates, not measured:**

| Between presses | nRF54L15 | nRF52840 |
|---|---|---|
| Asleep, all RAM kept, 32 kHz crystal on (datasheet) | 2.9 µA | 3.2 µA |
| The wakes above, at an assumed 0.2 ms of CPU every 5 s | 0.1 µA | 0.1 µA |
| **Either lever** | **about 3 µA** | **about 3.3 µA** |
| For comparison: 50 wakes a second | 5-13 µA more | 5-13 µA more |
| For comparison: the 32 MHz crystal never released, console on | hundreds of µA | hundreds of µA |

Left out: the running watchdog, a pull-up while its button is held, the light, and whatever
the board itself draws. The charge of a press is not estimated either.

A Bluetooth lever keeps its link for 20 minutes after the last press
(`CONFIG_REMOTE_BLE_IDLE_S`). In that time its radio wakes for every 31st connection event
and its thread still looks every 20 ms. Neither is in the numbers above.

**A button held down in a bag** (by a strap, by a tool beside it) would keep the lever sending
*held* ten times a second, and the gear changer awake to hear it, until a battery is empty. So
a hold ends after 60 s (`CONFIG_REMOTE_HOLD_MAX_S`), on both levers. The lever sends nothing
more for that button until it has been let go. The RadiANT channel then closes, and the
Bluetooth link ends 20 minutes after the press. What is left is the current of the pull-up
(about 0.23 mA at 3 V with the nRF52840's 13 kΩ, from the datasheet, not measured) for as long as
the button stays down.

- No *released* goes. The gear changer ends the press itself 300 ms after the last *held*
  ([actuator section 16.2](radiant-actuator.md)). A *released* would run the short press of a
  button that also has a double press.
- Who holds a button for 60 s on purpose notices it: a dropper post stops where it is and
  locks, as when the lever is let go, and a button with the *adjust* function stops trimming.
  A held shift has long ended its repeats by then (three gears as delivered).
- A lever with one button sends *released* after 2.9 s already. Held for 15 s it
  looks for a new pairing, and keeps the old one unless a component accepts it.
- Two buttons held together end after 0.4 s, but they pair after 3 s, and after 20 s
  the lever forgets its pairing (ruling 124). A strap over both does that too.

Bench recipes P5 and P6 (section 8) are to measure all of this. Until they have run, treat
this build as untested on hardware.
