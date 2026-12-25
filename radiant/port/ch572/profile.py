# SPDX-License-Identifier: Apache-2.0
"""Name the functions in a CH572_PROFILE image's samples (ch572_profile.c).

    python profile.py image.elf --nm <riscv nm> [--port COMx]

Prints each function's share of the time between a frame heard and its reply
armed, with its size. A bucket that two functions share is split by bytes.
"""

import argparse
import collections
import subprocess
import sys
import time

import serial

import flash

BUCKET = 128


def read_profile(port):
    hist, total, ram = {}, 0, 0
    with serial.Serial(port, 115200, timeout=0.2) as s:
        s.reset_input_buffer()
        s.write(b"P\r")
        end = time.monotonic() + 15
        while time.monotonic() < end:
            f = s.readline().decode(errors="replace").split()
            if f[:1] == ["profile:"]:
                total, ram = int(f[2]), int(f[5])
            elif f[:2] == ["h", "end"]:
                return hist, total, ram
            elif len(f) == 3 and f[0] == "h":
                hist[int(f[1], 16)] = int(f[2])
    sys.exit("the profile did not end: is it a CH572_PROFILE image?")


def functions(nm, elf):
    out = subprocess.run([nm, "-S", elf], capture_output=True, text=True, check=True).stdout
    for line in out.splitlines():
        f = line.split()
        if len(f) == 4 and f[2] in "tTwW":
            yield int(f[0], 16), int(f[1], 16), f[3]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("elf")
    ap.add_argument("--nm", required=True)
    ap.add_argument("--port")
    a = ap.parse_args()
    port = a.port or flash.find_console() or sys.exit("no CH572 console found")
    hist, total, ram = read_profile(port)
    got, size = collections.Counter(), {}
    for start, length, name in functions(a.nm, a.elf):
        size[name] = length
        for b, n in hist.items():
            common = min(start + length, b + BUCKET) - max(start, b)
            if common > 0:
                got[name] += n * common / BUCKET
    print(f"{total} samples, {100 * ram / max(total, 1):.1f} % in SRAM")
    cum = cum_bytes = 0
    for name, n in got.most_common(60):
        cum += n
        cum_bytes += size[name]
        print(f"{100 * n / total:5.1f} %  cum {100 * cum / total:5.1f} %  "
              f"{size[name]:5d} B  cum {cum_bytes:5d} B  {name}")


if __name__ == "__main__":
    main()
