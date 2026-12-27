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

A time (`ms`) in the two runs is the moment the PC had the whole answer that showed the shift, not
the moment of the shift. In `start_times_*`, `ask`, `gear` and `end` are when the question went out,
when the line with the gear came and when the answer ended, all in ms after the press; `seen` is
whether the gear changer said that it was moving or had moved.

The start times cover the images with Bluetooth's scheduler only.

To judge again, from this folder:

```
python ../../../tools/offset_bench.py judge run2.jsonl
python start_times_judge.py start_times_1.jsonl start_times_2.jsonl
```

The second draws its samples at random, so the last digit of its interval changes from call to call.
`start_times.py` needs the boards, and `offset_bench.py` as it was at `22e51d60` or in run 2 (version 3);
its paths are those of the PC it ran on.

Checked by: nothing reads these files.
