# RadiANT's spectrum against BLE's, tinySA Ultra, 2026-12-25

Behind [the bench record](../../../docs/evidence/bench/2026-12-25-spectrum.md). Made by
[`tools/tinysa_compare.py`](../../../tools/tinysa_compare.py); the method is in
[`spectrum_tx`'s README](../../../radiant/samples/spectrum_tx/README.md#method).

| File | What |
|---|---|
| `summary.csv` | Every verdict, with the latest try of each check. `MISSING`: bandwidth was not measured in that run |
| `edge_first_try_*.csv` | The first try of the two band-edge groups that were repeated |
| `trust_160_sweeps.csv`, `trust.png` | The first trust check, and the plot of the second |
| `feather_*`, `pb03f_*` | Plots of each run |
| `traces.csv.gz` | Every trace. Stays on the bench PC, not in git |
