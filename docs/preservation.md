# Preservation

Checked by: [`.github/workflows/linkcheck.yml`](../.github/workflows/linkcheck.yml).
Its weekly run fails — and opens an issue — if any external URL under
`archive/**` or `docs/**` has rotted, and its budget step fails if `archive/`
exceeds the 10 MB stated below. The redistribution decisions in this document
are legal positions and no test can assert them; they are reviewed, not
checked.

Garmin shut the ANT+ membership and certification programs, and the engineering
support behind them, on **30 June 2025**. Nothing about that made the protocol
stop working, and nothing about it makes the documents disappear tomorrow. What
it removed is the *organisation that was keeping them reachable*. A URL with an
owner behind it rots slowly; a URL with nobody behind it rots at the speed of
the next site redesign.

So `archive/` exists to hold the things this project would not be able to get
back. It is deliberately not a mirror of the internet. It is the subset that is
**perishable, load-bearing, and safe for us to keep** — and, where keeping the
artifact itself is not safe, enough recorded fact that the artifact can be
recognised if a copy turns up somewhere else.

---

## The rule that shapes everything here

**An archive of pointers rots. The durable artifact is derived prose and our
own recordings.**

Every item below is classified against that sentence. A specification we may
not republish still yields `docs/ant-serial-protocol.md` and
`docs/ant-radio-link.md`, which are ours, which are in git, and which survive
thisisant.com going dark. A driver package we may not redistribute still yields
`archive/drivers/install-notes.md` and an INF we wrote ourselves, which are
worth more operationally than the package was. A wire capture of our own device
is ours outright and is the only artifact in the tree that makes the rebuild
*verifiable* rather than merely plausible.

Where the honest answer is "we did not obtain this", it says so and names the
command a human should run. Nothing in `archive/` is inferred, reconstructed
from memory, or filled in to look complete.

---

## The 10 MB budget

**`archive/` may not exceed 10 MB.** That number is stated here so it is
arguable rather than assumed, and enforced in `linkcheck.yml` so it does not
quietly drift.

The reason is that git stores every version of every binary forever. A clone is
not the current size of the tree, it is the sum of everything the tree has ever
been, and a repository people are asked to fork to run CI on is a repository
whose clone cost is a real cost. 10 MB is roughly the point past which
`git clone` stops feeling instant on a normal connection, and it is comfortably
above what text plus one firmware image needs.

**Anything larger becomes a GitHub release asset instead**, referenced from the
`README.md` in the relevant `archive/` subdirectory with its SHA-256. Release
assets are not in the object database, are not cloned, and can be replaced
without rewriting history — which makes them the right home for a large capture
set, a full flash image beyond the one already here, or anything binary that
grows over time.

Current usage:

| Directory | Contents | Size |
|---|---|---|
| `archive/firmware/` | `.uf2` flash readbacks, 3 files | ~1.96 MB |
| `archive/drivers/` | our INF, install notes, provenance | ~26 KB |
| `archive/specs/` | pointers, hashes, snapshot URLs | ~12 KB |
| `archive/host-api/` | `ANT_DLL` export list, Zwift subset, JSON | ~84 KB |
| `archive/captures/` | `.antcap` radio captures, `.antser` serial traces, coex logs, 52 files | ~2.33 MB |
| `archive/benchmarks/` (top level) | A/B baselines, schema, conformance JSON, 5 files | ~200 KB |
| `archive/benchmarks/YYYY-MM-DD-*/` | dated session folders: READMEs, scripts, rigs, summaries, 566 files | ~3.30 MB |
| `archive/spikes/` | research spike applications and host scripts, moved out of the source tree in v1.3 (41 files; `du -sh` 520K) | ~0.40 MB |
| `archive/review-2026-10-31-timing/` | one review note | ~25 KB |

`archive/` totals 8,496,468 B (8.5 MB, 8.1 MiB) on 2026-12-06 against the
10 MB cap (10,485,760 B). The figure is the sum of committed blob sizes from
`git ls-tree -r -l HEAD -- archive`, the same number CI measures. CI measures the same thing: the sum of tracked blob sizes from
`git ls-tree -l`, not `du`, so raw files kept on a local disk do not count. See
*What is here* at the end for what each directory holds.

**Dated benchmark folders commit the written evidence only**: the README, the
runner and analysis scripts, the rig file, and the summaries. Raw per-leg logs
and JSON, nested per-window `.txt`, and firmware images stay on the bench
machine, because the committed script regenerates them; `.gitignore` enforces
this. On 2026-11-17 this rule took ~31 MB of force-added raw output back out of
the tree (the budget had reached 31.3 MB). On 2026-12-01 it took out another
7.9 MB (archive/ had reached 15.8 MB): the 2026-11-24 opener-gate `raw/*.jsonl`
and the sixteen full 2026-11-25 Varia `.antcap` recordings. The Varia
recordings' `.txt` summaries stay committed, and their distinct frames are in
`tools/vectors/`. Untracking does not shrink clones
that already exist, since the blobs remain in history. A history rewrite was
not done: master is pushed and the working tree is shared.

---

## Redistribution decisions

| Class | Decision | Why |
|---|---|---|
| **Our own firmware images** (`archive/firmware/`) | **Committed, with a caveat** | They are builds of this repository, so the *sources* are ours. But `CURRENT-after-0.8.0.uf2` is a whole-flash readback of a device running the sdk-ant backend, so `libant.a`'s object code is inside it. See the caveat below — this is the one item in `archive/` whose position is not clean. |
| **Garmin's libusb-win32 driver package** | **Not redistributed** | The package is Garmin's. libusb0 inside it is LGPL, and LGPL on a component does not make the vendor's package redistributable — it constrains what Garmin owed *us*, not what we may hand on. What we keep instead is the SHA-256 of every file, both provenance paths, and an INF we wrote from scratch. |
| **ANT Message Protocol and Usage Rev 5.1** | **Not redistributed — pointers and hash only** | Free to download is not the same as ours to republish. Garmin retains copyright in the document; no licence accompanies the download. The SHA-256 lets anyone confirm the copy they find is the copy we read, which is the part that actually matters for a clean-room record. |
| **ANT+ device profile documents** | **Not redistributed, and not committed even as mirrors** | Not freely redistributable, Garmin copyright. Committing a mirror would combine redistribution risk with clean-room contamination in one act: it would put non-redistributable material in the same tree as `radiant/**`, whose whole defence is that it never touched it. Listed in `archive/specs/README.md` as references only. |
| **`ANT_DLL.dll` export names and ordinals** | **Committed** | An export table is a list of names and numbers describing an interface. Names are not copyrightable subject matter, and the ordinals are facts about a binary's layout. Recording them is the same act as recording a USB PID. This is the evidence that bounds what *any* Windows ANT application can ask a dongle for, which is why the optional-feature decisions in `README.md` are answerable rather than arguable. |
| **`ANT_DLL.dll` and `ZwiftApp.exe` themselves** | **Not committed** | Third-party binaries, no redistribution right, and no need: the facts extracted from them are in `archive/host-api/` and the extraction procedure is written down so anyone with their own copy can reproduce it byte for byte. |
| **Our own wire captures** (`archive/captures/`) | **Committed — highest value, entirely safe** | Recordings of our own device, made on our own bench, with our own tools. No third party has any interest in them. They are also the only thing here that turns "the rebuild is compatible" from a claim into a regression test. |
| **sdk-ant performance baselines** (`archive/benchmarks/`) | **Committed — and the most perishable item in the project** | Numbers we measured. They are not derived from sdk-ant's code, only from its behaviour on our hardware. The moment access to sdk-ant lapses these become unobtainable, and every A/B gate in `docs/testing.md` is measured against them. You cannot A/B against a baseline you never recorded. |

### The caveat on `archive/firmware/CURRENT-after-0.8.0.uf2`

That file is a full flash readback — Adafruit bootloader 0.8.0 at `0x1000`, our
application at `0x26000` — of a Feather running the sdk-ant backend. The
application therefore contains `libant.a`'s compiled code, linked in.

It predates this policy and is already in the repository's history, so removing
it now would cost a history rewrite and would not un-publish anything. It is
kept because it is the only artifact that documents the exact bootloader window
(`0x1000`–`0xEA000`) the flash-log offsets are chosen against, and that fact is
otherwise unrecoverable without a bench session. But it is recorded here as a
known exception rather than left to be discovered:

- **Do not attach it to a release**, and do not add further sdk-ant-linked
  images to `archive/`.
- A `core` or `stub` build carries no `libant.a` and has none of this problem.
  Once `radiant` can produce an equivalent readback, that is the image this
  directory should keep.
- If the sdk-ant licence position is ever formally reviewed, this file is the
  first thing on the list.

---

## What is here

`archive/captures/` (52 files, across `radio/`, `serial/` and `coex/`) and
`archive/benchmarks/` (14 top-level baselines plus dated session folders) are both populated from real bench
sessions. `archive/captures/radio/README.md` and `archive/benchmarks/README.md`
specify exactly what each directory holds and how a future session extends it.

Everything in `archive/` was obtainable from a desk or a bench session, and
both have been done.
