<!-- SPDX-License-Identifier: Apache-2.0 -->
# Raw logs: BLE's modulation as the nRF default, 2026-12-24

The record is [`docs/evidence/bench/2026-12-24-ble-default.md`](../../../docs/evidence/bench/2026-12-24-ble-default.md).
Each `.txt` is what `b1m.py` printed for the run. The recordings it read are the
`.json.gz` files of the same name (kept on the bench machine only; `.gitignore`
leaves them out); gunzip one before `b1m.py analyse` (on branch `wip/mod-1b`,
`archive/spikes/ble1m_tx`, revision `8cc841d2`). The transmitter's Bluetooth address
is replaced by `xx:xx:xx:xx:xx:xx` in both. `garmin` is the Garmin USB-m, `second`
the ANT USB Stick 2.

| Files | Local start | Run |
|---|---|---|
| `place_r1`, `r1` | 16:15, 16:19 | Feather, no Bluetooth |
| `place_r3`, `place_r3b`, `place_r3c` | 16:46 to 16:53 | nRF52 DK placements, too strong. Not used |
| `place_r2`, `r2` | 16:56, 16:57 | Feather with a Bluetooth connection. Stick 2 outside the placement range in both |
| `place_r2b`, `r2b` | 22:11, 22:13 | R2 repeated for Stick 2. The Garmin was outside the range in the placement run |
| `place_r3d` | 22:26 | nRF52 DK placement, too strong. Not used |
| `place_r3e` | 22:32 | nRF52 DK placement in range, but with loss at full power. Not used |
| `place_r3f`, `r3` | 22:42, 22:43 | nRF52 DK |
