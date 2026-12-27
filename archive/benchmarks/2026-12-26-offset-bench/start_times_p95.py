"""P50 and P95 of the start of a shift, old and new code, from single looks at random moments.
start_times_p95.py start_times_1.jsonl start_times_2.jsonl

A look says only "begun" or "not yet". The share of looks that find the shift begun must not fall
with time, so neighbouring looks are put together until it does not (isotonic regression); P95 is
where that share reaches 0.95. The intervals: 1500 samples drawn again inside each block."""
import json
import random
import sys
from math import comb

R, b = [], -1
for f in sys.argv[1:]:
    for line in open(f):
        r = json.loads(line)
        if "idle" in r:
            b += 1
            continue
        R.append({**r, "b": b})


def steps(q):
    st = []
    for r in sorted(q, key=lambda r: (r["gear"], r["seen"])):
        st.append([r["seen"] * 1.0, 1, r["gear"], r["gear"]])
        while len(st) > 1 and st[-2][0] / st[-2][1] >= st[-1][0] / st[-1][1]:
            x, y = st.pop(), st.pop()
            st.append([x[0] + y[0], x[1] + y[1], y[2], x[3]])
    return st


def stats(q):
    mean = last = share = 0
    p50 = p95 = None
    for seen, n, lo, hi in steps(q):
        mean += (lo - last) * (1 - share) + (hi - lo) * (1 - seen / n)
        last, share = hi, seen / n
        if p50 is None and share >= .5:
            p50 = lo
        if p95 is None and share >= .95:
            p95 = lo
    return mean, p50 or 60, p95 or 60


def again(q, rnd):
    out = []
    for _ in range(1500):
        s = []
        for k in sorted({x["b"] for x in q}):
            z = [x for x in q if x["b"] == k]
            s += [rnd.choice(z) for _ in z]
        out.append(stats(s))
    return out


old, new = ([r for r in R if r["code"] == c] for c in ("off", "on"))
for name, q in (("old", old), ("new", new)):
    print(name, "n %d, mean %.1f, P50 %.1f, P95 %.1f ms;" % (len(q), *stats(q)),
          "later than 40 ms: %d of %d looks found it begun" % (
              sum(r["seen"] for r in q if r["gear"] > 40), sum(r["gear"] > 40 for r in q)))
rnd = random.Random(3)
A, N = again(old, rnd), again(new, rnd)
for i, n in ((0, "mean"), (1, "P50"), (2, "P95")):
    d = sorted(y[i] - x[i] for x, y in zip(A, N))
    print("%s, new less old: 95 %% interval %.1f to %.1f ms" % (n, d[37], d[1462]))


def more(a, m, b, n):
    """How often chance alone gives b of n or more, beside a of m (Fisher, one side)."""
    return sum(comb(n, k) * comb(m, a + b - k) for k in range(b, min(n, a + b) + 1)) / comb(
        m + n, a + b)


print("run 2, seen only in the second answer, 83 of 384 old, 93 of 384 new: by chance %.2f" %
      more(83, 384, 93, 384))
