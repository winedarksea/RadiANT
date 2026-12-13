# Item 7: overnight soak, 2026-12-12 13:48 to 2026-12-13 05:48 CST

Image: v1.3.0 Matter release image on the XIAO nRF54LM20A (node 0x5E).
Sensors: sim_power #4711 (200 W, 85 rpm) and sim_hr #4712, each for 57 600 s.

| Check | Result |
|---|---|
| Restarts | 0: no boot banner, no fault, no assert in `console.log` (4188 lines) |
| Uptime stamps | Climb all night. Three apparent drops are the 32-bit µs log clock wrapping every 71.6 min, not restarts. |
| sim_power | 230 692 messages (230 682 expected), PASS |
| sim_hr | 233 906 messages (233 883 expected), PASS |
| Matter read at 07:56, 2 h after the sims stopped | `br1209.sh read 0x5E` rc=0. PartsList `[1, 2, 10..16]`, every bridged endpoint Reachable, Occupancy 0 (sims off) |
| Liveness dropouts | 465 events of 3 fields going STALE, then recovering. Per quarter of the log: 103, 122, 119, 121. Flat: the room's ANT loss, not a slow leak. |
| Errors logged | 20 CHIP `<err>` lines, all benign: 6 reads on an unknown cluster, 6 on cluster 0x0035 (Thread diagnostics, not built), 4 "no real-time clock", 4 long dispatch (largest 603 ms). One radiant `<wrn>`: a slave opened on RF 3 during discovery. |

The raw `console.log`, the sim logs and `pids.txt` stay local (gitignored).
The Matter read is in Bluefin `~/radiant-ble-hci/br1209-read-0x5E-075651.log`.
