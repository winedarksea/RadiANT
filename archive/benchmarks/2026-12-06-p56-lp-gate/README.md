# Battery plan bench gates P5 and P6: API wakes and the E2 LP options (2026-12-05/06)

Gates P5 (stream A, the API thread waking only for work or a deadline) and P6 (stream E2's options H1, H2 and
C-B, all `default n`) of the battery-mode plan. Background on what each option does and what E1 predicted:
[2026-12-05-lp-timeline](../2026-12-05-lp-timeline/README.md).

## Result

| option | nRF54L15 DK | 5340 DK network core (52-class stand-in) | verdict |
|---|---|---|---|
| Stream A (API wakes) | wakes 45.7 → 29.4 /s, CPU 5.0 → 3.4 ‰, no loss excess | not run | **pass** |
| H1 `RADIANT_NRF_LP_CONSTLAT_AT_XOTUNED` | no measurable change in any figure | not applicable (54L only) | pass, but no measured benefit |
| H2 `RADIANT_NRF_LP_CONSTLAT_GAP` | +4.1 wakes/s, CPU +0.14 ‰, no loss excess | not applicable (54L only) | **not** recommended on these figures |
| C-B `RADIANT_NRF_LP_SHORT_RELEASE` | −209 µs HFXO per request, −4 wakes/s, no loss excess | −207 µs per request, but **loss excess at all three receivers in both CB arms** | **nRF54L only** for now |

All three options stay `default n`. If C-B is ever made a default, it should be for the nRF54L only (GRTC timebase)
until the RTC-timebase loss is explained. The real nRF52840 is untested: no 52840 DK was on the bench, and the Pro
Micro (an nRF52840) has no SWD and was one of the receivers.

## Method

- DUT: `radiant/samples/hr_transmitter` (HR #12345, 4 Hz master, page 0 only), `lowpower.conf` and
  `power_diag_quiet.conf`, plus `conf/<arm>.conf`. Images and hashes: `images_md5.txt`, built by
  `scripts/p56_build.ps1` (L15) and by hand with `--no-sysbuild` for `nrf5340dk/nrf5340/cpunet`.
- One arm (`scripts/p56_arm.py`): flash, wait a random 20–50 s, read over SWD with `scripts/jlink_peek.ps1`
  (200-sample `radiant_power_diag` run, `radiant_nrf_lp_stats`, `api_stats`), run three receivers together for
  600 s (Pro Micro dongle, TI CC2652 dongle on UART at 57600, Garmin USB-m) with `g1_verify.py`, then read again. No
  SWD during the receive window.
- L15 order: M1 BASE H1 M2 H2 CB M3 ALL M4 (`scripts/p56_seq.sh`, resumed after a restart from M2 with
  `p56_seq_resume.sh`). M is the battery build with every option off; the four M runs agree to 0.01 wakes/s.
- 5340 network-core order: T1 TCB1 T2 TCB2 T3 (`scripts/p56_seq53.sh`). The app core carried the
  `radiant/spike/promisc/appcore` companion (it releases the network core).
- Summary: `scripts/p56_summary.py` → `p56_summary_l15.json`, `p56_summary_5340net.json`.
- Every receiver's `g1_verify` verdict reads FAILED: only its "common pages 80/81" check fails, because this
  transmitter sends page 0 only. Loss is the measure here.

## nRF54L15 DK (600 s per arm)

| arm | loss % Pro Micro / TI / Garmin | hfxo_req % | µs per request | CPU ‰ | wakes/s | lp faults |
|---|---|---|---|---|---|---|
| M1 | 0.04 / 0.61 / 0.78 | 1.6846 | 4149.2 | 3.404 | 29.415 | 0 |
| BASE | 0.00 / 0.53 / 0.78 | 1.6850 | 4149.1 | 4.999 | 45.660 | 0 |
| H1 | 0.00 / 0.32 / 0.69 | 1.6855 | 4150.4 | 3.357 | 29.425 | 0 |
| M2 | 0.00 / 0.53 / 0.32 | 1.6847 | 4149.1 | 3.404 | 29.414 | 0 |
| H2 | 0.12 / 0.45 / 0.37 | 1.6853 | 4150.4 | 3.540 | 33.479 | 0 |
| CB | 0.04 / 0.65 / 0.41 | 1.6000 | 3940.4 | 3.415 | 25.357 | 0 |
| M3 | 0.04 / 0.45 / 0.49 | 1.6848 | 4149.1 | 3.405 | 29.420 | 0 |
| ALL | 0.00 / 0.65 / 0.41 | 1.6021 | 3945.4 | 3.524 | 29.418 | 0 |
| M4 | 0.12 / 0.28 / 0.44 | 1.6851 | 4149.1 | 3.405 | 29.420 | 0 |

BASE is master 2572ae8a, before streams A and E2. In ALL, H2's extra wakes cancel C-B's saving on wakes; the HFXO
saving remains.

## 5340 DK network core (600 s per arm)

| arm | loss % Pro Micro / TI / Garmin | hfxo_req % | µs per request | CPU ‰ | wakes/s | lp faults |
|---|---|---|---|---|---|---|
| T1 (M) | 0.04 / 0.08 / 0.33 | 2.0568 | 5064.8 | 6.788 | 21.302 | 0 |
| TCB1 (CB) | **0.45 / 0.53 / 1.23** | 1.9720 | 4857.4 | 6.815 | 21.303 | 0 |
| T2 (M) | 0.07 / −0.01 / 0.20 | 2.0566 | 5064.8 | 6.787 | 21.300 | 0 |
| TCB2 (CB) | **1.23 / 1.43 / 1.80** | 1.9720 | 4857.4 | 6.816 | 21.296 | 0 |
| T3 (M) | 0.00 / 0.04 / 0.20 | 2.0568 | 5064.8 | 6.788 | 21.300 | 0 |

- At every receiver both CB arms lose more than every M arm; TCB2 at the Garmin is over the 1.5 % limit. The TI
  missed 0 packets in the M arms and 13 and 35 in the CB arms.
- Every lost packet is a radio RX_FAIL at a strong signal (mean RSSI about −45 dBm), so the frames went out but
  arrived corrupt. Wakes, sleeps and HFXO starts (`lf_taken`) are the same in both builds, and no LP fault counter
  moved: whatever goes wrong is not counted.
- Strength of evidence: one sitting. The ordering alone has about a 1-in-10 chance under no effect, but the size
  (5–20 times the M loss) and the agreement of three receivers make it a likely real regression. Cause unknown.
- The 5340 network core is a stand-in, not a 52840: its `RADIANT_NRF_LP_HFXO_STARTUP_US` is the unmeasured 1400 µs
  default (the 52840's is a measured 500), its HFXO is shared with the app core, and its TX ceiling is 0 dBm.

## Not covered

- Acked and bidirectional pages (power meter calibration, HR request page, R-K): the DUT is broadcast-only, so
  `release_cancels` stayed 0. Not tested for any option.
- H2's `radiant_nrf_lp_constlat_hw_miss` global was not read.
- C-B's two-channel arm (another channel's slot within 4 ms) was not run.
- C-E (reply window) is at its current 250/250 values: no arm.

## Bench traps hit

- J-Link `001050006310` is the **5340 DK**, not a 52840 DK. The first P6 run flashed three nRF52840 images onto
  the 5340's app core; `flash_sim_jlink.ps1` printed "Flashed" on a Cortex-M33. `p56_arm.py` now refuses an arm
  whose flash output does not show the expected core.
- A second DK still transmitting HR #12345 (the L15 on its last P5 image) fakes the DUT for the receivers. Move
  every other board off the DUT's device number before a run.
