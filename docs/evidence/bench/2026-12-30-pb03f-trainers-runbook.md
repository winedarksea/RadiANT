# PB-03F trainers, first run: runbook

Written before any counted run, so the limits below are fixed. Results go in a
dated record next to this file, failures included. A limit changed later is
changed here first, with its reason, and the old result stays on record.

## What is measured

The two trainer images of the PB-03F
([README](../../../radiant/port/phy62xx/README.md)) have never run on a chip:
one is an ANT+ FE-C trainer, the other a Bluetooth FTMS trainer.

- **A.** The Bluetooth answer 150 µs after a request, which on this chip is timed
  by software. If it fails, the Bluetooth part stops.
- **B.** FE-C: pages, commands, the brake, then one hour.
- **C.** FTMS: the service, the Control Point, reconnecting, connection
  parameters, then one hour.

Nobody is at the bench. The PB-03F is loaded **only into RAM**
([loader](../../../radiant/port/phy62xx/loader/README.md)); its flash keeps the
bike light, and a reset brings that back. Every image used here has a console
and the 2 s watchdog.

## Boards

| Board | Role |
|---|---|
| PB-03F, COM17 | under test |
| nRF52 DK, 1050377268, COM15 | the timer for A (`ble_bench/timer`) |
| CH572 | in A its own trainer, which checks the timer; in B its light, which shows what the room loses |
| Garmin stick, serial 006 | the bicycle computer of B |
| This PC's Bluetooth | the app of C |

The nRF5340 DK (1050006310) is not used: no flashing, no debugger.

**Only our own devices.** A real trainer is in this house. Bluetooth tools take
the device by the address `D2:41:44:52:5A:9F` and also check the exact name
`RadiANT Trainer 23199`; only the conformance program goes by name, after a
check that the address carries it. They never pair. ANT channels are opened with
the full channel ID, never with a wildcard.

## Images

Built from `wip/rr-t1-bench`. Both trainers have `TRAINER_DEVICE_NUMBER=23199`,
because the default number is also the CH572 trainer's.

    cmake ... -DTRAINER_DEFINES=TRAINER_DEVICE_NUMBER=23199
    west build --no-sysbuild -b nrf52dk/nrf52832 \
        -s <tree>/radiant/port/phy62xx/ble_bench/timer -d <tree>/build/ble_timer \
        -- -DTIMER_TRAINER_NUMBER=23199 -DTIMER_CHECK_ADDR=D2:41:44:52:9D:56

The timer knows all three addresses at once (`ble_bench` has a fixed one), so it
is flashed once and not rebuilt.

## Steps

The scripts are in `build/rr_t1` (not in git). Each writes its raw log and judges
it by the limits below. They refuse to run without `RR_T1_BENCH=1`.

| # | Command | Time |
|---|---|---|
| 1 | `preflight.py`: every board answers | 2 min |
| 2 | `nrf.py save`, then `nrf.py timer` | 2 min |
| 3 | `fec.py smoke` | 3 min |
| 4 | the CH572 trainer on the CH572; `timer.py ruler` | 5 min |
| 5 | `timer.py gate`: **stop rule for C** | 10 min |
| 6 | `timer.py trainer`, `ble.py smoke` | 6 min |
| 7 | the CH572 light back on the CH572 | 1 min |
| 8 | `fec.py func`, then `fec.py hour --running` | 95 min |
| 9 | `ble.py conformance`, then `func`, `cycles`, `hour`, all `--running` | 95 min |
| 10 | `nrf.py restore`; reset the PB-03F: its light answers | 2 min |

B and C use the same board, so they cannot run at once. Every load is made from
the light in flash, a way proven on 2026-12-29. If the light does not come back
after a reset command, **the PB-03F's tests end** until somebody can replug it.
A smoke run is not counted: it shows that the scripts and the image work.

## Limits

### A. The 150 µs answer

| Figure | Limit |
|---|---|
| The timer itself: the CH572 trainer's answers | at least 300, mean 147 to 153 µs |
| `ble_bench`, idle and with the model's load (`U 1`), each | at least 1000 answers, **every one** 148 to 152 µs, mean 148.6 to 151.4 µs |
| Its own counters `late` and `lost` | 0 more |
| Requests answered | at least 99 %; reported, **not** a stop |

- **148 to 152 µs** is Bluetooth's own rule (150 ± 2 µs). The timer is wrong by
  up to about 0.6 µs, so the mean must be that far inside. A single answer within
  0.6 µs of an edge is not decided by this timer.
- **147 to 153 µs** for the CH572 finds only a gross fault of the timer. That
  board works with Windows and Android phones, which is all that is known about
  its exact figure.
- **99 %** is the figure in the bench's README, but it also counts packets lost
  on the air. A miss is compared with the bench's own counters and the CH572.
- One correction is allowed: `I <n>` shifts the answer by quarter microseconds.
  If that passes, the value goes into `BLE_EXTRA_US`, the images are rebuilt, and
  a new run is counted. The first FAIL stays on record.

### B. FE-C

| Figure | Limit | From |
|---|---|---|
| Message period | 8192 counts ± 100 ppm | two crystals of 50 ppm |
| From one message to the next | 3 counts (92 µs) off at most | the stick's clock has steps of 1 count |
| Page rotation, over all received pages | no page out of place | the profile's pattern in our source: 16 16 25 25 17, pages 80 and 81 in every 13th group, a requested page or page 71 in the fourth place |
| Channel ID, pages 54, 80, 81 | exact | the source |
| Page 25: the power sum | grows by the shown power at each event | the profile |
| Pages missed | at most 3 points more than the CH572 light | the PB-03F's transmitter against a known one in the same minutes |
| Commands (240, of pages 48 to 51) acknowledged at the first try | at least 80 % | CH572: 96 %, and 89 % in its hour; this chip hears 93 % of a steady sender, the stick 99 % |
| Commands delivered | all, in 8 tries | |
| Page 71 after each | right page, status, data and sequence; none missing | the profile |
| Commands the trainer heard but the stick did not see acknowledged | at most the page loss + 3 points | an acknowledgement is lost like a page |
| Page 99 asked for, page 55 sent | no answer, and no new page 71 | the profile |
| 2500 W | held at 2000 W | the trainer's limit |
| Brake, road and resistance modes, steady rider at 200 W | speed ± 1 mm/s of `model.py`, power ± 1 W | the same integers on both sides |
| Brake, power mode, from 30 s after the command | ± 3 W | `model.py`: within 3 W after 14 s at most |
| The rider stops | 0 W after 2 s | |
| Resets | none: its uptime follows the PC's clock to 1 s | |
| Messages sent | 4 a second, ± 3 in the run | |
| `failed late lost spurious dropped collisions skipped` | 0 more | |
| Stack never used | at least 1024 B | the port's own floor |

- `model.py` is the C model written again in Python. It shows that the chip runs
  the source correctly, not that the physics are right.
- **When the room is bad:** if the CH572 light itself loses over 15 %, or is not
  heard, an otherwise passing run does not count and is run again. A FAIL is
  never excused by this.
- Collisions between the stick's own two channels are left out of the loss.
- `tools/fec_ack_sweep.py` is not used: it switches the acknowledgements in the
  trainer, which only `apps/trainer` can do.
- **The hour** has one command every 15 s, a status every minute and at least
  3600 s. The same limits apply.
- Longest loop, poll and model times are reported without a limit.

### C. FTMS

| Figure | Limit | From |
|---|---|---|
| `ftms-conformance`, bike, without encryption | no FAIL | the CH572: 20 pass, 0 fail, 3 skipped |
| Service table, device information, power range | exact | the source |
| Control Point: without control `05`, 2001 W or a short value `03`, unknown or undeclared request `02`, otherwise `01` | every answer, in 2 s | FTMS 1.0 |
| Brake over FTMS, steady rider | as in B | |
| 20 connections: first value | 10 s | the project's reconnect test |
| Advertising again, from the device's own end of the link | 2 s | the same |
| Links ended by the peer | 20, none by timeout | |
| Interval of 15, 30 to 60, 90 to 180 ms, and 15 ms again, asked for through Windows | reached in 10 s, held for 60 s, no gap over 3 s | Windows' three presets |
| The hour: link | held, no reset | the CH572 held it 3606 s |
| Seconds with a value; longest gap | 99 %; 3 s | one value a second; CH572: 1.16 s |
| Every target is followed, 28 s later | within 40 W or 25 % | the simulated rider varies; the CH572's test |
| `late`, `lost` | 0 | |
| Events skipped; missed or broken | 0.1 %; 5 % | skipped ones are ours, missed ones are the air's |
| Stack never used | at least 1024 B | as in B |

- Windows ends a link up to 9 s after it is asked. So "advertising again" is
  counted from the moment the device's console shows the end.
- The polls are 0.1 s or more apart: the 2 s limit is well above that.
- If Windows does not grant an interval, that step fails. The log shows whether
  the device ever got the request (`upd`), and the record says so.
- The biggest thinking time and the interrupt's place are reported, no limit.

## What this does not show

An owner must still do these by hand:

- pair the FE-C trainer with the Edge, and ride a workout and a climb on it;
- connect the Bluetooth trainer to a phone app and to Zwift (Android has its own
  timing and asks for its own intervals);
- walk away with the phone until the link is lost, and come back;
- range beyond this desk;
- flash each image, start it from power-on, and press reset.

A hang with all interrupts off is not tested either. And both ends of FE-C and
FTMS were read against the profiles by this project: it is not a certification.
