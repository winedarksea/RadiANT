"""reads.py <pairings>: pair OUR trainer while this PC reads a value from it again and again, as phones do."""
import sys,time,asyncio
from two import *
from bleak import BleakScanner, BleakClient
A="D2:41:44:52:9D:56"; F="00002acc-0000-1000-8000-00805f9b34fb"; c=ch(); n=int(sys.argv[1])
async def main():
    ok=reads=during=bad=0; secs=[]
    for i in range(n):
        try:
            v=await BleakScanner.find_device_by_address(A,timeout=15)
            async with BleakClient(v or A,timeout=25) as k:
                want=bytes(await k.read_gatt_char(F,use_cached=False)); t=time.time(); j=asyncio.ensure_future(k.pair())
                while not j.done():
                    r=bytes(await k.read_gatt_char(F,use_cached=False)); reads+=1; during+=not j.done(); bad+=r!=want
                await j; secs.append(time.time()-t); await asyncio.sleep(.8); e=" ".join(c.cmd("K",.3)); ok+="encrypted 1" in e; await k.unpair()
        except Exception as e: print(i,"ERR",type(e).__name__,e,c.cmd("K",.2),flush=True)
        await asyncio.sleep(1.5)
    print("pairings ok %d of %d, seconds %s"%(ok,n," ".join("%.1f"%x for x in secs))); print("reads %d, during a pairing %d, wrong %d"%(reads,during,bad)); print("\n".join(c.cmd("K",.3)))
asyncio.run(main()); c.close()
