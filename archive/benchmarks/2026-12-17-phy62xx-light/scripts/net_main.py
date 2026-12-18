# net_main.py SECS [DEV] : the Garmin stick as a controller (ch0, slave on the light's 0x23) AND as a
# secondary light, index 2 (ch1, slave on the light's shared 0x24, tt 6). Checks the PB-03F's main
# light: Connect index 1 with one secondary, polls on the shared channel, the relay of index 2's
# page 1, Settings for index 2 (forwarded acknowledged), Settings for all, then Disconnect.
import os, sys, time
sys.path[:0] = [os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "..", "tools"), os.path.dirname(os.path.abspath(__file__))]
import pbx, ant_wire as w
SECS = float(sys.argv[1]); DEV = int(sys.argv[2]) if len(sys.argv) > 2 else 23171
pr, av, d, rd = pbx.stock("usb:006")
for ch, dt, tt in ((0, 0x23, 5), (1, 0x24, 6)):
    for m, p, n in [(0x42, bytes([ch, 0, 0]), "assign"), (0x51, bytes([ch, DEV & 255, DEV >> 8, dt, tt]), "id"),
                    (0x45, bytes([ch, 57]), "freq"), (0x43, bytes([ch, 4084 & 255, 4084 >> 8]), "period"),
                    (0x44, bytes([ch, 0xFF]), "search"), (0x4B, bytes([ch]), "open")]:
        assert av.command(d, rd, m, p, n), (ch, n)
CID = 82
cmds = [("connect main, 1 secondary", bytes([0x21, 1, 1, CID, (3 << 3) | (2 << 5), DEV & 255, DEV >> 8, 0x06])),
        ("settings index 2 fast flash", bytes([0x22, 2, 0xF0, 10, CID, 0, 7 << 2, 0xFF])),
        ("settings all slow flash", bytes([0x22, 0, 0xF0, 11, CID, 0, 6 << 2, 0xFF])),
        ("disconnect all", bytes([0x20, 0, CID, 0, 0, 0, 0, 0]))]
sec = dict(mode=1, seq=0xFF)                      # the stick's secondary
def sec_page1():                                  # shared layout: index first, then page 1
    return bytes([2, 0x01, (2 << 2) | (2 << 5), 0, sec["seq"], 0xFF, sec["mode"] << 2, 0xFF])
t0 = time.time(); T = lambda: "%6.2f" % (time.time() - t0)
ci, nxt, inflight = 0, t0 + 4, False
seen = {}; polls = replies = 0; shared_pages = {}
while time.time() < t0 + SECS:
    if not inflight and ci < len(cmds) and time.time() > nxt:
        d.write(pr.EP_OUT, pr.frame(0x4F, bytes([0]) + cmds[ci][1])); inflight = True
        print(T(), "CTRL send", cmds[ci][0], cmds[ci][1].hex())
    g = rd.next_frame(time.monotonic() + 0.05)
    if not g: continue
    mid, p = g
    if mid in (0x4E, 0x4F) and p[0] == 0:         # the light's own channel
        pg = bytes(p[1:9])
        if pg[0] == 1:
            k = pg[1]
            if seen.get(k) != pg:
                seen[k] = pg; print(T(), "LIGHT page1 index", k, pg.hex(), "seq", pg[4], "mode", pg[6] >> 2, "(relayed)" if k >= 2 else "")
    elif mid in (0x4E, 0x4F) and p[0] == 1:       # the shared channel
        pg = bytes(p[1:9]); key = (pg[0], pg[1], "ack" if mid == 0x4F else "bc")
        shared_pages[key] = shared_pages.get(key, 0) + 1
        if shared_pages[key] <= 2 or pg[1] in (0x20, 0x22):
            print(T(), "SHARED", "acked" if mid == 0x4F else "bcast", pg.hex())
        if pg[0] in (0, 2) and pg[1] == 0x22:     # Settings for us (forwarded)
            sec["seq"] = pg[3]
            if pg[6] >> 2: sec["mode"] = pg[6] >> 2
        if pg[0] == 2 and pg[1] == 0x46:          # a poll for us: page 1 back
            polls += 1; d.write(pr.EP_OUT, pr.frame(0x4E, bytes([1]) + sec_page1())); replies += 1
    elif mid == 0x40 and p[1] == 1 and p[0] == 0 and p[2] in (w.EVENT_TRANSFER_TX_COMPLETED, w.EVENT_TRANSFER_TX_FAILED):
        ok = p[2] == w.EVENT_TRANSFER_TX_COMPLETED; print(T(), "CTRL", "TX_COMPLETED" if ok else "TX_FAILED")
        inflight = False
        if ok: ci += 1; nxt = time.time() + 10
        else: nxt = time.time() + 0.3
print("END polls", polls, "replies queued", replies, "secondary", sec, "shared pages", shared_pages)
pr.reset_stack(d, rd); pr.close_device(d)
