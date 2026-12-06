# Weight scale on-air bench, 2026-12-01

Provenance milestone 2, phases 11 and 13 (the weigh-in plan's bench items).

## Setup

- **Scale:** nRF54L15 DK (J-Link 1057737173) running `apps/scale` from the
  milestone 2 follow-up working tree (default configuration, provenance on),
  device #4250, transmission type 5. The previous contents were saved first
  with `scripts/flash_sim_jlink.ps1 -ReadbackPath` (new in this round) to
  `build/l15_restore_scale/l15_rram_20261201.bin` (local, not committed),
  then flashed with `-Erase`. Demo class-4 certificate issued with
  `tools/ant_provenance_provision.py issue --equipment 4 --profiles 0x04`.
- **Relay and server:** `tools/ant_scale_bench.py` (new): the reference relay
  (`UsbLink`) on the Garmin USB-m stick `006` and the reference race server in
  one process, demo trust with the published demo batch.
- **Room:** this room's usual loss (see the bench notes); no controls.

The simulator signs every statement negative (vouch bit 0), so a pass is
"authenticated, and the only reasons are the simulated-source label".

## Runs

| Run | What it tests | Certificate | Statement | RESENDs | Result |
|---|---|---|---|---|---|
| 1 | Full fetch, age-cap freshness, scale uncalibrated | over the air | over the air | 4 | Authenticated. Extra reasons "calibration age unavailable", "calibration method unavailable": correct for a scale with no calibration since boot |
| 2 | Strict freshness: request first, then step on | kept | 10.0 s for 20 frames | 1 | PASS. Stable 301 C64 (4.7 s) after the device accepted the request; the 20 s reading wait worked. Calibration age 5 ticks, epoch 1 |
| 3 | Held reading: weigh, step off, then request | kept | 14.0 s | 2 | PASS. 81.40 kg signed after step-off; counter 3 with the unload recorded |
| 4 | Full fetch after a reflash, calibrated | 10.0 s | 15.5 s (incl. signing) | 2 | PASS. Counter 1 after the reboot |
| 5 | Per-frame trace; a new reading taken without stepping off first | kept | 10.0 s | 1 | Authenticated; refused "scale was not unloaded between readings", which is correct: the load changed while the rider stayed on (an operator slip that tested the rule) |

Run 5's trace: statement frames arrive every 0.50 s exactly (every second
slot). Frame 12 was lost; the server's single RESEND named only that frame
8.9 s in, and the repair arrived 0.5 s after the first pass ended, so the
20 frames still took 10.0 s, the computed airtime. The relay's `rx` count
includes repair frames, so a loss and its repair still sum to the object
length. Runs 1-4 were not traced; their counts are consistent with real
repairs.

Every run completed inside the scale's wake hold (30 s after activity, 120 s
cap per wake). The relay sent page 58 (`3A FF FF 80 FF 00 00 00`) when
page 1 advertised profile exchange, and the scale kept sending page 1.
No acknowledged request failed at the link.

The run JSON files are in `captures/scale-bench-20261201/` (local).

## Stock receiver (phase 11)

Not testable. The scale broadcast a stable 75.00 kg for about two minutes
while the owner searched with an Edge 1040, a Forerunner 965 and the Garmin
Connect app: none offers an ANT+ weight scale search any more, and "search
all" found nothing. The profile is deprecated (`D00000961`), so this is the
expected state of current Garmin devices, not a finding against the scale.
The only stock evidence is the Garmin USB-m stack: it received the 0x77
broadcasts and acknowledged the relay's page 58 in every run.

## Afterwards

The L15 keeps `apps/scale` with its demo certificate (owner's choice).
