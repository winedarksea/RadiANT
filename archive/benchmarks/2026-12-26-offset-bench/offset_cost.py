"""What the offset's pattern costs a press at a random moment, and how much of the beacons of two
gear changers it leaves covered, by its largest delay. Computed, nothing measured. No arguments."""
import bisect
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
from gen_fast_offset_vectors import pattern  # noqa: E402

P, F = 8331.0, 144      # us: the period, and one frame


def waits(device, n):
    delays = pattern(device, 5)
    t = [k * P + delays[k % 30] for k in range(61)]
    r = random.Random(1)
    out = []
    for _ in range(n):
        x = r.uniform(P, 31 * P)
        out.append((t[bisect.bisect_left(t, x)] - x) / 1000)
    out.sort()
    return sum(out) / n, out[int(.95 * n)], out[-1]


print("wait for the next beacon, even: mean %.2f, P95 %.2f, most %.2f ms" % (
    P / 2000, P * .95 / 1000, P / 1000))
for device in (14206, 14351, 30003):
    print("the same, pattern of #%d: mean %.2f, P95 %.2f, most %.2f ms" % (
        device, *waits(device, 200000)))

r = random.Random(4)
for most in (0, 250, 500, 750, 1000):
    pairs = [(r.randrange(1, 65536), r.randrange(1, 65536)) for _ in range(150)]
    covered = every = 0
    row = []
    for a, b in pairs:
        A, B = ([x * most / 1000 for x in pattern(d, 5)] for d in (a, b))
        for _ in range(60):
            turn, phase = r.randrange(30), r.uniform(-F, F)     # the two grids on one another
            c = [abs(phase + A[k] - B[(k + turn) % 30]) < F for k in range(30)]
            every, covered = every + 30, covered + sum(c)
            for k in range(30):         # a press before beacon k: how many until one is clear
                n = 0
                while n < 30 and c[(k + n) % 30]:
                    n += 1
                row.append(n)
    row.sort()
    print("largest offset %4d us: %.0f %% covered; in a row P95 %d, P99 %d, worst %d of 30; "
          "%.1f ms more for a press" % (
              most, 100 * covered / every, row[int(.95 * len(row))], row[int(.99 * len(row))],
              row[-1], 8.33 * sum(row) / len(row)))
