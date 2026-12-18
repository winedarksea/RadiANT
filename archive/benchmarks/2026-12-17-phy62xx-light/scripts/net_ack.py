# The stick as a controller on the PHY62xx light's 0x23 (dev from argv): count pages for 8 s,
# then send N acknowledged Settings-all, one per second, and report what the stick says.
import os, sys, time
sys.path[:0] = [os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "..", "tools"), os.path.dirname(os.path.abspath(__file__))]
import pbx, ant_wire as w
DEV = int(sys.argv[1]); N = int(sys.argv[2]) if len(sys.argv) > 2 else 5
pr, av, d, rd = pbx.stock("usb:006")
for m, p, n in [(0x42, bytes([0, 0, 0]), "assign"), (0x51, bytes([0, DEV & 255, DEV >> 8, 0x23, 5]), "id"),
                (0x45, bytes([0, 57]), "freq"), (0x43, bytes([0, 4084 & 255, 4084 >> 8]), "period"),
                (0x44, bytes([0, 0xFF]), "search"), (0x4B, bytes([0]), "open")]:
    assert av.command(d, rd, m, p, n), n
t0 = time.time(); pages = 0; first = None; res = []; sent = 0; nxt = t0 + 8; inflight = False
while time.time() < t0 + 8 + N * 1.0 + 2:
    if not inflight and sent < N and time.time() > nxt:
        mode = 1 if sent % 2 == 0 else 2
        d.write(pr.EP_OUT, pr.frame(0x4F, bytes([0, 0x22, 0, 0xF0, sent + 1, 82, 0, mode << 2, 0xFF])))
        inflight = True; sent += 1; ts = time.time()
    g = rd.next_frame(time.monotonic() + 0.05)
    if not g: continue
    mid, p = g
    if mid in (0x4E, 0x4F) and p[0] == 0:
        pages += 1
        if first is None: first = time.time() - t0
    elif mid == 0x40 and p[0] == 0 and p[1] == 1 and p[2] in (w.EVENT_TRANSFER_TX_COMPLETED, w.EVENT_TRANSFER_TX_FAILED):
        res.append("OK" if p[2] == w.EVENT_TRANSFER_TX_COMPLETED else "FAIL"); inflight = False; nxt = time.time() + 1.0
print("pages %d (first at %.2f s, %.1f/s over the first 8 s)" % (pages, first or -1, pages / max(1e-3, 8 - (first or 8))))
print("acked Settings:", res)
