# Hands-on checks of the cheap chips, 2026-12-30: steps and limits

Written before the first press. The record goes in a file of its own, with every
attempt, failed ones included. A limit is not changed after its first attempt.

Boards: CH572 (#27782, LED on PA4), PB-03F kit (#23199). Lights: the images built
from `11944d86`. The CH572's button is a wire from PA5 to GND.

A press is a touch of under a second, a hold is 3 s. A wire bounces, so a press
that steps two modes is repeated once, and both are recorded.

## H1. CH572 light with a console, on the PC

| Check | Pass |
|---|---|
| 12 presses | Each steps to the next of modes 1, 3, 5, 62, 63, 7, seen on the LED and in `s` |
| Hold, then let go | Dark, and the serial port gone within 5 s |
| 60 s untouched | Stays dark, the port stays away |
| One press | Lit again within 5 s, `s` shows `start 5` and the mode from before |
| The last three again | 5 of 5 |

The build's wake setting is 1. Only if it fails: `O 2`, then `O 3`, each the same way,
to find the one that works. A light that does not wake is unplugged and plugged in.
If setting 1 fails, the check has failed, whatever the others do.

## H2. CH572 light, the product build, on a USB charger

| Check | Pass |
|---|---|
| Plugged into the charger | Lit within 5 s, and still lit after 2 min (the bench image would have left at 20 s) |
| 6 presses | 6 modes |
| Hold, 5 min off, press | Dark all the time, then lit in the same mode |
| Off and on again, 2 more times | 3 of 3 |
| Back on the PC | `flash.py --no-console` writes the console image again, without DOWNLOAD |
| Plugged into the PC with PA5 held to GND | The loader answers `flash.py` within 30 s |

## H3. PB-03F light without a console, loaded into RAM

KEY2 is its button. A light in RAM is gone once it is off, so the wake shows the image
in flash. The off mode is the chip's and does not depend on where the light ran.

| Check | Pass |
|---|---|
| 12 presses of KEY2 | Each steps to the next mode |
| Hold, then let go | Dark, and dark for 60 s |
| One press | Lit within 5 s |
| All again after loading again | 3 of 3 |

## H4. The CH572 trainer's pairing button

Image: `ch572_trainer_button` (button PA5, light PA4). The PC is the app.

| Check | Pass |
|---|---|
| An unknown app pairs without the button | Refused |
| Hold 3 s | `pairing open`, a double blink once a second; the PC pairs |
| Hold 3 s, wait | `pairing closed` 60 s later, within 5 s; then pairing is refused |
| Hold 7 s, let go | On with short gaps, nothing erased: the PC reconnects encrypted |
| Hold 15 s | Two long flashes, `every pairing erased`; the old pairing no longer works |

## Not covered

Current in off mode (no meter on the bench), range, a real button's bounce on the CH572,
and off mode of a PB-03F light started from flash.
