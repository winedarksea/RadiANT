"""plog.py <out>: log the trainer's console every 3 s until the file plog.stop exists; at most 90 min."""
import sys,time,os
from two import *
c=ch(); f=open(sys.argv[1],"w",buffering=1); t0=time.time()
if os.path.exists("plog.stop"): os.remove("plog.stop")
n=len(c.lines)
while time.time()-t0<5400 and not os.path.exists("plog.stop"):
    c.cmd("s",.4); c.cmd("B",.4); c.cmd("C",.3)
    for l in c.lines[n:]: f.write(time.strftime("%T ")+str(l[1])+"\n")
    n=len(c.lines); time.sleep(1.9)
c.close()
