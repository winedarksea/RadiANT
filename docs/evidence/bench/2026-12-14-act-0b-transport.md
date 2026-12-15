# Actuator command transport, Phase 0B, 2026-12-14

Checked by: nothing re-runs this record. It is the Phase 0B bench of the
actuator plan: button-edge-to-execute latency for one command, over each
RadiANT and BLE carriage candidate. The spike is
`archive/spikes/act_latency/` (not product code). Raw per-press samples
(µs) and the bench driver output are in
`archive/benchmarks/2026-12-14-act-0b/<run>/`.

Pass criterion (class A): P95 ≤ 20 ms on at least one candidate, with the
per-message tag verified before execution, while the other radio is busy.

## Rig and method

- Component: Adafruit Feather nRF52840 (COM14), master channel, device type
  0x74, RF 57, `CONFIG_ACT_ROLE_COMPONENT`. BLE central and phone peripheral.
- Remote: Pro Micro nRF52840 (COM12), slave channel or BLE peripheral,
  `CONFIG_ACT_ROLE_REMOTE`.
- Press line: Feather P0.07 → Pro Micro P0.17, common ground. The component
  drives the edge at a random gap of 150–450 ms (anti phase-lock), timestamps
  it, and timestamps execution once the frame's AES-CMAC tag (spike key, over
  `[dev_type, dev_num, op, payload]`) checks. Latency = execute − edge on the
  component's 32768 Hz clock, so no cross-board clock is involved. Timeout
  2 s counts as lost.
- NCS v3.4.3, RadiANT nRF backend. "MPSL" = `RADIANT_BACKEND_NRF_GATE_MPSL`
  (needed whenever BLE runs). "Lead" = `CONFIG_RADIANT_GATE_MPSL_PLACE_LEAD_US`
  (default 24000; 6000 with `PLACE_MIN_US` 4500 is a spike setting).
- BLE: 7.5 ms interval. The remote asks for peripheral latency 29 (sleep
  between commands); the component uses latency 0.
- The room's ANT loss floor (5–8 %, see bench-gates memory) applies; no
  quiet room.

## Results

| Run | Link | Gate (comp / remote) | Other radio | n | Lost | P50 ms | P95 ms | P99 ms | Max ms |
|---|---|---|---|---|---|---|---|---|---|
| lead6 | ack 64 Hz | MPSL 6000 / MPSL 6000 | idle | 200 | 0 | 10.1 | **18.1** | 20.2 | 147.8 |
| lead6_phone | ack 64 Hz | MPSL 6000 / MPSL 6000 | phone link on comp, 7.5 ms, lat 0, write/20 ms | 200 | 0 | 11.0 | 23.1 | 34.1 | 48.3 |
| full | ack 64 Hz | MPSL 24000 / MPSL 6000 | idle | 200 | 0 | 19.7 | 33.6 | 49.5 | 59.8 |
| smoke2 | ack 64 Hz | direct / MPSL 24000 | idle | 100 | 0 | 20 | 33 | — | — |
| smoke2 | ack 64 Hz | direct / MPSL 12000 | idle | 200 | 0 | 11.8 | 38.8 | 44.7 | — |
| smoke2 | ack 64 Hz | direct / MPSL 6000 | idle | 200 | 0 | 11.2 | 20.3 | 31.3 | 36.7 |
| direct | ack 64 Hz | direct / direct | none (no BLE) | 200 | 0 | 10.2 | 19.8 | 29.1 | 44.4 |
| full | ack 8 Hz | MPSL 24000 / MPSL 6000 | idle | 200 | 0 | 65.6 | 116.6 | 127.2 | 215.5 |
| full | cold search | MPSL 24000 / MPSL 6000 | idle | 100 | 0 | 55.3 | 70.0 | 83.4 | 88.7 |
| direct | burst2 64 Hz | direct / direct | none | 100 | 0 | 14.3 | 20.6 | 21.2 | 21.9 |
| direct | burst3 64 Hz | direct / direct | none | 100 | 0 | 17.9 | 32.6 | 35.7 | 39.9 |
| full | burst2 / burst3 | MPSL / MPSL | idle | 40+40 | **all** | — | — | — | — |
| full | B1 connection notify | MPSL 24000 / MPSL 6000 | RadiANT master on comp only | 200 | 0 | 6.8 | **16.1** | 17.2 | 24.1 |
| busy | B1 connection notify | MPSL 6000 / MPSL 6000 | RadiANT 64 Hz on **both** (remote slave tracking) | 200 | 0 | 9.5 | **17.2** | 26.6 | 32.3 |
| full | B3 advertising burst | MPSL 24000 / MPSL 6000 | RadiANT master on comp | 200 | 0 (523 dup) | 10.0 | 42.4 | 68.9 | 85.4 |
| busy | B3 advertising burst | MPSL 6000 / MPSL 6000 | RadiANT 64 Hz on both | 200 | 0 (509 dup) | 11.7 | 60.0 | 84.0 | 121.3 |

No run had a bad tag; every executed command passed the CMAC check first.

### Report direction (R1, no gate)

Component → remote report, timed from the component's report-counter change
to the remote's 1 ms line pulse.

| Link | n | Lost | Late | P50 ms | P95 ms | P99 ms |
|---|---|---|---|---|---|---|
| RadiANT master broadcast, 64 Hz | 200 | 0 | 7 | 46.4 | 58.3 | 60.4 |
| BLE write-without-response, remote latency 29 (smoke, n=60) | 60 | 0 | 0 | 107.2 | 216.3 | 310.3 |

R1 over BLE is slow because peripheral latency 29 lets the remote skip up to
29 connection events (225 ms). A remote that needs fast reports must drop
latency while waiting for one.

### Phone path (PC stand-in)

`act_phone.py` (bleak on Windows) against the component's "act0b-c"
advertiser: write-with-response, then notify back, every 20 ms, for 240 s,
at 7.5 ms interval and latency 0. 4180 round trips, 0 lost, RTT P50 29.2 ms,
P95 46.9 ms, P99 55.8 ms, max 80.6 ms. This is a round trip through the
Windows BLE stack, an upper bound and not class A evidence for a phone. An
earlier 15 s run at the remote-style latency 29 gave P50 137 ms.

## Verdict

- **Class A is met by B1** (BLE connection, remote notifies, 7.5 ms
  interval, latency 29): P95 17.2 ms with RadiANT running at 64 Hz on both
  boards, 200/200, tag checked. P99 is 26.6 ms.
- **RadiANT acknowledged data meets it only when BLE is idle**: P95 18.1 ms
  at lead 6000 on both sides. With a 7.5 ms phone connection on the
  component it is 23.1 ms, a narrow miss. At the default lead (24000) it is
  33.6 ms even when idle, so the lead setting decides the result.
- RadiANT bursts do not run under the MPSL gate (every burst fails with
  0x20; known gap: MPSL bursts need a grant extension). Direct, burst2 is
  P95 20.6 ms and burst3 32.6 ms, no better than a single acked frame.
- 8 Hz channels (P95 117 ms) and cold search (P95 70 ms) are far outside
  class A. Class A over RadiANT needs a 64 Hz (or similar) open channel.
- B3 advertising delivers (0 lost) but its tail (P95 42–60 ms) misses class
  A, and it duplicates heavily (the counter dedups).

## Not run

- Several-pairs run: only one wired pair on the bench. The L15 has a remote
  image (`build/a0_rem_l`, press pin 4) but no press wire. The nRF5340 DK is
  on Bluefin.
- Cross-radio on the remote side for RadiANT ack (remote BLE connected
  during an ack arm): the spike tears down BLE on `act link ack`.
- A real phone; the PC is the stand-in.

## Images

Built in the `C:\wt_act0b` worktree (branch `wip/act-0b`):

| Build | Board | Conf | Lead |
|---|---|---|---|
| `b_comp6` (sysbuild) | Feather | component + ble | 6000 |
| `b_comp` | Feather | component + ble | 24000 |
| `b_rem6` | Pro Micro | remote + ble + remote_ble (latency 29), `act busy` | 6000 |
| `a0_comp_dir`, `a0_rem_dir` | Feather, Pro Micro | no BLE, direct gate | — |

Every Pro Micro image has `act uf2` (USB reboot to bootloader).
