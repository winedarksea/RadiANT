# The Bluetooth lever's first press, 2026-12-30

Raw data of [the result](../../../docs/evidence/bench/2026-12-30-first-press.md).

- `first_change.jsonl`: the counted runs `old` and `new` (the FAIL). `directed.jsonl`: the counted runs `fix` and `long`.
  `tools/first_press_bench.py judge FILE old new` (or `fix long`) judges them again.
- `away.jsonl`: the gear changer away when the press is made. Rows with `after` are the ordinary presses that followed.
- `explore_*.jsonl`: the runs that were explored and not counted. In `explore_directed*.jsonl` the arm `old` is the
  code before directed advertising. In `explore_mixed_pairs.jsonl` an arm is the gear changer, then the lever. In the private
  ones both boards used private addresses.
- `stacks_after_200.txt`: the consoles of both boards after the 200 presses, with the stack use of each thread.
- `IMAGES.txt`: the SHA-256 of each image. Some of the trial builds are of commits on no branch.

SHA-256 as recorded:

```text
a084bc2e6e10e4bbbbb8b4087d1028047917615de24745c19de8ebbd028218a0  first_change.jsonl
6b581c43aebdc973a9399122a313262cda2279786782f5ea6a632301e1a372a3  directed.jsonl
51ea713a18cb1207ab0d8514a3eb2f2480efa2fe6bd313884bbcf48ec7b8d451  away.jsonl
0792ef6218e35350546b61e913778bab3070e2af30e166a65f8d0e01c279e354  explore_handles.jsonl
9779af2d900d2c18f24b883f4b14271fd33bbe7e6cd688d215c8f1e1faec7d34  explore_handles_faster_scan.jsonl
05d71d9316aad17a19aac3cb469354992e44d56a5d42e868b6ff59966f54a2d2  explore_220ms.jsonl
10f806daafc1a47e074811fa7ef79099c1b95c31f9d37d6b2747b89e1eb03af1  explore_no_radiant.jsonl
03cb79f394771d22e56c118a463c49c7c1c98719156b23dc5718339848915061  explore_directed_first_try.jsonl
9447f7b95d90dded37380148e0809060b07a07e3a7c88547c65059bbb438e0b7  explore_directed.jsonl
4dc6d3060540516208e01e25307e7e77f4594cbf1cdbd84d7f53a5f527903db7  explore_mixed_pairs.jsonl
23daefbb5784a6fb7eb56b03b669365a99cb4cbe8f20bdf8c2b449ead3b2b313  explore_end_of_day.jsonl
4f00ede316ebda5103d8565b4c33a2acf6038acdf14893412b6016bbe32678c0  explore_private_first_try.jsonl
8274602ea69add614dc9ee7694f57e96b60f57679d04d38662017e20c3fe7000  explore_private.jsonl
```

## Moved out on 2026-12-31

To keep `archive/` under its budget, 13 `.jsonl` files (638726 B) left git for the release asset
`radiant-archive-raw-2026-12-31.zip`. **The asset is not uploaded yet**; until it is, the packed copy is only
on the bench PC. Each file's size and SHA-256 are in
[`MOVED-2026-12-31.sha256`](../../MOVED-2026-12-31.sha256), the asset's own in
[`docs/preservation.md`](../../../docs/preservation.md). To run a script that reads them,
unpack the zip at the top of the repository.
