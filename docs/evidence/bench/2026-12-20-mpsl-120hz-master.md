# A 120 Hz master on the MPSL gate, 2026-12-20

Checked by: nothing re-runs this record. It answers bench B0's two MPSL
shortfalls ([runbook](2026-12-19-ecomp-runbook.md#b0-core-mpsl-bursts-and-the-120-hz-master-decides-the-image-set)):
the gear changer's 120 Hz master lost 13-16 % of its frames on the MPSL gate
against about 2 % direct, and the inbound 3-packet burst arm delivered 91 of 100.
Raw data and the scripts: `archive/benchmarks/2026-12-20-mpsl-120hz/`
(`summary.csv`; the per-run JSON and console logs stay local, as for every dated
folder).

**Answer.** The lost frames were never sent: MPSL refused their timeslots
(BLOCKED), because the BLE advertiser's events were already in MPSL's timeline
and a master's request was 6 ms long. `CONFIG_RADIANT_GATE_MPSL_TX_GROW`
(commit on `wip/ec-7m`) asks for the frame alone and grows into the reply window
at the grant's start: 89.8 % of the direct control's frames before, **93.9 %**
after, in the same sitting. The rest is still the advertiser: at a 1 s
advertising interval the MPSL image delivered 99.5 % of direct. The burst arm
showed no MPSL-specific loss.

## Rig

nRF54L15 DK (J-Link 1057737173), `apps/equipment` gear changer (kind 7, device
20431, `shifting_rear`), standby grid awake: period 273, 120 Hz. BLE advertising
(connectable, 100-150 ms, scan response), no connection. Garmin ANT USB-m `006`
counting with `tools/ant_scan_rate.py --track 20431:0x67:273`, 60 s windows. The
device's `eq status` before and after each window gives the slots it sent
(`EVENT_TX`, so a slot that never went out is not counted). Images:

| Arm | Image |
|---|---|
| direct | B0's `direct\ec_bench_direct_l15_shifting_rear.hex` (d2793274) |
| MPSL before | B0's `mpsl\ec_bench_mpsl_l15_shifting_rear.hex` (d2793274) |
| MPSL after | the same row built from `wip/ec-7m` (TX_GROW implied) |
| MPSL after, 1 s adv | as above, `eq_ble.c` advertising at `BT_GAP_ADV_SLOW_INT_MIN/MAX` (experiment only, not committed) |

## Where the frames went

A diagnostic build (`CONFIG_RADIANT_GATE_MPSL_STATS_LOG=y`, which now also logs
`D2HI`, `D2SL` and `D2XT`) over the same window as the Garmin:

| | MPSL before | MPSL after |
|---|---|---|
| transmits armed by the scheduler | 4802 | 4802 |
| refused too near / owed / missed / deadline | 0 / 0 / 0 / 0 | 0 / 0 / 0 / 0 |
| placed with MPSL | 4802 | 4802 |
| **MPSL BLOCKED** | **514 (10.7 %)** | **295 (6.1 %)** |
| grant start error | -26..+32 us | -26..+32 us |
| reply-window extension refused | - | 222 (4.6 %) |
| Garmin loss, same window | 11.4 % | 6.4 % |

So nothing was late and nothing went missing on air beyond the room's floor:
the device's slot rate (107 a second against 120) and the Garmin's loss both
equal the BLOCKED share.

Why so many: SoftDevice Controller advertising and a HIGH timeslot share the third
scheduling priority, and the advertiser's events are booked an interval ahead, so
any request overlapping one is refused. A listening master's transmit carried the
follow-on reserve for its reply window (2.19 ms after the frame) and its answer to a
reply: about 6 ms of request in an 8.3 ms period, for a frame under 0.5 ms. One
advertising event refused about 1.3 slots.

## The change

`CONFIG_RADIANT_GATE_MPSL_TX_GROW` (default n; implied by
`EQUIPMENT_MPSL_FAST_MASTER`, so the gear changer, dropper and suspension `dual.conf`
builds have it): a transmit with a follow-on is requested for head, frame, tail and
end margin only (about 1.5 ms), and the follow-on is asked for as an extension the
moment the grant starts, through `CONFIG_RADIANT_GATE_MPSL_EXTEND`'s machinery. A
refused extension costs that slot's reply window; the frame still goes out.

## A/B, same sitting

Alternating order, random 6-10 s settle after each flash.

| Round | direct | MPSL before | MPSL after |
|---|---|---|---|
| 1 | 4503 | 4033 | 4235 |
| 2 | 4499 | 4057 | 4211 |
| 3 | 4521 | 4050 | 4248 |
| **mean, % of direct** | 4508 | 4047, **89.8 %** | 4231, **93.9 %** |
| device slots/s | 120.0 | 107.1 | 112.6 |

A later sitting, noisier room (direct loss 3.4-3.8 %):

| Round | direct | MPSL after | MPSL after, 1 s adv |
|---|---|---|---|
| 1 | 4389 | 4094 | 4353 |
| 2 | 4398 | 4151 | 4393 |
| **% of direct** | | **93.9 %** | **99.5 %** |
| device slots/s | 120.0 | 112.6 | 119.3 |

B0's own MPSL arm read 86 % of its direct control, in a noisier window than
either sitting here.

**Not measured: the phone-connected arm** (B0: 12.9 % loss). It needs a phone
connected and subscribed by hand. A connection's events are booked like the
advertiser's, so the same change should help there; B0's arm should be re-run.

**The reply window.** Before, a refused slot lost frame and reply window together
(10.7 %); after, 6.1 % of slots lose both and 4.6 % lose the reply window only.
The back channel is open in about the same share of slots as before (89.6 %
against 89.3 %), and the forward channel in more.

## The inbound burst arm

B0's `apps/dongle_thread` A/B images (no BLE on either), the Garmin as burst master,
100 bursts of 3, alternating:

| Window | MPSL | direct |
|---|---|---|
| a | 95 | 96 |
| b | 78 | 86 |
| c (MPSL with gate counters) | 88 | 80 |
| d | 79 | 74 |
| e | 93 | 93 |
| alone, MPSL with gate counters | 100 | - |
| **sum of paired windows** | **433** | **429** |

The room was loud this afternoon: the direct control itself fell to 74. On the MPSL
arm's gate counters every run had zero BLOCKED, zero denied and zero refused
extensions (about 500 extensions asked and granted per 100 bursts). The only
MPSL-specific loss seen was `sent_after_grant` (a grant ending before its window
closed), 1 to 4 per run. **No MPSL-specific failure mechanism was found**; B0's 91
reads as the room. The pass limit (>= 95 and >= direct - 5) cannot be judged in a
room where the direct control scores 74-96; it needs a quieter window.

## Size

The gear changer's `dual.conf` image on the nRF54L15 DK, TX_GROW off against on
(same tree): flash 349964 to 349852 B (-112), RAM 108552 to 108576 B (+24).
Builds without `CONFIG_RADIANT_GATE_MPSL_TX_GROW` compile the same code as before.

## Open for the owner

- **Advertising interval.** At 1 s the MPSL master reached 99.5 % of direct; at the
  shipped 100-150 ms, 93.9 %. A fast-then-slow advertiser (fast for some seconds
  after boot, disconnect or a pairing window, then about 1 s) would recover most of
  the remainder, at the cost of slower discovery and reconnection while slow.
  Not changed here: it is a product decision.
- **The phone-connected arm** needs hands. Run later the same day with a PC
  central instead: [2026-12-20-mpsl-120hz-connected.md](2026-12-20-mpsl-120hz-connected.md).
