#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Does a strap still answer on its heart-rate channel while its running
dynamics channel is open, and does Bluetooth change that?

The strap (apps/hrm_ble, nRF54L15 DK) is two ANT+ masters on one radio: heart
rate, and running dynamics (RD) once a display opens it. On 2026-12-11 an image
with Bluetooth answered 0 of 10 acknowledged requests with RD open. This tool
measures that properly:

    HR stick:  acknowledged page 70 asking for page 0x4A, one at a time.
               Per request: acknowledged on the first try, and was page 0x4A
               sent back. It also counts the heart-rate broadcasts missed.
    RD stick:  opens nothing itself. Follows the RD channel, keeps it open with
               page 0x10, closes it with page 0x4B, counts its missed broadcasts.

Three arms on each of two images (with and without Bluetooth), 100 requests or
more an arm:

    closed     RD closed
    random     RD open, its slots at a random phase to the heart-rate slots
    shipped    RD open where the shipped strap puts it: a few ms behind the
               heart-rate slot, always, because both run on one clock

The phase is set through the low byte of the leader id in page 0x4A, which only
an image built with apps/hrm_ble/rd_bench.conf acts on.

TIME: a complete run takes about 20 minutes (the dry run prints the estimate).
Images are swapped over J-Link, five visits each in random order. Nothing needs
a button.

    python tools/ant_two_master.py --dry-run            # no hardware
    python tools/ant_two_master.py --ant-hex build/img/strap_ant.hex \\
        --ble-hex build/img/strap_ble.hex --log-port COM11 --out run.json
    python tools/ant_two_master.py --report run.json    # recount a saved run

The limits and the bench steps, with every trap:
docs/evidence/bench/2026-12-26-two-masters-ble-runbook.md
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import queue
import random
import re
import statistics
import subprocess
import sys
import threading
import time
from pathlib import Path

import ant_pages as ap

REPO = Path(__file__).resolve().parent.parent
PERIOD_S = ap.RD_PERIOD_HR_RD / 32768.0      # both masters: 8070 counts
IMAGES = ("ant", "ble")
ARMS = ("closed", "random", "shipped")
RD_FREQ = 39
LEADER_BASE = 0xA5D000                       # low byte: the open delay in ms
MAX_DELAY_MS = 245                           # one period is 246.3 ms

# The limits (runbook section 1), set before any run.
MIN_REQUESTS = 100      # an arm
LIMIT_POINTS = 5.0      # RD open against RD closed, acknowledged first try
MIN_CLOSED_PCT = 80.0   # below this the room or the rig is at fault, not the strap

ANSWER_S = 0.75         # three slots for the page to come back
PING_S = 1.0
EV_ACKED, EV_FAILED = 5, 6                   # EVENT_TRANSFER_TX_COMPLETED / _FAILED
EV_REFUSED = -1                              # the stick would not take the message


# ── Counting (pure; tools/test_ant_two_master.py) ────────────────────────

def grid_count(times, start, end, period=PERIOD_S):
    """(received, expected) broadcasts in [start, end].

    The first frame heard sets the slot grid; a frame counts once per slot.
    Nothing heard: every slot that fits is missed."""
    inside = [t for t in times if start <= t <= end]
    if not inside:
        return 0, int((end - start) / period)
    slots = {round((t - inside[0]) / period) for t in inside}
    # Half a slot short of the end: a frame on its way is not a lost one.
    last = max(int((end - inside[0]) / period - 0.5) if end > inside[0] else 0, max(slots))
    return len(slots), last + 1


def phase_ms(first, second, start, end, period=PERIOD_S):
    """How far behind the first master's slot the second one's comes, or None.
    From arrival times on two sticks, so good to a few ms only."""
    a = [t for t in first if start <= t <= end]
    b = [t for t in second if start <= t <= end]
    if not a or not b:
        return None

    def around(xs, ref):
        return ref + statistics.median(
            ((x - ref + period / 2) % period) - period / 2 for x in xs)
    d = (around(b, b[0]) - around(a, a[0])) % period
    return round(1000 * d, 1)


def totals(blocks):
    """Sums over valid blocks of one arm."""
    out = {"blocks": len(blocks), "requests": 0, "acked": 0, "answered": 0,
           "answered_unacked": 0, "hr_got": 0, "hr_slots": 0, "rd_got": 0, "rd_slots": 0}
    for b in blocks:
        for r in b["requests"]:
            out["requests"] += 1
            out["acked"] += r["acked"]
            out["answered"] += r["answered"]
            out["answered_unacked"] += r["answered"] and not r["acked"]
        out["hr_got"] += b["hr"][0]
        out["hr_slots"] += b["hr"][1]
        if b.get("rd"):
            out["rd_got"] += b["rd"][0]
            out["rd_slots"] += b["rd"][1]
    return out


def pct(n, d):
    return 100.0 * n / d if d else math.nan


def _acked(b):
    return sum(r["acked"] for r in b["requests"]), len(b["requests"])


def _lost(ch):
    return lambda b: (b[ch][1] - b[ch][0], b[ch][1])


def difference(a, b, part, conf=0.95, reps=4000, seed=1):
    """Ratio of a minus ratio of b in points, with an interval from resampling
    whole blocks (requests in one block share a phase)."""
    if not a or not b:
        return math.nan, math.nan, math.nan

    def ratio(pairs):
        return pct(sum(n for n, _ in pairs), sum(d for _, d in pairs))
    pa, pb = [part(x) for x in a], [part(x) for x in b]
    rng = random.Random(seed)
    diffs = sorted(d for d in (ratio(rng.choices(pa, k=len(pa))) - ratio(rng.choices(pb, k=len(pb)))
                               for _ in range(reps)) if not math.isnan(d))
    if not diffs:
        return math.nan, math.nan, math.nan
    tail = int((1 - conf) / 2 * len(diffs))
    return ratio(pa) - ratio(pb), diffs[tail], diffs[-1 - tail]


def by_arm(run):
    out = {(i, a): [] for i in IMAGES for a in ARMS}
    for b in run["blocks"]:
        if b["valid"]:
            out[(b["image"], b["arm"])].append(b)
    return out


def judge(run):
    """The runbook's limits applied to a run."""
    arms = by_arm(run)
    tot = {k: totals(v) for k, v in arms.items()}
    problems, checks = [], []
    for key, t in tot.items():
        if t["requests"] < MIN_REQUESTS:
            problems.append(f"{key[0]} {key[1]}: {t['requests']} requests, {MIN_REQUESTS} needed")
    for image in IMAGES:
        t = tot[(image, "closed")]
        if t["requests"] and pct(t["acked"], t["requests"]) < MIN_CLOSED_PCT:
            problems.append(f"{image} closed: only {pct(t['acked'], t['requests']):.0f} % "
                            f"acknowledged, {MIN_CLOSED_PCT:.0f} needed")
    reproduced = []
    for image in IMAGES:
        for arm in ("random", "shipped"):
            d = difference(arms[(image, arm)], arms[(image, "closed")], _acked)
            checks.append({"what": f"{image} {arm}: acknowledged, against closed", "diff": d, "conf": 95,
                           "ok": d[0] >= -LIMIT_POINTS, "limit": image == "ble"})
            if d[0] < -LIMIT_POINTS and d[2] < 0:
                reproduced.append((image, arm))
    for arm in ("random", "shipped"):
        for ch, ref, what in (("hr", ("ble", "closed"), "heart-rate loss, against closed"),
                              ("rd", ("ant", arm), "RD loss, against no Bluetooth")):
            # 99 %: four of these, and one false alarm fails the run.
            d = difference(arms[("ble", arm)], arms[ref], _lost(ch), conf=0.99)
            checks.append({"what": f"ble {arm}: {what}", "diff": d, "conf": 99,
                           "ok": not d[1] > 0, "limit": True})
    if problems:
        verdict = "NOT VALID"
    else:
        verdict = "PASS" if all(c["ok"] for c in checks if c["limit"]) else "FAIL"
    return {"totals": tot, "problems": problems, "checks": checks, "verdict": verdict,
            "reproduced": reproduced}


def report(run):
    j = judge(run)
    lines = ["image arm      blocks requests  acked  answered (unacked)  HR loss   RD loss"]
    for (image, arm), t in j["totals"].items():
        rd = f"{pct(t['rd_slots'] - t['rd_got'], t['rd_slots']):6.1f} %" if t["rd_slots"] else "       -"
        lines.append(
            f"{image:5} {arm:8} {t['blocks']:6} {t['requests']:8} "
            f"{pct(t['acked'], t['requests']):5.1f} % {pct(t['answered'], t['requests']):5.1f} %"
            f" ({t['answered_unacked']:3})      "
            f"{pct(t['hr_slots'] - t['hr_got'], t['hr_slots']):6.1f} % {rd}")
    lines.append("")
    lines.append("RD open blocks by delay (ms asked, ms measured, acked, RD heard):")
    for image in IMAGES:
        cells = []
        for b in sorted((b for b in run["blocks"] if b["valid"] and b["image"] == image
                         and b["arm"] != "closed"), key=lambda b: b["delay_ms"]):
            n, d = _acked(b)
            ph = "?" if b["phase_ms"] is None else f"{b['phase_ms']:.0f}"
            cells.append(f"{b['delay_ms']}/{ph}: {n}/{d} {b['rd'][0]}/{b['rd'][1]}")
        for i in range(0, len(cells), 4):
            lines.append(f"  {image}  " + "   ".join(cells[i:i + 4]))
    lines.append("")
    for c in j["checks"]:
        d = c["diff"]
        flag = ("ok  " if c["ok"] else "FAIL") if c["limit"] else "info"
        lines.append(f"{flag} {c['what']}: {d[0]:+.1f} points ({c['conf']} % {d[1]:+.1f} to {d[2]:+.1f})")
    bad = [b for b in run["blocks"] if not b["valid"]]
    if bad:
        lines.append(f"{len(bad)} invalid blocks, not counted: "
                     + "; ".join(f"{b['image']} {b['arm']} ({b['why']})" for b in bad))
    lines += [f"problem: {p}" for p in j["problems"]]
    lines.append("starved (more than 5 points below closed, interval clear of 0): "
                 + (", ".join(f"{i} {a}" for i, a in j["reproduced"]) or "no arm"))
    lines.append(f"RESULT: {j['verdict']}")
    return "\n".join(lines)


# ── The plan of a run ────────────────────────────────────────────────────

def schedule(seed, visits=5):
    """Visits in random order; in each, the arms' blocks in random order. Both
    images get the same list of random delays, one from each of 4 x visits
    equal parts of the period."""
    rng = random.Random(seed)
    n = 4 * visits
    width = (MAX_DELAY_MS + 1) / n
    delays = [min(MAX_DELAY_MS, int((i + rng.random()) * width)) for i in range(n)]
    out = []
    for image in IMAGES:
        mine = delays[:]
        rng.shuffle(mine)
        for v in range(visits):
            blocks = [{"arm": "closed", "delay_ms": None, "n": 10} for _ in range(4)]
            blocks += [{"arm": "random", "delay_ms": d, "n": 10} for d in mine[4 * v:4 * v + 4]]
            blocks += [{"arm": "shipped", "delay_ms": 0, "n": 20}]
            rng.shuffle(blocks)
            out.append({"image": image, "blocks": blocks})
    rng.shuffle(out)
    return out


# ── The bench procedure, on a rig or on the simulated one ────────────────

class Bench:
    """rig: now(), send(stick, body, acked), poll(until) -> (t, stick, kind,
    data) or None at `until`, flash(image). kind is 'page' (8 bytes) or 'ev'."""

    def __init__(self, rig, say=print):
        self.rig = rig
        self.say = say
        self.forget()

    def forget(self):
        self.hr, self.rd = [], []
        self.byte1 = None           # page 4 byte [1]: 0 = RD closed
        self.byte1_at = -1e9
        self.owed = {"hr": False, "rd": False}   # a message the stick still holds
        self.refused = False
        self.pinging = False
        self.ping_at = 0.0

    def pump(self, until, stop=None):
        """Read until `until`, or until stop(kind, stick, data) is true."""
        while True:
            now = self.rig.now()
            if self.pinging and now >= self.ping_at and self.rd and now - self.rd[-1] < 1.0:
                self.rig.send("rd", ap.encode_rd_speed(768), False)
                self.ping_at = now + PING_S
            step = min(until, max(self.ping_at, now + 0.05)) if self.pinging else until
            ev = self.rig.poll(step)
            if ev is None:
                if self.rig.now() >= until:
                    return False
                continue
            t, stick, kind, data = ev
            if kind == "ev" and data in (EV_ACKED, EV_FAILED, EV_REFUSED):
                self.owed[stick] = False
                self.refused |= data == EV_REFUSED
            if kind == "page":
                (self.hr if stick == "hr" else self.rd).append(t)
                if stick == "hr" and data[0] & 0x7F == 4:
                    self.byte1, self.byte1_at = data[1], t
            if stop and stop(kind, stick, data):
                return True

    def acked_send(self, stick, body, wait=3.0):
        """One acknowledged message, never repeated here. True if acknowledged."""
        got = []

        def result(kind, who, data):
            if kind == "ev" and who == stick and data in (EV_ACKED, EV_FAILED):
                got.append(data)
            return bool(got)
        if not self.owed[stick]:
            self.rig.send(stick, body, True)
            self.owed[stick] = True
        self.pump(self.rig.now() + wait, result)
        return got == [EV_ACKED]

    def ask(self, leader):
        """Page 70 for page 0x4A. The strap sends 0x4A only when asked.

        If the strap goes silent the stick keeps the message, and takes no
        other until it is done with it: those requests count as not
        acknowledged, with "result" false."""
        t0 = self.rig.now()
        state = {"acked": None, "answered": False}

        def seen(kind, stick, data):
            if stick != "hr":
                return False
            if kind == "ev" and data in (EV_ACKED, EV_FAILED) and state["acked"] is None:
                state["acked"] = data == EV_ACKED
            if kind == "page" and data[0] & 0x7F == ap.PAGE_RD_OPEN_CHANNEL:
                page = bytes([data[0] & 0x7F]) + bytes(data[1:])
                state["answered"] |= ap.decode_rd_open_channel(page)["leader_id_24"] == leader
            return state["acked"] is not None and state["answered"]
        if self.owed["hr"]:
            self.pump(t0 + ANSWER_S)
            return {"t": round(t0, 3), "acked": False, "result": False, "answered": False}
        self.rig.send("hr", ap.encode_common_70(ap.PAGE_RD_OPEN_CHANNEL, 1), True)
        self.owed["hr"] = True
        done = self.pump(t0 + ANSWER_S, seen)
        if not done and state["acked"] is None:
            # Still waiting for a slot it can hear: the next request needs it gone.
            self.pump(t0 + 4.0, lambda *a: seen(*a) or state["acked"] is not None)
        return {"t": round(t0, 3), "acked": bool(state["acked"]),
                "result": state["acked"] is not None, "answered": state["answered"]}

    def rd_is(self, is_open, since):
        return (self.byte1 is not None and self.byte1_at > since
                and (self.byte1 != 0) == is_open)

    def wait_rd(self, is_open, wait):
        since = self.rig.now()
        return self.pump(since + wait, lambda *_: self.rd_is(is_open, since))

    def open_rd(self, delay_ms):
        body = ap.encode_rd_open_channel(LEADER_BASE | delay_ms, RD_FREQ)
        n = len(self.rd)
        for _ in range(8):
            self.acked_send("hr", body)
            # Page 4 says so, or RD is simply there (heart rate may be what
            # went silent).
            since = self.rig.now()
            if self.pump(since + 1.5, lambda *_, s=since: self.rd_is(True, s) or len(self.rd) > n):
                break
        else:
            return False
        self.pinging, self.ping_at = True, 0.0
        # A phase at which RD is never sent is a result, so go on without it.
        self.pump(self.rig.now() + 6.0, lambda *_: len(self.rd) >= n + 2)
        return True

    def close_rd(self):
        """Page 0x4B where RD is heard; otherwise the strap closes by itself,
        10 s after the last ping or 30 s after an open with none."""
        self.pinging = False
        end = self.rig.now() + 45.0
        while self.rig.now() < end:
            if self.rd and self.rig.now() - self.rd[-1] < 1.0:
                self.acked_send("rd", bytes([ap.PAGE_RD_CLOSE_SESSION]) + b"\xff" * 7, 1.0)
            if self.wait_rd(False, 1.0):
                return True
        return False

    def block(self, image, plan):
        out = {"image": image, "arm": plan["arm"], "delay_ms": plan["delay_ms"],
               "requests": [], "hr": [0, 0], "rd": None, "phase_ms": None,
               "valid": False, "why": ""}
        opened = plan["arm"] != "closed"
        if not self.wait_rd(False, 3.0) and not self.close_rd():
            out["why"] = "RD would not close"
            return out
        leader = 0
        if opened:
            if not self.open_rd(plan["delay_ms"]):
                out["why"] = "RD did not open"
                return out
            leader = LEADER_BASE | plan["delay_ms"]
        self.refused = False
        start = self.rig.now()
        for _ in range(plan["n"]):
            out["requests"].append(self.ask(leader))
        end = self.rig.now()
        out["start"], out["end"] = round(start, 3), round(end, 3)
        out["hr"] = list(grid_count(self.hr, start, end))
        if opened:
            out["rd"] = list(grid_count(self.rd, start, end))
            out["phase_ms"] = phase_ms(self.hr, self.rd, start, end)
        out["valid"] = self.wait_rd(opened, 3.0)
        silent = opened and not any(t > end for t in self.hr) and any(t > end for t in self.rd)
        if silent:
            # RD is on the air and heart rate is not: a result, not a mishap.
            out["valid"], out["why"] = True, "heart rate silent"
        elif self.refused:
            out["valid"], out["why"] = False, "the stick refused a message"
        elif not out["valid"]:
            out["why"] = "RD closed during the block" if opened else "RD opened during the block"
        if opened:
            self.close_rd()
        return out

    def run(self, plan, keep):
        """Every visit; an invalid block is done again, twice at most."""
        for i, visit in enumerate(plan):
            self.rig.flash(visit["image"])
            self.forget()
            if not self.pump(self.rig.now() + 60.0, lambda *_: len(self.hr) >= 4):
                raise RuntimeError(f"{visit['image']}: no heart rate within 60 s of the flash")
            todo = [(b, 0) for b in visit["blocks"]]
            while todo:
                b, tries = todo.pop(0)
                r = self.block(visit["image"], b)
                r["visit"] = i
                keep(r)
                n, d = _acked(r)
                self.say(f"{self.rig.now() - self.rig.t0:6.0f} s  visit {i + 1}/{len(plan)} "
                         f"{r['image']} {r['arm']:7} delay {r['delay_ms']}  acked {n}/{d}  "
                         f"HR {r['hr'][0]}/{r['hr'][1]}  RD {r['rd']}  phase {r['phase_ms']}"
                         + (f"  {r['why']}" if r["valid"] else f"  INVALID: {r['why']}"))
                if not r["valid"] and tries < 2:
                    todo.append((b, tries + 1))


# ── The simulated strap and sticks (--dry-run) ───────────────────────────

class SimRig:
    """A strap and two sticks on a virtual clock. fault:
    none     each message is lost with the room's probability only
    starved  with Bluetooth and RD open, the strap hears nothing (2026-12-11)
    close    what radiant/tests/api/src/test_two_masters.c finds: with
             Bluetooth, whichever is less than 5.8 ms behind the other is
             never sent, and with RD 3.8 to 4.0 ms behind, heart rate hears
             nothing either"""

    SHIPPED_MS = 3.9
    LOSS = 0.05

    def __init__(self, fault="none", seed=1):
        self.fault = fault
        self.rng = random.Random(seed)
        self.t = self.t0 = 100.0
        self.out = []
        self.flash("ant")

    def flash(self, image):
        self.t += 25.0
        self.image = image
        self.hr_next = self.t + self.rng.random() * PERIOD_S
        self.pending = {"hr": None, "rd": None}
        self.reply = False
        self.leader = 0
        self.rd_next = self.close_at = None

    def now(self):
        return self.t

    def send(self, stick, body, acked):
        self.pending[stick] = (bytes(body), acked)

    def _offset_ms(self):
        return (self.SHIPPED_MS + (self.leader & 0xFF)) % (1000 * PERIOD_S)

    def _deaf(self):
        if self.image != "ble" or self.rd_next is None:
            return False
        return self.fault == "starved" or (self.fault == "close"
                                           and 3.8 <= self._offset_ms() <= 4.0)

    def _silent(self, stick):
        if self.fault != "close" or self.image != "ble" or self.rd_next is None:
            return False
        behind = self._offset_ms()
        return (behind if stick == "rd" else 1000 * PERIOD_S - behind) < 5.8

    def _uplink(self, stick, deaf):
        """The stick heard a beacon and answers in its slot."""
        if self.pending[stick] is None:
            return None
        body, acked = self.pending[stick]
        self.pending[stick] = None
        got = not deaf and self.rng.random() >= self.LOSS
        if acked:
            ok = got and self.rng.random() >= self.LOSS / 2
            self.out.append((self.t, stick, "ev", EV_ACKED if ok else EV_FAILED))
        return body if got else None

    def _slot(self):
        if self.rd_next is not None and self.rd_next < self.hr_next:
            self.t, self.rd_next = self.rd_next, self.rd_next + PERIOD_S
            if self._silent("rd") or self.rng.random() < self.LOSS:
                return
            self.out.append((self.t, "rd", "page", bytes(8)))
            body = self._uplink("rd", False)
            if body and body[0] == ap.PAGE_RD_SPEED:
                self.close_at = self.t + 10.0
            elif body and body[0] == ap.PAGE_RD_CLOSE_SESSION:
                self.close_at = self.t
            return
        self.t, self.hr_next = self.hr_next, self.hr_next + PERIOD_S
        if self.close_at is not None and self.t >= self.close_at:
            self.rd_next, self.close_at, self.leader = None, None, 0
        if self.reply:
            page = (ap.encode_rd_open_channel(self.leader, RD_FREQ) if self.leader
                    else ap.encode_rd_open_channel_reply(None))
        else:
            page = bytes([4, 0 if self.rd_next is None else 2]) + bytes(6)
        self.reply = False
        if self._silent("hr") or self.rng.random() < self.LOSS:
            return
        self.out.append((self.t, "hr", "page", page))
        body = self._uplink("hr", self._deaf())
        if body is None:
            return
        if body[0] == ap.PAGE_COMMON_REQUEST:
            self.reply = True
        elif body[0] == ap.PAGE_RD_OPEN_CHANNEL and self.rd_next is None:
            self.leader = ap.decode_rd_open_channel(body)["leader_id_24"]
            self.rd_next = self.t + PERIOD_S + self._offset_ms() / 1000
            self.close_at = self.t + 30.0

    def poll(self, until):
        while not self.out:
            if min(self.hr_next, self.rd_next or math.inf) > until:
                self.t = max(self.t, until)
                return None
            self._slot()
        return self.out.pop(0)


# ── The real rig ─────────────────────────────────────────────────────────

class Console(threading.Thread):
    """The strap's log, to a file. The port may die (a known probe fault):
    that ends the log, not the run."""

    def __init__(self, port, path):
        super().__init__(daemon=True)
        import serial
        self.port = serial.Serial(port, 115200, timeout=0.5)
        self.port.dtr = True
        self.path = path
        self.device = None
        self.start()

    def run(self):
        buf = b""
        with open(self.path, "ab") as f:
            while True:
                try:
                    data = self.port.read(256)
                except Exception as exc:
                    f.write(f"\n[log port lost: {exc}]\n".encode())
                    return
                f.write(data)
                f.flush()
                buf = (buf + data)[-4096:]
                m = re.findall(rb"transmitting: device #(\d+)", buf)
                if m:
                    self.device = int(m[-1])
                    buf = buf[buf.rfind(b"transmitting: device #") + 40:]


class Rig:
    """The strap on J-Link and two ANT sticks, one reader thread each."""

    def __init__(self, args):
        self.args = args
        self.hexes = {"ant": Path(args.ant_hex).resolve(), "ble": Path(args.ble_hex).resolve()}
        self.device = args.device
        self.console = Console(args.log_port, str(args.out) + ".console.log") if args.log_port else None
        self.sticks = {}
        self.q = queue.Queue()
        self.t0 = time.monotonic()

    @staticmethod
    def now():
        return time.monotonic()

    def flash(self, image):
        if self.console:
            self.console.device = None
        cmd = ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
               str(REPO / "scripts" / "flash_sim_jlink.ps1"),
               "-HexPath", str(self.hexes[image]), "-Serial", self.args.jlink]
        for attempt in (1, 2):
            p = subprocess.run(cmd, capture_output=True, text=True, errors="replace", timeout=180)
            text = p.stdout + p.stderr
            with open(str(self.args.out) + ".flash.log", "a", encoding="utf-8") as f:
                f.write(f"== {image} attempt {attempt} rc {p.returncode}\n{text}\n")
            # J-Link can exit 0 without having programmed anything.
            if p.returncode == 0 and flash_took(text):
                break
        else:
            raise RuntimeError(f"flash of {image} failed twice; read {self.args.out}.flash.log")
        self._identity()
        if not self.sticks:
            self._open_sticks()

    def _identity(self):
        """The number is in the board's settings, so both images share it."""
        end = time.monotonic() + 15
        while self.console and self.console.device is None and time.monotonic() < end:
            time.sleep(0.2)
        said = self.console.device if self.console else None
        if self.device is None:
            self.device = said
        if self.device is None:
            raise RuntimeError("the strap's device number is unknown: give --device, or a "
                               "--log-port that prints 'transmitting: device #N'")
        if said is not None and said != self.device:
            raise RuntimeError(f"the strap is device {said} now, not {self.device}")

    def _open_sticks(self):
        import ant_wire as w
        from rd_display import Radio
        for name, serial, dtype, freq in (
                ("hr", self.args.hr_serial, 0x78, 57),
                ("rd", self.args.rd_serial, ap.RD_DEVICE_TYPE, RD_FREQ)):
            r = Radio(serial, False)
            r.open_slave(0, self.device, dtype, 5, freq, ap.RD_PERIOD_HR_RD)
            # Level 3 is 0 dBm on both sticks (4 is a Garmin stick's weakest).
            r.cmd(w.MESG_CHANNEL_RADIO_TX_POWER_ID, bytes([0, 3]), f"{name} power")
            self.sticks[name] = r
            threading.Thread(target=self._read, args=(name, r, w), daemon=True).start()

    def _read(self, name, r, w):
        while True:
            try:
                f = r.reader.next_frame(time.monotonic() + 2.0)
            except Exception as exc:
                self.q.put((time.monotonic(), name, "dead", str(exc)))
                return
            t = time.monotonic()
            if f is None:
                continue
            mid, b = f
            if mid in (w.MESG_BROADCAST_DATA_ID, w.MESG_ACKNOWLEDGED_DATA_ID) and len(b) >= 9:
                self.q.put((t, name, "page", bytes(b[1:9])))
            elif mid == w.MESG_RESPONSE_EVENT_ID and len(b) >= 3:
                if b[1] == 1:
                    self.q.put((t, name, "ev", b[2]))
                elif b[1] == w.MESG_ACKNOWLEDGED_DATA_ID and b[2]:
                    self.q.put((t, name, "ev", EV_REFUSED))

    def send(self, stick, body, acked):
        self.sticks[stick].send(0, bytes(body), acked)

    def poll(self, until):
        try:
            ev = self.q.get(timeout=max(0.0, until - time.monotonic()))
        except queue.Empty:
            return None
        if ev[2] == "dead":
            raise RuntimeError(f"the {ev[1]} stick is gone: {ev[3]}")
        return ev


def flash_took(text):
    """The same test as tools/ant_prov_ab.py's."""
    return ("O.K." in text and "Cannot connect" not in text
            and "ERROR" not in text.upper().replace("ERRORS", ""))


# ── Main ─────────────────────────────────────────────────────────────────

def parse(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--dry-run", action="store_true", help="a simulated strap and sticks, no hardware")
    p.add_argument("--fault", choices=("none", "starved", "close"), default="close",
                   help="what the simulated strap does wrong")
    p.add_argument("--report", metavar="JSON", nargs="+",
                   help="judge a saved run again, or several as one, and stop")
    p.add_argument("--ant-hex", help="the strap without Bluetooth (rd.conf;rd_bench.conf)")
    p.add_argument("--ble-hex", help="the strap with Bluetooth (ble.conf;rd.conf;rd_bench.conf)")
    p.add_argument("--jlink", default="1057737173", help="the strap's J-Link serial")
    p.add_argument("--log-port", help="the strap's console, for its device number and log")
    p.add_argument("--device", type=int, help="the strap's device number, if there is no console")
    p.add_argument("--hr-serial", default="006", help="stick on the heart-rate channel")
    p.add_argument("--rd-serial", default="755972D7183A6183", help="stick on the RD channel")
    p.add_argument("--visits", type=int, default=5, help="visits an image (5: the shortest valid run)")
    p.add_argument("--seed", type=int, help="default: from the clock; saved with the run")
    p.add_argument("--out", help="the raw record, written after every block")
    args = p.parse_args(argv)
    if not (args.report or args.dry_run) and not (args.ant_hex and args.ble_hex and args.out):
        p.error("a bench run needs --ant-hex, --ble-hex and --out")
    if args.visits < 1:
        p.error("--visits: 1 or more")
    return args


def main(argv=None) -> int:
    args = parse(argv)
    if args.report:
        run = {"blocks": [b for p in args.report
                          for b in json.loads(Path(p).read_text(encoding="utf-8"))["blocks"]]}
        print(report(run))
        return 0 if judge(run)["verdict"] == "PASS" else 1
    seed = args.seed if args.seed is not None else int(time.time())
    run = {"tool": "ant_two_master", "seed": seed, "visits": args.visits,
           "dry_run": args.fault if args.dry_run else None, "blocks": []}
    if args.dry_run:
        rig = SimRig(args.fault, seed)
    else:
        run["images"] = {i: hashlib.sha256(Path(p).read_bytes()).hexdigest()
                         for i, p in (("ant", args.ant_hex), ("ble", args.ble_hex))}
        rig = Rig(args)

    def save():
        if args.out:
            run["device"] = getattr(rig, "device", None)
            Path(args.out).write_text(json.dumps(run, indent=1), encoding="utf-8")

    def keep(block):
        run["blocks"].append(block)
        save()

    try:
        Bench(rig).run(schedule(seed, args.visits), keep)
    except (RuntimeError, KeyboardInterrupt, subprocess.TimeoutExpired) as exc:
        print(f"STOPPED: {exc or 'interrupted'}; what was measured is kept", file=sys.stderr)
        run["stopped"] = str(exc)
        save()
        print(report(run))
        return 2
    run["seconds"] = round(rig.now() - rig.t0)
    save()
    print()
    print(report(run))
    print(f"run time {run['seconds'] / 60:.0f} min, seed {seed}"
          + (" (simulated)" if args.dry_run else ""))
    return 0 if judge(run)["verdict"] == "PASS" else 1


if __name__ == "__main__":
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(line_buffering=True)
    sys.exit(main())
