# RadiANT vs Garmin ANT USB-m: third same-window comparison (2026-12-06/07)

Rig: `tools/compare_rigs/2026-12-06-marketing.toml` (worktree commit 4d99d1c3, branch
wip/compare-3; a copy is in `rig.toml` here). Run 2026-12-06 23:55 to 2026-12-07 00:54,
unattended, with the owner present. Full tables are in `summary.md`, machine-readable
results in `summary.json`, charts in `charts/*.svg`, and the console output in `run.log`.

```
python tools/ant_compare.py --rig tools/compare_rigs/2026-12-06-marketing.toml --out <this dir>
python tools/ant_compare.py --rig <same> --out <this dir> --report-only \
  --baseline archive/benchmarks/2026-11-14-garmin-compare/summary.json \
  --baseline-scan archive/benchmarks/2026-11-14-garmin-compare/scan/scan_rate.json \
  --baseline-scan-sims 53900,53901,53902,53903,54900,54901,54902,54903
python tools/compare_charts.py <this dir>/summary.json
```

## Bench

| board | role | address | firmware |
|---|---|---|---|
| Garmin ANT USB-m `006` | reference receiver | usb:006 | AJK2.05RAF, 8 ch / 8 net |
| nRF52840 Dongle (PCA10059) | receiver, like-for-like with the Garmin | usb:3D55F77818BE772A | build_all `dongle` row, **f7ad680f** (see below) |
| Pro Micro nRF52840 (nice!nano clone) | receiver | usb:EE6986854FD72803 | build_all `promicro` row, b7462e72 |
| nRF5340 DK, net core | transmitter (ant_sim) in A and C, receiver in B | COM5 | apps/dongle cpunet b7462e72 + promisc/appcore companion |
| nRF54L15 DK | transmitter (ant_sim) in B and C, receiver in A | COM10 (log COM11) | build_all `l15` row, b7462e72, `-Erase` flashed |

Placement (owner's description): a triangle with the Dongle at the apex and the
Garmin in the USB port next to it; the 54L15 and 5340 DKs 30 cm from the Dongle on
either side and 50 cm from each other; the Pro Micro 15 cm from the Dongle, about
mid-way along the line between the DKs (so ~25 cm from each DK, derived). The Wahoo
Kickr was offline, and the scan window saw no device other than the simulated
sensors.

**Dongle firmware.** Setup flashed b7462e72, but another session reflashed the Dongle
on the evening of 12-06 with f7ad680f for a Zwift capture. Between those commits,
`radiant/src`, `radiant/Kconfig`, `radiant/CMakeLists.txt`, `apps/dongle` and
`apps/common` differ only in comments, Kconfig help text, doc paths and one log string
in the security module, which this row does not build. It was therefore not
reflashed. The charts' footnote says b7462e72, the firmware pin.

Image sha256:

```
626a57731d86f49422a1bd18c9f8817a1e2903cd9de59dae30cc5cb113d23b4e  radiant_dongle_nrf52840dongle.zip (f7ad680f, C:/wt_dfu/dist)
02110bc329d68a58a0e109ef0e62ff995581f253bfe9bf3104d0e4afb1d07475  radiant_dongle_promicro.uf2 (b7462e72)
ebc41b03515d11093676811ea89e0a0def52ea862e235960b666187d14e5e764  radiant_dongle_nrf54l15dk.hex (b7462e72)
c3755910ce46a38bf7d07f8c8a228ff9fedf0cddd94f9cedc2c94769dc06cc9f  5340 net core zephyr.hex (b7462e72)
8afdb8b709739e2f06aa7542a7fb20f9b34970ad3f20af12e48b4dbbc26e642a  5340 app core zephyr.hex (b7462e72)
```

The 54L15's contents before the erase are saved in `C:\wt_cmp3\build\l15_pre_cmp3_20261206.bin` (0x17D000 bytes).

## Result

21 verdicts: **9 Better, 8 Equal, 4 Inconclusive.** As first written this read 11
Better, 8 Equal, 1 Inconclusive and 1 Worse; the three ladder verdicts are now
Inconclusive (see the sensitivity row below and the caveats). The other
Inconclusive is for the 54L15 DK as a receiver, the board farthest from the
transmitter.

| metric | Garmin | Dongle | Pro Micro | verdicts |
|---|---|---|---|---|
| 1 sensor loss, round A (5340 tx) | 0.25 % | 0.00 % | 0.17 % | Equal, Equal |
| 1 sensor loss, round B (54L15 tx) | 0.08 % | 0.08 % | 0.08 % | Equal, Equal (5340 Equal too) |
| 4 sensors loss | 3.41 % | 0.74 % | 0.74 % | Better, Better |
| 8 sensors loss | 10.65 % | 4.00 % | 4.16 % | Better, Better |
| 16 sensors loss | not supported (8 channels) | 2.55 % | 2.61 % | no verdict by design |
| acked transfer failures (n sent) | 2.98 % (805) | 1.19 % (839) | 0.12 % (840) | Equal, Better |
| acquisition median (20 cycles) | 0.09 s | 0.16 s | 0.18 s | Equal, Equal |
| background scan, sightings/s | 23.4 | 31.6 | 31.7 | Better, Better |
| sims heard on every one of 67 opens | 2 of 8 (58 of 536 open-sensor pairs missed) | 8 of 8 | 8 of 8 | |
| USB round trip p50 / p99 | 0.618 / 0.823 ms | 0.354 / 0.509 ms | 0.351 / 0.612 ms | Better, Better |
| sensitivity knee (5 % loss, TX dBm) | -15.4 (ladder not monotone) | -28.9 (in the -20/-40 gap) | -20.3 (in the -20/-40 gap) | Inconclusive, Inconclusive (54L15 Inconclusive) |

How to read the sensitivity row (corrected 2026-12-07). The precheck qualified (at
-40 dBm: Garmin 54 %, Pro Micro 100 %, Dongle 15 %, 54L15 91 %), so the full ladder
ran: -8, -12, -16, -20 and -40 dBm. Every receiver held 5 % loss at -20 dBm and lost
more than 5 % at -40, so all the knees really fall in the 20 dB gap between those
two rungs, which no setting on either DK can fill. The Garmin's -15.4 is one noisy
rung: it lost 5.8 % at -16 dBm and then 1.2 % at -20. The 54L15's -12.4 is the same
shape (9.2 % at -16, 2.9 % at -20). The tool now flags a ladder that comes back under
5 % below its first crossing as not monotone and makes the knee verdict
Inconclusive, so all three ladder verdicts are Inconclusive. The first version of
this README claimed both RadiANT sticks need "at least ~4.6 dB less power than the
Garmin"; the data does not support that.

At -40 dBm the order is Dongle (11–15 %), then Garmin (54–62 %), then Pro Micro and
54L15 (97–100 %). That order follows each receiver's link, not its sensitivity: at
-20 dBm the Dongle's mean RSSI was -52.7 dBm against -71.4 (Pro Micro) and -71.1
(54L15), about 19 dB more signal, from placement. The Garmin reports no RSSI.

### Follow-up 2026-12-07 (`../2026-12-07-l15-check/`)

These are firmware 48dc50cc and the jittered acquire tool, in a different sitting
with every board about 10 cm apart. No verdict above changes, and the tables and
charts here stay as recorded on 12-06, because the caveats below forbid comparing
absolute figures across sittings. What the follow-up settles:

- **Skipped master slots: fixed.** This was a transmitter defect, so it affected
  every receiver equally. In an 8-sensor window, the radar sent 86.1 % of its
  slots before the fix and 99.3 % after. Pacing now holds: 0 fallbacks, where
  there had been 60. The 4- and 8-sensor verdicts (Better, Better) were
  same-window gaps and stand. The absolute 8-sensor figures above still include
  frames that were never sent.
- **Acquisition: the gap in the chart's headline was an artefact.** The headline
  reads "Garmin 0.09 s, RadiANT 0.16–0.18 s". With the start phase randomised,
  the medians were Garmin 0.13 s, Dongle 0.12 s and Pro Micro 0.12 s over 20
  cycles, all Equal. Do not quote `charts/acquire.svg` as acquisition speed; use
  `../2026-12-07-l15-check/acquire/charts/acquire.svg`.
- **The 54L15 receiver flag came from placement** (see below).

## vs 2026-11-14 (699e884)

Each figure is the receiver's gap to the Garmin in the same window, now against then
(the regression section of `summary.md` gives the intervals). **One flag:** round A
loss on the 54L15, now +0.58 pp against -0.71 pp then. Its interval crosses zero
([-0.03, +1.30]), its ladder was first read as Worse by +3 dB (now Inconclusive: not
monotone), and this sitting
put it 50 cm from the transmitter where the other receivers are 25–30 cm away. The
11-14 placement was not recorded, so placement against firmware is not settled.
Re-run round A with the 54L15 moved before calling it firmware.
**Settled 2026-12-07** (`../2026-12-07-l15-check/`, master-slot images): with
every board about 10 cm apart, the 54L15 as receiver was Equal to the Garmin in
the same window on loss (0.00 % vs 0.17 %) and on the ladder (+0.32 dB). The
flag came from placement, not from the firmware.

| row | gap then | gap now | note |
|---|---|---|---|
| A loss Dongle | +2.49 pp | -0.25 pp | the 11-14 Dongle deficit (suspected placement) is gone |
| A loss Pro Micro | -0.79 pp | -0.08 pp | both Equal |
| B loss 5340 / Dongle / Pro Micro | -0.17 / -0.04 / -0.12 pp | 0.00 pp each | all Equal |
| B acked Pro Micro / Dongle | -4.17 / -6.67 pp (n = 120) | -2.86 / -1.79 pp (n ≈ 840) | intervals overlap; now sized for a verdict |
| C 4-sensor loss Dongle / Pro Micro | -1.36 / -3.12 pp | -2.67 / -2.67 pp | same sensors and split as 11-14's multi window |
| C acquire Dongle / Pro Micro | +0.06 / -0.01 s | +0.08 / +0.09 s | all well inside the 0.25 s margin |
| C scan Dongle / Pro Micro | x1.06 / x1.09 | x1.35 / x1.35 | |
| USB p50 Dongle / Pro Micro | x0.63 / x0.58 | x0.57 / x0.57 | |

## Caveats

- The DKs transmit with `ant_sim.py`, a host-driven master paced by EVENT_TX. It is
  not a sensor's own firmware.
- `summary.md` and `summary.json` were regenerated on 2026-12-07 with
  `--report-only` (wip/master-slot tools: transmitter sent % per ramp sensor,
  non-monotone ladder rule). Every other table is unchanged; the charts are
  byte-identical.
- `ant_sim` exited with rc 1 in the 8 and 16-sensor ramp windows and in the scan,
  because its strict pacing check failed. (Corrected 2026-12-07: the first version
  called this harmless, and it was not.) The fallback fired because the
  transmitting RadiANT stack **skipped master slots**: on a board running several
  master channels, the faster channel lost slots to a slower one's transmit armed
  far ahead. A skipped slot never went on air, so every receiver lost it, the
  Garmin included, and the stack told the host nothing. From the sims' own
  EVENT_TX counts (`summary.md`, "transmitter sent %"): in the 8-sensor window the
  8 Hz radar sent 86.6 % of its slots (13 % skipped) and the other seven 99.3–99.6 %;
  in the 4-sensor window CSC and HR sent 98.8 %. The 8-sensor loss figures above
  therefore include those never-sent frames on every receiver equally, which leaves
  the same-window gaps (and the verdicts) standing but inflates the absolute figures.
  Net of the radar, 8-sensor loss is 7.5 % (Garmin), 1.2 % (Pro Micro) and 0.9 %
  (Dongle), and 0.6–1.8 % per sensor on the two RadiANT sticks. Fixed in
  48dc50cc (ADR 0024 amendments 2026-12-07): a listening master posts its next
  slot from its turnaround close, and a slot that is still skipped is reported as
  EVENT_CHANNEL_COLLISION. The follow-up above has the before and after figures.
- The acquisition cycles were phase-locked: each cycle started a fixed time after
  the previous one, so the receivers opened at a phase of the master's period that
  drifted by ~0.03–0.05 s per cycle and wrapped (a sawtooth in the per-cycle times).
  The medians reflect where those phases fell, not the stacks. The verdicts are
  still Equal, but the figures should not be read as acquisition speed.
  `ant_compare.py` now adds a seeded random start delay of up to one period to each
  cycle; the rerun with that delay is in the follow-up above.
- The ramp ran one 300 s window per count. 16-sensor loss (2.6 %) coming in below
  8-sensor loss (4.1 %) is window-to-window room variation, not a trend.
- 1-sensor single-channel loss sits at the room's floor (≤ 0.25 % on every receiver
  this sitting). Equal there means "no difference visible at this floor".
- One sitting, one placement. On other days this room has shown an unstable
  5–8 % loss floor, so every verdict here is same-window only, and absolute
  figures should not be compared across sittings.
