# Matter bridge store clear and refusal: on air (2026-12-09)

The no-fabric bridge store clear (`NoFabricClear` in
`apps/dongle_thread/src/matter/bridge_storage_codec.h`) and its sticky refusal
key `br_refuse`, checked on the nRF54L15 DK commissioned to a real controller.
Removal clear, fault mode 1 and fault mode 2: **PASS**. Fault mode 2 also showed
a side effect worth fixing (see "Finding"). The power-cut case was **not run**
(skipped by the owner).

## Images

`apps/dongle_thread` at master **0280f546** (the Matter sources are unchanged
from there to the commit that adds this file), built in `C:\wt_bench` as
`thread.conf;matter.conf;bench_pr.conf[;bench_br_clear_fault.conf]` with
`-DSB_EXTRA_CONF_FILE=matter_sysbuild.conf -DANT_RADIO=core
-DRADIANT_BACKEND=nrf`. `bench_pr.conf` (untracked) is `PAIRING_WINDOW_S=600`,
`RADIANT_LOG_LEVEL_INF=y`, `PAIRING_PROX_BIN=0`.

| Image | `TEST_BR_CLEAR_FAULT` | SHA-256 of zephyr.hex |
|---|---|---|
| `build/b0` | 0 (fault code not compiled) | `2be20ddc...2fce9e7a3d` |
| `build/b1` | 1: removal clear skipped and reported failed | `ffc2b164...6a76a14fbc` |
| `build/b2` | 2: removal clear and every boot clear skipped | `deeae248...5cf127f60f3c` |

RAM 99.20 %, FLASH 55.16 % for all three. The first flash used
`scripts\flash_sim_jlink.ps1 -Serial 1057737173 -Erase`. Every later flash and
reset left out `-Erase`, so the settings store carried through.

**Rig.** Bluefin OTBR (`RadiANT-Test`, channel 25, nRF5340 DK RCP), nRF52840
Dongle as the BLE HCI, `home-assistant-chip-core` controller
(`~/radiant-ble-hci/l15_commission.py` through `br1209.sh`, logs
`br1209-*.log`). Nodes 0x59, 0x5A, 0x5B, 0x5C, a fresh id per commissioning
(stale SRP trap). Console: L15 VCOM COM11 at 115200.

**Sensors.** HR #41209 from `tools/ant_sim.py` on the Pro Micro
(`EE6986854FD72803`), and the ambient trainer #52233 (power). Both bound on the
first Discovery-on and stayed pinned all sitting: 7 bridged endpoints (3-9).

## Results

| Step | Seen | Result |
|---|---|---|
| Erase, flash b0, commission 0x59 | Boot: `No Matter fabric at boot: bridge store already empty`. Commissioned in 11.8 s. Discovery on: #52233 and #41209 bound, endpoints 3-9. | — |
| Reset (b0 reflashed, no erase) | Endpoints 3-9 with the same UniqueIDs (`50787bb65ed82884 00/01`, `6abcfd7368083deb 00/01/02/03/05`) and labels. | **PASS** |
| Remove fabric (b0) | `Last Matter fabric removed: bridge store cleared, no bridge store writes until reboot; ANT+ pairings kept`. The board rebooted: `bridge store already empty`, `no bridged devices in storage`. | **PASS** |
| Fault 1 (b1, node 0x5A) | Commissioning restored endpoints 3-9 from the kept ANT+ pairings. Remove: `BENCH: br/ clear at last-fabric removal skipped (TEST_BR_CLEAR_FAULT=1)`, `Bridge store refusal recorded (br_refuse)`, `Last Matter fabric removed: bridge store NOT cleared (clear failed)`. Reboot: `Bridge store refusal lifted (br_refuse deleted) after a verified clear`, `No Matter fabric at boot: bridge store cleared`, `no bridged devices in storage`. | **PASS** |
| Fault 2 removal (b1 commissioned as 0x5B, then b2 flashed over it) | Remove: `... skipped (TEST_BR_CLEAR_FAULT=2)`, `refusal recorded`, `NOT cleared`. Reboot: `BENCH: br/ clear at boot skipped`, `No Matter fabric at boot: bridge store NOT cleared (clear failed): bridged endpoints off`. | **PASS** (see Finding) |
| Fault 2 commission (0x5C) | Commissioned in 12.5 s. PartsList `[1, 2]`: no bridged endpoint served. | **PASS** |
| Fault 2 reboot with the fabric | `Bridge store refused earlier: bridge store NOT cleared (clear failed): bridged endpoints off`. PartsList still `[1, 2]`. | **PASS** |
| Refusal lifted (b0 flashed, settings kept) | `Bridge store refusal lifted (br_refuse deleted) after a verified clear`, `Bridge store refused earlier: bridge store cleared`, `no bridged devices in storage`, `Matter server started`. Endpoints 3-9 created fresh in a new order (HR first): no old record restored. | **PASS** |
| Power cut within 1 s of removal | First try: the owner's remove command never reached Bluefin (single quotes in a Windows shell), so the USB pull happened with no removal and tested nothing. 0x5C was still commissioned afterwards. Owner skipped the retry. | **Not run** |

## Finding

In the refused state (fault 2), `BridgeStorageManager::Init()` returning false
makes `BridgeManager::Init()` return `CHIP_ERROR_INTERNAL` before
`Nrf::Matter::BindingHandler::Init()`. The error rides out of
`PostServerInit`, so `Nrf::Matter::StartServer()` reports
`CHIP server initialization failed [Error: 172]` and `MatterAppThreadFn`
returns without `Matter server started` and without draining the application
task queue. The CHIP thread still runs, so the node commissions and serves
endpoints 0-2. The documented outcome ("no bridged endpoint is served") holds,
but the binding handler is not initialised and the app queue is left undrained
while the refusal stands. The logs read as a whole-server failure, which it is
not. Logged in TODO.md.

## After the sitting

The L15 is left on b0, commissioned as node 0x5C, with endpoints 3-9 (HR
#41209, trainer #52233) and the ANT+ pairings kept.
