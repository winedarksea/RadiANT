# net_cross.py SECS [DEV] [MAIN] [MAIN_PERIOD] [CSV]: the forced slot crossing. The Garmin stick is a MAIN
# light's shared master (ch0: device MAIN, type 0x24, tt 6) on a period one count short of the
# light's 4084, so the PB-03F's own 0x23 slot slides through the shared slot about 245 us a
# second. ch1 is the controller, a slave on the PB-03F's 0x23 (4084). The PB-03F is connected as
# light 2 under MAIN, then polled (index 2) every shared period for SECS. Every 10 s: shared
# replies from the PB-03F, 0x23 frames heard, and the longest 0x23 silence. With CSV, every frame
# with the stick's RX timestamp (host s, channel, 1/32768 s counter, payload) for cross_gap.py.
import os, sys, time
sys.path[:0] = [os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "..", "tools"), os.path.dirname(os.path.abspath(__file__))]
import pbx, ant_wire as w
SECS = float(sys.argv[1]); DEV = int(sys.argv[2]) if len(sys.argv) > 2 else 23199
MAIN = int(sys.argv[3]) if len(sys.argv) > 3 else 4321
MP = int(sys.argv[4]) if len(sys.argv) > 4 else 4083
CSV = sys.argv[5] if len(sys.argv) > 5 else None
pr, av, d, rd = pbx.stock("usb:006")
for ch, typ, dev, dt, tt, per in ((0, 0x10, MAIN, 0x24, 6, MP), (1, 0x00, DEV, 0x23, 5, 4084)):
    for m, p, n in [(0x42, bytes([ch, typ, 0]), "assign"), (0x51, bytes([ch, dev & 255, dev >> 8, dt, tt]), "id"),
                    (0x45, bytes([ch, 57]), "freq"), (0x43, bytes([ch, per & 255, per >> 8]), "period"),
                    (0x44, bytes([ch, 0xFF]), "search"), (0x4B, bytes([ch]), "open")]:
        assert av.command(d, rd, m, p, n), (ch, n)
CID = 82
POLL = bytes([2, 0x46, 0xFF, 0xFF, 0xFF, 0x01, 0x01, 0x01])
CONNECT = bytes([0x21, 2, 0xFF, CID, (3 << 3) | (2 << 5), MAIN & 255, MAIN >> 8, 0x06])
DISC = bytes([0, 0x20, CID, 0, 0, 0, 0, 0])
t0 = time.time(); T = lambda: "%7.2f" % (time.time() - t0)
connected = False; inflight = False; bq = []
win = {"sh": 0, "own": 0}; tot = {"sh": 0, "own": 0}; last_own = None; gap_max = 0.0; gap_all = 0.0
next_rep = t0 + 10; end_sent = False
csv = open(CSV, "w") if CSV else None
d.write(pr.EP_OUT, pr.frame(0x4E, bytes([0]) + POLL))
print(T(), "main #%d period %d, light #%d period 4084" % (MAIN, MP, DEV), flush=True)
while time.time() < t0 + SECS + 6:
    now = time.time()
    if not connected and not inflight and now > t0 + 4:
        print(T(), "SEND connect index 2 under main", MAIN, flush=True)
        d.write(pr.EP_OUT, pr.frame(0x4F, bytes([1]) + CONNECT)); inflight = True
    if not end_sent and now > t0 + SECS:
        print(T(), "SEND disconnect all", flush=True); bq += [DISC] * 4; end_sent = True
    if now >= next_rep:
        print(T(), "10 s: shared replies %d, 0x23 heard %d, longest 0x23 silence %.0f ms"
              % (win["sh"], win["own"], gap_max * 1000), flush=True)
        win = {"sh": 0, "own": 0}; gap_max = 0.0; next_rep += 10
    g = rd.next_frame(time.monotonic() + 0.05)
    if not g: continue
    mid, p = g
    if mid == 0x40 and p[1] == 1 and p[0] == 0 and p[2] == 0x03:
        d.write(pr.EP_OUT, pr.frame(0x4E, bytes([0]) + (bq.pop(0) if bq else POLL)))
    elif mid == 0x40 and p[1] == 1 and p[0] == 1 and p[2] in (w.EVENT_TRANSFER_TX_COMPLETED, w.EVENT_TRANSFER_TX_FAILED) and inflight:
        ok = p[2] == w.EVENT_TRANSFER_TX_COMPLETED; print(T(), "connect ->", "TX_COMPLETED" if ok else "TX_FAILED", flush=True)
        inflight = False; connected = ok
    if csv and mid in (0x4E, 0x4F) and len(p) >= 20 and p[9] & 0x20:
        csv.write("%.4f,%d,%d,%s\n" % (time.time() - t0, p[0], p[-2] | (p[-1] << 8), bytes(p[1:9]).hex()))
    if mid in (0x4E, 0x4F) and p[0] == 0:
        win["sh"] += 1; tot["sh"] += 1
    elif mid in (0x4E, 0x4F) and p[0] == 1:
        t = time.time()
        if last_own is not None:
            gap_max = max(gap_max, t - last_own); gap_all = max(gap_all, t - last_own)
        last_own = t; win["own"] += 1; tot["own"] += 1
if csv: csv.close()
print("END shared replies", tot["sh"], "0x23 heard", tot["own"], "longest 0x23 silence %.0f ms" % (gap_all * 1000), flush=True)
pr.reset_stack(d, rd); pr.close_device(d)
