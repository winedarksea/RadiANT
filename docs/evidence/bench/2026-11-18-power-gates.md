# Power-proxy gates, 2026-11-18

Checked by: nothing re-runs this record. It is the per-gate results section of
`docs/bench-runbook.md` "Power without a meter" as of commit 9794daf5 (gates
GA, A4, GC1, C2 and G1), moved here unchanged when the runbook was reorganised
by check. Every current figure is an ESTIMATE, as the runbook's method
explains. Two statements below have since been overtaken, and this record keeps
them as written: the `CONFIG_RADIANT_NRF54L_MPSL_CONSTLAT_HOLD` default is `n`
(`radiant/Kconfig`), and Gate G1 was re-judged PASS with an accepted TI-only
excess on 2026-11-19 (`archive/benchmarks/2026-11-19-power-g1-rejudge/`). The
method is in
[the bench runbook, "Power without a meter"](../../bench-runbook.md#power-without-a-meter).
One path is corrected from the original, the C2 acked-probe script's, to where
that script is tracked.

---

### Baseline, Gate GA (2026-11-18): hr_transmitter on the nRF54L15 DK

All arms are local master 78864b2, direct radio (no MPSL), at 0 dBm, with a
bidirectional MASTER at 8070/32768 s unless noted. Each line is one SWD
session: 200 register samples, plus struct snapshots about 60 s apart starting
at 33 s uptime (arm A started at 16 s). The receiver was the Pro Micro
(apps/dongle diag image), about 60 s per arm. Raw data and images are in
`archive/benchmarks/2026-11-18-power-ga/`.

| Arm (image md5) | HFXO on, sampled (95 % CI) | CONSTLAT | TX µs/s | RX µs/s | TX / RX ops/s | CPU active ‰ | Idle entries/s | Est. total µA (ESTIMATE) | Received by Pro Micro |
|---|---|---|---|---|---|---|---|---|---|
| A default + quiet (`2a130085`) | 200/200 (98.1–100 %) | 200/200 on | 603.9 | 2597.5 | 4.068 / 4.068 | 4.14 | 25.35 | **811** (608 with crystal-core HFXO) | 245/245 |
| B lowpower + quiet (`2a130085`, same image) | 200/200 (98.1–100 %) | 200/200 on | 603.9 | 2596.8 | 4.066 / 4.066 | 4.14 | 25.36 | **811** (608) | 245/245 |
| C lowpower + one-way + quiet (`921c146a`) | 200/200 (98.1–100 %) | 200/200 on | 600.3 | 0 | 4.064 / 0 | 3.22 | 21.29 | **800** (597) | 244/245, 1 RX_FAIL |
| D default + `power_diag.conf`, console on (`b869d171`) | 200/200 (98.1–100 %) | 200/200 on | 603.1 | 2595.6 | 4.064 / 4.064 | 5.56 | 25.34 | **815** + UART UNKNOWN (612) | 243/245 |

Breakdown of arm B's total (ESTIMATE, µA). The rows are cited in the tool
output (nRF54L15/L10/L05 Datasheet v1.0):

| Component | Basis | µA |
|---|---|---|
| CONSTLAT (ION_IDLE11 − ION_IDLE0) | on 100 % | **549** |
| HFXO outside radio (ITIMER3; crystal-core X2 = 34) | 99.68 % | **236** |
| CPU active (IAPPCPU0, 128 MHz) | 0.41 % | 10.8 |
| Radio RX (IRADIO_RX0), one 639 µs window per slot | 0.26 % | 8.8 |
| Radio TX 0 dBm (IRADIO_TX0), 148 µs per broadcast | 0.06 % | 2.9 |
| Idle floor (ION_IDLE8) | always | 2.9 |

What the gate showed:

- **The HFXO is held ≈100 %.** The stack's own request counter reads 100.000 %
  of uptime and the register reads 200/200, on every arm. This is the
  regression baseline for Track B.
- **CONSTLAT is on in every direct build** (built without
  `CONFIG_RADIANT_NRF_LOW_POWER`; with it, CONSTLAT is freed between slots,
  so `constlat_stat` sampled at random reads mostly 0 while flag
  `F_CONSTLAT_REQ` stays set as a boot flag): `constlat_stat` = 1, flags 0x3F.
  Together with the HFXO, it is ~97 % of the estimate. Radio, CPU and the floor
  come to ~25 µA.
- **One-way removes the listen and nothing else.** RX ops go from equal to TX
  ops to 0. Arm C also has exactly 4.06 fewer idle entries per second (one per
  slot) and 0.9 ‰ less CPU. Only ~11 µA of the estimate moves. The RX window
  (639 µs) agrees with finding 6's ~670 µs.
- **Wakes are not "slots + API thread + snapshot".** That sum predicts
  4 + 20 + 1 ≈ 25/s for both arms. One-way measured 21.3/s, so the TX slot
  does not add a separate wake. It probably shares one with the API thread's
  50 ms poll, which an event re-phases (a hypothesis, not checked). The listen
  window adds one wake per slot.
- **The log line agrees with the struct.** In arm D, the ten 10 s lines read
  5929–6096 TX µs (struct 603 µs/s), 25536–26199 RX µs (2596 µs/s),
  idle_x10 251–254 (25.3/s), `cpu_pm` 4–6 (5.6 ‰), `hfxo_pm` 999/1000 and
  `constlat=1/1`. The console costs +1.4 ‰ CPU (~4 µA ESTIMATE) plus a UARTE
  current that cannot be estimated.
- **Arms A and B form a same-image repeat.** Every rate agrees within 0.1 %.

### MPSL builds: CONSTLAT does not stay on

On the same day, before it was reflashed, the L15 carried the MPSL ackps image
(apps/dongle, `CONFIG_MPSL=y`, `build/ackps_l15_mpsl`, `zephyr.hex` md5
`666f64f4`). Sampled with the same tool, it read:

| | Sampled | 95 % CI |
|---|---|---|
| HFXO running | 200/200 | 98.1–100 % |
| CONSTLATSTAT on | **0/200** | 0–1.9 % |

The backend still raw-triggers CONSTLAT at init (`NRF54L_ERRATA_20`), yet the
hardware reads it off. So the errata-20 workaround is **not in force on MPSL
nRF54L15 builds**. That is finding 2 of the power plan, now confirmed. The
image had no power_diag, so the struct could not show whether the trigger ran.

The mechanism, from the image's own disassembly (Pass A4): that build has
neither `CONFIG_NRFX_POWER` nor `CONFIG_NRF_SYS_EVENT`, so MPSL's
`mpsl_low_latency_acquire_callback()` / `_release_callback()`
(`nrf/subsys/mpsl/init/mpsl_init.c`) are raw writes to `TASKS_CONSTLAT`
(0x5010E030) and `TASKS_LOWPWR` (0x5010E034), not a reference count. MPSL's
scheduler calls acquire before each event it dispatches and release after it
(it may skip the release between back-to-back events), and the first release
turned the backend's init-time CONSTLAT off. Pass A4 makes the MPSL gate
select `NRFX_POWER` on nRF54L, which moves MPSL's callbacks onto nrfx's
reference count. With `CONFIG_RADIANT_NRF54L_MPSL_CONSTLAT_HOLD=y` the
backend also takes one reference at init that it never frees, so CONSTLAT
stays on as in a direct build. With `=n` (the default since the check below,
owner decision 2026-11-18) it takes none and leaves CONSTLAT to MPSL's
per-event acquire.

**MPSL's acquire covers its timeslots, where all of this backend's radio
work runs (bench check, 2026-11-18).** The disassembly shows a single acquire
site in the scheduler's event-start path, and the library is closed, so this
was checked on hardware. The check: flash the `=n` diag image, keep the radio
busy with a never-locking scan (`tools\ant_scan_rate.py --port COM4 --baud
57600 --seconds 300 --scan-type 0x40`), and sample during the scan with
`jlink_peek.ps1 -Preset nrf54l15 -Samples 200 -ElfPath <elf> -Decode
-ExtraSymbol m_power_mode_refs`. The A4 diag images were `d89c2476` (`=n`)
and `c4c8fbf1` (`=y`). Raw data is in
`archive/benchmarks/2026-11-18-a4-constlat/`.

| Image | Case | CONSTLAT on | RX duty (struct) | `m_power_mode_refs` (CONSTLAT on within) |
|---|---|---|---|---|
| `=n` | idle, no channel | 0/200 | 0 | 0: 200 (0) |
| `=n` | scan, two 200-sample runs | 361/400 (90.3 %) | 89.1 % | 1: 360 (360); 0: 40 (1) |
| `=n` | 4 Hz tracking | 3/200 (0.5–4.3 %) | 0.34 % | 1: 1 (1); 0: 199 (2) |
| `=y` | idle, scan (800 samples), tracking, after close | 1350/1350 | 0 / 89.2 % / 0.11 % | only 1 (idle) or 2 (in an event) |

With `=n` the CONSTLAT-on fraction tracks the scan's radio duty, sitting a
point above it as it should if the MPSL event (timeslot plus ramp) contains
the radio window. Every sample with `m_power_mode_refs` 1 had CONSTLAT on.
Uncovered timeslots would have read ~0/200, as GA's ackps image did. The
three samples with CONSTLAT on and refs 0 are a read-order artefact: the
refs word is read one SWD round trip after the register, so an event ended
between the two reads. The tracking fraction is a superset of the RX
on-time, but with 3 hits it is a consistency check, not a per-slot proof.
The sampler cannot read RADIO state, so "CONSTLAT is up before the ramp"
rests on the acquire's position at event start.

On `=y`, CONSTLAT was 100 % in every run. The count is balanced:
`m_power_mode_refs` never exceeded 2 over ~10 minutes and ~3500 RX ops, and
read exactly 1 after the scan and after tracking closed. With `=n` it went
back to 0. The scan reported the same devices at the same rate on both
images (15.0 vs 15.2 sightings/s).

So `=n` meets errata 20's "CONSTLAT while the RADIO is in use" on this
evidence. It drops the always-on CONSTLAT term (~549 µA ESTIMATE, Gate GA)
to ~549 µA × the MPSL event duty: about 1.5 % when tracking one 4 Hz channel,
about 90 % during a background scan. The Kconfig default is still `y`;
flipping it is the owner's call.

### TI hr_transmitter (no proxy yet)

The `ti_hr_tx` row (`f2c7d5c6`) was flashed with `scripts\flash_ti.ps1`
(dslite, then the backchannel reset) and heard by the Pro Micro for 300 s. It
received 1216 of 1219 packets: 4.053/s against a nominal 4.0605/s. All three
missing packets were RX_FAIL, i.e. lost on the air. Radio-clock timing was
0.007 ms off the slot grid, signal −43 dBm, 120 bpm exact. The TI has no
power_diag figures until the C1 pass fills its fields, so no estimate is given
here. Gate GC1, below, supplies them.

### TI (CC2652) power-diag, GC1 (2026-11-18)

Image: radiant/samples/hr_transmitter for `cc26x2r1_launchxl` with
`-DEXTRA_CONF_FILE=power_diag.conf`, local master db5abfb (Pass C1 merged). It
was a hand west build into `build\gc1_ti_pd`, with hal_ti passed as in the
`ti_hr_tx` row. `zephyr.hex` md5 `171501bf`. `.config` read back
`CONFIG_RADIANT_POWER_DIAG=y`, `CONFIG_RADIANT_CC26XX_RF_HWATTRS=y` and
`CONFIG_LOG_MODE_DEFERRED=y`. It was flashed with
`scripts\flash_ti.ps1 -Serial L1100TY2`. The console was captured on COM11 at
115200 for 2400 s: the port was opened with DTR and RTS, then
`xds110reset.exe` was pulsed, so the capture starts at boot. That gave 239 log
lines covering 2390 s of uptime. The receiver was the Pro Micro, which ran
`ant_verify` for 300 s during the capture. Raw data is in
`archive/benchmarks/2026-11-18-power-gc1/`.

On the cc26xx log line, `rfon_pm` is the RF core's on-time in per-mille and
`rfpu_x10` its power-ups per second ×10. Both are floored on each line, so
power-ups were recovered exactly per line with ceil(x10 × dt_ms / 10000), and
the RF-core duty is given as a [floor, floor + 1) range.

| Quantity | Value over 2390 s |
|---|---|
| TX | 1115.3 µs/s, 4.0602 ops/s, 274.7 µs/op |
| RX (listen after TX) | 4361.7 µs/s, 4.0602 ops/s, 1074.2 µs/op |
| RF core power-ups | **4.0602/s** (9705), i.e. **1.0000 per TX slot** |
| RF core on (`rfon_pm`) | **17.4–18.4 ‰** (17.4–18.4 ms/s); lines read 17 or 18 |
| RF core on per power-up | **4.29–4.54 ms** (TX + RX ops are 1.35 ms of it) |
| `pudur_us` (driver's nPowerUpDuration) | median 448, range 424–480 |
| `fsx` / `cold` / `txl` / `txl_max_us` | 0 / 0 / 0 / 0 |
| `bks` / `bks_max` | **0 / 0** |
| `wraps` | 2: the first in uptime (1071, 1081] s, the second in (2141, 2151] s |
| CPU active | 55.6 ‰ (lines 53–60, floored) |
| Idle entries | 37.4/s |

What the gate showed:

- **H1 holds: the RF core already powers down between slots.** There is one
  power-up per 246 ms slot, so the TX and its following listen window share
  one power-up. The core is on for 1.7–1.8 % of the time, not ~100 %. No
  `RADIANT_CC26XX_LOW_POWER` option is needed for this.
- **Each wake keeps the core on ~4.3–4.5 ms for 1.35 ms of radio work.** The
  timer starts at the driver's setup event, after the core has booted. The
  remaining ~3 ms covers the setup and synth commands plus any tail before
  power-down. Inferred from the driver source, not measured: with
  `nInactivityTimeout = WAIT_FOREVER`, the driver powers down only when the
  next command is dispatched with a far-future start
  (`RFCC26X2_multiMode.c`, `RF_dispatchNextCmd` →
  `RF_powerConstraintRelease`). So the tail is probably the time until the
  backend posts the next slot's TX. Not broken down further.
- **Finding 4 (fold back-steps) did not reproduce.** There were 0 back-steps
  over 9705 power-up/power-down cycles. The two wraps fall 1060–1080 s apart,
  against 2^32 / 4 MHz = 1073.7 s, and both sit where a RAT running from boot
  puts them (1073.7 s and 2147.5 s), so the wrap-straddle blind spot did not
  produce a false wrap either. One likely reason, inferred and not measured: a
  read taken after power-up comes at least one power-up time (~450 µs, about
  1800 ticks) after the last RTC-synthesised read, which is far more than the
  one-RTC-tick round-up (~122 ticks). Under the plan's rule (bks > 0), the
  fold bug-fix pass is not triggered.
- **No late starts.** No first command after a power-up and no TX was handed
  to the RF core at or after its start time. There were no synth errors.
- **On the air:** the Pro Micro received 1218 of 1219 packets (loss 0.08 %,
  one RX_FAIL). Radio-clock timing was 0.011 ms off the slot grid, signal
  −42.1 dBm (−44 to −42), 120 bpm exact. The L15 was left on its GA image,
  which also transmits #12345. The receiver's packets are attributed to the TI
  by signal: every one fell in the TI's band (GA: −43 dBm, max −40). The L15's
  band at GA was −46 to −52 dBm, and the GA verify logs show none of its
  packets above −46. The count also matches one 4.06/s stream.
- **The console inflates CPU.** `apply_power()` in the cc26xx TX arm logs
  `tx power req=...` at INF on every transmit: 9748 lines in 2400 s, beside
  an `RF_setTxPower()` call each time. That is the likely reason CPU reads
  55.6 ‰, against 5.6 ‰ for the console-on L15 arm D (unverified; the
  deferred log thread prints over a 115200 console). A build with LOG off
  does not pay this.

Estimate (`tools\ant_power_est.py --board cc2652 --log <capture> --uart-on`;
ESTIMATE, µA, TI CC2652R datasheet SWRS207J rows):

| Component | Basis | µA |
|---|---|---|
| Idle floor (Idle, RCOSC_HF; standby is off in this firmware) | always | **675** |
| UART declared on (Iperi UART) | always | **167.5** |
| CPU active (48 MHz CoreMark row) | 5.56 % | **151.0** |
| Radio RX | 0.436 % | 27.2 |
| Radio TX 0 dBm | 0.112 % | 7.1 |
| XOSC_HF outside radio | not measured, no datasheet row | UNKNOWN, excluded |
| **Total (known parts)** | | **1028** (860 without the UART row) |

The estimator at GC1 did not model the RF core's on-time outside TX and RX
(about 12 ms/s here), so the total above leaves that out. It now charges a
**lower bound** for it (power/c2: `RF core idle (LB)`, rfon time minus TX/RX
at the SWRS207J Iperi "RF core idle" delta, 210.9 µA): on this capture
1.195 % of time, 2.5 µA, total 1030 µA. The real cost is higher and not
known: while the synthesiser is locked after CMD_FS waiting for the TX the
chip draws mA, not 210.9 µA, and rfon starts at the setup command, so the
core's boot before it is not counted at all. The estimator lists that as
`RF synth/boot`, UNKNOWN and excluded, and prints the driver's wake budget
(power-ups/s × pudur_us) beside it: 1801 µs/s on this capture. `--ti-standby` (a what-if for
standby, which this firmware forbids) gives 227 µA, and most of that is the
console-inflated CPU term. The idle floor and the UART row dominate, which is
why Pass C2 (XOSC_HF release) and the TI standby decision are the levers left
on this board, not the RF core's duty. (TI standby was deferred by the owner on
2026-11-19: ADR 0025, section 7.)

### TI XOSC_HF release, C2 gate (2026-11-18)

An on-air A/B/A of `CONFIG_RADIANT_CC26XX_XOSC_HF_RELEASE`, local master b7d4bd6. A is hr_transmitter for
`cc26x2r1_launchxl` with `power_diag.conf;console_on.conf` (`zephyr.hex` `f205db7e`). B is the `ti_hr_tx_lp_pd` row,
`ti_lowpower.conf;power_diag.conf;console_on.conf` (`0525ff6d`). Their `.config` files differ only in the option.
In the ELFs, `RFCC26XX_hwAttrs.xoscHfAlwaysNeeded` is 1 in A and 0 in B. Each arm used GC1's method: flash with
`flash_ti.ps1`, capture COM11 from boot, then after a random 25–55 s offset, 600 s of receivers. There were two
receivers in the same window. The Pro Micro ran `ant_verify`. The nRF54L15 DK was reflashed with apps/dongle direct
(`71fdffe4`), which also took its own #12345 off the air. It ran as a bidirectional slave sending one acknowledged
message every 1–2 s (`archive/benchmarks/2026-11-18-power-c2/scripts/c2_acked_probe.py`), which probes the TI's in-grant RX window and its ACK. The TI's
`radiant_api: rxpath ... tot=` line counts what it received. Raw data, method and per-arm tables are in
`archive/benchmarks/2026-11-18-power-c2/`.

| | A1 (off) | B (on) | A2 (off) |
|---|---|---|---|
| `pudur_us` median (range) | 448 (448–480) | **480 (480–482)** | 448 (448–480) |
| `cold` / `txl` / `fsx` / `bks` | 0 / 0 / 0 / 0 | **0 / 0 / 0 / 0** | 0 / 0 / 0 / 0 |
| `rfon_pm`, power-ups per slot | 17.62, 1.000 | 17.68, 1.000 | 17.60, 1.000 |
| `cpu_pm`, idle entries /s | 15.9, 37.9 | 16.7, **49.9** | 15.9, 38.0 |
| Pro Micro loss (signal) | 1.47 % (−46.8 dBm) | 3.28 % (−57.4) | 3.89 % (−58.2) |
| L15 loss, same window | 0.66 % | 0.72 % | 0.67 % |
| TI received acked / round trip OK | 99.05 / 98.41 % | 99.37 / 99.05 % | 98.75 / 98.75 % |
| Estimate, known parts (ESTIMATE, µA, `--uart-on`) | 921.7 | 924.0 | 921.6 |

What the gate showed:

- **Gate C2 PASSES** against all three predictions, plus the receive-path check.
  - `pudur_us` lands in the predicted 450–750 band, at its bottom.
  - `cold` and `txl` stay at 0.
  - B's Pro Micro loss falls inside the A1–A2 spread.
  - The same-window L15 control moves +0.05 pp, about one packet.
  - The TI's own receive and ACK path is no worse in B. The review's worry was a late in-grant RX arm caused by the
    per-power-up RCOSC_HF recalibration, which `cold`/`txl` would not show. B received 99.37 % of the acknowledged
    messages and completed 99.05 % of round trips, with 0 transfer failures on the TI.
- **The crystal start hides under the RF core's boot.** The driver times a power-up in whole AON RTC ticks
  (448 = 14 ticks, 480 = 15; A's 450–464 values are its average of the two). B measures 15 ticks almost every time, so
  releasing the crystal costs at most one 31 µs tick per power-up, not ~200 µs.
- **The Pro Micro's loss followed its signal, not the arm.** Its signal fell ~10 dB after A1 and stayed down through
  A2, while the L15's rose ~14 dB over the same period: a propagation change in the room. Bursts of misses came in
  episodes.
- **The estimator cannot price the saving.** The CC2652R/P datasheets have no XOSC_HF current, so the HFXO term is
  UNKNOWN in both arms. The only component that moves is CPU, +0.83 ‰ in B (≈ +2.3 µA). That CPU time and the extra
  ~3 wakes per power-up are the Power driver's crystal switch and RCOSC_HF calibration (inferred). In B the crystal
  should run only while the core is on, plus the wake before setup: ≤ ~2 % of the time (17.7 ‰ + 4.06/s × 480 µs).
  The saving is about 0.98 × an unknown I(XOSC_HF). The Idle floor row is specified on RCOSC_HF, B's idle state, so
  A's total is the one understated by that term. The RF synth/boot term stays UNKNOWN, and RF core idle stays a lower
  bound.
- **C2's `apply_power()` fix shows here.** The A arm's CPU is 15.9 ‰, against 55.6 ‰ at GC1, and its estimate drops
  from 1030 to 922 µA. That is the per-transmit INF log line and the `RF_setTxPower()` call gone.

The TI was left on image B. The L15 was left on the c2gate apps/dongle image, and Gate G1 reflashes it.

### nRF54L15 HFXO/timebase release, Gate G1 (2026-11-18)

An on-air A/B/A of `CONFIG_RADIANT_NRF_LOW_POWER` (pass B3), local master 2ec8901. Both arms are
radiant/samples/hr_transmitter for `nrf54l15dk/nrf54l15/cpuapp` with `lowpower.conf;power_diag_quiet.conf`. B
(`26e088bc`) has the option on. A (`1fbebd37`) adds a fragment that sets `CONFIG_HR_TX_RELEASE_HFXO=n`. The two
`.config` files differ only in the option, `NRFX_POWER` and the four `RADIANT_NRF_LP_*` sub-options. The L15 was the
transmitter (HR #12345). There were two receivers in the same windows:

- the Pro Micro;
- the TI, reflashed as an apps/dongle_ti receiver (`fa76ef0f`, ANT on COM11 at 57600).

Both ran `ant_verify` for 600 s per arm, through a wrapper that keeps the radio-clock receive intervals. The L15 was
read only through `jlink_peek.ps1`:

- the struct at the start and end of each window, with a ~2-minute span left unattached;
- `-Symbol radiant_nrf_lp_stats` before and after the main sampling run;
- 136-200 pooled XO.STAT/CONSTLATSTAT samples per arm.

The arms ran A1, B, A2, then (after a host crash) a B repeat, B2, and a control, A3. Raw data, scripts and per-arm
tables are in `archive/benchmarks/2026-11-18-power-g1/`.

| | A (A1 / A2 / A3) | B | B2 |
|---|---|---|---|
| `hfxo_req_us` / uptime | 100.000 % | **1.684 %** (4.06 requests/s × 4.15 ms) | **1.684 %** |
| XO.STAT / CONSTLATSTAT on, sampled | 100 % / 100 % | 1/56 / 1/56 | 3/200 / 2/200 |
| lp_stats in the window: sleeps = wakes; every fault counter | — | 4.056/s; all 0 | 4.057/s; all 0 |
| CPU ‰ / idle entries /s | 4.14 / 25.35 | 4.85 / 45.66 | 4.84 / 45.66 |
| Mean period, Pro Micro / TI radio clock | 246281.47 / 246283.45-.59 µs | **−7.34 / −7.34 µs** | −7.45 / −7.42 µs |
| Off-grid stddev, Pro Micro / TI | 10.9 / 12.6 µs | 8.7 / 5.0 µs | 8.9 / 5.1 µs |
| Pro Micro loss | 0.00 / 0.08 / 0.00 % | 0.08 % | 0.12 % |
| **TI loss** | 0.41 / 1.11 / 0.53 % | **1.84 %** | **2.54 %** |
| Estimate, known parts (ESTIMATE, µA; X2 HFXO row in brackets) | **811** (608) | **40.5** (37.5) | **35.5** (33.1) |

What the gate showed:

- **Gate G1 FAILS on TI receiver loss; every other criterion passes.** (2026-11-19: after the CRC-repair delivery
  fix the re-judge still failed narrowly on a TI-only RX_FAIL excess of ~0.3-0.4 pp, which the owner accepted: G1 is
  PASS with accepted TI-only excess. See `archive/benchmarks/2026-11-19-power-g1-rejudge/` and ADR 0025.)
  - HFXO duty is under 3 % by the counter (1.684 %) and by the pooled samples (4/256 = 1.6 %, CI 0.6–4.0 %). The
    unattached span reads the same as the attached one, so the probe does not hold the crystal.
  - CONSTLAT is off between slots (253/256 samples off, `constlat_stat` 0, flags 0x3E).
  - In the measured windows, every LP fault counter is 0 and so are disagreements. sleeps = wakes at 4.06/s.
  - The period shift is the LF offset. Off-grid jitter is no worse.
  - The Pro Micro moved by at most one packet.
  - Both B arms lost 2–5× more packets at the TI than any of the three interleaved A arms. In B the TI's signal was
    the same as in A1/A2. In B2 it was the same as in A3. Most of the excess is misses with no RX_FAIL, i.e. no sync
    word found. Every packet the TI did receive lay within one tick of the grid. So the L15 was left on A.
  - Untested hypothesis: the carrier has not settled after each slot's fresh HFXO start (~1 ms before TX), and the
    TI's receiver is more frequency-sensitive than the Pro Micro's. Next, a Kconfig-only arm with a longer
    `CONFIG_RADIANT_NRF_LP_HFXO_STARTUP_US`.
- **The saving, if the on-air issue is solved: ~811 → ~36–41 µA (ESTIMATE).**
  - CONSTLAT falls from 549 to ~9 µA and the HFXO term from 236 to ~3 µA.
  - CPU rises by ~2 µA: about five extra wakes per slot (+20 idle entries/s), the GRTC edges and the HFXO callback.
  - The HFXO start transient is not modelled.
  - Each HFXO request is 4.15 ms per slot, against the simulator's ~1.7 ms (the ~0.7 % prediction). That gap is ~7 µA
    and is not broken down.
- **The period moves the other way from the brief.** The asleep, LFXO-timed period is 7.34 µs *shorter* (−29.8 ppm).
  The magnitude is spike S5's L15 offset. The sign means the LF crystal runs fast relative to the HFXO on this board.
- **The since-boot gauges come from boot.** `max_disagree_us` = 37, `max_wake_slack_us` = 209 and one `timer_taken`
  are set by the first release, ~2 s after reset, with identical values on every boot. They never move after that. The
  release correctly took the TIMER's reading.
- **jlink_peek: keep reads under ~4 s apart.** With delays of 1.7–4.7 s, the SWD session lost the target (`Could not
  read memory` for the rest of the session) after a 4.2 s gap in B, and also in A2, after 116 reads. The parse guard
  flagged it (rc 2, liveness unknown), and the next session connected normally. Use several short sessions at the
  default 150–450 ms spacing instead (`g1_arm.py --burst`).

The L15 was left on image A (`1fbebd37`), transmitting #12345. The TI was left as the apps/dongle_ti receiver
(`fa76ef0f`), so the TI does not transmit #12345 now.
