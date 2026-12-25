"""feclisten.py <secs>: listen to trainer #40278 on the 5340 without commanding it, ask once for pages 71, 54, 55, 51."""
import sys,time,io,contextlib
sys.path[:0]=[r"C:\wt_ch572\tools"]
import ant_probe as pr, ant_verify as av
q=io.StringIO(); d=pr.open_device(False,port="COM5",baud=115200); rd=pr.FrameReader(d)
with contextlib.redirect_stdout(q):
    assert pr.reset_stack(d,rd) or pr.reset_stack(d,rd)
    for m,p in [(0x46,bytes([0,0xB9,0xA5,0x21,0xFB,0xBD,0x72,0xC3,0x45])),(0x42,bytes([0,0,0])),(0x51,bytes([0,40278&255,40278>>8,0x11,5])),(0x45,bytes([0,57])),(0x43,bytes([0,0,32])),(0x44,bytes([0,0xFF])),(0x4B,bytes([0]))]: assert av.command(d,rd,m,p,"x")
seen={}; ask=[71,54,55,51]; t0=time.time(); nxt=t0+2
while time.time()-t0<float(sys.argv[1]):
    if ask and time.time()>nxt: d.write(pr.EP_OUT,pr.frame(0x4F,bytes([0,70,255,255,255,255,2,ask.pop(0),1]))); nxt=time.time()+4
    g=rd.next_frame(time.monotonic()+.05)
    if g and g[0] in(0x4E,0x4F): b=bytes(g[1][1:9]); seen[b[0]]=b
for k,v in sorted(seen.items()): print(k,v.hex(" "))
