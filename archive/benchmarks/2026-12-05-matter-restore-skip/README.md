# Failed Matter endpoint restore is no longer permanent: on air (2026-12-05)

TODO.md "Core device stability review (2026-12-04)", High item: a stored
endpoint record that fails to restore at boot must keep its slot and its place
in the stored list, and come back with its original endpoint id. The plan's
bench regression ran on the nRF54L15 DK, commissioned to a real controller.
**All three sittings: PASS.**

## Images

`apps/dongle_thread` from branch `wip/restore-skip` at **4184116f** (the
second review round), built in `C:\wt_rs` as
`thread.conf;matter.conf;bench_pr.conf;health.conf[;fault conf]` with
`-DSB_EXTRA_CONF_FILE=matter_sysbuild.conf -DANT_RADIO=core
-DRADIANT_BACKEND=nrf`. `bench_pr.conf` is the one from the 12-05 morning
sitting (`PAIRING_WINDOW_S=600`, `RADIANT_LOG_LEVEL_INF=y`,
`PAIRING_PROX_BIN=0`). A third review round landed after this sitting, before
the merge (see "After the sitting").

| Image | Fault Kconfig | SHA-256 of zephyr.hex |
|---|---|---|
| `build/rs_bm` | none (`TEST_FAIL_RESTORE_INDEX=-1`) | `F1AE6F1D...ABE0EEA5` |
| `build/rs_flt` | `INDEX=1`, `READS=3`: the record read fails at boot and on the first two one-minute re-reads, then clears | `F7B1CBBA...FAB65F70` |
| `build/rs_fltA` | `INDEX=1`, `ADD=y`: the explicit-index add of index 1 fails every time | `DFA3E7C1...66B61970` |

RAM 99.16 %, FLASH 55.0 % for all three. Every flash used
`scripts\flash_sim_jlink.ps1 -Serial 1057737173` without `-Erase`, so the store
carried through.

**Rig.** Bluefin OTBR (`RadiANT-Test`) and the `home-assistant-chip-core`
controller (`~/radiant-ble-hci/l15_commission.py`, logs `rs-1205-*.log`), node
**0x58**. The ANT+ Discovery switch (endpoint 2) opened and closed the pairing
window. Console: L15 VCOM COM11 at 115200. `console-l15.log` sits beside this
file (gitignored, not committed); the lines below are verbatim from it.

**Sensors.** The ambient trainer #52233 and HR strap #8265 were switched off for
the whole sitting. Every sensor was `tools/ant_sim.py` on the Pro Micro
(`EE6986854FD72803`), one at a time: HR **A** #31001, power **B** #31002, HR
**C** #31003. Note: killing the `ant_sim.py` process leaves the Pro Micro's
master channel transmitting. The next `ant_sim.py` run resets it. In sitting 3
this let A be heard straight after the reboot, which only moved the rebuild
start earlier.

## Setup (bm_pr image, before the fault images)

Discovery on. A bound on self channel 7: `Added device to dynamic endpoint 3
(index=0)` through `endpoint 7 (index=4)`. B bound on channel 6: endpoints 8-9
(indexes 5-6). Discovery off. The fault index 1 is A's endpoint 4.

## Sitting 1+2: skipped at boot, list and slot kept, fault clears at runtime (rs_flt)

The plan's sittings 1 (fail for good) and 2 (fault clears) ran as one. The
create and unbind both happened while the record was still unreadable. The
slot reservation lasts until the record is rebuilt or retired, whether or not
it is readable, so the later steps exercise the same property.

| Step | Observed | Verdict |
|---|---|---|
| Boot, A silent, B on | `BENCH: read of stored bridged device 1 failed on purpose (read 1 of 3; then it clears)`, `stored bridged device 1 unreadable - skipped, slot kept; read again each minute`. Endpoints 3, 5-9 restored; B adopted 8-9. | **PASS** |
| Unbind B (3 s press) | `long press: evicting device 31002 ... the newest pairing`; `Removed dynamic endpoint 8 (index=5)`, `9 (index=6)`. The stored list was persisted with index 1 still in it (proved by the reboot below). | **PASS** |
| Create (C binds) | Discovery on, C bound on channel 6: `Added device to dynamic endpoint 10 (index=5)` ... `14 (index=9)`. The reserved index 1 was not taken; freed ids 8-9 not reused. | **PASS** |
| Fault clears | Re-reads 2 and 3 failed (`read 2 of 3`, `3 of 3`), then at about 180 s: `stored record 1 readable again: endpoint 4 (31a5793d64489bc803, type 0x0107)`. A stayed bound and silent, so the entry was kept. | **PASS** |
| A comes back | `Added device to dynamic endpoint 4 (index=1)`, `restored endpoint 4 (31a5793d64489bc803, type 0x0107, index 1) late: its sensor is back`, `adopted stored endpoint 4`. No new endpoint, no duplicate. No reboot. | **PASS** |
| Reboot onto rs_bm | No BENCH or skip lines. Controller: EP 1 PartsList `[2, 3, 4, 5, 6, 7, 10, 11, 12, 13, 14]`. Every endpoint came back with its original id. | **PASS** |

## Sitting 3: the rebuild fails every time (rs_fltA)

| Step | Observed | Verdict |
|---|---|---|
| Boot, A heard | Endpoints 3, 5, 6, 7 adopted within the first second. Endpoint 4: `BENCH: add of stored bridged device 1 (endpoint 4) failed on purpose`, `could not restore endpoint 4`, `not rebuilt; 4 tries left, next in 2 s`. | **PASS** |
| Backoff | Tries at 00:52:47, :49, :53, 00:53:01, :17: +0, 2, 6, 14, 30 s. Each one logged the BENCH line and the tries left. | **PASS** |
| Give up | `stored endpoint 4 not rebuilt after 5 tries: retired, 31a5793d64489bc803 gets a new endpoint`, `removed stored endpoint 4 (..., index 1, never restored): rebuild failed`, then in the same pass `Added device to dynamic endpoint 15 (index=1)`, `"Heart Rate 31001 Zone 2"`. | **PASS** |
| Boot and other endpoints not held up | Endpoints 3, 5-7 and 10-14 were live and adopted while the retries ran. | **PASS** |
| Back to rs_bm | `restored endpoint 15 (31a5793d64489bc803, type 0x0107)` at index 1, no BENCH, skip, warning or error lines from `app`. PartsList `[2, 3, 15, 5, 6, 7, 10, 11, 12, 13, 14]` (storage-index order). | **PASS** |

## After the sitting

Review rounds 3 and 4, plus a last fix (8cf0e1bb), changed parts this sitting
did not reach:
- skipped endpoint ids raise the counter as a maximum, ignoring 0xFFFE and 0xFFFF;
- `brd_ids` is trusted over the count;
- an unreadable `brd_ids` is rebuilt by probing the record keys, in place of a hold;
- only a user unbind (long press or window eviction) made while a record's identity
  is unknown retires that record once it reads. A host-takeover release does not;
- the rebuild's Changed path runs the same checks as the re-read.

The re-read keep path that sitting 2 used has the same outcome as before: A
stayed bound and was never evicted.

**Final image boot check** (merged as 20fee4c4; rs_bm at 8cf0e1bb, SHA-256
`CE983242...ADDF3793`, RAM 99.19 %, FLASH 55.02 %): flashed onto this store
without erase. No `app` warnings or errors. Controller PartsList
`[2, 3, 15, 5, 6, 7, 10, 11, 12, 13, 14]`, unchanged. ztest `matter_storage`
87/87 on native_sim (Bluefin).

## Bench state left behind

The L15 runs the final rs_bm (8cf0e1bb), node 0x58. Bound: A #31001 (endpoints 3, 15, 5, 6, 7) and C
#31003 (10-14).
