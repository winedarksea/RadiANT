# RadiANT on the CH572 on air, 2026-12-25

Logs and bench scripts for
[docs/evidence/bench/2026-12-25-ch572.md](../../../docs/evidence/bench/2026-12-25-ch572.md).
The scripts are kept as they ran: paths are the bench PC's.

| File | What |
|---|---|
| `net_ack.txt` ... `net_cross.txt` | The light against the nRF5340, one file a script in `scripts/net/` (from the PB-03F's) |
| `net_cross_console.txt` | The end of the crossing run, and the light's own counters |
| `ble_with_hr_5min.txt` | Heart rate alone and with BLE, 5 minutes each, twice; then 10 minutes of both, with a pause |
| `ble_with_hr_10min.txt` | Both for 10 minutes: the other six runs, the first with a pause |
| `ble_alone_10min.txt` | The BLE link alone |
| `scripts/both.py` | The 5340 receives the heart rate while the PC holds the BLE link |
| `scripts/ble1.py`, `swp.py` | The PC as scanner, over a sweep of the answer's delay; alone and beside the sensor |
| `scripts/ble2.py` | The PC as client: read, subscribe, stay |
| `scripts/regs.py` | The radio block's registers before and after a 2.4G frame; `main_mix.c` and `link_mix.c` are the image it needs |
| `scripts/hrack.py` | Acknowledged requests to the heart-rate sensor |
| `scripts/keep2.py` | The light's last mode over a reset |
| `scripts/t3.py`, `t4.py` | Signal strength, modulation index, continuous listening |
