"""both4.py <minutes>: trainer #40278 commanded from both sides at once. Turns of 30 s: BLE in control (a target every 5 s
over FTMS; FE-C commands must be answered REJECTED, and page 25 show the BLE target), then FE-C in control after a Reset
(its targets must be answered PASS and reach BLE as status 0x08 and in the bike data). Commands go out all the time."""
import sys,time,asyncio,threading,collections,io,contextlib,re
sys.path[:0]=[r"C:\wt_ch572\tools"]
import ant_probe as pr, ant_verify as av
from two import *
from bleak import BleakScanner, BleakClient
import statistics
MIN=float(sys.argv[1]); ENC="enc" in sys.argv; TOL="tol" in sys.argv; err=[]; series=[]
def near(p,w):
    if p is None: return False
    if TOL: err.append(p-w); return abs(p-w)<=max(40,w*.25)
    return p==w
MIN=MIN; A="D2:41:44:52:9D:56"; DEV=40278
U=lambda x:"0000%04x-0000-1000-8000-00805f9b34fb"%x
c=ch(); d=pr.open_device(False,port="COM5",baud=115200); rd=pr.FrameReader(d); q=io.StringIO()
with contextlib.redirect_stdout(q):
    assert pr.reset_stack(d,rd) or pr.reset_stack(d,rd)
    for m,p in [(0x46,bytes([0,0xB9,0xA5,0x21,0xFB,0xBD,0x72,0xC3,0x45])),(0x42,bytes([0,0,0])),(0x51,bytes([0,DEV&255,DEV>>8,0x11,5])),(0x45,bytes([0,57])),(0x43,bytes([0,0,32])),(0x44,bytes([0,0xFF])),(0x4B,bytes([0]))]: assert av.command(d,rd,m,p,"x"),hex(m)
N=collections.Counter(); bad=[]; run=True; mode=None; power=None; fec_w=300; ble_status=[]; ble_power=None
def note(s): bad.append(time.strftime("%T ")+s); print("!!",bad[-1],flush=True)
def ant():
    global power,fec_w
    st={"ack":None,"p71":None}
    def pump(secs,key):
        global power
        e=time.monotonic()+secs; st[key]=None
        while time.monotonic()<e and run:
            g=rd.next_frame(time.monotonic()+.05)
            if not g: continue
            if g[0] in(0x4E,0x4F) and g[1][0]==0:
                N["pages"]+=1; b=bytes(g[1][1:9])
                if b[0]==25: power=(b[5]|(b[6]&15)<<8); series.append((time.time(),power,b[2]))
                if b[0]==71: st["p71"]=b
            elif g[0]==0x40 and g[1][1]==1:
                N["miss"]+=g[1][2]==2; N["lost"]+=g[1][2]==8
                if g[1][2] in(5,6): st["ack"]=g[1][2]==5
            if key and st[key] is not None: return st[key]
        return st[key] if key else None
    def send(b): d.write(pr.EP_OUT,pr.frame(0x4F,bytes([0])+bytes(b))); return pump(2,"ack")
    while run:
        m=mode
        if m is None: pump(.1,None) if False else pump(.1,"ack"); continue
        w=100+(fec_w-99)%500 if m=="ant" else 700; fec_w=w if m=="ant" else fec_w
        q4=w*4; N["fec "+m]+=1
        a=send([49,255,255,255,255,255,q4&255,q4>>8]); N["fec acked "+m]+=a is True
        if a:
            r=False
            for _ in range(4): 
                if send([70,255,255,255,255,2,71,1]):
                    b=pump(3,"p71")
                    if b: r=True; break
            if mode!=m or time.time()-turn<1.0: continue
            want=0 if m=="ant" else 3
            if not r: N["no page 71 "+m]+=1
            elif b[1]==49 and b[3]==want and b[6]==(q4&255) and b[7]==q4>>8: N["right "+m]+=1
            else: note("%s: page 71 %s for %d W"%(m,b.hex(),w))
        pump(.3 if m=="ble" else 2.0,"none")
turn=0.; P=[0]*5
async def main():
    global mode,turn,run,ble_power
    vals=[]; ind=asyncio.Queue(); gone=[]
    dv=await BleakScanner.find_device_by_address(A,timeout=20)
    async with BleakClient(dv or A,timeout=25,disconnected_callback=lambda _:gone.append(time.time())) as k:
        def data(_,b):
            global ble_power
            vals.append(time.time()); ble_power=b[9]|b[10]<<8 if False else int.from_bytes(b[11:13],"little")
        if ENC: await k.pair(protection_level=1); print(time.strftime("%T"),"paired",flush=True)
        await k.start_notify(U(0x2AD2),data)
        await k.start_notify(U(0x2ADA),lambda _,b:ble_status.append(bytes(b)))
        await k.start_notify(U(0x2AD9),lambda _,b:ind.put_nowait(bytes(b)))
        async def cp(*b):
            t=time.time(); N["cp"]+=1
            await k.write_gatt_char(U(0x2AD9),bytes(b),response=True)
            r=await asyncio.wait_for(ind.get(),10); N["cp ms"]+=int(1000*(time.time()-t))
            if r[:2]!=bytes([0x80,b[0]]) or r[2]!=1: note("FTMS %s -> %s"%(bytes(b).hex(),r.hex()))
        threading.Thread(target=ant,daemon=True).start()
        c.cmd("Z",.05); c.cmd("z",.05); end=time.time()+60*MIN; w=150; i=0; T0=time.time(); told=T0
        while time.time()<end and not gone:
            await cp(0); turn=time.time(); mode="ble"
            for _ in range(6):
                w=100+(w-93)%400; await cp(5,w&255,w>>8); await asyncio.sleep(5)
                N["ble targets"]+=1
                if near(power,w): N["seen in page 25"]+=1
                else: note("page 25 says %s, BLE set %d"%(power,w))
            await cp(1); turn=time.time(); mode="ant"; ble_status.clear(); await asyncio.sleep(27)
            f=fec_w
            for _ in range(20):
                s=[x for x in ble_status if x[0]==8]
                if s and int.from_bytes(s[-1][1:3],"little")==(fec_w if TOL else ble_power) and near(ble_power,fec_w): break
                await asyncio.sleep(.2)
            N["ant turns"]+=1
            if s and int.from_bytes(s[-1][1:3],"little")==(fec_w if TOL else ble_power) and near(ble_power,fec_w): N["seen over BLE"]+=1
            else: note("BLE status %s, data %s W, FE-C set %d"%(s[-1].hex() if s else None,ble_power,f))
            a0=N["fec acked ble"]+N["fec acked ant"]; s0=N["fec ble"]+N["fec ant"]; print("%s fec acked %d of %d, pages %d missed %d, values %d"%(time.strftime("%T"),a0-P[0],s0-P[1],N["pages"]-P[2],N["miss"]-P[3],len(vals)-P[4]),flush=True); P[:]=[a0,s0,N["pages"],N["miss"],len(vals)]
        mode=None; T=time.time()-T0; gap=max(b-a for a,b in zip(vals,vals[1:]))
        print("%s %.0f s %s"%(time.strftime("%T"),T,"DISCONNECTED" if gone else "held")); print(dict(N)); print("values %d, longest gap %.2f s, statuses, problems %d"%(len(vals),gap,len(bad)))
        print("\n".join(c.cmd("C",.4)+c.cmd("B",.4)+c.cmd("s",.6)))
        if ENC: print("unpair",await k.unpair())
        if err: print("power minus target: mean %.1f sd %.1f min %d max %d of %d"%(statistics.mean(err),statistics.pstdev(err),min(err),max(err),len(err)))
        open("series.txt","w").write("\n".join("%.2f %d %d"%(a-T0,p,q) for a,p,q in series))
try: asyncio.run(main())
except Exception as e: print("ERR",type(e).__name__,e,dict(N)); print("\n".join(c.cmd("B",.4)+c.cmd("s",.6)))
run=False; time.sleep(.3)
with contextlib.redirect_stdout(q): av.command(d,rd,0x4C,bytes([0]),"close")
c.close()
