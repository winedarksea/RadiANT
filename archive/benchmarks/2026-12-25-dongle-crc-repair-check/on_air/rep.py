"""rep.py <secs> <level> <period counts> <feather serial> <out.json>: 5340 (COM5) sends a simple strap at 16 Hz, weak; the Feather dongle (repair on) and the
Garmin 006 receive. Every payload is known: beat time and count number it, so a wrong repaired one shows."""
import sys,time,collections,json,threading
import os; sys.path[:0]=[os.path.join(os.path.dirname(os.path.abspath(__file__)),*[".."]*4,"tools")]
import ant_probe as pr, ant_verify as av, ant_diag as dg
KEY=bytes([0xB9,0xA5,0x21,0xFB,0xBD,0x72,0xC3,0x45]); DEV=21202
secs,lvl,PER=float(sys.argv[1]),int(sys.argv[2]),int(sys.argv[3]); FSER=sys.argv[4]
def pay(n):  # a new beat every 4th message, as a strap repeats itself; the toggle bit every 4
    b=n//4; return bytes([0x80 if (n//4)&1 else 0,255,255,255,b*997&255,b*997>>8&255,b&255,60+b//64%40])
def st(d):
    rd=pr.FrameReader(d); assert pr.reset_stack(d,rd) or pr.reset_stack(d,rd)
    assert av.command(d,rd,0x46,bytes([0])+KEY,"key"); return rd
def opn(d,rd,m):
    s=[(0x42,bytes([0,0x10 if m else 0,0]),"assign"),(0x51,bytes([0,DEV&255,DEV>>8,0x78,1]),"id"),(0x45,bytes([0,57]),"freq"),(0x43,bytes([0,PER&255,PER>>8]),"period")]
    s.append((0x60,bytes([0,0x80,lvl]) if lvl>5 else bytes([0,lvl]),"power") if m else (0x44,bytes([0,0xFF]),"search"))
    for a,b,c in s+[(0x4B,bytes([0]),"open")]: assert av.command(d,rd,a,b,c),c
def diag(d,rd):
    out={}
    for p in (10,13):
        d.write(pr.EP_OUT,pr.frame(0x4D,bytes([p,0xF7]))); e=time.time()+1
        while time.time()<e:
            f=rd.next_frame(time.monotonic()+.05)
            if f and f[0]==0xF7 and f[1][0]==p:
                import struct; out.update(zip(dg.PAGES[p][1],struct.unpack("<8I",bytes(f[1][4:36])))); break
    return {k:v for k,v in out.items() if "crc" in k}
t=pr.open_device(False,port="COM5",baud=115200); g=pr.open_device(False,serial="006"); f=pr.open_device(False,serial=FSER)
rt,rg,rf=st(t),st(g),st(f); d0=diag(f,rf); print("before",d0)
sent=set(); opn(t,rt,True); opn(f,rf,False); opn(g,rg,False); stop=False; rx={"feather":[], "garmin":[]}; ev={k:collections.Counter() for k in rx}
def listen(k,r):
    while not stop:
        q=r.next_frame(time.monotonic()+.1)
        if q and q[0]==0x4E: rx[k].append((time.time(),bytes(q[1][1:9])))
        elif q and q[0]==0x40 and q[1][1]==1: ev[k][q[1][2]]+=1
T=[threading.Thread(target=listen,args=a) for a in (("feather",rf),("garmin",rg))]; [x.start() for x in T]
n=0; e=time.time()+secs; hist=[]
while time.time()<e:
    q=rt.next_frame(time.monotonic()+.05)
    if q and q[0]==0x40 and q[1][1]==1 and q[1][2]==3:
        n+=1; p=pay(n); hist.append((time.time(),p)); t.write(pr.EP_OUT,pr.frame(0x4E,bytes([0])+p))
stop=True; [x.join() for x in T]; d1=diag(f,rf); d={k:(d1[k]-d0.get(k,0))&0xFFFFFFFF for k in d1}
import bisect; ht=[a for a,_ in hist]
def wrong(k):
    w=[]
    for ts,p in rx[k]:
        i=bisect.bisect(ht,ts); 
        if i<4 : continue
        if p not in {x for _,x in hist[max(0,i-8):i+3]}: w.append((round(ts-ht[0],2),p.hex(),hist[max(0,i-2)][1].hex()))
    return w
print("SENT",n,"counters",d)
for k in rx: w=wrong(k); print("RESULT %s heard %d of %d (%.1f %%), events %s, wrong payloads %d %s"%(k,len(rx[k]),n,100*len(rx[k])/max(n,1),dict(ev[k]),len(w),w[:10]))
json.dump({"sent":[(a,b.hex()) for a,b in hist],"rx":{k:[(a,b.hex()) for a,b in v] for k,v in rx.items()},"counters":d},open(sys.argv[5],"w"))
for x,r in ((t,rt),(g,rg),(f,rf)): pr.reset_stack(x,r); pr.close_device(x)
