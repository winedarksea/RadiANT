# A PB-03F and a Zephyr light in one network, 2026-12-18

Checked by: nothing re-runs this record. The images build from
[`radiant/port/phy62xx/light`](../../../radiant/port/phy62xx/light/) (the
PB-03F's flash, 8c2de878) and [`apps/bike_light`](../../../apps/bike_light/)
(`bike_light.ant_nrf52832`, the nRF52 DK); the on-air runs need the bench.
Logs and scripts:
[`archive/benchmarks/2026-12-18-mixed-light/`](../../../archive/benchmarks/2026-12-18-mixed-light/).

The question: the two RadiANT lights share one profile library but not one
platform. The PB-03F runs RadiANT bare-metal on a PHY6222; the Zephyr light
runs on an nRF52832. Do they work as one network, each in either role? And
does the Zephyr light move its own slot on air, as the PB-03F did on 12-17?

A Garmin USB-m stick plays the controller (`net_mix.py`): it connects one
light as main (index 1, one secondary) and the other as index 2 under it,
then sends a Settings every 30 s, alternating "all lights" and "index 2",
modes cycling 7, 6, 1, 63. It ends with Disconnect. Both consoles are logged
every 30 s (`consoles.py`). RF 57, period 4084, no Edge and no Varia.

## In short

- **Both role pairs pass.** Every Settings was applied by both lights, in
  0.4-0.5 s. Every acknowledged send completed (A2: one failed, and its
  resend went through). The secondary answered essentially every poll the
  main sent. Disconnect left both lights unconnected, and the shared channel
  went silent.
- **The Zephyr light moves its slot on air.** Under a main one count fast
  for 15 minutes it moved 8 times, as the PB-03F did. Each move fired when
  the two slots came about 23 ms apart and landed half a period away. The
  main never lost it.
- **45 minutes held** (A4): 89 of 89 Settings applied, in 0.25-0.87 s. Over
  2580 s the PB-03F main sent 20658 shared frames, the Zephyr secondary heard
  20701 (all; the count includes a few frames before the window) and sent
  17995 replies, and the main heard 17956 of them. The secondary moved its
  slot 3 times as the two crystals drifted, and the main never lost it.
- One instrument artefact: the stick's own shared master, asked for period
  4084, runs at about 4083.7 counts on its own receive clock. So the 4084
  "control" still crossed slowly, and the light moved twice in 5 minutes,
  correctly. The Zephyr light's own 0x23 frames measured 4084.01.

## Runs

| Run | Main | Secondary | Length | Result |
|---|---|---|---|---|
| A1 | PB-03F #23199 | Zephyr #23001 | 10 min | 19 of 19 Settings applied; 22 of 22 acked sends; the main sent about 3750 polls for index 2 between 31 and 571 s, the Zephyr light answered 3765 and the PB-03F heard 3758; 0 slot moves; after Disconnect both unconnected, shared channel silent for the last 19.4 s |
| A2 | Zephyr #23001 | PB-03F #23199 | 10 min | 19 of 19 Settings applied; 22 acked sends completed, 1 failed (resent at once, applied); 31-571 s: the Zephyr main sent 4332 shared frames, the PB-03F heard all 4332 and answered 3765 polls, the main heard 3756 replies; 0 moves; Disconnect clean |
| A3 | stick #4321, period 4083 | Zephyr #23001 | 15 min | 8 slot moves, 75-120 s apart (150, 245, 350, 470, 560, 650, 725, 810 s); each fired at a gap of -22.7 to -24.2 ms and landed at -59.4 to -61.6 ms; the light heard 6557 of about 7225 polls (91 %) and sent 6520 replies, the stick heard 6103 of them; the main never lost it |
| A3 control | stick #4321, period 4084 | Zephyr #23001 | 5 min | 2 moves, both correct: the stick's master runs at about 4083.7 on its own clock (above) |
| A4 | PB-03F #23199 | Zephyr #23001 | 45 min | 89 of 89 Settings applied; 92 acked sends completed, 3 failed and 12 timed out (all resent, all applied); 3 slot moves by the secondary; Disconnect: both back to index 0 |

The PB-03F's 12-17 crossing for comparison: 8 moves in 15 minutes, 6569 of
about 7190 polls heard (91 %), and the stick heard 6474 of its 6497 replies.
The Zephyr light hears polls as well as the PB-03F. The stick heard fewer of
its replies (94 % against 99.6 %). The two boards sit in different places
with different antennas, and this was not separated from the light itself.
The main never lost the light, so it does not change the result.

Two of the gear-changer DKs (Track B of this plan) were flashed during the
first 33 s of A4 and beaconed on RF 57 at period 4084 until they were
switched off at 00:20:27. A4's counts below start after that.

## A4: 45 minutes

A1's roles (PB-03F main, Zephyr secondary), 2720 s, Settings every 30 s.
Counts are from the consoles between 61 s and 2641 s:

| Count | PB-03F main | Zephyr secondary |
|---|---|---|
| Shared frames sent / heard | 20658 sent | 20701 heard |
| Poll replies sent / heard | 17956 heard | 17995 sent |
| Acknowledged forwards to the secondary that failed | 43 (A1: 9 in 10 min) | - |
| Slot moves | 0 | 3 (at 252, 1463 and 2675 s on `net_mix.py`'s clock, when the stick's ch1 went to search; the console's once-a-minute count steps at its next sample, 301, 1501 and 2701 s) |
| Late or lost radio operations | 0 / 0 | - |

**Settings.** Every Settings reached both lights, in 0.25-0.87 s. The main's
acknowledged forwards failed about once in every two Settings, but each
Settings was applied anyway: the check reads the secondary's mode from its
own page or the main's relay. Whether the failed forwards were retried, or
the secondary had heard them and only the acknowledgement was lost, was not
traced. The rate is the same as in A1.

**The stick, not the lights.** Each slot move sent the stick's own slave on
the secondary's 0x23 channel (ch1) back to search. Three times, while it
searched, the stick reported no TX event for an acknowledged send on ch0 for
10 to 30 s. `net_mix.py` resent every 5 s. The Settings were still applied
on air (every check passed), so the events were lost in the stick, not on
the air. The 12 "timeouts" in the acked-send count are these. A head unit
that follows the secondary's channel would see the same search after each
move. A head unit that does not, like an Edge talking to the main, would not.

## Not tested

- Both lights under a real Edge and with a Varia in the network at once.
- The LED's flash timing against the network clock.
- Range.
