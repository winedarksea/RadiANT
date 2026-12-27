#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""One bench sitting for the side work of 2026-12-26: every check that one pass over the
boards can make, old code against new.

    side_bench.py dry               # invented boards; no port, USB or probe opened
    side_bench.py run --images DIR --out DIR2 --lock FILE           # all that need nobody
    side_bench.py run --images DIR --out DIR2 --lock FILE strap     # one step, by name
    side_bench.py judge DIR2/rows.jsonl

DIR is what scripts/build_side_bench.ps1 made. A step that cannot go on is written down as
such, and the next one runs. Asked for again, a step replaces its earlier result, which stays
in all.jsonl. Exit code: 0 when no limit is broken, 1 when one is, 2 when something was not measured.

The boards: Feather and Pro Micro (nRF52840, USB), nRF54L15 DK, nRF5340 DK (its network
core is an ANT stick) and the Garmin stick. What each step is for, the reasons for the
limits, and what the owner does: docs/evidence/bench/2026-12-27-side-work-runbook.md
"""

from __future__ import annotations

import argparse
import collections
import contextlib
import hashlib
import heapq
import io
import json
import math
import os
import random
import re
import statistics
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import offset_stamps as stamps  # noqa: E402
from offset_bench import USB, Stop, so_many  # noqa: E402
from two_lever_bench import percentile, ran, read_gear  # noqa: E402

REPO = Path(__file__).resolve().parent.parent

# ── Fixed before any run (reasons: the runbook) ──────────────────────────────

FLOOD_S, FLOOD_RATE = 15, 400       # requests a second; the line carries about 288 answers
FLOOD_LEAST = 200                   # answers a second, or the line was not full
GRID_S = 5
GRID_NEW_PPM = 60.0                 # two crystals
GRID_GAIN_PPM = {"l15": (180.0, 300.0), "feather": (80.0, 160.0), "promicro": (80.0, 160.0)}
TRACK_S, BIN_S, LOCK_S = 60, 5, 5
TRACK_POINTS = 1.0
MASTERS_S = 60
MASTERS_POINTS, MASTERS_P = 5.0, 0.001      # six of these are judged
STRAP, STRAP_S = 11625, 150
STRAP_LEAST, STRAP_SHARE, STRAP_P = 5, 1 / 3, 0.05
TRIMS, TRIM_S = 20, 6.5             # stored 5 s after the last one
TRIM_QUIET_S = 40
TRIM_GAP_MS = 150.0
PRESSES = 30                        # of each block
LEVER_ORDER = ("a", "b", "b", "a", "a0", "b0", "b0", "a0")
LEVER_MS, LEVER_P = 2.0, 0.01
CLOSES_S = {"gone": 10, "rejoin": 20}
HOLD_S, HOLD_CLOSED_S = 75, 66
IDLE_HFXO, IDLE_WAKES = 0.02, 1.0
BLE_ROUNDS = 3

LIMITS = {
    "uart": "UART: under a full line no frame arrives in pieces",
    "opens": "a dongle opened 10 times in a row answers the first request each time",
    "grid": "a plain master is within 60 ppm of the stick's clock, and the old one was fast",
    "windows": "0xF7 page 3: posted = ok + empty + error with the new code",
    "track": "reception: no more than 1 point (TI: 2) lost with the new code, by more than chance",
    "masters": "two masters: acknowledged data and bursts fail no more often, by 5 points and chance",
    "matter": "fault mode 2: the Matter server starts with the bridge store refused",
    "light": "a light keeps its number over a reset and an erase, two boards differ, and both obey",
    "trim": "every trim runs, is kept over a restart 7 s later, and lost with one at once",
    "trim gap": "no more than 150 ms without a beacon while a trim is stored",
    "idle": "battery lever at rest: crystal off, at most one wake a second",
    "ends": "battery lever: its radio closes with the gear changer gone, and with a button held",
    "press": "battery lever: P50 and P95 of a press at most 2 ms later, no more lost, both by more than chance",
    "ble": "Bluetooth battery lever: its link ends, and the press after that shifts",
    "strap": "the strap asked for pages: searches fall to a third or less, by more than chance",
}

CONSOLE = {"l15": "COM11", "feather": USB["rear"][0], "promicro": USB["front"][0]}      # or its USB serial
VOLUME = {"feather": USB["rear"][1], "promicro": USB["front"][1]}
UART = {"l15": ("COM10", 115200), "near": ("COM5", 115200), "ti": (None, 57600)}
GARMIN = "006"
L15_JLINK, N53_JLINK = "1057737173", "1050006310"
NRFUTIL = Path(r"C:\ncs\toolchains\5f5ef0cea0\nrfutil")
DUTS = ("feather", "promicro")
# A type no profile owns, so that nothing on the way judges what a page says.
TYPE, TT = 0x55, 1
FAST = 273
SENDERS = {"near": [(41001, FAST), (41002, 8070), (41003, 8182), (41004, 8192)],
           "garmin": [(41005, 8070), (41006, 8118), (41007, 8182), (41008, 8192)]}
LISTENER = {"feather": "garmin", "promicro": "near"}
MASTER = {"feather": (42001, 42002), "promicro": (42003, 42004)}
GRID_DEVICE = {"feather": 43001, "promicro": 43002, "l15": 43003}
TX_DONE, TX_FAILED, GO_TO_SEARCH = 5, 6, 8

PRESSED = re.compile(r"control \d+ pressed for \d+ ms, now (\d+) ms")
BEGAN = re.compile(r"began (-?\d+) now (\d+) ms")
NUMBER = re.compile(r"#(\d+) tt 0x")
COMPONENT = re.compile(r"device type 0x67 #(\d+)")
TRIM = re.compile(r"trim (-?\d+), refused")
RADIO = re.compile(r"radio: (open|closed)")
BLE_STATE = re.compile(r"state (\w+)")
PROMPT = re.compile(r"\b(\w+\.[0-9a-f]{8}):~\$ ")
ANSI = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")


# ── The judgement: rows in, (limit, verdict, words) out ──────────────────────

def points(old, new):
    """(new - old in points, the least it can be at 99 %) of two lists of shares, bin by bin."""
    d = [100 * (b - a) for a, b in zip(old, new)]
    if len(d) < 4:
        return None
    mean = statistics.fmean(d)
    return mean, 2.8 * statistics.stdev(d) / len(d) ** 0.5     # t at 99 %, 20 bins or more


def crossed(rows, step, get):
    """[(old, new)] of the two halves of a swap: in each both codes ran at once."""
    out = []
    for r in rows:
        if r["step"] == step and "images" in r:
            by = {code: get(r, board) for board, code in r["images"].items()}
            out.append((by["old"], by["new"]))
    return out


def judge_uart(rows):
    for r in rows:
        if r["step"] != "uart":
            continue
        new, old = r["new"], r["old"]
        text = (f"new {new['whole']} whole answers, {new['broken']} broken; old {old['whole']}, "
                f"{old['broken']}")
        yield "uart", ("NOT MEASURED" if new["whole"] < FLOOD_LEAST * FLOOD_S else
                       "FAIL" if new["broken"] else "PASS"), text
        yield grid_verdict("l15", old["grid"], new["grid"])


def grid_verdict(board, old, new):
    text = (f"{board}: old {old['ppm']:+.0f} ppm fast, new {new['ppm']:+.0f} "
            f"(rms {old['rms']:.0f} and {new['rms']:.0f} us)")
    low, high = GRID_GAIN_PPM[board]
    if max(old["rms"], new["rms"]) >= stamps.FITS_US:
        return "grid", "NOT MEASURED", text + ": the stamps do not fit a grid"
    if abs(new["ppm"]) > GRID_NEW_PPM:
        return "grid", "FAIL", text
    if not low <= old["ppm"] - new["ppm"] <= high:
        return "grid", "NOT MEASURED", text + ": the old code should be so much faster"
    return "grid", "PASS", text


def judge_radio(rows, step):
    halves = [r for r in rows if r["step"] == step and "images" in r]
    if len(halves) < 2:
        yield "track", "NOT MEASURED", f"{step}: {len(halves)} of 2 halves"
        return
    for board in DUTS:
        by = {r["images"][board]: r["grid"][board] for r in halves}
        name, verdict, text = grid_verdict(board, by["old"], by["new"])
        yield name, verdict, f"{step} {text}"
    for what in ("fast", "slow"):
        pairs = crossed(rows, step, lambda r, b: r["track"][b][what])
        # First each half bin by bin, then their mean: what the boards themselves differ by
        # has one sign in one half and the other in the other.
        got = [points(*p) for p in pairs]
        if None in got or min(statistics.fmean(p[0]) for p in pairs) < 0.5:
            yield "track", "NOT MEASURED", f"{step} {what}: too little was received"
            continue
        mean = sum(m for m, _ in got) / 2
        wide = sum(w * w for _, w in got) ** 0.5 / 2
        yield "track", ("FAIL" if mean < -TRACK_POINTS and mean + wide < 0 else "PASS"), (
            f"{step}, {'120' if what == 'fast' else '4'} Hz: old {100 * statistics.fmean(pairs[0][0] + pairs[1][0]):.1f} % received, "
            f"new {mean:+.2f} points, +- {wide:.2f}")
    yield from judge_windows(halves, step)
    for kind in ("up", "down", "burst"):
        pairs = crossed(rows, step, lambda r, b: r["masters"][b][kind])
        a, m = (sum(p[0][i] for p in pairs) for i in (0, 1))    # failed, of so many
        b, n = (sum(p[1][i] for p in pairs) for i in (0, 1))
        text = f"{step} {WHAT[kind]}: failed old {a} of {m}, new {b} of {n}"
        if min(m, n) < 60:
            yield "masters", "NOT MEASURED", text
        else:
            worse = 100 * (b / n - a / m) > MASTERS_POINTS and so_many(b, n, a, m) < MASTERS_P
            yield "masters", "FAIL" if worse else "PASS", text


WHAT = {"up": "acknowledged data to the master", "down": "acknowledged data from the master",
        "burst": "bursts from the master"}


def short(d):
    """Receive windows posted and not accounted for."""
    return d["rx_posted"] - d["term_ok"] - d["term_empty"] - d["term_error"]


def judge_windows(halves, step):
    for r in halves:
        for board, code in r["images"].items():
            d = r["track"][board]["diag"]
            if code == "new":
                # One may be open at each of the two readings.
                yield "windows", ("NOT MEASURED" if d["rx_posted"] < 1000 else
                                  "PASS" if abs(short(d)) <= 1 else "FAIL"), (
                    f"{step} {board}: {d['rx_posted']} posted, {short(d)} not accounted for")


def judge_ti(rows):
    by = {r["code"]: r["track"] for r in rows if r["step"] == "ti" and "track" in r}
    if set(by) != {"old", "new"}:
        yield "track", "NOT MEASURED", "ti: " + (", ".join(by) or "nothing") + " ran"
        return
    for what in ("fast", "slow"):
        # Against the Feather in the same seconds: the two codes ran one after the other.
        d = {c: [100 * (a - b) for a, b in zip(t["ti"][what], t["feather"][what])] for c, t in by.items()}
        mean = statistics.fmean(d["new"]) - statistics.fmean(d["old"])
        wide = 2.8 * (sum(statistics.variance(v) / len(v) for v in d.values())) ** 0.5
        yield "track", "FAIL" if mean < -2 * TRACK_POINTS and mean + wide < 0 else "PASS", (
            f"ti, {'120' if what == 'fast' else '4'} Hz: new {mean:+.2f} points, +- {wide:.2f}")
    yield from judge_windows([{"images": {"ti": c}, "track": t} for c, t in by.items()], "ti")


def judge_matter(rows):
    for r in rows:
        if r["step"] == "matter" and "text" in r:
            refused = "bridge store NOT cleared" in r["text"]
            started = "Matter server started" in r["text"]
            yield "matter", ("NOT MEASURED" if not refused else "PASS" if started else "FAIL"), (
                f"store {'refused' if refused else 'not refused, so the fault was not there'}, "
                f"server {'started' if started else 'NOT started'}")


def judge_light(rows):
    for r in rows:
        if r["step"] == "light" and "numbers" in r:
            l15, feather = r["numbers"]["l15"], r["numbers"]["feather"]
            good = (len(set(l15)) == len(set(feather)) == 1 and l15[0] != feather[0] and
                    None not in l15 + feather and all(r["obeys"].values()))
            yield "light", "PASS" if good else "FAIL", (
                f"nRF54L15 {l15} (flashed, flashed again, erased), Feather {feather}, "
                f"obeyed: {r['obeys']}")


def judge_trim(rows):
    for r in rows:
        if r["step"] != "trim" or "boards" not in r:
            continue
        for board, b in r["boards"].items():
            good = b["ran"] == TRIMS and b["kept"] == b["before"] and b["early"] == b["kept"] \
                and b["sent"] != b["kept"]
            yield "trim", "PASS" if good else "FAIL", (
                f"{board}: {b['ran']} of {TRIMS} ran; {b['before']} before the restart, "
                f"{b['kept']} after; {b['sent']} set at once before one, {b['early']} after")
            text = (f"{board}: longest {b['gap']:.0f} ms while trimming, {b['quiet']:.0f} at rest")
            yield "trim gap", ("NOT MEASURED" if b["quiet"] > TRIM_GAP_MS or b["heard"] < 0.5 else
                               "FAIL" if b["gap"] > TRIM_GAP_MS else "PASS"), text


def later(old, new, p, rng):
    """(how much later new is, how often chance alone gives that much or more)"""
    at = percentile(new, p) - percentile(old, p)
    both = old + new
    hits = 0
    for _ in range(2000):
        rng.shuffle(both)
        hits += percentile(both[:len(new)], p) - percentile(both[len(new):], p) >= at
    return at, hits / 2000


def judge_lever(rows):
    for r in rows:
        if r["step"] == "idle" and "hfxo" in r:
            yield "idle", ("NOT MEASURED" if r["samples"] < 150 or r["wakes"] is None else
                           "PASS" if r["hfxo"] <= IDLE_HFXO and r["wakes"] <= IDLE_WAKES else "FAIL"), (
                f"crystal on in {100 * r['hfxo']:.1f} % of {r['samples']} samples, "
                f"{r['wakes']} wakes a second, estimate {r['ua']} uA")
        if r["step"] == "ends" and "gone" in r:
            good = (all(r[k] is not None and r[k] <= s for k, s in CLOSES_S.items()) and
                    r["hold"] is not None and r["hold"] <= HOLD_CLOSED_S and all(r["shifts"]))
            yield "ends", "PASS" if good else "FAIL", (
                f"closed {r['gone']} s after a press with no gear changer, {r['rejoin']} s after one "
                f"that had just restarted went, {r['hold']} s into a held button; "
                f"presses after each shifted: {r['shifts']}")
        if r["step"] == "ble" and "rounds" in r:
            # One lost press in the three is the ordinary loss of any lever.
            good = (len(r["rounds"]) == BLE_ROUNDS and all(x["idle"] for x in r["rounds"]) and
                    sum(x["shifted"] for x in r["rounds"]) >= BLE_ROUNDS - 1)
            yield "ble", "PASS" if good else "FAIL", json.dumps(r["rounds"])
    blocks = [r for r in rows if r["step"] == "press" and "ms" in r]
    if not blocks:
        return
    rng = random.Random(1)
    for a, b, name in (("a", "b", "channel open"), ("a0", "b0", "from sleep")):
        got = {k: [x for r in blocks if r["arm"] == k for x in r["ms"] if x != "?"] for k in (a, b)}
        old, new = ([x for x in got[k] if x is not None] for k in (a, b))
        if min(len(got[a]), len(got[b])) < PRESSES or not old or not new:
            yield "press", "NOT MEASURED", f"{name}: {len(got[a])} and {len(got[b])} presses"
            continue
        lost = [len(got[k]) - len(v) for k, v in ((a, old), (b, new))]
        text, verdict = f"{name}: lost {lost[0]} of {len(got[a])} and {lost[1]} of {len(got[b])}", "PASS"
        if lost[1] > lost[0] and so_many(lost[1], len(got[b]), lost[0], len(got[a])) < LEVER_P:
            verdict = "FAIL"
        for p in (50, 95):
            d, chance = later(old, new, p, rng)
            text += f"; P{p} {percentile(old, p):.0f} and {percentile(new, p):.0f} ms (chance {chance:.3f})"
            if d > LEVER_MS and chance < LEVER_P:
                verdict = "FAIL"
        yield "press", verdict, text


def judge_strap(rows):
    pairs = crossed(rows, "strap", lambda r, b: r["searches"][b])
    if not pairs:
        return
    old, new = (sum(p[i] for p in pairs) for i in (0, 1))
    text = f"searches: old {old}, new {new}, over {len(pairs)} times {STRAP_S} s"
    heard = [r["heard"][b] for r in rows if r["step"] == "strap" and "images" in r for b in DUTS]
    if len(pairs) < 2 or old < STRAP_LEAST or min(heard) < 0.3:
        yield "strap", "NOT MEASURED", text + f"; heard {[round(h, 2) for h in heard]}"
        return
    # Equal time on the air for both: each search may as well be the other code's.
    n = old + new
    chance = sum(math.comb(n, k) for k in range(new + 1)) / 2 ** n
    yield "strap", ("FAIL" if new > STRAP_SHARE * old else "PASS" if chance < STRAP_P else "NOT MEASURED"), (
        f"{text}, by chance {chance:.4f}")


def judge(rows):
    """[(limit, verdict, words)]. Of a step that ran twice the last one counts."""
    out = []
    for r in rows:
        if "stopped" in r:
            out.append((r["step"], "NOT MEASURED", "stopped: " + r["stopped"]))
        if r["step"].startswith("radio ") and "opens" in r:
            for board, n in r["opens"].items():
                out.append(("opens", "PASS" if n == 10 else "FAIL", f"{r['step']} {board}: {n} of 10"))
    out += judge_uart(rows)
    for step in ("radio ble", "radio direct"):
        if any(r["step"] == step and "images" in r for r in rows):
            out += judge_radio(rows, step)
    for one in (judge_matter, judge_light, judge_trim, judge_lever, judge_strap):
        out += one(rows)
    if any(r["step"] == "ti" for r in rows):
        out += judge_ti(rows)
    return out


def show(verdicts, say=print):
    for name, verdict, text in verdicts:
        say(f"{verdict}: {LIMITS.get(name, name)}: {text}")
    seen = {v for _, v, _ in verdicts}
    return 1 if "FAIL" in seen else 2 if "NOT MEASURED" in seen or not seen else 0


# ── What more than one step does ─────────────────────────────────────────────

def scan_grid(rig, boards):
    """{board: {ppm, rms}}: each in turn a plain 120 Hz master, the Garmin stick hears it."""
    out = {}
    for b in boards:
        port = rig.port(b)
        port.reset()
        port.master(0, GRID_DEVICE[b], FAST, 57)
        ticks = rig.port("garmin").scan(GRID_S, [GRID_DEVICE[b]])[GRID_DEVICE[b]]
        port.reset()
        if len(ticks) < 60 * GRID_S:
            raise Stop(f"the stick heard {len(ticks)} beacons of the {b}")
        g = stamps.clean(ticks, stamps.FLAT)[0]
        out[b] = {"ppm": round(g.early_ppm, 1), "rms": round(g.rms, 1)}
    return out


def track(rig, boards):
    """{board: {fast, slow: [share received in each BIN_S], diag}}, all boards at once."""
    ports = {b: rig.port(b) for b in boards}
    for s, masters in SENDERS.items():
        rig.port(s).reset()
        for ch, (device, period) in enumerate(masters):
            rig.port(s).master(ch, device, period, 57)
    everything = [m for ms in SENDERS.values() for m in ms]
    before = {}
    for b, port in ports.items():
        port.reset()
        before[b] = port.diag()
        for ch, (device, period) in enumerate(everything):
            port.slave(ch, device, period, 57)
    rig.sleep(LOCK_S)
    for port in ports.values():
        port.take(0)
    start = rig.now()
    bins = round(TRACK_S / BIN_S)
    got = {b: {"fast": [0] * bins, "slow": [0] * bins} for b in boards}
    while rig.now() < start + TRACK_S:
        for b, port in ports.items():
            for at, what, ch, _ in port.take(0.02):
                i = int((at - start) / BIN_S)
                if what == "data" and 0 <= i < bins:
                    got[b]["fast" if everything[ch][1] == FAST else "slow"][i] += 1
    out = {}
    for b, port in ports.items():
        port.reset()                    # closes every channel, so no window is open
        after = port.diag()
        out[b] = {"diag": {k: (after[k] - before[b][k]) % 2 ** 32 for k in after}}
        for what in ("fast", "slow"):
            due = sum(BIN_S * 32768 / p for _, p in everything if (p == FAST) == (what == "fast"))
            out[b][what] = [round(n / due, 4) for n in got[b][what]]
    for s in SENDERS:
        rig.port(s).reset()
    return out


def masters(rig):
    """{board: {up, down, burst: [failed, of]}}: each board is two masters at 4 Hz, one on 57
    and one on 66, and a stick listens to them. On each channel in turn: acknowledged data to
    the master, from it, and a burst of 8 packets from it."""
    out, busy = {b: {k: [0, 0] for k in WHAT} for b in DUTS}, {}
    for b in DUTS:
        port, ear = rig.port(b), rig.port(LISTENER[b])
        port.reset()
        ear.reset()
        for ch, device in enumerate(MASTER[b]):
            port.master(ch, device, 8070, (57, 66)[ch])
            ear.slave(ch, device, 8070, (57, 66)[ch])
    rig.sleep(LOCK_S)

    def begin(b, ch, n):
        kind = list(WHAT)[n % 3]
        who = LISTENER[b] if kind == "up" else b
        port = rig.port(who)
        body = bytes([n & 0xFF, 1, 2, 3, 4, 5, 6, 7])
        if kind == "burst":
            port.burst(ch, body * 8)
        else:
            port.send(ch, body, True)
        busy[who, ch, kind == "up"] = (b, kind, n, rig.now())

    ports = [*DUTS, *LISTENER.values()]
    for p in ports:
        rig.port(p).take(0)
    end = rig.now() + MASTERS_S
    for b in DUTS:
        for ch in (0, 1):
            begin(b, ch, 0)
    while busy:
        for who in ports:
            up = who not in DUTS
            for _, what, ch, code in rig.port(who).take(0.01):
                if what == "event" and code in (TX_DONE, TX_FAILED) and (who, ch, up) in busy:
                    b, kind, n, _ = busy.pop((who, ch, up))
                    out[b][kind][0] += code == TX_FAILED
                    out[b][kind][1] += 1
                    if rig.now() < end:
                        begin(b, ch, n + 1)
        for key, (b, kind, n, since) in list(busy.items()):
            if rig.now() > since + 4:       # no word of it: that is a failure too
                del busy[key]
                out[b][kind][0] += 1
                out[b][kind][1] += 1
                if rig.now() < end:
                    begin(b, key[1], n + 1)
    for p in ports:
        rig.port(p).reset()
    return out


class Lever:
    """The lever on the nRF54L15 DK and the gear changer on the Feather, over their shells."""

    def __init__(self, rig):
        self.rig = rig

    def pair(self, line="rm pair 67", ready=r"state ready"):
        rig = self.rig
        rig.ask("l15", "rm forget")
        rig.ask("feather", "eq forget")
        rig.sleep(1)
        rig.ask("feather", "eq pair remote")
        rig.ask("l15", line)
        for _ in range(40):
            rig.sleep(1)
            if re.search(ready, rig.ask("l15", "rm status")):
                return
        raise Stop("the lever did not pair")

    def gear(self):
        for _ in range(3):
            g = read_gear(self.rig.ask("feather", "eq gear"))
            if g is not None and not g["moving"]:
                return g
            self.rig.sleep(0.2)
        raise Stop("no answer to `eq gear`")

    def press(self, timed=True):
        """ms from the press to the shift by the boards' own clocks (True without `timed`), None
        when nothing shifted, "?" when it did and a clock was not read."""
        rig, before = self.rig, self.gear()
        way = 0 if before["gear"] < before["count"] // 2 else 1
        at = rig.told("l15", f"rm press {way} 80", PRESSED)
        rig.sleep(1.0 if timed else 2.5)
        steps = ran(before, self.gear())
        if not steps or not steps[way]:
            return None
        if not timed:
            return True
        shift = min((rig.told("feather", "eq gear time", BEGAN) for _ in range(3)),
                    key=lambda x: x is None)
        # The two answers take a few ms more or less on their way: that is in both arms alike, and
        # can make a quick shift look as if it came first.
        return "?" if at is None or shift is None else round(1000 * (shift - at), 1)

    def shifts(self):
        """Does it shift again? Two presses, as one alone is lost now and then."""
        return bool(self.press(False) or self.press(False))

    def closed(self, within):
        """Seconds until the lever's radio is closed, or None."""
        start = self.rig.now()
        while self.rig.now() < start + within:
            m = RADIO.search(self.rig.ask("l15", "rm status"))
            if m and m[1] == "closed":
                return round(self.rig.now() - start, 1)
            self.rig.sleep(0.5)
        return None


# ── The steps ────────────────────────────────────────────────────────────────

def step_uart(rig):
    row = {}
    for code in ("old", "new"):
        rig.flash("l15", f"l15_uart_{code}")
        port = rig.port("l15")
        port.reset()
        whole, broken = port.flood(FLOOD_S, FLOOD_RATE)
        row[code] = {"whole": whole, "broken": broken, "grid": scan_grid(rig, ["l15"])["l15"]}
    rig.put(row)


def step_trim(rig):
    """The nRF54L15 DK, still an ANT stick, hears every beacon of both gear changers."""
    rig.prove("front_feather", "front_feather")
    if rig.running().get("feather") != "front_feather":
        rig.flash("feather", "front_feather")
    rig.flash("promicro", "front_promicro")
    device = {b: int(rig.find(b, "eq status", COMPONENT)) for b in DUTS}
    hands = {b: rig.controller(LISTENER[b], b, device[b]) for b in DUTS}

    def trim(b):
        return int(rig.find(b, "eq gear", TRIM))

    quiet = rig.port("l15").scan(TRIM_QUIET_S, device.values())
    done = rig.together({b: lambda h=hands[b]: sum(h.trim(1 if i % 2 else -1, TRIM_S) for i in range(TRIMS))
                         for b in DUTS})
    ticks = rig.port("l15").scan(TRIMS * TRIM_S, device.values())
    row = {b: {"ran": done()[b], "gap": gap_ms(ticks[device[b]]), "quiet": gap_ms(quiet[device[b]]),
               "heard": round(len(ticks[device[b]]) * FAST / 32768 / (TRIMS * TRIM_S), 2)} for b in DUTS}
    for b in DUTS:
        # Two more, so that it is not where it began; stored 5 s later.
        for _ in range(2):
            hands[b].trim(1, 1)
        rig.sleep(7)
        row[b]["before"] = trim(b)
        rig.restart(b)
        row[b]["kept"] = trim(b)
        hands[b] = rig.controller(LISTENER[b], b, device[b], pair=False)
        hands[b].trim(-1, 0.5)
        row[b]["sent"] = trim(b)
        rig.restart(b)
        row[b]["early"] = trim(b)
    rig.put({"boards": row})


def gap_ms(ticks):
    return round(max((b - a for a, b in zip(ticks, ticks[1:])), default=1 << 20) * 1000 / 32768, 1)


def step_matter(rig):
    for _ in (1, 2):
        text = rig.boot("l15", "matter_fault", 25, r"Matter server started|StartServer failed")
        if "bridge store NOT cleared" in text:
            break
    rig.put({"text": text})


def step_light(rig):
    numbers = {"l15": [], "feather": []}
    for erase in (True, False, True):       # the first: what the step before left is gone
        rig.flash("l15", "light_l15", erase=erase)
        numbers["l15"].append(rig.find("l15", "light status", NUMBER))
    for _ in (1, 2):
        rig.flash("feather", "light_feather")
        numbers["feather"].append(rig.find("feather", "light status", NUMBER))
    rig.put({"numbers": numbers, "obeys": {b: rig.light_obeys(n[-1]) for b, n in numbers.items()}})


def step_idle(rig):
    """P5, steps 1 and 2: the battery image without a console, seen over the debug probe."""
    rig.flash("feather", "rear_feather")
    rig.flash("l15", "lever_b", erase=True)
    Lever(rig).pair()
    rig.flash("l15", "lever_quiet")
    rig.sleep(15)
    rig.put(rig.peek("lever_quiet"))


def step_ends(rig):
    """P5, steps 3 to 5 and 7, as far as the console shows them. After `idle`: paired."""
    rig.flash("l15", "lever_b")
    lever, row, shifts = Lever(rig), {}, []
    lever.press(False)                          # it looks for the gear changer's new session
    shifts.append(lever.shifts())
    rig.off("feather")
    rig.ask("l15", "rm press 0 80")
    row["gone"] = lever.closed(30)
    rig.flash("feather", "rear_feather")
    rig.ask("l15", "rm press 0 80")             # P5 step 5: the rejoin that had no end
    rig.sleep(0.5)
    rig.off("feather")
    row["rejoin"] = lever.closed(40)
    rig.flash("feather", "rear_feather")
    lever.press(False)
    shifts.append(lever.shifts())
    rig.ask("l15", f"rm press 0 {HOLD_S * 1000}")
    rig.sleep(50)                               # open so long: a radio that closes before does not count
    row["hold"] = None
    if "radio: open" in rig.ask("l15", "rm status"):
        more = lever.closed(HOLD_S - 50 - 3)
        row["hold"] = None if more is None else round(50 + more, 1)
    rig.sleep(HOLD_S - 50)
    shifts.append(lever.shifts())
    rig.put({**row, "shifts": shifts})


def step_press(rig):
    """P6 with one lever: a the plain build, b the battery build, 0: every press from sleep."""
    lever = Lever(rig)
    for arm in LEVER_ORDER:
        rig.flash("l15", f"lever_{arm}")
        for _ in range(3):
            lever.press(False)
        rig.put({"arm": arm, "ms": [lever.press() for _ in range(PRESSES)]})


def step_ble(rig):
    """P5 step 6 with the wait of 20 minutes cut to 30 s."""
    rig.flash("feather", "rear_ble_feather")
    rig.flash("l15", "lever_ble", erase=True)
    lever, rounds = Lever(rig), []
    lever.pair("rm pair")
    for _ in range(BLE_ROUNDS):
        first, idle = bool(lever.press(False)), False
        end = rig.now() + 50
        while rig.now() < end and not idle:
            rig.sleep(1)
            m = BLE_STATE.search(rig.ask("l15", "rm status"))
            idle = bool(m) and m[1] == "idle"
        rounds.append({"first": first, "idle": idle, "shifted": bool(lever.press(False))})
    rig.put({"rounds": rounds})


def step_radio(rig, kind):
    rig.prove(f"feather_{kind}_new", f"feather_{kind}_old")
    for codes in (("old", "new"), ("new", "old")):
        images = dict(zip(DUTS, codes))
        for b, code in images.items():
            if rig.running().get(b) != f"{b}_{kind}_{code}":
                rig.flash(b, f"{b}_{kind}_{code}")
        rig.put({"images": images, "opens": {b: rig.opens(b, 10) for b in DUTS if images[b] == "new"},
                 "grid": scan_grid(rig, DUTS), "track": track(rig, DUTS), "masters": masters(rig)})


def step_strap(rig):
    """The owner wears the strap and the watch."""
    halves = [("new", "old"), ("old", "new")]       # `radio direct` ends with the first
    if rig.running().get("feather") == "feather_direct_old":
        halves.reverse()
    for codes in halves:
        images = dict(zip(DUTS, codes))
        for b, code in images.items():
            if rig.running().get(b) != f"{b}_direct_{code}":
                rig.flash(b, f"{b}_direct_{code}")
        for b in DUTS:
            rig.port(b).reset()
            rig.port(b).slave(0, STRAP, 8070, 57, 0x78, 0)
        rig.say(f"  the strap: {STRAP_S} s, keep the watch in its activity")
        heard, searches = dict.fromkeys(DUTS, 0), dict.fromkeys(DUTS, 0)
        end = rig.now() + STRAP_S
        while rig.now() < end:
            for b in DUTS:
                for _, what, _, code in rig.port(b).take(0.05):
                    heard[b] += what == "data"
                    searches[b] += what == "event" and code == GO_TO_SEARCH
        for b in DUTS:
            rig.port(b).reset()
        rig.put({"images": images, "searches": searches,
                 "heard": {b: round(n * 8070 / 32768 / STRAP_S, 3) for b, n in heard.items()}})


def step_ti(rig):
    """The owner has plugged in the CC26x2 LaunchPad. The Feather is the control."""
    if not rig.running().get("feather", "").startswith("feather_direct"):
        rig.flash("feather", "feather_direct_new")
    for code in ("old", "new"):
        rig.flash("ti", f"ti_{code}")
        rig.put({"code": code, "track": track(rig, ("ti", "feather"))})


STEPS = {
    "uart": step_uart, "trim": step_trim, "matter": step_matter, "light": step_light,
    "idle": step_idle, "ends": step_ends, "press": step_press, "ble": step_ble,
    "radio ble": lambda rig: step_radio(rig, "ble"),
    "radio direct": lambda rig: step_radio(rig, "direct"),
    "strap": step_strap, "ti": step_ti,
}
OWNER = ("strap", "ti")         # `run` without a name leaves these out


def run(rig, steps):
    rows = rig.rows
    for name in steps:
        rows[:] = [r for r in rows if r["step"] != name]
        rig.step, at = name, rig.now()
        rig.say(f"== {name}")
        try:
            STEPS[name](rig)
        except (Stop, OSError, RuntimeError) as exc:
            rig.put({"stopped": str(exc) or type(exc).__name__})
        rig.close()
        rig.took[name] = rig.now() - at
        rig.say(f"   {name} took {rig.took[name] / 60:.1f} min")
        show([v for v in judge([r for r in rows if r["step"] == name])], lambda x: rig.say("   " + x))
    return judge(rows)


# ── The boards ───────────────────────────────────────────────────────────────

class Port:
    """An ANT stick: ours over USB or a UART, or Garmin's. A thread reads it all the time, so
    that several can be served in turn. It is also `dev` and `reader` for the tools that want
    those (offset_stamps.Scan, ant_diag, ant_component_control)."""

    def __init__(self, dev, reader):
        import ant_wire as w

        self.dev, self.inner, self.w, self.r = dev, reader, w, self
        self.reader = self
        self.q, self.held = collections.deque(), collections.deque()
        self.there, self.dead, self.going = threading.Event(), None, True
        self.thread = threading.Thread(target=self._pump, daemon=True)
        self.thread.start()

    def _pump(self):
        while self.going:
            try:
                got = self.inner.next_frame(time.monotonic() + 0.1)
            except Exception as exc:        # pyusb and pyserial each have their own
                self.dead = f"{type(exc).__name__}: {exc}"
                self.there.set()
                return
            if got is not None:
                self.q.append((time.monotonic(), *got))
                self.there.set()

    def close(self):
        from ant_probe import close_device

        self.going = False
        self.thread.join(5)
        close_device(self.dev)

    def _next(self, deadline):
        """(when, message, body) or None at the deadline."""
        while True:
            if self.held:
                return self.held.popleft()
            if self.q:
                return self.q.popleft()
            if self.dead:
                raise Stop(f"a stick is gone: {self.dead}")
            left = deadline - time.monotonic()
            if left <= 0:
                return None
            self.there.clear()
            if not self.q:
                self.there.wait(min(left, 0.2))

    def next_frame(self, deadline):
        got = self._next(deadline)
        return None if got is None else got[1:]

    def write(self, _endpoint, data, timeout=None):
        self.dev.write(0x01, data)

    def message(self, mid, body):
        self.write(None, self.w.frame(mid, bytes(body)))

    def cmd(self, mid, body, name):
        """A command and its answer. What else comes meanwhile is kept."""
        self.message(mid, body)
        end, aside = time.monotonic() + 2.0, []
        try:
            while (got := self._next(end)) is not None:
                _, m, b = got
                if m == self.w.MESG_RESPONSE_EVENT_ID and len(b) >= 3 and b[1] == mid:
                    if b[2]:
                        raise Stop(f"{name} refused: 0x{b[2]:02X}")
                    return
                aside.append(got)
        finally:
            self.held.extendleft(reversed(aside))
        raise Stop(f"{name}: no answer")

    def reset(self):
        from ant_fec_control import ANT_PLUS_KEY

        w = self.w
        for _ in range(3):              # libusb0 can lose a short answer
            self.q.clear()
            self.held.clear()
            self.message(w.MESG_SYSTEM_RESET_ID, [0])
            end = time.monotonic() + 2.0
            while (got := self._next(end)) is not None:
                if got[1] == w.MESG_STARTUP_MESG_ID:
                    time.sleep(0.6)     # Garmin's stick wants half a second
                    self.cmd(w.MESG_ANTLIB_CONFIG_ID, [0, w.LIB_CONFIG_ALL_EXT_FIELDS], "fields")
                    self.cmd(w.MESG_NETWORK_KEY_ID, bytes([0]) + ANT_PLUS_KEY, "key")
                    return
        raise Stop("a stick does not answer a reset")

    def _open(self, ch, assign, device, dtype, tt, period, freq):
        w = self.w
        self.cmd(w.MESG_ASSIGN_CHANNEL_ID, [ch, assign, 0], "assign")
        self.cmd(w.MESG_CHANNEL_ID_ID, [ch, device & 255, device >> 8, dtype, tt], "id")
        self.cmd(w.MESG_CHANNEL_RADIO_FREQ_ID, [ch, freq], "frequency")
        self.cmd(w.MESG_CHANNEL_MESG_PERIOD_ID, [ch, period & 255, period >> 8], "period")
        if not assign:
            self.cmd(w.MESG_CHANNEL_SEARCH_TIMEOUT_ID, [ch, 255], "search")
        self.cmd(w.MESG_OPEN_CHANNEL_ID, [ch], "open")

    def master(self, ch, device, period, freq):
        self._open(ch, 0x10, device, TYPE, TT, period, freq)
        self.send(ch, bytes([1, 2, 3, 4, 5, 6, 7, ch]), False)      # sent again in each slot

    def slave(self, ch, device, period, freq, dtype=TYPE, tt=TT):
        self._open(ch, 0x00, device, dtype, tt, period, freq)

    def send(self, ch, body, acked):
        self.message(self.w.MESG_ACKNOWLEDGED_DATA_ID if acked else self.w.MESG_BROADCAST_DATA_ID,
                     bytes([ch]) + body)

    def burst(self, ch, data):
        from ant_component import burst_split

        for seq, last, part in burst_split(data):
            self.message(self.w.MESG_BURST_DATA_ID, bytes([ch | seq << 5 | (0x80 if last else 0)]) + part)

    def take(self, wait):
        """[(when, "data", channel, body) or (when, "event", channel, code)] that came."""
        out, end, w = [], time.monotonic() + wait, self.w
        while (got := self._next(end if not out else 0)) is not None:
            at, mid, b = got
            if mid in (w.MESG_BROADCAST_DATA_ID, w.MESG_ACKNOWLEDGED_DATA_ID) and b:
                out.append((at, "data", b[0] & 0x1F, bytes(b[1:9])))
            elif mid == w.MESG_RESPONSE_EVENT_ID and len(b) >= 3 and b[1] == w.MESG_EVENT_ID:
                out.append((at, "event", b[0] & 0x1F, b[2]))
        return out

    def scan(self, seconds, devices):
        self.reset()
        got = stamps.Scan(self).listen(seconds, list(devices))
        self.reset()
        return got

    def diag(self):
        """0xF7 page 3."""
        from ant_diag import read_pages

        return read_pages(self, self, [3], retries=3)["3"]["fields"]

    def flood(self, seconds, rate):
        """Asks for page 3 faster than the line can carry the answers. (whole ones, broken)"""
        from ant_diag import BODY_LEN

        w, r = self.w, self.inner
        ask = w.frame(w.MESG_REQUEST_ID, bytes([3, w.MESG_RADIANT_DIAG_ID]))
        broken = r.checksum_errors + r.discarded_bytes
        whole, start, sent = 0, time.monotonic(), 0

        def count(end):
            n = 0
            while (got := self._next(end)) is not None:
                n += got[1] == w.MESG_RADIANT_DIAG_ID and len(got[2]) == BODY_LEN
            return n
        while (now := time.monotonic()) < start + seconds:
            while sent < (now - start) * rate:
                self.write(None, ask)
                sent += 1
            whole += count(now + 0.01)
        whole += count(time.monotonic() + 3.0)
        return whole, r.checksum_errors + r.discarded_bytes - broken


class Shell:
    """A Zephyr shell on a serial port. `at`: when the line that was wanted came."""

    def __init__(self, port, log):
        import serial

        self.s, self.log, self.at = serial.Serial(port, 115200, timeout=0.002, write_timeout=2), log, 0.0
        self.s.dtr = True

    def ask(self, line, want=None, limit=1.5):
        self.s.reset_input_buffer()
        self.s.write(line.encode() + b"\r\n")
        got, end, text, found = b"", time.monotonic() + limit, "", False
        while time.monotonic() < end:
            new = self.s.read(max(1, self.s.in_waiting))
            if not new:
                continue
            got += new
            text = ANSI.sub("", got.decode("utf-8", "replace"))
            body = text.split("\n", 1)[1] if "\n" in text else ""
            if want and not found and want.search(body):
                found, self.at = True, time.monotonic()
            if ":~$ " in body and (found or not want):
                break
        self.log.write(got)
        return text

    def close(self):
        with contextlib.suppress(Exception):
            self.s.close()


class Hand:
    """A controller of a gear changer, through a stick."""

    def __init__(self, port, board, device, ask, key):
        import ant_component as A
        import ant_component_control as C

        self.A, self.C = A, C
        link = C.StickLink(port, port, 0, A.KIND_GEAR_CHANGER, device)
        self.s = C.ComponentSession(link, A.KIND_GEAR_CHANGER, key, out=lambda *_: None)
        if key is None:
            ask(board, "eq pair remote")
            self.s.pair(A.WINDOW_REMOTE, press=False)

    def trim(self, step, seconds):
        """One trim, then listen until `seconds` from its start are over. Did it run?"""
        end = time.monotonic() + seconds
        good = self.s.command(self.C.command_fields(self.s.kind, "trim", str(step))).ok
        self.s.listen(max(0.0, end - time.monotonic()))
        return bool(good)


class Rig:
    now, sleep = staticmethod(time.monotonic), staticmethod(time.sleep)

    def __init__(self, images, out, lock):
        if not Path(lock).exists():
            raise Stop(f"no {lock}: take the bench lock first")
        self.images, self.out = Path(images).resolve(), Path(out)
        self.out.mkdir(parents=True, exist_ok=True)
        self.label, self.file = {}, {}
        for line in (self.images / "IMAGES").read_text().splitlines():
            digest, name, label = line.split()
            path = self.images / name
            if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
                raise Stop(f"{name} is not the file in IMAGES")
            self.label[path.stem], self.file[path.stem] = label, path
        self.log = open(self.out / "console.log", "ab")
        self.ports, self.shells, self.keys, self.clock = {}, {}, {}, {}
        self.asleep = set()         # in the bootloader, by our own request
        self.state = self.out / "state.json"
        self.rows, self.took, self.step = [], {}, None
        path = self.out / "rows.jsonl"
        if path.exists():
            self.rows = [json.loads(x) for x in path.read_text().splitlines()]

    def say(self, text):
        print(time.strftime("%H:%M:%S ") + text, flush=True)

    def put(self, row):
        self.rows.append({"step": self.step, "at": round(time.time()), **row})
        with open(self.out / "all.jsonl", "a") as f:        # also those a later run replaces
            f.write(json.dumps(self.rows[-1]) + "\n")
        (self.out / "rows.jsonl").write_text("".join(json.dumps(r) + "\n" for r in self.rows))

    # what each board runs, and which kinds of image let the Feather go again: kept on disk

    def _state(self):
        return json.loads(self.state.read_text()) if self.state.exists() else {"runs": {}, "proven": []}

    def running(self):
        return self._state()["runs"]

    def _ran(self, board, image, proven=None):
        s = self._state()
        s["runs"][board] = image
        if proven and proven not in s["proven"]:
            s["proven"].append(proven)
        self.state.write_text(json.dumps(s))

    @staticmethod
    def kind(image):
        """What an image's way back depends on: its application and its radio."""
        return re.sub(r"_?(feather|promicro)_?|_(old|new)$", "", image)

    # ports

    def port(self, who):
        if who not in self.ports:
            from ant_probe import FrameReader, open_device

            self._shut(who)
            where, baud = UART.get(who, (None, 0))
            if who == "ti":
                where = self._ti_port()
            serial = GARMIN if who == "garmin" else CONSOLE.get(who)
            try:
                with contextlib.redirect_stdout(io.StringIO()):
                    dev = open_device(False, wait_s=15, serial=serial) if where is None else \
                        open_device(False, port=where, baud=baud)
            except (SystemExit, OSError) as exc:
                raise Stop(f"the {who} is not there: {str(exc).splitlines()[0]}") from None
            self.ports[who] = Port(dev, FrameReader(dev))
        return self.ports[who]

    @staticmethod
    def _ti_port():
        from serial.tools import list_ports

        for p in list_ports.comports():
            if p.vid == 0x0451 and "User UART" in (p.description or ""):
                return p.device
        raise Stop("no CC26x2 LaunchPad")

    def _shell(self, board, wait=20.0):
        if board not in self.shells:
            from ant_two_master import port_of

            self._shut(board)
            end, why = time.monotonic() + wait, "no port"
            while time.monotonic() < end:
                port = CONSOLE[board] if CONSOLE[board].startswith("COM") else port_of(CONSOLE[board])
                if port:
                    try:
                        s = Shell(port, self.log)
                        if ":~$ " in s.ask("") or ":~$ " in s.ask(""):
                            self.shells[board] = s
                            return s
                        s.close()
                        why = f"{port} shows no prompt"
                    except OSError as exc:
                        why = str(exc)
                time.sleep(0.5)
            raise Stop(f"the shell of the {board}: {why}")
        return self.shells[board]

    def ask(self, board, line, want=None):
        for _ in (1, 2):
            try:
                return self._shell(board).ask(line, want)
            except OSError:                 # the port went and came: once more
                self._shut(board)
        raise Stop(f"the {board} does not answer")

    def find(self, board, line, want):
        for _ in range(3):
            m = want.search(self.ask(board, line, want))
            if m:
                return m[1]
        raise Stop(f"the {board}: no answer to `{line}`")

    def told(self, board, line, want):
        """The first number of an answer that ends with the board's clock, as a time of ours."""
        m = want.search(self.ask(board, line, want))
        if m is None:
            return None
        said = [int(x) / 1000 for x in m.groups()]
        # The answer that came soonest after it was written tells the clock best.
        behind = self.clock.setdefault(board, collections.deque(maxlen=8))
        behind.append(self.shells[board].at - said[-1])
        return said[0] + min(behind)

    def _shut(self, board):
        for d in (self.ports, self.shells):
            if board in d:
                with contextlib.suppress(Exception):
                    d.pop(board).close()
        self.clock.pop(board, None)

    def close(self):
        for board in {*self.ports, *self.shells}:
            self._shut(board)

    def opens(self, board, n):
        """How often a stick opened anew answers the first request."""
        import ant_wire as w

        good = 0
        for _ in range(n):
            self._shut(board)
            port = self.port(board)
            port.message(w.MESG_REQUEST_ID, [0, w.MESG_CAPABILITIES_ID])
            end = time.monotonic() + 1.0
            while (got := port._next(end)) is not None:
                if got[1] == w.MESG_CAPABILITIES_ID:
                    good += 1
                    break
        return good

    # flashing

    def _script(self, name, *args, limit=240):
        p = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                            str(REPO / "scripts" / name), *map(str, args)], capture_output=True,
                           text=True, errors="replace", timeout=limit)
        with open(self.out / "flash.log", "a", encoding="utf-8") as f:
            f.write(f"== {name} {args} rc {p.returncode}\n{p.stdout}{p.stderr}\n")
        return p.returncode, p.stdout + p.stderr

    def off(self, board):
        """Into its bootloader: for the others it is switched off."""
        import ant_probe

        image = "" if board in self.asleep else self.running().get(board, "")
        for _ in range(0 if board in self.asleep else 3):
            self._shut(board)
            try:
                with contextlib.redirect_stdout(io.StringIO()):
                    dev = ant_probe.open_device(False, serial=CONSOLE[board])
                    done = ant_probe.reboot_to_bootloader(dev) == 0
            except (SystemExit, OSError):
                done = False
            if not done:
                with contextlib.suppress(Stop):
                    shell = self._shell(board, 3)
                    with contextlib.suppress(OSError):      # it goes at the one it knows
                        for app in ("eq", "rm", "light", "hrm"):
                            shell.s.write(f"{app} uf2\r\n".encode())
                            time.sleep(0.3)
                    self._shut(board)
                    done = True
            if done:
                self.asleep.add(board)
                return image
        return ""           # perhaps it is in its bootloader already: the drive will tell

    def flash(self, board, image, erase=False):
        if image not in self.file:
            raise Stop(f"no image {image}")
        self.say(f"  {image} -> {board}{', erased first' if erase else ''}")
        path = self.file[image]
        if board in VOLUME:
            if board == "promicro" and self.kind(image) not in self._state()["proven"]:
                raise Stop(f"the Feather has not left an image of the kind {self.kind(image)} yet")
            left = self.off(board)
            rc, _ = self._script("flash_uf2.ps1", "-Uf2Path", path, "-VolumeLabel", VOLUME[board],
                                 "-TimeoutSeconds", 40)
            if rc:
                raise Stop(f"the {board} was not flashed; read {self.out / 'flash.log'}")
            self.asleep.discard(board)
            self._ran(board, image, self.kind(left) if left and board == "feather" else None)
            self.sleep(2)
        elif board == "l15":
            self._shut(board)
            self._jlink(path, erase)
            self._ran(board, image)
            self.sleep(1)
        else:
            self._shut(board)
            rc, _ = self._script("flash_ti.ps1", "-HexPath", path)
            if rc:
                raise Stop(f"the LaunchPad was not flashed; read {self.out / 'flash.log'}")
            self.sleep(3)
        if image != "lever_quiet":
            self._is(board, image)

    def _jlink(self, path, erase):
        from ant_two_master import flash_took

        for _ in (1, 2):
            rc, text = self._script("flash_sim_jlink.ps1", "-HexPath", path, "-Serial", L15_JLINK,
                                    *(["-Erase"] if erase else []))
            if rc == 0 and flash_took(text):    # J-Link can exit 0 and have done nothing
                return
        raise Stop(f"the nRF54L15 was not flashed; read {self.out / 'flash.log'}")

    def _is(self, board, image):
        """The board says what it runs: its prompt, or the maker's name of its stick. The images
        that speak ANT over a UART only answer a reset."""
        want = self.label[image]
        if board == "ti" or "uart" in image:
            self.port(board).reset()
            return
        if self.kind(image) in ("ble", "direct"):
            import usb.util
            dev = self.port(board).dev
            got = usb.util.get_string(dev, dev.iManufacturer)
        else:
            m = PROMPT.findall(self._shell(board, 30).ask(""))
            got = m[-1] if m else None
        if got != want:
            raise Stop(f"the {board} says {got}, not {want}, after the flash of {image}")

    def prove(self, image, then):
        """The Feather runs `image` and lets itself be flashed with `then`: from now on the Pro
        Micro, which cannot be brought back without hands, may have an image of that kind."""
        kind = self.kind(image)
        if kind not in self._state()["proven"]:
            self.flash("feather", image)
            self.flash("feather", then)
            if kind not in self._state()["proven"]:
                raise Stop(f"the Feather did not leave its {kind} image by itself")

    def restart(self, board):
        shell = self._shell(board)
        shell.s.write(b"kernel reboot cold\r\n")
        time.sleep(0.5)
        self._shut(board)
        time.sleep(1.5)
        self._shell(board, 30)

    def boot(self, board, image, seconds, until):
        """What the console says while and after it is flashed, erased first."""
        import serial

        self._shut(board)
        got, going = [], [True]
        port = serial.Serial(CONSOLE[board], 115200, timeout=0.1)
        port.dtr = True

        def read():
            while going[0]:
                with contextlib.suppress(OSError):
                    got.append(port.read(4096))
        t = threading.Thread(target=read, daemon=True)
        t.start()
        try:
            self.say(f"  {image} -> {board}, erased first")
            self._jlink(self.file[image], True)
            self._ran(board, image)
            end = time.monotonic() + seconds
            text = ""
            while time.monotonic() < end and not re.search(until, text):
                time.sleep(0.5)
                text = ANSI.sub("", b"".join(got).decode("utf-8", "replace"))
        finally:
            going[0] = False
            t.join(2)
            port.close()
        self.log.write(b"".join(got))
        return text

    # the rest

    def together(self, jobs):
        """Starts them, each in a thread; the result waits for all."""
        out, bad = {}, []

        def go(name, job):
            try:
                out[name] = job()
            except Exception as exc:
                bad.append(f"{name}: {exc}")
        threads = [threading.Thread(target=go, args=x, daemon=True) for x in jobs.items()]
        for t in threads:
            t.start()

        def wait():
            for t in threads:
                t.join(120)
            if bad or len(out) < len(jobs):
                raise Stop("; ".join(bad) or "a controller did not come to an end")
            return out
        return wait

    def controller(self, stick, board, device, pair=True):
        port = self.port(stick)
        port.reset()
        if pair:
            self.ask(board, "eq forget")
            self.sleep(1)
        hand = Hand(port, board, device, self.ask, None if pair else self.keys[board])
        self.keys[board] = hand.s.key
        return hand

    def light_obeys(self, device):
        self._shut("garmin")
        p = subprocess.run([sys.executable, str(REPO / "tools/ant_light_control.py"), "--device", device,
                            "--serial", GARMIN, "--do", "connect,mode:6,wait:1,off,disconnect"],
                           capture_output=True, text=True, errors="replace", timeout=120)
        self.log.write((p.stdout + p.stderr).encode())
        return p.returncode == 0

    def peek(self, image):
        path, est = self.out / "peek.json", self.out / "power.json"
        rc, _ = self._script("jlink_peek.ps1", "-Preset", "nrf54l15", "-Serial", L15_JLINK, "-Samples", 200,
                             "-ElfPath", self.images / f"{image}.elf", "-Decode", "-Json", path)
        if rc:
            raise Stop(f"jlink_peek failed; read {self.out / 'flash.log'}")
        subprocess.run([sys.executable, str(REPO / "tools/ant_power_est.py"), "--board", "nrf54l15dk",
                        "--json", str(est), str(path)], capture_output=True, timeout=60)
        got = json.loads(path.read_text(encoding="utf-8-sig"))
        return idle_row(got, json.loads(est.read_text())["total_ua_known"] if est.exists() else None)

    def prepare(self):
        """The nRF5340's network core has to be an ANT stick again, if it is not one."""
        try:
            self.port("near").reset()
            return
        except Stop:
            self._shut("near")
        if "near" not in self.file:
            raise Stop("the nRF5340 is no ANT stick, and there is no --near-hex")
        self.say("  the ANT stick image -> nRF5340, network core")
        nu = [str(NRFUTIL / "bin" / "nrfutil.exe"), "device"]
        env = {**os.environ, "NRFUTIL_HOME": str(NRFUTIL / "home")}
        for line in (["program", "--serial-number", N53_JLINK, "--core", "network", "--firmware",
                      str(self.file["near"]), "--options",
                      "chip_erase_mode=ERASE_RANGES_TOUCHED_BY_FIRMWARE,verify=VERIFY_READ"],
                     ["reset", "--serial-number", N53_JLINK]):
            p = subprocess.run(nu + line, env=env, capture_output=True, text=True, timeout=120)
            if p.returncode:
                raise Stop(f"nrfutil: {(p.stderr or p.stdout).strip()[-300:]}")
        time.sleep(2)
        self.port("near").reset()


def idle_row(peek, ua):
    s = peek["samples"]
    ends = [x["fields"] for x in (peek.get("diag") or {}).get("snapshots", []) if x.get("ok")]
    wakes = None
    if len(ends) > 1 and ends[-1]["uptime_ms"] > ends[0]["uptime_ms"]:
        wakes = round(1000 * (ends[-1]["idle_entries"] - ends[0]["idle_entries"]) /
                      (ends[-1]["uptime_ms"] - ends[0]["uptime_ms"]), 2)
    return {"samples": s["valid"], "hfxo": s["hfxo_running"] / max(1, s["valid"]), "wakes": wakes, "ua": ua}


# ── Invented boards ──────────────────────────────────────────────────────────

class FakePort:
    """A stick on the invented air of FakeRig."""

    def __init__(self, rig, who):
        self.rig, self.who = rig, who
        self.masters, self.slaves, self.queue, self.pending = {}, {}, [], {}
        self.windows = [0, 0]

    def reset(self):
        self.rig.pass_time(0.7)
        self.masters.clear()
        self.slaves.clear()
        self.pending.clear()
        self.queue.clear()

    def master(self, ch, device, period, freq):
        self.masters[ch] = (device, period)
        self.rig.start(self, ch)

    def slave(self, ch, device, period, freq, dtype=TYPE, tt=TT):
        self.slaves[ch] = device

    def send(self, ch, body, acked):
        if acked:
            self.pending[ch] = "ack"

    def burst(self, ch, data):
        self.pending[ch] = "burst"

    def take(self, wait):
        if not self.queue:
            self.rig.pass_time(wait or 0.001)
        out, self.queue[:] = list(self.queue), []
        return out

    def scan(self, seconds, devices):
        self.rig.pass_time(1.5 + seconds)
        out = {}
        for d in devices:
            who = next((b for b, x in GRID_DEVICE.items() if x == d), None)
            fast = 5.0 + (self.rig.is_("grid", who, 240.0 if who == "l15" else 120.0) if who else 0)
            step, n = FAST * (1 - fast / 1e6), int(seconds * 32768 / FAST)
            out[d] = [round(1000 + i * step + self.rig.rng.gauss(0, 0.3)) for i in range(n)
                      if self.rig.rng.random() > 0.05]
            if who is None and seconds > TRIM_QUIET_S and "gap" in self.rig.bad:
                del out[d][400:430]
        return out

    def diag(self):
        posted, lost = self.windows
        return {"rx_posted": posted, "term_ok": posted - lost, "term_empty": 0, "term_error": 0}

    def flood(self, seconds, rate):
        self.rig.pass_time(seconds + 3)
        return 288 * seconds, 3 if "uart" in self.rig.bad and "new" in self.rig.runs["l15"] else 0


class FakeHand:
    def __init__(self, rig, board):
        self.rig, self.board = rig, board

    def trim(self, step, seconds):
        self.rig.pass_time(seconds)
        t = self.rig.trims[self.board]
        t["now"] += step
        if "trim" not in self.rig.bad:
            t["at"] = self.rig.t
        return True


class FakeRig:
    """Boards on a clock of their own that behave as the code should, except for what `bad`
    names. It tests this script, and says nothing about a board. The times that a flash and an
    answer take are those seen on the bench on 2026-12-26."""

    def __init__(self, bad=(), seed=1, say=lambda _: None):
        self.bad, self.rng, self.t, self.say = set(bad), random.Random(seed), 1000.0, say
        self.rows, self.took, self.step, self.runs, self.ports = [], {}, None, {}, {}
        self.air, self.n, self.radio, self.held = [], 0, 0.0, None
        self.trims = {b: {"now": 0, "at": None, "stored": 0} for b in DUTS}
        self.gears = {"gear": 5, "shifts": 0, "began": 0.0}
        self.paired = self.gone = False
        self.ble_until = 0.0

    # `bad` holds words such as "grid" (the new code is still fast) for the tests
    def is_(self, what, board, old):
        code = self.code(board)
        return old if code == "old" or what in self.bad else 0.0

    def code(self, board):
        return "old" if self.runs.get(board, "").endswith("_old") else "new"

    def now(self):
        return self.t

    def sleep(self, s):
        self.pass_time(max(0.0, s))

    def put(self, row):
        self.rows.append({"step": self.step, **json.loads(json.dumps(row))})

    def running(self):
        return dict(self.runs)

    def close(self):
        self.pass_time(0.5)

    def port(self, who):
        return self.ports.setdefault(who, FakePort(self, who))

    def start(self, port, ch):
        self.n += 1
        heapq.heappush(self.air, (self.t + self.rng.random() * port.masters[ch][1] / 32768, self.n, port, ch,
                                  port.masters[ch]))

    def pass_time(self, s):
        end = self.t + s
        while self.air and self.air[0][0] <= end:
            at, n, port, ch, what = heapq.heappop(self.air)
            if port.masters.get(ch) != what:
                continue
            heapq.heappush(self.air, (at + what[1] / 32768, n, port, ch, what))
            self._slot(at, port, ch, what[0])
        self.t = end
        if self.step == "strap" and self.rng.random() < s / 10.8:
            for b in DUTS:
                p = self.port(b)
                if 0 in p.slaves:
                    p.queue += [(self.t, "data", 0, b"")] * round(10.8 * 3.8)
                    if self.rng.random() < (0.55 if self.code(b) == "old" or "strap" in self.bad else 0.04):
                        p.queue.append((self.t, "event", 0, GO_TO_SEARCH))

    def _slot(self, at, port, ch, device):
        worse = "masters" in self.bad and self.code(port.who) == "new"
        fails = self.rng.random() < (0.3 if worse else 0.08)
        if ch in port.pending:
            del port.pending[ch]
            port.queue.append((at, "event", ch, TX_FAILED if fails else TX_DONE))
        for p in self.ports.values():
            for c, d in p.slaves.items():
                if d != device:
                    continue
                new = self.code(p.who) == "new"
                p.windows[0] += 1
                p.windows[1] += not new and self.rng.random() < 0.3 or "windows" in self.bad and new
                if self.rng.random() > (0.09 if new and "track" in self.bad else 0.05):
                    p.queue.append((at, "data", c, b""))
                    if c in p.pending:
                        del p.pending[c]
                        p.queue.append((at, "event", c, TX_FAILED if fails else TX_DONE))

    # the boards

    def flash(self, board, image, erase=False):
        self.say(f"  {image} -> {board}")
        self.pass_time({"l15": 14, "ti": 45}.get(board, 32))
        self.runs[board] = image
        self.gone = self.gone and board != "feather"
        self.paired = self.paired and not (board == "l15" and erase)
        self.radio, self.held = 0.0, None

    def prove(self, image, then):
        self.flash("feather", image)
        self.flash("feather", then)

    def off(self, board):
        self.pass_time(1)
        self.gone = True

    def opens(self, board, n):
        self.pass_time(0.3 * n)
        return n - ("opens" in self.bad)

    def restart(self, board):
        t = self.trims[board]
        if t["at"] is not None and self.t - t["at"] > 5:
            t["stored"] = t["now"]
        t["now"], t["at"] = t["stored"], None
        self.pass_time(5)

    def boot(self, board, image, seconds, until):
        self.pass_time(22)
        self.runs[board] = image
        return "No Matter fabric at boot: bridge store NOT cleared (clear failed)\n" + (
            "Matter StartServer failed" if "matter" in self.bad else "Matter server started")

    def together(self, jobs):
        """The scan that follows takes the time; here they take none."""
        t = self.t
        out = {k: j() for k, j in jobs.items()}
        self.t = t
        return lambda: out

    def controller(self, stick, board, device, pair=True):
        self.pass_time(8 if pair else 2)
        return FakeHand(self, board)

    def light_obeys(self, device):
        self.pass_time(9)
        return True

    def peek(self, image):
        self.pass_time(75)
        return {"samples": 200, "hfxo": 1.0 if "idle" in self.bad else 0.0, "wakes": 0.45, "ua": 3.1}

    def find(self, board, line, want):
        m = want.search(self.ask(board, line))
        if m is None:
            raise Stop(f"the {board}: no answer to `{line}`")
        return m[1]

    def told(self, board, line, want):
        m = want.search(self.ask(board, line))
        return m and int(m[1]) / 1000

    def ask(self, board, line, want=None):
        self.pass_time(0.03 if line == "eq gear time" else 0.1)
        if line == "light status":
            return f"#{(5001 if board == 'l15' else 6002) + ('light' in self.bad) * self.rng.randrange(9)} tt 0x01: x"
        if line == "eq status":
            return f"kind gear changer (7) device type 0x67 #{20431 + DUTS.index(board)}"
        if line == "eq gear":
            g = self.gears
            return (f"gear {g['gear']} of 12, requested 255, mode 0, shifts {g['shifts'] & 15}, last state 0\n"
                    f"trim {self.trims[board]['now']}, refused easier 0 harder 0")
        if line == "eq gear time":
            return f"began {round(1000 * self.gears['began'])} now {round(1000 * self.t)} ms"
        if line.startswith("rm pair"):
            self.paired, self.ble_until = True, self.t + 31
        elif line.startswith("rm press"):
            _, _, way, ms = line.split()
            self._press(int(way), int(ms) / 1000)
            return f"control {way} pressed for {ms} ms, now {round(1000 * (self.t - 0.1))} ms"
        elif line == "rm status":
            held = self.held and self.held[0] <= self.t < self.held[1]
            is_open = held and "ends" in self.bad or self.t < self.radio
            state = "idle" if self.t > self.ble_until and self.runs["l15"] == "lever_ble" else "ready"
            return f"state {state if self.paired else 'unpaired'};\nradio: {'open' if is_open else 'closed'}, opens 1"
        return ""

    def _press(self, way, seconds):
        arm = self.runs["l15"].partition("_")[2]
        battery = arm in ("b", "b0")
        self.ble_until = self.t + 31
        self.radio = self.t + (0.3 if arm.endswith("0") else 9 if self.gone else min(seconds, 60) + 3)
        if seconds > 1:
            self.held = (self.t, self.t + seconds)
        if self.gone or self.rng.random() < (0.3 if battery and "lost" in self.bad else 0.01):
            return
        ms = self.rng.uniform(4, 14) + (8 if self.rng.random() < 0.05 else 0) + (
            6 if battery and "late" in self.bad else 0)
        self.gears["gear"] += 1 if way == 0 else -1
        self.gears["shifts"] += 1
        self.gears["began"] = self.t - 0.1 + ms / 1000


# ── Main ─────────────────────────────────────────────────────────────────────

def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="do", required=True)
    d = sub.add_parser("dry")
    d.add_argument("--bad", default="", help="what the invented new code does wrong, comma separated")
    r = sub.add_parser("run")
    r.add_argument("--images", required=True)
    r.add_argument("--out", required=True)
    r.add_argument("--lock", required=True, help="the bench lock, which has to be there")
    r.add_argument("--near-hex", help="the ANT stick image for the nRF5340's network core")
    r.add_argument("steps", nargs="*", help=", ".join(STEPS))
    j = sub.add_parser("judge")
    j.add_argument("rows")
    a = p.parse_args(argv)
    if a.do == "judge":
        return show(judge([json.loads(x) for x in Path(a.rows).read_text().splitlines()]))
    if a.do == "dry":
        rig = FakeRig(filter(None, a.bad.split(",")), say=print)
        verdicts = run(rig, STEPS)
        print("\nMinutes on the bench, as flashes and answers took on 2026-12-26:")
        for name, s in rig.took.items():
            print(f"  {name:13} {s / 60:5.1f}{'   with the owner' if name in OWNER else ''}")
        print(f"  {'together':13} {sum(rig.took.values()) / 60:5.1f}\n")
        return show(verdicts)
    # "radio ble" may come as one word or two
    steps, words = [], list(a.steps)
    while words:
        one = words.pop(0)
        if one == "radio" and words:
            one += " " + words.pop(0)
        if one not in STEPS:
            p.error(f"no step {one!r}: {', '.join(STEPS)}")
        steps.append(one)
    try:
        rig = Rig(a.images, a.out, a.lock)
        if a.near_hex:
            rig.file["near"] = Path(a.near_hex)
        rig.prepare()
    except (Stop, OSError) as exc:
        print(f"STOPPED: {exc}")
        return 2
    verdicts = run(rig, steps or [s for s in STEPS if s not in OWNER])
    print()
    return show(verdicts)


if __name__ == "__main__":
    sys.exit(main())
