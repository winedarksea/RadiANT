# Two levers pressed together

2026-12-26, 23:04 to 01:03. The first bench run of the retry rule of
[actuator 14.4.1](../../radiant-actuator.md#1441-what-a-lever-does-until-a-press-has-ended).

**Result: the rule as it ships (`new`) broke no limit, but the bench did not show that it loses
fewer presses. The same rule in a lever that ignores answers to other levers (`quiet`, off as
shipped) met all eight limits. The two runs do not show that `quiet` is better than `new`.**

## Setup

A rear gear changer (Feather nRF52840) and two real levers: `a`, an
nRF54L15 DK in controller slot 0, and `b`, a Pro Micro nRF52840 in slot 1. One room, all on USB,
no Bluetooth. The tool, the order of the blocks and the limits were committed before the first run
(`tools/two_lever_bench.py`): 300 pairs of each code, 0 to 10 ms apart at random, and 150 lone
presses of each lever. The old levers were built from `a2a42991`, the others and the gear changer
from `8f2371b3`.

## Result

| | Run 1: old | Run 1: new | Run 2: old | Run 2: quiet |
|---|---|---|---|---|
| Pair presses counted | 600 | 592 | 600 | 600 |
| **Did not run** | 78 (13.0 %) | 64 (10.8 %) | 75 (12.5 %) | 57 (9.5 %) |
| ... and the lever showed it | 0 | **64** | 0 | **57** |
| Ran twice | 0 | 0 | 0 | 0 |
| Ran, but shown as failed | 0 | 0 | 0 | 0 |
| Lone presses that did not run | 0 of 294 | 0 of 297 | 0 of 298 | 0 of 298 |

| Limit | Run 1 (`new`) | Run 2 (`quiet`) |
|---|---|---|
| Fewer lost than with the old code, by more than chance (5 %) | **not shown** (12.3 %) | pass (4.7 %) |
| The seven others | pass | pass |

Left out because the gear could not be read: 13 rows of run 1 and 4 of run 2.

## What it says

- **A lost press is no longer silent.** The old lever showed none of its 153 lost presses, the
  new code all 121. This is the clear gain.
- **Most of the loss is still there.** Every lost press is one of lever `b`: about one in five
  of its presses in a pair (64 of 296, 57 of 300), against one in four before. In each, the
  lever got an acknowledgement and no answer of its own (`unconfirmed`). Such a frame is never
  sent again (rule 2), so no retry can save it. Presses this close together are the test's
  choice, not a rider's habit.
- **`quiet` against `new` is open.** 57 of 600 against 64 of 592 is a difference that chance
  alone gives in about one of four tries, and they ran in different hours. Within one run the
  blocks of one code went from 1 to 21 lost of 50, so the limit on chance, which takes each
  press as independent, is generous. Run 2 passed it by a hair.
- **The radio link was worse than the simulation assumed.** A lever pressed alone had to send a
  frame again in 25 to 31 % of the presses, with the old code as with the new. The simulation
  went up to 10 % loss. The cause was not looked for.
- A lone press costs nothing extra: no lost press, and no P50 or P95 differs by more than
  chance.

## What it does not say

- Only two levers, one room, and one place for each board. Why only `b` loses was not measured:
  the stronger signal of `a` at the gear changer would do it.
- Nothing beside Bluetooth, and nothing on a battery.
- Run 2 was first started at 00:03 and stopped before any press was recorded, because the gear
  changer missed one console question. It was then started again from the beginning.

Raw data and checksums: [`archive/benchmarks/2026-12-26-two-levers/`](../../../archive/benchmarks/2026-12-26-two-levers/)
(the `.jsonl` files moved to a release asset on 2026-12-31, not uploaded yet).
