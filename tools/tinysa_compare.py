#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room. Written from docs/radiant-link-review.md ("Measure it
# with a low-cost analyser") and the tinySA serial console as tinysa.org and the
# tinySA firmware source (4f5396a, the version on the bench) document it.
"""Compare RadiANT's spectrum with BLE's on a tinySA Ultra.

Does a RadiANT frame sent in BLE's modulation occupy the same spectrum as BLE
from the same radio? A comparison, not a conformance test. The method and the
limits are in radiant/samples/spectrum_tx/README.md.

  place    is a source at a good distance? Its peak must be -35 to -20 dBm
  trust    Nordic's radio_test, BLE and nRF 1 Mbit/s, three times each: until
           these come out right no bandwidth figure is used
  measure  one spectrum_tx image: bandwidth, power density, outside the band,
           second harmonic, and whether the sweeps are enough
  report   judge everything measured so far, write summary.csv and the plots.
           Exit code 0: all passed. 1: something failed, is missing or cannot
           be told. 2: nothing failed, but there are rows for the owner

  python tools/tinysa_compare.py place   --sa COM19 --source radio_test:COM5 --dbm -20
  python tools/tinysa_compare.py trust   --sa COM19 --source radio_test:COM5 --out build/tsa \\
      --image build/rt_52/merged.hex
  python tools/tinysa_compare.py measure --sa COM19 --source nrf-ble:COM8 --out build/tsa \\
      --name feather --dbm 0 --image build/st_fb/spectrum_tx/zephyr/zephyr.uf2
  python tools/tinysa_compare.py report  --out build/tsa --expect feather_0dBm,pb03f_0dBm

Sources: radio_test (NCS's sample), nrf-ble and nrf-narrow (spectrum_tx built
with CONFIG_RADIANT_NRF_TX_BLE_1MBIT=y, the default, and =n; the image says
which it is, and the wrong one is refused), pb03f (port/phy62xx/spectrum_tx). The tool drives
them over their consoles; swapping an image is a separate step, between runs.

Each trace is a CSV, saved when it finishes. Running the same command again
measures what is missing, always together with what it is compared with, so that
no comparison mixes two placements (--redo measures it all again). `report`
needs matplotlib and fails without it.

--simulate replaces the analyser and the source with fakes at the serial port,
so everything above that is tested without hardware.
"""
import argparse
import csv
import datetime
import hashlib
import json
import math
import os
import random
import re
import signal
import struct
import sys
import time
import uuid

POINTS = 450                         # the Ultra's maximum per scan
DBM_OFFSET = 174.0                   # scanraw: dBm = raw / 32 - 174 (Ultra)

# Limits (the plan of 2026-12-24, radiant/samples/spectrum_tx/README.md).
TRUST = {"ble": 670e3, "nrf": 470e3}  # expected -6 dB widths, simulated
TRUST_TOL = 0.25
TRUST_REPEAT = 0.05
TRUST_NRF_MAX = 550e3
TRUST_RATIO = 1.25
TRUST_CENTRE = 100e3
TRUST_RUNS = 3
BW_MIN = 550e3
BW_OWNER = 500e3
BW_REF_TOL = 0.15
PSD_OWNER_DB = 3.0
OUT_DOWN_DB = 20.0
WORSE_DB = 2.0
SEEN_DB = 10.0                       # above background: detected
BW_SEEN_DB = 20.0                    # above background: good for a bandwidth
AGREE_DB, AGREE_WIDTH = 0.5, 0.05    # the sweeps used against twice as many
SMOOTH_HZ = 100e3                    # power average before the 6 dB points
# What that average adds to a width, least and most over the modes, payloads and
# filter shapes of tools/tinysa_width_sim.py. A limit is held against the
# stricter end, so the average never makes one easier.
WIDENS = (10e3, 60e3)
READ_DB = 1.0                        # how far a max hold's level may be off
LEVEL = (-35.0, -20.0)               # where a source should peak, 100 kHz
STOP_DBM = -10.0                     # the tool stops above this

BAND = (2400e6, 2483.5e6)
MODES = {"zero": 0, "ones": 1, "alt": 2, "prbs": 3, "hr": 4, "ble": 5}
JUDGED = ("prbs", "hr")
PAYLOADS = ("ble", "prbs", "hr", "zero", "ones", "alt")
GROUPS = ("conv", "bw", "psd", "edge", "harm")
SETTLE_S = 0.5                       # no byte for this long: a sweep has ended
PLACE_SWEEPS = 20
LEVEL_SWEEPS = 40                    # traces read for their peak only
FRAME_S = 144e-6                     # 18 bytes at 1 Mbit/s, every spectrum_tx frame
MAX_LOST = 0.01                      # frames failed or refused, of those sent
SPUR_RATIO = 0.75                    # one reading a point against two: about 0.5


class Stop(Exception):
    """Something that ends the session: the source is stopped and the analyser
    restored on the way out."""


# ── The analyser ──────────────────────────────────────────────────────────────

class TinySA:
    """The tinySA Ultra's USB console: commands end in CR, every character is
    echoed, every reply ends with the prompt 'ch> '. Lines are at most 48
    characters.

    With `ultra on` and its spur removal on automatic, the firmware reads every
    point above 700 MHz twice and keeps the LOWER value (perform() in
    sa_core.c). A reading is one RSSI sample, so a source that sends bursts is
    then understated, or not seen at all: both samples must fall in a burst.
    open() turns that off and proves it from the sweep time.

    Only the commands below are ever sent. Anything that could make it
    transmit, change its calibration or save a setting is refused, `ultra off`
    too: 2.4 GHz needs Ultra mode."""

    PROMPT = b"ch> "
    ALLOWED = re.compile(
        r"|version|vbat|status|sweep|rbw|attenuate"      # queries
        r"|pause|resume|ultra on|lna off|spur (off|auto)"
        r"|rbw (auto|3|100)|attenuate (0|10|auto)|sweep 0 5500000000 450"
        r"|scanraw (2[34]\d{8} 2[345]\d{8}|4[89]\d{8} 4[89]\d{8}) 450")
    # As it was found on 2026-12-24, and as it is left. The attenuation goes
    # before these: automatic or 0, as open() found it. Spur removal cannot be
    # asked for: automatic is the firmware's default and fits that day's times.
    RESTORE = ("spur auto", "rbw auto", "sweep 0 5500000000 450", "resume")

    def __init__(self, port):
        self.s = port
        self.clock = getattr(port, "clock", time.perf_counter)
        self.took = 0.0                  # seconds, the last sweep
        self.scale = 1.0                 # its sweeps against sweep_s()
        self.found_att = "attenuate 0"
        self.rbw = self.att = None
        self.s.reset_input_buffer()
        self.cmd("")
        self.state = {k: self.cmd(k).strip()
                      for k in ("version", "vbat", "status", "sweep", "rbw", "attenuate")}
        if "tinySA4" not in self.state["version"]:
            raise Stop("not a tinySA Ultra: %r" % self.state["version"])

    def _send(self, line):
        if len(line) >= 48 or not self.ALLOWED.fullmatch(line):
            raise Stop("refused to send %r to the analyser" % line)
        self.s.write(line.encode() + b"\r")

    def cmd(self, line, timeout=10.0):
        self._send(line)
        buf = b""
        end = time.time() + timeout
        while not buf.endswith(self.PROMPT):
            if time.time() > end:
                raise Stop("analyser: no prompt after %r: %r" % (line, buf[-80:]))
            buf += self.s.read(self.s.in_waiting or 1)
        text = buf[:-len(self.PROMPT)].decode("latin1")
        # Drop the echo (the first line).
        reply = text.split("\r\n", 1)[1] if "\r\n" in text else ""
        if " " in line and ("usage" in reply or "?" in reply):
            raise Stop("analyser: %r answered %r" % (line, reply))
        return reply

    def open(self):
        """Paused between scans, so its own auto attenuation has nothing to
        act on (it only runs with the instrument's own sweep). The source must
        be off: until the proof is through, a burst may go unseen."""
        for line in ("pause", "ultra on", "lna off"):
            self.cmd(line)
        # The query does not say whether 0 dB is automatic. `attenuate auto`
        # changes nothing if it is, and starts at 30 dB if it was not.
        self.cmd("attenuate auto")
        if self.attenuation() == float(self.state["attenuate"].splitlines()[-1]):
            self.found_att = "attenuate auto"
        self.setup(100)
        t = {}
        for how in ("auto", "off"):
            self.cmd("spur " + how)
            t[how] = min(self._time(2455e6, 2459e6) for _ in range(3))
        self.state["sweep_s"] = {k: round(v, 3) for k, v in t.items()}
        if not t["off"] < SPUR_RATIO * t["auto"]:
            raise Stop("analyser: a sweep takes %.2f s with `spur off` and %.2f s with `spur auto`. "
                       "It should be about half, so spur removal may still be on, and bursts then "
                       "go unseen: no level could be trusted. The source was not switched on"
                       % (t["off"], t["auto"]))
        self.scale = t["off"] / sweep_s(2455e6, 2459e6, 100)

    def _time(self, f0, f1):
        self.scan(f0, f1)
        return self.took

    def attenuation(self):
        return float(self.cmd("attenuate").strip().splitlines()[-1])

    def setup(self, rbw_khz, att=0):
        if self.rbw != rbw_khz:
            self.cmd("rbw %g" % rbw_khz)
            got = self.cmd("rbw").strip().splitlines()[-1]
            m = re.fullmatch(r"([\d.]+)(k?)Hz", got)
            if not m or abs(float(m[1]) * (1 if m[2] else 1e-3) - rbw_khz) > 0.01 * rbw_khz:
                raise Stop("analyser: asked for an RBW of %g kHz, it says %r" % (rbw_khz, got))
            self.rbw = rbw_khz
        if self.att != att:
            self.cmd("attenuate %d" % att)
            got = self.attenuation()
            if got != att:
                raise Stop("analyser: asked for %d dB attenuation, it says %g" % (att, got))
            self.att = att

    def scan(self, f0, f1):
        """One sweep: (frequencies, dBm), from scanraw's '{' ('x' lo hi)* '}'.

        The firmware steps by (stop - start) / points and leaves the stop out,
        so it is asked for one step more and the last point is f1 (to within
        450 Hz). It fills a step wider than half the RBW with several readings
        and returns the highest, and it adds the attenuation back."""
        f0 = int(f0)
        step = round((f1 - f0) / (POINTS - 1))
        t0 = self.clock()
        self._send("scanraw %d %d %d" % (f0, f0 + step * POINTS, POINTS))
        buf = b""
        end = time.time() + 60
        while not buf.endswith(b"}" + self.PROMPT):
            if time.time() > end:
                raise Stop("analyser: scanraw did not finish")
            buf += self.s.read(self.s.in_waiting or 1)
        self.took = self.clock() - t0
        raw = buf[buf.find(b"{") + 1:-len(b"}" + self.PROMPT)]
        if b"{" not in buf or len(raw) != 3 * POINTS or set(raw[::3]) != {0x78}:
            raise Stop("analyser: a broken sweep (%d bytes)" % len(raw))
        vals = struct.unpack("<" + "xH" * POINTS, raw)
        return ([f0 + step * i for i in range(POINTS)],
                [v / 32.0 - DBM_OFFSET for v in vals])

    def restore(self):
        """Leave it as it was found. Tries every step, whatever happened
        before; returns what failed."""
        # A sweep that was interrupted is still coming in: let it finish.
        failed = []
        quiet = time.time()
        end = quiet + 60
        try:
            while time.time() - quiet < SETTLE_S and time.time() < end:
                if self.s.in_waiting:
                    self.s.read(self.s.in_waiting)
                    quiet = time.time()
                else:
                    time.sleep(0.02)
        except Exception as e:  # noqa: BLE001 - unplugged: say so, do not raise
            failed.append("its port: %s" % e)
        for line in ("", self.found_att) + self.RESTORE:
            try:
                self.cmd(line)
            except Exception as e:  # noqa: BLE001 - go on with the rest
                failed.append("%r: %s" % (line, e))
        return failed


def sweep_s(f0, f1, rbw):
    """About how long a sweep takes with spur removal off: half of what the
    bench measured on 2026-12-24 with it on."""
    step = (f1 - f0) / (POINTS - 1)
    sub = max(1, math.ceil(2 * step / (rbw * 1e3)))     # update_rbw() in sa_core.c
    return POINTS * sub * (1.93e-3 if rbw == 3 else 0.58e-3 if sub == 1 else 0.46e-3)


# ── The sources ───────────────────────────────────────────────────────────────

class Source:
    """A transmitter on a serial console. `sweeps` and `psd_sweeps` are how many
    a max hold needs at its duty cycle (tools/tinysa_width_sim.py)."""

    duty = 1.0                           # the part of the time it is on the air
    min_frames_s = 0

    def __init__(self, port):
        self.s = port
        self.s.reset_input_buffer()

    def ask(self, line, until, timeout=3.0):
        self.s.reset_input_buffer()
        self.s.write(line.encode() + b"\r")
        buf = b""
        end = time.time() + timeout
        while True:
            buf += self.s.read(self.s.in_waiting or 1)
            text = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", buf.decode("latin1"))
            m = re.search(until, text)
            if m:
                return text, m
            if time.time() > end:
                raise Stop("source: %r answered %r" % (line, text[-200:]))

    def check_rate(self, line, sent, lost, rate):
        """Is it sending as it should? Its rate gives the duty cycle."""
        if rate < self.min_frames_s:
            raise Stop("source: under %d frames/s: %r" % (self.min_frames_s, line))
        if lost > MAX_LOST * sent:
            raise Stop("source: more than %g %% of its frames failed or were refused: %r"
                       % (100 * MAX_LOST, line))
        self.duty = min(1.0, rate * FRAME_S)


class ZephyrShell(Source):
    PROMPT = r"~\$ "

    def __init__(self, port):
        super().__init__(port)
        self.ask("", self.PROMPT)

    def cmd(self, line, want=None):
        text, _ = self.ask(line, self.PROMPT)
        m = re.search(want or "", text)
        if not m:
            raise Stop("source: %r answered %r, not %r" % (line, text, want))
        return m


class SpectrumTx(ZephyrShell):
    """radiant/samples/spectrum_tx. `modulation` is what the build must be."""

    # About 2990 frames/s on the nRF54L15 (measured). An nRF52 needs 160 us more
    # ahead of each frame (ARM_LEAD_US): about 2000, from the code.
    min_frames_s = 1700
    sweeps, psd_sweeps = 60, 5

    STATS = (r"(\w+), rf (\d+), (-?\d+) dBm, pay (\w+), (\w+) \| sent (\d+) failed (\d+) "
             r"refused (\d+) \(last -?\d+\) \| (\d+) frames/s[^\r\n]*")
    MODE = r"MODE register -?\d+ (\w+)"

    def __init__(self, port, modulation):
        super().__init__(port)
        self.modulation = modulation
        self.payloads = PAYLOADS if modulation == "Ble_1Mbit" else PAYLOADS[1:]
        self.want = None
        got = self.cmd("stats", self.STATS)[1]
        if got != modulation:
            raise Stop("this image transmits in %s, and %s was asked for: rebuild with "
                       "CONFIG_RADIANT_NRF_TX_BLE_1MBIT=%s"
                       % (got, modulation, "y" if modulation == "Ble_1Mbit" else "n"))
        self.stop()

    def start(self, rf, pay, dbm):
        self.stop()
        self.cmd("rf %d" % rf, r"rf %d \(" % rf)
        m = self.cmd("pwr %d" % dbm, r"pwr %d dBm \(backend range (-?\d+)\.\.(-?\d+)" % dbm)
        if not int(m[1]) <= dbm <= int(m[2]):
            raise Stop("source: %d dBm is outside %s..%s" % (dbm, m[1], m[2]))
        self.cmd("pay %s" % pay)
        self.cmd("stats reset")
        self.cmd("start", "started")
        self.want = (self.modulation, str(rf), str(dbm), pay, "running")
        self.status(settle=True)

    def stop(self):
        self.cmd("stop", "stopped")

    def status(self, settle=False):
        """What it is sending, checked against what was asked for."""
        m = self.cmd("stats", self.STATS)
        if m.groups()[:5] != self.want:
            raise Stop("source: asked for %s, it says %r" % (self.want, m[0]))
        # What the radio sent, not what the build meant. "none": no frame yet.
        mode = re.search(self.MODE, m[0])
        if not mode:
            raise Stop("this image does not report the RADIO's MODE register: build a new one")
        if mode[1] != self.modulation and not (settle and mode[1] == "none"):
            raise Stop("source: the RADIO's MODE register is %s, not %s: %r"
                       % (mode[1], self.modulation, m[0]))
        if not settle:
            self.check_rate(m[0], int(m[6]), int(m[7]) + int(m[8]), int(m[9]))
        return m[0]


class Pb03f(Source):
    """radiant/port/phy62xx/spectrum_tx, already loaded into RAM."""

    min_frames_s = 1100                  # it sends 1306
    sweeps, psd_sweeps = 100, 10

    payloads = PAYLOADS
    STATS = (r"rf (\d+) pattern (\d+) power (-?\d+) dBm (\w+) \| sent (\d+) failed (\d+) "
             r"refused (\d+) \(last -?\d+\) \| (\d+) frames/s[^\r\n]*")

    def __init__(self, port):
        super().__init__(port)
        self.want = None
        self.s.write(b"\r")              # ends whatever half a line it holds
        time.sleep(0.1)
        self.stop()

    def start(self, rf, pay, dbm):
        if dbm not in (0, 5):
            raise Stop("the PB-03F image sends at 0 or +5 dBm, not %d" % dbm)
        self.stop()
        self.ask("P %d" % dbm, r"P %d dBm" % dbm)
        self.ask("T %d %d 0" % (rf, MODES[pay]), r"T rf %d \(\d+ MHz\) pattern" % rf)
        self.want = (str(rf), str(MODES[pay]), str(dbm), "running")
        self.status(settle=True)

    def stop(self):
        self.ask("H", self.STATS)

    def status(self, settle=False):
        _, m = self.ask("S", self.STATS)
        if m.groups()[:4] != self.want:
            raise Stop("source: asked for %s, it says %r" % (self.want, m[0]))
        if not settle:
            self.check_rate(m[0], int(m[5]), int(m[6]) + int(m[7]), int(m[8]))
        return m[0]


class RadioTest(ZephyrShell):
    """NCS's radio_test. The "payload" is its modulation, ble or nrf. It sends
    one packet right after another, so it is on all the time."""

    payloads = ("ble", "nrf")
    sweeps, psd_sweeps = 160, 0          # three runs must repeat within 5 %

    def __init__(self, port):
        super().__init__(port)
        self.last = ""
        self.stop()

    def start(self, rf, pay, dbm):
        self.stop()
        mode = {"ble": "ble_1Mbit", "nrf": "nrf_1Mbit"}[pay]
        self.cmd("data_rate %s" % mode, "Data rate: .*%s" % mode.upper())
        self.cmd("transmit_pattern pattern_random")
        self.cmd("start_channel %d" % rf, "Start channel set to: %d" % rf)
        self.cmd("output_power %s%ddBm" % ("neg" if dbm < 0 else "pos", abs(dbm)),
                 r"TX power ?: %d\b" % dbm)
        self.cmd("start_tx_modulated_carrier", "Start the modulated TX carrier")
        self.last = "radio_test %s, rf %d, %d dBm" % (mode, rf, dbm)

    def stop(self):
        self.cmd("cancel")

    def status(self, settle=False):
        return self.last                 # it has no counters


SOURCES = {
    "radio_test": RadioTest,
    "nrf-ble": lambda p: SpectrumTx(p, "Ble_1Mbit"),
    "nrf-narrow": lambda p: SpectrumTx(p, "Nrf_1Mbit"),
    "pb03f": Pb03f,
}


SWEEPS = {"radio_test": RadioTest.sweeps, "nrf-ble, nrf-narrow": SpectrumTx.sweeps,
          "pb03f": Pb03f.sweeps}


# ── Analysis (pure) ───────────────────────────────────────────────────────────

def width_at(freqs, dbm, down_db=6.0):
    """The -6 dB width, twice: between the outermost points within down_db of
    the peak (what is judged), and out from the peak to the first dip below
    that. Edges are interpolated. `inside` is false if the sweep ends before
    the signal does."""
    n = len(dbm)
    k = max(range(n), key=dbm.__getitem__)
    level = dbm[k] - down_db

    def cross(i, o):
        if not 0 <= o < n:
            return freqs[i]
        return freqs[i] + (dbm[i] - level) / (dbm[i] - dbm[o]) * (freqs[o] - freqs[i])

    lo = next(i for i in range(n) if dbm[i] >= level)
    hi = next(i for i in reversed(range(n)) if dbm[i] >= level)
    a = b = k
    while a > 0 and dbm[a - 1] >= level:
        a -= 1
    while b < n - 1 and dbm[b + 1] >= level:
        b += 1
    f_lo, f_hi = cross(lo, lo - 1), cross(hi, hi + 1)
    return {"width": f_hi - f_lo, "to_dip": cross(b, b + 1) - cross(a, a - 1),
            "centre": (f_lo + f_hi) / 2, "peak": dbm[k], "f_peak": freqs[k],
            "lo": lo, "hi": hi, "inside": lo > 0 and hi < n - 1}


def smooth(freqs, dbm):
    """The power averaged over SMOOTH_HZ around each point. A max hold of bursts
    is ragged: without this the outermost point 6 dB down differs by up to
    100 kHz between runs that changed nothing."""
    half = round(SMOOTH_HZ / (freqs[1] - freqs[0])) // 2
    mw = [10 ** (v / 10) for v in dbm]
    out = []
    for i in range(len(mw)):
        part = mw[max(0, i - half):i + half + 1]
        out.append(10 * math.log10(sum(part) / len(part)))
    return out


def judged_width(freqs, dbm):
    """width_at() of the smoothed trace. `least` and `most` are the ends of the
    raw widths it can stand for, and `raw` is this trace's own, unsmoothed."""
    w, raw = width_at(freqs, smooth(freqs, dbm)), width_at(freqs, dbm)
    return dict(w, least=w["width"] - WIDENS[1], most=w["width"] - WIDENS[0], raw=raw["width"],
                to_dip=raw["to_dip"], peak=raw["peak"], inside=w["inside"] and raw["inside"])


def seen(dbm, bg):
    """(level, index) of the strongest point at least SEEN_DB above the
    background at that point, or None: not detected."""
    pts = [(v, i) for i, (v, b) in enumerate(zip(dbm, bg)) if v >= b + SEEN_DB]
    return max(pts) if pts else None


def lobe(t):
    """judged_width() of a trace, and why it is no bandwidth figure (or None)."""
    w = judged_width(t["f"], t["dbm"])
    over = w["peak"] - max(t["bg"][w["lo"]:w["hi"] + 1])
    if over < BW_SEEN_DB:
        return w, "only %.1f dB above the background" % over
    if not w["inside"]:
        return w, "wider than the sweep"
    return w, None


def worse_than_ref(t, ref):
    """(level, dB above the reference) of what stands out of the background in
    t, or None. A reference that is itself not detected counts with its reading
    at the same frequency, which is at most the background there."""
    hit = seen(t["dbm"], t["bg"])
    if hit is None:
        return None
    r = seen(ref["dbm"], ref["bg"])
    return hit[0], hit[0] - max(ref["dbm"][hit[1]], r[0] if r else -math.inf), hit[1]


# ── Traces on disk ────────────────────────────────────────────────────────────

def write_atomic(path, text):
    with open(path + ".tmp", "w", newline="", encoding="utf-8") as f:
        f.write(text)
    os.replace(path + ".tmp", path)


def save_trace(path, freqs, dbm, meta):
    write_atomic(path, "# %s\nhz,dbm\n%s" % (
        json.dumps(meta), "".join("%.0f,%.2f\n" % p for p in zip(freqs, dbm))))


def load_trace(path):
    with open(path, encoding="utf-8") as f:
        meta = json.loads(f.readline()[1:])
        rows = list(csv.reader(f))[1:]
    return {"f": [float(r[0]) for r in rows], "dbm": [float(r[1]) for r in rows], "meta": meta}


def load_run(d):
    """Every trace of a run, each with its background beside it."""
    all_ = {name: load_trace(os.path.join(d, name))
            for name in sorted(os.listdir(d)) if name.endswith(".csv")}
    return {name[:-4]: dict(t, bg=all_[t["meta"]["bg"]]["dbm"])
            for name, t in all_.items() if not name.startswith("bg_")}


# ── Measuring ─────────────────────────────────────────────────────────────────

class Step:
    """One trace: a setting of the source and a sweep of the analyser. The steps
    of one `unit` are compared with each other and are measured in one go."""

    def __init__(self, group, unit, name, rf, pay, f0, f1, rbw=100, sweeps=20, att=0):
        self.group, self.unit, self.name, self.rf, self.pay = group, unit, name, rf, pay
        self.f0, self.f1, self.rbw, self.sweeps, self.att = f0, f1, rbw, sweeps, att

    def range(self):
        return "%s_%d_%d_%dk_%ddB" % (self.group, self.f0 / 1e6, self.f1 / 1e6, self.rbw, self.att)

    def files(self):
        return [self.name + x for x in (("", "_half1", "_half2") if self.group == "conv" else ("",))]

    def seconds(self):
        return self.sweeps * sweep_s(self.f0, self.f1, self.rbw)


def fc_of(rf):
    return (2400 + rf) * 1e6


def steps_for(payloads, sweeps=60, psd_sweeps=5):
    """Everything `measure` does, in order; the reference beside what it is
    compared with."""
    out = []

    def around(group, unit, name, rf, pay, half=2e6, **kw):
        kw.setdefault("sweeps", sweeps)
        out.append(Step(group, unit, name, rf, pay, fc_of(rf) - half, fc_of(rf) + half, **kw))

    judged = [p for p in payloads if p in JUDGED + ("ble",)]
    around("conv", "conv", "conv_rf57_prbs", 57, "prbs", sweeps=2 * sweeps)
    for rf in (2, 57, 80):
        for pay in payloads:
            around("bw", "bw_rf%d" % rf, "bw_rf%d_%s" % (rf, pay), rf, pay)
    for pay in payloads:
        around("psd", "psd", "psd_rf57_%s" % pay, 57, pay, half=1e6, rbw=3, sweeps=psd_sweeps)
    for rf, f0, f1 in ((2, 2310e6, BAND[0]), (80, BAND[1], 2500e6)):
        unit = "edge_rf%d" % rf
        for pay in judged:
            around("edge", unit, "band_rf%d_%s" % (rf, pay), rf, pay, sweeps=LEVEL_SWEEPS)
            out.append(Step("edge", unit, "edge_rf%d_%s" % (rf, pay), rf, pay, f0, f1,
                            sweeps=LEVEL_SWEEPS))
    for pay in judged:
        for att in (0, 10):
            around("harm", "harm", "fund_rf57_%s_att%d" % (pay, att), 57, pay, att=att,
                   sweeps=LEVEL_SWEEPS)
            out.append(Step("harm", "harm", "harm_rf57_%s_att%d" % (pay, att), 57, pay,
                            2 * fc_of(57) - 5e6, 2 * fc_of(57) + 5e6, sweeps=sweeps, att=att))
    return out


def trust_steps(sweeps=160):
    return [Step("trust", "trust_%s_%d" % (m, i), "trust_%s_%d" % (m, i), 57, m,
                 fc_of(57) - 2e6, fc_of(57) + 2e6, sweeps=sweeps)
            for i in range(1, TRUST_RUNS + 1) for m in ("ble", "nrf")]


def hold(sa, st, bg=None):
    """Max hold over a step's sweeps, done here: the tinySA has no command for
    it. Returns the frequencies, the hold, the holds of its two halves and,
    given a background, how many of the readings within 200 kHz of the carrier
    stood out of it. That is about the source's duty cycle if single bursts are
    seen as they should be."""
    halves, hits, near = [None, None], 0, []
    for n in range(st.sweeps):
        freqs, d = sa.scan(st.f0, st.f1)
        if max(d) > STOP_DBM:
            raise Stop("%.1f dBm at the analyser: move the source away" % max(d))
        k = 2 * n // st.sweeps
        halves[k] = d if halves[k] is None else [max(a, b) for a, b in zip(halves[k], d)]
        if bg is not None:
            near = near or [i for i, f in enumerate(freqs) if abs(f - fc_of(st.rf)) <= 200e3]
            hits += sum(d[i] >= bg[i] + SEEN_DB for i in near)
    done = [x for x in halves if x is not None]
    return freqs, [max(v) for v in zip(*done)], done, hits / (len(near) * st.sweeps) if near else None


def precheck(sa, rf):
    """The level before anything else is swept with the source on: the whole
    band, then its channel three times. One sweep of the band is only a dozen
    samples of the signal, which a source that is on 19 % of the time can slip
    through; three of the channel are over a hundred."""
    sa.setup(100)
    for f0, f1 in (BAND,) + ((fc_of(rf) - 2e6, fc_of(rf) + 2e6),) * PRE_NARROW:
        _, d = sa.scan(f0, f1)
        if max(d) > STOP_DBM:
            raise Stop("%.1f dBm at the analyser: move the source away" % max(d))


PRE_NARROW = 3
PRECHECK_S = sweep_s(*BAND, 100) + PRE_NARROW * sweep_s(2455e6, 2459e6, 100)
COMMANDS_S = 1.0                     # the consoles, around each trace
PROOF_S = 3 * 3 * sweep_s(2455e6, 2459e6, 100)      # open(): three sweeps with spur removal on, three off


def complete(d, unit):
    """Is all of a unit there, from one session and with as many sweeps?"""
    sessions = set()
    for s in unit:
        for i, name in enumerate(s.files()):
            path = os.path.join(d, name + ".csv")
            if not os.path.exists(path):
                return False
            with open(path, encoding="utf-8") as f:
                meta = json.loads(f.readline()[1:])
            if meta["sweeps"] != (s.sweeps // 2 if i else s.sweeps):
                return False
            sessions.add(meta["session"])
    return len(sessions) == 1


def run_steps(sa, src, steps, d, dbm, sid, redo=False, say=print):
    """Measure what is missing, a whole unit at a time: a comparison never spans
    two sessions, between which something may have been moved. The background is
    swept with the transmitter off at the start of every group, again for each
    run of this tool."""
    units = {}
    for s in steps:
        units.setdefault(s.unit, []).append(s)
    todo = [s for u in units.values() if redo or not complete(d, u) for s in u]
    if len(todo) < len(steps):
        say("%d of %d traces are there already" % (len(steps) - len(todo), len(steps)))
    groups = {g: [s for s in todo if s.group == g] for g in dict.fromkeys(s.group for s in todo)}
    if todo:
        secs = sum(s.seconds() + PRECHECK_S + COMMANDS_S for s in todo)
        secs += sum(s.seconds() for g in groups.values() for s in {x.range(): x for x in g}.values())
        say("%d traces to measure, about %.0f minutes (%s)"
            % (len(todo), math.ceil(secs * sa.scale / 60), ", ".join(groups)))
    for group, mine in groups.items():
        src.stop()
        bg = {}
        for s in mine:
            if s.range() in bg:
                continue
            k = 1
            while os.path.exists(os.path.join(d, "bg_%s_%d.csv" % (s.range(), k))):
                k += 1
            sa.setup(s.rbw, s.att)
            f, h, _, _ = hold(sa, s)
            bg[s.range()] = "bg_%s_%d.csv" % (s.range(), k), h
            save_trace(os.path.join(d, bg[s.range()][0]), f, h, {
                "time": now(), "session": sid, "source": "off", "rbw_khz": s.rbw,
                "att_db": s.att, "sweeps": s.sweeps})
            say("%-22s background, strongest %.1f dBm" % (s.range(), max(h)))
        for s in mine:
            bg_name, bg_dbm = bg[s.range()]
            src.start(s.rf, s.pay, dbm)
            precheck(sa, s.rf)
            src.status()
            sa.setup(s.rbw, s.att)
            in_band = s.rbw == 100 and s.f0 < fc_of(s.rf) < s.f1
            f, h, halves, part = hold(sa, s, bg_dbm if in_band else None)
            meta = {"time": now(), "session": sid, "source": src.status(), "rf": s.rf,
                    "pay": s.pay, "dbm": dbm, "rbw_khz": s.rbw, "att_db": s.att,
                    "sweeps": s.sweeps, "bg": bg_name}
            if in_band:
                meta.update(seen=round(part, 3), duty=round(src.duty, 3))
                if s.att == 0 and part < src.duty / 2:
                    raise Stop(BLIND % (s.name, 100 * part, 100 * src.duty))
            if group == "conv":
                for i, half in enumerate(halves, 1):
                    save_trace(os.path.join(d, "%s_half%d.csv" % (s.name, i)), f, half,
                               dict(meta, sweeps=s.sweeps // 2))
            save_trace(os.path.join(d, s.name + ".csv"), f, h, meta)
            src.stop()
            say("%-22s peak %.1f dBm" % (s.name, max(h)))


BLIND = ("%s: only %.0f %% of the readings saw the source, which sends %.0f %% of the time. It is too "
         "weak to tell from the background, or its bursts are missed and it is STRONGER than it "
         "reads. Do NOT move it closer. Look at its power, its channel and the antenna")


def now():
    return datetime.datetime.now().isoformat(timespec="seconds")


def image_of(path):
    """The image that was put on the board, as the user names it: the consoles
    do not tell."""
    with open(path, "rb") as f:
        return {"file": os.path.basename(path), "sha256": hashlib.sha256(f.read()).hexdigest()}


def note_run(d, kind, ref, dbm, sa, image=None):
    """run.json: what this directory holds, and the analyser as each session
    found it. A directory is one image at one power. Returns the session's id,
    which every trace carries."""
    path = os.path.join(d, "run.json")
    info = {"kind": kind, "ref": ref, "dbm": dbm, "image": image, "sessions": []}
    if os.path.exists(path):
        with open(path, encoding="utf-8") as f:
            info = json.load(f)
        if (info["kind"], info["ref"], info["dbm"]) != (kind, ref, dbm):
            raise Stop("%s holds %s at %d dBm (reference %s): use another --name or --out"
                       % (d, info["kind"], info["dbm"], info["ref"]))
        if (info["image"] or {}).get("sha256") != (image or {}).get("sha256"):
            raise Stop("%s was measured with another image (%s): use another --name or --out"
                       % (d, info["image"]))
    sid = uuid.uuid4().hex[:12]
    info["sessions"].append(dict(sa.state, id=sid, time=now()))
    write_atomic(path, json.dumps(info, indent=1))
    return sid


# ── Judging (from the files alone) ────────────────────────────────────────────

def judge_trust(runs):
    """(rows, ok). Not ok: no bandwidth figure is used."""
    t = {k: v for r in runs.values() if r["kind"] == "radio_test" for k, v in r["traces"].items()}
    rows, mean, bad = [], {}, []
    for mode, want in TRUST.items():
        got = []
        for i in range(1, TRUST_RUNS + 1):
            name = "trust_%s_%d" % (mode, i)
            if name not in t:
                bad.append("%s is missing" % name)
                continue
            w, why = lobe(t[name])
            rows.append(("trust", "radio_test", name, "REPORTED", describe(w)))
            if why:
                bad.append("%s: %s" % (name, why))
            off = w["centre"] - fc_of(57)
            if abs(off) > TRUST_CENTRE:
                bad.append("%s: centre %.0f kHz off" % (name, off / 1e3))
            if w["least"] < want * (1 - TRUST_TOL) or w["most"] > want * (1 + TRUST_TOL):
                bad.append("%s: %.0f to %.0f kHz, expected %.0f +/- %.0f %%"
                           % (name, w["least"] / 1e3, w["most"] / 1e3, want / 1e3, TRUST_TOL * 100))
            if mode == "nrf" and w["most"] >= TRUST_NRF_MAX:
                bad.append("%s: not below %.0f kHz" % (name, TRUST_NRF_MAX / 1e3))
            got.append(w)
        if got:
            mean[mode] = {k: sum(w[k] for w in got) / len(got) for k in ("least", "most")}
            spread = max(w["width"] for w in got) - min(w["width"] for w in got)
            if spread > TRUST_REPEAT * mean[mode]["least"]:
                bad.append("%s repeats within %.1f %%, not %.0f"
                           % (mode, 100 * spread / mean[mode]["least"], TRUST_REPEAT * 100))
    if len(mean) == 2 and mean["ble"]["least"] < TRUST_RATIO * mean["nrf"]["most"]:
        bad.append("BLE is %.2f times as wide as nRF, not %.2f"
                   % (mean["ble"]["least"] / mean["nrf"]["most"], TRUST_RATIO))
    said = ", ".join("%s %.0f to %.0f kHz" % (k, v["least"] / 1e3, v["most"] / 1e3)
                     for k, v in mean.items())
    verdict = "PASS" if not bad else ("FAIL" if mean else "MISSING")
    rows.append(("trust", "radio_test", "-", verdict, "; ".join([said] * bool(said) + bad)))
    return rows, not bad


def describe(w):
    return ("width %.0f to %.0f kHz (smoothed %.0f; raw outermost %.0f, to the first dip %.0f), "
            "centre %.3f MHz, peak %.1f dBm" % (
                w["least"] / 1e3, w["most"] / 1e3, w["width"] / 1e3, w["raw"] / 1e3,
                w["to_dip"] / 1e3, w["centre"] / 1e6, w["peak"]))


def mw(dbm):
    return 10 ** (dbm / 10)


def harmonic(hit, limit, with10, bg10):
    """What a harmonic at `hit` dBm is, given the reading `with10` dBm and the
    background `bg10` with 10 dB attenuation: (verdict, text).

    Readings have the attenuation added back, so a real harmonic reads the same
    and one made in the analyser (second order) 10 dB less. Two readings give
    the two parts: real = (with10 - hit / 10) / 0.9, in mW. Its ends allow for
    READ_DB on every reading, and for with10 being all background: that rises by
    10 dB too. PASS only if the most that can be real is within the limit."""
    tol = mw(READ_DB)
    most = min(mw(hit), max(1e-20, (mw(with10) * tol - mw(hit) / tol / 10) / 0.9))
    least = max(1e-20, (mw(with10) / tol - mw(bg10) * tol - mw(hit) * tol / 10) / 0.9)
    text = "with 10 dB attenuation %.1f dBm (background %.1f), so at most %.1f dBm of it is real" % (
        with10, bg10, 10 * math.log10(most))
    if most <= mw(limit):
        return "PASS", text + ": made in the analyser"
    if least > mw(limit) or least > mw(hit) / 2:
        return "FAIL", text
    return "INVALID", text + ": cannot tell. Move the source away, or lower its power, and repeat"


def session_of(t):
    return t["meta"]["session"]


def judge_run(name, run, ref, trusted):
    """Rows (step, run, item, verdict, detail) for one spectrum_tx run. `ref`
    is the run that holds the BLE reference: itself, except for nrf-narrow."""
    t = run["traces"]
    narrow = run["kind"] == "nrf-narrow"  # shown beside the others, not judged
    rows = []

    def row(step, item, bad, detail, fail="FAIL"):
        verdict = "REPORTED" if narrow and fail != "INVALID" else (fail if bad else "PASS")
        rows.append((step, name, item, verdict, "; ".join([detail] + bad)))

    missing = []
    for s in steps_for(PAYLOADS[1:] if narrow else PAYLOADS):
        if s.name not in t:
            missing.append(s.name)
            rows.append((s.group, name, s.name, "MISSING", ""))
        elif s.group != "conv" and (ref is None or
                                    re.sub(s.pay + r"(?=$|_)", "ble", s.name) not in ref):
            missing.append(s.name)
            rows.append((s.group, name, s.name, "MISSING", "no BLE reference for it"))
        elif s.group != "conv" and not narrow and session_of(t[s.name]) != session_of(
                ref[re.sub(s.pay + r"(?=$|_)", "ble", s.name)]):
            missing.append(s.name)
            row(s.group, s.name, ["another session than its BLE reference: run measure again"],
                "not compared", "INVALID")

    def have(*names):
        return all(n in t and n not in missing for n in names)

    if have("bw_rf57_prbs"):
        pk = max(t["bw_rf57_prbs"]["dbm"])
        ok = LEVEL[0] <= pk <= LEVEL[1]
        rows.append(("level", name, "-", "PASS" if ok else "NOTE",
                     "peak %.1f dBm, wanted %.0f to %.0f" % ((pk,) + LEVEL)))
    # Whether the sweeps are enough: what a hold of twice as many adds. The two
    # halves of it are averaged, since one of them always holds the peak.
    conv, enough = "conv_rf57_prbs", None
    if have(conv, conv + "_half1", conv + "_half2"):
        full = judged_width(t[conv]["f"], t[conv]["dbm"])
        half = [judged_width(t[conv]["f"], t[conv + x]["dbm"]) for x in ("_half1", "_half2")]
        dp = full["peak"] - sum(w["peak"] for w in half) / 2
        dw = full["width"] / (sum(w["width"] for w in half) / 2) - 1
        n = t[conv + "_half1"]["meta"]["sweeps"]
        ok = abs(dp) <= AGREE_DB and abs(dw) <= AGREE_WIDTH
        enough = n if ok else None
        row("conv", conv, ["no bandwidth is judged: repeat with --sweeps %d" % (2 * n)] * (not ok),
            "%d against %d sweeps: peak %+.2f dB, width %+.1f %%" % (
                n, t[conv]["meta"]["sweeps"], dp, 100 * dw), "INVALID")

    for rf in (2, 57, 80):
        for pay in PAYLOADS:
            n = "bw_rf%d_%s" % (rf, pay)
            if not have(n):
                continue
            w, why = lobe(t[n])
            rw, rwhy = lobe(ref["bw_rf%d_ble" % rf])
            # Each end of the ratio against the stricter end of the reference.
            low, high = w["least"] / rw["most"], w["least"] / rw["least"]
            text = "%s, %.2f to %.2f of the BLE reference" % (describe(w), low, high)
            sweeps = {t[n]["meta"]["sweeps"], ref["bw_rf%d_ble" % rf]["meta"]["sweeps"]}
            if not trusted:
                rows.append(("bw", name, n, "REJECTED", "trust check not passed; " + text))
            elif why or rwhy:
                row("bw", n, [why or "the reference: " + rwhy], text, "INVALID")
            elif sweeps != {enough}:
                row("bw", n, ["%s sweeps were not shown to be enough (conv)"
                              % "/".join(map(str, sorted(sweeps)))], text, "INVALID")
            elif pay in JUDGED:
                row("bw", n, ["below %.0f kHz" % (BW_MIN / 1e3)] * (w["least"] < BW_MIN) +
                    ["not within %.0f %% of the reference" % (BW_REF_TOL * 100)] *
                    (low < 1 - BW_REF_TOL or high > 1 + BW_REF_TOL), text)
            # The repeating payloads are a few lines, which the average over
            # 100 kHz distorts: their raw width counts.
            elif (w["least"] if pay == "ble" else w["raw"]) < BW_OWNER and not narrow:
                rows.append(("bw", name, n, "OWNER", text + "; below %.0f kHz" % (BW_OWNER / 1e3)))
            else:
                rows.append(("bw", name, n, "REPORTED", text))

    def other(n):
        same = session_of(t[n]) == session_of(ref[re.sub(r"_(%s)(?=$|_)" % "|".join(PAYLOADS), "_ble", n)])
        return "" if same else "; the reference is of another session"

    for pay in PAYLOADS:
        n = "psd_rf57_%s" % pay
        if not have(n):
            continue
        hit, rhit = seen(t[n]["dbm"], t[n]["bg"]), seen(ref["psd_rf57_ble"]["dbm"],
                                                        ref["psd_rf57_ble"]["bg"])
        if hit is None or rhit is None:
            row("psd", n, ["not detected"], "peak %.1f dBm" % max(t[n]["dbm"]), "INVALID")
            continue
        over = hit[0] - rhit[0]
        rows.append(("psd", name, n, "OWNER" if over > PSD_OWNER_DB and not narrow else "REPORTED",
                     "%.1f dBm in 3 kHz, %+.1f dB to the BLE reference" % (hit[0], over) + other(n)))

    for rf in (2, 80):
        for pay in ("ble",) + JUDGED:
            n, inband = "edge_rf%d_%s" % (rf, pay), "band_rf%d_%s" % (rf, pay)
            if not have(n, inband):
                continue
            pk, refpk = max(t[inband]["dbm"]), max(ref["band_rf%d_ble" % rf]["dbm"])
            hit = worse_than_ref(t[n], ref["edge_rf%d_ble" % rf])
            if hit is None:
                down = pk - max(t[n]["dbm"])
                row("edge", n, ["the background hides the limit"] * (down < OUT_DOWN_DB),
                    "not detected, at least %.1f dB below the in-band peak" % down,
                    "INVALID" if down < OUT_DOWN_DB else "FAIL")
                continue
            down = pk - hit[0]
            worse = hit[1] - (pk - refpk)     # each against its own in-band peak
            bad = ["not %.0f dB down" % OUT_DOWN_DB] * (down < OUT_DOWN_DB)
            if pay != "ble":
                bad += ["more than %.0f dB worse" % WORSE_DB] * (worse > WORSE_DB)
            row("edge", n, bad, "%.1f dB below the in-band peak, at %.2f MHz, %+.1f dB to the "
                "BLE reference" % (down, t[n]["f"][hit[2]] / 1e6, worse))

    for pay in ("ble",) + JUDGED:
        n, fund = "harm_rf57_%s_att%%d" % pay, "fund_rf57_%s_att%%d" % pay
        if not have(n % 0, n % 10, fund % 0, fund % 10):
            continue
        hit = worse_than_ref(t[n % 0], ref["harm_rf57_ble_att0"])
        if hit is None:
            row("harm", n % 0, [], "not detected, below %.1f dBm" % max(t[n % 0]["dbm"]))
            continue
        k = hit[2]
        text = "%.1f dBm at %.2f MHz, %+.1f dB to the BLE reference" % (
            hit[0], t[n % 0]["f"][k] / 1e6, hit[1]) + other(n % 0)
        # A max hold is ragged: 200 kHz either side. The fundamental tells
        # whether the source itself changed between the two.
        near = slice(max(0, k - 9), k + 10)
        moved = max(t[fund % 0]["dbm"]) - max(t[fund % 10]["dbm"])
        limit = max(hit[0] - hit[1] + WORSE_DB, t[n % 0]["bg"][k] + SEEN_DB)
        verdict, why = harmonic(hit[0], limit, max(t[n % 10]["dbm"][near]) + moved,
                                max(t[n % 10]["bg"][near]) + moved)
        if pay == "ble" or hit[1] <= WORSE_DB:
            row("harm", n % 0, [], text + "; " + why.split(":")[0])
            continue
        row("harm", n % 0, [] if verdict == "PASS" else
            [why] + ["more than %.0f dB worse" % WORSE_DB] * (verdict == "FAIL"),
            text + ("; " + why if verdict == "PASS" else ""), verdict)
    return rows


def load_all(out):
    runs = {}
    for name in sorted(os.listdir(out)):
        path = os.path.join(out, name, "run.json")
        if os.path.exists(path):
            with open(path, encoding="utf-8") as f:
                runs[name] = json.load(f)
            runs[name]["traces"] = load_run(os.path.join(out, name))
    return runs


def judge(runs, expect=()):
    rows, trusted = judge_trust(runs)
    for name, run in runs.items():
        if run["kind"] != "radio_test":
            ref = runs.get(run["ref"] or name)
            rows += judge_run(name, run, ref and ref["traces"], trusted)
    for name in expect:
        if name not in runs:
            rows.append(("run", name, "-", "MISSING", "not measured"))
    return rows


# ── Plots ─────────────────────────────────────────────────────────────────────

def write_png(path, title, traces):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    fig, ax = plt.subplots(figsize=(8, 4))
    for label, freqs, dbm in traces:
        off = label == "background"
        ax.plot([f / 1e6 for f in freqs], dbm, label=label, linewidth=1,
                color="0.7" if off else None, zorder=1 if off else 2)
    ax.set_xlabel("MHz")
    ax.set_ylabel("dBm")
    ax.set_title(title)
    ax.grid(True, alpha=0.3)
    ax.legend(fontsize=8)
    fig.tight_layout()
    fig.savefig(path, dpi=120)
    plt.close(fig)


PLOTS = (("trust", "trust_", "radio_test, 100 kHz"),
         ("bw_rf2", "bw_rf2_", "RF 2, 100 kHz"), ("bw_rf57", "bw_rf57_", "RF 57, 100 kHz"),
         ("bw_rf80", "bw_rf80_", "RF 80, 100 kHz"), ("psd", "psd_rf57_", "RF 57, 3 kHz"),
         ("edge_rf2", "edge_rf2_", "Below the band, RF 2, 100 kHz"),
         ("edge_rf80", "edge_rf80_", "Above the band, RF 80, 100 kHz"),
         ("harm", "harm_rf57_", "Second harmonic of RF 57, 100 kHz"))


def write_plots(out, runs, png=write_png):
    n = 0
    for name, run in runs.items():
        for stem, prefix, title in PLOTS:
            ts = [(k, t) for k, t in run["traces"].items() if k.startswith(prefix)]
            if ts:
                png(os.path.join(out, name, stem + ".png"), "%s: %s, max hold" % (name, title),
                    [("background", ts[0][1]["f"], ts[0][1]["bg"])] +
                    [(k[len(prefix):], t["f"], t["dbm"]) for k, t in ts])
                n += 1
    return n


def report(out, expect=(), png=write_png):
    """Returns 0 if everything passed, 1 if something failed, is missing or is
    not usable, 2 if there are only rows for the owner."""
    runs = load_all(out)
    rows = judge(runs, expect)
    with open(os.path.join(out, "summary.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["step", "run", "item", "verdict", "detail"])
        w.writerows(rows)
    for r in rows:
        print("%-6s %-20s %-22s %-9s %s" % r)
    counts = {}
    for r in rows:
        counts[r[3]] = counts.get(r[3], 0) + 1
    print("TOTAL " + ", ".join("%s %d" % kv for kv in sorted(counts.items())))
    try:
        print("%d plots written" % write_plots(out, runs, png))
    except Exception as e:  # noqa: BLE001 - whatever it was, there is no plot
        raise Stop("NO PLOTS: %s: %s (matplotlib is not in the NCS Python: use a venv)"
                   % (type(e).__name__, e)) from e
    bad = [k for k in ("FAIL", "MISSING", "INVALID", "REJECTED") if k in counts]
    owner = [k for k in ("OWNER", "NOTE") if k in counts]
    print("RESULT " + ("NOT PASSED: " + ", ".join("%s %d" % (k, counts[k]) for k in bad) if bad else
                       "passed, but the owner must look at %s" % ", ".join(
                           "%s %d" % (k, counts[k]) for k in owner) if owner else "passed"))
    return 1 if bad else 2 if owner else 0


# ── The simulator: fakes at the serial port ───────────────────────────────────

# The analyser's replies, recorded on 2026-12-24 over COM19 (firmware
# v1.4-49, hardware V0.4.5.1). The reply to a setting (the prompt alone) and
# scanraw's bytes were not recorded; those follow the firmware source and the
# checks that day's 55 sweeps passed ('{', 450 times 'x' and two bytes, '}').
RECORDED = {
    "version": "tinySA4_v1.4-49-g4f5396a\r\nHW Version:V0.4.5.1\r\n",
    "vbat": "4193 mV\r\n",
    "status": "Resumed\r\n",
    "sweep": "0 5500000000 450\r\n",
    "rbw": "usage: rbw 0.2..850|auto\r\n850kHz\r\n",
    "attenuate": "usage: attenuate 0..31|auto\r\n   0\r\n",
}
QUIET_DB = -200.0                    # nothing at all


class FakePort:
    """What this tool uses of a pyserial port. answer(line) -> bytes."""

    def __init__(self):
        self.lines, self.rx, self.tx = [], b"", b""

    @property
    def in_waiting(self):
        return len(self.rx)

    def read(self, n=1):
        out, self.rx = self.rx[:n], self.rx[n:]
        return out

    def write(self, data):
        self.tx += data
        while b"\r" in self.tx:
            line, self.tx = self.tx.split(b"\r", 1)
            self.lines.append(line.decode())
            self.rx += self.answer(line.decode())

    def reset_input_buffer(self):
        self.rx = b""


class World:
    """What is on the air and when, as the analyser sees it: frames of `on`
    seconds every `period`, each a lobe that is parabolic in dB and exactly 6 dB
    down at `width`, skirts, and a harmonic. A reading is one moment of one
    frame, so it is mostly some dB short of the lobe. `per` overrides one of
    these for one payload: {("width", "prbs"): 480e3}."""

    def __init__(self, seed=1):
        self.rng = random.Random(seed)
        self.now = 0.0                   # the fakes' clock
        self.on, self.rf, self.pay, self.dbm = False, 57, "prbs", 0
        self.period, self.airtime = FRAME_S, FRAME_S
        self.width = 670e3
        self.loss = 28.0                 # source to analyser
        self.harmonic = -65.0            # below the carrier
        self.skirt = -45.0               # outside the band, below the carrier
        self.gain = 0.0                  # extra dB in 3 kHz: a line
        self.mixer = None                # the analyser's own second order, dB
        self.short = (6.0, 2.5)          # how far a reading is short: mean, SD
        self.per = {}
        self.last = None, None

    def of(self, what):
        return self.per.get((what, self.pay), getattr(self, what))

    def signal(self, f, rbw, att):
        """The highest the source ever reads at f, in dBm."""
        if not self.on:
            return QUIET_DB
        fc, peak = fc_of(self.rf), self.dbm - self.loss
        narrow = 10 * math.log10(rbw / 100.0) + (self.of("gain") if rbw < 10 else 0)
        second = 6.0 * ((f - 2 * fc) / self.of("width")) ** 2
        p = [peak + narrow - 6.0 * ((f - fc) / (self.of("width") / 2)) ** 2,
             peak + self.of("harmonic") - second]
        if self.of("mixer") is not None:
            p.append(2 * (peak - att) + self.of("mixer") + att - second)
        if f < 3e9 and not BAND[0] < f < BAND[1]:
            p.append(peak + self.of("skirt"))
        return max(QUIET_DB, 10 * math.log10(sum(10 ** (v / 10) for v in p) + 1e-30))

    def sweep(self, freqs, rbw, att, sub=1, passes=1, took=0.26):
        """dBm at each frequency, `sub` readings and the highest counts, each
        the lowest of `passes`; the sweep takes `took` seconds. The noise is as
        the analyser had it without a signal on 12-24, higher by the
        attenuation, which it adds back."""
        floor = (-114.0 if rbw < 10 else -93.0 if freqs[0] > 3e9 else -101.0) + att
        key = (repr(sorted((k, v) for k, v in vars(self).items()
                           if k not in ("rng", "last", "now"))), freqs[0], freqs[-1], rbw, att)
        if self.last[0] != key:          # the same setting is swept many times
            self.last = key, [self.signal(f, rbw, att) for f in freqs]
        dt, t, out = took / (len(freqs) * sub * passes), self.now, []
        rnd, gauss, log10, period, airtime = (self.rng.random, self.rng.gauss, math.log10,
                                              self.period, self.airtime)
        for top in self.last[1]:
            if top <= floor - 12:        # noise alone, all its readings at once
                out.append(floor - 2 + 4 * (1 - (1 - rnd() ** (1 / sub)) ** (1 / passes)))
                t += dt * sub * passes
                continue
            best = QUIET_DB
            for _ in range(sub):
                low = 100.0
                for _ in range(passes):
                    v = floor - 2 + 4 * rnd()
                    if t % period < airtime:
                        v = 10 * log10(10 ** (v / 10) + 10 ** ((
                            top - max(0.0, gauss(*self.short))) / 10))
                    low = min(low, v)
                    t += dt
                best = max(best, low)
            out.append(best)
        self.now = t + 0.01 * rnd()
        return out


class FakeTinySA(FakePort):
    """Firmware 4f5396a. `deaf` lists commands it answers and does not obey."""

    def __init__(self, world):
        super().__init__()
        self.world, self.rbw, self.att = world, 850.0, 0
        self.spur, self.auto_att, self.deaf = "auto", True, ()

    def clock(self):
        return self.world.now

    def answer(self, line):
        w = line.split()
        body = b""
        if line in self.deaf:
            pass
        elif line == "rbw":
            body = RECORDED["rbw"].replace("850kHz", "%gkHz" % self.rbw).encode()
        elif line == "attenuate":
            body = RECORDED["attenuate"].replace("   0", "%4d" % self.att).encode()
        elif line in RECORDED:
            body = RECORDED[line].encode()
        elif w and w[0] == "rbw":
            self.rbw = 850.0 if w[1] == "auto" else float(w[1])
        elif w and w[0] == "spur":
            self.spur = w[1]
        elif line == "attenuate auto":       # cmd_attenuate(): nothing if it is already
            if not self.auto_att:
                self.auto_att, self.att = True, 30
        elif w and w[0] == "attenuate":      # and nothing if that is the value
            if self.att != int(w[1]):
                self.auto_att, self.att = False, int(w[1])
        elif w and w[0] == "scanraw":
            f0, f1, n = map(int, w[1:])
            step, passes = (f1 - f0) // n, 1 if self.spur == "off" else 2
            sub = max(1, math.ceil(2 * step / (self.rbw * 1e3)))
            dbm = self.world.sweep([f0 + step * i for i in range(n)], self.rbw, self.att, sub, passes,
                                   passes * sweep_s(f0, f1 - step, self.rbw))
            body = b"{" + struct.pack("<" + "cH" * n, *[
                x for v in dbm for x in (b"x", round((v + DBM_OFFSET) * 32))]) + b"}"
        return line.encode() + b"\r\n" + body + b"ch> "


class FakeSpectrumTx(FakePort):
    """The replies of radiant/samples/spectrum_tx/src/main.c."""

    def __init__(self, world, modulation="Ble_1Mbit"):
        super().__init__()
        self.world, self.modulation = world, modulation
        self.mode = {"Nrf_1Mbit": "0 Nrf_1Mbit", "Ble_1Mbit": "3 Ble_1Mbit"}[modulation]
        world.width = 670e3 if modulation == "Ble_1Mbit" else 470e3
        world.period = 1 / 2024.0        # an nRF52: see SpectrumTx

    def answer(self, line):
        w, cmd = self.world, line.split()
        r = ""
        if line.startswith("rf "):
            w.rf = int(cmd[1])
            r = "rf %d (%d MHz)" % (w.rf, 2400 + w.rf)
        elif line.startswith("pwr "):
            w.dbm = int(cmd[1])
            r = "pwr %d dBm (backend range -40..8, clamped to it)" % w.dbm
        elif line.startswith("pay "):
            if cmd[1] == "ble" and self.modulation != "Ble_1Mbit":
                r = "pay ble needs CONFIG_RADIANT_NRF_TX_BLE_1MBIT=y"
            else:
                w.pay = cmd[1]
                r = "pay " + w.pay
        elif line == "start":
            w.on = True
            r = "started: rf %d, %d dBm, pay %s" % (w.rf, w.dbm, w.pay)
        elif line == "stop":
            w.on = False
            r = "stopped"
        elif line.startswith("stats"):
            r = ("%s, rf %d, %d dBm, pay %s, %s | sent 2024 failed 0 refused 0 (last 0) | "
                 "2024 frames/s over 1000 ms, lead 358 us%s" % (
                     self.modulation, w.rf, w.dbm, w.pay, "running" if w.on else "stopped",
                     self.mode and ", MODE register " + self.mode))
        return (line + "\r\n" + (r and r + "\r\n") + "\x1b[mlocal:~$ ").encode()


class FakePb03f(FakePort):
    """The replies of radiant/port/phy62xx/spectrum_tx/main.c."""

    def __init__(self, world):
        super().__init__()
        self.world = world
        world.period = 1 / 1306.0

    def answer(self, line):
        w, cmd = self.world, line.split()
        if line.startswith("P "):
            w.dbm = int(cmd[1])
            return b"P %d dBm\r\n" % w.dbm
        if line.startswith("T "):
            w.rf, w.on = int(cmd[1]), True
            w.pay = {v: k for k, v in MODES.items()}[int(cmd[2])]
            return b"T rf %d (%d MHz) pattern %s count 0\r\n" % (w.rf, 2400 + w.rf, cmd[2].encode())
        if line == "H":
            w.on = False
        return ("rf %d pattern %d power %d dBm %s | sent 1306 failed 0 refused 0 (last 0) | "
                "1306 frames/s over 1000 ms\r\n" % (
                    w.rf, MODES[w.pay], w.dbm, "running" if w.on else "stopped")).encode()


class FakeRadioTest(FakePort):
    """The replies of NCS v3.4.3's radio_test (src/radio_cmd.c)."""

    def __init__(self, world):
        super().__init__()
        self.world = world

    def answer(self, line):
        w, cmd = self.world, line.split()
        r = ""
        if line.startswith("data_rate "):
            w.width = 670e3 if "ble" in line else 470e3
            r = "Data rate: NRF_RADIO_MODE_" + cmd[1].upper()
        elif line.startswith("start_channel "):
            w.rf = int(cmd[1])
            r = "Start channel set to: %d" % w.rf
        elif line.startswith("output_power "):
            w.dbm = int(cmd[1][3:-3]) * (-1 if cmd[1].startswith("neg") else 1)
            r = "TX power : %d dBm" % w.dbm
        elif line == "start_tx_modulated_carrier":
            w.on = True
            r = "Start the modulated TX carrier"
        elif line == "cancel":
            w.on = False
        return (line + "\r\n" + (r and r + "\r\n") + "uart:~$ ").encode()


def fakes(kind, world=None):
    world = world or World()
    src = {"radio_test": FakeRadioTest, "nrf-ble": FakeSpectrumTx, "pb03f": FakePb03f,
           "nrf-narrow": lambda w: FakeSpectrumTx(w, "Nrf_1Mbit")}[kind](world)
    return FakeTinySA(world), src


# ── Commands ──────────────────────────────────────────────────────────────────

def session(sa_port, src_port, kind, work):
    """work(sa, src) between a set-up and a clean-up that always runs: the
    source stopped, the analyser as it was found. The source is stopped first
    too, before the analyser has shown that it can see bursts."""
    src = SOURCES[kind](src_port)
    sa = None
    failed = []
    src_failed = False
    try:
        sa = TinySA(sa_port)
        sa.open()
        rc = work(sa, src)
    finally:
        # A second Ctrl-C must not cut this short.
        old = signal.signal(signal.SIGINT, signal.SIG_IGN)
        try:
            src.stop()
        except Exception as e:  # noqa: BLE001 - the analyser comes next
            print("SOURCE STILL ON? %s" % e, file=sys.stderr)    # before anything else can fail
            src_failed = True
        if sa is not None:
            failed += ["ANALYSER NOT RESTORED: %s" % f for f in sa.restore()]
        for f in failed:
            print(f, file=sys.stderr)
        signal.signal(signal.SIGINT, old)
    return rc or int(bool(failed) or src_failed)


def place(sa, src, pay, dbm):
    """The advice to move closer needs proof that the bursts are seen: a source
    whose bursts are missed reads too weak however strong it is."""
    st = Step("place", "place", "place", 57, pay, fc_of(57) - 2e6, fc_of(57) + 2e6,
              sweeps=PLACE_SWEEPS)
    sa.setup(100)
    _, bg, _, _ = hold(sa, st)           # session() has stopped the source
    src.start(57, pay, dbm)
    precheck(sa, 57)
    src.status()
    sa.setup(100)
    _, h, _, part = hold(sa, st, bg)
    pk = max(h)
    print("peak %.1f dBm in 100 kHz with the source at %d dBm; %.0f %% of the readings saw it, and it "
          "sends %.0f %% of the time" % (pk, dbm, 100 * part, 100 * src.duty))
    if pk > LEVEL[1]:
        print("TOO STRONG: move it away")
    elif part < src.duty / 2:
        print("CANNOT TELL. " + BLIND % ("place", 100 * part, 100 * src.duty))
    elif pk < LEVEL[0]:
        print("too weak: move it closer, a little at a time, and run this again each time")
    else:
        print("good")
        return 0
    return 1


def open_port(name, kind):
    """The PB-03F's with DTR and RTS off, as its bench scripts open it: they are
    meant for its reset and mode pins. The USB consoles need DTR."""
    import serial  # pyserial; only needed with real ports
    s = serial.Serial(None, 115200, timeout=0.2)
    s.port = name
    if kind == "pb03f":
        s.dtr = s.rts = False
    s.open()
    return s


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("do", choices=("place", "trust", "measure", "report"))
    ap.add_argument("--sa", help="the tinySA's serial port")
    ap.add_argument("--source", help="KIND:PORT, KIND one of " + ", ".join(SOURCES))
    ap.add_argument("--out", help="where the traces go")
    ap.add_argument("--name", help="the module under test; its run is NAME_<dbm>dBm")
    ap.add_argument("--dbm", type=int, default=0, help="the source's power")
    ap.add_argument("--ref", help="nrf-narrow: the run that holds the BLE reference")
    ap.add_argument("--groups", default=",".join(GROUPS), help="measure: which, comma-separated")
    ap.add_argument("--sweeps", type=int, help="sweeps per max hold at 100 kHz (default: %s)" %
                    ", ".join("%s %d" % kv for kv in SWEEPS.items()))
    ap.add_argument("--image", help="trust, measure: the file that was put on the board, for the record")
    ap.add_argument("--redo", action="store_true", help="measure again what is there")
    ap.add_argument("--expect", default="", help="report: runs that must be there")
    ap.add_argument("--simulate", action="store_true", help="fakes; --source needs no port")
    a = ap.parse_args(argv)

    if a.do != "place" and not a.out:
        ap.error("--out")
    if a.do == "report":
        return report(a.out, [e for e in a.expect.split(",") if e])
    kind, _, src_port = (a.source or "").partition(":")
    if kind not in SOURCES or not (a.simulate or (src_port and a.sa)):
        ap.error("--sa PORT and --source KIND:PORT, KIND one of " + ", ".join(SOURCES))
    if a.do == "trust" and kind != "radio_test":
        ap.error("trust needs the radio_test source")
    if a.do == "measure" and (kind == "radio_test" or not a.name):
        ap.error("measure needs --name and a spectrum_tx source")
    if a.do in ("trust", "measure") and not (a.simulate or a.image):
        ap.error("--image: the file that was put on the board")
    if a.sweeps is not None and a.sweeps < 2:
        ap.error("--sweeps: 2 or more")
    if a.do == "measure" and (kind == "nrf-narrow") != bool(a.ref):
        ap.error("--ref names the run with the BLE reference: for nrf-narrow, and only for it")
    groups = a.groups.split(",")
    if set(groups) - set(GROUPS):
        ap.error("--groups: some of " + ",".join(GROUPS))

    def work(sa, src):
        if a.do == "place":
            return place(sa, src, src.payloads[0 if kind == "radio_test" else 1], a.dbm)
        d = os.path.join(a.out, "trust" if a.do == "trust" else "%s_%ddBm" % (a.name, a.dbm))
        os.makedirs(d, exist_ok=True)
        sid = note_run(d, kind, a.ref, a.dbm, sa, a.image and image_of(a.image))
        n = a.sweeps or src.sweeps
        steps = trust_steps(n) if a.do == "trust" else [
            s for s in steps_for(src.payloads, n, src.psd_sweeps) if s.group in groups]
        run_steps(sa, src, steps, d, a.dbm, sid, a.redo)
        return 0

    if a.do == "place":
        print("about %d seconds" % math.ceil(PROOF_S + PRECHECK_S + COMMANDS_S +
                                             2 * PLACE_SWEEPS * sweep_s(2455e6, 2459e6, 100)))

    if a.simulate:
        ports = fakes(kind)
    else:
        ports = open_port(a.sa, "analyser"), open_port(src_port, kind)
    return session(ports[0], ports[1], kind, work)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Stop as e:
        sys.exit("STOPPED: %s" % e)
