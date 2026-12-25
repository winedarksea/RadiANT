"""Radio block's registers on our board, idle: fresh BLE, again (what moves by itself), after a 2.4G tx, after BLE again."""
from two import *
R=list(range(0,0x400,64))+list(range(0x1000,0x1400,64))
def dump(c):
    m={}
    for a in R:
        for l in c.cmd("D %d"%a,.012 if 0 else .02) or c.cmd("D %d"%a,.1):
            if l.startswith("D "):
                f=l.split()[1:]; b=int(f[0],16)
                for i,v in enumerate(f[1:]): m[b+4*i]=int(v,16)
    return m
def snap(c,cmds,secs=1.5):
    for x in cmds: c.cmd(x,.05)
    time.sleep(secs); c.cmd("m 0",.05); c.cmd("a 0",.3); return dump(c)
if __name__=="__main__":
    c=ch(); S=[]
    S.append(("ble1",snap(c,["m 0","a 1"]))); S.append(("ble2",snap(c,["a 1"]))); S.append(("ble3",snap(c,["a 1"])))
    S.append(("mix",snap(c,["a 1","m 1"])))
    S.append(("bleA",snap(c,["a 1"]))); S.append(("bleB",snap(c,["a 1"])))
    print(len(S[0][1]),"words"); 
    for a in sorted(S[0][1]):
        v=[s[1].get(a) for s in S]
        stable=len(set(v[:3]))==1
        if len(set(v))>1: print("%08x"%a, " ".join("%08x"%(x if x is not None else 0xdeadbeef) for x in v), "<<< STICKS" if stable and v[4]==v[5]!=v[0] else "" if not stable else "changed")
    c.close()
