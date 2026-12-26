#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Does a strap still answer on its heart-rate channel while its running
dynamics channel is open, and does Bluetooth change that?

The strap (apps/hrm_ble) is two ANT+ masters on one radio: heart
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

TIME: a run takes about 17 minutes, and a result is two of them, with different
seeds, judged together by --report. One run alone is never a result, whatever it
shows: the sample is fixed beforehand. Images are swapped five visits each in random order: over UF2 (a Feather, which
reboots itself into its bootloader) or over J-Link (an nRF54L15 DK). Nothing
needs a button. --smoke is one short block of each arm on each image: it shows
that the rig works, and is never a result.

    python tools/ant_two_master.py --dry-run            # no hardware
    python tools/ant_two_master.py --strap-uf2 755972D7183A6183 \\
        --ant-image build/img/feather_ant.uf2 --ble-image build/img/feather_ble.uf2 \\
        --rd-port COM5 --out run.json
    python tools/ant_two_master.py --strap-jlink 1057737173 --log-port COM11 \\
        --ant-image build/img/strap_ant.hex --ble-image build/img/strap_ble.hex \\
        --rd-port COM5 --out run.json
    python tools/ant_two_master.py --report run1.json run2.json    # the result

Exit code: 0 PASS, 1 FAIL or NOT VALID (so a single run always ends 1), 2 stopped
early or files --report refuses, 3 stopped early by an I/O error (a stick or the
strap's console went away).

The limits and the bench steps, with every trap:
docs/evidence/bench/2026-12-26-two-masters-ble-runbook.md
"""

from __future__ import annotations

import argparse
import collections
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
RUNS = 2                # the sample: two whole runs, judged together
LIMIT_POINTS = 5.0      # RD open against RD closed, acknowledged first try
CONF = 0.99             # of every interval; six of them, one false alarm fails the run
MAX_DROPPED = 1         # void blocks an arm may lose to any one cause
MAX_DROPPED_ALL = 2     # and to all causes together
MIN_CLOSED_PCT = 80.0   # below this the room or the rig is at fault, not the strap
MIN_RD_PCT = 80.0       # RD heard without Bluetooth at random phases: same reason

VERSION = 2             # of the record and of the limits: runs of two are never one result

# What the strap has to say of itself (`hrm status`), by image.
BLUETOOTH = {"ant": "none", "ble": "advertising"}

ANSWER_S = 0.75         # three slots for the page to come back
PING_S = 1.0
EV_ACKED, EV_FAILED = 5, 6                   # EVENT_TRANSFER_TX_COMPLETED / _FAILED
EV_REFUSED = -1                              # the stick would not take the message


SILENT_BEFORE = "strap silent before the block"
RD_CLOSED = "RD closed during the block"
RESTARTED = "the strap restarted"


# ── Counting (pure; tools/test_ant_two_master.py) ────────────────────────

def grid_count(times, start, end, period=PERIOD_S):
    """(received, expected) broadcasts in [start, end].

    The frames heard set the slot grid, which is laid over the whole window: a
    slot before the first frame heard is missed as much as one after the last. A
    frame counts once per slot. Nothing heard: every slot that fits is missed."""
    inside = [t for t in times if start <= t <= end]
    if not inside:
        return 0, int((end - start) / period)
    ref = inside[0]
    ref += statistics.median(((t - ref + period / 2) % period) - period / 2 for t in inside)
    heard = {round((t - ref) / period) for t in times}
    first = math.ceil((start - ref) / period - 0.005)       # 1 ms of rounding
    # Half a slot short of the end: a frame on its way is not a lost one.
    last = max(math.floor((end - ref) / period - 0.5), round((inside[-1] - ref) / period))
    return sum(first <= n <= last for n in heard), last - first + 1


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


def t_quantile(p, df):
    """Student's t, by the usual series on the normal one: within 1 % at 99.5 % from
    6 degrees of freedom up."""
    z = statistics.NormalDist().inv_cdf(p)
    return (z + (z**3 + z) / (4 * df) + (5 * z**5 + 16 * z**3 + 3 * z) / (96 * df**2)
            + (3 * z**7 + 19 * z**5 + 17 * z**3 - 15 * z) / (384 * df**3))


def difference(a, b, part, conf=CONF):
    """Ratio of a minus ratio of b in points, and its interval. The spread is that
    between whole blocks (requests in one block share a phase), and Student's t
    allows for how few they are."""
    if min(len(a), len(b)) < 2:
        return math.nan, math.nan, math.nan
    ratios, var, dof = [], 0.0, 0.0
    for blocks in (a, b):
        pairs, k = [part(x) for x in blocks], len(blocks)
        total = sum(d for _, d in pairs)
        if not total:
            return math.nan, math.nan, math.nan
        r = sum(n for n, _ in pairs) / total
        v = k / (k - 1) * sum((n - r * d) ** 2 for n, d in pairs) / total**2
        ratios.append(r)
        var += v
        dof += v * v / (k - 1)
    d = 100 * ratios[0] - 100 * ratios[1]
    half = 100 * math.sqrt(var) * t_quantile((1 + conf) / 2, var * var / dof) if var else 0.0
    return d, d - half, d + half


def by_arm(run):
    out = {(i, a): [] for i in IMAGES for a in ARMS}
    for b in run["blocks"]:
        if b["valid"]:
            out[(b["image"], b["arm"])].append(b)
    return out


def sample():
    """Requests an arm of a whole result has: RUNS runs as schedule() plans them."""
    out = collections.Counter()
    for v in schedule(0):
        for b in v["blocks"]:
            out[(v["image"], b["arm"])] += RUNS * b["n"]
    return out


def dropped(run):
    """Void blocks, by image, arm and cause."""
    out = collections.Counter((b["image"], b["arm"], b["why"])
                              for b in run["blocks"] if not b["valid"])
    arms = collections.Counter((i, a) for i, a, _ in out.elements())
    return out, arms


def judge(run):
    """The runbook's limits applied to a run, or to pool()'s of two.

    A fault of the strap with Bluetooth is a FAIL whatever else is missing. A
    fault of anything else leaves nothing to judge: NOT VALID."""
    arms = by_arm(run)
    tot = {k: totals(v) for k, v in arms.items()}
    problems, checks, faults = [], [], []

    def blame(image, what):
        (faults if image == "ble" else problems).append(f"{image}: {what}")
    if run.get("stopped"):
        problems.append(f"the run stopped early: {run['stopped']}")
    for image in IMAGES:
        n = sum(b.get("restarted", False) for b in run["blocks"] if b["image"] == image)
        if n:       # nothing in a visit resets it, so it did that itself
            blame(image, f"the strap restarted by itself in {n} blocks")
    causes, all_causes = dropped(run)
    for (image, arm, why), n in sorted(causes.items()):
        if n <= MAX_DROPPED or why == SILENT_BEFORE or why == RESTARTED:
            continue            # these two have lines of their own
        what = f"{arm}: {n} blocks void ({why}), {MAX_DROPPED} allowed"
        if why == RD_CLOSED:    # it closes when it no longer hears its display
            blame(image, what)
        else:
            problems.append(f"{image}: {what}")
    for (image, arm), n in sorted(all_causes.items()):
        if n > MAX_DROPPED_ALL:
            problems.append(f"{image}: {arm}: {n} blocks void in all, {MAX_DROPPED_ALL} allowed")
    for key, need in sample().items():
        if tot[key]["requests"] < need:
            problems.append(f"{key[0]} {key[1]}: {tot[key]['requests']} requests, {need} needed")
    for image in IMAGES:
        t = tot[(image, "closed")]
        if t["requests"] and pct(t["acked"], t["requests"]) < MIN_CLOSED_PCT:
            problems.append(f"{image} closed: only {pct(t['acked'], t['requests']):.0f} % "
                            f"acknowledged, {MIN_CLOSED_PCT:.0f} needed")
    t = tot[("ant", "random")]
    if t["rd_slots"] and pct(t["rd_got"], t["rd_slots"]) < MIN_RD_PCT:
        # Else the same stick deaf to both images would read as "no worse".
        problems.append(f"ant random: only {pct(t['rd_got'], t['rd_slots']):.0f} % of RD heard, "
                        f"{MIN_RD_PCT:.0f} needed: RD loss cannot be judged")
    for image in IMAGES:
        n = sum(b.get("bluetooth") != BLUETOOTH[image]
                for a in ARMS for b in arms[(image, a)])
        if n:
            problems.append(f"{image}: {n} blocks without the strap's word that Bluetooth is "
                            f"{BLUETOOTH[image]}")
    dark = sum(b["why"].startswith(SILENT_BEFORE) for b in run["blocks"])
    if dark:
        problems.append(f"{dark} blocks could not start: the strap was silent on both channels, "
                        "with both sticks alive")
    # RD opened and not one broadcast heard: a result of its own, not a loss rate.
    unheard = [k for k, t in tot.items() if t["rd_slots"] and not t["rd_got"]]
    reproduced = []
    for image in IMAGES:
        for arm in ("random", "shipped"):
            d = difference(arms[(image, arm)], arms[(image, "closed")], _acked)
            # More than the limit below, and surely below at all.
            starved = d[0] < -LIMIT_POINTS and d[2] < 0
            checks.append({"what": f"{image} {arm}: acknowledged, against closed", "diff": d,
                           "ok": not starved, "limit": image == "ble", "unseen": -d[1]})
            if starved:
                reproduced.append((image, arm))
    for arm in ("random", "shipped"):
        for ch, ref, what in (("hr", ("ble", "closed"), "heart-rate loss, against closed"),
                              ("rd", ("ant", arm), "RD loss, against no Bluetooth")):
            d = difference(arms[("ble", arm)], arms[ref], _lost(ch))
            checks.append({"what": f"ble {arm}: {what}", "diff": d,
                           "ok": not d[1] > 0, "limit": True, "unseen": d[2]})
        # The comparison above says "no worse" when neither image sends RD.
        checks.append({"what": f"ble {arm}: RD heard at all", "diff": None,
                       "ok": ("ble", arm) not in unheard, "limit": True})
    if faults:
        verdict = "FAIL"
    elif problems:
        verdict = "NOT VALID"
    else:
        verdict = "PASS" if all(c["ok"] for c in checks if c["limit"]) else "FAIL"
    return {"totals": tot, "problems": problems, "faults": faults, "checks": checks,
            "verdict": verdict, "reproduced": reproduced, "unheard": unheard}


def pool(runs):
    """Whole runs of one setup as one. ValueError if they are not that."""
    for name, run in runs:
        for flag in ("smoke", "dry_run"):
            if flag not in run:
                raise ValueError(f"{name}: not a run of this version of the tool")
            if run[flag]:
                raise ValueError(f"{name}: a {flag.replace('_', ' ')} is never a result")
    if len(runs) == 1:
        return runs[0][1]
    if len(runs) != RUNS:
        raise ValueError(f"{len(runs)} runs: a result is {RUNS}, no more")
    for name, run in runs:
        if run.get("stopped"):
            raise ValueError(f"{name}: stopped early ({run['stopped']}); report it by itself")
    (one, first), (two, second) = runs
    for what in ("version", "images", "setup", "device"):
        if what not in first or first[what] != second.get(what):
            raise ValueError(f"{one} and {two}: not the same {what}")
    if first["seed"] == second["seed"]:
        raise ValueError(f"{one} and {two}: the same seed")
    return {**first, "seed": [first["seed"], second["seed"]],
            "blocks": first["blocks"] + second["blocks"]}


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
        if d is None:
            lines.append(f"{flag} {c['what']}")
            continue
        lines.append(f"{flag} {c['what']}: {d[0]:+.1f} points ({100 * CONF:.0f} % {d[1]:+.1f} to "
                     f"{d[2]:+.1f}; {max(0.0, c['unseen']):.0f} points worse not excluded)")
    bad = [b for b in run["blocks"] if not b["valid"]]
    if bad:
        lines.append(f"{len(bad)} invalid blocks, not counted: "
                     + "; ".join(f"{b['image']} {b['arm']} ({b['why']})" for b in bad))
    lines += [f"fault: {p}" for p in j["faults"]] + [f"problem: {p}" for p in j["problems"]]
    lines.append("starved (more than 5 points below closed, interval wholly below 0): "
                 + (", ".join(f"{i} {a}" for i, a in j["reproduced"]) or "no arm"))
    lines.append("RD opened and never heard: "
                 + (", ".join(f"{i} {a}" for i, a in j["unheard"]) or "no arm"))
    lines.append(f"RESULT: {j['verdict']}")
    return "\n".join(lines)


# ── The plan of a run ────────────────────────────────────────────────────

def smoke():
    """One short block of each arm on each image, Bluetooth last."""
    return [{"image": image, "blocks": [{"arm": "closed", "delay_ms": None, "n": 8},
                                        {"arm": "random", "delay_ms": 100, "n": 8},
                                        {"arm": "shipped", "delay_ms": 0, "n": 8}]}
            for image in IMAGES]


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
            blocks += [{"arm": "shipped", "delay_ms": 0, "n": 10} for _ in range(2)]
            rng.shuffle(blocks)
            out.append({"image": image, "blocks": blocks})
    rng.shuffle(out)
    return out


# ── The bench procedure, on a rig or on the simulated one ────────────────

class Bench:
    """rig: now(), send(stick, body, acked), poll(until) -> (t, stick, kind,
    data) or None at `until`, flash(image), alive(stick) (asks the stick itself
    for an answer), status() -> {"bluetooth": word, "starts": n, "up_ms": n} from
    the strap's console, or None. kind is 'page' (8 bytes), 'ev' or 'alive'."""

    def __init__(self, rig, say=print):
        self.rig = rig
        self.say = say
        self.owed = {"hr": False, "rd": False}   # a message the stick still holds
        self.forget()

    def forget(self):
        self.hr, self.rd = [], []
        self.byte1 = None           # page 4 byte [1]: 0 = RD closed
        self.byte1_at = -1e9
        self.refused = False
        self.pinging = False
        self.ping_at = 0.0

    def fresh(self, image):
        """After a flash: nothing heard before it may count, and both the stick's
        track and what it still owed have to settle first."""
        while self.pump(self.rig.now(), lambda *_: True):
            pass                    # what was queued; keeps the books of `owed`
        self.forget()
        since = self.rig.now()

        def settled(*_):
            now = self.rig.now()
            self.hr = [t for t in self.hr if t >= since]
            got, slots = grid_count(self.hr, now - 3.0, now)
            return now - since >= 3.0 and slots >= 10 and got >= 0.75 * slots
        if not self.pump(since + 60.0, settled):
            raise RuntimeError(f"{image}: no steady heart rate within 60 s of the flash")
        if self.owed["hr"]:         # sent into the first slot heard, or given up
            self.pump(self.rig.now() + 5.0, lambda *_: not self.owed["hr"])
        self.owed = {"hr": False, "rd": False}

    def sticks_answer(self):
        """The evidence that silence is the strap's: asked of each stick itself."""
        for stick in ("hr", "rd"):
            self.rig.alive(stick)
            if not self.pump(self.rig.now() + 2.0,
                             lambda kind, who, _d, s=stick: kind == "alive" and who == s):
                raise RuntimeError(f"the {stick} stick does not answer")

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
        self.sticks_answer()
        began = self.rig.now()

        def heard():
            return any(t > began for t in self.hr + self.rd)
        if not self.wait_rd(False, 3.0) and not self.close_rd():
            out["why"] = "RD would not close" if heard() else SILENT_BEFORE
            return out
        leader = 0
        if opened:
            began = self.rig.now()
            if not self.open_rd(plan["delay_ms"]):
                out["why"] = "RD did not open" if heard() else SILENT_BEFORE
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
        # One rule for every arm. A block is void only if a stick failed (raised
        # by sticks_answer()) or refused, or if the strap itself says that RD is
        # not as the arm wants it. A strap that says nothing is a result.
        out["valid"] = self.wait_rd(opened, 3.0)
        if self.refused:
            out["valid"], out["why"] = False, "the stick refused a message"
        elif not any(t > end for t in self.hr):
            out["valid"] = True
            out["why"] = ("heart rate silent" if any(t > end for t in self.rd)
                          else "strap silent")
        elif not out["valid"]:
            out["why"] = ("RD state not told" if self.byte1_at <= end else
                          RD_CLOSED if opened else "RD opened during the block")
        self.sticks_answer()
        if opened:
            self.close_rd()
        return out

    def run(self, plan, keep):
        """Every visit; an invalid block is done again, twice at most."""
        for i, visit in enumerate(plan):
            image = visit["image"]
            self.rig.flash(image)
            # Asked before the settling, so that a restart during it counts
            # against the first block.
            said, said_at = self.rig.status(), self.rig.now()
            self.fresh(image)
            if said is None or said["bluetooth"] != BLUETOOTH[image]:
                raise RuntimeError(f"{image}: Bluetooth should be {BLUETOOTH[image]}, "
                                   f"the strap says {said and said['bluetooth']}")
            todo = [(b, 0) for b in visit["blocks"]]
            while todo:
                b, tries = todo.pop(0)
                r = self.block(image, b)
                r["visit"] = i
                was, was_at = said, said_at
                said, said_at = self.rig.status(), self.rig.now()
                r["bluetooth"] = said and said["bluetooth"]
                # Its uptime has to have grown by the time that has passed. Less
                # than the last one is not the test: a block is longer than the
                # uptime a visit starts with.
                r["restarted"] = bool(said) and (
                    said["up_ms"] < was["up_ms"] + 1000 * (said_at - was_at) - 2000)
                if r["restarted"]:
                    r["valid"], r["why"] = False, RESTARTED
                elif said and r["bluetooth"] != BLUETOOTH[image]:
                    r["valid"], r["why"] = False, f"Bluetooth {r['bluetooth']}"
                elif said and said["starts"] != was["starts"]:
                    r["valid"], r["why"] = False, "Bluetooth stopped and started again"
                keep(r)
                if said is None:
                    raise RuntimeError("the strap's console stopped answering after this block: "
                                       f"{r['image']} {r['arm']} delay {r['delay_ms']}")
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
    close    roughly what the simulation of runbook section 2 finds, by how far
             RD is behind: CLOSE below. Both images, at their own phases
    partial  with Bluetooth and RD open, the strap misses PARTIAL of the messages
             it would have heard
    crash    with Bluetooth and RD open, it restarts once a block or so
    closes   with Bluetooth, it closes RD by itself after a few seconds"""

    # Heart rate deaf, RD never sent, heart rate never sent: ms behind it.
    CLOSE = {"ble": ([(1.45, 4.05), (26.6, 27.1), (241.75, 244.85)], [(0, 1.45), (4.6, 6.0)],
                     [(240.3, 241.75), (244.85, 247)]),
             "ant": ([(1.8, 2.85), (3.35, 3.8), (245.7, 245.85)], [(0, 0.45)],
                     [(245.85, 247)])}
    PARTIAL = 0.15

    SHIPPED_MS = 3.9
    LOSS = 0.05

    def __init__(self, fault="none", seed=1, loss=LOSS):
        self.fault = fault
        self.LOSS = loss
        self.booted = 0.0
        self.rng = random.Random(seed)
        self.t = self.t0 = 100.0
        self.out = []
        self.flash("ant")

    def flash(self, image):
        self.t += 25.0
        self.image = image
        self.booted = self.t
        self.hr_next = self.t + self.rng.random() * PERIOD_S
        self.pending = {"hr": None, "rd": None}
        self.reply = False
        self.leader = 0
        self.rd_next = self.close_at = None

    def now(self):
        return self.t

    def alive(self, stick):
        self.out.append((self.t, stick, "alive", b""))

    def status(self):
        self.t += 0.3
        return {"bluetooth": BLUETOOTH[self.image], "starts": int(self.image == "ble"),
                "up_ms": int(1000 * (self.t - self.booted))}

    def send(self, stick, body, acked):
        self.pending[stick] = (bytes(body), acked)

    def _offset_ms(self):
        return (self.SHIPPED_MS + (self.leader & 0xFF)) % (1000 * PERIOD_S)

    def _close(self, which):
        return self.fault == "close" and self.rd_next is not None and any(
            lo <= self._offset_ms() < hi for lo, hi in self.CLOSE[self.image][which])

    def _loaded(self, fault):
        """The strap has this fault, and Bluetooth and RD to show it."""
        return self.fault == fault and self.image == "ble" and self.rd_next is not None

    def _deaf(self):
        return (self._close(0) or self._loaded("starved")
                or (self._loaded("partial") and self.rng.random() < self.PARTIAL))

    def _silent(self, stick):
        return self._close(1 if stick == "rd" else 2)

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
        if self._loaded("crash") and self.rng.random() < 0.05:
            self.booted = self.t
            self.hr_next = self.t + 1.0
            self.rd_next, self.close_at, self.leader, self.reply = None, None, 0, False
            return
        if self._loaded("closes") and self.rng.random() < 0.05:
            self.close_at = self.t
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
    """The strap's console: its log to a file, and the answer to `hrm status`
    (apps/hrm_ble/src/hrm_bench.c). The port may die (a known probe fault, or the
    strap in its bootloader); then nothing is answered any more."""

    STATUS = re.compile(rb"hrm: device #(\d+) bluetooth (\w+) starts (\d+) up (\d+) ms\r?\n")

    def __init__(self, port, path):
        super().__init__(daemon=True)
        import serial
        self.port = serial.Serial(port, 115200, timeout=0.2, write_timeout=2)
        self.port.dtr = True
        self.path = path
        self.answers = queue.Queue()
        self.lost = False
        self.start()

    def run(self):
        buf = b""
        with open(self.path, "ab") as f:
            while not self.lost:
                try:
                    data = self.port.read(256)
                except Exception as exc:
                    self.lost = True
                    f.write(f"\n[console port lost: {exc}]\n".encode())
                    return
                f.write(data)
                f.flush()
                buf = (buf + data)[-4096:]
                while (m := self.STATUS.search(buf)):
                    self.answers.put({"device": int(m[1]), "bluetooth": m[2].decode(),
                                      "starts": int(m[3]), "up_ms": int(m[4])})
                    buf = buf[m.end():]

    def say(self, line):
        try:
            self.port.write(line.encode() + b"\r\n")
        except Exception:           # the reader finds out by itself
            pass

    def close(self):
        self.lost = True
        self.join(1.0)
        try:
            self.port.close()
        except Exception:
            pass

    def status(self, tries=3):
        while not self.answers.empty():
            self.answers.get()
        for _ in range(tries):
            if self.lost:
                return None
            self.say("\r\nhrm status")
            try:
                return self.answers.get(timeout=1.5)
            except queue.Empty:
                pass
        return None


def port_of(usb_serial):
    """The COM port of the USB device with this serial number, or None."""
    from serial.tools import list_ports
    return next((p.device for p in list_ports.comports()
                 if (p.serial_number or "").upper() == usb_serial.upper()), None)


def touch_1200(port):
    """Open at 1200 baud and let DTR go: the strap's timer interrupt reboots it
    into the UF2 bootloader, even if its shell no longer runs."""
    import serial
    try:
        s = serial.Serial(port, 1200, timeout=0.2, write_timeout=2)
        s.dtr = True
        time.sleep(1.0)
        s.dtr = False
        time.sleep(1.0)
        s.close()
    except (OSError, ValueError):   # it went while the port was open: good
        pass


class Rig:
    """The strap, over UF2 or J-Link, and two ANT sticks, one reader thread each."""

    def __init__(self, args):
        self.args = args
        self.images = {"ant": Path(args.ant_image).resolve(), "ble": Path(args.ble_image).resolve()}
        self.device = None
        self.console = None
        self.sticks = {}
        self.q = queue.Queue()
        self.t0 = time.monotonic()

    @staticmethod
    def now():
        return time.monotonic()

    def _script(self, image, *cmd, timeout=180):
        p = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                            str(REPO / "scripts" / cmd[0]), *cmd[1:]],
                           capture_output=True, text=True, errors="replace", timeout=timeout)
        text = p.stdout + p.stderr
        with open(str(self.args.out) + ".flash.log", "a", encoding="utf-8") as f:
            f.write(f"== {image} rc {p.returncode}\n{text}\n")
        return p.returncode, text

    def _wait(self, what, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            got = what()
            if got:
                return got
            time.sleep(0.3)
        return None

    def _flash_jlink(self, image):
        for _ in (1, 2):
            rc, text = self._script(image, "flash_sim_jlink.ps1", "-HexPath",
                                    str(self.images[image]), "-Serial", self.args.strap_jlink)
            # J-Link can exit 0 without having programmed anything.
            if rc == 0 and flash_took(text):
                return self.args.log_port
        raise RuntimeError(f"flash of {image} failed twice; read {self.args.out}.flash.log")

    def _flash_uf2(self, image):
        """The strap reboots itself into its bootloader. Never a second image on
        a strap that did not come back: that needs its button."""
        sn = self.args.strap_uf2
        port = port_of(sn)
        if port is None:
            raise RuntimeError(f"the strap (USB serial {sn}) is not there")
        con = Console(port, str(self.args.out) + ".console.log")
        time.sleep(0.5)
        con.say("\r\nhrm uf2")
        gone = self._wait(lambda: port_of(sn) != port, 5)
        con.close()
        if not gone:
            touch_1200(port)
            if not self._wait(lambda: port_of(sn) != port, 5):
                raise RuntimeError("the strap would not go into its bootloader")
        rc, _ = self._script(image, "flash_uf2.ps1", "-Uf2Path", str(self.images[image]),
                             "-VolumeLabel", self.args.uf2_volume, "-TimeoutSeconds", "40")
        if rc:
            raise RuntimeError(f"flash of {image} failed; read {self.args.out}.flash.log")
        port = self._wait(lambda: port_of(sn), 30)
        if port is None:
            raise RuntimeError(f"the strap did not come back with the {image} image")
        return port

    def flash(self, image):
        if self.console:
            self.console.close()
            self.console = None
        port = self._flash_uf2(image) if self.args.strap_uf2 else self._flash_jlink(image)
        self.console = Console(port, str(self.args.out) + ".console.log")

        def ready():
            """On the air, and Bluetooth, which starts last, said to be up."""
            said = self.console.status(1)
            return said if said and said["device"] and (
                image == "ant" or said["bluetooth"] == "advertising") else None
        said = self._wait(ready, 20) or self.console.status()
        if not said or not said["device"]:
            raise RuntimeError(f"the {image} image is not on the air: the strap says {said}")
        # The number is in the board's settings, so both images share it.
        if self.device is None:
            self.device = said["device"]
        if said["device"] != self.device:
            raise RuntimeError(f"the strap is device {said['device']} now, not {self.device}")
        if not self.sticks:
            self._open_sticks()

    def status(self):
        said = self.console.status()
        if said is None and self.args.strap_uf2:
            # Its console is its own USB port: gone, and back if it restarted.
            self.console.close()
            port = self._wait(lambda: port_of(self.args.strap_uf2), 15)
            if port is None:
                raise RuntimeError("the strap's USB port is gone: unplugged, or it crashed "
                                   "(it is then in its bootloader)")
            self.console = Console(port, str(self.args.out) + ".console.log")
            said = self.console.status()
        return said

    def _open_sticks(self):
        import ant_wire as w
        from rd_display import Radio
        for name, port, serial, dtype, freq in (
                ("hr", self.args.hr_port, self.args.hr_serial, 0x78, 57),
                ("rd", self.args.rd_port, self.args.rd_serial, ap.RD_DEVICE_TYPE, RD_FREQ)):
            try:
                r = Radio(serial, False, port=port)
            except SystemExit as exc:       # ant_probe's way to say "not found"
                raise RuntimeError(f"the {name} stick: {exc}") from None
            r.open_slave(0, self.device, dtype, 5, freq, ap.RD_PERIOD_HR_RD)
            # Level 3 is 0 dBm on these sticks (4 is a Garmin stick's weakest).
            r.cmd(w.MESG_CHANNEL_RADIO_TX_POWER_ID, bytes([0, 3]), f"{name} power")
            self.sticks[name] = r
            threading.Thread(target=self._read, args=(name, r, w), daemon=True).start()

    def alive(self, stick):
        import ant_wire as w
        r = self.sticks[stick]
        r.dev.write(r.ep_out, w.frame(w.MESG_REQUEST_ID, bytes([0, w.MESG_CAPABILITIES_ID])))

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
            elif mid == w.MESG_CAPABILITIES_ID:
                self.q.put((t, name, "alive", b""))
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
    p.add_argument("--fault", choices=("none", "starved", "close", "partial", "crash", "closes"), default="close",
                   help="what the simulated strap does wrong")
    p.add_argument("--report", metavar="JSON", nargs="+",
                   help="judge the two runs of a result as one, or show a single one, and stop")
    p.add_argument("--smoke", action="store_true",
                   help="one short block of each arm on each image; not a result")
    p.add_argument("--ant-image", help="the strap without Bluetooth (rd.conf;rd_bench.conf)")
    p.add_argument("--ble-image", help="the strap with Bluetooth (ble.conf;rd.conf;rd_bench.conf)")
    p.add_argument("--strap-uf2", metavar="USB_SERIAL",
                   help="the strap is a UF2 board; its console is its own USB port")
    p.add_argument("--uf2-volume", default="FTHR840BOOT", help="its bootloader's drive")
    p.add_argument("--strap-jlink", metavar="SERIAL", help="the strap is a DK on this J-Link")
    p.add_argument("--log-port", help="that DK's console")
    p.add_argument("--hr-serial", default="006", help="stick on the heart-rate channel")
    p.add_argument("--hr-port", help="the same, if it is a serial port")
    p.add_argument("--rd-serial", help="stick on the RD channel, if it is a USB one")
    p.add_argument("--rd-port", default="COM5", help="the same, if it is a serial port")
    p.add_argument("--seed", type=int, help="default: from the clock; saved with the run")
    p.add_argument("--out", help="the raw record, written after every block")
    args = p.parse_args(argv)
    if args.rd_serial:
        args.rd_port = None
    if not (args.report or args.dry_run):
        if not (args.ant_image and args.ble_image and args.out):
            p.error("a bench run needs --ant-image, --ble-image and --out")
        if bool(args.strap_uf2) == bool(args.strap_jlink):
            p.error("a bench run needs --strap-uf2 or --strap-jlink, one of them")
        if args.strap_jlink and not args.log_port:
            p.error("--strap-jlink needs --log-port: the strap has to say whether "
                    "Bluetooth runs")
    return args


def main(argv=None) -> int:
    args = parse(argv)
    if args.report:
        try:
            run = pool([(p, json.loads(Path(p).read_text(encoding="utf-8"))) for p in args.report])
        except ValueError as exc:       # json's own is one too
            print(f"REFUSED: {exc}", file=sys.stderr)
            return 2
        print(report(run))
        return 0 if judge(run)["verdict"] == "PASS" else 1
    seed = args.seed if args.seed is not None else int(time.time())
    run = {"tool": "ant_two_master", "version": VERSION, "seed": seed,
           "smoke": args.smoke, "dry_run": args.fault if args.dry_run else None, "blocks": []}
    if args.dry_run:
        rig = SimRig(args.fault, seed)
    else:
        run["images"] = {i: hashlib.sha256(Path(p).read_bytes()).hexdigest()
                         for i, p in (("ant", args.ant_image), ("ble", args.ble_image))}
        run["setup"] = {k: getattr(args, k) for k in (
            "strap_uf2", "strap_jlink", "hr_serial", "hr_port", "rd_serial", "rd_port")}
        rig = Rig(args)

    def save():
        if args.out:
            run["device"] = getattr(rig, "device", None)
            Path(args.out).write_text(json.dumps(run, indent=1), encoding="utf-8")

    def keep(block):
        run["blocks"].append(block)
        save()

    try:
        Bench(rig).run(smoke() if args.smoke else schedule(seed), keep)
        if args.dry_run and not args.smoke:     # both runs of a result, to show one
            Bench(rig).run(schedule(seed + 1), keep)
    except (RuntimeError, OSError, KeyboardInterrupt, subprocess.TimeoutExpired) as exc:
        # OSError: pyusb's USBError and pyserial's SerialException are both one.
        print(f"STOPPED: {exc or 'interrupted'}; what was measured is kept", file=sys.stderr)
        run["stopped"] = f"{type(exc).__name__}: {exc}"
        save()
        print(report(run))
        return 3 if isinstance(exc, OSError) else 2
    run["seconds"] = round(rig.now() - rig.t0)
    save()
    print()
    print(report(run))
    print(f"run time {run['seconds'] / 60:.0f} min, seed {seed}"
          + (" (simulated: both runs of a result)" if args.dry_run else ""))
    if not (args.dry_run or args.smoke):
        print(f"half of a result: {RUNS} runs with different seeds are judged by --report")
    return 0 if judge(run)["verdict"] == "PASS" else 1


if __name__ == "__main__":
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(line_buffering=True)
    sys.exit(main())
