# Trials of the timing offset's bench script, 2026-12-26

No counted run: `tools/offset_bench.py run --trial`, and what was measured to repair it. What it says is in
[the runbook](../../../docs/evidence/bench/2026-12-26-timing-offset-runbook.md), sections 6 and 8.

| File | What |
|---|---|
| `trial1` to `trial4_20261226.jsonl` | Images of `1360aa12`, script of version 2. Stopped or useless, for the reasons in section 6 |
| `trial5_20261226.jsonl` | Images of `22e51d60`, script of version 3: the passing trial, three blocks |
| `trial6_20261226.jsonl` | The same, one block: the old code beside Bluetooth |
| `stamps.jsonl` | Receive times of the Garmin stick, one scan a line: `what`, and for `rear` (#14206), `front` (#14351) and `near` (#30003) the first time and then the steps from beacon to beacon, in 1/32768 s |

Checked by: nothing reads these files.
