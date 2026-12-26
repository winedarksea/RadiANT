# Encryption on the CH572, 2026-12-25

Scripts and results for [docs/ch572-ble-encryption.md](../../../docs/ch572-ble-encryption.md).
The scripts are kept as they ran: paths are the bench PC's.

| File | What it does |
|---|---|
| `eb.py`, `lsi.py` | Run `enc_bench`: known answers and times, the slow oscillator's jitter |
| `pair.py`, `rep.py` | Pair, use the link, unpair; the same many times |
| `load.py` | Control Point commands back to back |
| `both_sides.txt`, `both5.py` | Commands over ANT+ and the encrypted link at once |
| `two.py` | The console, which the others import |
| `depth.py` | The patch that measured the main loop's stack depth |
| `load.txt`, `pairings.txt`, `enc_bench.txt` | Results. In `load.txt` one encrypted run of round 2 was stopped by hand, and two runs after it failed because the PC was still paired; they are left out |
