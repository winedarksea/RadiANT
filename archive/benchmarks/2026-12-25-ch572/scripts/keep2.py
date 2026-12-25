from two import *
import re, sys
def st(c): return "\n".join(c.cmd("s",.4))
def rst(c):
    c.run=False
    try: c.p.write(b"R\r"); time.sleep(.1); c.p.close()
    except Exception: pass
    time.sleep(3); return ch()
c=ch(); ok=0
for w in map(float,sys.argv[1:]):
    c.cmd("p",.3); m=re.search(r"mode (\d+)",st(c)).group(1); time.sleep(w); c=rst(c); n=re.search(r"mode (\d+)",st(c)).group(1); print("wait %.0f s: set %s, after reset %s %s"%(w,m,n,"KEPT" if m==n else "LOST"),flush=True)
c.close()
