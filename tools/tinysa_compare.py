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
           second harmonic, and whether 20 sweeps are enough
  report   judge everything measured so far, write summary.csv and the plots

  python tools/tinysa_compare.py place   --sa COM19 --source radio_test:COM5 --dbm -20
  python tools/tinysa_compare.py trust   --sa COM19 --source radio_test:COM5 --out build/tsa
  python tools/tinysa_compare.py measure --sa COM19 --source nrf-ble:COM8 \\
      --name feather --dbm 0 --out build/tsa
  python tools/tinysa_compare.py report  --out build/tsa --expect feather_0dBm,pb03f_0dBm

Sources: radio_test (NCS's sample), nrf-ble and nrf-narrow (spectrum_tx built
with CONFIG_RADIANT_NRF_TX_BLE_1MBIT=y and =n; the image says which it is, and
the wrong one is refused), pb03f (port/phy62xx/spectrum_tx). The tool drives
them over their consoles; swapping an image is a separate step, between runs.

Each trace is a CSV, saved when it finishes; running the same command again
measures only what is missing (--redo measures it all again). `report` needs
matplotlib and fails without it.

--simulate replaces the analyser and the source with fakes at the serial port,
so everything above that is tested without hardware.
"""
import argparse
import csv
import datetime
import json
import math
import os
import random
import re
import struct
import sys
import time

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
AGREE_DB, AGREE_WIDTH = 0.5, 0.05    # 20 against 40 sweeps
LEVEL = (-35.0, -20.0)               # where a source should peak, 100 kHz
STOP_DBM = -10.0                     # the tool stops above this

BAND = (2400e6, 2483.5e6)
MODES = {"zero": 0, "ones": 1, "alt": 2, "prbs": 3, "hr": 4, "ble": 5}
JUDGED = ("prbs", "hr")
PAYLOADS = ("ble", "prbs", "hr", "zero", "ones", "alt")
GROUPS = ("conv", "bw", "psd", "edge", "harm")
SETTLE_S = 0.5                       # no byte for this long: a sweep has ended
MIN_FRAMES_S = 500                   # the PB-03F sends about 1300, nRF 2990


class Stop(Exception):
    """Something that ends the session: the source is stopped and the analyser
    restored on the way out."""


# ── The analyser ──────────────────────────────────────────────────────────────

class TinySA:
    """The tinySA Ultra's USB console: commands end in CR, every character is
    echoed, every reply ends with the prompt 'ch> '. Lines are at most 48
    characters.

    Only the commands below are ever sent. Anything that could make it
    transmit, change its calibration or save a setting is refused, `ultra off`
    too: 2.4 GHz needs Ultra mode."""

    PROMPT = b"ch> "
    ALLOWED = re.compile(
        r"|version|vbat|status|sweep|rbw|attenuate"      # queries
        r"|pause|resume|ultra on|lna off"
        r"|rbw (auto|3|100)|attenuate (0|10)|sweep 0 5500000000 450"
        r"|scanraw (2[34]\d{8} 2[345]\d{8}|4[89]\d{8} 4[89]\d{8}) 450")
    # As it was found on 2026-12-24, and as it is left.
    RESTORE = ("attenuate 0", "rbw auto", "sweep 0 5500000000 450", "resume")

    def __init__(self, port):
        self.s = port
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
        act on (it only runs with the instrument's own sweep)."""
        for line in ("pause", "ultra on", "lna off"):
            self.cmd(line)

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
            got = self.cmd("attenuate").strip().splitlines()[-1]
            if float(got) != att:
                raise Stop("analyser: asked for %d dB attenuation, it says %r" % (att, got))
            self.att = att

    def scan(self, f0, f1):
        """One sweep: (frequencies, dBm), from scanraw's '{' ('x' lo hi)* '}'.

        The firmware steps by (stop - start) / points, so the last point is one
        step below f1. It fills a step wider than the RBW with several readings
        and returns the highest, and it adds the attenuation back."""
        f0, f1 = int(f0), int(f1)
        self._send("scanraw %d %d %d" % (f0, f1, POINTS))
        buf = b""
        end = time.time() + 60
        while not buf.endswith(b"}" + self.PROMPT):
            if time.time() > end:
                raise Stop("analyser: scanraw did not finish")
            buf += self.s.read(self.s.in_waiting or 1)
        raw = buf[buf.find(b"{") + 1:-len(b"}" + self.PROMPT)]
        if b"{" not in buf or len(raw) != 3 * POINTS or set(raw[::3]) != {0x78}:
            raise Stop("analyser: a broken sweep (%d bytes)" % len(raw))
        vals = struct.unpack("<" + "xH" * POINTS, raw)
        step = (f1 - f0) // POINTS
        return ([f0 + step * i for i in range(POINTS)],
                [v / 32.0 - DBM_OFFSET for v in vals])

    def restore(self):
        """Leave it as it was found. Tries every step, whatever happened
        before; returns what failed."""
        # A sweep that was interrupted is still coming in: let it finish.
        quiet = time.time()
        end = quiet + 60
        while time.time() - quiet < SETTLE_S and time.time() < end:
            if self.s.in_waiting:
                self.s.read(self.s.in_waiting)
                quiet = time.time()
            else:
                time.sleep(0.02)
        failed = []
        for line in ("",) + self.RESTORE:
            try:
                self.cmd(line)
            except Exception as e:  # noqa: BLE001 - go on with the rest
                failed.append("%r: %s" % (line, e))
        return failed


# ── The sources ───────────────────────────────────────────────────────────────

class Source:
    """A transmitter on a serial console."""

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

    STATS = (r"(\w+), rf (\d+), (-?\d+) dBm, pay (\w+), (\w+) \| sent (\d+) failed (\d+) "
             r"refused (\d+) \(last -?\d+\) \| (\d+) frames/s[^\r\n]*")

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
        if not settle and int(m[9]) < MIN_FRAMES_S:
            raise Stop("source: hardly transmitting: %r" % m[0])
        return m[0]


class Pb03f(Source):
    """radiant/port/phy62xx/spectrum_tx, already loaded into RAM."""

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
        if not settle and int(m[8]) < MIN_FRAMES_S:
            raise Stop("source: hardly transmitting: %r" % m[0])
        return m[0]


class RadioTest(ZephyrShell):
    """NCS's radio_test. The "payload" is its modulation, ble or nrf."""

    payloads = ("ble", "nrf")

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


def seen(dbm, bg):
    """(level, index) of the strongest point at least SEEN_DB above the
    background at that point, or None: not detected."""
    pts = [(v, i) for i, (v, b) in enumerate(zip(dbm, bg)) if v >= b + SEEN_DB]
    return max(pts) if pts else None


def lobe(t):
    """width_at() of a trace, and why it is no bandwidth figure (or None)."""
    w = width_at(t["f"], t["dbm"])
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
    """One trace: a setting of the source and a sweep of the analyser."""

    def __init__(self, group, name, rf, pay, f0, f1, rbw=100, sweeps=20, att=0):
        self.group, self.name, self.rf, self.pay = group, name, rf, pay
        self.f0, self.f1, self.rbw, self.sweeps, self.att = f0, f1, rbw, sweeps, att

    def range(self):
        return "%s_%d_%d_%dk_%ddB" % (self.group, self.f0 / 1e6, self.f1 / 1e6, self.rbw, self.att)


def fc_of(rf):
    return (2400 + rf) * 1e6


def steps_for(payloads, sweeps=20):
    """Everything `measure` does, in order; the reference beside what it is
    compared with."""
    out = []

    def around(group, name, rf, pay, half=2e6, **kw):
        kw.setdefault("sweeps", sweeps)
        out.append(Step(group, name, rf, pay, fc_of(rf) - half, fc_of(rf) + half, **kw))

    judged = [p for p in payloads if p in JUDGED + ("ble",)]
    around("conv", "conv_rf57_prbs", 57, "prbs", sweeps=2 * sweeps)
    for rf in (2, 57, 80):
        for pay in payloads:
            around("bw", "bw_rf%d_%s" % (rf, pay), rf, pay)
    for pay in payloads:
        around("psd", "psd_rf57_%s" % pay, 57, pay, half=1e6, rbw=3, sweeps=5)
    for rf, f0, f1 in ((2, 2310e6, BAND[0]), (80, BAND[1], 2500e6)):
        for pay in judged:
            out.append(Step("edge", "edge_rf%d_%s" % (rf, pay), rf, pay, f0, f1, sweeps=sweeps))
    for pay in judged:
        for att in (0, 10):
            around("harm", "fund_rf57_%s_att%d" % (pay, att), 57, pay, att=att)
            out.append(Step("harm", "harm_rf57_%s_att%d" % (pay, att), 57, pay,
                            2 * fc_of(57) - 5e6, 2 * fc_of(57) + 5e6, sweeps=sweeps, att=att))
    return out


def trust_steps(sweeps=20):
    return [Step("trust", "trust_%s_%d" % (m, i), 57, m, fc_of(57) - 2e6, fc_of(57) + 2e6,
                 sweeps=sweeps)
            for i in range(1, TRUST_RUNS + 1) for m in ("ble", "nrf")]


def hold(sa, st, half=None):
    """Max hold over a step's sweeps, done here: the tinySA has no command for
    it. At 3 kHz a point dwells for many frames, so three sweeps do unless the
    last one still raised the peak. half: a list that gets the hold half way."""
    freqs, h, n = None, None, 0
    while n < st.sweeps:
        freqs, d = sa.scan(st.f0, st.f1)
        if max(d) > STOP_DBM:
            raise Stop("%.1f dBm at the analyser: move the source away" % max(d))
        was = max(h) if h else None
        h = d if h is None else [max(a, b) for a, b in zip(h, d)]
        n += 1
        if half is not None and n == st.sweeps // 2:
            half.append(h)
        if st.rbw == 3 and n >= 3 and max(h) - was <= 0.5:
            break
    return freqs, h, n


def precheck(sa):
    """The whole band before anything else is swept with the source on."""
    sa.setup(100)
    _, d = sa.scan(*BAND)
    if max(d) > STOP_DBM:
        raise Stop("%.1f dBm at the analyser: move the source away" % max(d))
    return max(d)


def run_steps(sa, src, steps, d, dbm, redo=False, say=print):
    """Measure what is missing. The background is swept with the transmitter
    off at the start of every group, again for each run of this tool."""
    todo = [s for s in steps if redo or not os.path.exists(os.path.join(d, s.name + ".csv"))]
    if len(todo) < len(steps):
        say("%d of %d traces are there already" % (len(steps) - len(todo), len(steps)))
    for group in dict.fromkeys(s.group for s in todo):
        mine = [s for s in todo if s.group == group]
        src.stop()
        bg = {}
        for s in mine:
            if s.range() in bg:
                continue
            k = 1
            while os.path.exists(os.path.join(d, "bg_%s_%d.csv" % (s.range(), k))):
                k += 1
            bg[s.range()] = "bg_%s_%d.csv" % (s.range(), k)
            sa.setup(s.rbw, s.att)
            f, h, n = hold(sa, s)
            save_trace(os.path.join(d, bg[s.range()]), f, h, {
                "time": now(), "source": "off", "rbw_khz": s.rbw, "att_db": s.att, "sweeps": n})
            say("%-22s background, strongest %.1f dBm" % (s.range(), max(h)))
        for s in mine:
            src.start(s.rf, s.pay, dbm)
            precheck(sa)
            sa.setup(s.rbw, s.att)
            half = [] if group == "conv" else None
            f, h, n = hold(sa, s, half)
            meta = {"time": now(), "source": src.status(), "rf": s.rf, "pay": s.pay, "dbm": dbm,
                    "rbw_khz": s.rbw, "att_db": s.att, "sweeps": n, "bg": bg[s.range()]}
            if half:
                save_trace(os.path.join(d, s.name + "_half.csv"), f, half[0],
                           dict(meta, sweeps=s.sweeps // 2))
            save_trace(os.path.join(d, s.name + ".csv"), f, h, meta)
            src.stop()
            say("%-22s peak %.1f dBm, %d sweeps" % (s.name, max(h), n))


def now():
    return datetime.datetime.now().isoformat(timespec="seconds")


def note_run(d, kind, ref, dbm, sa):
    """run.json: what this directory holds, and the analyser as each session
    found it. A directory is one source at one power."""
    path = os.path.join(d, "run.json")
    info = {"kind": kind, "ref": ref, "dbm": dbm, "sessions": []}
    if os.path.exists(path):
        with open(path, encoding="utf-8") as f:
            info = json.load(f)
        if (info["kind"], info["ref"], info["dbm"]) != (kind, ref, dbm):
            raise Stop("%s holds %s at %d dBm (reference %s): use another --name or --out"
                       % (d, info["kind"], info["dbm"], info["ref"]))
    info["sessions"].append(dict(sa.state, time=now()))
    write_atomic(path, json.dumps(info, indent=1))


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
            if abs(w["width"] - want) > TRUST_TOL * want:
                bad.append("%s: %.0f kHz, expected %.0f +/- %.0f %%"
                           % (name, w["width"] / 1e3, want / 1e3, TRUST_TOL * 100))
            if mode == "nrf" and w["width"] >= TRUST_NRF_MAX:
                bad.append("%s: not below %.0f kHz" % (name, TRUST_NRF_MAX / 1e3))
            got.append(w["width"])
        if got:
            mean[mode] = sum(got) / len(got)
            if max(got) - min(got) > TRUST_REPEAT * mean[mode]:
                bad.append("%s repeats within %.1f %%, not %.0f"
                           % (mode, 100 * (max(got) - min(got)) / mean[mode], TRUST_REPEAT * 100))
    if len(mean) == 2 and mean["ble"] < TRUST_RATIO * mean["nrf"]:
        bad.append("BLE is %.2f times as wide as nRF, not %.2f"
                   % (mean["ble"] / mean["nrf"], TRUST_RATIO))
    said = ", ".join("%s %.0f kHz" % (k, v / 1e3) for k, v in mean.items())
    verdict = "PASS" if not bad else ("FAIL" if mean else "MISSING")
    rows.append(("trust", "radio_test", "-", verdict, "; ".join([said] * bool(said) + bad)))
    return rows, not bad


def describe(w):
    return "width %.0f kHz (to the first dip %.0f), centre %.3f MHz, peak %.1f dBm" % (
        w["width"] / 1e3, w["to_dip"] / 1e3, w["centre"] / 1e6, w["peak"])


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

    def have(*names):
        return all(n in t and n not in missing for n in names)

    if have("bw_rf57_prbs"):
        pk = max(t["bw_rf57_prbs"]["dbm"])
        ok = LEVEL[0] <= pk <= LEVEL[1]
        rows.append(("level", name, "-", "PASS" if ok else "NOTE",
                     "peak %.1f dBm, wanted %.0f to %.0f" % ((pk,) + LEVEL)))
    if have("conv_rf57_prbs"):
        a = width_at(t["conv_rf57_prbs_half"]["f"], t["conv_rf57_prbs_half"]["dbm"])
        b = width_at(t["conv_rf57_prbs"]["f"], t["conv_rf57_prbs"]["dbm"])
        dp, dw = b["peak"] - a["peak"], b["width"] / a["width"] - 1
        row("conv", "conv_rf57_prbs", ["more sweeps are needed"] *
            (abs(dp) > AGREE_DB or abs(dw) > AGREE_WIDTH),
            "%d against %d sweeps: peak %+.2f dB, width %+.1f %%" % (
                t["conv_rf57_prbs_half"]["meta"]["sweeps"], t["conv_rf57_prbs"]["meta"]["sweeps"],
                dp, 100 * dw))

    for rf in (2, 57, 80):
        for pay in PAYLOADS:
            n = "bw_rf%d_%s" % (rf, pay)
            if not have(n):
                continue
            w, why = lobe(t[n])
            rw, rwhy = lobe(ref["bw_rf%d_ble" % rf])
            text = "%s, %.2f of the BLE reference" % (describe(w), w["width"] / rw["width"])
            if not trusted:
                rows.append(("bw", name, n, "REJECTED", "trust check not passed; " + text))
            elif why or rwhy:
                row("bw", n, [why or "the reference: " + rwhy], text, "INVALID")
            elif pay in JUDGED:
                row("bw", n, ["below %.0f kHz" % (BW_MIN / 1e3)] * (w["width"] < BW_MIN) +
                    ["not within %.0f %% of the reference" % (BW_REF_TOL * 100)] *
                    (abs(w["width"] / rw["width"] - 1) > BW_REF_TOL), text)
            elif w["width"] < BW_OWNER and not narrow:
                rows.append(("bw", name, n, "OWNER", text + "; below %.0f kHz" % (BW_OWNER / 1e3)))
            else:
                rows.append(("bw", name, n, "REPORTED", text))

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
                     "%.1f dBm in 3 kHz, %+.1f dB to the BLE reference" % (hit[0], over)))

    for rf in (2, 80):
        for pay in ("ble",) + JUDGED:
            n, inband = "edge_rf%d_%s" % (rf, pay), "bw_rf%d_%s" % (rf, pay)
            if not have(n, inband) or "bw_rf%d_ble" % rf not in ref:
                continue
            pk, refpk = max(t[inband]["dbm"]), max(ref["bw_rf%d_ble" % rf]["dbm"])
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
        # Readings have the attenuation added back, so a real harmonic does not
        # move and one made in the analyser (second order) reads 10 dB less.
        k = hit[2]
        drop = hit[0] - max(t[n % 10]["dbm"][max(0, k - 3):k + 4])
        drop -= max(t[fund % 0]["dbm"]) - max(t[fund % 10]["dbm"])
        made = drop > 5.0
        text = "%.1f dBm at %.2f MHz, %+.1f dB to the BLE reference; %.1f dB less with 10 dB " \
               "attenuation%s" % (hit[0], t[n % 0]["f"][k] / 1e6, hit[1], drop,
                                  ": made in the analyser" if made else "")
        row("harm", n % 0, ["more than %.0f dB worse" % WORSE_DB] *
            (pay != "ble" and hit[1] > WORSE_DB and not made), text)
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
    """Returns 0 if nothing failed, is missing or is not usable."""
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
    return 1 if set(counts) & {"FAIL", "MISSING", "INVALID", "REJECTED"} else 0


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
    """What is on the air: a lobe that is parabolic in dB and exactly 6 dB down
    at `width`, skirts, and a harmonic. `per` overrides one of these for one
    payload: {("width", "prbs"): 480e3}."""

    def __init__(self, seed=1):
        self.rng = random.Random(seed)
        self.on, self.rf, self.pay, self.dbm = False, 57, "prbs", 0
        self.width = 670e3
        self.loss = 28.0                 # source to analyser
        self.harmonic = -65.0            # below the carrier
        self.skirt = -45.0               # outside the band, below the carrier
        self.gain = 0.0                  # extra dB in 3 kHz: a line
        self.mixer = None                # the analyser's own second order, dB
        self.per = {}
        self.last = None, None

    def of(self, what):
        return self.per.get((what, self.pay), getattr(self, what))

    def signal(self, f, rbw, att):
        """The source's power at f, in mW."""
        p = []
        if self.on:
            fc, peak = fc_of(self.rf), self.dbm - self.loss
            narrow = 10 * math.log10(rbw / 100.0) + (self.of("gain") if rbw < 10 else 0)
            second = 6.0 * ((f - 2 * fc) / self.of("width")) ** 2
            p.append(peak + narrow - 6.0 * ((f - fc) / (self.of("width") / 2)) ** 2)
            p.append(peak + self.of("harmonic") - second)
            if self.of("mixer") is not None:
                p.append(2 * (peak - att) + self.of("mixer") + att - second)
            if f < 3e9 and not BAND[0] <= f <= BAND[1]:
                p.append(peak + self.of("skirt"))
        return sum(10 ** (v / 10) for v in p)

    def sweep(self, freqs, rbw, att):
        """dBm at each frequency: the source and broadband noise, as the analyser
        had it without a signal on 12-24, higher by the attenuation."""
        floor = (-114.0 if rbw < 10 else -93.0 if freqs[0] > 3e9 else -101.0) + att
        key = (repr(sorted((k, v) for k, v in vars(self).items() if k not in ("rng", "last"))),
               freqs[0], freqs[-1], rbw, att)
        if self.last[0] != key:          # the same setting is swept many times
            self.last = key, [self.signal(f, rbw, att) for f in freqs]
        return [10 * math.log10(s + 10 ** ((floor + self.rng.uniform(-2, 2)) / 10))
                for s in self.last[1]]


class FakeTinySA(FakePort):
    def __init__(self, world):
        super().__init__()
        self.world, self.rbw, self.att = world, 850.0, 0

    def answer(self, line):
        w = line.split()
        body = b""
        if line == "rbw":
            body = RECORDED["rbw"].replace("850kHz", "%gkHz" % self.rbw).encode()
        elif line == "attenuate":
            body = RECORDED["attenuate"].replace("   0", "%4d" % self.att).encode()
        elif line in RECORDED:
            body = RECORDED[line].encode()
        elif w and w[0] == "rbw":
            self.rbw = 850.0 if w[1] == "auto" else float(w[1])
        elif w and w[0] == "attenuate":
            self.att = int(w[1])
        elif w and w[0] == "scanraw":
            f0, f1, n = map(int, w[1:])
            body = b"{" + b"".join(
                b"x" + struct.pack("<H", round((v + DBM_OFFSET) * 32))
                for v in self.world.sweep([f0 + (f1 - f0) // n * i for i in range(n)],
                                          self.rbw, self.att)) + b"}"
        return line.encode() + b"\r\n" + body + b"ch> "


class FakeSpectrumTx(FakePort):
    """The replies of radiant/samples/spectrum_tx/src/main.c."""

    def __init__(self, world, modulation="Ble_1Mbit"):
        super().__init__()
        self.world, self.modulation = world, modulation
        world.width = 670e3 if modulation == "Ble_1Mbit" else 470e3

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
            r = ("%s, rf %d, %d dBm, pay %s, %s | sent 2985 failed 0 refused 0 (last 0) | "
                 "2985 frames/s over 1000 ms, lead 180 us" % (
                     self.modulation, w.rf, w.dbm, w.pay, "running" if w.on else "stopped"))
        return (line + "\r\n" + (r and r + "\r\n") + "\x1b[mlocal:~$ ").encode()


class FakePb03f(FakePort):
    """The replies of radiant/port/phy62xx/spectrum_tx/main.c."""

    def __init__(self, world):
        super().__init__()
        self.world = world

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
    source stopped, the analyser as it was found."""
    src = SOURCES[kind](src_port)
    sa = None
    failed = []
    try:
        sa = TinySA(sa_port)
        sa.open()
        rc = work(sa, src)
    finally:
        try:
            src.stop()
        except Exception as e:  # noqa: BLE001 - the analyser comes next
            failed.append("SOURCE STILL ON? %s" % e)
        if sa is not None:
            failed += ["ANALYSER NOT RESTORED: %s" % f for f in sa.restore()]
        for f in failed:
            print(f, file=sys.stderr)
    return rc or bool(failed)


def place(sa, src, pay, dbm):
    src.start(57, pay, dbm)
    precheck(sa)
    _, h, _ = hold(sa, Step("place", "place", 57, pay, fc_of(57) - 2e6, fc_of(57) + 2e6))
    pk = max(h)
    print("peak %.1f dBm in 100 kHz with the source at %d dBm: %s" % (
        pk, dbm, "good" if LEVEL[0] <= pk <= LEVEL[1] else
        "too weak, move closer" if pk < LEVEL[0] else "too strong, move away"))
    return 0 if LEVEL[0] <= pk <= LEVEL[1] else 1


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
    ap.add_argument("--sweeps", type=int, default=20, help="sweeps per max hold at 100 kHz")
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
        note_run(d, kind, a.ref, a.dbm, sa)
        steps = trust_steps(a.sweeps) if a.do == "trust" else [
            s for s in steps_for(src.payloads, a.sweeps) if s.group in groups]
        run_steps(sa, src, steps, d, a.dbm, a.redo)
        return 0

    if a.simulate:
        ports = fakes(kind)
    else:
        import serial  # pyserial; only needed with real ports
        ports = [serial.Serial(p, 115200, timeout=0.2) for p in (a.sa, src_port)]
    return session(ports[0], ports[1], kind, work)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Stop as e:
        sys.exit("STOPPED: %s" % e)
