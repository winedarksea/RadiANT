# Provenance milestone 1 bench, sitting 1, 2026-12-01

Phase C, the straightforward items: bench item 2 with a short race (4b),
item 7 (MITM), apps/smart_trainer serving (4b) and a short version of the
no-verifier A/B (4c). Out of scope for this sitting and left for the owner:
4a (spike runs), 4b-BLE (no phones, no nRF52840 DK), 4d (two honest ridden
hours), item 6 (Zwift compatibility ride) and 4e (settling the provisional
values).

## Setup

- **Images**, built from master 87557218 (worktree `C:\wt_pvb1`) for
  nrf54l15dk/nrf54l15/cpuapp, nrf backend, `--no-sysbuild`, into the main
  tree's `build\` (local, not committed):

  | Build dir | Image | FLASH | RAM | zephyr.hex sha256 |
  |---|---|---|---|---|
  | `cu_pvb_trainer` | apps/trainer default (FE-C + 0x0B, provenance on, serves on 0x0B, #4244) | 192,788 B | 65,800 B | 07885b70… |
  | `cu_pvb_st` | apps/smart_trainer default (FE-C preset, provenance default-on) | 195,168 B | 66,040 B | a6c18c8d… |
  | `cu_pvb_st_np` | the same + `no_provenance.conf` | 123,996 B | 52,928 B | e94bc1c8… |

  Provenance costs smart_trainer 71,172 B of flash and 13,112 B of RAM on
  the nRF54L15 (PSA, the core, the shell it brings).
  Trap: with `--no-sysbuild` the per-image `-Dsmart_trainer_EXTRA_CONF_FILE=`
  form is silently ignored (the first `cu_pvb_st_np` came out identical to
  the default image, provenance on); use `-DEXTRA_CONF_FILE=`. The
  `.config` read-back caught it.
- **Device under test:** nRF54L15 DK (J-Link 1057737173), shell COM3. Its
  apps/scale contents were read back first
  (`build\pvb1\l15_scale_readback_20261201.bin`, guarded script).
  apps/trainer: flashed with `-Erase`, demo certificate from
  `tools/ant_provenance_provision.py issue --equipment 1 --profiles 0x03`
  (key 02575097…, serial 4244). apps/smart_trainer: flashed with `-Erase`,
  identity derived on first boot as device **#40432**, demo certificate
  likewise (key 02423a58…).
- **Relay stick:** Garmin USB-m `006`.
- **Harness:** `tools/ant_race_bench.py` (new): the reference relay
  (`UsbLink`), the reference scorer and the reference race server in one
  process, demo trust with the published demo batch, accept-negative
  (`RacePolicy.accept_standing_vouch`), default policy (T = 16 s, R161
  densification to 4 s at the lines). `--shell COM3` drives apps/trainer's
  rider power: pen 180 W, race 230/300 W alternating minutes, a 20 s 550 W
  effort at minute 4. `--record` writes the stick stream in the
  `tools/ant_provenance_mitm.py` format plus a sidecar; `--replay` feeds it
  back through the same server offline (seeded server randomness, recorded
  tick times, PYTHONHASHSEED=0).
- **Room:** this room's usual 5–8 % unstable loss floor; the relay heard
  about 3.6–3.9 pages/s of the 4.0 sent.

The bench devices sign every statement negative: the settings record says
`reported_kind = 2` (simulated source), which the reference settings policy
does not permit, so every window and interval reads **"settings not
vouched"**, the settings reasons are "energy agrees, settings ineligible"
(+ "excluded time" once the unvouched span passes the threshold), and the
chain reasons are the demo chain's ("development-signature", "no-policy").
That is the expected negative/simulated label set; anything else would be a
finding. The ready-for-verified-start flag stays false for the same reason
(`_ready` requires settings in policy).

## Item 2 + a short race on apps/trainer (0x0B serving)

Probe, certificate fetch, session opened in the pen, gun at 150 s, 540 s of
race, finish at 690 s with the close sent at the line, release.

| | Run 1 | Run 2 |
|---|---|---|
| certificate held (from hello) | 33.3 s (first pass 0.8–20.8 s + RESEND repairs) | 22.0 s |
| session opened (open sent at cert) | 76.5 s (43.2 s) | 60.2 s (38.2 s) |
| checkpoints verified | 61 | 56 |
| intervals by length | 30 × 4 s, 28 × 16 s, 1 × 8 s, 1 × 32 s, 1 partial | 24 × 4 s, 25 × 16 s, 2 × 8 s, 12/20/32/48 s once each, 1 partial |
| failed MACs (F used) / R used | 0 / 0 | 0 / 0 |
| RESENDs | 9 | 3 |
| sends acked / failed at the link | 40 / 0 | 34 / 0 |
| close verified after the finish | 34.9 s | 29.4 s |
| finish | bounded by the final page, verified | same |
| release | sent, session "released" | same |
| coverage | 540 of 540 s | 540 of 540 s |
| energy reasons (300 s and 60 s thresholds) | none | none |
| largest honest window excess | 6.0 J (allowances 191 J and up) | 30.3 J |
| eligible @300 s / @60 s | no / no: demo chain + simulated-source settings only | same |
| SPV | no: "not eligible", "a window or straddle not verified" (settings), "settings", "chain" | same |

**PASS against the expected label set** on both runs: every interval
authenticated, no failed MAC, closed and released, energy agrees in every
window, and the only ineligibility reasons are the demo chain and the
simulated-source settings label. The R161 schedule worked on air (the 4 s
intervals sit at the gun and the finish).

Transfer timing on 0x0B: a 21-frame certificate first pass ≈ 20 s; the
26-frame opening statement ≈ 25 s of frames, 38–43 s from request to
verified with the signing and the repairs; the 22-frame close ≈ 22 s of
frames, 29–35 s from the line to verified. Page 0x10 at the relay: 3.38/s
overall, 2.79/s inside transfer spans (the provenance slot is one in four).

Results: `captures/prov-bench-20261201/run{1,2}.json` (local).

## Item 7: MITM at the serial level

Both runs' stick streams were recorded (`--record`), then replayed offline
through the same server: unaltered, and through
`tools/ant_provenance_mitm.py --inflate 10` (2,461 and 2,396 page 0x10
messages scaled; instantaneous and re-accumulated accumulated power).

| | Run 1 | Run 2 |
|---|---|---|
| replay, unaltered: server writes vs recorded | 43 = 43, identical | 38 = 38, identical |
| replay, unaltered: receipt vs live | byte-identical | byte-identical |
| replay, +10 %: energy reasons @300 s | 22 sustained-excess windows incl. the ride window | 19, incl. the ride window |
| +10 %: ride window | verified 145,556 J, scored 160,065 J, excess 14,509 J vs allowance 3,281 J | verified 144,636 J, scored 159,250 J, excess 14,615 J vs 3,305 J |
| +10 %: failed MACs | 0 | 0 |

**PASS**: unaltered = the live verdict exactly; +10 % = sustained excess
over the ride window and every 300 s window, ineligible on energy. The
verified energy stayed the device's (nothing on the serial stream can forge
a checkpoint), so the comparison caught it.

## apps/smart_trainer serving (FE-C carriage)

The boot log after `prov cert` shows **"provenance: serving on FE-C"
before "transmitting: device #40432"**: serving is set up before the FE-C
channel opens. (apps/trainer's log has the same order: "serving on 0x0B" before "transmitting: device #4244".)

A short race through the harness on `0x11:40432:5` (gun 120 s, 240 s race,
no rider shell; the smart_trainer has no `rider` command):

| certificate held | session opened | checkpoints | intervals | F | RESENDs | close verified after finish | energy reasons |
|---|---|---|---|---|---|---|---|
| 28.5 s | 68.5 s (40.0 s) | 40 | 29 × 4 s, 10 × 16 s, 1 partial | 0 | 0 | 37.2 s | none |

**PASS** (same expected labels). The provenance slot on FE-C is the second
page-25 slot of the five-message group (`11 10 10 19 19` idle,
`11 10 10 19 F5/F6` with provenance), so **page 25's rate halves while a
transfer runs** (1.25/s outside transfer spans, 0.77/s inside at the relay,
both net of loss) and each checkpoint takes one page 25; the longest page-25
gap stays one group (1.25 s). Pages 16 and 0x10 are untouched.

## Bench 4c, short version (no verifier, on but idle vs off)

Device #40432 (smart_trainer, provisioned), arm A = `cu_pvb_st` (provenance
on, no verifier, so on but idle), arm B = `cu_pvb_st_np`, flashed without
erase for every leg (identity and certificate records kept), order
A B A B A B A B, 180 s per leg, boot wait 4-5 s randomised, each receiver
reopened after its own random 0-0.5 s delay. Three receivers listened to
the same device in the same window (`tools/ant_prov_ab.py`, new): the Pro
Micro (-41 dBm), the Garmin USB-m `006` (no RSSI or radio timestamp in its
extended data; host clock) and the 5340 DK net core on COM5 (-55 dBm). All
eight flashes verified.

| Leg | Arm | Garmin loss % / RX_FAIL / page 25 per s / max gap s | Pro Micro | 5340 net |
|---|---|---|---|---|
| 0 | A | 2.77 / 20 / 1.494 / 1.25 | 0.14 / 1 / 1.539 / 1.25 | 3.89 / 28 / 1.480 / 1.50 |
| 1 | B | 7.91 / 57 / 1.444 / 1.50 | 0.00 / 0 / 1.544 / 1.25 | 7.50 / 54 / 1.458 / 1.50 |
| 2 | A | 8.04 / 58 / 1.422 / 2.50 | 0.00 / 0 / 1.539 / 1.25 | 6.67 / 48 / 1.441 / 2.25 |
| 3 | B | 9.85 / 71 / 1.411 / 2.25 | 0.00 / 0 / 1.539 / 1.27 | 7.22 / 52 / 1.441 / 2.25 |
| 4 | A | 8.06 / 59 / 1.419 / 2.25 | 0.00 / 0 / 1.539 / 1.26 | 4.58 / 33 / 1.491 / 2.25 |
| 5 | B | 7.77 / 56 / 1.422 / 2.25 | 0.14 / 1 / 1.533 / 1.25 | 4.44 / 32 / 1.491 / 2.25 |
| 6 | A | 3.05 / 22 / 1.483 / 2.25 | 0.00 / 0 / 1.539 / 1.25 | 1.94 / 14 / 1.502 / 1.25 |
| 7 | B | 4.17 / 30 / 1.474 / 2.25 | 0.42 / 3 / 1.528 / 1.25 | 4.03 / 29 / 1.474 / 2.25 |
| mean | A | 5.48 / 1.455 | 0.03 / 1.539 | 4.27 / 1.479 |
| mean | B | 7.42 / 1.438 | 0.14 / 1.536 | 5.80 / 1.466 |

Reading against the 5-8 % unstable floor: the two weaker receivers swing
2-10 % from leg to leg and move together across arms (on the Garmin legs 1-5
high, 0, 6 and 7 low, whatever the image), which is the room. Their A-B mean
differences (1.9 and 1.5 points) are smaller than either receiver's
within-arm spread (5.3 points on the Garmin's A legs alone), so they are not
an image effect, and a single A/B/A would have read one either way. The
strong-link Pro Micro is the clean instrument: 0.00-0.42 % loss in every
leg, **page 25 at 1.539/s (A) vs 1.536/s (B)**, longest page-25 gap
1.25-1.27 s in both arms, and the per-page counts per 180 s are the same to
a packet in every leg (0x10 288-289, 0x11 132-133, 0x19 275-278, 0x50 11,
0x51 11; no 0xF5 or 0xF6 in either arm). Acquisition 0.02-0.45 s in both.

**Result: no measurable difference between provenance on-but-idle and off**
in power page rate, loss or inter-arrival gaps; with no verifier the
transmit schedule is identical. The cost appears only while a session is
active: one page 25 per checkpoint, and half the page-25 rate during a
transfer (see the smart_trainer section). Measuring that at a separate
receiver, against section 12.3.14's figures, is left for the owner sitting.

Results: `captures/prov-bench-20261201/ab_4c.json` (local).

## Findings

1. **Receipt wording under inflation.** In the +10 % replays the settings
   reasons still read "energy agrees, settings ineligible" beside 19–22
   energy reasons for sustained excess. The string is emitted whenever a
   settings field is out of policy (`tools/ant_race_server.py` ~4570),
   whatever the energy verdict. Cosmetic but misleading on a receipt. **Fixed after the sitting (R184):** beside an energy reason the settings reason now reads "settings ineligible" alone.
2. **Window verdicts mask a mismatch under unvouched settings.** With
   settings not vouched, every window's `verdict` is "settings not vouched"
   even when its excess is 10 % and `sustained.ineligible` is true; the
   mismatch shows only in `excess_j`, `sustained` and the eligibility energy
   reasons. Probably the intended precedence, but a reader of `windows`
   alone would miss it. Owner call.
3. **No trust-policy ready flag on negative devices.** Expected, recorded
   for the docs: with a simulated source `ready` never becomes true, so the
   bench cannot exercise "ready for verified start" until the positive
   label is set (the instrument shell hook, item 2's second half).
4. The 5340 DK net core (COM5) answered nothing at the start of the
   sitting; reflashing the same `build\cu_net_ctrl0` image revived it
   (ant_probe PASS).
5. Harness trap: opening two libusb0 ANT sticks from two threads at once
   left both deaf (0 packets, no error) in the first 4c attempt; the sticks
   are now opened in the main thread and only the listening is threaded.
   The Garmin USB-m's receive-timestamp field does not move, so its loss
   is counted on the host clock.
6. Build trap above (`-D<image>_EXTRA_CONF_FILE` ignored without sysbuild).

## Afterwards

- nRF54L15 DK: restored from its readback
  (`build\pvb1\l15_scale_readback_20261201.bin`, apps/scale #4250 with its
  settings): `prov pubkey` = 02a4ecc2... (the original key), `prov cert`
  holds the class-4 demo certificate, and a pinned scan heard #4250 page 1.
  No re-provisioning was needed.
- nRF5340 DK net core: `build\cu_net_ctrl0` (reflashed, same image).
- Pro Micro: not flashed (receiver only). Garmin `006` attached.

## Not done in this sitting (owner)

- Item 2's positive label on hardware (needs an instrument build with the
  `provenance set` hook) and the T = 2 s informational runs.
- 4c's in-session and in-transfer page-rate measurements at a separate
  receiver (the relay's own counts above are a first look).
- 4a, 4b-BLE, 4d, item 6 (Zwift compatibility ride), 4e.
