"""EC-7n bench window: optional BLE central (Bleak), eq status before/after a
Garmin tracked window.

usage: run.py <label> [--ble] [--int N] [--seconds 60] [--diag]
Writes _ec7n/out/<label>.log (COM11 console + central notes) and <label>.json.
"""
import argparse, asyncio, json, os, subprocess, sys, threading, time
import serial
sys.path.insert(0, r"C:\wt_ec7n\build\pydeps")

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PY = r"C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe"
ADDR = "FD:D3:C2:A3:0C:4B"
DATA = "cca40170-d02f-4955-9d18-249d5c55801b"

ap = argparse.ArgumentParser()
ap.add_argument("label")
ap.add_argument("--ble", action="store_true")
ap.add_argument("--int", type=int, default=0, help="ask eq link N N (diag image)")
ap.add_argument("--seconds", type=int, default=60)
ap.add_argument("--lat", type=int, default=0)
ap.add_argument("--pre", type=int, default=0, help="eq link PRE PRE first")
ap.add_argument("--diag", action="store_true", help="image has eq link")
ap.add_argument("--probe", action="store_true", help="eq probe before the window")
a = ap.parse_args()

out = os.path.join(HERE, "out")
os.makedirs(out, exist_ok=True)
logf = open(os.path.join(out, a.label + ".log"), "w", encoding="utf-8", errors="replace")
lk = threading.Lock()


def note(s):
    with lk:
        logf.write("%.3f %s\n" % (time.time(), s))
        logf.flush()


ser = serial.Serial()
ser.port = "COM11"; ser.baudrate = 115200; ser.timeout = 0.2; ser.dtr = True; ser.rts = True
ser.open()
stop = False


def reader():
    buf = b""
    while not stop:
        d = ser.read(4096)
        if d:
            buf += d
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                note(line.decode("utf-8", "replace").rstrip("\r"))


th = threading.Thread(target=reader, daemon=True)
th.start()


def cmd(c, wait=0.6):
    note(">>> " + c)
    ser.write((c + "\r\n").encode())
    time.sleep(wait)


async def central_up():
    from bleak import BleakClient, BleakScanner
    for attempt in range(3):
        dev = None
        for _ in range(3):
            dev = await BleakScanner.find_device_by_address(ADDR, timeout=15.0)
            if dev:
                break
        if dev is None:
            raise SystemExit("device not found")
        cl = BleakClient(dev, timeout=30.0)
        await cl.connect()
        note("CENTRAL connected (attempt %d)" % attempt)
        try:
            ok = await cl.pair(protection_level=2)
            note("CENTRAL pair -> %r" % ok)
        except Exception as e:  # noqa
            note("CENTRAL pair exc %r" % e)
        n = {"c": 0}

        def on(_s, d):
            n["c"] += 1
        try:
            await cl.start_notify(DATA, on)
            note("CENTRAL subscribed")
            return cl, n
        except Exception as e:  # noqa
            note("CENTRAL subscribe exc %r: unpair and retry" % e)
            try:
                await cl.unpair()
            except Exception as e2:  # noqa
                note("CENTRAL unpair exc %r" % e2)
            try:
                await cl.disconnect()
            except Exception:  # noqa
                pass
            cmd("eq pair app")
            await asyncio.sleep(3.0)
    raise SystemExit("could not subscribe")


async def main():
    time.sleep(1.0)
    ser.write(b"\r\n"); time.sleep(0.3)
    cl = None
    if a.ble:
        cmd("eq pair app")
        cl, n = await central_up()
        await asyncio.sleep(7.0)            # the peripheral's own update (~5 s)
        if a.pre and a.diag:
            cmd("eq link %d %d" % (a.pre, a.pre))
            await asyncio.sleep(4.0)
        if a.int and a.diag:
            cmd("eq link %d %d %d" % (a.int, a.int, a.lat))
            await asyncio.sleep(4.0)
        if a.diag:
            cmd("eq link")
    if a.probe:
        cmd("eq probe", 9.0)
    cmd("eq status")
    if a.seconds <= 0:
        await asyncio.sleep(3.0)
    else:
      p = await asyncio.create_subprocess_exec(
        PY, os.path.join(ROOT, "tools", "ant_scan_rate.py"), "--serial", "006",
        "--seconds", str(a.seconds), "--track", "20431:0x67:273",
        "--json", os.path.join(out, a.label + ".json"),
        stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT)
      await p.communicate()
    cmd("eq status")
    if cl is not None:
        if a.diag:
            cmd("eq link")
        note("CENTRAL connected=%r notifications=%d" % (cl.is_connected, n["c"]))
        await cl.disconnect()
        note("CENTRAL disconnected")


try:
    asyncio.run(main())
finally:
    time.sleep(1.0)
    stop = True
    th.join()
    logf.close()

if a.seconds > 0:
    j = json.load(open(os.path.join(out, a.label + ".json")))
    tr = j["dongles"]["006"]["summary"]["tracked"]["20431:0x67"]
else:
    tr = {"received": 0, "loss_pct": 0.0}
slots = []
for line in open(os.path.join(out, a.label + ".log"), encoding="utf-8"):
    if "radio: slot events" in line:
        slots.append((float(line.split()[0]), int(line.split("slot events")[1].split()[0])))
rate = (slots[-1][1] - slots[0][1]) / (slots[-1][0] - slots[0][0]) if len(slots) >= 2 else 0
print("%s received %d loss %.2f slots/s %.1f" % (a.label, tr["received"], tr["loss_pct"], rate))
for line in open(os.path.join(out, a.label + ".log"), encoding="utf-8"):
    if "LINKDIAG" in line or "link role" in line or "CENTRAL" in line:
        print("  " + line.rstrip()[:160])
