# 2026-12-20: a 120 Hz master on the MPSL gate

The record: [docs/evidence/bench/2026-12-20-mpsl-120hz-master.md](../../../docs/evidence/bench/2026-12-20-mpsl-120hz-master.md).

- `summary.csv`: every run, one line each. Garmin-tracked runs give received,
  RX_FAIL, loss and the device's own slot rate (`eq status` before and after);
  the burst runs (`in3*`) give the master's outcomes and the slave's whole and
  broken bursts.
- The per-run `*.json` (ant_scan_rate / ant_ack_pair) and `*.log` (the DK's
  COM11 console) are local only, as for every dated folder.
- Scripts, as run from a `_ec7m/` folder at the worktree root (so `bench.py`'s
  ROOT is the repository): `bench.py` (one Garmin window with `eq status` on
  either side), `ab.ps1` (direct / MPSL before / MPSL after, alternating),
  `ab2.ps1` (direct / after / after with 1 s advertising), `bursts.ps1`
  (inbound 3-packet bursts, MPSL and direct dongle images alternating),
  `logcap.py` (COM11 with DTR), `build.ps1` (the L15 gear changer row).
