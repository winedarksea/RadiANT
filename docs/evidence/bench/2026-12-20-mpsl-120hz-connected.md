# A 120 Hz master on the MPSL gate with a BLE connection up, 2026-12-20

Checked by: nothing re-runs this record. It follows
[the 120 Hz master record](2026-12-20-mpsl-120hz-master.md), whose phone arm
needed hands: with a phone connected at 15 ms and subscribed, the gear changer
sent about 94 of its 120 slots a second and the Garmin got 77-79 % of the
direct image's frames. Raw data and the scripts:
`archive/benchmarks/2026-12-20-mpsl-120hz-connected/` (`summary.csv`; the
per-run JSON and console logs stay local).

**Answer.** The missing slots were never sent: MPSL refused them (BLOCKED).
The SoftDevice Controller books each peripheral connection event an interval
ahead, at the same scheduling priority as the master's HIGH timeslot, and the
master places each transmit only about 5.2 ms ahead, so the event is always in
MPSL's timeline first and refuses every transmit request that meets it. At a
15 ms interval that is a 3.5 ms arc of each 15 ms: the transmit's own request
(1435 us) plus about 2.1 ms the controller sets aside for the event. That
reservation holds a packet pair at the link's data length, which the host
raises to 69 bytes on connecting (`CONFIG_BT_AUTO_DATA_LEN_UPDATE`); at 27
bytes it is about 1.6 ms. The gear changer's `dual.conf` builds now cap the
controller at 27 bytes: **91.2 to 96.7 slots a second at 15 ms, 75.3 % to
80.3 % of the direct control**, idle unchanged (93 %). TX_GROW is not the
cause: without it the same link leaves 66 slots a second. The rest is the
interval: no setting of the gate or the controller tried here reaches the
90 % limit at 15 ms with latency 0; 30 ms, or peripheral latency 1 or 3,
does (owner decision below).

## Rig

nRF54L15 DK (J-Link 1057737173), `apps/equipment` gear changer (kind 7,
device 20431, `shifting_rear`, `dual.conf;shifting_rear.conf;shifting_ble.conf`),
standby grid awake, period 273, 120 Hz. Garmin ANT USB-m `006` tracking
`20431:0x67:273`. The central is the bench PC (Windows 11, Bleak): it
connects, bonds inside `eq pair app`, subscribes to Gear Changer Data and stays
connected for the window. The device asks for 15 ms itself (PPCP, 5 s after
connecting); on the diagnostic images `eq link <int> <int> <lat>` asks the
central for other parameters, and the central took each one (`eq link` reads
them back). The link stayed on 1M PHY. While connected the device does not
advertise (the advertiser restarts only when a connection object is freed).

Diagnostics added for this (default off, commit `3b764bb2`):
`CONFIG_EQUIPMENT_BLE_LINK_DIAG` (`eq link`) and, with
`CONFIG_RADIANT_GATE_MPSL_STATS_LOG`, `eq probe`: the gate's next 480 timeslot
requests with start, notice, length and outcome.

## Where the slots went

Gate counters over one 35 s window at 15 ms (the shipped data length):
4201 transmits placed (120 a second), **1007 BLOCKED (24.0 %)**, nothing
refused by the gate itself (too near, owed, deadline, distance: 0). Of the
3194 granted, 1271 (39.8 %) had their reply-window extension refused, so the
back channel was open in 1923 slots, 55 a second (idle, 97 % of grants get
their reply window).

`eq probe` gives each request's start. Folded on the connection interval (best
fit 15000 +/- 1 us), every blocked request falls in one arc and no request in it
was granted:

| Data length | Request | Arc of 15 ms blocked | Implied event reservation | Blocked |
|---|---|---|---|---|
| 69 bytes (shipped) | 1435 us at 5.2 ms notice | about 3.5 ms | about 2.1 ms | 24.0 % |
| 27 bytes | 1435 us at 5.2 ms notice | about 3.0 ms | about 1.6 ms | 19.6 % |

Per connection event, 0.43 slots are lost at 69 bytes and 0.35 at 27, at
both 15 and 30 ms: the arc over the period (3.5 and 3.0 ms of 8.33). An event
refuses whatever meets it, however often it comes. At 7.5 ms only about half as many
per event: there the master's grants, grown for the reply window at START
(about 6 ms of each 8.3 ms), are asked for before the controller books the
next event, and those events lose instead (72 % of extensions are refused all
the same).

The 120 Hz frame itself cannot move, and the gate cannot place it earlier than
the core posts it (one period ahead, armed when the previous reply window
closes), so the gate cannot be first in MPSL's timeline against an event booked
15 ms ahead.

## Which settings move it

One 30-35 s window each at 15 ms, latency 0, alternated with their controls:

| Image | Data length | Slots/s | Blocked |
|---|---|---|---|
| diagnostics only (`d0`) | 69 | 91.4 | 24.0 % |
| `CONFIG_BT_CTLR_DATA_LENGTH_MAX=27` (`d27`) | 27 | 97.0 | 19.6 % |
| `CONFIG_BT_USER_DATA_LEN_UPDATE=y` (`dle`; turns the auto update off) | 27 | 96.5 | 19.6 % |
| `CONFIG_BT_USER_PHY_UPDATE=y` (`dphy`) | 69 | 90.8 | 24.0 % |
| connection event length 2500 us (`e1`, with `dle`) | 27 | 96.8 | 19.5 % |
| connection event extension off (`e3`, with `dle`) | 27 | 96.6 | 19.5 % |
| peripheral-initiated 2M PHY (`e5`, with `dle`) | 27 | 99.5 | 17.2 % |
| TX_GROW off (`e4`, with `dle`) | 27 | 66.3 | 44.7 % |

The event length setting (the owner's 2500 us test) and event extension change
nothing: the controller does not book its configured 7.5 ms for a peripheral
event, only the packet pair. The diagnostic image used for most of this work
had the host's user PHY and data length APIs on for `eq link`'s readout; the
second of them turns `BT_AUTO_DATA_LEN_UPDATE` off and so left the link at
27 bytes, and its runs sat about 5 slots a second above the shipped image's.
That is how the data length was found.

## The change

`apps/equipment/Kconfig`: `BT_CTLR_DATA_LENGTH_MAX` defaults to 27 when
`EQUIPMENT_MPSL_FAST_MASTER` and `EQUIPMENT_BLE` (the dropper, suspension and
gear changer `dual.conf` builds; `scripts/build_all.ps1` asserts it on those
rows and refuses it on the others). The component's GATT values are 24 bytes
at most, so a longer PDU only saves a fragment. A phone that asks for longer
PDUs gets 27: the controller offers no more.

## A/B, same sitting

Alternating order, random 6-10 s settle after each flash, PC central for the
connected arms (on the shipped images the 15 ms is the device's own PPCP
request; 7.5 and 30 ms through `eq link` on the diagnostic builds of the same
two trees, `d0` and `fixd`). Garmin received per 60 s, and the device's slots
a second:

| Arm | Round 1 | Round 2 | Round 3 | **% of direct** | Slots/s |
|---|---|---|---|---|---|
| direct (B0's image) | 4344 | 4284 | 4294 | 100 | 120.1 |
| master MPSL, idle | 4080 | 3934 | 3975 | **92.8** | 112.7 |
| fixed MPSL, idle | 4060 | 4011 | 3967 | **93.2** | 112.7 |
| master MPSL, 15 ms | 3276 | 3218 | 3237 | **75.3** | 91.2 |
| fixed MPSL, 15 ms | 3518 | 3431 | 3428 | **80.3** | 96.7 |
| master, 7.5 ms | 3403 | 3304 | 3312 | 77.5 | 93.5 |
| fixed, 7.5 ms | 3607 | 3530 | 3525 | 82.5 | 99.9 |
| master, 30 ms | 3825 | 3762 | 3697 | 87.3 | 105.7 |
| fixed, 30 ms | 3901 | 3910 | 3816 | **90.0** | 108.2 |

The Garmin's share tracks the device's slot rate (master 15 ms: 76.0 % of the
slots, 75.3 % of the frames), so nothing beyond the refused slots is lost on
air.

An earlier sitting (two clean rounds, direct 4398 and 4448), all at 27 bytes,
with peripheral latency asked for through `eq link`:

| 15 ms link | Slots/s | % of direct |
|---|---|---|
| latency 0 | 96.8 | 79.1 |
| latency 1 | 108.0 | 88.5 |
| latency 3 | 113.7 | 93.4 |
| 30 ms, latency 0 | 108.4 | 88.8 |

With latency the peripheral skips the events it has nothing to send in, and a
skipped event is not booked. Its notifications still go at the next event; a
central's write waits up to (latency + 1) intervals.

## Size

The gear changer's L15 `dual.conf` row: flash 349852 B both, RAM 108576 to
108152 B (-424, the controller's smaller buffers). Builds without
`EQUIPMENT_MPSL_FAST_MASTER` are unchanged.

## Open for the owner

- **The interval or latency of the class A/B kinds.** At 15 ms, latency 0, the
  fixed image sends 81 % of its slots with a link up; B0's limit is 90 % of
  direct. Peripheral latency 1 (a central's write waits up to 30 ms) or a
  30 ms interval reaches about 89-90 %; latency 3 (up to 60 ms) about 93 %,
  as good as idle. Both trade the BLE command latency of a class A/B kind
  (owner ruling 2026-12-19: 15 ms, no floor) for RadiANT frames, so neither
  is changed here. 2M PHY adds about 3 slots a second at some BLE range.
- **The phone arm** with the fixed image, to confirm a phone's link behaves as
  the PC's (the phone's own 94 slots a second sits between the two data
  lengths, as a 2M PHY link at 69 bytes would).
