# Bench runbook: repeatable checks, by equipment and by test

Checked by: `scripts/check_links.py` for the links. The thresholds are
`tools/ab_gates.toml`'s, which `tools/ant_ab.py` reads; every script and tool
named here is a tracked file. Nothing runs these procedures for you: each one
needs a person at the bench.

Read [`tools/ab_gates.toml`](../tools/ab_gates.toml)'s header first. It
carries the measurement discipline and the conclusions this bench has already
overturned, so they are not reached again.

Records of past sittings are in [`evidence/bench/`](evidence/bench/) and
`archive/benchmarks/`. The treadmill's own on-air checks are in
[`treadmill-reference-design.md`](treadmill-reference-design.md) §7, and the
release gate for the dual-radio reference designs is
[`compatibility-matrix.md`](compatibility-matrix.md).

---

## Equipment

| Board | Used as | Flash or drive it with | Traps |
|---|---|---|---|
| nRF54L15 DK (J-Link OB) | transmitter (`apps/sim`, `radiant/samples/hr_transmitter`); DUT over UART; power-proxy target | `west flash`; `scripts/p4_flash_only.ps1 -Dir <build dir>`; `scripts/jlink_peek.ps1 -Preset nrf54l15` | Its VCOM sends nothing until DTR is asserted (`scripts/capture_log.ps1` does). The log timestamp free-runs across a soft reset, so a climbing uptime after a reflash does not mean the board failed to reset: read the boot banner. Its maximum transmit power is +8 dBm. Use the guarded scripts, never a bare J-Link command script, and never accept a J-Link OB firmware update. |
| Adafruit Feather nRF52840 | the +8 dBm master (level 5 is nRF52-only); a USB DUT | UF2 after a **double-tap of RESET** mounts `FTHR840BOOT`; or SWD through the nRF5340 DK's debug-out header | It has no debugger of its own, and a running release image offers no route into its bootloader (see `SECURITY.md`). Over the debug-out header, confirm J-Link reports a **Cortex-M4** before trusting the flash: a Cortex-M33 is the DK's own SoC. |
| nRF5340 DK | the ztest runner (`scripts/run_ztest_hw.ps1`); SWD for the Feather | `scripts/run_ztest_hw.ps1` | Its VCOM also needs DTR. |
| nRF52840 USB receiver (Pro Micro class) | an independent receiver beside the DUT | its UF2 bootloader (`tools/ant_probe.py --reboot-to-bootloader`) | Two RadiANT USB boards enumerate with the same USB ID: select each by serial. |
| TI CC26x2R1 LaunchXL | the second-vendor transmitter or receiver | `scripts/flash_ti.ps1` | Never point `jlink_peek.ps1` at it. The backchannel traps are in [`testing.md`](testing.md), "Flashing the LaunchXL". |
| Garmin ANT USB-m | the reference receiver for `tools/ant_compare.py` | its own firmware | — |
| Windows host BLE radio | a BLE central | `scripts/ble_central.ps1` | Its connect and re-advertise timings are host numbers, not the device's ([`compatibility-matrix.md`](compatibility-matrix.md) §2). |

Discover COM ports and USB serials at every sitting; the ones in the commands
below are examples.

---

## Before anything: is the bench fit?

**Do not skip this and do not read past a failure.** `ab_gates.toml` requires
A1 and A2 of a sitting to agree inside `repeat_a_max_delta_pp = 0.35`, and its
own rule is that a wider spread *voids the sitting*, so a bench that cannot
repeat produces numbers that look like results and are not. Run the
repeatability check below before any A/B/A.

This room has not passed it: its loss floor has measured 5–8 % and unstable,
and five untouched 300 s repeats once spanned 2.13 pp, six times the gate
([2026-08-15 record](evidence/bench/2026-08-15-sittings.md)). Until it passes,
judge on **same-window controls** instead of on two sittings: every receiver
hears the same master in the same window, and only the gap between a receiver
and the control counts (`tools/ant_compare.py` below, or a control receiver
beside the DUT as the power gates do).

Two warnings, both shown by the repeats in the
[2026-08-15 record](evidence/bench/2026-08-15-sittings.md):

- **Three points can show a trend that does not exist.** Readings that fall
  three times in a row look exactly like a warm-up settling on a usable floor,
  and the next ones can go back up.
- **Do not pick the passing pair.** In a series of repeats, one consecutive
  delta can pass the gate by luck. Choosing it is the same act as moving the
  threshold, which is the failure `ab_gates.toml` exists to prevent. A1 and A2
  are chosen *before* they are read.

---

## Check: repeatability (A1/A2)

**Needs:** a master running `apps/sim`, built for the Feather at +8 dBm; a DUT
receiver (the nRF54L15 DK over UART in this example); sdk-ant, which `apps/sim`
builds against.

**Why the Feather:** transmit power is the one factor shown to move both the
loss and the repeat spread on this bench (0 dBm → +4 dBm took loss from
4.87–7.94 % to 3.07/2.22 % and the spread from 3.07 pp to 0.85 pp), and level 5
(+8 dBm) exists only on nRF52. Every historical floor in `archive/benchmarks/`
was taken with a Feather transmitting.

```powershell
# 1. Build the master at +8 dBm (apps/sim builds with the NCS v3.2.4 bundle):
. .\scripts\env.ps1 -Bundle fd21892d0f -NcsVersion v3.2.4
Push-Location C:\ncs\v3.2.4
west -z C:\ncs\v3.2.4\zephyr build -s <repo>\apps\sim -d <repo>\build\sim_feather `
     -b adafruit_feather_nrf52840/nrf52840/uf2 --sysbuild -p always -- `
     -DANT_MODULE_DIR=<sdk-ant dir> `
     -Dsim_CONFIG_ANT_SIM_DEVICE_NUMBER=33333 -Dsim_CONFIG_ANT_SIM_TX_POWER=5
Pop-Location

# 2. Double-tap RESET on the Feather, then copy the UF2 to its drive:
Copy-Item build\sim_feather\sim\zephyr\zephyr.uf2 <FTHR840BOOT drive>

# 3. Flash the DUT and take A1, then A2 unchanged, immediately after:
.\scripts\p4_flash_only.ps1 -Dir <dongle build dir>
python tools\ant_verify.py --port COM8 --profile power --expect-watts 100 `
       --expect-rpm 80 --device-number 33333 --seconds 300 --json bench-logs\a1.json
```

**Pass:** `|A1 − A2| ≤ 0.35 pp` and `unexplained_loss` 0 on both. The
thresholds then stand and A/B/A sittings can proceed.
**Fail:** the remaining factor is not transmit power. Do *not* re-derive the
thresholds from this bench: that bakes an unexplained fault into the product's
acceptance criteria.

Traps:

- **Pin `--device-number` on both ends, always.** `#14871` is
  `CONFIG_ANT_SIM_DEVICE_NUMBER`'s default, so a wildcard acquire can silently
  lock onto another board running this project's sim firmware. That has
  reported 87 W against 100 before anyone noticed.
- **The sim console's `B-PWR tx page 16` counter is not evidence of
  radiation.** It is the profile's page handler on a timer and advances whether
  or not the channel is on the air.

---

## Check: backend A/B/A (Tier 2)

**Needs:** a fit bench (above); the Feather as DUT; the same master throughout.

Three flashes, sdk_ant → core → sdk_ant, with nothing moved between them, in
one sitting. Then:

```
python tools/ant_ab.py --gates tools/ab_gates.toml a1.json b.json a2.json
```

**Pass:** every required gate passes. The thresholds and the hard rule (A/B/A
in one sitting, never across sittings) are in [`testing.md`](testing.md),
"Tier 2"; that document is the authority and `ab_gates.toml` mirrors it.

Trap: expect `gates.scale` to read **SKIP**. It is legitimately absent for
sdk-ant, and a SKIP must not be recorded as a pass.

---

## Check: the Zwift ride (Tier 3 acceptance)

**Needs:** Windows with Zwift; a power meter, a heart-rate monitor and a
controllable trainer; the release image under test.

Not automatable, and ADR 0001 says so. The clause: *"Zwift pairs a power
meter, a heart-rate monitor and a controllable trainer against a radiant
build, and holds a 30-minute ride with resistance changes taking effect
throughout."* Tier 1 and Tier 2 are necessary and not sufficient.

**Pass:** all three pair, the ride holds 30 minutes, and resistance changes
take effect throughout. Keep a USB capture; how to read one is in
[`testing.md`](testing.md), "Interpreting Zwift USB captures".

The release default is decided in
[ADR 0001](decisions/0001-backend-selection-and-release-default.md), and this
ride is its acceptance condition. The passing rides are recorded in
[its Switchover section](decisions/0001-backend-selection-and-release-default.md#switchover-2026-08-20)
and, for FE-C, in [`zwift-fec-validation.md`](evidence/zwift-fec-validation.md).
Re-run it before changing the release default and after any change to FE-C
control or the channel scheduler.
The nRF52840 Dongle is a release artifact too: before shipping a release,
confirm at minimum that its DFU image enumerates and pairs.

---

## Check: bridge liveness goes STALE

**Needs:** an `apps/dongle_thread` bridge image built with
`CONFIG_ANT_DONGLE_PAIRING_WINDOW_AT_BOOT=y`, so the pairing window opens with
no press of `sw0`; a second board running `tools/ant_sim.py` as the sensor; the
bridge's console.

1. Start `tools/ant_sim.py` on the second board and boot the bridge. The
   console logs `bound device N (type 0x.., trans ..) on channel ..` for the
   binding.
2. Stop the sensor: end `ant_sim.py` and reset its board (`python
   tools/ant_probe.py` resets it), or unplug it. A killed `ant_sim.py` alone
   can leave its master channel on the air.

**Pass:** the console logs `liveness: N field(s) went STALE (...)` for the
bound fields. The bench symbol logs a warning naming itself, so such a capture
can never be mistaken for one from a shipping image.

---

## Comparing against a reference dongle

`tools/ant_compare.py` puts RadiANT receivers head to head with a reference
stick (the Garmin ANT USB-m) and grades each one Equal, Better, Worse or
Inconclusive against rules fixed in the tool before any data exists. It does
not need the bench to be fit in the sense above, because it never compares
two sittings: every receiver hears the same DK master in the same window, so
only the gap between a receiver and the reference counts. The room's
5-8 % moves everyone together. It still costs statistical power, though: at
high loss the Wilson intervals widen and more verdicts come out Inconclusive.
That is the honest result, not a reason to loosen the margin.

```powershell
# 0. Re-read COM ports and the dongle's serial, edit them into the rig, then
#    shake out each phase before the real run:
python tools\ant_compare.py --rig tools\compare_rigs\2026-11-07-fixed.toml --dry-run
python tools\ant_compare.py --rig tools\compare_rigs\2026-11-07-fixed.toml `
       --phases identity,loss --rounds A --set phases.loss.seconds=30 `
       --set phases.loss.repeats=1 --out $env:TEMP\compare-shakeout
# 1. The full run (about 2.5 h, unattended once it starts):
python tools\ant_compare.py --rig tools\compare_rigs\2026-11-07-fixed.toml
```

Its phases are identity, loss (×2), multi, acquire, ladder, acked and usb. The
results directory holds every child's JSON and log, `summary.json` and
`summary.md`. Re-running a subset into the same directory replaces only those
records; `--report-only` re-derives the verdicts without touching hardware.

**A re-placement round is a copy of the rig file.** Edit `[placement]`, any
addresses that moved, and `meta.results_dir`, then rerun with
`--phases loss,ladder`. Antenna and position are part of every figure until a
swap round separates them, so compare against the first run's placement
block, never its numbers alone.

Traps this tool already handles, so don't work around them by hand:

- **It never kills `ant_sim`.** A killed sim leaves its master channels on air.
  Each transmitter runs to its own end, and every phase starts by resetting
  each DK with `ant_probe` until rc 0 (the 5340's first probe after a flash
  often fails).
- **Device numbers are pinned per round and phase** (5340 → 53xxx, 54L15 →
  54xxx), never 14871, so a leftover master is never acquired by mistake. A
  window whose receiver heard a different number is flagged.
- **A short window is flagged**, because a dropped COM port can produce a
  truncated run that still looks like a pass. `wall_s` is each receiver's own
  run time, so this fires for every receiver.
- **A receiver that reboots or loses its port is named.** UART builds send an
  unsolicited STARTUP at boot carrying the hardware reset cause (0x00
  power-on, 0x01 pin or debugger, 0x02 watchdog, lockup, software reset or
  crash), and ant_verify records one that arrives mid-window as
  `receiver_reboots`. A port that dies still writes partial JSON, with
  `port_death` giving the time and the error.
- **`log_port` on a `[[device]]` captures that board's console for every
  window** to `<window>_<device>_console.log`, with every line stamped in host
  time. To classify a drop, compare that log with the ANT side's
  `port_death` time and with `Get-WinEvent` from Kernel-PnP. A console that
  dies at the same moment points at the probe or USB; a fault dump or boot
  banner points at the firmware. An unknown device key is warned about, not
  dropped silently.
- **ant_compare and every tool here use a 1 s USB read, never a short one.**
  Under libusb-win32 a read timeout that lands as a frame arrives loses that
  frame whole, and any reply can land on a short read's expiry.
  `tools/ant_reset_loop.py` measures this.
- **A RadiANT ant_sim master runs at the part's maximum.** It never sets
  power, so it transmits at +8 dBm on the 54L15 and +5 dBm on CC26xx. Signal
  figures from a 54L15 master taken before that maximum rose from +4 dBm
  ([record](../archive/benchmarks/2026-11-07-reset-and-power/README.md)) are
  not comparable with later ones. An explicit level 3 is a true 0 dBm.
- **The fine ladder sends every rung as a raw register value**, named levels
  included, so no bridge level mapping can move a rung. (Sent as LVL_4, its
  +4 rung would now measure +8.) The levels ladder still sends named levels,
  so against a RadiANT transmitter its LVL_4 rung reads at the ceiling.
- **The 54L15's fine ladder bottoms out at −28 dBm.** Its −40/−46 dBm settings
  are 11-bit register values, and the wire's custom TX-power byte is one byte.
  If no knee is reached, move the transmitter away; don't extrapolate.

---

## Power without a meter

There is no current meter on this bench, and the DKs have none built in. Every
power figure here is an **ESTIMATE**: a software proxy multiplied by a typical
current from the vendor's datasheet. Use these numbers to compare arms of one
build measured the same way. They are not absolute currents, and nothing here
can be quoted as one.

### The method

1. **Build the image with the proxy.** Add `power_diag_quiet.conf` (no console;
   the `radiant_power_diag` struct is read over SWD) or `power_diag.conf` (a
   `power dt_ms=...` log line every 10 s) to the sample's
   `-DEXTRA_CONF_FILE`. The struct holds free-running counters: HFXO request
   time, radio TX/RX on-time and op counts, CPU active time, idle entries and
   the CONSTLAT state. Its layout is in
   `radiant/include/radiant/radiant_power_diag.h`.
2. **Sample the hardware and dump the struct, with the target running:**

   ```powershell
   .\scripts\jlink_peek.ps1 -Preset nrf54l15 -Serial 001057737173 -Samples 200 `
       -ElfPath build\<dir>\hr_transmitter\zephyr\zephyr.elf -Decode -Json pd.json
   ```

   It reads `CLOCK.XO.STAT` and `POWER.CONSTLATSTAT` 200 times at random
   intervals of 150–450 ms, so the samples cannot phase-lock to the 246 ms slot.
   It reports each as a fraction with a 95 % Wilson interval. It dumps the
   struct before and after the sampling run, about 60 s apart. It never resets
   or halts the core: `connect` plus `mem32` only, behind the
   `exec DisableAutoUpdateFW` guard and a read-only whitelist. Check that the
   run reports `liveness: running` and that `power_diag uptime advanced` matches
   the planned sleeps. Exit 3 means J-Link mentioned security, erase or unlock.
   Stop there and answer nothing. Never point it at TI. Keep reads under about
   4 s apart: longer gaps have lost the target for the rest of the session
   (`Could not read memory`). Use several short sessions at the default
   150–450 ms spacing instead.
3. **Turn the counters into an estimate:**
   `python tools\ant_power_est.py --board nrf54l15dk pd.json`. It differences
   the two snapshots and takes the sampled HFXO duty and CONSTLAT fraction from
   the same file. It prints a cited row for each component and leaves out any
   current it could not verify (marked UNKNOWN). `--hfxo-row X2` swaps the HFXO
   row for the crystal-core standby current, which gives a lower bound. With
   `--log console.txt --uart-on` it reads the firmware's log lines instead.
4. **Confirm the arm is on the air.** Leave the struct alone for this check
   and run `tools\ant_verify.py --profile heart-rate --device-number 12345` on
   another board. A counter showing radio ops proves the scheduler ran them. It
   does not prove a receiver heard them.

Caveats:

- **Datasheet rows are typical values at 25 °C and 3 V.** The model adds radio
  and CPU time as if they never overlap. The HFXO row is "TIMER10 at 32 MHz on
  HFXO" (ITIMER3), which runs higher than the stack's 1 MHz TIMER20. Both push
  the total high.
- **The probe is attached while it samples** (DHCSR `C_DEBUGEN` reads 1). A
  debug session can hold clocks or power domains that the target would release
  on its own. In the default build that changes nothing, because the stack
  holds the HFXO from radio init until reset
  (`CONFIG_RADIANT_NRF_LOW_POWER` has no default, so it is off unless a
  fragment such as `lowpower.conf` turns it on). On a build that releases the
  HFXO, compare the sampled duty with the struct's `hfxo_req_us` before trusting
  either, and leave a span unattached: at Gate G1 the unattached span read the
  same as the attached one, so the probe did not hold the crystal. The probe
  does *not* force CONSTLAT on: an MPSL image reads 0/200 with it attached.
- **`power_diag_quiet.conf` already turns off LOG, SERIAL, CONSOLE and
  UART_CONSOLE**, the same four symbols `lowpower.conf` sets. "Default + quiet"
  and "lowpower + quiet" therefore build byte-identical images (at Gate GA both
  were `2a130085`). The arm with the console on is `power_diag.conf`.
- **The nRF54L15 datasheet has no UARTE current**, so a console-on estimate
  leaves out the console's real cost. All the struct can show is the CPU side.
- **`hfxo_pm` and `cpu_pm` in the log line are floored to whole per-mille.** A
  log-derived HFXO duty therefore reads 99.92 %, not 100 %. Use the struct for
  sums.
- **Every arm of the sample transmits as device 12345, type 0x78.** Two
  transmitters on the air at once (the L15 and the TI, say) cannot be told
  apart by a receiver. Keep only one transmitting while you verify.

### MPSL builds: CONSTLAT does not stay on

On an MPSL nRF54L15 build, the backend's init-time CONSTLAT trigger
(`NRF54L_ERRATA_20`) does not survive: MPSL's scheduler acquires constant-latency
mode before each event it dispatches and releases it after, and the first
release turns the init-time request off. The MPSL gate therefore selects
`NRFX_POWER` on nRF54L, which puts MPSL's acquire and release on nrfx's
reference count. `CONFIG_RADIANT_NRF54L_MPSL_CONSTLAT_HOLD` then decides
(`radiant/Kconfig`):

- `n`, the default: the backend takes no reference and CONSTLAT follows MPSL's
  events. Its timeslots, where all of this backend's radio work runs, are
  covered: during a scan CONSTLAT was on in 90 % of samples at 89 % RX duty,
  and MPSL held a reference in every such sample. The CONSTLAT term (~549 µA
  ESTIMATE when always on) scales with the MPSL event duty: about 1.5 % when tracking one 4 Hz channel, about
  90 % during a background scan.
- `y`: one reference taken at init and never freed, so CONSTLAT is on for the
  whole uptime, as on a direct build, at a cost of ~549 µA (ESTIMATE).

To check it on a new image: flash a `power_diag` build, keep the radio busy
with a never-locking scan
(`tools\ant_scan_rate.py --port COM4 --baud 57600 --seconds 300 --scan-type 0x40`),
and sample during the scan with `jlink_peek.ps1 -Preset nrf54l15 -Samples 200
-ElfPath <elf> -Decode -ExtraSymbol m_power_mode_refs`. **Pass:** the
CONSTLAT-on fraction tracks the scan's RX duty, and every sample with
`m_power_mode_refs` 1 has CONSTLAT on. The 2026-11-18 run is in
[the gate record](evidence/bench/2026-11-18-power-gates.md#mpsl-builds-constlat-does-not-stay-on)
and `archive/benchmarks/2026-11-18-a4-constlat/`.

### Reference results

GA and GC1 are baselines. A4, C2 and G1 each compare one option on and off,
C2 and G1 as an on-air A/B/A judged against a same-window control receiver.
Use them as regression baselines for the same build and method; they are
ESTIMATES, not currents.

| Gate | Board, option | Result | Record |
|---|---|---|---|
| GA | nRF54L15 DK, `hr_transmitter`, direct radio, HFXO and CONSTLAT held | ~811 µA (608 with the crystal-core HFXO row); CONSTLAT and the HFXO are ~97 % of it | [GA](evidence/bench/2026-11-18-power-gates.md#baseline-gate-ga-2026-11-18-hr_transmitter-on-the-nrf54l15-dk), `archive/benchmarks/2026-11-18-power-ga/` |
| A4 | nRF54L15 DK, MPSL, `CONFIG_RADIANT_NRF54L_MPSL_CONSTLAT_HOLD` | `n` covers MPSL's timeslots (above) | [A4](evidence/bench/2026-11-18-power-gates.md#mpsl-builds-constlat-does-not-stay-on), `archive/benchmarks/2026-11-18-a4-constlat/` |
| GC1 | CC2652 LaunchXL, `hr_transmitter` with `power_diag.conf` | the RF core powers up once per slot and is on 1.7–1.8 % of the time; no fold back-steps; ~1028 µA known parts, dominated by the idle floor and the UART row | [GC1](evidence/bench/2026-11-18-power-gates.md#ti-cc2652-power-diag-gc1-2026-11-18), `archive/benchmarks/2026-11-18-power-gc1/` |
| C2 | CC2652 LaunchXL, `CONFIG_RADIANT_CC26XX_XOSC_HF_RELEASE` | PASS: at most one 31 µs tick per power-up; the saving is unpriced (no XOSC_HF datasheet current) | [C2](evidence/bench/2026-11-18-power-gates.md#ti-xosc_hf-release-c2-gate-2026-11-18), `archive/benchmarks/2026-11-18-power-c2/` |
| G1 | nRF54L15 DK, `CONFIG_RADIANT_NRF_LOW_POWER` | ~811 → ~36–41 µA; PASS, with a TI-only receiver excess the owner accepted ([re-judge record](../archive/benchmarks/2026-11-19-power-g1-rejudge/README.md)) | [G1](evidence/bench/2026-11-18-power-gates.md#nrf54l15-hfxotimebase-release-gate-g1-2026-11-18), `archive/benchmarks/2026-11-18-power-g1/`, `archive/benchmarks/2026-11-19-power-g1-rejudge/` |
