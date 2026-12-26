"""load.py <secs> <fast 0|1>: commands back to back to OUR trainer, over whatever link there is (bonded: encrypted)."""
import sys,time,asyncio,re
sys.path.insert(0,r"C:\wt_enc\build\bench")
from two import *
from bleak import BleakScanner, BleakClient
A="D2:41:44:52:9D:56"; U=lambda x:"0000%04x-0000-1000-8000-00805f9b34fb"%x
SECS=float(sys.argv[1]); fast=int(sys.argv[2])
async def main():
    c=ch(); got=[]; gone=[]; ind=asyncio.Queue(); req=None
    d=await BleakScanner.find_device_by_address(A,timeout=15)
    async with BleakClient(d or A,timeout=25,disconnected_callback=lambda _:gone.append(1)) as k:
        if fast:
            from winrt.windows.devices.bluetooth import BluetoothLEPreferredConnectionParameters as P
            req=k._backend._requester.request_preferred_connection_parameters(P.throughput_optimized)
        await k.start_notify(U(0x2AD2),lambda _,b:got.append(time.time()))
        await k.start_notify(U(0x2AD9),lambda _,b:ind.put_nowait(bytes(b)))
        await asyncio.sleep(1); c.cmd("Z",.05); c.cmd("z",.05); c.cmd("K",.1); T0=time.time(); got.clear(); ms=[]; bad=0; w=100
        await k.write_gatt_char(U(0x2AD9),b"\0",response=True); await ind.get()
        while time.time()-T0<SECS and not gone:
            w=100+(w-93)%400; t=time.time()
            await k.write_gatt_char(U(0x2AD9),bytes([5,w&255,w>>8]),response=True); r=await asyncio.wait_for(ind.get(),10)
            ms.append(1000*(time.time()-t)); bad+=r!=bytes([0x80,5,1])
        T=time.time()-T0; gaps=[b-a for a,b in zip(got,got[1:])]; ms.sort()
        b=" ".join(c.cmd("B",.3)); s=" ".join(c.cmd("s",.4)); K=" ".join(c.cmd("K",.2)); C=" ".join(c.cmd("C",.3))
        f=lambda r,x:(re.search(r+r" (-?[\d.]+)",x) or [0,"?"])[1]
        print("%s | %d commands in %.0f s, %d bad, ms median %.0f p99 %.0f max %.0f | values %d gap %.2f | interval %s events %s heard %s missed %s skipped %s late %s crcerr %s stolen %s | enc %s slowest poll %s us | trainer tx %s collisions %s failed %s loop %s us, never used %s B rx %s"%("GONE" if gone else "held",len(ms),T,bad,ms[len(ms)//2],ms[int(len(ms)*.99)],ms[-1],len(got),max(gaps),*[f(x,b) for x in("interval","events","heard","missed","skipped","late","crcerr","stolen")],f("encrypted",K),f("poll",K),f("tx",s),f("collisions",s),f("failed",s),f("loop",s),f("used",C),f("rx",C)),flush=True)
    c.close()
asyncio.run(main())
