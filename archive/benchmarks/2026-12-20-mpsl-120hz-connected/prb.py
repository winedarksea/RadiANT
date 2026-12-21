import sys, math, collections
f = sys.argv[1]; I0 = float(sys.argv[2]) if len(sys.argv) > 2 else 15000.0
rows = []
for l in open(f, encoding="utf-8"):
    i = l.find("PRB ")
    if i < 0 or "end" in l[i:]: continue
    p = l[i:].split()
    try: rows.append((int(p[1]), int(p[2]), int(p[3]), int(p[4], 16)))
    except Exception: pass
print("n", len(rows))
cls = collections.Counter((r[3] & 0x0C) for r in rows)
print("classes (hi=4 txg=8):", dict(cls))
tx = [r for r in rows if r[3] & 0x08] or [r for r in rows if r[3] & 0x04]
bl = [r for r in tx if r[3] & 1]; gr = [r for r in tx if r[3] & 2]
print("tx", len(tx), "blocked", len(bl), "granted", len(gr), "xtfail", sum(1 for r in tx if r[3] & 0x10), "xtok", sum(1 for r in tx if r[3] & 0x20))
lens = collections.Counter(r[2] for r in tx); print("len", lens.most_common(4))
no = sorted(r[1] for r in tx); print("notice us min/med/max", no[0], no[len(no)//2], no[-1])
nb = sorted(r[1] for r in bl);
if nb: print("blocked notice min/med/max", nb[0], nb[len(nb)//2], nb[-1])
if I0 <= 0: sys.exit()
t0 = tx[0][0]
def unwrap(v): return (v - t0) & 0xFFFFFFFF
best = None
for k in range(-80, 81):
    I = I0 + k * 0.05
    ang = [2*math.pi*(unwrap(r[0]) % I)/I for r in bl]
    if not ang: break
    c = math.hypot(sum(map(math.cos, ang)), sum(map(math.sin, ang)))/len(ang)
    if best is None or c > best[0]: best = (c, I)
c, I = best
print("best I %.2f concentration %.3f" % (I, c))
ang = [math.atan2(sum(math.sin(2*math.pi*(unwrap(r[0]) % I)/I) for r in bl), sum(math.cos(2*math.pi*(unwrap(r[0]) % I)/I) for r in bl))]
centre = (ang[0] / (2*math.pi) * I) % I
B = 250
hb = collections.Counter(); hg = collections.Counter(); hx = collections.Counter()
for r in tx:
    ph = ((unwrap(r[0]) % I) - centre + I/2) % I   # blocked arc centred at I/2
    b = int(ph // B)
    if r[3] & 1: hb[b] += 1
    elif r[3] & 2:
        hg[b] += 1
        if r[3] & 0x10: hx[b] += 1
print("phase bin(us rel. arc centre)  blocked granted xtfail")
for b in range(int(I // B) + 1):
    print("%6d %3d %3d %3d %s" % (b*B - I/2, hb[b], hg[b], hx[b], "#"*hb[b] + "." * hx[b]))
