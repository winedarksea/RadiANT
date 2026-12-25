"""RadiANT and BLE from one CH572 radio: both.py <secs> <ble 0|1>: 5340 receives the HR, the PC holds the BLE link."""
import sys, time, asyncio, threading, collections
sys.path[:0]=[r"C:\wt_ch572\tools"]
import ant_probe as pr, ant_verify as av, ant_wire as w
from two import *
from bleak import BleakScanner, BleakClient
secs=float(sys.argv[1]); BLE=sys.argv[2]=="1"; A="D2:41:44:52:05:72"
DEV,TYPE,PER=40277,0x78,8070; KEY=bytes([0xB9,0xA5,0x21,0xFB,0xBD,0x72,0xC3,0x45])
c=ch(); d=pr.open_device(False,port="COM5",baud=115200); rd=pr.FrameReader(d)
assert pr.reset_stack(d,rd) or pr.reset_stack(d,rd)
for m,p,n in [(0x46,bytes([0])+KEY,"key"),(0x42,bytes([0,0,0]),"assign"),(0x51,bytes([0,DEV&255,DEV>>8,TYPE,0]),"id"),(0x45,bytes([0,57]),"freq"),(0x43,bytes([0,PER&255,PER>>8]),"period"),(0x44,bytes([0,0xFF]),"search"),(0x4B,bytes([0]),"open")]:
    assert av.command(d,rd,m,p,n),n
rx=[]; ev=collections.Counter(); run=True
def ant():
    while run:
        g=rd.next_frame(time.monotonic()+0.05)
        if g and g[0]==0x4E: rx.append(time.time())
        elif g and g[0]==0x40 and g[1][1]==1: ev[hex(g[1][2])]+=1
th=threading.Thread(target=ant,daemon=True); th.start()
def report(name,t0,t1,s0,s1,got,gone):
    sl=(t1-t0)*32768/PER; n=sum(t0<=t<t1 for t in rx)
    print("%s: %.0f s, RadiANT received %d of %.0f = %.1f %%"%(name,t1-t0,n,sl,100*n/sl), dict(ev), "| BLE values",len(got),"longest gap %.2f"%max([b-a for a,b in zip(got,got[1:])] or [0]),"disconnected" if gone else "",flush=True)
async def main():
    c.cmd("A %d"%BLE); await asyncio.sleep(3)
    t=time.time()
    while not rx and time.time()-t<15: await asyncio.sleep(.1)
    got=[]; gone=[]
    async def window():
        c.cmd("Z",.05); c.cmd("z",.05); ev.clear(); t0=time.time(); g0=len(got)
        
        nt=time.time()+10
        while time.time()-t0<secs and not gone:
            await asyncio.sleep(.2)
            if time.time()>nt:
                nt=time.time()+15; r=[l for l in c.cmd("T",.15) if l]
                if any("why 1" in l or "why 2" in l for l in r) or time.time()-t0<30: print("%s +%.0f s"%(time.strftime("%H:%M:%S"),time.time()-t0),"\n".join(r),flush=True)
        report("with BLE" if BLE else "alone",t0,time.time(),0,0,got[g0:],gone)
    if BLE:
        dv=await BleakScanner.find_device_by_address(A,timeout=15); print("found",dv)
        async with BleakClient(dv,timeout=25,disconnected_callback=lambda _:gone.append(1)) as k:
            print("feature",(await k.read_gatt_char("00002acc-0000-1000-8000-00805f9b34fb")).hex())
            await k.start_notify("00002ad2-0000-1000-8000-00805f9b34fb",lambda _,b:got.append(time.time()))
            await window(); print("\n".join(c.cmd("B",.3)+c.cmd("T",.2)))
    else: await window()
    print("\n".join(c.cmd("s",.4)))
try: asyncio.run(main())
except Exception as e:
    print("ERR",type(e).__name__,e)
    try: print("\n".join(c.cmd("B",.3)+c.cmd("s",.4)))
    except Exception as e: print("port lost")
run=False; th.join(1); av.command(d,rd,0x4C,bytes([0]),"close"); c.close()
