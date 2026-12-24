#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room. The frames are radiant/samples/spectrum_tx's; how the
# tinySA Ultra reads follows its firmware source (4f5396a: perform() and
# update_rbw() in sa_core.c, SAMPLE_COUNT 1 in si4468.c).
"""How far can tinysa_compare.py's figures be trusted? A model, no hardware.

It makes GFSK bursts (1 Mbit/s, BT 0.5) with the bits spectrum_tx sends, puts
them behind the analyser's filter, reads one moment per point and pass as the
firmware does, and judges the max holds with tinysa_compare.py's own code. It is
where WIDENS and the numbers of sweeps in that file come from.

  python tools/tinysa_width_sim.py widens   what the 100 kHz average adds
  python tools/tinysa_width_sim.py verdicts false passes and failures
  python tools/tinysa_width_sim.py density  the 3 kHz peak against sweeps
  python tools/tinysa_width_sim.py twice    what spur removal does to bursts

Needs numpy (the NCS Python has it). --trials N, --seed N. A few minutes each.

Assumed, not known: the shape of the 100 kHz filter (a Gaussian and a steep one
are both run), 10 us of averaging in the RSSI, and 0.58 ms a point.
"""
import argparse
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tinysa_compare as tc  # noqa: E402

FS = 8                                   # samples a bit, and MHz
BLE_HZ, NRF_HZ = 250e3, 165e3            # deviation
PERIOD = {"nrf": 494.0, "pb03f": 766.0, "radio_test": None}     # us, frame to frame
SWEEPS = {"nrf": tc.SpectrumTx.sweeps, "pb03f": tc.Pb03f.sweeps, "radio_test": tc.RadioTest.sweeps}
FILTERS = ("gaussian", "steep")
PASS_US = {100: 580.0, 3: 1930.0}


def frame_bits(pay, count, rng):
    """144 bits, as spectrum_tx's frames go out."""
    def bits(data, msb):
        return [(b >> (7 - k if msb else k)) & 1 for b in data for k in range(8)]

    def rand(n):
        return [int(x) for x in rng.integers(0, 256, n)]
    if pay == "ble":                     # preamble, access address, header, random and CRC
        return bits([0xAA, 0xD6, 0xBE, 0x89, 0x8E, 0x5A, 0x3C] + rand(11), False)
    if pay == "hr":
        a, b = (count * 853) & 0xFFFF, ((count + 1) * 853) & 0xFFFF
        data = [0x04, 0xFF, a & 255, a >> 8, b & 255, b >> 8, count & 255, 72]
    else:
        data = {"zero": [0x00] * 8, "ones": [0xFF] * 8, "alt": [0x55] * 8}.get(pay) or rand(8)
    return bits([0x55, 0xA6, 0xC5, 0xC7, 0x5E, 0x60, 0x05, 0x0A] + data + rand(2), True)


class Source:
    """Power behind the filter: [point, frame, microsecond]. A frame starts at 32
    us; `kind` radio_test never stops."""

    def __init__(self, kind, pay, dev, shape, rng, rbw=100, frames=250):
        self.kind, self.rng, self.rbw = kind, rng, rbw
        self.period = PERIOD[kind]
        half, sub = (2e6, 1) if rbw == 100 else (1e6, 3)
        us = 256 if rbw == 100 else 1024     # the 3 kHz filter rings on
        step = 2 * half / (tc.POINTS - 1) / sub
        self.sub, n = sub, us * FS
        self.f = -half - step * (sub // 2) + step * np.arange(tc.POINTS * sub)
        t = np.arange(-12, 13) / FS
        g = np.exp(-(t * 2 * np.pi * 0.5) ** 2 / (2 * np.log(2)))
        x = np.zeros((frames, n), complex)
        for k in range(frames):
            b = rng.integers(0, 2, us) if self.period is None else np.array(frame_bits(pay, k, rng))
            fm = np.convolve(np.repeat(2.0 * b - 1, FS), g / g.sum(), "same") * dev
            at = 0 if self.period is None else 32 * FS
            x[k, at:at + len(fm)] = np.exp(2j * np.pi * np.cumsum(fm) / (FS * 1e6))
        spec, fr = np.fft.fft(x), np.fft.fftfreq(n, 1 / (FS * 1e6))
        self.p = np.empty((len(self.f), frames, us), np.float32)
        for i, f in enumerate(self.f):
            d = np.abs(fr - f) / (rbw * 1e3)
            w = np.exp(-2 * np.log(2) * d ** 2) if shape == "gaussian" else np.where(
                d < 0.35, 1.0, np.where(d > 0.65, 0.0, np.cos(np.pi / 2 * (d - 0.35) / 0.3)))
            c = (np.arange(us) - us // 2 + round(f / (1e6 / us))) % n
            y = np.fft.ifft(np.fft.ifftshift(spec[:, c] * w[c], axes=1), axis=1) * us / n
            self.p[i] = np.abs(y) ** 2
        c = np.cumsum(np.concatenate([np.zeros_like(self.p[:, :, :10]), self.p], 2), 2)
        self.p = (c[:, :, 10:] - c[:, :, :-10]) / 10
        if self.period is None:
            self.p = self.p[:, :, 40:-40]

    def at(self, t):
        points, frames, us = self.p.shape
        i, out = np.arange(points), np.zeros(points)
        if self.period is None:
            return self.p[i, self.rng.integers(0, frames, points), self.rng.integers(0, us, points)]
        for back in range(int(us // self.period) + 1):  # what earlier frames left
            q = (t % self.period + back * self.period).astype(int)
            out += np.where(q < us, self.p[i, self.rng.integers(0, frames, points),
                                           np.minimum(q, us - 1)], 0)
        return out

    def sweep(self, twice=None):
        """dBm at each point, 0.5 dB steps, noise 65 dB down. twice: the second
        reading comes this many us later, and the lower one counts."""
        n = len(self.f)
        t = self.rng.uniform(0, 1e6) + np.arange(n) * PASS_US[self.rbw] * (2 if twice else 1)
        t += self.rng.uniform(0, 15, n)
        v = self.at(t)
        if twice:
            v = np.minimum(v, self.at(t + twice))
        v = v.reshape(-1, self.sub).max(1)
        return np.round(20 * np.log10(v + 10 ** -6.5)) / 2

    def hold(self, sweeps, **kw):
        return np.max([self.sweep(**kw) for _ in range(sweeps)], axis=0)

    def dense(self):
        """What an endless hold ends at."""
        return 10 * np.log10(self.p.max((1, 2)).reshape(-1, self.sub).max(1) + 10 ** -6.5)

    def judge(self, h):
        return tc.judged_width(list(self.f[self.sub // 2::self.sub]), [float(v) for v in h])


def khz(v):
    return "%4.0f +/- %2.0f" % (np.mean(v) / 1e3, np.std(v) / 1e3)


def widens(rng, trials):
    print("widths in kHz, mean +/- SD over runs; endless = a hold that never stops")
    cases = [("radio_test", "-", BLE_HZ), ("radio_test", "-", NRF_HZ)]
    cases += [(k, p, d) for k in ("nrf", "pb03f") for d in (BLE_HZ, 205e3, 190e3, NRF_HZ)
              for p in ("ble", "prbs", "hr")]
    cases += [("nrf", p, BLE_HZ) for p in ("zero", "ones", "alt")]
    for kind, pay, dev in cases:
        for shape in FILTERS:
            s = Source(kind, pay, dev, shape, rng)
            w = [s.judge(s.hold(SWEEPS[kind])) for _ in range(trials)]
            raw, wide = [x["raw"] for x in w], [x["width"] for x in w]
            print("%-10s %-4s %3.0f kHz %-8s endless %3.0f | raw %s | smoothed %s | adds %+3.0f" % (
                kind, pay, dev / 1e3, shape, s.judge(s.dense())["raw"] / 1e3, khz(raw), khz(wide),
                (np.mean(wide) - np.mean(raw)) / 1e3), flush=True)


def as_trace(s, h, sweeps, name=""):
    f = [float(x) for x in s.f + 2457e6]
    return {"f": f, "dbm": [float(v) - 30 for v in h], "bg": [-100.0] * len(f),
            "meta": {"sweeps": sweeps, "session": "s"}}


def verdicts(rng, trials):
    """tinysa_compare's own judge(), on traces from the model."""
    trusted = dict.fromkeys(FILTERS, None)
    for shape in FILTERS:
        src = {m: Source("radio_test", "-", d, shape, rng) for m, d in (("ble", BLE_HZ), ("nrf", NRF_HZ))}
        ok, repeat, why = 0, 0, {}
        for _ in range(trials):
            t = {"trust_%s_%d" % (m, i): as_trace(s, s.hold(SWEEPS["radio_test"]), 0)
                 for m, s in src.items() for i in (1, 2, 3)}
            rows, good = tc.judge_trust({"t": {"kind": "radio_test", "traces": t}})
            ok, repeat = ok + good, repeat + ("repeats" in rows[-1][4])
            trusted[shape] = trusted[shape] or t
        print("trust, %-8s: passes %.0f %%, three runs further apart than 5 %%: %.0f %%"
              % (shape, 100 * ok / trials, 100 * repeat / trials), flush=True)
    print("one RF channel of a run: how often each verdict falls")
    for kind in ("nrf", "pb03f"):
        n = SWEEPS[kind]
        for shape in FILTERS:
            ref = Source(kind, "ble", BLE_HZ, shape, rng)
            for dev in (BLE_HZ, 205e3, 190e3, NRF_HZ):
                src = {p: Source(kind, p, dev, shape, rng) for p in tc.JUDGED}
                got = {"conv": [], "prbs": [], "hr": []}
                for _ in range(trials):
                    a, b = src["prbs"].hold(n), src["prbs"].hold(n)
                    t = {"conv_rf57_prbs": as_trace(ref, np.maximum(a, b), 2 * n),
                         "conv_rf57_prbs_half1": as_trace(ref, a, n),
                         "conv_rf57_prbs_half2": as_trace(ref, b, n),
                         "bw_rf57_ble": as_trace(ref, ref.hold(n), n)}
                    t.update({"bw_rf57_" + p: as_trace(ref, s.hold(n), n) for p, s in src.items()})
                    rows = {r[2]: r[3] for r in tc.judge_run(
                        "m", {"kind": "nrf-ble", "traces": t}, t, True) if r[3] != "MISSING"}
                    got["conv"].append(rows["conv_rf57_prbs"] == "PASS")
                    # As if the sweeps had been shown to be enough.
                    t["conv_rf57_prbs"] = t["conv_rf57_prbs_half1"] = t["conv_rf57_prbs_half2"] = \
                        t["bw_rf57_ble"]
                    rows = {r[2]: r[3] for r in tc.judge_run(
                        "m", {"kind": "nrf-ble", "traces": t}, t, True) if r[3] != "MISSING"}
                    for p in src:
                        got[p].append(rows["bw_rf57_" + p] == "PASS")
                print("%-6s %-8s %3.0f kHz deviation, endless raw width %3.0f / %3.0f: conv passes "
                      "%3.0f %%, prbs passes %3.0f %%, hr passes %3.0f %%" % (
                          (kind, shape, dev / 1e3) + tuple(
                              src[p].judge(src[p].dense())["raw"] / 1e3 for p in src) +
                          tuple(100 * np.mean(got[k]) for k in ("conv", "prbs", "hr"))), flush=True)


def density(rng, trials):
    print("3 kHz peak, dB to an unmodulated carrier; one Gaussian filter")
    for kind in ("nrf", "pb03f"):
        peak = {}
        for pay in ("ble", "prbs", "hr", "zero"):
            s = Source(kind, pay, BLE_HZ, "gaussian", rng, rbw=3, frames=60)
            peak[pay] = np.array([np.maximum.accumulate([s.sweep().max() for _ in range(40)])
                                  for _ in range(trials)])
        for n in (3, 5, 10, 20, 40):
            v = {p: x[:, n - 1] for p, x in peak.items()}
            print("%-6s %2d sweeps: %s | more than 3 dB over ble: %s" % (
                kind, n, ", ".join("%s %.1f +/- %.1f" % (p, x.mean(), x.std()) for p, x in v.items()),
                ", ".join("%s %.0f %%" % (p, 100 * np.mean(np.subtract.outer(v[p], v["ble"]) > 3))
                          for p in ("prbs", "hr", "zero"))), flush=True)


def twice(rng, trials):
    print("readings within 200 kHz of the carrier that see the source (within 35 dB of its peak)")
    for kind in ("nrf", "pb03f"):
        s = Source(kind, "prbs", BLE_HZ, "gaussian", rng)
        near = np.abs(s.f) <= 200e3
        for gap in (None, 460.0, 520.0, 580.0, 640.0):
            v = np.array([s.sweep(twice=gap) for _ in range(10 * trials)])
            print("%-6s %s: %4.1f %%, peak after %d sweeps %.1f dB" % (
                kind, "one reading       " if gap is None else "lower of 2, %3.0f us" % gap,
                100 * np.mean(v[:, near] > -35), tc.PLACE_SWEEPS, v[:tc.PLACE_SWEEPS].max()), flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    what = {f.__name__: f for f in (widens, verdicts, density, twice)}
    ap.add_argument("what", choices=what)
    ap.add_argument("--trials", type=int, default=40)
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args()
    what[a.what](np.random.default_rng(a.seed), a.trials)


if __name__ == "__main__":
    main()
