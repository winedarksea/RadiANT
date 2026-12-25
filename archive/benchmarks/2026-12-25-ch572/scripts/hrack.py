"""5340 dongle (COM5) as slave of the CH572's HR: page rate, then N acked page-70 requests."""
import sys, time, collections
sys.path[:0]=[r"C:\wt_ch572\tools"]
import ant_probe as pr, ant_verify as av, ant_wire as w
from two import *
N=int(sys.argv[1]) if len(sys.argv)>1 else 40; GAP=float(sys.argv[2]) if len(sys.argv)>2 else .5
DEV,TYPE,PER=40277,0x78,8070
KEY=bytes([0xB9,0xA5,0x21,0xFB,0xBD,0x72,0xC3,0x45])
c=ch(); c.cmd("z")
d=pr.open_device(False,port="COM5",baud=115200); rd=pr.FrameReader(d)
assert pr.reset_stack(d,rd) or pr.reset_stack(d,rd)
assert av.command(d,rd,0x46,bytes([0])+KEY,"key")
for m,p,n in [(0x42,bytes([0,0,0]),"assign"),(0x51,bytes([0,DEV&255,DEV>>8,TYPE,0]),"id"),(0x45,bytes([0,57]),"freq"),(0x43,bytes([0,PER&255,PER>>8]),"period"),(0x44,bytes([0,0xFF]),"search"),(0x4B,bytes([0]),"open")]:
    assert av.command(d,rd,m,p,n),n
t0=time.time(); pages=collections.Counter(); first=None; res=collections.Counter(); sent=0; infl=False; nxt=None; ev=collections.Counter(); ts=0
end=t0+15+N*(GAP+.5)
while time.time()<end and not (sent>=N and not infl and time.time()>nxt+1):
    if first and nxt and not infl and sent<N and time.time()>nxt:
        d.write(pr.EP_OUT, pr.frame(0x4F, bytes([0,70,0xFF,0xFF,0xFF,0xFF,2,80+sent%2,1]))); infl=True; sent+=1; ts=time.time()
    g=rd.next_frame(time.monotonic()+0.02)
    if infl and time.time()-ts>3: res["LOST"]+=1; infl=False; nxt=time.time()+GAP
    if not g: continue
    mid,p=g
    if mid in (0x4E,0x4F) and p[0]==0:
        pages[p[1]&0x7F]+=1
        if not first: first=time.time(); nxt=first+2
    elif mid==0x40 and p[0]==0 and p[1]==1:
        if p[2] in (w.EVENT_TRANSFER_TX_COMPLETED,w.EVENT_TRANSFER_TX_FAILED):
            res["OK" if p[2]==w.EVENT_TRANSFER_TX_COMPLETED else "FAIL"]+=1; infl=False; nxt=time.time()+GAP
        else: ev[p[2]]+=1
el=time.time()-(first or time.time())
print("first %.2f s, pages %d of ~%d, by number %s"%((first or 0)-t0, sum(pages.values()), el*32768/PER, dict(pages)))
print("acked: sent",sent,dict(res),"other events",{hex(k):v for k,v in ev.items()})
av.command(d,rd,0x4C,bytes([0]),"close")
print("\n".join(c.cmd("s",.4))); c.close()
