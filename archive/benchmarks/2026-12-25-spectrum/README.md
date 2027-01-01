# RadiANT's spectrum against BLE's, tinySA Ultra, 2026-12-25

Behind [the bench record](../../../docs/evidence/bench/2026-12-25-spectrum.md). Made by
[`tools/tinysa_compare.py`](../../../tools/tinysa_compare.py); the method is in
[`spectrum_tx`'s README](../../../radiant/samples/spectrum_tx/README.md#method).

| File | What |
|---|---|
| `summary.csv` | Every verdict, with the latest try of each check. `MISSING`: bandwidth was not measured in that run |
| `edge_first_try_*.csv` | The first try of the two band-edge groups that were repeated |
| `trust_160_sweeps.csv`, `trust.png` | The first trust check, and the plot of the second |
| `feather_0dBm/psd.png` | One run's plot, as an example. The other 18 plots of the runs were moved out, see below |
| `traces.csv.gz` | Every trace. Stays on the bench PC, not in git |

## Moved out on 2026-12-31

To keep `archive/` under its budget, 18 `.png` files (2880689 B) left git for the release asset
`radiant-archive-raw-2026-12-31.zip`. **The asset is not uploaded yet**; until it is, the packed copy is only
on the bench PC. Each file's size and SHA-256 are in
[`MOVED-2026-12-31.sha256`](../../MOVED-2026-12-31.sha256), the asset's own in
[`docs/preservation.md`](../../../docs/preservation.md). To run a script that reads them,
unpack the zip at the top of the repository.
