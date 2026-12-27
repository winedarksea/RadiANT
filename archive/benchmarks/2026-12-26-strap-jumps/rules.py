# SPDX-License-Identifier: Apache-2.0
"""Compare rules for the tracked window after misses. A model, no radio; about a minute.

The master runs `drift` us a slot fast; every 44 slots four periods in a row are 92 us
short; receive jitter 14 us sd; a frame is lost with probability `loss` wherever it lands.
`deny`: another stack refuses a window with a probability in proportion to its length plus
2.6 ms of reply reserve, `deny` being the figure for the 100 us guard. The guard is
guard_core_us()'s: 4 x average residual, at least 100, +25 a miss or denial, at most 400;
`more` is added past that. A search is taken to find the strap one slot later, as in the
capture. rx us/slot: receive time, without ramp-up and airtime.
"""
import random

RESERVE = 2600


def run(more, k, floor, drift, loss, deny, moves, seed, slots=60000):
    r = random.Random(seed)
    avg, lock, miss, den, err = float(abs(drift)), 9, 0, 0, 0.0
    searches = lost = longer = n = 0
    rx = 0.0
    while n < slots:
        n += 1
        err += drift + (92 if moves and n % 44 < 4 else 0)
        g = min((400 if lock < 8 else max(floor, k * avg)) + 25 * (miss + den), 400)
        if more(miss, den):
            g += 400
            longer += 1
        if deny and r.random() < deny * (2 * g + RESERVE) / (200 + RESERVE):
            den += 1
            lost += 1
            if den < 16:
                continue
            miss, den = 7, 0
        e = err + r.gauss(0, 14)
        if r.random() >= loss and abs(e) <= g:
            rx += g - e
            if miss == den == 0:
                avg += (min(abs(e), 400) - avg) / 8
                lock += 1
            miss = den = 0
            err = 0.0
        else:
            rx += 2 * g
            lost += 1
            miss += 1
            if miss >= 8:
                searches += 1
                miss = den = 0
                err = 0.0
                avg = float(abs(drift))
                lock = 0
                n += 1
                lost += 1
    return searches / (n / 44) * 23, 100 * lost / n, rx / n, 100 * longer / n


RULES = [
    ("before", lambda m, d: False, 4, 100),
    ("after 1 miss", lambda m, d: m == 1 and d <= 2, 4, 100),
    ("after 2, no denial", lambda m, d: m == 2 and d == 0, 4, 100),
    ("after 2, 2 denials at most *", lambda m, d: m == 2 and d <= 2, 4, 100),
    ("after 2, any denials", lambda m, d: m == 2, 4, 100),
    ("after 2 and 4", lambda m, d: m in (2, 4) and d <= 2, 4, 100),
    ("after 2 and each later one", lambda m, d: m >= 2 and d <= 2, 4, 100),
    ("6 x residual, not 4", lambda m, d: False, 6, 100),
    ("floor 160 us, not 100", lambda m, d: False, 4, 160),
]
CASES = [
    ("strap, loss 5 %", dict(drift=32, loss=.05, deny=0, moves=True)),
    ("strap, loss 15 %", dict(drift=32, loss=.15, deny=0, moves=True)),
    ("the same moves on an exact clock, loss 5 %", dict(drift=0, loss=.05, deny=0, moves=True)),
    ("strap, loss 5 %, 5 % refused", dict(drift=32, loss=.05, deny=.05, moves=True)),
    ("strap, loss 5 %, 20 % refused", dict(drift=32, loss=.05, deny=.20, moves=True)),
    ("ordinary sensor, loss 5 %", dict(drift=5, loss=.05, deny=0, moves=False)),
    ("ordinary sensor, loss 30 %", dict(drift=5, loss=.30, deny=0, moves=False)),
    ("ordinary sensor, loss 5 %, 20 % refused", dict(drift=5, loss=.05, deny=.20, moves=False)),
]
print("* = the rule taken. Searches per 23 rounds (1012 slots, 4 minutes); the capture has 12.")
for title, case in CASES:
    print("\n%-30s %8s %7s %11s %16s" % (title[:44], "searches", "lost %", "rx us/slot", "longer windows %"))
    for name, more, k, floor in RULES:
        runs = [run(more, k, floor, seed=s, **case) for s in range(4)]
        print("  %-28s %8.2f %7.2f %11.1f %16.2f" % ((name,) + tuple(sum(x) / 4 for x in zip(*runs))))
