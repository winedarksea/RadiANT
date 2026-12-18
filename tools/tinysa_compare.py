#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room. Written from docs/radiant-link-review.md ("Measure it
# with a low-cost analyser") and the tinySA serial console as tinysa.org and the
# tinySA firmware source document it.
"""Compare RadiANT's spectrum with BLE's on a tinySA Ultra.

The measurement the link review asks for, before any module claim rests on
Ble_1Mbit: does a RadiANT frame sent in BLE's modulation occupy the same
spectrum as BLE itself, and how does Nrf_1Mbit differ?

Steps, each written as CSV and PNG under --out, and a summary table:

  1. trust   the BLE reference must measure about 670 kHz and Nrf_1Mbit about
             470 kHz at -6 dB, or every bandwidth figure is rejected (the
             analyser, its RBW or the setup is not measuring what we think)
  2. bw      -6 dB bandwidth at 100 kHz RBW, host-side max hold
  3. psd     peak power density at 3 kHz RBW, for every payload
  4. edges   the band edges with the carrier at RF 2 and at RF 80
  5. harm    the second harmonic near 4.9 GHz (Ultra mode)

The sources are spectrum_tx (radiant/samples/spectrum_tx) in both modulations
and NCS's radio_test in ble_1Mbit modulated-carrier mode. The script stops and
asks the operator at each image swap: the session is attended.

  python tools/tinysa_compare.py --port COM20 --out build/tinysa_run
  python tools/tinysa_compare.py --simulate --out build/tinysa_sim

Keep the analyser input well below +6 dBm (its absolute maximum): put the
source at 0 dBm through 30 dB of attenuation, or use the antennas at a distance.

--simulate replaces the analyser with synthetic spectra (a main lobe that is
parabolic in dB and exactly 6 dB down at the given width, a noise floor, a
harmonic 40 dB down), so the analysis is tested without hardware
(tools/test_tinysa_compare.py).
"""
import argparse
import csv
import math
import os
import random
import struct
import sys
import time

# Expected -6 dB widths and how far a measurement may stray before the
# bandwidth step is rejected (the trust check).
TRUST = {"ble": 670e3, "nrf": 470e3}
TRUST_TOL = 0.25
POINTS = 450                         # the Ultra's maximum per scan
DBM_OFFSET = 174.0                   # scanraw: dBm = raw / 32 - 174 (Ultra)

SOURCES = [
    ("ble", "NCS radio_test, ble_1Mbit modulated carrier (the BLE reference)"),
    ("radiant_ble", "spectrum_tx built with CONFIG_RADIANT_NRF_TX_BLE_1MBIT=y"),
    ("nrf", "spectrum_tx built without it (Nrf_1Mbit)"),
]
PAYLOADS = ["zero", "ones", "alt", "prbs", "hr"]


# ── The analyser ──────────────────────────────────────────────────────────────

class TinySA:
    """The tinySA Ultra's USB console: commands end in CR, every character is
    echoed, every reply ends with the prompt 'ch> '. Lines are at most 48
    characters."""

    PROMPT = b"ch> "

    def __init__(self, port):
        import serial  # pyserial; only needed with a real analyser
        self.s = serial.Serial(port, 115200, timeout=2)
        self.s.reset_input_buffer()
        self.cmd("")

    def cmd(self, line, timeout=10.0):
        assert len(line) < 48, line
        self.s.write(line.encode() + b"\r")
        buf = b""
        end = time.time() + timeout
        while not buf.endswith(self.PROMPT):
            if time.time() > end:
                raise TimeoutError("no prompt after %r: %r" % (line, buf[-80:]))
            buf += self.s.read(self.s.in_waiting or 1)
        text = buf[:-len(self.PROMPT)].decode("latin1")
        # Drop the echo (the first line).
        return text.split("\r\n", 1)[1] if "\r\n" in text else ""

    def setup(self, rbw_khz, ultra=False):
        self.cmd("ultra %s" % ("on" if ultra else "off"))
        self.cmd("spur auto")
        self.cmd("rbw %g" % rbw_khz)

    def rbw_actual(self):
        return self.cmd("rbw").strip().splitlines()[-1]

    def scan(self, f0, f1, points=POINTS):
        """One sweep: (frequencies, dBm), from scanraw's '{' ('x' lo hi)* '}'."""
        self.s.write(b"scanraw %d %d %d\r" % (f0, f1, points))
        buf = b""
        end = time.time() + 60
        while not buf.endswith(b"}" + self.PROMPT):
            if time.time() > end:
                raise TimeoutError("scanraw did not finish")
            buf += self.s.read(self.s.in_waiting or 1)
        raw = buf[buf.index(b"{") + 1:buf.rindex(b"}")]
        vals = struct.unpack("<" + "xH" * points, raw[:3 * points])
        freqs = [f0 + (f1 - f0) * i / (points - 1) for i in range(points)]
        return freqs, [v / 32.0 - DBM_OFFSET for v in vals]


class SimSA:
    """Synthetic spectra for --simulate: what each source 'is' is set by
    set_source(), as an operator would swap images."""

    def __init__(self, seed=1):
        self.rng = random.Random(seed)
        self.src = "ble"
        self.payload = "prbs"
        self.rf = 57
        self.rbw = 100.0

    def setup(self, rbw_khz, ultra=False):
        self.rbw = rbw_khz

    def rbw_actual(self):
        return "%.1fkHz" % self.rbw

    def set_source(self, src, payload="prbs", rf=57):
        self.src, self.payload, self.rf = src, payload, rf

    def scan(self, f0, f1, points=POINTS):
        width = {"ble": 670e3, "radiant_ble": 680e3, "nrf": 470e3}[self.src]
        # A lobe exactly 6 dB down at +/- width/2 (parabolic in dB, i.e.
        # Gaussian in power); a narrower RBW holds less of the power.
        fc = (2400 + self.rf) * 1e6
        peak = 0.0 - 30.0 + 10 * math.log10(self.rbw / 1000.0)
        if self.payload in ("zero", "ones"):
            peak += 3.0          # a long run of one bit concentrates power
        freqs = [f0 + (f1 - f0) * i / (points - 1) for i in range(points)]
        out = []
        for f in freqs:
            p = peak - 6.0 * ((f - fc) / (width / 2)) ** 2
            h = peak - 40 - 6.0 * ((f - 2 * fc) / width) ** 2
            floor = -95.0 + self.rng.uniform(-2, 2)
            out.append(10 * math.log10(10 ** (p / 10) + 10 ** (h / 10) + 10 ** (floor / 10)))
        return freqs, out


# ── Analysis (pure: tested by --simulate) ─────────────────────────────────────

def max_hold(sa, f0, f1, sweeps):
    freqs, hold = sa.scan(f0, f1)
    for _ in range(sweeps - 1):
        _, d = sa.scan(f0, f1)
        hold = [max(a, b) for a, b in zip(hold, d)]
    return freqs, hold


def width_at(freqs, dbm, down_db=6.0):
    """Width between the outermost points within down_db of the peak, each
    edge interpolated linearly between the bins either side of it."""
    k = max(range(len(dbm)), key=dbm.__getitem__)
    level = dbm[k] - down_db
    lo = k
    while lo > 0 and dbm[lo - 1] >= level:
        lo -= 1
    hi = k
    while hi < len(dbm) - 1 and dbm[hi + 1] >= level:
        hi += 1

    def cross(i_in, i_out):
        if i_out < 0 or i_out >= len(dbm):
            return freqs[i_in]
        a, b = dbm[i_in], dbm[i_out]
        t = (a - level) / (a - b) if a != b else 0.0
        return freqs[i_in] + t * (freqs[i_out] - freqs[i_in])

    return cross(hi, hi + 1) - cross(lo, lo - 1), freqs[k], dbm[k]


def trust_ok(widths):
    """The trust check: BLE about 670 kHz and Nrf_1Mbit about 470 kHz."""
    bad = []
    for k, want in TRUST.items():
        got = widths.get(k)
        if got is None or abs(got - want) > TRUST_TOL * want:
            bad.append("%s measured %s, expected %.0f kHz +/- %.0f %%" % (
                k, "nothing" if got is None else "%.0f kHz" % (got / 1e3), want / 1e3,
                TRUST_TOL * 100))
    return not bad, bad


def edge_margin(freqs, dbm, limit_hz, side):
    """Level at the band edge (2400 or 2483.5 MHz) relative to the peak."""
    k = min(range(len(freqs)), key=lambda i: abs(freqs[i] - limit_hz))
    return dbm[k] - max(dbm)


# ── Output ────────────────────────────────────────────────────────────────────

def write_csv(path, freqs, dbm):
    with open(path, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["hz", "dbm"])
        for a, b in zip(freqs, dbm):
            w.writerow(["%.0f" % a, "%.2f" % b])


def write_png(path, title, traces):
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        return False
    fig, ax = plt.subplots(figsize=(8, 4))
    for label, (freqs, dbm) in traces.items():
        ax.plot([f / 1e6 for f in freqs], dbm, label=label, linewidth=1)
    ax.set_xlabel("MHz")
    ax.set_ylabel("dBm")
    ax.set_title(title)
    ax.grid(True, alpha=0.3)
    ax.legend()
    fig.tight_layout()
    fig.savefig(path, dpi=120)
    plt.close(fig)
    return True


# ── The sequence ──────────────────────────────────────────────────────────────

def ask(sim, sa, text, src, payload="prbs", rf=57):
    if sim:
        sa.set_source(src, payload, rf)
        return
    input("\n>>> %s\n    then press Enter: " % text)


def run(sa, out, sim, sweeps):
    os.makedirs(out, exist_ok=True)
    summary = []
    fc = 2457e6

    # 1 + 2: -6 dB bandwidth at 100 kHz RBW, max hold, every source.
    sa.setup(100)
    widths, traces = {}, {}
    for src, what in SOURCES:
        ask(sim, sa, "Source: %s, on RF 57 (2457 MHz), payload prbs. `start` it." % what, src)
        freqs, hold = max_hold(sa, fc - 2e6, fc + 2e6, sweeps)
        write_csv(os.path.join(out, "bw_%s.csv" % src), freqs, hold)
        w, fpk, ppk = width_at(freqs, hold)
        widths[src] = w
        traces[src] = (freqs, hold)
        summary.append(("bw", src, "-6 dB width %.0f kHz, peak %.1f dBm at %.3f MHz (RBW %s)" % (
            w / 1e3, ppk, fpk / 1e6, sa.rbw_actual())))
    write_png(os.path.join(out, "bw.png"), "-6 dB bandwidth, 100 kHz RBW, max hold", traces)
    ok, why = trust_ok(widths)
    summary.append(("trust", "-", "PASS" if ok else "FAIL: " + "; ".join(why)))
    if not ok:
        summary.append(("bw", "-", "bandwidth figures REJECTED (trust check failed)"))

    # 3: power density at 3 kHz RBW, every payload, both RadiANT modulations.
    sa.setup(3)
    for src in ("radiant_ble", "nrf"):
        traces = {}
        for pay in PAYLOADS:
            ask(sim, sa, "Source: %s, `pay %s`." % (dict(SOURCES)[src], pay), src, pay)
            freqs, hold = max_hold(sa, fc - 1e6, fc + 1e6, sweeps)
            write_csv(os.path.join(out, "psd_%s_%s.csv" % (src, pay)), freqs, hold)
            traces[pay] = (freqs, hold)
            summary.append(("psd", "%s/%s" % (src, pay), "peak %.1f dBm in 3 kHz" % max(hold)))
        write_png(os.path.join(out, "psd_%s.png" % src), "Power density, 3 kHz RBW: %s" % src, traces)

    # 4: band edges, carrier at RF 2 and RF 80.
    sa.setup(100)
    for src in ("radiant_ble", "nrf", "ble"):
        for rf, edge, f0, f1 in ((2, 2400e6, 2395e6, 2410e6), (80, 2483.5e6, 2473e6, 2488e6)):
            ask(sim, sa, "Source: %s on RF %d (`rf %d`)." % (dict(SOURCES)[src], rf, rf), src, rf=rf)
            freqs, hold = max_hold(sa, f0, f1, sweeps)
            write_csv(os.path.join(out, "edge_%s_rf%d.csv" % (src, rf)), freqs, hold)
            summary.append(("edge", "%s/rf%d" % (src, rf), "%.1f dB below the peak at %.1f MHz" % (
                -edge_margin(freqs, hold, edge, "lo" if rf == 2 else "hi"), edge / 1e6)))

    # 5: second harmonic, Ultra mode.
    sa.setup(100, ultra=True)
    for src in ("radiant_ble", "nrf", "ble"):
        ask(sim, sa, "Source: %s on RF 57 again (`rf 57`)." % dict(SOURCES)[src], src)
        freqs, hold = max_hold(sa, 2 * fc - 5e6, 2 * fc + 5e6, sweeps)
        write_csv(os.path.join(out, "harm_%s.csv" % src), freqs, hold)
        summary.append(("harm", src, "peak %.1f dBm near %.0f MHz" % (max(hold), 2 * fc / 1e6)))

    with open(os.path.join(out, "summary.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["step", "source", "result"])
        w.writerows(summary)
    for row in summary:
        print("%-6s %-18s %s" % row)
    return ok, widths, summary


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--port", help="the tinySA's serial port")
    ap.add_argument("--out", required=True)
    ap.add_argument("--sweeps", type=int, default=20, help="sweeps per max hold")
    ap.add_argument("--simulate", action="store_true")
    a = ap.parse_args()
    if a.simulate:
        sa = SimSA()
    elif a.port:
        sa = TinySA(a.port)
    else:
        ap.error("--port or --simulate")
    ok, _, _ = run(sa, a.out, a.simulate, a.sweeps if not a.simulate else 3)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
