# SPDX-License-Identifier: Apache-2.0
"""Capture COM11 (DTR on) to a file for N seconds. usage: logcap.py <file> <seconds> [port]"""
import sys
import time

import serial

path, secs = sys.argv[1], float(sys.argv[2])
port = sys.argv[3] if len(sys.argv) > 3 else "COM11"
s = serial.Serial()
s.port = port
s.baudrate = 115200
s.timeout = 0.2
s.dtr = True
s.rts = True
s.open()
end = time.time() + secs
with open(path, "wb") as f:
    while time.time() < end:
        d = s.read(4096)
        if d:
            f.write(d)
            f.flush()
s.close()
