# 2026-12-20: a 120 Hz master on the MPSL gate with a BLE connection up

The record: [docs/evidence/bench/2026-12-20-mpsl-120hz-connected.md](../../../docs/evidence/bench/2026-12-20-mpsl-120hz-connected.md).

- `summary.csv`: every run, one line each: Garmin `received` and loss (60 s
  windows; 30 s for the single runs), the device's slot rate (`eq status`
  either side), and on the diagnostic images the share of transmit requests
  MPSL refused (`blocked_pct`, D2SL) and of follow-on extensions refused
  (`ext_refused_pct`, D2XT) over the window, with the link's interval
  (1.25 ms units) and peripheral latency as `eq link` read them.
- The per-run `*.json` (ant_scan_rate) and `*.log` (the DK's COM11 console,
  with the `eq probe` captures) stay local, as for every dated folder.
- Scripts, as run from a `_ec7n/` folder at the worktree root: `run.py` (one
  window: optional Bleak central that connects, bonds and subscribes to Gear
  Changer Data, `eq link` to set the interval and latency, `eq probe`, then
  the Garmin window with `eq status` either side), `ab.sh` and `ab2.sh` (the
  two alternating sittings), `exp.sh` (flash one image, probe and count),
  `d2.py` (D2 counter deltas), `prb.py` (the blocked arc against the
  connection interval from an `eq probe` capture), `summary.py`,
  `build.ps1` (the L15 gear changer row, extra overlays appended) and the
  overlays: `d0.conf` (diagnostics only: the shipped data length),
  `diag.conf` (also the host's user PHY and data length APIs, which turn
  `BT_AUTO_DATA_LEN_UPDATE` off), `d27.conf`, `dle.conf`, `dphy.conf`, and
  `e1`/`e3`/`e4`/`e5` (connection event length 2500 us, event extension
  off, TX_GROW off, peripheral-initiated 2M PHY).
