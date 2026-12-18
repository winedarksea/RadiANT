# PHY62xx bike light on air, 2026-12-17

Logs and bench scripts for
[docs/evidence/bench/2026-12-17-phy62xx-light.md](../../../docs/evidence/bench/2026-12-17-phy62xx-light.md).
All from the final build of `radiant/port/phy62xx/light` with
`LIGHT_DEVICE_NUMBER=23199`.

| File | What |
|---|---|
| `load.txt` | The RAM load: stage-2 loader through test firmware v3z, then the image's two segments |
| `net_ack.txt`, `con_ack.txt` | Garmin stick as controller: pages, then 8 acknowledged Settings |
| `net_main.txt`, `con_main.txt` | The light as main light of a network, the stick as controller and as secondary |
| `net_sec.txt`, `con_sec.txt` | The light as secondary under the stick's main light 4321 |
| `net_gap.txt`, `con_gap.txt` | As `net_sec`, with the main light's shared channel closed for 4 s |

`net_*.txt` is the stick's side, `con_*.txt` the light's console (counters with `c`, scheduler with `k`, status with `s`).

`scripts/`: the stick-side tests (`net_*.py`, which need `pbx.py` and the repo's
`tools/`), the console logger `console.py`, and the RAM loader: `s2load.py` with the
stage-2 loader `stage2.c`, built by `build.sh` against an SDK copy
(`PHY62XX_SDK_DIR`). The stage-2 loader is started by the `L`/`J` commands of
the bench's earlier test firmware, which is not in this repository; an image
written to flash with `rdwr_phy62x2.py` needs none of this.
