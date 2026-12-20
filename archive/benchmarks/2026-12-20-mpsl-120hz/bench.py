# SPDX-License-Identifier: Apache-2.0
"""EC-7m bench helper: shell counters before/after a Garmin tracked-loss window.

usage: bench.py <label> [seconds] [extra shell cmd ...]
Writes _ec7m/out/<label>.log (console) and <label>.json (ant_scan_rate).
"""
import os
import subprocess
import sys
import threading
import time

import serial

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PY = r"C:\ncs\toolchains\5f5ef0cea0\opt\bin\python.exe"

label = sys.argv[1]
secs = int(sys.argv[2]) if len(sys.argv) > 2 else 60
cmds = ["eq status"] + sys.argv[3:]
out = os.path.join(HERE, "out")
os.makedirs(out, exist_ok=True)
logf = open(os.path.join(out, label + ".log"), "w", encoding="utf-8", errors="replace")

ser = serial.Serial()
ser.port = "COM11"
ser.baudrate = 115200
ser.timeout = 0.2
ser.dtr = True
ser.rts = True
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
                logf.write("%.3f %s\n" % (time.time(), line.decode("utf-8", "replace").rstrip("\r")))
                logf.flush()


t = threading.Thread(target=reader, daemon=True)
t.start()


def shell():
    for c in cmds:
        logf.write("%.3f >>> %s\n" % (time.time(), c))
        ser.write((c + "\r\n").encode())
        time.sleep(0.5)


time.sleep(1.0)
ser.write(b"\r\n")
time.sleep(0.3)
shell()
p = subprocess.run([PY, os.path.join(ROOT, "tools", "ant_scan_rate.py"), "--serial", "006",
                    "--seconds", str(secs), "--track", "20431:0x67:273",
                    "--json", os.path.join(out, label + ".json")],
                   capture_output=True, text=True)
shell()
time.sleep(1.0)
stop = True
t.join()
logf.close()
import json
j = json.load(open(os.path.join(out, label + ".json")))
tr = j["dongles"]["006"]["summary"]["tracked"]["20431:0x67"]
print(label, "received", tr["received"], "rx_fail", tr["rx_fail"], "loss %.2f" % tr["loss_pct"])
for line in open(os.path.join(out, label + ".log"), encoding="utf-8"):
    if "slot events" in line or "D2" in line or "SLSTAT" in line or "SCHED" in line:
        print(line.rstrip())
