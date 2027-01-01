# The timing offset with real gear changers, counted runs of 2026-12-26

Two whole runs of `tools/offset_bench.py run` and, after them, a measurement of when a shift
really begins. What they say is in
[the runbook](../../../docs/evidence/bench/2026-12-26-timing-offset-runbook.md): run 1 in section 6,
run 2 and the start times in section 9. All with images of `22e51d60`.

| File | What |
|---|---|
| `run1_not_measured.jsonl` | Run 1, all 16 blocks, script of version 3. **NOT MEASURED:** beside Bluetooth 517 of 1120 presses went out over 100 ms late, because the script left too little time between them |
| `run2.jsonl` | Run 2, all 16 blocks, the same script with more time between presses. **FAIL** on `p95`, every other limit passed |
| `run2_judged.txt` | What `offset_bench.py judge` said about run 2, word for word |
| `start_times.py` | One look at the rear's gear at a random moment after each press. Written after run 2, because of its result |
| `start_times_1.jsonl` | Its first four blocks (old, new, new, old; 100 presses each), the look sent 0 to 30 ms after the press |
| `start_times_2.jsonl` | Its last four, in the same order, the look sent 0 to 18 ms after the press. This is the form the script has here |
| `start_times_judge.py` | The mean start and the difference between the codes, from both files |
| `start_times_p95.py` | P50 and P95 of the start and the intervals of the differences, from both files. Its mean is reckoned in another way and is 0.5 ms higher |
| `answers.py`, `answers.txt` | In which answer after a press run 2 saw the shift, how long an answer takes, and the forwarded shifts. The text file is its output with the console log of run 2, which is not here (5 MB) |
| `offset_cost.py` | What the pattern costs a press, and how much of two gear changers' beacons each largest offset leaves covered. Computed |
| `simulate_v4.txt` | `offset_bench.py simulate --rounds 1000` with the script of 2026-12-27 |
| `pair_sim/` | The simulation of a rear, a front and a lever: how it was built and run, and what it said (`pair_sim_runs.txt`, `pair_sim_join.txt`). See below |

A time (`ms`) in the two runs is the moment the PC had the whole answer that showed the shift, not
the moment of the shift. In `start_times_*`, `ask`, `gear` and `end` are when the question went out,
when the line with the gear came and when the answer ended, all in ms after the press; `seen` is
whether the gear changer said that it was moving or had moved.

The start times cover the images with Bluetooth's scheduler only.

To judge again, from this folder:

```
python ../../../tools/offset_bench.py judge run2.jsonl
python start_times_judge.py start_times_1.jsonl start_times_2.jsonl
python start_times_p95.py start_times_1.jsonl start_times_2.jsonl
python answers.py run2.jsonl
python offset_cost.py
```

The second draws its samples at random, so the last digit of its interval changes from call to call.
`start_times.py` needs the boards, and `offset_bench.py` as it was at `22e51d60` or in run 2 (version 3);
its paths are those of the PC it ran on.

The simulation in `pair_sim/` is `radiant/tests/pair_eq`, changed by `patch.py`: a chosen button, a line when the rear
begins a shift, and a look every 0.2 ms. It ran on a Linux server in a Zephyr workspace, with a `git archive` of the tree as
`snap/<tag>.tar` and this folder as `snap/<tag>.sim/`: `build.sh <tag>`, then `runs.py <tag>` and `join.py <tag>`. The two
text files are of 2026-12-27, from `7e08741d`, and repeat the numbers of the evening before. In both, `d` is the
direct radio and `m` beside Bluetooth.

Checked by: nothing reads these files.

## Moved out on 2026-12-31

To keep `archive/` under its budget, `run1_not_measured.jsonl`, `run2.jsonl`, `start_times_1.jsonl`, `start_times_2.jsonl` (728382 B) left git for the release asset
`radiant-archive-raw-2026-12-31.zip`. **The asset is not uploaded yet**; until it is, the packed copy is only
on the bench PC. Each file's size and SHA-256 are in
[`MOVED-2026-12-31.sha256`](../../MOVED-2026-12-31.sha256), the asset's own in
[`docs/preservation.md`](../../../docs/preservation.md). To run a script that reads them,
unpack the zip at the top of the repository.
