<!-- SPDX-License-Identifier: Apache-2.0 -->
# Raw logs: ANT frames with BLE's modulation, 2026-12-16

The record is [`docs/evidence/bench/2026-12-16-ble-modulation.md`](../../../docs/evidence/bench/2026-12-16-ble-modulation.md).
The `.json.gz` files (kept on the bench machine only; `.gitignore` leaves them out) are `b1m.py record` and PB-03F `track.py` output; gunzip one
before `b1m.py analyse` (on branch `wip/ble1m-tx`, `archive/spikes/ble1m_tx`).

| Files | Run |
|---|---|
| `null1` | 3-min control at an earlier, too-strong placement. Not used |
| `place2` | Placement check, Feather sending |
| `null2` | 12-min control, both halves `Nrf_1Mbit` |
| `step2` | 40 min, Feather sending, Garmin + nRF54L15 DK + nRF52 DK |
| `place3_l15tx`, `step3` | Placement and 40 min, nRF54L15 DK sending |
| `step4_fwd`, `step4_back` | Acknowledged data to and from the Garmin |
| `step5_*` | Bursts, option off, on, off |
| `pb03f_sweep1.txt` | PB-03F frame layouts seen by the raw sniffer |
| `pb03f_10min` | Not counted: the Feather channel was empty |
| `pb03f_10min_b`, `pb03f_tx_status.txt` | PB-03F and nRF54L15 DK tracked 10 min; the PB-03F's own counters |
