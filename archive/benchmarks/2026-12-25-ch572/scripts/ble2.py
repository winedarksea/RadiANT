"""The PC as a BLE client: ble2.py <secs> [status every s]: connect, read, subscribe, stay."""
import sys, time, asyncio
from two import *
from bleak import BleakScanner, BleakClient
A="D2:41:44:52:05:72"
async def main():
    c=ch(); secs=float(sys.argv[1]); every=float(sys.argv[2]) if len(sys.argv)>2 else 10; c.cmd("a 1",.05); c.cmd("z",.05)
    T0=time.time(); say=lambda *a: print("%6.1f"%(time.time()-T0),*a,flush=True); gone=[]; got=[]
    try:
        d=await BleakScanner.find_device_by_address(A,timeout=10)
        say("found",d); assert d
        async with BleakClient(d,timeout=20,disconnected_callback=lambda _:(gone.append(time.time()),say("DISCONNECTED"))) as k:
            say("connected"); 
            for s in k.services:
                say(" service",s.uuid[:8],[x.uuid[4:8] for x in s.characteristics])
            say("feature",(await k.read_gatt_char("00002acc-0000-1000-8000-00805f9b34fb")).hex())
            await k.start_notify("00002ad2-0000-1000-8000-00805f9b34fb",lambda _,b:got.append((time.time(),bytes(b))))
            t=time.time(); nxt=t+every
            while time.time()-t<secs and not gone:
                await asyncio.sleep(.25)
                if time.time()>nxt: nxt+=every; say(len(got),got[-1][1].hex() if got else "",c.cmd("s",.2)[-1])
            say("held %.1f s, %d values, longest gap %.2f s"%(time.time()-t,len(got),max([b[0]-a[0] for a,b in zip(got,got[1:])] or [0])))
    except Exception as e: say("ERR",type(e).__name__,e)
    try: say(c.cmd("s",.3))
    except Exception as e:
        say("port lost",e); c.run=False; time.sleep(2); c=ch(); say(c.cmd("s",.4))
    print("\n".join("%.2f %s"%(t-T0,l) for t,l in c.lines if "DROP" in l)); c.close()
asyncio.run(main())
