"""Bench console driver (P3/P4, 2026-12-06): log a serial console with host
timestamps; send each new line appended to CMDFILE.

Usage: python console_log.py PORT LOGFILE CMDFILE [SECONDS]
"""
import datetime, os, sys, threading, time
import serial

port, logf, cmdf = sys.argv[1:4]
secs = float(sys.argv[4]) if len(sys.argv) > 4 else 7200
s = serial.Serial(port, 115200, timeout=0.2)
s.dtr = True
s.rts = True
out = open(logf, "a", encoding="utf-8", buffering=1)
stop = time.time() + secs


def stamp():
    return datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]


def reader():
    buf = b""
    while time.time() < stop:
        d = s.read(512)
        if not d:
            continue
        buf += d
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            out.write(f"{stamp()} {line.decode('utf-8', 'replace').rstrip()}\n")


threading.Thread(target=reader, daemon=True).start()
open(cmdf, "a").close()
done = len(open(cmdf, encoding="utf-8").read().splitlines())
while time.time() < stop:
    lines = open(cmdf, encoding="utf-8").read().splitlines()
    for c in lines[done:]:
        out.write(f"{stamp()} >>> {c}\n")
        s.write(c.encode() + b"\r\n")
        time.sleep(0.3)
    done = len(lines)
    time.sleep(0.2)
