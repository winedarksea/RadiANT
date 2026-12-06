# Battery plan bench gates P3 and P4: power meter sleep, heart-rate standby (2026-12-06)

Gates P3 and P4 of the battery-mode plan, run to the recipes in [docs/battery-builds.md](../../../docs/battery-builds.md)
section 8. Board: nRF54L15 DK. Images from `scripts/build_all.ps1 -SkipDfu` on master addbc723 (no app or radiant
source change since): `pm_l15_lp_bench` (`zephyr.hex` MD5 dcbd8d1f…) and `node_ble_lp_pd` (9a0794ad…).

## Result

| gate | verdict |
|---|---|
| P3 power meter idle sleep | **PASS**, every step |
| P4 heart-rate standby | **PARTIAL**: contact loss and standby entry pass; re-wear, the `ble_suppress` repeat and the under-15 s control were not run (no one at the bench for the second press) |

## P3: power meter idle sleep (09:20–10:00)

Collectors: Garmin USB-m, TI CC2652 (UART 57600) and the Pro Micro dongle, all on power #4247, recording for
2400 s. Console: the DK's VCOM (shell), logged with host times by `scripts/console_log.py`.

| step | observed |
|---|---|
| 1 wake path | `power_meter_sw0_sense` = 3 (SENSE), read over SWD; first pages at all three collectors |
| 2 stop (sw0) → close | `idle 120 s: closing` and `asleep: channel closed` 120.0 s after the press (09:24:44 → 09:26:44) |
| 3 asleep (59 s, 200 samples) | `meter_asleep` 1 in all samples; HFXO on in 0/200; HFXO requests +0; CPU 0.07 ‰; 1.36 wakes/s (power_diag's 1 Hz publish plus the console). Awake reference: 4 HFXO requests/s, 33 wakes/s |
| 3 energy | 53673 J and the update count unchanged across the sleep |
| 4 wake (sw0) | `awake: time mode, 200 W, 90 rpm`; energy grew only by the 55 updates since the wake (2751 J at 200 W): nothing credited for 5.4 min asleep. First slot all zeros (the unwritten buffer), then normal pages |
| 5 CRANK | stopped from the shell, asleep 120.0 s later; `meter mode crank` while asleep left it asleep; sw0 woke it in CRANK mode, 17 revolutions credited (2267 J), nothing for 10.7 min asleep |
| 6 shell rules | asleep: `meter power=0` did not wake it; `meter power=150 cadence=80` did, in CRANK at 150 W / 80 rpm |
| on air (`data/p3_gaps.txt`) | at all three collectors the only gaps are the three sleeps, each from the close to the wake. Shell wake sent 09:48:23.36, first page 09:48:23.56 (0.2 s; limit 2 periods = 0.5 s). For the button wakes the first page coincides with the wake time derived from the energy count |

The `ant_verify` verdicts read 41–43 % loss: the 16 minutes of sleep counted as loss. The Garmin alone had two
short gaps while awake (1.7 s and 3.3 s at 09:32:56); the TI and the Pro Micro heard every packet then.

## P4: heart-rate standby (10:01–10:27)

Collectors: the Garmin USB-m and the Pro Micro on HR #19453 (the TI dongle dropped off USB at about 10:02), and
`scripts/ble_central.ps1 -Mode connect` on the Windows radio.

| step | observed |
|---|---|
| boot | `hrm_sim: sw0 PORT/SENSE edge, low power (SENSE=3)`; advertising every 1000 ms |
| 1 connect | central connected, HRS notifications 72 bpm, connection interval 1000 ms; both ANT collectors valid |
| 2 contact lost (sw0) | ANT: HR 0 (invalid) from the first packet after the press (10:04:24.78), beat count frozen. BLE: the first notification after the press is 0 bpm with "contact not detected" (`04 00`) |
| 3 standby | `off-body standby: no skin contact for 15 s` 15.2 s after the contact-lost line; advertising suspended; ANT closed (last packet 10:04:39.57, none in the next 22 min at either collector); BLE disconnected by the node (0x16) 2 s later |
| 3 no advertising | a 75 s Windows scan from 40 s to 115 s into standby listed 11 devices and not "RadiANT HR". (Windows scanning is not continuous, so this is weaker than the 90 s nRF Connect check the recipe asks for) |
| standby power (30 s, 100 samples) | HFXO on in 0/100; backend HFXO requests +0; 1.0 wakes/s; CPU 1.3 ‰, most of it the 10 s `power` log line on the console |
| 4 re-wear | **not run** |
| 5 `ble_suppress` repeat | **not run** |
| 6 control (< 15 s off) | **not run** |

## Notes

- Console log timestamps jump (`01:07:30` → `00:00:20`) with no reboot: the log clock is the GRTC's 32-bit count,
  which a J-Link reset does not clear, and it wrapped at 71.6 min. Cosmetic.
- Deferred logging puts a console line about 0.7–1 s after the event; use the on-air captures for timing.
- `data/`: console logs with host times, SWD samples (`p3_awake`, `p3_asleep`, `p4_standby`), receiver verdicts,
  the P4 ANT captures, the BLE central's log and the standby scan. The P3 captures (600 KB) are summarised in
  `data/p3_gaps.txt`.
