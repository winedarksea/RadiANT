"""with_hr: sweep D (answer wait) with the PC scanning; RadiANT tx rate beside it."""
import sys, re, asyncio, collections
from two import *
from bleak import BleakScanner
A="D2:41:44:52:05:72"
async def main():
    c=ch(); c.cmd("A 1"); secs=float(sys.argv[1])
    tx=lambda: int(re.search(r" tx (\d+) acked"," ".join(c.cmd("s",.3))).group(1))
    for d in sys.argv[2:]:
        c.cmd("D "+d,.05); c.cmd("Z",.05); n=[0,0]; t=tx(); t0=time.time()
        def cb(dv,adv):
            if dv.address.upper()==A: n[adv.local_name is not None]+=1
        async with BleakScanner(cb,scanning_mode="active"): await asyncio.sleep(secs)
        e=time.time()-t0; b=c.cmd("B",.2)
        print("D",d,"named",n[1],"unnamed",n[0],"| RadiANT tx/s %.2f |"%((tx()-t)/e),re.findall(r"adv \d+ req \d+|stolen.*|quiet.*"," ".join(b)),flush=True)
    c.close()
asyncio.run(main())
