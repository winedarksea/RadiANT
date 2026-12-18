# cross_gap.py CSV [PERIOD]: from net_cross.py's CSV, the gap between the light's 0x23 frames
# (ch 1) and its replies in the shared slot (ch 0), both on the stick's RX clock, every 5 s:
# median, min, max (signed, -P/2..P/2, ms) and the replies heard of 40. A slot move shows as a
# jump to about half a period.
import bisect, collections, sys
P = int(sys.argv[2]) if len(sys.argv) > 2 else 4084
last = None; base = 0; ev = []
for line in open(sys.argv[1]):
    t, ch, ts, _ = line.strip().split(",")
    t = float(t); ch = int(ch); ts = int(ts)
    if last is not None:  # the 16-bit counter wraps every 2 s: unwrap with the host's time
        exp = (t - last[0]) * 32768; d = (ts - last[1]) % 65536
        while d + 65536 < exp + 20000: d += 65536
        base += d
    last = (t, ts); ev.append((t, ch, base))
sh = [c for t, ch, c in ev if ch == 0]
per = collections.OrderedDict()
for t, ch, c in ev:
    if ch != 1: continue
    i = bisect.bisect_right(sh, c) - 1
    if i < 0: continue
    g = (c - sh[i]) % P
    if g > P // 2: g -= P
    per.setdefault(int(t) // 5 * 5, []).append(g * 1e6 / 32768 / 1000)
n = collections.Counter(int(t) // 5 * 5 for t, ch, c in ev if ch == 0)
for k, v in per.items():
    v = sorted(v)
    print("%4d s  gap %6.1f ms (min %6.1f max %6.1f)  replies %2d/40" % (k, v[len(v) // 2], v[0], v[-1], n.get(k, 0)))
