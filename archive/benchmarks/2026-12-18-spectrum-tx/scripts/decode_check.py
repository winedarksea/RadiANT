# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Is spectrum_tx still ANT? A stick decodes it, for each payload and RF.

  python decode_check.py <spectrum_tx shell port> [--serial 006] [--secs 4]

For each RF (2, 57, 80) and payload (zero, ones, alt, prbs, hr): set the
board (`rf`, `pay`, `start`), open a slave on the stick for #0x5EC7 type
0x60 at that RF, count the broadcasts it decodes in --secs and check their
payload bytes, then read `stats` for frames a second. One line each.
"""
import argparse
import os
import sys
import time

import serial

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "..")
sys.path.insert(0, os.path.join(ROOT, "tools"))
from ant_probe import EP_OUT, FrameReader, close_device, open_device, reset_stack  # noqa: E402
from ant_wire import frame  # noqa: E402

KEY = bytes([0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45])
DEV, DTYPE = 0x5EC7, 0x60
EXPECT = {"zero": lambda p: p == bytes(8), "ones": lambda p: p == b"\xff" * 8,
          "alt": lambda p: p == b"\x55" * 8, "hr": lambda p: p[0] == 4 and p[7] == 72,
          "prbs": lambda p: True}


def cmd(dev, rd, mid, payload):
    dev.write(EP_OUT, frame(mid, bytes(payload)))
    t_end = time.monotonic() + 1.0
    while time.monotonic() < t_end:
        r = rd.next_frame(t_end)
        if r and r[0] == 0x40 and len(r[1]) >= 3 and r[1][1] == mid:
            return r[1][2]
    return None


def shell(s, line, wait=0.6):
    s.reset_input_buffer()
    s.write((line + "\r\n").encode())
    time.sleep(wait)
    return s.read(8192).decode(errors="replace")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("port")
    ap.add_argument("--serial", default="006")
    ap.add_argument("--secs", type=float, default=4.0)
    ap.add_argument("--rf", default="2,57,80")
    ap.add_argument("--pay", default="zero,ones,alt,prbs,hr")
    a = ap.parse_args()
    sh = serial.Serial(a.port, 115200, timeout=0.1)
    sh.dtr = True
    time.sleep(0.3)
    print(shell(sh, "stats").strip().splitlines()[-1:])
    dev = open_device(False, serial=a.serial)
    rd = FrameReader(dev, timeout_ms=200)
    if not reset_stack(dev, rd):
        sys.exit("stick: no startup")
    assert cmd(dev, rd, 0x46, bytes([0]) + KEY) == 0
    for rf in [int(x) for x in a.rf.split(",")]:
        for pay in a.pay.split(","):
            shell(sh, "stop")
            shell(sh, f"rf {rf}")
            shell(sh, f"pay {pay}")
            shell(sh, "stats reset")
            shell(sh, "start")
            for mid, p in ((0x42, [0, 0x00, 0]), (0x51, [0, DEV & 255, DEV >> 8, DTYPE, 0]),
                           (0x43, [0, 0x00, 0x08]), (0x45, [0, rf]), (0x44, [0, 10]),
                           (0x4B, [0])):
                rc = cmd(dev, rd, mid, p)
                if rc != 0:
                    sys.exit(f"stick 0x{mid:02X} refused {rc}")
            n = bad = fails = 0
            t_end = time.monotonic() + a.secs
            while time.monotonic() < t_end:
                r = rd.next_frame(t_end)
                if r is None:
                    continue
                mid, p = r
                if mid == 0x4E and p[0] == 0:
                    n += 1
                    if not EXPECT[pay](bytes(p[1:9])):
                        bad += 1
                elif mid == 0x40 and p[1] == 1 and p[2] == 2:
                    fails += 1
            cmd(dev, rd, 0x4C, [0])
            time.sleep(0.3)
            cmd(dev, rd, 0x41, [0])
            st = [l for l in shell(sh, "stats").splitlines() if "frames/s" in l]
            print(f"rf {rf:2d} {pay:5s} decoded {n:4d} in {a.secs:.0f} s (period 2048, "
                  f"{a.secs * 16:.0f} slots), payload mismatches {bad}, rx_fail {fails} | "
                  f"{st[-1].strip() if st else '?'}", flush=True)
    shell(sh, "stop")
    close_device(dev)


if __name__ == "__main__":
    main()
