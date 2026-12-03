# Matter confirm-before-create: on-air bench (2026-12-03)

**Rerun in the evening: PASS** (see "Rerun" at the end). The morning run below
was inconclusive, because no bridged endpoint was ever created. The cause was
the 2026-12-02 ZAP regeneration, fixed in 44244664.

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
  Cause, found in the evening: the `usbser` service key
  (`HKLM\SYSTEM\CurrentControlSet\Services\usbser`) is missing, probably
  removed during the 2026-12-01 18:53 `pnputil /delete-driver /force`
  cleanup. Recreating it needs an administrator. No L15 console this run.
- A stale SRP host keeps a node id unusable after an erase until its lease
  (7200 s) runs out. Use a fresh node id.

The L15 was restored to apps/scale from a readback taken before the bench
(`build/l15_restore_scale_1203/`, byte-identical on verify).

## Rerun (evening): PASS

**Console.** The CDC ports were still dead (cause: the `usbser` service key
is missing, see Bench faults), so the log went over J-Link RTT instead. The
bench fragment added `CONFIG_USE_SEGGER_RTT=y`, `CONFIG_LOG_BACKEND_RTT=y`,
an up buffer of 1024 and a down buffer of 16 (RAM 261 060 B, 99.59 %). The
log was read from a guarded J-Link Commander session: `exec
DisableAutoUpdateFW`, `SelectEmuBySN`, `exec SetRTTAddr <_SEGGER_RTT>`,
`connect`, `sleep`, with a TCP reader on port 19021. JLinkRTTLogger and
JLinkGDBServer connect without the guard: one of them dropped the probe into
its bootloader (`PID_0101`), and it recovered by itself after 60 s.

**Root cause of the empty bridge.** Every create failed with:

    <err> chip: [DMG]Attribute size 254 exceeds max size 66, (attrId=0x0000_0000, clusterId=0x0000_001D)
    <err> app: Failed to add dynamic endpoint: Internal error!
    <err> app: matter: AddBridgedDevices failed for 872fb6a1e71cd0f500: ac

`emberAfSetDynamicEndpoint()` refuses a dynamic attribute larger than the
ember IO buffer, which is sized from the generated `ATTRIBUTE_LARGEST`.
f9b15e88 regenerated the ZAP for the Discovery switch and dropped that value
from 259 to 66, while `kDescriptorAttributeArraySize` stayed at 254. Each
retry also used up an endpoint id: the first endpoint that succeeded was 2591.

**Fix (44244664).** Cap the Descriptor list size at `ATTRIBUTE_LARGEST`.
Static-assert the Descriptor lists and the two 32-byte strings (NodeLabel,
UniqueID) against the buffer; the strings' assert is the one a ZAP shrink
below 32 trips. Do not advance
the endpoint id after a hard create failure.

Image: `build/bm_rtt` (bench_rtt.conf: window 600 s, INF logs, prox bin 0,
RTT). Erased, commissioned as node 0x56 on the first try (0x55's SRP record
was still live), Discovery switch on, strap bound. Strap
#21101 with page 84 at 150, 830 and 860 s; sim t=0 is 16:37:18.

| Step | Observed | Verdict |
|---|---|---|
| Derived outputs created | strap At Rest/Zone 2/Zone 3/Worn/Active = 2591-2595, ambient trainer #52233 Worn/Active = 2596/2597; read by the controller with labels, Reachable, occupancy values | **PASS** |
| One page-84 frame (150 s) creates nothing | no temperature/humidity endpoint | **PASS** |
| Frame at 830 s (680 s after the first) creates nothing | no endpoint: the window had expired | **PASS** |
| Frame at 860 s (30 s later) creates temperature + humidity | `endpoint 8 ... cluster 0x0402`, `endpoint 9 ... 0x0405`, CHIP 2598 = 2150 (21.50 °C), 2599 = 4500 (45.00 %) at device 01:04:33.8 | **PASS** |
| Restart (reflash without erase, 44244664 image) | all 9 restored, the 7 occupancy endpoints adopted on the same ids; 2598/2599 read Null until page 84 is heard | **PASS** |

Timing argument for the 860 s row. Strap Worn first went to 1 at device
00:50:20.1, which cannot be earlier than sim t=0 plus the 2 s WORN dwell
(16:37:20). The create at 01:04:33.8 is therefore at 16:51:33.7 or later:
at least 25 s after the 830 s frame (16:51:08), and the 860 s frame
(16:51:38) is the only later one.

Not exercised on air: the endpoint-id fix itself. That needs a create that
fails persistently; it is covered by code reading only.

Restore: apps/scale from the same readback. The verify readback differs
from it only in 188 bytes at 0x178200-0x178B4F (the settings area, written
by the scale app after boot). RTT log: `build/l15_rtt_1203_fix.log`.
