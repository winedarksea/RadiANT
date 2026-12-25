#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""What a rule that refuses some repairs leaves of the range gain, on the
stepped-power recording rx1.json. Needs numpy, and b1m.py with its b1m_io.py
from 0f5842cd (archive/spikes/ble1m_tx on the bench branch wip/mod-1b-pb).

  rx1_db.py rx1.json --b1m DIR

rx1.json does not hold the bytes heard, so a rule cannot be replayed on it.
Instead every way of keeping a share of the repairs at random is averaged:
right only if what a rule refuses does not depend on the power.
"""
import argparse
import random
import sys

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("recording")
ap.add_argument("--b1m", required=True)
ap.add_argument("--times", type=int, default=200)
a = ap.parse_args()
sys.path.insert(0, a.b1m)
import b1m  # noqa: E402
import numpy as np  # noqa: E402

d = b1m.load(a.recording)
pb, pbc = (d["rx"][k]["frames"] for k in ("pb", "pbc"))
fixed = [f[1] for f in pb if f[6] == b1m.REPAIRED]
clean = b1m.outcomes(pbc, d["conds"])[0]
by = {}
for f in pb:
    if f[6] == b1m.REPAIRED:
        k = ("Ble" if f[2] & 8 else "Nrf", b1m.DBM[f[2] & 7])
        by[k] = by.get(k, 0) + 1
print(f"{len(fixed)} repaired of {len(d['conds']) - 32} pages:",
      ", ".join(f"{m} {p} dBm {n}" for (m, p), n in sorted(by.items())))


def frames(keep):
    return [f for f in pb if f[6] != b1m.REPAIRED or f[1] in keep]


for mode, name in enumerate(("Nrf_1Mbit", "Ble_1Mbit")):
    db, lo, hi = b1m.gap(b1m.outcomes(pb, d["conds"])[0], clean, mode)
    print(f"{name}: all repairs kept {-db:.1f} dB [{-hi:.1f}, {-lo:.1f}]")
rnd = random.Random(1)
base = b1m.point5(b1m.fit(*b1m.table(clean)))
for share in (1.0, 0.95, 0.9, 0.75, 0.5, 0.25):
    n = round(share * len(fixed))
    tabs = [b1m.table(b1m.outcomes(frames(set(rnd.sample(fixed, n))), d["conds"])[0])
            for _ in range(1 if n == len(fixed) else a.times)]
    p = b1m.point5(b1m.fit(np.array([t[0] for t in tabs]), np.array([t[1] for t in tabs])))
    print(f"keep {n:2} of {len(fixed)}: " + ", ".join(
        f"{m} {float(np.mean(base[i] - p[i])):.1f} dB" for i, m in enumerate(("Nrf", "Ble"))))
