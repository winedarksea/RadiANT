# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Summarise act_offset.py's segments.jsonl and judge the pass limits.

The limits were fixed before the run (plan B4; the record
docs/evidence/bench/2026-12-18-fast-beacon-offset.md repeats them):

  - arm 2 loses at most 1 press in 1440;
  - arm 2's P99 is under 50 ms;
  - arm 2's segments with a press over 50 ms are at most a third of arm 1's;
  - arm 6's P50 and P95 are within 1 ms of arm 5's;
  - the 4 Hz observers lose no more in arms 2 and 6 than in arms 1 and 5.

A lost press is a lever press the component did not execute (lever presses
minus component exec, per segment, floored at 0).

  python act_offset_report.py DIR/segments.jsonl [--md]
"""
import argparse
import json
from collections import defaultdict

SLOW_US = 50_000


def pct(xs, p):
    if not xs:
        return None
    xs = sorted(xs)
    return xs[min(len(xs) - 1, (len(xs) * p) // 100)]


def summarise(rows):
    arms = defaultdict(lambda: {"segments": 0, "presses": 0, "exec": 0, "lost": 0,
                                "samples": [], "slow_segments": 0, "obs_a_missed": 0.0,
                                "obs_b_missed": 0.0, "obs_a_losses": 0, "obs_b_losses": 0,
                                "obs_expected": 0.0})
    for r in rows:
        s = arms[r["arm"]]
        presses = int(r["lever_a"].get("presses", 0))
        execd = int(r["comp_a"].get("exec", 0))
        s["segments"] += 1
        s["presses"] += presses
        s["exec"] += execd
        s["lost"] += max(0, presses - execd)
        s["samples"] += r["samples_us"]
        if any(x > SLOW_US for x in r["samples_us"]):
            s["slow_segments"] += 1
        exp = r["obs_expected"]
        s["obs_expected"] += exp
        for k, ch in (("a", "ch0"), ("b", "ch1")):
            o = r["observers"][ch]
            s[f"obs_{k}_missed"] += max(0.0, exp - o["heard"])
            s[f"obs_{k}_losses"] += o["losses"]
    for s in arms.values():
        x = s["samples"]
        s.update(n=len(x), p50=pct(x, 50), p95=pct(x, 95), p99=pct(x, 99),
                 max=max(x) if x else None)
    return arms


def judge(arms):
    out = []
    a1, a2, a5, a6 = (arms.get(k) for k in "1256")
    if not all((a1, a2, a5, a6)):
        return [("arms 1, 2, 5 and 6 all present", False, "missing")]
    lim = max(1, round(a2["presses"] / 1440))
    out.append(("arm 2 loses at most 1 press in 1440", a2["lost"] <= lim,
                f"{a2['lost']} of {a2['presses']}"))
    out.append(("arm 2 P99 under 50 ms", a2["p99"] is not None and a2["p99"] < SLOW_US,
                f"P99 {a2['p99'] / 1000:.1f} ms"))
    out.append(("arm 2 slow segments at most a third of arm 1's",
                a2["slow_segments"] * 3 <= a1["slow_segments"] or a2["slow_segments"] == 0,
                f"{a2['slow_segments']} vs {a1['slow_segments']}"))
    d50, d95 = abs(a6["p50"] - a5["p50"]), abs(a6["p95"] - a5["p95"])
    out.append(("arm 6 P50 and P95 within 1 ms of arm 5", d50 <= 1000 and d95 <= 1000,
                f"dP50 {d50 / 1000:.2f} ms, dP95 {d95 / 1000:.2f} ms"))
    # Observer A sees the same component in every arm; B only where B is on.
    miss = lambda s, k: s[f"obs_{k}_missed"] / s["obs_expected"]  # noqa: E731
    ok_a = (miss(a2, "a") <= miss(a1, "a") + 0.005 and miss(a6, "a") <= miss(a5, "a") + 0.005
            and a2["obs_a_losses"] <= a1["obs_a_losses"] and a6["obs_a_losses"] <= a5["obs_a_losses"])
    ok_b = miss(a2, "b") <= miss(a1, "b") + 0.005 and a2["obs_b_losses"] <= a1["obs_b_losses"]
    out.append(("4 Hz observers lose no more in arms 2/6 than 1/5", ok_a and ok_b,
                f"A missed {miss(a1, 'a'):.2%}/{miss(a2, 'a'):.2%} (1/2), "
                f"{miss(a5, 'a'):.2%}/{miss(a6, 'a'):.2%} (5/6), losses "
                f"{a1['obs_a_losses']}/{a2['obs_a_losses']}/{a5['obs_a_losses']}/{a6['obs_a_losses']}; "
                f"B missed {miss(a1, 'b'):.2%}/{miss(a2, 'b'):.2%}, losses "
                f"{a1['obs_b_losses']}/{a2['obs_b_losses']}"))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("jsonl")
    a = ap.parse_args()
    rows = [json.loads(line) for line in open(a.jsonl) if line.strip()]
    arms = summarise(rows)
    ms = lambda v: "-" if v is None else f"{v / 1000:.1f}"  # noqa: E731
    print("| Arm | Segments | Presses | Lost | P50 ms | P95 ms | P99 ms | Max ms | Slow segs "
          "| Obs A missed | Obs B missed | Obs losses A/B |")
    print("|---|---|---|---|---|---|---|---|---|---|---|---|")
    for k in sorted(arms):
        s = arms[k]
        e = s["obs_expected"] or 1
        print(f"| {k} | {s['segments']} | {s['presses']} | {s['lost']} | {ms(s['p50'])} | "
              f"{ms(s['p95'])} | {ms(s['p99'])} | {ms(s['max'])} | {s['slow_segments']} | "
              f"{s['obs_a_missed'] / e:.2%} | {s['obs_b_missed'] / e:.2%} | "
              f"{s['obs_a_losses']}/{s['obs_b_losses']} |")
    print()
    verdicts = judge(arms)
    for name, ok, why in verdicts:
        print(f"- {'PASS' if ok else 'FAIL'}: {name} ({why})")
    print("\nADOPT" if all(ok for _, ok, _ in verdicts) else "\nDO NOT ADOPT")


if __name__ == "__main__":
    main()
