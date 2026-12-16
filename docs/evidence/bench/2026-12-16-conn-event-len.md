# Short connection events on the sensor apps, 2026-12-16

Checked by: nothing re-runs this record. It asks whether the sensor apps should
reserve 2.5 ms for each Bluetooth connection event in place of Nordic's default
7.5 ms. On the shifting spike the shorter reservation
[cut the slowest presses](2026-12-16-act-forward.md#connection-event-length).

**Answer: no.** The treadmill app gained nothing, and no other sensor app puts more
load on the radio. No app was changed.

## Which apps could gain

The setting helped where the radio was crowded: two or more Bluetooth links, or a
120 Hz master.

| App | Bluetooth links | Fastest RadiANT master | Decision |
|---|---|---|---|
| `apps/treadmill` | 1 | 4 Hz (two masters) | **Not needed**, measured below |
| `apps/hrm_ble` | 1 | 4 Hz (two with running dynamics) | Not needed, by its load |
| `apps/smart_trainer` | 1 | 4 Hz | Not needed, by its load |
| `apps/power_meter` | 1 | 4 Hz | Not needed, by its load |
| `apps/scale` | 1 | 4 Hz | Not needed, by its load |
| `radiant/samples/csc_sensor` | 1 | 4 Hz | Not needed, by its load |
| `radiant/samples/dual_receiver` | **2** | none, it receives | Left alone, **not measured** |

All of them ask for a 1 s connection interval. `apps/dongle_thread/coex.conf` also turns
Bluetooth on, but only to check that the build links: it opens no connection.

## Measurement

The treadmill was measured because it has two masters, the heaviest load that a
one-link app carries. The board was an nRF54L15 DK running the `dual.conf` build,
with a Windows PC as the phone. The PC read one characteristic back to back with
notifications on. RadiANT slots are the transmits that ran, from the power
diagnostics. The 15 ms link is a bench setting, to load the radio far more than the
shipped 1 s link does.

| Link | Reservation | Run | Minutes | RadiANT slots/s | Reads/s | Read P50 | P95 | P99 | Max ms |
|---|---|---|---|---|---|---|---|---|---|
| 15 ms | 7.5 ms | 1 | 7.8 | 7.951 | 31.4 | 30.1 | 45.2 | 48.9 | 104.8 |
| 15 ms | 2.5 ms | 1 | 7.8 | 7.953 | 30.7 | 30.1 | 45.4 | 59.7 | 96.9 |
| 15 ms | 2.5 ms | 2 | 7.8 | 7.946 | 31.4 | 30.1 | 45.2 | 51.7 | 96.0 |
| 15 ms | 7.5 ms | 2 | 7.7 | 7.952 | 30.8 | 30.1 | 45.4 | 59.6 | 90.9 |
| 1 s (shipped) | 7.5 ms | 1 | 14.8 | 7.916 | 0.85 | 1000 | 2999 | 3000 | 4000 |

No run lost its connection.

- **At 15 ms the setting changes nothing.** Two runs of one setting differ as much as
  the two settings do.
- **At 1 s there is almost nothing to gain.** The two masters are due 8.03 slots a second
  together (periods 8192 and 8134), and the default already sends 98.6 % of them.
  Read times there are set by the 1 s interval.

## What this does not show

- **The 1 s link was not run with 2.5 ms.** The bench was stopped after five of eight
  runs, because the results so far were clear enough. The 1 s decision rests on the
  98.6 % above.
- **`dual_receiver` is the one build with two links.** It is a receiver, so the figures
  above do not cover it. Measure ANT+ reception with two Bluetooth sensors connected
  before changing it.
- **Only the treadmill was measured.** The other apps are judged by their link count
  and master rate.

The summary, scripts and build overlays are in
`archive/benchmarks/2026-12-16-conn-event-len/`.
