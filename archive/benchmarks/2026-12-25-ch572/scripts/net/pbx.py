# PB-03F v3 host side. Keeps the PB-03F port open; a stock ANT stack (Garmin USB stick, or any
# board running our dongle firmware) plays the other end.
#   pbx.py load COM18 fw/o/fw.elf                     RAM-load an image (needs v2+ in flash)
#   pbx.py master COM18 usb:006 SECS [acked|bcast]    PB-03F master, stock slave sends back
#   pbx.py slave  COM18 usb:006 SECS what every       stock master, PB-03F slave replies
#   pbx.py rx     COM18 usb:006 SECS                  stock master, PB-03F just receives
# Device 21183 (0x52BF), type 0x78, trans 1, period 8070, RF 57 unless --dev/--tt given.
import os, sys, time, json, re, threading, subprocess, collections, serial
sys.path[:0] = [os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "..", "tools")]
DEV, TT, PER = 21183, 1, 8070
KEY = bytes([0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45])
G = os.environ.get("ARM_OBJCOPY", "arm-none-eabi-objcopy")

class Pb:
    def __init__(s, port):
        s.s = serial.Serial(); s.s.port = port; s.s.baudrate = 115200; s.s.timeout = 0.05
        s.s.dtr = False; s.s.rts = False; s.s.open(); s.buf = ""; s.lines = []
        s.lock = threading.Lock(); s.stop = False
        s.t = threading.Thread(target=s.pump, daemon=True); s.t.start()
    def pump(s):
        while not s.stop:
            d = s.s.read(4096).decode("latin1")
            if not d: continue
            with s.lock:
                s.buf += d
                *done, s.buf = s.buf.split("\n")
                s.lines += [(time.time(), l.rstrip("\r")) for l in done]
    def take(s):
        with s.lock: l, s.lines = s.lines, []; return l
    def cmd(s, c, wait=0.6, until="ok"):
        s.take(); s.s.write((c + "\r").encode()); e = time.time() + wait; out = []
        while time.time() < e:
            time.sleep(0.02); out += s.take()
            if until and any(l == until for _, l in out): break
        return [l for _, l in out]
    def halt(s):  # any byte stops a running loop; the summary line follows
        s.s.write(b"."); time.sleep(0.3); s.s.write(b"\r"); time.sleep(0.4); return [l for _, l in s.take()]

def load(pb, elf):
    b = elf[:-4] + ".bin"
    if not elf.endswith(".bin"): subprocess.check_call([G, "-O", "binary", "-j", ".text", "-j", ".data", elf, b])
    d = open(b, "rb").read(); d += b"\0" * (-len(d) % 4)
    r = pb.cmd("L %x %x" % (len(d), sum(d)), 1.0, "ready"); print(r)
    if "ready" not in r: raise SystemExit("no ready")
    for i in range(0, len(d), 256): pb.s.write(d[i:i + 256]); time.sleep(256 / 11520 * 1.1)
    print(pb.cmd("", 2.0)); print(pb.cmd("J", 1.5, None))

def stock(where):
    import ant_probe as pr, ant_verify as av
    k, _, r = where.partition(":")
    d = pr.open_device(False, serial=r) if k == "usb" else pr.open_device(False, port=k, baud=115200)
    rd = pr.FrameReader(d)
    if not (pr.reset_stack(d, rd) or pr.reset_stack(d, rd)): raise RuntimeError("no startup")
    if not av.command(d, rd, 0x46, bytes([0]) + KEY, "key"): raise RuntimeError("key")
    av.enable_extended_messages(d, rd)
    return pr, av, d, rd

def open_ch(av, d, rd, master, dev, tt):
    import ant_wire as w
    steps = [(0x42, bytes([0, 0x10 if master else 0x00, 0]), "assign"),
             (0x51, bytes([0, dev & 255, dev >> 8, 0x78, tt]), "id"),
             (0x45, bytes([0, 57]), "freq"), (0x43, bytes([0, PER & 255, PER >> 8]), "period")]
    if not master: steps.append((0x44, bytes([0, 0xFF]), "search"))
    if os.environ.get("PBX_POW"): steps.insert(1, (0x60, bytes([0, int(os.environ["PBX_POW"])]), "chpower"))
    steps.append((0x4B, bytes([0]), "open"))
    for m, p, n in steps:
        if not av.command(d, rd, m, p, n): raise RuntimeError(n)

def run(mode, pbport, where, secs, a, b):
    import ant_wire as w
    pb = Pb(pbport); print(pb.cmd("i d", 1.5)); log = {"mode": mode, "args": [a, b], "t0": time.time()}
    for c in os.environ.get("PBX_PRE", "").split(";"):
        if c: print(pb.cmd(c, 0.5))
    pr, av, d, rd = stock(where)
    master_stock = mode in ("slave", "rx")
    open_ch(av, d, rd, master_stock, DEV, TT)
    if mode == "master": pb.s.write(b"m %x %x %x\r" % (DEV, TT, PER))
    elif mode == "slave": pb.s.write(b"l %x %x %x %x %x\r" % (DEV, TT, PER, int(a), int(b)))
    else: pb.cmd("a A6C5%02X%02X" % (DEV & 0xFF, DEV >> 8), 0.5); pb.s.write(b"n 0\r")
    ev, rx, sends, inflight, n = collections.Counter(), [], [], None, 0
    end = time.time() + secs; nb = 0
    while time.time() < end:
        if master_stock and time.time() > nb:   # keep the stock master's buffer changing
            n += 0 if (os.environ.get("PBX_STATIC") and n) else 1; nb = time.time() + 0.25
            d.write(pr.EP_OUT, pr.frame(0x4E, bytes([0, 4, 0xFF, 0, 0, n & 255, (n >> 8) & 255, n & 255, 80])))
        g = rd.next_frame(time.monotonic() + 0.05)
        if not g: continue
        mid, p = g
        if mid in (0x4E, 0x4F, 0x50) and len(p) >= 9:
            rx.append([round(time.time(), 4), mid, bytes(p[1:9]).hex(), av.extended_fields(p).get("rssi_dbm")])
            if mode == "master" and inflight is None and a == "acked":
                k = len(sends); inflight = k
                d.write(pr.EP_OUT, pr.frame(0x4F, bytes([0, 0x46, k & 255, k >> 8, 0xFF, 0xFF, 0x80, 0, 1])))
            elif mode == "master" and a == "bcast" and len(rx) % 4 == 0:
                d.write(pr.EP_OUT, pr.frame(0x4E, bytes([0, 0x10, len(rx) & 255, 0, 0, 0, 0, 0, 0])))
        elif mid == 0x40 and len(p) >= 3 and p[1] == 1:
            ev[p[2]] += 1
            if p[2] in (w.EVENT_TRANSFER_TX_COMPLETED, w.EVENT_TRANSFER_TX_FAILED) and inflight is not None:
                sends.append([inflight, int(p[2] == w.EVENT_TRANSFER_TX_COMPLETED)]); inflight = None
    tail = pb.halt(); lines = [l for _, l in pb.lines] ; pb.stop = True
    pr.reset_stack(d, rd); pr.close_device(d)
    log.update(events={hex(k): v for k, v in ev.items()}, stock_rx=rx, sends=sends, pb_tail=tail)
    print("stock events:", log["events"])
    print("stock heard frames:", len(rx), collections.Counter(m for _, m, _, _ in rx))
    if sends: print("stock acked sends: %d ok of %d" % (sum(o for _, o in sends), len(sends)))
    print("pb summary:", [l for l in tail if "=" in l][-1:] or tail[-3:])
    return log

if __name__ == "__main__":
    m = sys.argv[1]
    if m == "load":
        pb = Pb(sys.argv[2]); load(pb, sys.argv[3]); time.sleep(0.5); print(pb.cmd("s", 0.8)); pb.stop = True
    else:
        out = run(m, sys.argv[2], sys.argv[3], float(sys.argv[4]), *(sys.argv[5:7] + ["", ""])[:2])
        fn = time.strftime("run_%H%M%S_") + m + ".json"; json.dump(out, open(fn, "w")); print("saved", fn)
