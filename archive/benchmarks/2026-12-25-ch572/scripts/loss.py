"""loss.py <secs> <out.csv>: heart rate from the CH572 (BLE state left as is) on the 5340, one line per frame/event with RSSI."""
import sys,time,collections
sys.path[:0]=[r"C:\wt_ch572\tools"]
import ant_probe as pr, ant_verify as av
secs=float(sys.argv[1]); out=open(sys.argv[2],"w",newline="\n")
DEV,TYPE,PER=40277,0x78,8070; KEY=bytes([0xB9,0xA5,0x21,0xFB,0xBD,0x72,0xC3,0x45])
d=pr.open_device(False,port="COM5",baud=115200); rd=pr.FrameReader(d)
assert pr.reset_stack(d,rd) or pr.reset_stack(d,rd)
print("ext",av.command(d,rd,0x6E,bytes([0,0xE0]),"ext"))
for m,p,n in [(0x46,bytes([0])+KEY,"key"),(0x42,bytes([0,0,0]),"assign"),(0x51,bytes([0,DEV&255,DEV>>8,TYPE,0]),"id"),(0x45,bytes([0,57]),"freq"),(0x43,bytes([0,PER&255,PER>>8]),"period"),(0x44,bytes([0,0xFF]),"search"),(0x4B,bytes([0]),"open")]:
    assert av.command(d,rd,m,p,n),n
t0=time.time(); b=collections.defaultdict(lambda:[0,0,0,[]])
while time.time()-t0<secs:
    g=rd.next_frame(time.monotonic()+0.05)
    if not g: continue
    t=time.time()-t0; k=b[int(t//10)]
    if g[0]==0x4E:
        k[0]+=1; out.write("%.3f rx %s\n"%(t,bytes(g[1]).hex()))
        p=bytes(g[1])
        if len(p)>=17: k[3].append(int.from_bytes(p[15:16],"little",signed=True))
    elif g[0]==0x40 and g[1][1]==1:
        out.write("%.3f ev %02x\n"%(t,g[1][2])); k[1]+=g[1][2]==2; k[2]+=g[1][2]==8
av.command(d,rd,0x4C,bytes([0]),"close"); out.close()
n=sum(v[0] for v in b.values()); sl=secs*32768/PER
print("%s received %d of %.0f = %.1f %%"%(time.strftime("%T"),n,sl,100*n/sl))
print("per 10 s (rx/miss/lost/median rssi):"," ".join("%d/%d/%d/%s"%(v[0],v[1],v[2],sorted(v[3])[len(v[3])//2] if v[3] else "-") for i,v in sorted(b.items())))
