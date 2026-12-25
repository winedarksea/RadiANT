#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""How often one-bit CRC repair accepts wrong data on the PB-03F, and what
extra checks would do about it. Replays strap_ab.py recordings.

  analyse.py REC.json [REC.json ...] [--draws 200] [--name TEXT]

Per recording set: what was wrong in each failed frame, the repairs a rule
would keep, and the wrong repairs it would let through. Wrong repairs are too
rare to count, so they are also drawn: every recorded failed frame's errors
are put back at other places of the same kind in the same frame ("moved"),
--draws times each, and go through the same repair and the same rules. A rule
is a function of what a receiver has: the 13 bytes heard, the repaired ones,
and its last clean frames.
"""
from __future__ import annotations

import argparse
import math
import random
from collections import Counter, defaultdict
from itertools import combinations

from frames import BIT_OF, SYN, alias, load

HR = 10                 # the heart-rate byte of the 13
HIST = 8                # clean frames a byte must have stood still in


def bit(x: bytes, b: int) -> int:
    return x[b // 8] >> (7 - b % 8) & 1


def flip(x: bytes, err) -> bytes:
    y = bytearray(x)
    for b in err:
        y[b // 8] ^= 0x80 >> (b % 8)
    return bytes(y)


def poisson(k: int) -> tuple[float, float]:
    """Exact 95 % interval of a Poisson mean."""
    def solve(f):
        lo, hi = 0.0, 10.0 * k + 20
        for _ in range(80):
            m = (lo + hi) / 2
            lo, hi = (m, hi) if f(m) else (lo, m)
        return lo

    def cdf(n, m):
        return sum(math.exp(-m + i * math.log(m) - math.lgamma(i + 1)) for i in range(n + 1)) \
            if m > 0 else 1.0
    return (0.0 if k == 0 else solve(lambda m: 1 - cdf(k - 1, m) < 0.025),
            solve(lambda m: cdf(k, m) > 0.025))


def share(k: int, n: int) -> str:
    """k of n with its Wilson 95 % interval."""
    if not n:
        return "0/0"
    p, z = k / n, 1.96
    mid = (p + z * z / 2 / n) / (1 + z * z / n)
    half = z * math.sqrt(p * (1 - p) / n + z * z / 4 / n / n) / (1 + z * z / n)
    return f"{k}/{n} = {100 * p:.1f} % [{100 * max(0, mid - half):.1f}, {100 * (mid + half):.1f}]"


# ---- the rules: True keeps the repair ----
# heard, fixed: 13 bytes; past: [(seconds ago, payload)] of clean frames, the
# last first; follow: the next clean frame, (seconds later, payload) or None.

def r_run(heard, fixed, past, follow):
    """The bit heard stood alone against both neighbours; the repair makes the
    three equal. No state, no meaning of the payload."""
    b = next(i for i in range(104) if bit(heard, i) != bit(fixed, i))
    v = bit(fixed, b)
    return bit(fixed, b - 1) == v and (b == 103 or bit(fixed, b + 1) == v)


def r_still(heard, fixed, past, follow):
    """A byte that stood still in the last clean frames still does. No meaning
    of the payload."""
    if len(past) < HIST:
        return False
    p = [x for _, x in past[:HIST]]
    return all(fixed[3 + i] == p[0][i] for i in range(8) if len({x[i] for x in p}) == 1)


def r_repeat(heard, fixed, past, follow):
    """The same payload as the last clean frame."""
    return bool(past) and fixed[3:11] == past[0][1]


def step_ok(dt, a, b) -> bool:
    """Heart rate, clean payload a, then b dt seconds later: one strap?"""
    n = (b[6] - a[6]) & 255
    t = (b[4] | b[5] << 8) - (a[4] | a[5] << 8) & 0xFFFF
    if abs(b[7] - a[7]) > 10:
        return False
    if n == 0:
        return t == 0
    return n <= 1 + 4 * (dt + 0.5) and 0.25 <= t / 1024 / n <= 2.0 and t / 1024 <= dt + 2.0


def r_hr(heard, fixed, past, follow):
    """Heart rate only: page fields as this strap sent them before, and beat
    time, count and rate that can follow the last clean frame's."""
    if not past or past[0][0] > 3.0:
        return False
    x = fixed[3:11]
    if not step_ok(past[0][0], past[0][1], x):
        return False
    same = [p for _, p in past if p[0] & 0x7F == x[0] & 0x7F]
    if not same:
        return False
    if x[0] & 0x7F == 4:            # bytes 2-3 are the beat before this one
        last = past[0][1]
        if x[6] == (last[6] + 1) & 255 and x[2:4] != last[4:6]:
            return False
        return x[1] == same[0][1]
    return x[1:4] == same[0][1:4]


def r_next(heard, fixed, past, follow):
    """r_hr, and the next clean frame can follow it too: 0.25 s late."""
    return r_hr(heard, fixed, past, follow) and follow is not None and follow[0] <= 3.0 \
        and step_ok(follow[0], fixed[3:11], follow[1])


def r_header(heard, fixed, past, follow):
    """The payload is never changed: only a bit of trans type, control or CRC."""
    return heard[3:11] == fixed[3:11]


def both(*rules):
    return lambda *a: all(r(*a) for r in rules)


RULES = {
    "as today": lambda *a: True,
    "payload never changed": r_header,
    "run": r_run,
    "still bytes": r_still,
    "same as last": r_repeat,
    "HR continuity": r_hr,
    "HR, and next agrees": r_next,
    "run + still": both(r_run, r_still),
    "run + HR": both(r_run, r_hr),
    "run + HR + next": both(r_run, r_next),
}


# ---- the recorded errors ----

def clusters(err):
    out = []
    for b in err:
        if out and b == out[-1][-1] + 1:
            out[-1].append(b)
        else:
            out.append([b])
    return out


def kind(sent, b) -> str:
    """'edge' if a neighbour differs from the bit sent; else 'run', and in
    which kind of run: ones or zeros, and how long (8, 16 or more)."""
    v, a, z = bit(sent, b), b, b
    while a > 0 and bit(sent, a - 1) == v:
        a -= 1
    while z < 103 and bit(sent, z + 1) == v:
        z += 1
    if b == a or (b == z and z < 103):
        return "edge"
    n = z - a + 1
    return f"run of {v}, " + ("16 or more" if n >= 16 else "8-15" if n >= 8 else "3-7")


class Mover:
    """Puts a frame's errors at other places of the same kind: a lone wrong bit
    in the same kind of run or at an edge, a cluster where the bits sent alternate as
    many times as under the real one."""

    def __init__(self, sent):
        self.at = defaultdict(list)
        for b in range(8, 104):
            self.at[kind(sent, b)].append(b)
        self.sent, self.memo = sent, {}

    def turns(self, a, n):
        return sum(bit(self.sent, i) != bit(self.sent, i + 1) for i in range(a, a + n - 1))

    def places(self, a, n):
        k = (n, self.turns(a, n))
        if k not in self.memo:
            self.memo[k] = [i for i in range(8, 105 - n) if self.turns(i, n) == k[1]]
        return self.memo[k]

    def move(self, rnd, cl):
        for _ in range(50):
            out = set()
            n = 0
            for c in cl:
                n += len(c)
                if len(c) == 1:
                    b = rnd.choice(self.at[kind(self.sent, c[0])])
                    out.add(b)
                else:
                    b = rnd.choice(self.places(c[0], len(c)))
                    out.update(range(b, b + len(c)))
            if len(out) == n:
                return sorted(out)
        return None


def context(fr):
    """For each frame its last clean frames and the next one."""
    past, out, nxt = [], [None] * len(fr), None
    for i, f in enumerate(fr):
        out[i] = [[(f.t - t, p) for t, p in past[:40]], None]
        if f.outcome == "C":
            past.insert(0, (f.t, f.payload))
            del past[40:]
    for i in range(len(fr) - 1, -1, -1):
        out[i][1] = nxt and (nxt[0] - fr[i].t, nxt[1])
        if fr[i].outcome == "C":
            nxt = (fr[i].t, fr[i].payload)
    return out


def study(name, recs, draws):
    hours = slots = 0.0
    good, bad, failed = [], [], []
    for d, fr in recs:
        ctx = context(fr)
        hours += (d["stopped"] - d["started"]) / 3600
        slots += len(fr)
        for f, (past, follow) in zip(fr, ctx):
            if f.outcome not in "RXTP" or not f.sent:
                continue
            failed.append((f, past, follow))
            if f.outcome == "R":
                (good if f.fixed == f.sent else bad).append((f, past, follow))
    n = len(good) + len(bad)
    print(f"\n== {name}: {hours:.2f} h, {slots:.0f} windows, {n} repaired and accepted, "
          f"{len(bad)} wrong; repair adds {100 * len(good) / slots:.2f} points of usable windows")
    for f, _, _ in bad:
        print(f"  wrong: {f.rec} window {f.n}, heard {f.raw.hex()}, repaired {f.fixed.hex()}, "
              f"sent {f.sent.hex()} ({f.how}), wrong bits {f.err}, then {alias(f.err)}")
    print("  what was sent, from: " + ", ".join(
        f"{k} {v}" for k, v in Counter(f.how for f, _, _ in good + bad).items()))
    lo, hi = poisson(len(bad))
    print(f"  wrong a listening hour: {len(bad) / hours:.2f} [{lo / hours:.2f}, {hi / hours:.2f}]; "
          f"of repairs {share(len(bad), n)}")
    w = Counter(min(len(f.err), 16) for f, _, _ in failed)
    print("  wrong bits in a failed frame: "
          + ", ".join(f"{k if k < 16 else '16+'}: {v}" for k, v in sorted(w.items())))
    odd = sum(v for f, _, _ in failed for v in [len(f.err) % 2 and len(f.err) > 1])
    print(f"  {odd} frames with 3 or more, odd; {len(bad)} of them passed: "
          f"{share(len(bad), odd)}")
    k = sum(kind(f.sent, f.err[0]) != "edge" for f, _, _ in good)
    base = [sum(kind(f.sent, b) != 'edge' for b in range(8, 104)) for f, _, _ in good]
    print(f"  one-bit errors inside a run of equal bits: {share(k, len(good))}; "
          f"{100 * sum(base) / max(1, len(base)) / 96:.0f} % of the bits sent are")

    # Where lone errors fall, per bit sent of that kind.
    at, sent = Counter(), Counter()
    for f, _, _ in failed:
        if len(f.err) <= 7:
            at.update(kind(f.sent, c[0]) for c in clusters(f.err) if len(c) == 1)
            sent.update(kind(f.sent, b) for b in range(8, 104))
    print("  lone wrong bits per 1000 bits of failed frames (up to 7 wrong): "
          + ", ".join(f"{k} {1000 * at[k] / sent[k]:.0f}" for k in sorted(sent)))

    # Move the errors about.
    rnd = random.Random(20261225)
    wrong = Counter()
    hr = defaultdict(list)
    var = Counter()
    for f, past, follow in failed:
        if len(f.err) < 2:
            continue
        # An error in the type byte (none here by the backend's test) stays out.
        mv, cl = Mover(f.sent), clusters(f.err)
        one = Counter()
        for _ in range(draws):
            err = mv.move(rnd, cl)
            if err is None:
                continue
            b = alias(err)
            if b is None:
                continue
            heard = flip(f.sent, err)
            fixed = flip(heard, [b])
            # What the stack checks today: trans type, control, 240 bpm.
            if fixed[1:3] != f.sent[1:3] or 240 < fixed[HR] < 255 or fixed[3:11] == f.sent[3:11]:
                continue
            for r, fn in RULES.items():
                if fn(heard, fixed, past, follow):
                    one[r] += 1
                    if fixed[HR] != f.sent[HR]:
                        hr[r].append(abs(fixed[HR] - f.sent[HR]))
        for r, v in one.items():
            wrong[r] += v
            var[r] += v * v
    print(f"  errors moved {draws} times a frame:")
    print(f"  {'rule':24}{'good repairs kept':34}{'recorded bad':>13}{'wrong/h':>9}{'+-':>7}"
          f"{'wrong HR/h':>12}{'by >3 bpm/h':>13}")
    for r, fn in RULES.items():
        kept = sum(fn(f.raw, f.fixed, p, q) for f, p, q in good)
        thru = sum(fn(f.raw, f.fixed, p, q) for f, p, q in bad)
        print(f"  {r:24}{share(kept, len(good)):34}{f'{thru} pass':>13}"
              f"{wrong[r] / draws / hours:9.4f}{1.96 * var[r] ** 0.5 / draws / hours:7.3f}"
              f"{len(hr[r]) / draws / hours:12.4f}"
              f"{sum(x > 3 for x in hr[r]) / draws / hours:13.4f}")

    # Signal strength and frequency offset: do they tell a one-bit frame from
    # one with 3 to 7 wrong bits (what a wrong repair is made of)?
    med = {}
    for d, fr in recs:
        for s in {f.setting for f in fr}:
            v = sorted(f.foff for f in fr if f.outcome == "C" and f.setting == s)
            med[fr[0].rec, s] = v[len(v) // 2] if v else 0
    few = [f for f, _, _ in failed if 3 <= len(f.err) <= 7]
    ones = [f for f, _, _ in good]

    def auc(key):
        a, b = [key(f) for f in ones], [key(f) for f in few]
        return sum((x > y) + (x == y) / 2 for x in a for y in b) / max(1, len(a) * len(b))
    print(f"  tells a one-bit frame from a 3-7 bit one (0.5 = not at all): signal strength "
          f"{auc(lambda f: f.rssi):.2f}, frequency offset "
          f"{auc(lambda f: -abs(f.foff - med[f.rec, f.setting])):.2f}")


def theory():
    """Every 3-bit error of the 96 bits the stack sees, evenly likely."""
    n = hit = pay = hr = gen = 0
    for e in combinations(range(8, 104), 3):
        n += 1
        b = BIT_OF.get(SYN[e[0]] ^ SYN[e[1]] ^ SYN[e[2]])
        if b is None:
            continue
        hit += 1
        left = sorted((*e, b))
        if any(x < 24 for x in left):       # trans type or control: refused
            continue
        pay += 1
        hr += any(80 <= x < 88 for x in left)
        gen += [x - left[0] for x in left] == [0, 4, 11, 16]
    print(f"== theory: 3 wrong bits anywhere: {n} patterns, {hit} look like one bit "
          f"(1 in {n / hit:.0f}); {pay} pass trans type and control (1 in {n / pay:.0f}), "
          f"{hr} of them change the heart-rate byte")
    span = [e for e in combinations(range(32, 56), 3)]
    h = [e for e in span if (lambda b: b is not None and b >= 24)
         (BIT_OF.get(SYN[e[0]] ^ SYN[e[1]] ^ SYN[e[2]]))]
    print(f"   3 wrong bits inside d1-d3 (FF FF FF): {len(h)} of {len(span)} pass, "
          f"1 in {len(span) / len(h):.0f}")
    print(f"   left wrong by the CRC's own polynomial, bits +0 +4 +11 +16: {gen} of {pay}")
    # Any profile, encrypted data included: random payload, errors anywhere.
    rnd, tot, runs = random.Random(1), 0, 0
    miss = [(e, b) for e in combinations(range(8, 104), 3)
            for b in [BIT_OF.get(SYN[e[0]] ^ SYN[e[1]] ^ SYN[e[2]])]
            if b is not None and min(*e, b) >= 24]
    for _ in range(400):
        sent = b"\x78\xf1\x0a" + bytes(rnd.randrange(256) for _ in range(10))
        for e, b in miss:
            heard = flip(sent, e)
            tot += 1
            runs += r_run(heard, flip(heard, [b]), [], None)
    print(f"   of those, over random data, the run rule lets {100 * runs / tot:.0f} % through")
    assert alias([33, 37, 44]) == 49 and alias([38, 42, 54]) == 49


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("recordings", nargs="+")
    ap.add_argument("--draws", type=int, default=200)
    ap.add_argument("--name", default="recordings")
    a = ap.parse_args()
    theory()
    study(a.name, [load(p) for p in a.recordings], a.draws)


if __name__ == "__main__":
    main()
