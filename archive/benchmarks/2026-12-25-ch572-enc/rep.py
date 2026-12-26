"""rep.py <n>: n times: pair OUR trainer, one command over the encrypted link, unpair."""
import sys,time,asyncio,re
sys.path.insert(0,r"C:\wt_enc\build\bench")
from two import *
from bleak import BleakScanner, BleakClient
A="D2:41:44:52:9D:56"; U=lambda x:"0000%04x-0000-1000-8000-00805f9b34fb"%x
async def main():
    c=ch(); c.cmd("z",.1); s0=c.cmd("s",.4); ok=0; secs=[]
    for i in range(int(sys.argv[1])):
        try:
            d=await BleakScanner.find_device_by_address(A,timeout=15)
            async with BleakClient(d or A,timeout=25) as k:
                t=time.time(); await k.pair(); secs.append(time.time()-t)
                q=asyncio.Queue(); await k.start_notify(U(0x2AD9),lambda _,b:q.put_nowait(bytes(b)))
                await k.write_gatt_char(U(0x2AD9),b"\0",response=True); r=await asyncio.wait_for(q.get(),5)
                e=" ".join(c.cmd("K",.2)); assert "encrypted 1" in e and r==b"\x80\0\1",(e,r); ok+=1
                await k.unpair()
        except Exception as e: print(i,"ERR",type(e).__name__,e,c.cmd("K",.2),c.cmd("B",.3))
        await asyncio.sleep(1.5)
    print("pairings %d ok of %s, seconds %s"%(ok,sys.argv[1]," ".join("%.1f"%x for x in secs)))
    print("before",[l for l in s0 if "radio:" in l]); print("\n".join(c.cmd("s",.5)+c.cmd("C",.3)+c.cmd("K",.3))); c.close()
asyncio.run(main())
