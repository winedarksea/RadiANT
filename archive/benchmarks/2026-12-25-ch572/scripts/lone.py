from two import *
import re,sys
c=ch(); c.cmd("A 0",.3); c.cmd("T",.3); out=[]; tot=0; n=0
t0=time.time()
while time.time()-t0<50:
    time.sleep(1.6)
    for l in c.cmd("T",.12):
        if re.match(r"-?\d+[BRL]",l):
            ev=[(int(a),b,int(s,16)) for a,b,s in re.findall(r"(-?\d+)([BRL])([0-9a-f]+)/",l)]
            last=None
            for t,w,s in ev:
                if s&16: last=t; n+=1
                if s&1: out.append(None if last is None else t-last)
                if s not in (16,4): print("sta",hex(s),"since frame",None if last is None else t-last)
print("frames",n,"lone",len(out),sorted(x for x in out if x is not None)); c.close()
