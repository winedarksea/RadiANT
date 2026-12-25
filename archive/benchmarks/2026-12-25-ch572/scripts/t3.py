"""One 5340 master, many receive settings: t3.py secs 'alen;knob;knob' ..."""
import time, subprocess, sys, collections
from two import *
secs=int(sys.argv[1]); per=8070/32768*1e6
base=["k 0 2","k 1 1","k 2 0","k 3 0","k 4 1","k 5 0"]
p = subprocess.Popen([sys.executable, r"C:\wt_ch572\tools\ant_sim.py","--profile","heart-rate","--port","COM5","--device-number","40277","--trans-type","1","--seconds",str((secs+2)*len(sys.argv)+10),"-q"],stdout=subprocess.DEVNULL,stderr=subprocess.STDOUT)
c=ch(); time.sleep(4)
for cfg in sys.argv[2:]:
    al,*k=cfg.split(";"); [c.cmd(x,.05) for x in base+k]
    n=c.mark(); c.cmd("r %d %s 57"%(secs*1000,al)); time.sleep(secs+.4); l=c.since(n)
    f=[x.split() for x in l if x.startswith("f ")]; ok=[x for x in f if x[2]=="ok"]; bad=[x for x in f if x[2]!="ok"]
    r=[int(x[3]) for x in ok]
    print("%-24s ok %d/%d bad %d rssi %s"%(cfg,len(ok),round(secs*1e6/per),len(bad),sum(r)/len(r) if r else None))
    if bad: print("    bad: "+"\n         ".join(" ".join(x[1:]) for x in bad[:3])+"\n    ok:  "+(" ".join(ok[0][1:]) if ok else ""))
p.kill(); c.close()
