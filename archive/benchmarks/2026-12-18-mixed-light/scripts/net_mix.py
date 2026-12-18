# net_mix.py SECS MAIN SEC [EVERY] [CSV]: a network of two real lights, the Garmin stick only as the
# controller plus a passive sniffer. Either light may be the main: MAIN and SEC are 0x23 device
# numbers (the PB-03F #23199, the Zephyr light on the nRF52 DK #23001).
#   ch0: slave on MAIN's 0x23 (tt 5): the controller's channel to the main light (Connect, Settings,
#        Disconnect, all acknowledged), and where the main relays the secondary's page 1.
#   ch1: slave on SEC's 0x23 (tt 5): the controller's channel to the secondary (its Connect only).
#   ch2: slave on MAIN's shared channel (0x24, tt 6): passive, never sends. Counts polls for index 2.
# Steps: t=4 Connect index 1 (one secondary) to MAIN; t=14 Connect index 2 naming MAIN to SEC; then
# every EVERY s (default 30) a Light Settings, alternating "all" and "index 2", modes 7, 6, 1, 63 in
# turn; at SECS a Disconnect all to MAIN; 20 s after it the run ends. Each Settings is checked on air:
# which lights show the new mode on their own page 1, and how long after TX_COMPLETED.
import os, sys, time, collections
sys.path[:0] = [os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "..", "tools"), os.path.dirname(os.path.abspath(__file__))]
import pbx, ant_wire as w
SECS = float(sys.argv[1]); MAIN = int(sys.argv[2]); SEC = int(sys.argv[3])
EVERY = float(sys.argv[4]) if len(sys.argv) > 4 else 30.0
CSV = sys.argv[5] if len(sys.argv) > 5 else None
pr, av, d, rd = pbx.stock("usb:006")
for ch, dev, dt, tt in ((0, MAIN, 0x23, 5), (1, SEC, 0x23, 5), (2, MAIN, 0x24, 6)):
    for m, p, n in [(0x42, bytes([ch, 0, 0]), "assign"), (0x51, bytes([ch, dev & 255, dev >> 8, dt, tt]), "id"),
                    (0x45, bytes([ch, 57]), "freq"), (0x43, bytes([ch, 4084 & 255, 4084 >> 8]), "period"),
                    (0x44, bytes([ch, 0xFF]), "search"), (0x4B, bytes([ch]), "open")]:
        assert av.command(d, rd, m, p, n), (ch, n)
CID = 82
W = lambda: time.strftime("%H:%M:%S")
t0 = time.time(); T = lambda: "%7.2f" % (time.time() - t0)
def P(*a): print(T(), W(), *a, flush=True)
CONNECT_MAIN = bytes([0x21, 1, 1, CID, (3 << 3) | (2 << 5), MAIN & 255, MAIN >> 8, 0x06])
CONNECT_SEC = bytes([0x21, 2, 0xFF, CID, (3 << 3) | (2 << 5), MAIN & 255, MAIN >> 8, 0x06])
DISC = bytes([0x20, 0, CID, 0, 0, 0, 0, 0])
MODES = [7, 6, 1, 63]
def settings(idx, seq, mode): return bytes([0x22, idx, 0xF0, seq & 0xFF, CID, 0, mode << 2, 0xFF])
# the queue of controller sends: (not before, channel, label, payload, what to check)
q = [(4, 0, "connect main index 1, 1 secondary", CONNECT_MAIN, None),
     (14, 1, "connect sec index 2 under main %d" % MAIN, CONNECT_SEC, None)]
t, k = 14 + EVERY, 0
while t < SECS:
    idx = 0 if k % 2 == 0 else 2; mode = MODES[(k // 2 + k) % len(MODES)]
    q.append((t, 0, "settings %s mode %d" % ("all" if idx == 0 else "index 2", mode), settings(idx, 30 + k, mode), (idx, mode)))
    t += EVERY; k += 1
q.append((SECS, 0, "disconnect all", DISC, "disc"))
mode = {"main": None, "sec": None, "relay": None}; idxs = {"main": None, "sec": None}
heard = collections.Counter(); polls = 0; sh_frames = 0; sh_last = None; sh_gap = 0.0
inflight = None; pending = None; results = []; acked = collections.Counter(); end = SECS + 20
csv = open(CSV, "w") if CSV else None
nrep = t0 + 60; win = collections.Counter()
P("main #%d, secondary #%d, settings every %.0f s, %d sends" % (MAIN, SEC, EVERY, len(q)))
while time.time() < t0 + end:
    now = time.time()
    if inflight is None and q and now > t0 + q[0][0]:
        _, ch, label, pl, chk = q[0]
        d.write(pr.EP_OUT, pr.frame(0x4F, bytes([ch]) + pl)); inflight = (ch, label, chk, now); P("SEND", label, pl.hex())
    elif inflight is not None and now > inflight[3] + 5:
        P(inflight[1], "-> no TX event in 5 s, send again"); acked["timeout"] += 1; inflight = None
    if pending and now > pending["t"] + 8:
        P("CHECK %s: NOT applied in 8 s (main %s, sec %s, relay %s)" % (pending["label"], mode["main"], mode["sec"], mode["relay"]))
        results.append((pending["label"], False, None)); pending = None
    if now >= nrep:
        P("60 s: ch0 %d ch1 %d shared %d (polls idx2 %d)" % (win[0], win[1], win[2], win["poll"])); win.clear(); nrep += 60
    g = rd.next_frame(time.monotonic() + 0.05)
    if not g: continue
    mid, p = g
    if mid == 0x40 and p[1] == 1 and p[2] in (w.EVENT_TRANSFER_TX_COMPLETED, w.EVENT_TRANSFER_TX_FAILED) and inflight and p[0] == inflight[0]:
        ok = p[2] == w.EVENT_TRANSFER_TX_COMPLETED; acked["ok" if ok else "fail"] += 1
        P(inflight[1], "->", "TX_COMPLETED" if ok else "TX_FAILED")
        if ok:
            q.pop(0)
            if inflight[2] is not None and inflight[2] != "disc":
                idx, m = inflight[2]
                pending = {"t": time.time(), "label": inflight[1], "idx": idx, "mode": m, "base_main": mode["main"], "sec_seen": None}
            elif inflight[2] == "disc":
                pending = None
        inflight = None
        continue
    if mid == 0x40 and p[1] == 1 and p[2] in (0x07, 0x08):
        P("ch%d %s" % (p[0], "closed" if p[2] == 7 else "go to search"))
        if p[2] == 7: av.command(d, rd, 0x4B, bytes([p[0]]), "reopen")
        continue
    if mid not in (0x4E, 0x4F, 0x50) or p[0] > 2: continue
    ch = p[0]; pg = bytes(p[1:9]); heard[ch] += 1; win[ch] += 1
    if csv and len(p) >= 20 and p[9] & 0x20:
        csv.write("%.4f,%d,%d,%s\n" % (time.time() - t0, ch, p[-2] | (p[-1] << 8), pg.hex()))
    if ch == 2:
        sh_frames += 1
        if sh_last is not None: sh_gap = max(sh_gap, time.time() - sh_last)
        sh_last = time.time()
        if pg[0] == 2 and pg[1] == 0x46: polls += 1; win["poll"] += 1
        continue
    if pg[0] != 1: continue
    who = "main" if (ch == 0 and pg[1] < 2) else ("relay" if ch == 0 else "sec")
    if who == "relay" and pg[1] != 2: continue
    if mode[who] != pg[6] >> 2 or (who != "relay" and idxs[who] != pg[1]):
        P("PAGE1 %s index %d mode %d seq %d (%s)" % (who, pg[1], pg[6] >> 2, pg[4], pg.hex()))
    mode[who] = pg[6] >> 2
    if who != "relay": idxs[who] = pg[1]
    if pending:
        want_main = pending["mode"] if pending["idx"] == 0 else pending["base_main"]
        sec_now = pg[6] >> 2 if who in ("sec", "relay") else None
        if who in ("sec", "relay"): pending["sec_seen"] = sec_now
        if pending.get("sec_seen") == pending["mode"] and mode["main"] == want_main:
            dt = time.time() - pending["t"]; P("CHECK %s: applied (main %d, sec %d via %s) in %.2f s" % (pending["label"], mode["main"], pending["sec_seen"], who, dt))
            results.append((pending["label"], True, round(dt, 2))); pending = None
if csv: csv.close()
quiet = time.time() - sh_last if sh_last else None
P("END settings applied %d of %d; acked sends %s; frames ch0 %d ch1 %d shared %d; polls for index 2 seen %d;"
  " longest shared silence %.0f ms; shared silent for the last %.1f s" % (
      sum(1 for _, ok, _ in results if ok), len(results), dict(acked), heard[0], heard[1], sh_frames, polls,
      sh_gap * 1000, quiet if quiet is not None else -1))
P("END modes main %s sec %s relay %s, indexes %s" % (mode["main"], mode["sec"], mode["relay"], idxs))
pr.reset_stack(d, rd); pr.close_device(d)
