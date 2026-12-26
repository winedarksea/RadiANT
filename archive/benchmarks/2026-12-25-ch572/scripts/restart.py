import time,re
from two import *
c=ch(); t0=time.time()
def look(s,l):
    e=time.time()+s
    while time.time()<e:
        m=re.search(r"power (\d+) W cadence (\d+) speed (\d+)"," ".join(c.cmd("s",.45)))
        if m: out.append((round(time.time()-t0),int(m[1]),int(m[2])))
    print(l,out); out.clear()
out=[]; look(4,"riding"); c.cmd("c 0",.05); look(9,"stopped"); c.cmd("c 90",.05); look(20,"restarted"); print(c.cmd("C",.4)); c.close()
