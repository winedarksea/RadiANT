#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""streams.py OUT.json CAPTURE_DIR RADIO_DIR: the payload streams replay.py reads.

From USBPcap recordings of Zwift rides (CAPTURE_DIR/zwift-*.pcap, not in the
repository): every ANT channel's broadcasts as the dongle delivered them, 300 or
more. From RADIO_DIR (archive/captures/radio): a power meter, a radar, a light.
And three made up: random, random behind a fixed page number, and a combined
speed and cadence sensor, which has no page number.

Named fit-* before 2026-11-12 and held-* after: the settings were chosen on the
first, the numbers to quote are of the second.
"""
import collections
import json
import random
import struct
import sys
from pathlib import Path


def zwift(path):
    d = path.read_bytes()
    pos, t0, out = 24, None, collections.defaultdict(list)
    buf, ids = collections.defaultdict(bytearray), {}
    while pos + 16 <= len(d):
        s, u, n, _ = struct.unpack_from("<IIII", d, pos)
        r = d[pos + 16:pos + 16 + n]
        pos += 16 + n
        if len(r) < 27:
            continue
        head = struct.unpack_from("<H", r)[0]
        bus, dev, ep = struct.unpack_from("<HHB", r, 17)
        t = s + u / 1e6
        t0 = t0 or t
        if r[22] != 3 or not r[head:]:          # bulk, with data
            continue
        b = buf[bus, dev, ep]
        b += r[head:]
        while len(b) >= 5:
            n = b[1]
            if b[0] != 0xA4 or n > 40:
                del b[0]
                continue
            if len(b) < n + 4:
                break
            m, x = bytes(b[:n + 4]), 0
            for c in m:
                x ^= c
            if x:
                del b[0]
                continue
            del b[:n + 4]
            key = bus, dev, m[3] & 0x1F
            if m[2] == 0x51 and n == 5:         # channel ID
                ids[key] = m[4] | m[5] << 8, m[6] & 0x7F
            elif m[2] == 0x42:                  # assign
                ids.pop(key, None)
            elif m[2] == 0x4E and ep & 0x80 and n >= 9:
                ext = n >= 14 and m[12] & 0x80
                i = (m[13] | m[14] << 8, m[15] & 0x7F) if ext else ids.get(key)
                out[key[2], i].append([round(t - t0, 3), m[4:12].hex()])
    return {f"{ch}|{i[1]}": v for (ch, i), v in out.items() if i and len(v) > 300}


def antcap(path, typ, dev):
    rows = [a.split() for a in path.read_text().splitlines() if a and a[0] != "#"]
    return [[float(a[0]), a[3]] for a in rows
            if a[1] == typ and a[2] == dev and (len(a) < 5 or a[4] == "B")]


def csc(rnd):
    """0x79 at 80 rpm and 30 km/h: two event times and two counts."""
    out, at, n, last = [], [0.0, 0.0], [0, 0], [0, 0]
    for i in range(4000):
        t, p = i * 8086 / 32768, b""
        for k, (gap, var) in enumerate(((0.75, 0.02), (1 / 3.96, 0.01))):
            while at[k] <= t:
                last[k], n[k] = int(at[k] * 1024) & 0xFFFF, n[k] + 1 & 0xFFFF
                at[k] += gap * (1 + rnd.gauss(0, var))
            p += last[k].to_bytes(2, "little") + n[k].to_bytes(2, "little")
        out.append([t, p.hex()])
    return out


def main():
    out, rides, radio = {}, Path(sys.argv[2]), Path(sys.argv[3])
    for p in sorted(rides.glob("zwift-*.pcap")):
        name = p.stem[6:]
        for k, v in zwift(p).items():
            out[f"{'fit' if name < '20261112' else 'held'}-{name}|{k}"] = v
    for n in ("", "-run2"):
        out[f"held-power{n}|11"] = antcap(
            radio / f"2026-08-09-sdk-ant-power-300s{n}.antcap", "0B", "3A17")
    scan = radio / "2026-11-25-gate4-edge-vs-sim-scan.antcap"
    out["held-radar-simulated|40"] = antcap(scan, "28", "1092")
    out["held-radar|40"] = antcap(scan, "28", "6B4B")
    out["held-light|35"] = antcap(scan, "23", "6B4B")
    rnd = random.Random(3)
    out["held-random|255"] = [[i / 4, rnd.randbytes(8).hex()] for i in range(4000)]
    out["held-random-behind-page|254"] = [
        [i / 4, "16" + rnd.randbytes(7).hex()] for i in range(4000)]
    out["held-csc-combined|121"] = csc(rnd)
    Path(sys.argv[1]).write_text(json.dumps(out))


if __name__ == "__main__":
    main()
