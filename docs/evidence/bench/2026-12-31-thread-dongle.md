# Thread dongle with ADR 0021 decisions 14 and 15: result

2026-12-31, by the [runbook](2026-12-31-thread-dongle-runbook.md) and its limits.
**PASS**: every part on the new firmware passed in run 3, and the firmware from before
decision 14 showed the old fault in the same test. This is the test owner ruling 99 asked for
before 1.4.0.

Three counted runs were made. Run 1 measured no radio part, run 2 is a **FAIL** and stays
one, run 3 is the corrected test. Between runs the plan was changed, each time written
in the runbook first; the changes and their reasons are at its top. Raw files are not in
git: they are on the bench PC, in `build/tb/`.

## Set-up

| Board | Part in the test |
|---|---|
| nRF54L15 DK | the Thread dongle under test, a Thread child of the border router |
| Linux machine with an nRF5340 DK | border router, leader of the network; Matter controller |
| Garmin USB-m | the other side of the link, 4 Hz |
| Pro Micro (nRF52840) | a simulated heart-rate strap; off the air in the burst parts |
| Feather (runs 1 and 2), nRF52 DK (run 3) | plain dongle that only listens: what it lost is the room's loss |

The images and their checksums are in the runbook. Their firmware is that of `63e985f2`.
In run 3 the listener lost 0.2 to 0.8 % of the slots in every part. Median signal: -29 dBm
at the listener, -48 dBm at the dongle.

## Run 3

| Part | Result | Reading | Limit |
|---|---|---|---|
| Commissioned, strap bound, value read | PASS | 14 s | 60 s |
| `track`, 5 min: slots lost | PASS | 1.3 % (15 of 1198), 0.67 points above the listener | 2 points |
| `track`: strap stale | PASS | 0 times | 0 |
| `mixed`, 5 min: openers answered while its own message waits | PASS | 97.8 % (222 of 227); 98.2 % with none waiting | 90 %; 5 points worse |
| `mixed`: its own messages | PASS | 94.7 % (215 of 227) of those with a chance (1) | 90 % |
| `mixed`: slots lost | PASS | 1.2 % (14 of 1197), 0.50 points above the listener | 3 points |
| `every`: openers answered, an exchange in every slot | PASS | 98.9 % (174 of 176) | 90 % |
| `master`: its messages; messages to it | PASS | 96.9 % (127 of 131); 95.6 % (86 of 90) | 90 % |
| `outage`: answers again after the border router was away | PASS | 86.7 s | 300 s |
| `burst`, 4 min, first: openers answered while its burst waits | PASS | 98.0 % (97 of 99) | 90 % |
| `burst`, first: its own bursts; bursts to it while one waits | PASS | 92.2 % (178 of 193); 96.6 % (57 of 59) | 90 %; 15 points worse |
| `burst`, second: openers answered while its burst waits | PASS | 100 % (82 of 82) | 90 % |
| `burst`, second: its own bursts; bursts to it while one waits | PASS | 91.6 % (175 of 191); 100 % (45 of 45) | 90 %; 15 points worse |
| **Control**, 4 min, firmware before decision 14: openers answered while its burst waits | **not measured** (2) | 0 of 15 | at most 30 %, of 50 or more |
| Control, repeated for 20 min | **not measured** (2) | 0 of 40 | the same |
| Control, repeated for 45 min | PASS: it shows the fault | 0 of 107 | the same |
| Attached after a restart, and read by the controller, three times | PASS | 0.7 and 0.8 s | 60 s |
| Pings lost | PASS | 0 of 1560 | 2 % |
| Crashes, restarts, full queues, detached (outside `outage`), a host not told | PASS | 0 in every part on the new firmware | 0 |

1. 37 more were given up after their full wait because the master opened an exchange in each
   of their slots. That is the design. Of all 264 taken, 81.4 % got through.
2. Without decision 14 a burst does not wait, so few openers meet one. The repeats changed
   only the length; the limit and the 50 stayed. Each length was written in the runbook
   before it ran. Over all three readings 0 of 162 were answered.

## Run 2, FAIL

| Failed or not measured | Reading | Cause |
|---|---|---|
| `track`: strap stale | once, 1.9 s after the tool's reset | The dongle's channels come back 1 s after a host's reset and a strap is stale after 2 s. 3 of 12 resets did it on the firmware before decision 14, 3 of 12 on the new one |
| `mixed`, first: its own messages | 89.4 % (245 of 274) | 23 of the 29 lost met only the master's openers; the limit had not allowed for that |
| `mixed`, second: its own messages; slots lost | 79.3 % (207 of 261); 6.4 % against the listener's 0.8 % | **not explained**. More radio noise than in earlier tests is possible; signal strength was not recorded yet. Not seen again in run 3 |
| `master` | the listener "lost" 30 % | counting mistake in the tool |
| Control (`mixed` on the old firmware) | 96.1 % answered (224 of 233) | wrong part: decision 14 does not change single messages |
| `outage` | the listener's USB link broke | **not explained** |
| `burst` | 5 of 187 bursts to the dongle; 25 stalls | the fault below |

## Found on the way: bursts beside a tracked sensor

While the dongle tracks a sensor, nearly every burst of several packets **to** it fails.
Short trials, not counted:

| Firmware | Strap on air | Bursts to the dongle that got through |
|---|---|---|
| new | yes | 0 of 31; 2 of 61 |
| before decision 14 | yes | 1 of 66 |
| before decision 14 | no | 52 of 61 |

It is older than decision 14. Single messages are not affected. It needs
`CONFIG_RADIANT_GATE_MPSL_EXTEND`, which no released image has. Open in
[TODO](../../../TODO.md).

## What this does not show

- **Bursts were tested in the component bridge image** (`ecomp.conf`), not in the Matter image that
  is released, which does not run bursts of several packets. The code of decision 14 is the same.
- **Decision 15 is not in the Thread dongle.** Images from before and after it have the same code.
- One board of each kind, one room, one border router, under an hour a run.
- The released Matter image itself has more profiles than `new`, which looks for heart-rate
  straps only.
- No secured channel was tested.
