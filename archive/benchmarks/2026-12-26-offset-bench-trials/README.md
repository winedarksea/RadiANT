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

## Moved out on 2026-12-31

To keep `archive/` under its budget, `stamps.jsonl`, `trial1_20261226.jsonl`, `trial2_20261226.jsonl`, `trial3_20261226.jsonl`, `trial4_20261226.jsonl`, `trial5_20261226.jsonl`, `trial6_20261226.jsonl` (586328 B) left git for the release asset
`radiant-archive-raw-2026-12-31.zip`. **The asset is not uploaded yet**; until it is, the packed copy is only
on the bench PC. Each file's size and SHA-256 are in
[`MOVED-2026-12-31.sha256`](../../MOVED-2026-12-31.sha256), the asset's own in
[`docs/preservation.md`](../../../docs/preservation.md). To run a script that reads them,
unpack the zip at the top of the repository.
