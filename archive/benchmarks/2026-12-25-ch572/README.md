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
| `ble_with_requests.txt` | A request to the heart-rate sensor in every slot, with and without BLE, from `scripts/cmdble.py` |
| `ble_alone_10min.txt` | The BLE link alone |
| `net_*_merged.txt` | The light again, on the final driver |
| `hrack_old_new.txt` | Acknowledged heart-rate requests, the driver without ("old") and with ("new") the radio stop, in turn |
| `edge_*.txt` | The CH572's console while the Edge 1040 used the light and the heart-rate sensor |
| `pause_*.txt` | Eight 20-minute runs of heart rate and BLE, "old" and "new" as above. `pause_first_*` ran an earlier check that refused good packets |
| `pause_interference_live.txt` | Every frame and miss while another transmitter started, from 62 s on |
| `scripts/trace.py`, `pause.sh`, `abhr.sh`, `loss.py`, `lone.py`, `tdump.py`, `edgelog.py` | What produced those |
| `pb03f_*.txt` | The PB-03F light from flash against the Garmin stick (the settings test was not saved) |
| `trainer.txt` | The smart trainer against the nRF5340, and its counters after the Edge; from `scripts/fec.py` and `feclisten.py` |
| `trainer_both_60min.txt` | The trainer commanded over FE-C and FTMS for an hour, then its counters; from `scripts/both4.py`. `_small_stack` is the hour on the build before, `trainer_both_3min.txt` the short run after the stack fix |
| `trainer_acks_15ms.txt` | FE-C acknowledgements with the BLE link off and on, at a 15 ms interval, from `scripts/cmdfast.py`; `cmdtr.py` is the same at 40 ms (its log was not kept) |
| `trainer_ftms_conformance.json` | The FTMS conformance run on the final build |
| `trainer_edge_zwift.txt` | The trainer's console while the Edge 1040 and Zwift on Android used it, from `scripts/plog.py` |
| `trainer_erg_3min.txt` | The rider who makes their own power, commanded from both sides, from `scripts/both5.py`; `restart.py` stops and restarts the rider (its log was not kept) |
| `scripts/two.py` | What those scripts share |
| `scripts/both.py` | The 5340 receives the heart rate while the PC holds the BLE link |
| `scripts/ble1.py`, `swp.py` | The PC as scanner, over a sweep of the answer's delay; alone and beside the sensor |
| `scripts/ble2.py` | The PC as client: read, subscribe, stay |
| `scripts/regs.py` | The radio block's registers before and after a 2.4G frame; `main_mix.c` and `link_mix.c` are the image it needs |
| `scripts/hrack.py` | Acknowledged requests to the heart-rate sensor |
| `scripts/keep2.py` | The light's last mode over a reset |
| `scripts/t3.py`, `t4.py` | Signal strength, modulation index, continuous listening |
