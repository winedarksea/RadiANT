# Passive watch during the Edge test: sniff.py SECS DEV,TYPE,TT DEV,TYPE,TT - the stick as a slave on two
# channel IDs (e.g. 23199,0x23,5 and 1717,0x23,0xE5). Never sends data. Per 5 s: frames per channel, RX fails,
# searches; prints every change of each page (by first two bytes). Wall-clock stamps.
import os, sys, time
sys.path[:0] = [os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "..", "tools"), os.path.dirname(os.path.abspath(__file__))]
import pbx, ant_wire as w
SECS = float(sys.argv[1]); IDS = [tuple(int(x, 0) for x in a.split(",")) for a in sys.argv[2:4]]
pr, av, d, rd = pbx.stock("usb:006")
for ch, (DEV, dt, tt) in enumerate(IDS):
    for m, p, n in [(0x42, bytes([ch, 0, 0]), "assign"), (0x51, bytes([ch, DEV & 255, DEV >> 8, dt, tt]), "id"),
                    (0x45, bytes([ch, 57]), "freq"), (0x43, bytes([ch, 4084 & 255, 4084 >> 8]), "period"),
                    (0x44, bytes([ch, 0xFF]), "search"), (0x4B, bytes([ch]), "open")]:
        assert av.command(d, rd, m, p, n), (ch, n)
W = lambda: time.strftime("%H:%M:%S")
t0 = time.time(); nxt = t0 + 5; n = [0, 0]; fail = [0, 0]; ev = {}; last = {}
while time.time() < t0 + SECS:
    if time.time() >= nxt:
        print(W(), "5s: ch0 %d frames %d fail | ch1 %d frames %d fail" % (n[0], fail[0], n[1], fail[1]),
              " ".join("%s" % k for k in sorted(ev)), flush=True)
        n = [0, 0]; fail = [0, 0]; ev = {}; nxt += 5
    g = rd.next_frame(time.monotonic() + 0.05)
    if not g: continue
    mid, p = g
    if mid in (0x4E, 0x4F, 0x50) and p[0] in (0, 1):
        ch = p[0]; n[ch] += 1; pg = bytes(p[1:9]); key = (ch, pg[0], pg[1])
        if last.get(key) != pg:
            last[key] = pg; print(W(), "ch%d %s %s" % (ch, {0x4E: "bc", 0x4F: "ack", 0x50: "burst"}[mid], pg.hex()), flush=True)
    elif mid == 0x40 and p[0] in (0, 1) and p[1] == 1:
        code = p[2]
        if code == 0x02: fail[p[0]] += 1
        else:
            k = "ch%d:ev%02x" % (p[0], code); ev[k] = 1
            if code in (0x07, 0x08): print(W(), k, "(closed)" if code == 7 else "(go to search)", flush=True)
            if code == 0x07:
                av.command(d, rd, 0x4B, bytes([p[0]]), "reopen")
