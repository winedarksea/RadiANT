# PB-03F: reception, a real strap and the light, 2026-12-24 and 2026-12-25

Logs behind [the bench record](../../../docs/evidence/bench/2026-12-25-phy62xx-bench.md). The recordings
(`*.gz`) stay on the bench PC and are not in git.

| Files | What |
|---|---|
| `rx1.txt` | 12 minutes, both modulations at six powers, PB-03F and three other receivers |
| `scr1.txt` to `scr6.txt` | Receiver settings, 6 runs of 30 minutes |
| `screen1_cut.txt` | The run before `scr1`, cut at 27 minutes when a USB plug came out |
| `strap1.txt`, `strap2.txt` | A real heart-rate strap, 2 runs of 5 minutes |
| `txpb1/2.txt`, `txft1/2.txt`, `tx_compare.txt` | Transmit range, PB-03F and Feather in turn |
| `light_*.txt` | The PB-03F light: duty, watchdog, commands and network roles |
| `light_nrf52_*.txt` | The nRF52 DK light: off, wake and restart after a hang |
| `mix_net.txt` | 45 minutes of an nRF52 main light with the PB-03F as secondary |

The receiver tools are in [`radiant/port/phy62xx/rx_bench`](../../../radiant/port/phy62xx/rx_bench/README.md):
`strap_ab.py` made the `scr` and `strap` files. `rx1`, `txpb` and `txft` need bench-only code (branch `wip/mod-1b-pb`).
