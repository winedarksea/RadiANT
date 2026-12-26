"""pair.py <secs> [nopair|reconnect|unpair]: connect to OUR trainer, pair (Just Works), use it, stay."""
import sys,time,asyncio
sys.path.insert(0,r"C:\wt_enc\build\bench")
from two import *
from bleak import BleakScanner, BleakClient
A="D2:41:44:52:9D:56"; U=lambda x:"0000%04x-0000-1000-8000-00805f9b34fb"%x
SECS=float(sys.argv[1]); how=sys.argv[2] if len(sys.argv)>2 else "pair"
async def main():
    c=ch(); T0=time.time(); say=lambda *a: print("%6.2f"%(time.time()-T0),*a,flush=True); gone=[]; got=[]; ind=asyncio.Queue()
    try:
        d=await BleakScanner.find_device_by_address(A,timeout=15); say("found",d)
        if not d: say(c.cmd("B",.4)); return
        async with BleakClient(d,timeout=25,disconnected_callback=lambda _:(gone.append(1),say("DISCONNECTED"))) as k:
            say("connected"); c.cmd("Z",.05)
            if how=="pair":
                t=time.time(); r=await k.pair(); say("paired",r,"in %.2f s"%(time.time()-t))
            if how=="unpair": say("unpair",await k.unpair()); return
            await k.start_notify(U(0x2AD2),lambda _,b:got.append((time.time(),bytes(b))))
            await k.start_notify(U(0x2AD9),lambda _,b:ind.put_nowait(bytes(b)))
            say(c.cmd("K",.3))
            ms=[]
            async def cp(*b):
                t=time.time(); await k.write_gatt_char(U(0x2AD9),bytes(b),response=True); r=await asyncio.wait_for(ind.get(),10); ms.append(1000*(time.time()-t)); assert r[2]==1,r.hex()
            await cp(0); t=time.time(); w=100
            while time.time()-t<SECS and not gone:
                w=100+(w-93)%400; await cp(5,w&255,w>>8); await asyncio.sleep(1)
            T=time.time()-got[0][0]
            say("commands %d, ms mean %.0f max %.0f; values %d in %.0f s, longest gap %.2f"%(len(ms),sum(ms)/len(ms),max(ms),len(got),T,max(b[0]-a[0] for a,b in zip(got,got[1:]))))
            say(c.cmd("K",.3)); say(c.cmd("B",.3))
    except Exception as e: say("ERR",type(e).__name__,e)
    await asyncio.sleep(1); say(c.cmd("K",.3)); say(c.cmd("B",.4)); say(c.cmd("C",.4)); c.close()
asyncio.run(main())
