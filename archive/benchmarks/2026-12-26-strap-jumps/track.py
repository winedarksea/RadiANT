# SPDX-License-Identifier: Apache-2.0
"""Where the strap was at each drop-out, from the dongle's receive time stamps.

usage: tools/decode_pcap.py zwift-20261125-212555.pcap > pc.txt; track.py pc.txt

Between two frames heard n periods apart, the strap is `early` by n x 32 us from its
steady drift (sniff.py) plus whatever it moved. A round is the gaps within 3 s of each
other in which it moved more than 60 us.
"""
import re
import sys

PERIOD, TICK_US, DRIFT_US = 8070, 1e6 / 32768, 32.1

heard, search = [], []
for line in open(sys.argv[1], encoding="utf-8"):
    m = re.match(r"\s+([\d.]+)\s+dev->host\s+(\S+) ([0-9a-f]+)", line)
    if not m:
        continue
    t, b = float(m[1]), bytes.fromhex(m[3])
    if m[2] == "BROADCAST_DATA" and len(b) >= 12 and b[9] & 0x20 and b[0] & 31 == 3:
        heard.append((t, b[-2] | b[-1] << 8))
    elif len(b) >= 3 and b[0] == 3 and b[1] == 1 and b[2] == 8:
        search.append(t)

rounds, used = [], set()
for (t0, a), (t1, b) in zip(heard, heard[1:]):
    d = (b - a) % 65536
    d += 65536 * round(((t1 - t0) * 32768 - d) / 65536)
    n = round(d / PERIOD)
    moved = (n * PERIOD - d) * TICK_US - n * DRIFT_US
    if moved <= 60:
        continue
    if not rounds or t0 - rounds[-1]["end"] > 3:
        rounds.append({"start": t0, "moved": 0.0, "longest": 0, "search": 0})
    r = rounds[-1]
    r["end"] = t1
    r["moved"] += moved
    r["longest"] = max(r["longest"], n - 1)
    for g in search:
        if t0 < g <= t1 + 0.3:
            r["search"] += 1
            used.add(g)

print("start s   since last  moved us  longest gap  outcome")
prev = None
for r in rounds:
    print("%7.2f   %10s  %8.0f  %11d  %s" % (
        r["start"], "" if prev is None else "%.2f" % (r["start"] - prev),
        r["moved"], r["longest"], "search" if r["search"] else "kept"))
    prev = r["start"]
print("frames heard %d; searches %d, of them in a round %d" % (len(heard), len(search), len(used)))
