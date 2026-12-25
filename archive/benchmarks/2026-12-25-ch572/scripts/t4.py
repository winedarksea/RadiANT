"""RSSI at the CH572 against the 5340's power levels, then the 5340's reception per modulation setting."""
import sys, time, subprocess, collections
from two import *
sys.path[:0]=[r"C:\wt_ch572\tools"]
import ant_probe as pr, ant_verify as av
c=ch()
for x in ["k 0 2","k 1 1","k 2 0","k 3 0","k 4 1"]: c.cmd(x,.05)
for lvl in (0,1,2,3):
    p=subprocess.Popen([sys.executable,r"C:\wt_ch572\tools\ant_sim.py","--profile","heart-rate","--port","COM5","--device-number","40277","--trans-type","1","--seconds","30","--tx-power",str(lvl),"-q"],stdout=subprocess.DEVNULL,stderr=subprocess.STDOUT)
    time.sleep(2.2); n=c.mark(); c.cmd("r 4000 5 57"); time.sleep(4.2)
    f=[x.split() for x in c.since(n) if x.startswith("f ")]; r=[int(x[3]) for x in f if x[2]=="ok"]
    print("level",lvl,"ok",len(r),"rssi",round(sum(r)/len(r),1) if r else None); p.kill(); p.wait(); time.sleep(.3)
KEY=bytes([0xB9,0xA5,0x21,0xFB,0xBD,0x72,0xC3,0x45])
d=pr.open_device(False,port="COM5",baud=115200); rd=pr.FrameReader(d); pr.reset_stack(d,rd) or pr.reset_stack(d,rd)
import io, contextlib
with contextlib.redirect_stdout(io.StringIO()):
    av.command(d,rd,0x46,bytes([0])+KEY,"key"); av.enable_extended_messages(d,rd)
    for m,p,n in [(0x42,bytes([0,0,0]),"a"),(0x51,bytes([0,40277&255,40277>>8,0x78,1]),"i"),(0x45,bytes([0,57]),"f"),(0x43,bytes([0,8070&255,8070>>8]),"p"),(0x44,bytes([0,0xFF]),"s"),(0x4B,bytes([0]),"o")]: av.command(d,rd,m,p,n)
for mi in (2,1,0,2,1,0):
    c.cmd("k 0 %d"%mi,.05); c.cmd("t 20 246277 75 57",.02); e=time.time()+5.4; r=[]
    while time.time()<e:
        g=rd.next_frame(time.monotonic()+.05)
        if g and g[0]==0x4E: r.append(av.extended_fields(g[1]).get("rssi_dbm") or 0)
    print("mod",mi,"heard",len(r),"of 20, rssi",round(sum(r)/len(r),1) if r else None)
pr.reset_stack(d,rd); c.close()
