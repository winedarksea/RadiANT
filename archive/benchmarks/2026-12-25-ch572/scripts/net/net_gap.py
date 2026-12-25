# net_gap.py SECS GAP [DEV] [MAIN] : net_sec, but the main's shared channel closes at 18 s for GAP s and
# reopens (a new phase): the PB-03F should search again and relock (GAP < 30) or give up (GAP > 30).
# (was) net_sec.py : the Garmin stick as a MAIN light's shared channel (ch0: master,
# device MAIN, type 0x24, tt 6, polling index 2) and as the controller (ch1: slave on the PB-03F's
# 0x23). Checks the PB-03F as a secondary: Connect index 2 under MAIN, it finds and follows the
# shared channel, answers polls with its page 1, takes Settings forwarded to it (acknowledged) and
# for all (broadcast), and leaves on Disconnect.
import os, sys, time
sys.path[:0] = [os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "..", "tools"), os.path.dirname(os.path.abspath(__file__))]
import pbx, ant_wire as w
SECS = float(sys.argv[1]); GAP = float(sys.argv[2]); DEV = int(sys.argv[3]) if len(sys.argv) > 3 else 23171
MAIN = int(sys.argv[4]) if len(sys.argv) > 4 else 4321
pr, av, d, rd = pbx.stock("COM5")
for ch, typ, dev, dt, tt in ((0, 0x10, MAIN, 0x24, 6), (1, 0x00, DEV, 0x23, 5)):
    for m, p, n in [(0x42, bytes([ch, typ, 0]), "assign"), (0x51, bytes([ch, dev & 255, dev >> 8, dt, tt]), "id"),
                    (0x45, bytes([ch, 57]), "freq"), (0x43, bytes([ch, 4084 & 255, 4084 >> 8]), "period"),
                    (0x44, bytes([ch, 0xFF]), "search"), (0x4B, bytes([ch]), "open")]:
        assert av.command(d, rd, m, p, n), (ch, n)
CID = 82
POLL = bytes([2, 0x46, 0xFF, 0xFF, 0xFF, 0x01, 0x01, 0x01])
# (when, channel, kind, label, payload). kind: c = controller acked on ch1, a = shared acked, b = shared broadcast x2/x4
plan = [(4, 1, "c", "connect index 2 under main %d" % MAIN, bytes([0x21, 2, 0xFF, CID, (3 << 3) | (2 << 5), MAIN & 255, MAIN >> 8, 0x06])),
        (16, 0, "a", "shared: settings index 2 fast flash", bytes([2, 0x22, 0xF0, 20, CID, 0, 7 << 2, 0xFF])),
        (18, 0, "x", "shared: close", b""), (18 + GAP, 0, "o", "shared: open", b""),
        (20 + GAP, 0, "b", "shared: settings all slow flash", bytes([0, 0x22, 0xF0, 21, CID, 0, 6 << 2, 0xFF])),
        (30 + GAP, 0, "b", "shared: disconnect all", bytes([0, 0x20, CID, 0, 0, 0, 0, 0]))]
PH=[]; own_t=0; P=4084/32.768
t0 = time.time(); T = lambda: "%6.2f" % (time.time() - t0)
bq = []; inflight = None; pi = 0; replies = 0; seen = {}; ackres = []
d.write(pr.EP_OUT, pr.frame(0x4E, bytes([0]) + POLL))
while time.time() < t0 + SECS:
    if inflight is None and pi < len(plan) and time.time() > t0 + plan[pi][0]:
        _, ch, kind, label, pl = plan[pi]; print(T(), "SEND", label, pl.hex())
        if kind == "b": bq += [pl] * (4 if pl[1] == 0x20 else 2); pi += 1
        elif kind == "x": av.command(d, rd, 0x4C, bytes([0]), "close"); av.command(d, rd, 0x4C, bytes([1]), "close"); pi += 1
        elif kind == "o": time.sleep(__import__("random").random()*.12); av.command(d, rd, 0x4B, bytes([0]), "open"); time.sleep(.3); av.command(d, rd, 0x4B, bytes([1]), "open"); d.write(pr.EP_OUT, pr.frame(0x4E, bytes([0]) + POLL)); pi += 1
        else: d.write(pr.EP_OUT, pr.frame(0x4F, bytes([ch]) + pl)); inflight = (ch, label)
    g = rd.next_frame(time.monotonic() + 0.05)
    if not g: continue
    mid, p = g
    if mid == 0x40 and p[0] == 0 and p[1] == 1 and time.time() - t0 > 17.9: ev = globals().setdefault("ev", {}); ev[p[2]] = ev.get(p[2], 0) + 1
    if mid in (0x4E, 0x4F) and p[0] == 1: own_t = time.time()
    if mid == 0x40 and p[0] == 0 and p[1] == 1 and p[2] == 3 and own_t: PH.append((time.time() - t0, ((time.time() - own_t) * 1000) % P))
    if mid == 0x40 and p[1] == 1 and p[0] == 0 and p[2] == 0x03:         # ch0 EVENT_TX: next broadcast
        d.write(pr.EP_OUT, pr.frame(0x4E, bytes([0]) + (bq.pop(0) if bq else POLL)))
    elif mid == 0x40 and p[1] == 1 and p[2] in (w.EVENT_TRANSFER_TX_COMPLETED, w.EVENT_TRANSFER_TX_FAILED) and inflight and p[0] == inflight[0]:
        ok = p[2] == w.EVENT_TRANSFER_TX_COMPLETED; print(T(), inflight[1], "->", "TX_COMPLETED" if ok else "TX_FAILED")
        ackres.append(ok)
        if ok: pi += 1
        inflight = None
    elif mid in (0x4E, 0x4F) and p[0] == 0:                               # the secondary's answer on the shared channel
        pg = bytes(p[1:9]); replies += 1
        if seen.get("sh") != pg: seen["sh"] = pg; print(T(), "SHARED from PB", pg.hex(), "index", pg[0], "page", pg[1], "seq", pg[4], "mode", pg[6] >> 2)
    elif mid in (0x4E, 0x4F) and p[0] == 1:                               # the PB-03F's own channel
        pg = bytes(p[1:9])
        if pg[0] == 1 and seen.get("own") != pg: seen["own"] = pg; print(T(), "LIGHT page1", pg.hex(), "index", pg[1], "seq", pg[4], "mode", pg[6] >> 2)
print("ch0 events since the close:", globals().get("ev"))
print("phase of ch0 after 0x23, ms, by 2 s:", [(int(t), round(x, 1)) for t, x in PH[::16]])
print("END shared replies", replies, "acked results", ackres)
pr.reset_stack(d, rd); pr.close_device(d)
