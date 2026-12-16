# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""One arm of the connection-event-length bench.

Connects the PC's Bluetooth radio to the board BY ADDRESS, checks its name, and
reads the FTMS Feature value back to back for --seconds, with Treadmill Data
notifications on. Meanwhile it logs the board's console, whose "power" line every
10 s carries tx_ops: the RadiANT transmits that ran. Windows that start less than
--settle s after the connection are left out. Writes a JSON and the console text.
"""
import argparse, asyncio, json, re, threading, time
import serial
from bleak import BleakClient, BleakScanner

FEATURE = "00002acc-0000-1000-8000-00805f9b34fb"
DATA = "00002acd-0000-1000-8000-00805f9b34fb"
NAME = "00002a00-0000-1000-8000-00805f9b34fb"


def console(port, lines, stop):
    s = serial.Serial()
    s.port, s.baudrate, s.timeout, s.dtr, s.rts = port, 115200, 0.25, True, True
    s.open()
    buf = b""
    while not stop.is_set():
        buf += s.read(512)
        while b"\n" in buf:
            ln, buf = buf.split(b"\n", 1)
            lines.append((time.time(), ln.decode("utf-8", "replace").strip()))
    s.close()


async def main(a):
    lines, stop = [], threading.Event()
    th = threading.Thread(target=console, args=(a.port, lines, stop), daemon=True)
    th.start()
    rtt, notes, drops = [], [0], []
    try:
        dev = await BleakScanner.find_device_by_address(a.address, timeout=90)
        if dev is None:
            raise SystemExit("not found: " + a.address)
        async with BleakClient(dev, disconnected_callback=lambda _: drops.append(time.time()),
                               winrt={"use_cached_services": False}) as c:
            t_conn = time.time()
            name = bytes(await c.read_gatt_char(NAME)).decode("utf-8", "replace")
            if not name.startswith(a.name):
                raise SystemExit(f"wrong device name {name!r}")
            def on_n(_, d):
                notes[0] += 1
            await c.start_notify(DATA, on_n)
            await asyncio.sleep(a.settle)
            t0 = time.time()
            n0 = notes[0]
            while time.time() < t0 + a.seconds and not drops:
                p = time.perf_counter()
                await c.read_gatt_char(FEATURE)
                rtt.append((time.perf_counter() - p) * 1000)
            t1 = time.time()
            n1 = notes[0]
            early = len(drops)
    finally:
        await asyncio.sleep(0.5)
        stop.set()
        th.join(2)
        open(a.out + ".console.txt", "w", encoding="utf-8").write(
            "\n".join(f"{t:.3f} {l}" for t, l in lines))
    win = []
    for t, l in lines:
        m = re.search(r"power dt_ms=(\d+).* tx_us=(\d+) tx_ops=(\d+) rx_us=\d+ rx_ops=(\d+)", l)
        if m and t - int(m[1]) / 1000 >= t0 and t <= t1:
            win.append([round(t - t0, 1), int(m[1]), int(m[3]), int(m[4])])
    ms = sum(w[1] for w in win)
    tx = sum(w[2] for w in win)
    s = sorted(rtt)
    q = lambda f: round(s[min(len(s) - 1, int(f * len(s)))], 1) if s else None
    res = {"arm": a.out, "link_s": round(t1 - t_conn), "measured_s": ms / 1000, "tx": tx,
           "tx_per_s": round(tx * 1000 / ms, 4) if ms else None,
           "rx": sum(w[3] for w in win), "rx_per_s": round(sum(w[3] for w in win) * 1000 / ms, 4) if ms else None,
           "params": [l for _, l in lines if "connection params" in l],
           "reads": len(rtt), "reads_per_s": round(len(rtt) / (t1 - t0), 2),
           "read_ms_p50": q(.5), "read_ms_p95": q(.95), "read_ms_p99": q(.99), "read_ms_max": q(1),
           "notifications_per_s": round((n1 - n0) / (t1 - t0), 3), "early_disconnects": early,
           "windows_t_dtms_tx_rx": win}
    json.dump(res, open(a.out + ".json", "w"), indent=1)
    print({k: v for k, v in res.items() if k != "windows_t_dtms_tx_rx"}, flush=True)
    print("tx/rx per 10 s:", [(w[2], w[3]) for w in win], flush=True)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--address", default="FD:D3:C2:A3:0C:4B")
    ap.add_argument("--name", default="RadiANT Test")
    ap.add_argument("--port", default="COM11")
    ap.add_argument("--seconds", type=float, default=600)
    ap.add_argument("--settle", type=float, default=12)
    ap.add_argument("--out", required=True)
    asyncio.run(main(ap.parse_args()))
