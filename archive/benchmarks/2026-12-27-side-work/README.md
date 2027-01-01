# The side work of 2026-12-26 on the boards, 2026-12-27

Raw data of [the result](../../../docs/evidence/bench/2026-12-27-side-work.md).

- `all.jsonl`: every row of every run in order, also of the runs that measured nothing.
  `tools/side_bench.py judge` wants one run of a step, so give it only the rows of one.
- `masters8.jsonl`: the 8 more halves of two masters beside Bluetooth. `masters8.py` made and judged them;
  its paths are those of the PC it ran on.
- `stop_tire.txt`: an app's `STOP` during a tire's fill, the last section of the result.
- `IMAGES.txt`: the SHA-256 of each image.

SHA-256 as recorded:

```text
8cd7b6443b42c683269f19cd19027bb094546c36e6a06da4fe3bc7cde51fb0f7  all.jsonl
4fa8711a3f5a63bb08bf22071e2aec3be75f5725f231c993f385166de74cd893  masters8.jsonl
ca35c64505204b1893f234ce139ab58ce1ec3f81891f6bda7196e994e6107c53  stop_tire.txt
```

## Moved out on 2026-12-31

To keep `archive/` under its budget, `all.jsonl`, `masters8.jsonl` (47172 B) left git for the release asset
`radiant-archive-raw-2026-12-31.zip`. **The asset is not uploaded yet**; until it is, the packed copy is only
on the bench PC. Each file's size and SHA-256 are in
[`MOVED-2026-12-31.sha256`](../../MOVED-2026-12-31.sha256), the asset's own in
[`docs/preservation.md`](../../../docs/preservation.md). To run a script that reads them,
unpack the zip at the top of the repository.
