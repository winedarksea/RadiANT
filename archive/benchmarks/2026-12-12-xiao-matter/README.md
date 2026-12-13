# XIAO nRF54LM20A Matter release image: bench items 1–7 (2026-12-12)

This sitting is the bench gate for the XIAO plan (glittery-mitten, Phase 2). It
ran the Matter release row (`build_all.ps1 -Only matter_xiao`) on the Seeed XIAO
nRF54LM20A against the Bluefin rig (OTBR on channel 25, chip-core controller,
`~/radiant-ble-hci/br1209.sh`).
Every image was signed with the **local dev key**, so none of them may be
published.

| # | Item | Result |
|---|---|---|
| 1 | Boot: banner, factory data, BLE advertising, LED | **PASS**, with one caveat: MCUboot prints no banner because its console is off |
| 2 | Commission over BLE + Thread, bind HR + power, read | **PASS** |
| 3 | Reboot and power-cycle persistence | **PASS** |
| 4 | Factory reset by long press, recommission | **PASS** on the second try (see below) |
| 5 | OTA, then interrupted OTA | **PASS** for 1.3.0 → 1.3.1 (7 min, endpoints kept); interrupted leg skipped by owner |
| 6 | Coexistence short run | **PASS**: every leg Equal to the reference |
| 7 | Overnight soak | **PASS**: 16 h, no restart, endpoints 10–16 Reachable after (`soak/summary.md`) |

## Rig

- **DUT:** XIAO nRF54LM20A, SAMD11 probe `36356CFE`, console on COM13 (115200,
  DTR). It is flashed with `scripts/flash_xiao.py` without `--erase`, so the
  Matter store at 0x1f1000 survives every reflash.
- **Images:**
  - Items 1–3 ran on `build/mx_hand_merged.hex`: no RGB, version 0, an earlier
    build of e9984d0b.
  - From item 3's power cycle on, the release RGB row ran: `build/matter_xiao`
    at e9984d0b, 1.3.0. It is kept as
    `build/ota_v1/radiant_matter_xiao_nrf54lm20a.hex`, SHA-256 `013ddceb...f88a57c`.
- **Sensors:**
  - HR #4712: `ant_sim.py --profile heart-rate --bpm 130` on the Garmin USB-m
    (`usb:006`).
  - Power #4711: `ant_sim.py --profile power --watts 200 --cadence 85` on the
    Feather (`755972D7183A6183`).
  - The Pro Micro was not on the bench.

## 1–3. Boot, commission, persistence

- **Boot (`console/boot1.log`):**
  - The test DAC warning appears (ADR 0027) and factory data is read
    (passcode 20202021, discriminator 3840).
  - The log shows "ANT bridge ready (16 endpoints max)" and CHIPoBLE
    advertising.
  - The DNS-SD errors before Thread attaches are expected.
  - MCUboot has its console off, so it prints no banner. The app's
    `Booting ...` line follows it directly.
- **LED:** the owner saw the slow blue pulse while uncommissioned
  (after item 4's reset), colours rotating with sensor activity, and a white
  blink while the Discovery window was open.
- **Commissioning (`console/commission_0x5D.log`):**
  - Node 0x5D, 12.5 s.
  - With Discovery on, HR #4712 and power #4711 bound on endpoints 3–9, and
    their Occupancy values read correctly.
- **Persistence:** after a reset, after reflashing the RGB row over the store,
  and after an owner unplug/replug, the same endpoints 3–9 came back with the
  same UniqueIDs.

## 4. Factory reset

**First try (11:07):** the owner reported "blinking white still". Afterwards
node 0x5D still had its fabric, but PartsList was `[2]`: every bridged endpoint
was gone and the board had rebooted.

**Second try (`console/longpress_retry.log`):** this time the console was
captured. The log shows the cause of the first try: holds released at 7–25 s
cancel the reset ("sw0 released: factory reset cancelled"). Each one still
passes the 3 s mark, and a long press evicts the newest sensor. So short holds
look exactly like "bindings gone, fabric kept".

A full 30 s hold then logged:
- `sw0 held 30 s: FACTORY RESET`
- `settings partition (49152 B at 0x1f1000) erased`
- a reboot
- `No Matter fabric at boot`

The owner saw the blue pulse again, and the board was recommissioned as node
**0x5E** in 21.8 s. **Not a defect.** It is a usability point: the LED gives no
countdown, so the hold looks finished long before 30 s.

## 5. OTA: 1.3.0 → 1.3.1 PASS; interrupted OTA skipped (owner, 12-13)

- **Image:** `build/ota_v3/radiant_matter_xiao_nrf54lm20a.ota`, built from
  e38f22b4 (20 s factory-reset hold) with the app VERSION set to 1.3.1 for
  the build only. Header and MCUboot version `1.3.1+0`, SHA-256
  `597e3036...8d979959`. Signed with the dev key: bench only. (`build/ota_v2`,
  built before the 20 s change, is superseded.)
- **Provider:** `chip-ota-provider-app` built from the NCS copy of
  connectedhomeip in the `chip-ota` podman container on Bluefin, with zap-cli
  v2025.10.23-nightly (owner-approved download, 12-12). Run with
  `-f xiao_v1.3.1.ota --passcode 20202022 --discriminator 3841`.
- **Run, 2026-12-13** (`xiao_ota.py`, node 0x5E, provider node 0x7001):

| Time | SoftwareVersion | UpdateState |
|---|---|---|
| 08:07:10 | — | provider commissioned in 0.4 s, ACL write Success |
| 08:07:18 | 1.3.0+0 | Idle → AnnounceOTAProvider sent → Querying |
| 08:07:28 | 1.3.0+0 | Downloading (BDX, 1 KB blocks) |
| 08:14:22 | — | read timeout: rebooting into the new image |
| 08:14:33 | 1.3.1+0 (16974080) | Idle |

- About 7 minutes for 910 KB over Thread. The provider logged ApplyUpdateRequest
  and then NotifyUpdateApplied for version 16974080.
- After the update `br1209.sh read 0x5E` gave PartsList `[1, 2, 10..16]`, all
  Reachable: fabric, bindings and endpoint IDs survived.
- The interrupted-OTA leg and an on-board check of the 20 s hold were skipped
  by owner decision.

## 6. Coexistence (`coex/`)

Same method as `../2026-12-05-matter-coex`:
- **Rig:** `tools/compare_rigs/2026-12-12-xiao-coex.toml`, two 150 s loss
  windows per leg.
- **Transmitter and reference:** the Feather transmitted power master #55100,
  and the Garmin was the reference.
- **No second radiant control:** the Pro Micro was absent.
- **ANT wire:** in every leg the XIAO's wire ran on COM13 at 57600
  (`bench_xiao_wire.*`).
- **Nothing bound:** the two sims were evicted by two 4 s presses before the
  run, and Discovery was off.
- **Order:** the Matter legs ran in coin-flipped order (`coex/order.txt`: idle
  before sub).

| Leg | Image | XIAO loss | Garmin loss | Verdict | `sched_denied` before → after |
|---|---|---|---|---|---|
| gate1 | `build/cx_gate_xiao` (gate, health, rgb_pwm, wire), SHA-256 `CF661E06...C6A46ADA` | 0.00 % [0.00, 0.32] | 0.42 % | Equal | 0 → 3 |
| idle | `build/cx_matter_xiao_rtt` (release row + health + wire + RTT log), node 0x5E attached | 0.08 % [0.01, 0.47] | 0.50 % | Equal | 0 → 20 |
| sub | same boot, `br1209.sh subscribe 0x5E --seconds 480` running | 0.17 % [0.05, 0.61] | 0.42 % | Equal | 20 → 20 |
| gate2 | cx_gate_xiao again | 0.00 % [0.00, 0.32] | 0.50 % | Equal | 0 → 0 |

The loss figures are wall-clock with a 95 % Wilson CI (see each leg's
`summary.md`). The XIAO sat at or below the Garmin in every leg. Thread
attached, idle or subscribed, cost nothing measurable.

The idle leg's 20 denials fell somewhere in that leg, which began one minute
after boot, while Thread had just attached. The sub leg added none.

The subscription was light: 5 report messages and 4 liveness refreshes in
480 s. Times (CST): gate1 12:38–12:44, idle 13:27–13:33, sub 13:34–13:40,
gate2 13:41–13:47.

Two things went wrong along the way:

- **`coex/gate1_baud_bug/`: a tool fault, now fixed.** `ant_compare.py`
  opened every port receiver at 115200, whatever the rig said. Fixed in
  34a4da14 with a test; gate1 was rerun.
- **Open finding: the Matter wire image without a log backend did not come
  up.**
  - The image was `build/cx_matter_xiao`: the release row + health +
    `bench_xiao_wire.conf`. That config turns off the UART console and leaves no
    log backend at all.
  - Neither the wire nor CASE answered.
  - PC samples showed early boot code: `sys_clock_driver_init`,
    `arch_bss_zero`, and MCUboot.
  - The same image with an RTT log backend added (`build/rtt_log.conf`) booted
    once and ran normally (`console/cx_rtt.log`). That variant ran the idle
    and sub legs.
  - It is bench-only, since release images keep the UART console. But it is
    unexplained, and it is noted in TODO.

## 7. Soak (`soak/`)

**Started 13:49 CST** on the v1.3.0 release image:
- Both sims ran 57 600 s (16 h), started detached (`soak/pids.txt`).
- Discovery was turned on again.
- Seven bridged endpoints were bound: 10–16. The new IDs came from the eviction
  before item 6.
- The console is logged to `soak/console.log` for 16 h.

To read the soak:
- `grep -c "Booting" soak/console.log`: expect 0, because the logger started
  after boot.
- Check that the uptime stamps never restart.
- Run `br1209.sh read 0x5E`: expect PartsList `[1, 2, 10..16]`, all Reachable.

**Result, read 2026-12-13 07:56: PASS.** No boot banner, fault or assert in
16 h. Both sims passed. `br1209.sh read 0x5E` afterwards gave PartsList
`[1, 2, 10..16]`, all Reachable. The 465 liveness dropouts were spread evenly
over the night (103 / 122 / 119 / 121 per quarter), so the rate did not grow.
Details in `soak/summary.md`.
