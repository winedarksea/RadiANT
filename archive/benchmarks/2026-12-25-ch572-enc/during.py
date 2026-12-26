"""during.py <pairings> [cut]: pair OUR trainer again and again while the nRF5340 (COM5) sends it FE-C targets without a
pause. Counts the commands sent, acknowledged and answered right (page 71) while a pairing runs. With "cut" the link is
closed at a random moment of each pairing instead, and the next connection must still work."""
import sys,time,asyncio,threading,collections,io,contextlib,random
sys.path[:0]=[r"C:\wt_enc\tools"]
import ant_probe as pr, ant_verify as av
from two import *
from bleak import BleakScanner, BleakClient
A="D2:41:44:52:9D:56"; DEV=40278; U=lambda x:"0000%04x-0000-1000-8000-00805f9b34fb"%x
CUT="cut" in sys.argv; c=ch(); d=pr.open_device(False,port="COM5",baud=115200); rd=pr.FrameReader(d); q=io.StringIO()
with contextlib.redirect_stdout(q):
    assert pr.reset_stack(d,rd) or pr.reset_stack(d,rd)
    for m,p in [(0x46,bytes([0,0xB9,0xA5,0x21,0xFB,0xBD,0x72,0xC3,0x45])),(0x42,bytes([0,0,0])),(0x51,bytes([0,DEV&255,DEV>>8,0x11,5])),(0x45,bytes([0,57])),(0x43,bytes([0,0,32])),(0x44,bytes([0,0xFF])),(0x4B,bytes([0]))]: assert av.command(d,rd,m,p,"x"),hex(m)
N=collections.Counter(); run=True; pairing=False; per=[]
def ant():
    st={}; w=300
    def pump(secs,key):
        e=time.monotonic()+secs; st[key]=None
        while time.monotonic()<e and run and st[key] is None:
            g=rd.next_frame(time.monotonic()+.05)
            if not g: continue
            if g[0] in(0x4E,0x4F) and g[1][0]==0:
                N["pages"+(" in pairing" if pairing else "")]+=1; b=bytes(g[1][1:9])
                if b[0]==71: st["p71"]=b
            elif g[0]==0x40 and g[1][1]==1:
                N["missed"+(" in pairing" if pairing else "")]+=g[1][2]==2
                if g[1][2] in(5,6): st["ack"]=g[1][2]==5
        return st[key]
    def send(b): d.write(pr.EP_OUT,pr.frame(0x4F,bytes([0])+bytes(b))); return pump(2,"ack")
    while run:
        w=100+(w-93)%400; q4=w*4; p0=pairing; a=send([49,255,255,255,255,255,q4&255,q4>>8]); k=" in pairing" if p0 and pairing else ""
        N["sent"+k]+=1; N["acked"+k]+=a is True
        if a:
            for _ in range(4):
                if send([70,255,255,255,255,2,71,1]):
                    b=pump(3,"p71")
                    if b: N["answered right"+k]+=b[1]==49 and b[3]==0 and b[6]==(q4&255) and b[7]==q4>>8; break
async def main():
    global pairing
    ok=0; secs=[]; cuts=0
    for i in range(int(sys.argv[1])):
        try:
            v=await BleakScanner.find_device_by_address(A,timeout=15)
            async with BleakClient(v or A,timeout=25) as k:
                t=time.time(); pairing=True
                if CUT:
                    j=asyncio.ensure_future(k.pair()); await asyncio.sleep(4.9*(i+random.random())/int(sys.argv[1])); at=time.time()-t; c.p.write(b'X\r'); pairing=False; cuts+=1
                    try: await asyncio.wait_for(j,30)
                    except BaseException as e: pass
                    await asyncio.sleep(.6); print("cut at %.2f s:"%at,"PC gave up after %.1f s"%(time.time()-t),c.cmd("K",.3)[-1:]); continue
                await k.pair(); pairing=False; secs.append(time.time()-t); await asyncio.sleep(.8); e=" ".join(c.cmd("K",.3)); ok+="encrypted 1" in e; e if "encrypted 1" in e else print("?",e); await k.unpair()
        except Exception as e: print(i,"ERR",type(e).__name__,e,c.cmd("K",.2),c.cmd("B",.3))
        pairing=False
        await asyncio.sleep(1.5)
    if CUT:
        v=await BleakScanner.find_device_by_address(A,timeout=15)
        async with BleakClient(v or A,timeout=25) as k:
            x=asyncio.Queue(); await k.start_notify(U(0x2AD9),lambda _,b:x.put_nowait(bytes(b))); await k.write_gatt_char(U(0x2AD9),b"\0",response=True); print("after the cuts, unencrypted control:",(await asyncio.wait_for(x.get(),5)).hex())
            await k.pair(); print("and a pairing:",c.cmd("K",.3)); await k.unpair()
    print("pairings %d ok, cut %d, seconds %s"%(ok,cuts," ".join("%.1f"%x for x in secs))); print(dict(N)); print("\n".join(c.cmd("C",.3)+c.cmd("B",.4)+c.cmd("K",.3)+c.cmd("s",.6)))
c.cmd("z",.1); th=threading.Thread(target=ant,daemon=True); th.start(); time.sleep(3)
try: asyncio.run(main())
finally:
    run=False; th.join(3)
    with contextlib.redirect_stdout(q): av.command(d,rd,0x4C,bytes([0]),"close")
    c.close()
