"""cmdble.py <pairs> <secs> [first]: heart rate #40277 asked for a page in EVERY slot by the 5340, in turn without and with a
BLE link to the PC. Per window: requests acknowledged, frames missed, BLE values and gaps, the chip's own counters."""
import sys,time,asyncio,threading,collections,io,contextlib,re
sys.path[:0]=[r"C:\wt_ch572\tools"]
import ant_probe as pr, ant_verify as av
from two import *
from bleak import BleakScanner, BleakClient
PAIRS,SECS=int(sys.argv[1]),float(sys.argv[2]); A="D2:41:44:52:9D:56"; DEV,PER=40278,8192
c=ch(); d=pr.open_device(False,port="COM5",baud=115200); rd=pr.FrameReader(d)
with contextlib.redirect_stdout(io.StringIO()):
    assert pr.reset_stack(d,rd) or pr.reset_stack(d,rd)
    for m,p in [(0x46,bytes([0,0xB9,0xA5,0x21,0xFB,0xBD,0x72,0xC3,0x45])),(0x42,bytes([0,0,0])),(0x51,bytes([0,DEV&255,DEV>>8,0x11,5])),(0x45,bytes([0,57])),(0x43,bytes([0,PER&255,PER>>8])),(0x44,bytes([0,0xFF])),(0x4B,bytes([0]))]: assert av.command(d,rd,m,p,"x"),hex(m)
S=collections.Counter(); run=True; ask=False; busy=False; log=[]
def ant():
    global busy
    i=0
    while run:
        g=rd.next_frame(time.monotonic()+0.05)
        if g and g[0] in(0x4E,0x4F) and g[1][0]==0:
            S["rx"]+=1
        elif g and g[0]==0x40 and g[1][1]==1:
            e=g[1][2]
            if e==5: S["ok"]+=1; busy=False
            elif e==6: S["fail"]+=1; busy=False
            else: S[{2:"miss",8:"lost"}.get(e,hex(e))]+=1
            log.append((time.time(),e))
        if ask and not busy:
            i+=1; busy=True; S["sent"]+=1
            d.write(pr.EP_OUT,pr.frame(0x4F,bytes([0,70,255,255,255,255,1,(16,25,17,80)[i%4],1])))
threading.Thread(target=ant,daemon=True).start()
tot={0:collections.Counter(),1:collections.Counter()}
async def window(on,got,gone):
    global ask
    c.cmd("Z",.05); c.cmd("z",.05); g0=len(got); S.clear(); t0=time.time(); ask=True
    while time.time()-t0<SECS and not gone: await asyncio.sleep(.1)
    ask=False; T=time.time()-t0; await asyncio.sleep(.6)
    s=dict(S); v=got[g0:]; gap=max([b-a for a,b in zip(v,v[1:])] or [0]); b=" ".join(c.cmd("B",.3)); st=" ".join(c.cmd("s",.4))
    f=lambda k,x=b:(re.search(k+r" (\S+)",x) or [0,"?"])[1]
    print("%s BLE %d: acked %d of %d = %.1f %% | frames %d missed %d lost %d"%(time.strftime("%T"),on,s.get("ok",0),s.get("sent",0),100*s.get("ok",0)/max(1,s.get("sent",0)),s.get("rx",0),s.get("miss",0),s.get("lost",0)),end="")
    if on: print(" | values %d of %.0f gap %.2f %s| events %s heard %s missed %s skipped %s late %s stolen %s dropped %s stale %s off %s"%(len(v),T,gap,"DISCONNECTED " if gone else "",*[f(k) for k in("events","heard","missed","skipped","late","stolen","dropped","stale","off")]),end="")
    print(" | chip: requests %s time left min %s mean %s late %s poll %s loop %s"%(f("requests",st),f("min",st),re.search(r"mean (-?\d+) us",st)[1] if re.search(r"mean (-?\d+) us",st) else "?",f("late",st),f("poll",st),f("loop",st)),flush=True)
    for k,x in s.items(): tot[on][k]+=x
    tot[on]["values"]+=len(v); tot[on]["due"]+=int(T)
async def main():
    for r in range(PAIRS):
        for on in ((0,1) if r%2==0 else (1,0)):
            c.cmd("A %d"%on); await asyncio.sleep(1)
            if not on: await window(0,[],[]); continue
            got=[]; gone=[]; dv=await BleakScanner.find_device_by_address(A,timeout=15)
            async with BleakClient(dv or A,timeout=25,disconnected_callback=lambda _:gone.append(1)) as k:
                await k.start_notify("00002ad2-0000-1000-8000-00805f9b34fb",lambda _,b:got.append(time.time()))
                from winrt.windows.devices.bluetooth import BluetoothLEPreferredConnectionParameters as P
                rq=k._backend._requester.request_preferred_connection_parameters(P.throughput_optimized)
                await asyncio.sleep(4); print("   ",re.search("interval \\d+ us"," ".join(c.cmd("B",.3)))[0],rq.status)
                await window(1,got,gone)
    for on in 0,1: t=tot[on]; print("TOTAL BLE %d: acked %d of %d = %.2f %%, frames missed %d of %d, values %d of %d"%(on,t["ok"],t["sent"],100*t["ok"]/max(1,t["sent"]),t["miss"],t["rx"]+t["miss"],t["values"],t["due"] if on else 0))
try: asyncio.run(main())
except Exception as e: print("ERR",type(e).__name__,e); print("\n".join(c.cmd("B",.3)+c.cmd("s",.4)))
run=False; time.sleep(.2)
with contextlib.redirect_stdout(io.StringIO()): av.command(d,rd,0x4C,bytes([0]),"close")
c.close()
