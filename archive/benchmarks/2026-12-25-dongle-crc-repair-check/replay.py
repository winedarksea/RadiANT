#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The payload-history check of radiant_crc_repair.c on recorded frames.

  replay.py --rec REC.json ... [--streams STREAMS.json] [--draws 200]
            [--still-frames 8] [--still-bytes 3] [--chan-pages 6] [--pages 32]

Runs the stack's own C (replay.c, built here with gcc; Linux or any host with
one). REC: strap_ab.py recordings from the PB-03F, where what was sent is known
for every failed frame. STREAMS: {"name|type": [[seconds, "payload hex"], ...]},
payloads a dongle delivered, to put errors into.

As in the stack, a channel that searches (at first, and after 8 windows without
a frame) takes the next clean frame to acquire, forgets, does not learn from
that frame, and repairs nothing until then.

Recordings: each recorded repair, kept or refused; and each failed frame's
errors moved to other places of the same kind (../2026-12-25-phy62xx-crc-repair
/analyse.py), --draws times.
Streams: a gap of 8 median frame times is a loss, except on channel 0, Zwift's
background scan: it hears each sensor now and then, and a tracked channel would
not have lost it there. Exact, not sampled. A one-bit error repaired is the payload sent, so
it is kept if the check accepts that. Of the 142880 three-bit errors 648 look
like one bit and leave the transmission type and control byte right; they come
to 162 wrong payloads, four errors to each.
"""
from __future__ import annotations

import argparse
import ctypes
import json
import random
import subprocess
import sys
import tempfile
from collections import defaultdict
from itertools import combinations
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent / "2026-12-25-phy62xx-crc-repair"))
from analyse import Mover, clusters, flip, poisson, share  # noqa: E402
from frames import BIT_OF, SYN, alias, load  # noqa: E402

DROPPED, CLEAN, REPAIRED, UNPROVEN = range(4)
MISSES = 8              # windows in a row without a frame: back to search


def build(a):
    so = Path(tempfile.mkdtemp()) / "replay.so"
    src = ROOT / "radiant" / "src"
    subprocess.run(
        ["gcc", "-O2", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC",
         "-I", str(ROOT / "radiant" / "include"),
         f"-DRADIANT_CRC_REPAIR_STILL_FRAMES={a.still_frames}u",
         f"-DRADIANT_CRC_REPAIR_STILL_BYTES={a.still_bytes}u",
         f"-DRADIANT_CRC_REPAIR_CHAN_PAGES={a.chan_pages}u",
         f"-DRADIANT_CRC_REPAIR_PAGES={a.pages}u",
         str(HERE / "replay.c"), str(src / "radiant_crc_repair.c"),
         str(src / "radiant_frame.c"), str(src / "radiant_profile_sanity.c"),
         "-o", str(so)], check=True)
    return ctypes.CDLL(str(so))


# The four wrong bits a wrong repair leaves, as payload masks: every four of
# the 80 payload and CRC bits whose syndromes cancel.
def leftovers():
    out = []
    for e in combinations(range(24, 104), 3):
        b = BIT_OF.get(SYN[e[0]] ^ SYN[e[1]] ^ SYN[e[2]])
        if b is not None and b > e[2]:
            out.append(flip(bytes(13), (*e, b))[3:11])
    assert len(out) == 162
    return out


def xor(a, b):
    return (int.from_bytes(a, "big") ^ int.from_bytes(b, "big")).to_bytes(8, "big")


def recordings(c, recs, draws):
    hours = 0.0
    kept = good = searching = windows = 0
    bad, passed_bad = [], 0
    wrong = defaultdict(int)          # moved: accepted wrong, today and now
    sq = defaultdict(int)
    out = ctypes.create_string_buffer(8)
    refused = []
    for path in recs:
        d, fr = load(path)
        dev = d["args"]["dev"]
        addr = bytes([0xA6, 0xC5, dev & 255, dev >> 8 & 255])
        tt = next(f.raw[1] for f in fr if f.outcome == "C")
        hours += (d["stopped"] - d["started"]) / 3600
        rnd = random.Random(20261225)
        c.rp_reset()
        windows += len(fr)
        miss = MISSES           # MISSES and more: searching
        for f in fr:
            if f.outcome == "C":
                assert c.rp_frame(0, addr, f.raw, tt, out) == CLEAN
                if miss >= MISSES:
                    c.rp_forget(0)
                else:
                    c.rp_note(0, f.payload)
                miss = 0
                continue
            if miss >= MISSES:
                searching += f.outcome == "R"
                continue
            v = DROPPED
            if f.outcome in "RXTP" and f.sent:
                v = c.rp_frame(0, addr, f.raw, tt, out)
                assert (v in (REPAIRED, UNPROVEN)) == (f.outcome == "R"), (f, v)
                if v != DROPPED:
                    if out.raw == f.sent[3:11]:
                        good += 1
                        kept += v == REPAIRED
                        if v != REPAIRED:
                            refused.append(f"{f.rec} {f.n} {out.raw.hex()}")
                    else:
                        bad.append((f, v))
                        passed_bad += v == REPAIRED
                if len(f.err) > 1:
                    mv, cl = Mover(f.sent), clusters(f.err)
                    one = defaultdict(int)
                    for _ in range(draws):
                        err = mv.move(rnd, cl)
                        if err is None or alias(err) is None:
                            continue
                        w = c.rp_frame(0, addr, flip(f.sent, err), tt, out)
                        if w >= REPAIRED and out.raw != f.sent[3:11]:
                            one["today"] += 1
                            one["checked"] += w == REPAIRED
                    for k, n in one.items():
                        wrong[k] += n
                        sq[k] += n * n
            miss = 0 if v == REPAIRED else miss + 1
    lo, hi = poisson(passed_bad)
    print(f"recordings: {len(recs)}, {hours:.2f} h")
    print(f"  good repairs kept: {share(kept, good)}")
    print(f"  good repairs: {100 * good / windows:.2f} % of {windows} windows")
    if searching:
        print(f"  repairs recorded while this replay searched, not counted: {searching}")
    for r in refused:
        print(f"    refused: {r}")
    for f, v in bad:
        print(f"  wrong repair {f.rec} {f.n}: {'refused' if v == UNPROVEN else 'ACCEPTED'}")
    print(f"  wrong accepted an hour, seen: {passed_bad / hours:.2f} [{lo / hours:.2f}, "
          f"{hi / hours:.2f}]")
    for k in ("today", "checked"):
        print(f"  wrong accepted an hour, moved errors, {k}: {wrong[k] / draws / hours:.4f} "
              f"+- {1.96 * sq[k] ** 0.5 / draws / hours:.4f} ({wrong[k]} of {draws} draws a frame)")


def streams(c, path, only):
    left = leftovers()
    total = defaultdict(lambda: [0, 0, 0, 0, 0])
    each = defaultdict(list)
    rows = []
    for name, frames in json.loads(Path(path).read_text()).items():
        if only and not any(o in name for o in only):
            continue
        typ = int(name.split("|")[-1])
        c.rp_reset()
        n = keep = bad0 = bad1 = 0
        gaps = sorted(b[0] - a[0] for a, b in zip(frames, frames[1:]))
        scan = name.split("|")[1] == "0"
        lost = float("inf") if scan else MISSES * gaps[len(gaps) // 2]
        before = None
        for i, (t, p) in enumerate(frames):
            p = bytes.fromhex(p)
            if before is None or t - before > lost:
                before = t
                c.rp_forget(0)
                continue
            before = t
            n += 1
            keep += c.rp_agrees(0, p)
            if i % 5 == 0 or len(frames) < 1000:
                for m in left:
                    x = xor(p, m)
                    if not c.rp_implausible(typ, x):
                        bad0 += 1
                        bad1 += c.rp_agrees(0, x)
            c.rp_note(0, p)
        rows.append((typ, name, n, keep, bad0, bad1))
    for typ, name, n, keep, bad0, bad1 in rows:
        t = total[typ]
        t[0] += 1
        each[typ].append(100 * keep / n)
        for i, v in enumerate((n, keep, bad0, bad1)):
            t[i + 1] += v
    print("streams, by device type:")
    print(f"  {'type':>6}{'streams':>9}{'frames':>9}{'one-bit kept':>14}{'(by stream)':>14}"
          f"{'3-bit that pass today':>23}{'with the check':>16}{'of them':>9}")
    for typ in sorted(total):
        s, n, keep, b0, b1 = total[typ]
        print(f"  {typ:#6x}{s:9}{n:9}{100 * keep / n:13.1f}%"
              f"{f'{min(each[typ]):.0f}-{max(each[typ]):.0f} %':>14}"
              f"{b0:23}{b1:16}{100 * b1 / max(1, b0):8.1f}%")
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rec", nargs="*", default=[])
    ap.add_argument("--streams")
    ap.add_argument("--only", nargs="*", help="streams whose name has one of these")
    ap.add_argument("--draws", type=int, default=200)
    ap.add_argument("--still-frames", type=int, default=8)
    ap.add_argument("--still-bytes", type=int, default=3)
    ap.add_argument("--chan-pages", type=int, default=6)
    ap.add_argument("--pages", type=int, default=32)
    a = ap.parse_args()
    c = build(a)
    c.rp_reset()
    print(f"still for {a.still_frames} frames, {a.still_bytes} bytes or more, "
          f"{a.chan_pages} pages a channel, {a.pages} in all")
    if a.rec:
        recordings(c, a.rec, a.draws)
    if a.streams:
        streams(c, a.streams, a.only)


if __name__ == "__main__":
    main()
