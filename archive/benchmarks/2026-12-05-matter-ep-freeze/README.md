# Matter endpoint ids: checks 1 and 3 on air (2026-12-05)

Pre-release hardening, stream D. TODO.md "Matter endpoint ids" checks 1 and 3
on the nRF54L15 DK, commissioned to a real controller. **Check 1 (core
property): PASS. Check 3: PASS.** Check 1 ran with two bindings instead of
three, and its "upgrade boot from a store without `br/brd_ep_hw`" half was not
run (see Not covered). The same sitting ran the **factory reset on air: PASS**
(20 s hold is a no-op, 30 s wipes, recommission works, RRAM really erased).

## Images

`apps/dongle_thread` from c6791c76, built in `C:\wt_prI` as
`thread.conf;matter.conf;bench_pr.conf[;bench_ep_hw.conf]` with
`-DSB_EXTRA_CONF_FILE=matter_sysbuild.conf -DANT_RADIO=core
-DRADIANT_BACKEND=nrf`. Master has since moved to 2f5da9ac. That commit's only
`apps/` change makes `ANT_DONGLE_TEST_MATTER_CREDENTIALS` derived instead of
set, and the resulting `.config` lines are the same.

`bench_pr.conf`: `PAIRING_WINDOW_S=600`, `RADIANT_LOG_LEVEL_INF=y`,
`PAIRING_PROX_BIN=0`. No `PAIRING_WINDOW_AT_BOOT`: the window was opened over
Matter (ANT+ Discovery switch, endpoint 2). `ANT_DONGLE_SELF_CHANNELS=2`.

| Image | `BENCH_EP_HW_POKE` | SHA-256 of zephyr.hex |
|---|---|---|
| `build/bm_pr` | -1 (off) | `5851309d...bc91d74f` |
| `build/bm_pr_ep0` | 0 (writes a 1-byte mark at boot) | `f38a1401...240bf64c` |
| `build/bm_pr_ep40` | 40 (writes a valid mark of 40 at boot) | `bff07695...c854be98` |

Every image change used `scripts\flash_sim_jlink.ps1 -Serial 1057737173`
without `-Erase`, so the settings store carried through. The only erase was
the first bm_pr flash on 2026-12-04 (readback saved first).

**Rig.** Bluefin OTBR (`RadiANT-Test`), nRF52840 HCI dongle,
`home-assistant-chip-core` controller (`~/radiant-ble-hci/l15_commission.py`),
node **0x57**, commissioned 2026-12-04 22:57 on the first attempt.
Console: L15 J-Link VCOM COM11 at 115200. The full capture,
`console-l15.log` (ANSI codes stripped), stays next to this file but is not
committed: dated-archive logs are gitignored. The lines quoted below are
verbatim from it. Sensors: the ambient trainer #52233 (power 0x0B and FE-C 0x11), an
ambient HR strap #8265 (ttype 241), and `tools/ant_sim.py` on the Pro Micro
(`EE6986854FD72803`).

## Results

Times are host clock. Console timestamps wrap every 4294.97 s (a 32-bit
microsecond count, so 01:11:34 is followed by 00:00:00). Not a reboot.

| Step | Observed | Verdict |
|---|---|---|
| Boot credential warning (plan: hardware item) | Every boot: `<wrn> ant_dongle: test DAC and default passcode (20202021): Matter test credentials, see docs/decisions/0027` (as printed then; the firmware now names `docs/decisions.md#adr-0027`) | **PASS** |
| Check 1: bind | Discovery on. The trainer took both self channels: power on EP 3-4, then FE-C (newest) on EP 5-7. No free channel was left for the HR/CSC/SDM sims; CSC and SDM are not in the discovery rotation. | 2 bindings, not 3 |
| Check 1: unbind the newest | 3 s press (held ~10 s, released before 30 s): `long press: evicting device 52233 (type 0x11) ... the newest pairing`; EP 5, 6, 7 removed. Discovery off over Matter. | as designed |
| Check 1: reboot | Restored only #52233 power, EP 3-4. | as designed |
| Check 1: bind one | Discovery on. FE-C #52233 rebound with its record deleted by the eviction: `Added device to dynamic endpoint 8/9/10`. Freed 5-7 not reused. | **PASS** |
| Check 3a: unreadable mark | bm_pr_ep0: `BENCH: br/brd_ep_hw overwritten with 1-byte 0`, then `<err> Endpoint high-water mark unreadable: restoring stored devices, deferring new ones`. EP 3, 4, 8, 9, 10 restored and adopted. | **PASS** |
| Check 3b: no endpoint for a new sensor | 3 s press evicted FE-C (EP 8-10 removed). Ambient HR #8265 bound on channel 6, a sensor never seen before. Its 5 fields got no endpoint: `AddBridgedDevices failed ...: 9f`, retried every second. | **PASS** |
| Check 3c: valid mark | bm_pr_ep40: `BENCH: br/brd_ep_hw overwritten with valid 40`. EP 3-4 restored; #8265 created on **EP 40-44**; no add failures after. Controller read: EP 1 PartsList `[2, 3, 4, 40, 41, 42, 43, 44]`. | **PASS** |
| Back to bm_pr | Restored EP 3, 4, 40-44; no BENCH lines. | as designed |

TODO.md describes 3c as a live restore with a retry within 1 s. With the
POKE image it is a reflash and reboot, as the TODO's 2026-12-04 note says.
The binding restored at boot took the role of the retried bind.

## Factory reset on air (stream D2, same sitting)

bm_pr, node 0x57 holding the trainer #52233 (power + FE-C) and HR #8265.
Owner presses; console as above.

| Step | Observed | Verdict |
|---|---|---|
| 20 s hold | At 3 s: countdown warning, then `long press: evicting device 8265 ... the newest pairing` (EP 40-44 removed). Warnings at 20 s and 10 s left; then `sw0 released: factory reset cancelled`. No reboot. | **PASS** |
| 35 s hold | At 3 s: evicts FE-C #52233 (the newest left). At 30.0 s: `sw0 held 30 s: FACTORY RESET`, then `settings partition (36864 B at 0x174000) erased` and a reboot. | **PASS** |
| Node gone from the fabric | Controller read of 0x57: `CASESession timed out` (CHIP 0x32) at the old address. | **PASS** |
| BLE window reopens | Boot: no restored bindings, `CHIPoBLE advertising started`, commissioning mode 1. | **PASS** |
| Bindings gone | No `binding_store: restored` lines; after recommission EP 1 PartsList is `[2]`. | **PASS** |
| Recommission | Node 0x58 over BLE + Thread, first attempt, `CommissioningComplete errorCode=0`; read over CASE 0.8 s, `CommissionedFabrics: 1`. | **PASS** |
| The erase is real on RRAM | Full readback afterwards (`build\l15_rb_after_reset_20261205.bin`, not committed). In 0x174000-0x17CFFF: no `br/brd`, no `radiant/hrp`, no UniqueID or label of #52233 or #8265. The new fabric's `f/1/` (8), `g/fidx`, `g/gfl` keys are present in plain text (positive control). | **PASS** |

**Release is noticed late (by design, cosmetic).** The pin is sampled only
at the checkpoints (3, 10, 20, 30 s; `factory_reset_hold.h` rule 2). A
release at about 20 s logged "cancelled" at 30.0 s, the moment of the last
checkpoint. Any release before 30 s cancels: a released pin at a checkpoint
stops the chain whatever the elapsed time. But a user watching the console
waits up to 10 s for confirmation.

## Findings

1. **Deferral log rate (nit).** While the mark is unreadable, every pending
   field logs `LOG_ERR "AddBridgedDevices failed"` once a second
   (`ant_bridge.cpp:803`): 5 lines/s for one HR strap, 331 lines in about a
   minute. The behaviour is right, but the console is unreadable in exactly the
   state someone would be debugging. Suggest logging the first failure per
   field and a periodic count.
2. **Window-open eviction picked a silent sensor first (explained, not a
   bug).** At 09:14 the store held #52233 power and #21101 HR (the 2026-12-03
   sim number), both silent overnight. The open evicted one (no console then).
   The trainer woke and rebound at once, which created EP 3-4. With the console
   attached at 09:22, the open logged `evicting device 21101 ... (absent 57 s)`
   as designed.
3. **The ambient trainer occupies both self channels** (power and FE-C on one
   device number). On a 2-channel image it crowds out every other sensor in
   discovery. This matters for the coexistence legs and for any bench that
   needs a chosen sensor to bind.

## Not covered

- Check 1 with three sensors: needs `ANT_DONGLE_SELF_CHANNELS=3` (RAM is at
  99 %) or a room without the trainer.
- Check 1's upgrade boot from a store without `br/brd_ep_hw`: no image here
  deletes the key. It needs a pre-mark build or a delete-mode POKE.
- Checks 2, 4 and 5 were not in this sitting.
