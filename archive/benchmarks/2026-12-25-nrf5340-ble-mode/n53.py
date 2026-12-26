"""n53.py <label> <secs>: the 5340 (COM5) sends a heart rate, the Garmin 006 receives; loss and RSSI at two channel powers."""
import os,sys,time,collections,statistics
sys.path[:0]=[os.path.join(os.path.dirname(os.path.abspath(__file__)),*[".."]*3,"tools")]
import ant_probe as pr, ant_verify as av
KEY=bytes([0xB9,0xA5,0x21,0xFB,0xBD,0x72,0xC3,0x45]); DEV,PER=21201,8070
def st(d):
    rd=pr.FrameReader(d); assert pr.reset_stack(d,rd) or pr.reset_stack(d,rd)
    assert av.command(d,rd,0x46,bytes([0])+KEY,"key"); av.enable_extended_messages(d,rd); return rd
def opn(d,rd,m,lvl=None):
    s=[(0x42,bytes([0,0x10 if m else 0,0]),"assign"),(0x51,bytes([0,DEV&255,DEV>>8,0x78,1]),"id"),(0x45,bytes([0,57]),"freq"),(0x43,bytes([0,PER&255,PER>>8]),"period")]
    if m: s.append((0x60,bytes([0,lvl]),"power"))
    else: s.append((0x44,bytes([0,0xFF]),"search"))
    for a,b,c in s+[(0x4B,bytes([0]),"open")]: assert av.command(d,rd,a,b,c),c
lab,secs=sys.argv[1],float(sys.argv[2])
for lvl in (3,0):
    t=pr.open_device(False,port="COM5",baud=115200); g=pr.open_device(False,serial="006")
    rt=st(t); rg=st(g); opn(t,rt,True,lvl); opn(g,rg,False)
    n=0; rx=[]; rs=[]; ev=collections.Counter(); tx=0; t0=None; e=time.time()+15
    while time.time()<e:
        f=rt.next_frame(time.monotonic()+.01)
        if f and f[0]==0x40 and f[1][1]==1 and f[1][2]==3:
            n+=1; tx+=t0 is not None
            t.write(pr.EP_OUT,pr.frame(0x4E,bytes([0,0,255,255,n&255,n>>8&255,n*3&255,n&255,60+n%60])))
        f=rg.next_frame(time.monotonic()+.01)
        if f and f[0]==0x4E:
            if t0 is None: t0=time.time(); e=t0+secs; continue
            rx.append(1); r=av.extended_fields(f[1]).get("rssi_dbm"); rs+= [r] if r is not None else []
        elif f and f[0]==0x40 and f[1][1]==1: ev[f[1][2]]+=1
    sl=secs*32768/PER if t0 else 0
    print("RESULT %s level %d: heard %d of %.0f slots, loss %.1f %%, tx events %d, rssi median %s, events %s"%(lab,lvl,len(rx),sl,100*(1-len(rx)/sl) if sl else 100,tx,statistics.median(rs) if rs else None,dict(ev)),flush=True)
    for d,r in ((t,rt),(g,rg)): pr.reset_stack(d,r); pr.close_device(d)
