# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""Read the fast-beacon offset off the air and compare it with the vectors.

The stick listens in continuous scan mode on one RF channel with RX
timestamps (its own 32 kHz clock) and keeps every frame from one device
number. Each frame's lateness against the exact 120 Hz grid (period 273),
after a straight-line fit for the two crystals, should be that device's
offset pattern (tools/gen_fast_offset_vectors.py) at some rotation: the
index the master's slot 0 sits at. Every rotation is tried; the best should
fit to within the stick's 30.5 us tick, and every other far worse.

  python fo_stamps.py --dev 30001 --tt 5 --secs 20 [--serial 006] [--csv out.csv]

With the offset off the best "fit" is the flat line (all offsets 0), which
the script reports too.
"""
import argparse
import os
import statistics
import sys
import time

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "..")
sys.path.insert(0, os.path.join(ROOT, "tools"))
import ant_probe as pr  # noqa: E402
import ant_verify as av  # noqa: E402
from gen_fast_offset_vectors import SLOTS, pattern  # noqa: E402

KEY = bytes([0xB9, 0xA5, 0x21, 0xFB, 0xBD, 0x72, 0xC3, 0x45])
PERIOD = 273
US_PER_TICK = 1e6 / 32768


def capture(a):
    d = pr.open_device(False, serial=a.serial)
    rd = pr.FrameReader(d)
    if not pr.reset_stack(d, rd):
        sys.exit("stick: no startup")
    for mid, p, n in ((0x46, bytes([0]) + KEY, "key"),
                      (0x42, bytes([0, 0x00, 0]), "assign"),
                      (0x51, bytes([0, 0, 0, 0, 0]), "wildcard id"),
                      (0x45, bytes([0, a.rf]), "freq")):
        if not av.command(d, rd, mid, p, n):
            sys.exit(f"stick refused {n}")
    av.enable_extended_messages(d, rd)
    if not av.command(d, rd, 0x5B, bytes([0]), "rx scan mode"):
        sys.exit("stick refused continuous scan")
    out, last, base = [], None, 0
    t_end = time.monotonic() + a.secs
    while time.monotonic() < t_end:
        r = rd.next_frame(t_end)
        if r is None:
            continue
        mid, p = r
        if mid != 0x4E:
            continue
        f = av.extended_fields(p)
        if f.get("device_number") != a.dev or "rx_ticks" not in f:
            continue
        # The timestamp is the body's last two bytes. ant_verify reads it
        # after a 3-byte RSSI field (AN16), but the Garmin USB-m sends 4
        # (type 0x10), so its rx_ticks is one byte early there.
        t, ts = time.monotonic(), p[-2] | (p[-1] << 8)
        if last is not None:      # the 16-bit counter wraps every 2 s
            exp = (t - last[0]) * 32768
            dt = (ts - last[1]) % 65536
            while dt + 65536 < exp + 20000:
                dt += 65536
            base += dt
        last = (t, ts)
        out.append(base)
    pr.close_device(d)
    return out


def fit(ticks, pat):
    """(rms_us, rotation, slope) of the residuals against pat, best rotation."""
    t0 = ticks[0]
    ks = [round((t - t0) / PERIOD) for t in ticks]
    res = [(t - t0 - k * PERIOD) * US_PER_TICK for t, k in zip(ticks, ks)]
    best = None
    for rot in range(SLOTS):
        y = [r - pat[(k + rot) % SLOTS] for r, k in zip(res, ks)]
        n = len(y)
        mk, my = sum(ks) / n, sum(y) / n
        sxx = sum((k - mk) ** 2 for k in ks) or 1.0
        slope = sum((k - mk) * (v - my) for k, v in zip(ks, y)) / sxx
        e = [v - (my + slope * (k - mk)) for k, v in zip(ks, y)]
        rms = (sum(v * v for v in e) / n) ** 0.5
        if best is None or rms < best[0]:
            best = (rms, rot, slope)
    return best


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dev", type=int, default=30001)
    ap.add_argument("--tt", type=lambda v: int(v, 0), default=5)
    ap.add_argument("--rf", type=int, default=57)
    ap.add_argument("--secs", type=float, default=20.0)
    ap.add_argument("--serial", default="006")
    ap.add_argument("--csv")
    a = ap.parse_args()
    ticks = capture(a)
    if len(ticks) < 2 * SLOTS:
        sys.exit(f"only {len(ticks)} frames from #{a.dev}")
    if a.csv:
        with open(a.csv, "w") as f:
            f.writelines(f"{t}\n" for t in ticks)
    pat = pattern(a.dev, a.tt)
    rms, rot, slope = fit(ticks, pat)
    flat, _, _ = fit(ticks, (0,) * SLOTS)
    others = sorted(fit_rot for fit_rot in (
        fit_one(ticks, pat, r) for r in range(SLOTS) if r != rot))
    span = (ticks[-1] - ticks[0]) / 32768
    print(f"#{a.dev} tt {a.tt}: {len(ticks)} frames over {span:.1f} s "
          f"({len(ticks) / span:.1f}/s of 120)")
    print(f"  vector pattern: best rotation {rot}, rms {rms:.1f} us "
          f"(drift {slope * 120:.1f} us/s); next-best rotation rms {others[0]:.1f} us")
    print(f"  no offset (flat): rms {flat:.1f} us")
    print("  VERDICT:", "matches the vectors" if rms < 25 and others[0] > 4 * rms
          else "flat (offset off)" if flat < 25 else "no match")


def fit_one(ticks, pat, rot):
    rotated = tuple(pat[(i + rot) % SLOTS] for i in range(SLOTS))
    t0 = ticks[0]
    ks = [round((t - t0) / PERIOD) for t in ticks]
    res = [(t - t0 - k * PERIOD) * US_PER_TICK - rotated[k % SLOTS] for t, k in zip(ticks, ks)]
    n = len(res)
    mk, my = sum(ks) / n, sum(res) / n
    sxx = sum((k - mk) ** 2 for k in ks) or 1.0
    slope = sum((k - mk) * (v - my) for k, v in zip(ks, res)) / sxx
    return (sum((v - (my + slope * (k - mk))) ** 2 for k, v in zip(ks, res)) / n) ** 0.5


if __name__ == "__main__":
    main()
