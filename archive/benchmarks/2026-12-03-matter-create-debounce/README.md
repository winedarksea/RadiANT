# Matter confirm-before-create: on-air bench (2026-12-03), INCONCLUSIVE

On-target check of the confirm-before-create gate (merges dbf71eb0 and
58e370fe) on the nRF54L15 DK, commissioned to a real controller. Connection
and commissioning passed. **The gate itself was not exercised on air**: the
strap bound, but no bridged endpoint of any kind reached the CHIP side, not
even the derived occupancy outputs the gate exempts. The L15 console was
unavailable (see Bench faults), so the break could not be located.

## Images

`apps/dongle_thread` from 826fc3cb (tree identical to master 58e370fe), built
as `thread.conf;matter.conf` with `-DSB_EXTRA_CONF_FILE=matter_sysbuild.conf
-DANT_RADIO=core -DRADIANT_BACKEND=nrf` plus a bench fragment. Single image:
flash `dongle_thread/zephyr/zephyr.hex`. Both linked at FLASH 850 772 B,
RAM 259 660 B (99.05 %, unchanged by the eviction fix).

| Image | Bench fragment | SHA-256 of zephyr.hex |
|---|---|---|
| `build/bm_mcd` | `PAIRING_WINDOW_S=600`, `RADIANT_LOG_LEVEL_INF=y` | `e665f94a...3dc93875` |
| `build/bm_mcd_p0` | as above + `PAIRING_PROX_BIN=0` | `bb81fd94...f3a267c8` |

No `PAIRING_WINDOW_AT_BOOT`: the window was opened over Matter with the ANT+
Discovery switch (endpoint 2 OnOff), so no button press was needed anywhere.

**Rig.** Bluefin OTBR (`RadiANT-Test`, channel 25, leader), nRF52840 HCI
dongle, `home-assistant-chip-core` controller (`~/radiant-ble-hci/
l15_commission.py`, which now takes `L15_NODE` from the environment).
HR master: `tools/ant_sim.py --profile heart-rate --device-number 21101
--page84 ...` on the Pro Micro (`EE6986854FD72803`).

## Results

| Step | Observed | Verdict |
|---|---|---|
| Erase, flash, commission over BLE + Thread | Node 0x54 failed CASE three times: the controller resolved a stale SRP record (`4A11D86C25823531`, `...:948a`) left from an earlier commissioning under the same fabric and node id; the device was at `...:6970`. Node 0x55: commissioned in 11.1 s, read over CASE 0.2 s. | **PASS** (with the node-id workaround) |
| Discovery switch | On over Matter opened the pairing window; at 600 s the switch reported Off by itself (window expiry mirrored) in both runs | **PASS** |
| Restart | Reflash without erase: CASE read again with no recommissioning | **PASS** |
| Strap binds | Readback of settings after run 2: `radiant/bind/0` = #21101 type 0x78 trans 5; `radiant/bind/1` = #52233 type 0x0B (the ambient trainer) | **PASS** |
| One page-84 frame creates nothing | No endpoints at all after 150/180 s | not informative |
| Two frames 30 s apart create temperature + humidity | No endpoints after 860/890 s either | **NOT SHOWN** |
| Strap's derived outputs (gate-exempt) | Never appeared; settings hold no `br/brd_cnt` or `br/brd/<n>`, so the CHIP glue never added a bridged device | **FAIL, cause unknown** |

Run 1 (`bm_mcd`, prox bin 3): page 84 at 180, 860, 890 s. Run 2
(`bm_mcd_p0`, proximity off): page 84 at 150, 830, 860 s. Garmin `006`
tuned to #21101 confirmed the sim on air at ~4 Hz.

A control with the pre-gate 11-26 image (`l15_window600_aa1001a.hex`, flashed
over the commissioned state) was attempted: it joins Thread but CASE times
out (it predates the 12-01 onboarding configuration), so it cannot serve as
the Matter-side control.

## What this does and does not say

The gate exempts DERIVED samples (`radiant_rules.c` sets the flag), and the
derived endpoints are missing too, so the gate alone does not explain the
empty bridge. No bridged endpoint has yet been seen by a real controller on
any image: the 11-26/11-27 benches had no controller, and the 12-01
onboarding paired no sensor. This is the open TODO item "CHIP-side wiring
test". Next step: rerun with a working console and read the `endpoint`,
`liveness` and `FlushHandler` lines.

## Bench faults

- All CDC ports on the Windows host are in problem code 19 (registry
  configuration damaged): the L15 VCOMs COM3/COM4 and the TI COM10/COM11.
  Needs an administrator to reinstall the devices. No L15 console this run.
- A stale SRP host keeps a node id unusable after an erase until its lease
  (7200 s) runs out. Use a fresh node id.

The L15 was restored to apps/scale from a readback taken before the bench
(`build/l15_restore_scale_1203/`, byte-identical on verify).
