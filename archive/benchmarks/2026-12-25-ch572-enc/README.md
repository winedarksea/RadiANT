# Encryption on the CH572, 2026-12-25

Scripts and results for [docs/ch572-ble-encryption.md](../../../docs/ch572-ble-encryption.md).
The scripts are kept as they ran: paths are the bench PC's.

## The finished code

| File | What it does |
|---|---|
| `noise.py`, `ent.py`, `nist.txt` | Raw samples of the slow oscillator over 1000 restarts, simple figures, and what NIST's SP 800-90B tool (commit 87c104d0) said of them |
| `during.py`, `during.txt` | Pairings while the nRF5340 sends FE-C commands. With `cut` the board drops the link in the middle; that needs a console command `X` that calls `ble_conn_close()`, which is not in the repository |
| `both_plain.txt`, `both_enc.txt` | `both5.py 4 tol`, without and with `enc` |
| `conformance_*.json` | `ble_central.ps1 -Mode ftms-conformance`: not paired, paired by the script, already paired |
| `both_enc60.txt`, `both_enc60_series.txt` | `both5.py 60 tol enc`, before the review's fixes, and the power that page 25 reported (seconds, watts, event count) |
| `reads.py`, `reads.txt` | Pairings while the PC reads. This and the `*_fixed` files, with another hour in `both_enc60_fixed.txt`, are from after the review's fixes |
| `load2.txt` | `load.py 25 1` three times each way |
| `su.py` | The deepest chain of calls, from GCC's `-fcallgraph-info=su`; it does not see WCH's library or interrupts |
| `stk.py`, `stk.txt` | The functions in a copy of the stack at its deepest; needs a console command that prints it, also not in the repository |

## The prototype

`lsi.py` and the console fields that some of these read are gone since.

| File | What it does |
|---|---|
| `eb.py`, `lsi.py` | Run `enc_bench`: known answers and times, the slow oscillator's jitter |
| `pair.py`, `rep.py` | Pair, use the link, unpair; the same many times |
| `load.py` | Control Point commands back to back |
| `both_sides.txt`, `both5.py` | Commands over ANT+ and the encrypted link at once |
| `two.py` | The console, which the others import |
| `depth.py` | The patch that measured the main loop's stack depth |
| `load.txt`, `pairings.txt`, `enc_bench.txt` | Results. In `load.txt` one encrypted run of round 2 was stopped by hand, and two runs after it failed because the PC was still paired; they are left out |
