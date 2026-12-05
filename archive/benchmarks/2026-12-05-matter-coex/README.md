# Matter/ANT+ coexistence, short A/B/A on the L15 (2026-12-05)

TODO.md "Matter/ANT+ coexistence with an attached Thread peer" (pre-release
hardening stream D3). The same rig and the same fixed transmitter ran four legs
on the nRF54L15 DK: ANT-only, Matter attached with a live subscription, Matter
attached and idle, then ANT-only again. **Short version** (owner, 2026-12-05):
two 150 s loss windows per leg and no extended soaks. Commissioning was not
measured.

**Result.** With Matter attached and idle, ANT+ reception on the L15 was the
same as the ANT-only image. With a live subscription, the scheduler denied the
ANT channel about 18 more radio slots per leg (20 against 0-2). Loss rose by
about 0.45 pp, roughly one extra missed message every 90 s. That loss rise is
within noise on its own (z = 1.4), but the denial counter and both windows
agree on it. Jitter, RSSI and the longest gap did not change. No reboots, no
unaccounted loss. **No blocker for the release; the subscription cost is small
and bounded.**

## Rig

`tools/compare_rigs/2026-12-05-coex.toml`, round T, loss phase only. Run with
`ant_compare.py --phases loss` through a leg wrapper that also read
`tools/ant_health.py --port COM10 --json` before and after each leg.

- Transmitter: Feather nRF52840 (`755972D7183A6183`), `ant_sim.py` power
  master #55100, 4 Hz.
- Reference: Garmin USB-m (`usb:006`). Control: Pro Micro nRF52840
  (`EE6986854FD72803`, unchanged image). DUT: L15 DK, binary wire on COM10, log on
  COM11. Every board on PC USB, nothing moved between legs. **The Feather sat
  closer to the Garmin than to the L15** (owner, after the run; distances not
  measured). The L15's steady gap to the Garmin in every leg, the ANT-only ones
  included, may be that distance rather than the board. The L15 still received
  at about -46 dBm. The leg-to-leg comparison is unaffected.
- Ambient trainer #52233 and HR strap #8265 switched **off** for all four legs.
- Nothing bound on the L15 in any leg. Before gate1, two 3 s presses on the
  Matter image evicted the bench sims #31003 and #31001 and their endpoints.
  The long press also restarts the pairing window, so Discovery was switched off
  from the controller afterwards. It read off again before the Matter legs.

| Leg | Image | Thread / Matter state |
|---|---|---|
| gate1, gate2 | `C:\wt_prI\build\cx_gate` (c6791c76, `gate.conf;health.conf`), SHA-256 `77161D63...40308E32` | none: ANT only, same MPSL gate |
| sub | `C:\wt_rs\build\rs_bm` (8cf0e1bb, bench Matter + `health.conf`), SHA-256 `CE983242...ADDF3793` | attached to `RadiANT-Test`, node 0x58; `l15_commission.py subscribe --seconds 600` live for the whole leg (7 attributes, report interval 0-10 s: about 40 keep-alive reports in the log) |
| idle | rs_bm, same boot as sub | attached, subscription stopped |

The Matter legs ran in coin-flipped order (`order.txt`: sub before idle).
Flashes used `scripts\flash_sim_jlink.ps1 -Serial 1057737173` without
`-Erase`. `cx_gate` has no settings subsystem, so it never touched the Matter
store at 0x174000. rs_bm came back commissioned, with PartsList `[2]`, after
gate1. Both images run `RADIANT_LOG_LEVEL=3`.

Times (CST): gate1 13:49-13:55, sub 13:56-14:02, idle 14:02-14:08, gate2
14:08-14:14.

## Results

Missed / sent over both windows (exact message counts, 1 message = 0.08 %):

| Leg | Garmin | Pro Micro | L15 | L15 - Garmin | L15 `sched_denied` over the leg |
|---|---|---|---|---|---|
| gate1 | 5/1201 (0.42 %) | 1/1201 | 8/1198 (0.67 %) | +0.25 pp | 2 |
| sub | 4/1204 (0.33 %) | 1/1204 | **14/1198 (1.17 %)** | **+0.84 pp** | **20** |
| idle | 1/1202 (0.08 %) | 1/1202 | 7/1197 (0.58 %) | +0.50 pp | 0 |
| gate2 | 2/1204 (0.17 %) | 2/1204 | 9/1200 (0.75 %) | +0.58 pp | 1 |

Per window, L15 - Garmin: gate1 +0.50/+0.00, sub +0.84/+0.83, idle
+0.00/+1.00, gate2 +0.67/+0.50.

- **Gate legs agree.** L15 17/2398 (0.71 %) over gate1 and gate2. The A/B/A
  bracket held: gate1 and gate2 differ by one message.
- **Idle Matter = gate.** 7/1197, and the scheduler denied nothing in the
  whole leg: an attached MTD with no traffic takes no radio time from ANT.
- **Subscription: small, real cost.** 14/1198 against the gates' 17/2398 is
  +0.46 pp (two-proportion z = 1.4, p = 0.16: not significant on loss alone).
  The mechanism is visible in the counters, though: 20 denials against 0-2 in
  the other legs. A denied slot reaches the host as RX_FAIL
  (`api_done_to_status()`, `radiant_ant.c`), so these denials are some of the
  sub leg's lost messages. Both sub windows sat at the same gap (+0.84/+0.83).
- **Loss accounting.** Every missing L15 message in every window was reported by
  the radio as RX_FAIL (`unaccounted` 0, `collisions` 0), no receiver
  reboots, `rx_backpressure`, `event_overflows`, `sched_missed` and
  `sched_failed` all 0.
- **Jitter flat.** L15 radio-timestamp off-grid 0.014-0.017 ms and host
  off-grid 2.4-2.9 ms in every window. Longest gap 0.50 s (never two
  consecutive misses). RSSI -45.4 to -46.4 dBm throughout.
- The ANT-only vs Matter verdicts against the Garmin all read "Inconclusive"
  (the interval straddles the tool's 0.5 pp margin), in the gate legs too.
  Only the comparison between legs carries weight
  (`bench-gates-at-current-room`), the more so as the Feather was nearer the
  Garmin.

## Limits of the short run

- 1 message = 0.08 %; the leg-to-leg differences are a handful of messages.
  A longer soak would tighten the subscription figure, not change the sign.
- One tracked channel at 4 Hz. More tracked channels, or a 0.5 s HR period,
  would see the same denial rate spread over more slots.
- The subscription was light (Discovery OnOff, reachability and keep-alives,
  nothing changing). A subscription carrying changing measurements, and
  commissioning, were not measured.
- Low ambient loss today (Garmin 0.08-0.42 %): the room was quieter than the
  5-8 % floor in `ant-bench-loss-floor`.

Raw files in each leg directory (`summary.md` committed; `*.json` and `*.log`
are gitignored and kept locally): per-window `ant_verify` JSON for all three
receivers, L15 console, health before/after, `rig.toml` copy.
