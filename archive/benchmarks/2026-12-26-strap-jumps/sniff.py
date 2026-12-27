# SPDX-License-Identifier: Apache-2.0
"""The strap's own periods, with and without a watch's request, from the sniffer log.

usage: sniff.py archive/captures/radio/2026-11-25-legacy-hrm-sniff.log
"""
import re
import statistics as st
import sys

PERIOD_US = 8070 * 1e6 / 32768

strap, asks = [], []
for line in open(sys.argv[1], encoding="utf-8", errors="replace"):
    m = re.match(r"P n=\d+.*? t=(\d+) .*? dn=(\d+) .*?B3=(\w\w)", line)
    if m and m[2] == "11625":
        (asks if m[3] == "A2" else strap).append(int(m[1]))

after = sorted(min(a - b for b in strap if b <= a) for a in asks)
print("strap frames", len(strap), " requests", len(asks))
print("request after the strap's frame: %d to %d us" % (after[0], after[-1]))

for name, asked in (("no request heard", False), ("a request heard", True)):
    d = [b - a - PERIOD_US for a, b in zip(strap, strap[1:])
         if round((b - a) / PERIOD_US) == 1 and any(a < x < b for x in asks) == asked]
    print("next period, %-16s n=%3d  mean %+7.1f us  sd %4.1f  min %+5.0f  max %+5.0f"
          % (name + ":", len(d), st.mean(d), st.pstdev(d), min(d), max(d)))

rounds = []
for a in asks:
    if rounds and a - rounds[-1][-1] < 2e6:
        rounds[-1].append(a)
    else:
        rounds.append([a])
print("requests heard per round", [len(r) for r in rounds],
      " rounds apart (s)", [round((b[0] - a[0]) / 1e6, 2) for a, b in zip(rounds, rounds[1:])])
