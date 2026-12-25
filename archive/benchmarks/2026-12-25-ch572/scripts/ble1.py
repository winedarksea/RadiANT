"""The PC as a BLE scanner: ble1.py <secs> 'cmd;cmd' ... : advertisements and scan responses from the spike."""
import sys, time, asyncio, collections
from two import *
from bleak import BleakScanner
A="D2:41:44:52:05:72"
async def main():
    c=ch(); c.cmd("a 1",.1); secs=float(sys.argv[1]); cnt=collections.Counter(); rs=[]
    def cb(d,adv):
        if d.address.upper()==A:
            t=str(getattr(adv.platform_data[1],"adv",None) is not None)+"/"+str(getattr(adv.platform_data[1],"scan",None) is not None)
            cnt["cb "+t+" "+str(adv.local_name)]+=1; rs.append(adv.rssi)
    for cfg in sys.argv[2:]:
        for x in cfg.split(";"): c.cmd(x,.05)
        c.cmd("z",.05); cnt.clear(); rs.clear()
        async with BleakScanner(cb, scanning_mode="active"): await asyncio.sleep(secs)
        print("%-12s"%cfg, dict(cnt), "rssi", round(sum(rs)/len(rs)) if rs else None); print("   ", [l for l in c.cmd('s',.2) if 'adv' in l][-1][:120])
    c.cmd("a 0"); c.close()
asyncio.run(main())
