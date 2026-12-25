"""Two consoles at once: the CH572 (by USB serial) and the nRF5340 DK's two VCOMs."""
import sys, time, threading, serial
sys.path.insert(0, r"C:\wt_ch572\radiant\port\ch572")
import flash
class Con:
    def __init__(s, port, baud=115200, name=""):
        s.p = serial.Serial(port, baud, timeout=0.05); s.p.dtr = True; s.lines = []; s.name = name
        s.run = True; s.t = threading.Thread(target=s._rd, daemon=True); s.t.start()
    def _rd(s):
        buf = b""
        while s.run:
            try: d = s.p.read(4096)
            except Exception as e: s.lines.append((time.time(), "ERR %s" % e)); return
            buf += d
            while b"\n" in buf:
                l, buf = buf.split(b"\n", 1); s.lines.append((time.time(), l.decode(errors="replace").strip()))
    def cmd(s, l, wait=0.15):
        n = len(s.lines); s.p.write(l.encode() + b"\r"); time.sleep(wait); return [x[1] for x in s.lines[n:]]
    def mark(s): return len(s.lines)
    def since(s, n): return [x[1] for x in s.lines[n:]]
    def close(s): s.run = False; s.t.join(1); s.p.close()
def ch(): return Con(flash.wait_console(True, 5), name="ch")
