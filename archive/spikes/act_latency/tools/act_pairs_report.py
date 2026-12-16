# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Summarise segments.jsonl of act_pairs.py, one row per arm.

  python act_pairs_report.py DIR [--slow-ms 50] [--skip-b 0] [--csv FILE]

Pair A is timed from the press edge to the gear changer's action. Pair B is
timed from its press to the acknowledgement, on the lever's clock, so compare
each pair with itself only. A segment is "hit" when it holds a lost press or
one slower than --slow-ms. The longest slow run counts neighbouring slow
samples. A lost press has no sample, so a run does not show it.

Master B restarts for every segment and its link is often slow to answer at
first. --skip-b leaves out the first N timed presses of pair B in each segment.
Lost presses are always counted.
"""
import argparse
import csv
import json
import os


def pct(v, p):
    return v[max(0, -(-p * len(v) // 100) - 1)] if v else float("nan")


def row(segs, key, lost_of, slow):
    v, lost, hit, run, presses = [], 0, 0, 0, 0
    for s in segs:
        x = [u / 1000.0 for u in s[key]]
        n_lost = lost_of(s)
        lost += n_lost
        presses += len(x) + n_lost
        hit += bool(n_lost or any(u > slow for u in x))
        r = 0
        for u in x:
            r = r + 1 if u > slow else 0
            run = max(run, r)
        v += x
    v.sort()
    n_slow = sum(u > slow for u in v)
    return {"segments": len(segs), "hit": hit, "presses": presses, "lost": lost,
            "slow": n_slow, "run": run, "mean": round(sum(v) / len(v), 1),
            "p50": round(pct(v, 50), 1), "p95": round(pct(v, 95), 1),
            "p99": round(pct(v, 99), 1), "max": round(v[-1], 1)}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dir")
    ap.add_argument("--slow-ms", type=float, default=50.0)
    ap.add_argument("--skip-b", type=int, default=0)
    ap.add_argument("--csv")
    a = ap.parse_args()
    arms = {}
    with open(os.path.join(a.dir, "segments.jsonl")) as f:
        for line in f:
            r = json.loads(line)
            r["samples_b_us"] = r["samples_b_us"][a.skip_b:]
            arms.setdefault(r["arm"], []).append(r)
    out = []
    for name, segs in arms.items():
        a_lost = lambda s: int(s["stats"].get("lost", 0))
        b_lost = lambda s: int(s["lever_b"].get("gaveup", 0))
        for pair, key, lost in (("A", "samples_us", a_lost), ("B", "samples_b_us", b_lost)):
            d = {"arm": name, "pair": pair}
            d.update(row(segs, key, lost, a.slow_ms))
            lev = "lever_a" if pair == "A" else "lever_b"
            att = sum(int(s[lev].get("attempts", 0)) for s in segs)
            prs = sum(int(s[lev].get("presses", 0)) for s in segs)
            d["tries_per_press"] = round(att / prs, 2) if prs else None
            out.append(d)
    out.sort(key=lambda d: (d["pair"], d["arm"]))
    print(" | ".join(out[0]))
    for d in out:
        print(" | ".join(str(x) for x in d.values()))
    if a.csv:
        with open(a.csv, "w", newline="") as f:
            w = csv.DictWriter(f, fieldnames=list(out[0]))
            w.writeheader()
            w.writerows(out)


if __name__ == "__main__":
    main()
