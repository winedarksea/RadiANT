"""fec.py <n> [gap]: the CH572 trainer #40278 from the 5340: rotation, then n commands (48, 49, 51, 50 in turn), each
followed by a request for page 71, which must echo it. First-try acknowledgements only."""
import sys,time,collections
sys.path[:0]=[r"C:\wt_ch572\tools"]
import ant_probe as pr, ant_verify as av
N=int(sys.argv[1]); GAP=float(sys.argv[2]) if len(sys.argv)>2 else .05
DEV,TYPE,TT,PER=40278,0x11,5,8192; KEY=bytes([0xB9,0xA5,0x21,0xFB,0xBD,0x72,0xC3,0x45])
import io,contextlib
q=io.StringIO()
d=pr.open_device(False,port="COM5",baud=115200); rd=pr.FrameReader(d)
with contextlib.redirect_stdout(q):
    assert pr.reset_stack(d,rd) or pr.reset_stack(d,rd)
    for m,p in [(0x46,bytes([0])+KEY),(0x42,bytes([0,0,0])),(0x51,bytes([0,DEV&255,DEV>>8,TYPE,TT])),(0x45,bytes([0,57])),(0x43,bytes([0,PER&255,PER>>8])),(0x44,bytes([0,0xFF])),(0x4B,bytes([0]))]: assert av.command(d,rd,m,p,"x"),hex(m)
pages=collections.Counter(); last={}; ev=collections.Counter(); res=[]; t0=time.time()
def pump(secs,until=None):
    e=time.monotonic()+secs
    while time.monotonic()<e:
        g=rd.next_frame(time.monotonic()+.05)
        if not g: continue
        if g[0] in(0x4E,0x4F) and g[1][0]==0:
            b=bytes(g[1][1:9]); pages[b[0]]+=1; last[b[0]]=b
            if until=="page71" and b[0]==71: return b
        elif g[0]==0x40 and g[1][1]==1:
            ev[g[1][2]]+=1
            if until=="ack" and g[1][2] in(5,6): return g[1][2]==5
def send(b):
    d.write(pr.EP_OUT,pr.frame(0x4F,bytes([0])+bytes(b))); r=pump(2,"ack"); return r
pump(20 if N<20 else 5); print("rotation",dict(pages),"missed",ev[2]); [print(" page",k,v.hex()) for k,v in sorted(last.items())]
ok=rq=echo=0; bad=[]; lat=[]
for i in range(N):
    k=i%4
    c=[[48,255,255,255,255,255,255,(i*7)%200],[49,255,255,255,255,255,(600+i*4)&255,(600+i*4)>>8],
       [51,255,255,255,255,(20000+i*10)&255,(20000+i*10)>>8,255],[50,255,255,255,255,51,127,100]][k]
    a=send(c); ok+=a is True
    pump(GAP)
    r=send([70,255,255,255,255,2,71,1]); rq+=r is True
    if r:
        tp=time.time(); p=pump(5,"page71"); lat.append(time.time()-tp if p else 9)
        if p and a and p[1]==c[0] and p[3]==0 and p[4:]==bytes(c[4:]): echo+=1
        elif a: bad.append((i,p.hex() if p else None))
    pump(GAP)
heard=sum(pages.values())
print("%s commands %d of %d, requests %d of %d, page 71 right %d | pages heard %d missed %d (%.1f %%) lost %d in %.0f s"%(time.strftime("%T"),ok,N,rq,N,echo,heard,ev[2],100*ev[2]/max(1,heard+ev[2]),ev[8],time.time()-t0)); print(" wrong:",bad[:5],"| page 71 after s: median %.2f max %.2f"%(sorted(lat)[len(lat)//2],max(lat)))
with contextlib.redirect_stdout(q): av.command(d,rd,0x4C,bytes([0]),"close")
