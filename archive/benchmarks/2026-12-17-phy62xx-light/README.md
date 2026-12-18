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
| `net_flash_ack.txt`, `con_flash_ack.txt` | Evening, from flash: as `net_ack` |
| `con_edge.txt` | The owner's Edge pairs #23199; main on its own (the Varia off) |
| `con_varia.txt`, `sniff_varia.txt` | Varia on: the Edge's Connect into the Varia's network forwarded (the fault), then, after a reset, light 2 under the Varia and the slot crossing (CRC errors, 16 misses, lost). `sniff.py` on the light's 0x23 and shared channels |
| `con_live.txt`, `sniff_live.txt` | Light 2 under the Varia, healthy, 90 s; `sniff.py` on the light's and the Varia's 0x23 (the Varia relays light 2's page 1) |
| `con_move.txt` | With both fixes: Varia off (main), Varia on (moves to light 2), 4.5 min as light 2 |

`net_*.txt` is the stick's side, `con_*.txt` the light's console (counters with `c`, scheduler with `k`, status with `s`).

`scripts/`: the stick-side tests (`net_*.py`, which need `pbx.py` and the repo's
`tools/`), the console logger `console.py`, the passive `sniff.py`, the flash writers `flash.py` and `flash_resume.py` (they load THB2's `rdwr_phy62x2.py`, given as their first argument), and the RAM loader: `s2load.py` with the
stage-2 loader `stage2.c`, built by `build.sh` against an SDK copy
(`PHY62XX_SDK_DIR`). The stage-2 loader is started by the `L`/`J` commands of
the bench's earlier test firmware, which is not in this repository; an image
written to flash with `rdwr_phy62x2.py` needs none of this.
