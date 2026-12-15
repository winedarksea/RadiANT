# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Phase 0B phone path (PC stand-in): connect to the component's "act0b-c"
advertiser, write to its echo characteristic every --every s and time the
notification that comes back. Keeps the link up for --seconds, which is also
the "other radio busy" load for the RadiANT arms. Writes a JSON of every
round trip (ms). Run with PYTHONPATH pointing at a bleak --target dir.
"""
import argparse, asyncio, json, time
from bleak import BleakClient, BleakScanner

PH = "cca40b02-d02f-4955-9d18-249d5c55801b"

async def main(a):
    dev = await BleakScanner.find_device_by_name("act0b-c", timeout=20)
    if dev is None:
        raise SystemExit("act0b-c not found (run `act phone` on the component)")
    rtts, got = [], asyncio.Event()
    def on_n(_, data):
        got.set()
    async with BleakClient(dev, winrt={"use_cached_services": False}) as c:
        await c.start_notify(PH, on_n)
        t_end = time.time() + a.seconds
        i = 0
        while time.time() < t_end:
            got.clear()
            t0 = time.perf_counter()
            await c.write_gatt_char(PH, i.to_bytes(4, "little"), response=a.response)
            try:
                await asyncio.wait_for(got.wait(), 2.0)
                rtts.append((time.perf_counter() - t0) * 1000)
            except asyncio.TimeoutError:
                rtts.append(None)
            i += 1
            await asyncio.sleep(a.every)
    ok = sorted(x for x in rtts if x is not None)
    def p(q): return ok[min(len(ok) - 1, int(q * len(ok)))] if ok else None
    res = {"n": len(rtts), "lost": rtts.count(None), "rtt_ms_p50": p(0.5), "rtt_ms_p95": p(0.95),
           "rtt_ms_p99": p(0.99), "rtt_ms_max": ok[-1] if ok else None, "response": a.response,
           "rtt_ms": rtts}
    print({k: v for k, v in res.items() if k != "rtt_ms"})
    if a.out:
        json.dump(res, open(a.out, "w"), indent=1)

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=float, default=60)
    ap.add_argument("--every", type=float, default=0.1)
    ap.add_argument("--response", action="store_true")
    ap.add_argument("--out")
    asyncio.run(main(ap.parse_args()))
