#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The timing offset (CONFIG_RADIANT_FAST_SLOT_OFFSET) with real gear changers, on the
bench: off against on, with a neighbour's gear changer on the same frequency and without.

    offset_bench.py dry                      # invented boards, good and bad; no port opened
    offset_bench.py near --near-port COM5    # the neighbour alone: does it obey?
    offset_bench.py prove --images DIR       # every image a gear changer gets, once, with a
                                             # person there: can it be flashed away again?
    offset_bench.py run --images DIR --lever-port COM11 --near-port COM5 --out r.jsonl
    offset_bench.py judge r.jsonl            # the limits
    offset_bench.py simulate                 # how often good and bad codes fail

The boards: a rear gear changer (Feather), a front one that follows it (Pro Micro), a
lever (nRF54L15 DK), a neighbour's gear changer (nRF5340 DK, network core: a bare 120 Hz
master, archive/spikes/act_latency, whose own offset stays off with both codes) and a
Garmin stick as a 4 Hz display on the rear and on the front. DIR is what scripts/build_offset_bench.ps1 made.

`run` flashes the boards itself, in the order of ORDER, and goes on where the file ends:
after a stop, start it again with the same --out. Every block of 10 segments restarts the
neighbour at a random moment for each segment, since two equal beacon rates keep the place
they start with: the segment is the sample, not the press. The two blocks of a pair, one
of each code, get the same presses at the same times beside the same neighbour.

Exit code of `judge`: 0 when all limits are met, 1 when one is not, 2 when too little was
measured to say or the two gear changers never met, 3 when no limit is broken but one was
not shown to hold: the offset was not seen to help, or it doubled a shift or two. `run` ends with 0 when all blocks are
there, 2 when it stopped early.

The limits, their reasons and the bench steps:
docs/evidence/bench/2026-12-26-timing-offset-runbook.md
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import random
import re
import subprocess
import sys
import threading
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent

# ── Fixed before the first run ───────────────────────────────────────────────

VERSION = 1
RADIOS = {"d": "direct", "m": "mpsl"}
CODES = ("off", "on")
ORDER = [(r, c) for r in RADIOS for c in ("off", "on", "on", "off", "off", "on", "on", "off")]
SEGMENTS = {"near": 6, "alone": 4}      # of each block
PRESSES = {"rear": 8, "front": 6}      # of each segment
GAP_S = (1.30, 1.50)                    # from press to press
RESTART_S = 0.25                        # the neighbour starts within this time
SETTLE_S = 2.0
PAIR_S = 45 * 60                        # the two blocks of a pair start within this time
MAX_INVALID = 0.05                      # of the presses of each code, on each radio
MAX_BROKEN = 2                          # blocks that broke off
MAX_LOST_OFF = 0.05                     # the old code with no neighbour: more is the rig
SLIP_MS = 100.0                         # a press sent later than this was not at its time

P95_MS = 3.0                            # the plan's
POINTS = 0.5                            # the plan's
MORE_P = 0.01                           # worse: so much worse by chance at most this often
FEWER_P = 0.05                          # better: the same
LATE_MS = {"rear": 50.0, "front": 150.0}    # after the P95 of the old code alone
SENSE_MS = 12.0                         # a delay of this much has to break the P95 limit
MIN_MET = 5                             # segments of the old code in which the two met: with
#                                         fewer, no result could show help (1 in 2^4 by chance)
DEAF = 0.5                              # of 120 frames a second: under it the rear is covered
SLOTS_S = 32768 / 273
DISPLAY_S = 32768 / 8190
MIN_FOLLOW = 0.70                       # of the slots, heard by the front with the old code alone
MIN_DISPLAY = 0.70                      # of the frames, the same for each display

LIMITS = {
    "lost": "no more lost shifts than with the old code, by more than chance",
    "doubled": "no more doubled shifts than with the old code",
    "p95": "rear, no neighbour: P95 no more than 3 ms worse, by more than chance",
    "late": "no more late shifts, by more than chance",
    "forwarded": "forwarded shifts: no more of them lost or late, by more than chance",
    "missed": "displays: missed frames no more than 0.5 points worse, by more than chance",
    "track": "displays: no more losses of track over both, by more than chance",
    "restart": "no board restarts with the new code",
    "helps": "beside the neighbour fewer shifts are lost or late than with the old code, by "
             "more than chance (both radios together)",
    "covered": "beside the neighbour the front misses the rear's beacons for less time, by "
               "more than chance (both radios together)",
}

# What a PASS may not be quoted for: from `simulate --rounds 1000`, also in the runbook.
PASS_MISSES = (
    "It does not exclude a small harm: of simulated new codes that lose 1 % more shifts a run "
    "fails 18 %, of those 4 ms later 60 %, of those whose displays miss 1 point more frames "
    "46 %. Nor does it show that the pattern is what helps.")

BOARDS = ("rear", "front", "lever", "near")

# ── What the shells print ────────────────────────────────────────────────────

LABEL = re.compile(r"\b(off|on|near)\.([dmx])\.([0-9a-f]{8}):~\$ ")
GEAR = re.compile(r"gear (\d+) of (\d+), requested (\d+)( moving)?, mode \d+.*?shifts (\d+), "
                  r"last state")
REFUSED = re.compile(r"refused easier (\d+) harder (\d+),")
HEARD = re.compile(r"(\d+) broadcasts, (\d+) bursts begun")
# What opening a serial port says when another program has it: Windows, then Linux.
HELD = re.compile(r"PermissionError\(13, .*, None, 5\)|Errno 16\b|exclusively lock")
UPTIME = re.compile(r"Uptime: (\d+) ms")
LEVER = re.compile(r"inputs: presses (\d+) ")
ADVERTISES = re.compile(r"radios: RadiANT \w+, BLE (on|off)(, advertising)?;")
NEAR = re.compile(r"STATUS component .*?period=(\d+) .*?tx=(\d+) .*?freq=(\d+) asleep=(\d)")


def read_label(text):
    """(code, radio, commit) from the last prompt, or None."""
    found = LABEL.findall(text)
    return found[-1] if found else None


def read_gear(text):
    m, r = GEAR.search(text), REFUSED.search(text)
    if m is None or r is None:
        return None
    return {"gear": int(m[1]), "count": int(m[2]), "requested": int(m[3]),
            "moving": m[4] is not None, "shifts": int(m[5]),
            "refused": int(r[1]) + int(r[2])}


def label_fault(labels, code, radio):
    """Why these boards are not one set, or None."""
    want = {"rear": (code, radio), "front": (code, radio), "lever": (code, "x"),
            "near": ("near", "x")}
    for board, (c, r) in want.items():
        got = labels.get(board)
        if got is None:
            return f"the {board} board does not say what it runs"
        if tuple(got[:2]) != (c, r):
            return f"the {board} board runs {'.'.join(got)}, not {c}.{r}"
    if len({got[2] for got in labels.values()}) != 1:
        return "the images are of different commits: " + ", ".join(
            f"{b} {labels[b][2]}" for b in BOARDS)
    return None


# ── The plan of the run ──────────────────────────────────────────────────────

def block_plan(seed, n):
    """The segments of block n. The two blocks of a pair get the same."""
    rng = random.Random(seed * 1000 + n // 2)
    out = []
    kinds = [k for k, count in SEGMENTS.items() for _ in range(count)]
    rng.shuffle(kinds)
    for kind in kinds:
        who = [w for w, count in PRESSES.items() for _ in range(count)]
        rng.shuffle(who)
        t, presses = 0.3, []
        for w in who:
            presses.append((round(t, 4), w, rng.choice((1, -1))))
            t += rng.uniform(*GAP_S)
        out.append({"near": kind == "near", "wait": round(rng.uniform(0, RESTART_S), 4),
                    "presses": presses, "length": round(t, 4)})
    return out


def control(who, way, g):
    """The lever's control for this press, away from the end gears, where a press runs and
    nothing shifts. The front has two gears: always the other one."""
    if who == "front":
        return 2 if g["gear"] == 0 else 3
    if g["gear"] <= 2:
        way = 1
    elif g["gear"] >= g["count"] - 3:
        way = -1
    return 0 if way > 0 else 1


def executed(before, after):
    """How often a gear changer ran a press between two readings at rest. A step that found
    no further gear is one too: else a doubled front shift would not be seen."""
    return ((after["shifts"] - before["shifts"]) & 15) + (
        (after["refused"] - before["refused"]) & 255)


def begun(before, now):
    return (now["shifts"] != before["shifts"] or now["refused"] != before["refused"] or
            now["moving"] or now["requested"] not in (255, before["gear"]))


# ── The procedure, on the boards or on invented ones ─────────────────────────

class Stop(Exception):
    """The run cannot go on."""


class Gone(Stop):
    """A board that had answered, or its port, is not there any more. A crash looks like
    this. `code`: the one it ran, if that is not the block's: the next image is not at fault."""

    def __init__(self, board, why, code=None):
        super().__init__(f"the {board} board is gone: {why}")
        self.board, self.code = board, code


class Absent(Stop):
    """A board that has not answered since the script began: not attached, or no such image."""


class Held(Stop):
    """The port is there and another program has it: nothing the board did."""


class Runner:
    """rig: now(), sleep(s), prepare(code, radio) -> boards it flashed, labels(), look(who),
    heard(), uptime(board) in ms, lever_presses(), press(control), neighbour(on)
    (whether it said so), neighbour_sent(), displays() -> {who: (heard, losses of track)},
    ready(): the rear is awake and the front in its group, advertises(who)."""

    def __init__(self, rig, put, say=print):
        self.rig, self.put, self.say = rig, put, say
        self.boots, self.partial = {}, []

    def restarts(self):
        """Boards that began again since the last look: the moment of their start moved."""
        out = []
        for b in BOARDS:
            up = self.rig.uptime(b)
            if up is None:
                raise Gone(b, "no answer to `kernel uptime`")
            boot = self.rig.now() - up / 1000
            if b in self.boots and boot - self.boots[b] > 0.5:
                out.append(b)
            # The slow drift of two clocks must not add up to a restart.
            self.boots[b] = boot
        return out

    def block(self, n, seed):
        radio, code = ORDER[n]
        self.code = code
        for b in self.rig.prepare(code, radio):
            self.boots.pop(b, None)
        labels = self.rig.labels()
        fault = label_fault(labels, code, radio)
        if fault:
            raise Stop("mixed images: " + fault)
        self.put({"row": "block", "block": n, "code": code, "radio": radio, "seed": seed,
                  "version": VERSION, "at": time.time(), "commit": labels["rear"][2],
                  "labels": {b: ".".join(v) for b, v in labels.items()}})
        early = self.restarts()     # since the last block, or since they were flashed
        self.warm_up()
        self.bluetooth(radio)
        for i, seg in enumerate(block_plan(seed, n)):
            row = self.segment(seg)
            row["restart"] = early + row["restart"]
            early = []
            self.put({"row": "segment", "block": n, "seg": i, "code": code, "radio": radio, **row})
            self.partial = []
            lost = sum(p["ran"] == 0 for p in row["presses"] if not p["invalid"])
            self.say(f"  {RADIOS[radio]} {code} block {n + 1}/{len(ORDER)} segment {i + 1} "
                     f"{'near ' if seg['near'] else 'alone'} lost {lost} of {len(row['presses'])}"
                     + (f" RESTART {row['restart']}" if row["restart"] else "")
                     + (f" INVALID {row['invalid']}" if row["invalid"] else ""))
        self.bluetooth(radio)
        self.put({"row": "end", "block": n})

    def bluetooth(self, radio):
        """Beside Bluetooth, or not, as the block's name says: before and after the block."""
        for who in PRESSES:
            does = self.rig.advertises(who)
            if does != (radio == "m"):
                raise Stop(f"the {who} " + (
                    "does not say whether it advertises" if does is None else
                    "has Bluetooth, and its image should not" if does else "does not advertise"))

    def warm_up(self):
        """After a restart the first press only brings the new session, by design. These
        presses are not counted. Both gear changers have to run one, and then the displays
        have to follow both."""
        self.rig.neighbour(False)
        if not self.rig.ready():
            raise Stop("the rear is not awake, or the front is not in its group")
        todo, tries = ["rear", "front"], 0
        while todo:
            tries += 1
            if tries > 12:
                raise Stop(f"no shift at the {todo[0]} in {tries - 1} presses")
            was = self.rig.look(todo[0])
            if was is None:
                raise Gone(todo[0], "no answer to `eq gear`")
            self.rig.press(control(todo[0], 1, was))
            self.rig.sleep(1.5)
            now = self.rig.look(todo[0])
            if now and executed(was, now):
                todo.pop(0)
        end = self.rig.now() + 60
        while True:
            was = self.rig.displays()
            self.rig.sleep(3.0)
            now = self.rig.displays()
            deaf_ones = [w for w in now if now[w][0] - was[w][0] < 9]
            if not deaf_ones:
                return
            if self.rig.now() > end:
                raise Stop("the stick does not follow the " + " and the ".join(deaf_ones))

    def segment(self, seg):
        rig = self.rig
        took = rig.neighbour(False)
        rig.sleep(seg["wait"])
        if seg["near"]:
            took = rig.neighbour(True) and took
        rig.sleep(SETTLE_S)
        restart, why = self.restarts(), None
        lever, sent, shown = rig.lever_presses(), rig.neighbour_sent(), rig.displays()
        state = {w: rig.look(w) for w in PRESSES}
        heard, at = rig.heard(), rig.now()
        t0 = began = rig.now()
        rows, covered = self.partial, []
        for i, (t, who, way) in enumerate(seg["presses"]):
            last = i + 1 == len(seg["presses"])
            end = t0 + (seg["length"] if last else seg["presses"][i + 1][0]) - 0.08
            rig.sleep(t0 + t - rig.now())
            row = {"who": who, "ran": None, "other": None, "ms": None, "invalid": None}
            if None in state.values():
                row["invalid"] = "the gear could not be read"
                rows.append(row)
            else:
                pressed = rig.now()
                row["slip"] = round(1000 * (pressed - t0 - t), 1)
                rig.press(control(who, way, state[who]))
                while rig.now() < end and row["ms"] is None:
                    g = rig.look(who)
                    if g is not None and begun(state[who], g):
                        row["ms"] = round(1000 * (rig.now() - pressed), 1)
                rows.append(row)
            rig.sleep(end - rig.now())
            new = {w: rig.look(w) for w in PRESSES}
            if row["invalid"] is None:
                other = "front" if who == "rear" else "rear"
                if None in new.values():
                    row["invalid"] = "the gear could not be read"
                else:
                    row["ran"] = executed(state[who], new[who])
                    row["other"] = executed(state[other], new[other])
                    if row["slip"] > SLIP_MS:
                        row["invalid"] = "it was not sent at its time"
            state = new
            now_heard, now_at = rig.heard(), rig.now()
            if heard is not None and now_heard is not None:
                covered.append([now_heard - heard, round((now_at - at) * SLOTS_S)])
            heard, at = now_heard, now_at
        secs = rig.now() - began
        lever2, sent2, shown2 = rig.lever_presses(), rig.neighbour_sent(), rig.displays()
        restart += self.restarts()
        want = sum(r["invalid"] != "the gear could not be read" or r.get("slip") is not None
                   for r in rows)
        if restart:
            why = "a board restarted"
        elif lever is None or lever2 is None or lever2 - lever != want:
            why = f"the lever counted {lever2 and lever and lever2 - lever} of {want} presses"
        elif not took:
            why = "the neighbour did not take its command"
        elif sent is None or sent2 is None:
            why = "no answer from the neighbour"
        elif seg["near"] and sent2 - sent < 0.9 * secs * SLOTS_S:
            why = "the neighbour did not send at 120 Hz"
        elif not seg["near"] and sent2 != sent:
            why = "the neighbour was not silent"
        return {"near": seg["near"], "presses": rows, "covered": covered, "restart": restart,
                "displays": {w: [shown2[w][0] - shown[w][0], round(secs * DISPLAY_S),
                                 shown2[w][1] - shown[w][1]] for w in shown},
                "invalid": why, "seconds": round(secs, 1)}


def split(rows):
    """(the complete blocks by number, notes, numbers that are there twice). A block row
    begins one, its `end` row completes it."""
    done, notes, twice, now = {}, [], [], None

    def broke():
        if now is not None:
            notes.append(f"left out: block {now['n'] + 1} ({now['code']}), which broke off "
                         f"after {len(now['segments'])} segments" + (f": {why}" if why else ""))
    why = None
    for r in rows:
        if r["row"] == "stopped":
            why = r["why"]
        if r["row"] == "block":
            broke()
            now = {"n": r["block"], "code": r["code"], "radio": r["radio"], "head": r,
                   "segments": []}
            why = None
        elif now is not None and r["row"] == "segment" and r["block"] == now["n"]:
            now["segments"].append(r)
        elif now is not None and r["row"] == "end" and r["block"] == now["n"]:
            if now["n"] in done:
                twice.append(now["n"] + 1)
            done[now["n"]] = now
            now = None
    broke()
    return done, notes, twice


def next_block(rows):
    """The number of the block to run now. ValueError when the file is no start for one."""
    done, notes, twice = split(rows)
    if twice or sorted(done) != list(range(len(done))):
        raise ValueError("its blocks are not in order")
    if len(notes) > MAX_BROKEN:
        raise ValueError(f"{len(notes)} blocks broke off: find the cause, begin a new file")
    return len(done)


# ── The judgement ────────────────────────────────────────────────────────────

def percentile(values, p):
    v = sorted(values)
    return v[max(0, -(-len(v) * p // 100) - 1)] if v else None


def chance(diffs):
    """How often the sum of these is as large as it is, or larger, when each may as well have
    the other sign: that is so if the two codes are equal. `diffs`: whole numbers, one of
    each pair of segments, new less old."""
    diffs = [d for d in diffs if d]
    ways = {0: 1.0}
    for d in diffs:
        nxt = {}
        for s, w in ways.items():
            nxt[s + d] = nxt.get(s + d, 0.0) + w / 2
            nxt[s - d] = nxt.get(s - d, 0.0) + w / 2
        ways = nxt
    total = sum(diffs)
    return min(1.0, sum(w for s, w in ways.items() if s >= total))


def pairs_of(done, radio):
    """The matched segments of one radio, (old, new), and how many pairs had an invalid one."""
    out, dropped = [], 0
    first = [r for r, _ in ORDER].index(radio)
    for n in range(first, first + len(ORDER) // len(RADIOS), 2):
        two = {done[k]["code"]: done[k]["segments"] for k in (n, n + 1)}
        for old, new in zip(two["off"], two["on"]):
            if old["invalid"] or new["invalid"]:
                dropped += 1
                continue
            # A press that is invalid in one is left out in both.
            use = [i for i, (a, b) in enumerate(zip(old["presses"], new["presses"]))
                   if not a["invalid"] and not b["invalid"]]
            out.append(tuple({**s, "presses": [dict(s["presses"][i]) for i in use]}
                             for s in (old, new)))
    # Late, and how much slower than 95 % of the old code's with no neighbour: from the
    # same radio, so that the two radios can be taken together afterwards.
    level = {w: percentile(times(out, 0, w, False), 95) or 0.0 for w in PRESSES}
    for pair in out:
        for s in pair:
            for p in s["presses"]:
                p["over"] = None if p["ms"] is None else p["ms"] - level[p["who"]]
                # one that was only seen in the last reading is late too
                p["late"] = p["ran"] > 0 and (p["ms"] is None or p["over"] > LATE_MS[p["who"]])
    return out, dropped


def lost(p):
    return p["ran"] == 0


def doubled(p):
    return p["ran"] > 1 or p["other"] > 0


def times(pairs, side, who, near):
    return [p["ms"] for pair in pairs for p in pair[side]["presses"]
            if pair[side]["near"] == near and p["who"] == who and p["ran"] and
            p["ms"] is not None]


def late(p):
    return p["late"]


def bad(p):
    return lost(p) or late(p)


def count(seg, what, who=None):
    return sum(bool(what(p)) for p in seg["presses"] if who in (None, p["who"]))


def deaf(seg):
    return sum(got < DEAF * want for got, want in seg["covered"])


def met(pairs):
    """In how many segments the old code collided: of the stretches between two presses, at
    least two in which the front heard under half of the rear's beacons."""
    return sum(old["near"] and deaf(old) > 1 for old, _ in pairs)


def display(seg, i):
    """i = 1: frames missed, 2: losses of track; over both displays."""
    if i == 1:
        return sum(max(0, want - got) for got, want, _ in seg["displays"].values())
    return sum(d[2] for d in seg["displays"].values())


def diffs(pairs, value):
    return [value(new) - value(old) for old, new in pairs]


def p95_fails(old, new, extra=0.0):
    """old, new: the rear's times by segment. Worse by over P95_MS, and so many more presses
    above the old code's P95 are rare by chance."""
    level = percentile([x for s in old for x in s], 95)
    d = percentile([x + extra for s in new for x in s], 95) - level
    if d <= P95_MS:
        return False, d
    return chance([sum(x + extra > level for x in b) - sum(x > level for x in a)
                   for a, b in zip(old, new)]) <= MORE_P, d


def rear_times(pairs):
    """[old by segment, new by segment], over the old code's P95, without a neighbour."""
    return [[[p["over"] for p in pair[side]["presses"] if p["who"] == "rear" and p["ran"] and
              p["ms"] is not None] for pair in pairs if not pair[side]["near"]]
            for side in (0, 1)]


def smallest_delay(pairs):
    """The smallest further delay of the new code that would break the P95 limit, in ms."""
    old, new = rear_times(pairs)
    if not p95_fails(old, new, SENSE_MS + 8)[0]:
        return None
    for ms in range(int(SENSE_MS) + 9):
        if p95_fails(old, new, ms)[0]:
            return ms
    return None


def not_measured(rows, done, notes, twice):
    """What is missing before anything can be said."""
    out = [f"block {n} is there twice" for n in twice]
    heads = [r for r in rows if r["row"] == "block"]
    if any(r.get("version") != VERSION for r in heads):
        out.append("the file is of another version of this script")
    if len({r.get("commit") for r in heads}) > 1:
        out.append("mixed images: " + ", ".join(sorted({str(r.get("commit")) for r in heads})))
    for r in heads:
        labels = {b: tuple(v.split(".")) for b, v in r.get("labels", {}).items()}
        fault = label_fault(labels, r["code"], r["radio"])
        if fault:
            out.append(f"mixed images in block {r['block'] + 1}: {fault}")
        if not 0 <= r["block"] < len(ORDER) or ORDER[r["block"]] != (r["radio"], r["code"]):
            out.append(f"block {r['block'] + 1} is not in the fixed order")
    if len({r.get("seed") for r in heads}) > 1:
        out.append("the blocks are of different seeds: not the same presses")
    if len(notes) > MAX_BROKEN:
        out.append(f"{len(notes)} blocks broke off, {MAX_BROKEN} allowed")
    if [n for n in range(len(ORDER)) if n not in done]:
        out.append(f"{len(done)} of {len(ORDER)} blocks")
        return out
    starts = [done[n]["head"]["at"] for n in range(len(ORDER))]
    if starts != sorted(starts):
        out.append("the blocks are not in the order of their time")
    for n in range(0, len(ORDER), 2):
        if starts[n + 1] - starts[n] > PAIR_S:
            out.append(f"blocks {n + 1} and {n + 2} started over {PAIR_S // 60} minutes apart")
    for n, b in done.items():
        want = [(s["near"], [p[1] for p in s["presses"]])
                for s in block_plan(b["head"]["seed"], n)]
        if [(s["near"], [p["who"] for p in s["presses"]]) for s in b["segments"]] != want:
            out.append(f"block {n + 1} does not hold the presses of its plan")
    if out:
        return out
    both = []
    for radio, name in RADIOS.items():
        for code in CODES:
            segs = [s for b in done.values() if (b["radio"], b["code"]) == (radio, code)
                    for s in b["segments"]]
            total = sum(len(s["presses"]) for s in segs)
            bad = sum(len(s["presses"]) if s["invalid"] else
                      sum(p["invalid"] is not None for p in s["presses"]) for s in segs)
            if bad > MAX_INVALID * total:
                out.append(f"{name} {code}: {bad} of {total} presses are invalid")
        if out:
            continue
        pairs, _ = pairs_of(done, radio)
        alone = [old for old, _ in pairs if not old["near"]]
        presses = sum(len(s["presses"]) for s in alone)
        n = sum(count(s, lost) for s in alone)
        if n > MAX_LOST_OFF * presses:
            out.append(f"{name}: the old code lost {n} of {presses} with no neighbour: the rig "
                       "or the room is at fault")
        got = [sum(c[i] for s in alone for c in s["covered"]) for i in (0, 1)]
        if got[0] < MIN_FOLLOW * got[1] or not got[1]:
            out.append(f"{name}: with the old code and no neighbour the front heard {got[0]} of "
                       f"{got[1]} beacons of the rear: it does not follow every slot")
        for w in PRESSES:
            got = [sum(s["displays"][w][i] for s in alone) for i in (0, 1)]
            if got[0] < MIN_DISPLAY * got[1]:
                out.append(f"{name}: the display on the {w} heard {got[0]} of {got[1]} frames "
                           "with the old code and no neighbour")
        both += pairs
    ms = smallest_delay(both) if both and all(any(s) for s in rear_times(both)) else None
    if not out and (ms is None or ms > SENSE_MS):
        out.append(f"the times scatter too much: a further delay of {SENSE_MS:.0f} ms would "
                   "not break the P95 limit")
    return out


def judge(rows):
    """(exit code, lines)"""
    done, notes, twice = split(rows)
    lines = list(notes)
    # Every row of the file counts here, also those of a block that broke off.
    for i, r in enumerate(rows):
        if r["row"] == "stopped" and (i == 0 or rows[i - 1]["row"] in ("end", "stopped")):
            lines.append(f"look: it stopped before block {r['block'] + 1} began: {r['why']}")
    crashed = [(r["code"], b) for r in rows if r["row"] in ("segment", "stopped")
               for b in r["restart"]]
    lines += [f"look: the console of the {r['silent']} went away with the {r['code']} code. Its "
              "probe can do that alone, so it is not counted as a restart"
              for r in rows if r["row"] == "stopped" and r.get("silent")]
    for code in CODES:
        mine = [b for c, b in crashed if c == code]
        if mine:
            lines.append(f"restarted or gone with the {code} code: " +
                         ", ".join(f"{b} {mine.count(b)}" for b in BOARDS if b in mine))
    new_crashed = any(c == "on" for c, _ in crashed)
    why = {}
    for b in done.values():
        for s in b["segments"]:
            for reason, n in ([(s["invalid"], len(s["presses"]))] if s["invalid"] else
                              [(p["invalid"], 1) for p in s["presses"] if p["invalid"]]):
                key = (RADIOS[b["radio"]], b["code"], reason)
                why[key] = why.get(key, 0) + n
    lines += [f"invalid: {r} {c}: {n} presses, {reason}" for (r, c, reason), n in
              sorted(why.items())]
    missing = not_measured(rows, done, notes, twice)
    if missing:
        lines += ["NOT MEASURED: " + m for m in missing]
        if new_crashed:
            return 1, lines + ["FAIL: " + LIMITS["restart"]]
        return 2, lines

    results, groups = [], []

    def limit(name, ok, note, where=""):
        word = ok if isinstance(ok, str) else "PASS" if ok else "FAIL"
        results.append(word)
        lines.append(f"{word}: {where}{LIMITS[name]} [{note}]")

    def compare(ps, value):
        return sum(value(o) for o, _ in ps), sum(value(n) for _, n in ps), chance(
            diffs(ps, value))

    for radio, name in RADIOS.items():
        pairs, dropped = pairs_of(done, radio)
        if dropped:
            lines.append(f"{name}: {dropped} of {dropped + len(pairs)} pairs of segments left "
                         "out, one of the two is invalid")
        for near in (False, True):
            for side, code in enumerate(CODES):
                segs = [p[side] for p in pairs if p[side]["near"] == near]
                for w in PRESSES:
                    ms = times(pairs, side, w, near)
                    lines.append(
                        f"{name} {'near ' if near else 'alone'} {code:3} {w:5}: presses "
                        f"{sum(p['who'] == w for s in segs for p in s['presses'])}, lost "
                        f"{sum(count(s, lost, w) for s in segs)}, doubled "
                        f"{sum(count(s, doubled, w) for s in segs)}, late "
                        f"{sum(count(s, late, w) for s in segs)}, "
                        f"P50 {percentile(ms, 50)}, P95 {percentile(ms, 95)}, max "
                        f"{max(ms, default=None)} ms")
                got = [sum(c[i] for s in segs for c in s["covered"]) for i in (0, 1)]
                n = sum(len(s["covered"]) for s in segs)
                lines.append(
                    f"{name} {'near ' if near else 'alone'} {code:3}: the front heard "
                    f"{got[0]} of {got[1]} beacons, under half in {sum(map(deaf, segs))} of {n} "
                    "stretches; displays missed " + ", ".join(
                        f"{w} {sum(max(0, s['displays'][w][1] - s['displays'][w][0]) for s in segs)}"
                        f" of {sum(s['displays'][w][1] for s in segs)} (track lost "
                        f"{sum(s['displays'][w][2] for s in segs)})" for w in PRESSES))
        groups.append((name, pairs))
    groups.append(("both radios", groups[0][1] + groups[1][1]))
    for name, pairs in groups:
        where = name + ": "
        alone = [p for p in pairs if not p[0]["near"]]

        def no_more(what, value):
            """Over all segments, and over those without a neighbour: beside it the old code
            loses shifts of its own, and they would hide what the new one loses."""
            (a, b, p), (c, d, q) = compare(pairs, value), compare(alone, value)
            limit(what, (b <= a or p > MORE_P) and (d <= c or q > MORE_P),
                  f"all: old {a}, new {b}, by chance {p:.3f}; no neighbour: old {c}, new {d}, "
                  f"by chance {q:.3f}", where)
        no_more("lost", lambda s: count(s, lost))
        a, b, p = compare(pairs, lambda s: count(s, doubled))
        limit("doubled", "PASS" if b <= a else "FAIL" if p <= FEWER_P else "NOT SHOWN",
              f"old {a}, new {b}, by chance {p:.3f}", where)
        fails, d = p95_fails(*rear_times(pairs))
        more = smallest_delay(pairs)
        limit("p95", not fails, f"{d:+.1f} ms; " + (
            "it could not have failed" if more is None else f"{more} ms more would fail"), where)
        no_more("late", lambda s: count(s, late))
        no_more("forwarded", lambda s: count(s, bad, "front"))
        def where_from(i):
            """The neighbour covers a display's frames with either code: say where it was."""
            a, b, _ = compare(alone, lambda s: display(s, i))
            return f"; no neighbour: old {a}, new {b}"
        a, b, p = compare(pairs, lambda s: display(s, 1))
        frames = [sum(d[1] for pair in pairs for d in pair[side]["displays"].values())
                  for side in (0, 1)]
        points = 100 * (b / frames[1] - a / frames[0])
        limit("missed", points <= POINTS or p > MORE_P, f"{points:+.2f} points, by chance {p:.3f}"
              + where_from(1), where)
        a, b, p = compare(pairs, lambda s: display(s, 2))
        limit("track", b <= a or p > MORE_P, f"old {a}, new {b}, by chance {p:.3f}"
              + where_from(2), where)
    limit("restart", not new_crashed, "from every row of the file")

    near = [p for p in groups[-1][1] if p[0]["near"]]

    def better(name, value):
        a, b, more = compare(near, value)
        fewer = chance([-d for d in diffs(near, value)])
        limit(name, "PASS" if b < a and fewer <= FEWER_P else
              "FAIL" if b > a and more <= MORE_P else "NOT SHOWN",
              f"old {a}, new {b}, by chance {min(fewer, more):.3f}")
    better("helps", lambda s: count(s, bad))
    better("covered", deaf)
    code = 1 if "FAIL" in results else 3 if "NOT SHOWN" in results else 0
    n = met(near)
    lines.append(f"the old code met the neighbour in {n} of {len(near)} segments beside it")
    if code != 1 and n < MIN_MET:       # a FAIL stays one: the new code did harm without it
        code = 2
        lines.append(f"NOT MEASURED: the two gear changers hardly ever met: {MIN_MET} segments "
                     "are the least that could show help")
    lines.append("RESULT: " + {
        0: "PASS. " + PASS_MISSES, 1: "FAIL", 2: "NOT MEASURED",
        3: "NOT SHOWN: no limit is broken, but not all of them were seen to hold"}[code])
    return code, lines


# ── The boards ───────────────────────────────────────────────────────────────

ANSI = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
USB = {"rear": ("755972D7183A6183", "FTHR840BOOT"), "front": ("EE6986854FD72803", "NICENANO")}
NEAR_DEVICE = 30003


class Shell:
    """A Zephyr shell on a serial port; everything it says also goes to a log."""

    def __init__(self, port, log):
        import serial  # only a real run needs it

        self.s = serial.Serial(port, 115200, timeout=0.002, write_timeout=2)
        self.s.dtr = True
        self.log = log
        self.label = None

    def write(self, line):
        self.s.write(line.encode() + b"\r\n")
        self.s.flush()

    def ask(self, line, limit=1.0, read=None):
        """The answer, up to the prompt after it. A log line draws the prompt again, also in
        the middle of an answer: with `read` the text goes on until that finds what it wants."""
        self.log.write(self.s.read(self.s.in_waiting or 1))
        self.write(line)
        got, end, text = b"", time.perf_counter() + limit, ""
        while time.perf_counter() < end:
            new = self.s.read(max(1, self.s.in_waiting))
            if new:
                got += new
                text = ANSI.sub("", got.decode("utf-8", "replace"))
                body = text.split("\n", 1)
                if len(body) > 1 and LABEL.search(body[1]) and (
                        read is None or read(body[1]) is not None):
                    break
        self.log.write(got)
        self.label = read_label(text) or self.label
        return text

    def close(self):
        try:
            self.s.close()
        except Exception:
            pass


class Displays:
    """The stick: a 4 Hz slave on each gear changer. It only listens."""

    def __init__(self, serial, devices):
        import ant_wire as w
        from rd_display import Radio

        try:
            self.r = Radio(serial, False)
        except SystemExit as exc:           # ant_probe's way to say "not found"
            raise Stop(f"the stick: {exc}") from None
        self.w, self.lock = w, threading.Lock()
        self.who = list(devices)
        self.n = {k: [0, 0] for k in self.who}
        self.dead, self.alive = None, 0
        for ch, k in enumerate(self.who):
            self.r.open_slave(ch, devices[k], 0x67, 5, 57, 8190)
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        w = self.w
        while True:
            try:
                f = self.r.reader.next_frame(time.monotonic() + 2.0)
            except Exception as exc:
                self.dead = str(exc)
                return
            if f is None:
                continue
            mid, b = f
            with self.lock:
                if mid == w.MESG_CAPABILITIES_ID:
                    self.alive += 1
                elif not b or (b[0] & 0x1F) >= len(self.who):
                    continue
                elif mid in (w.MESG_BROADCAST_DATA_ID, w.MESG_ACKNOWLEDGED_DATA_ID):
                    self.n[self.who[b[0] & 0x1F]][0] += 1
                elif mid == w.MESG_RESPONSE_EVENT_ID and len(b) >= 3 and b[1] == 1 and b[2] == 8:
                    self.n[self.who[b[0]]][1] += 1      # EVENT_RX_FAIL_GO_TO_SEARCH

    def take(self):
        """The counts, once the stick itself has answered: silence is then the boards'."""
        was, end = self.alive, time.monotonic() + 2.0
        self.r.dev.write(self.r.ep_out, self.w.frame(
            self.w.MESG_REQUEST_ID, bytes([0, self.w.MESG_CAPABILITIES_ID])))
        while self.alive == was:
            if self.dead or time.monotonic() > end:
                raise Stop(f"the stick does not answer ({self.dead})")
            time.sleep(0.002)
        with self.lock:
            return {k: tuple(v) for k, v in self.n.items()}


class Neighbour:
    """The neighbour's gear changer, over self.ask("near", line, limit, read). Its own offset
    stays off with both codes, as on a bicycle with old firmware: one that moves its beacons
    is enough to end the collisions (2026-12-18, arm 3), and would hide that ours does not."""

    def near_took(self, line, answer):
        answer = re.compile(answer)
        return bool(answer.search(self.ask("near", line, 3.0, answer.search)))

    def near_offset(self, on):
        """The spike takes this only while its channel is open."""
        word = "on" if on else "off"
        return self.near_took(f"act offset {word}", rf"offset {word} \(rc 0\)")

    def near_setup(self):
        for line in ("act stop", "act standby 0", "act link ri", f"act devnum {NEAR_DEVICE}",
                     "act period 273", "act freq 57"):
            self.ask("near", line, 3.0)
        if not (self.near_took("act master on", r"master on rc 0") and self.near_offset(False)
                and self.neighbour(False)):
            raise Stop("the neighbour does not do as it is told")

    def neighbour(self, on):
        if not on:
            return self.near_took("act master off", r"master off rc 0")
        return (self.near_took("act master on", r"master on rc 0") and
                self.near_took("act offset", r"offset off \(rc 0\)"))      # only asked

    def neighbour_sent(self):
        def read(text):
            m = NEAR.search(text)
            return int(m[2]) if m and (m[1], m[3], m[4]) == ("273", "57", "0") else None
        return self.reading("near", "act status", read)

    def reading(self, board, line, read):
        for _ in range(3):
            got = read(self.ask(board, line, read=read))
            if got is not None:
                return got
        return None


class Rig(Neighbour):
    now = staticmethod(time.perf_counter)
    boards = BOARDS

    def __init__(self, args):
        self.args = args
        self.shell, self.stick = {}, None
        self.ran = {}       # board -> the code it last said it runs: it was there
        self.log = open(args.out + ".console.log", "ab")
        self.images = Path(args.images).resolve()
        sums = {}
        for line in (self.images / "SHA256SUMS").read_text().splitlines():
            digest, name = line.split()
            sums[name] = digest
        self.files = {("lever", c, None): f"lever_{c}.hex" for c in CODES}
        self.files.update({(b, c, r): f"{b}_{RADIOS[r]}_{c}.uf2"
                           for b in USB for c in CODES for r in RADIOS})
        for name in self.files.values():
            data = (self.images / name).read_bytes()
            if hashlib.sha256(data).hexdigest() != sums.get(name):
                raise Stop(f"{name} is not the file in SHA256SUMS")
        self.sha, self.sums = self.images.name, sums

    def sleep(self, s):
        if s > 0:
            time.sleep(s)

    # -- ports --

    def port(self, board):
        from ant_two_master import port_of

        if board in USB:
            return port_of(USB[board][0])
        return self.args.lever_port if board == "lever" else self.args.near_port

    def open(self, board, wait=20.0):
        """Its shell, once it answers with a prompt."""
        if self.shell.get(board):
            return self.shell[board]
        end, why = time.monotonic() + wait, "no port"
        while time.monotonic() < end:
            port = self.port(board)
            if not port:
                why = "no port"
            if port:
                try:
                    s = Shell(port, self.log)
                    s.ask("")
                    s.ask("kernel uptime")
                    if s.label:
                        self.shell[board] = s
                        self.ran[board] = s.label[0]
                        return s
                    s.close()
                    why = f"{port} answers with no name of an image"
                except OSError as exc:
                    why = str(exc)
            time.sleep(0.5)
        if HELD.search(why):
            raise Held(f"the port of the {board} is held by another program: {why}")
        if board not in self.ran:
            raise Absent(f"the {board} board does not answer: {why}")
        raise Gone(board, why, self.ran[board])

    def ask(self, board, line, limit=1.0, read=None):
        try:
            return self.open(board).ask(line, limit, read)
        except OSError as exc:      # pyserial's own is one: the port went away
            self.shell.pop(board).close()
            self.log.write(f"\n[{board}: {exc}]\n".encode())
            return ""

    # -- flashing --

    def script(self, name, *args):
        p = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                            str(REPO / "scripts" / name), *args], capture_output=True, text=True,
                           errors="replace", timeout=240)
        with open(self.args.out + ".flash.log", "a", encoding="utf-8") as f:
            f.write(f"== {name} {args} rc {p.returncode}\n{p.stdout}{p.stderr}\n")
        return p.returncode, p.stdout + p.stderr

    def flash(self, board, file):
        from ant_two_master import flash_took

        if board in USB and not self.shell.get(board):
            try:                        # else it is in its bootloader already
                self.open(board, 5)
            except (Gone, Absent):
                pass
        if self.shell.get(board):
            shell = self.shell.pop(board)
            if board in USB:
                try:
                    shell.write("eq uf2")
                except OSError:         # it went while the port was open: good
                    pass
                time.sleep(0.5)
            shell.close()
        if board in USB:
            rc, _ = self.script("flash_uf2.ps1", "-Uf2Path", str(self.images / file),
                                "-VolumeLabel", USB[board][1], "-TimeoutSeconds", "40")
            if rc:
                raise Stop(f"the {board} was not flashed; read {self.args.out}.flash.log")
            time.sleep(2)
            return
        for _ in (1, 2):
            rc, text = self.script("flash_sim_jlink.ps1", "-HexPath", str(self.images / file),
                                   "-Serial", self.args.lever_jlink)
            if rc == 0 and flash_took(text):    # J-Link can exit 0 and have done nothing
                return
        raise Stop(f"the lever was not flashed; read {self.args.out}.flash.log")

    def proven(self):
        """The images that were left by their own `eq uf2`, by checksum."""
        path = self.images / "proven.json"
        return json.loads(path.read_text()) if path.exists() else []

    def prove(self, board):
        """Each image of a gear changer, then the first again. An image counts once its own
        `eq uf2` brought the drive back. The first flash is of another image's making."""
        files = [self.files[(board, c, r)] for r in RADIOS for c in CODES]
        for before, file in zip([None, *files], [*files, files[0]]):
            self.flash(board, file)     # a Stop here leaves the board without its way back
            if before:
                (self.images / "proven.json").write_text(json.dumps(
                    sorted({*self.proven(), self.sums[before]})))
            label = self.open(board, 40).label
            if label[2] != self.sha or file != self.files.get((board, *label[:2])):
                raise Stop(f"the {board} runs {label} after the flash of {file}")
            print(f"{board}: {file} runs" + (f", {before} let itself be flashed away" if before
                                             else ""), flush=True)

    def prepare(self, code, radio):
        """Boards that do not run this image get it, and have to say so afterwards."""
        flashed = []
        for board, r in (("rear", radio), ("front", radio), ("lever", "x")):
            want = (code, r, self.sha)
            try:
                runs = self.open(board, 20 if board in USB else 5).label
            except (Gone, Absent):
                if board in USB:    # it has to be asked for its bootloader
                    raise
                runs = None         # J-Link does not need the board's help
            if runs != want:
                file = self.files[(board, code, None if r == "x" else r)]
                if board in USB and self.sums[file] not in self.proven():
                    raise Stop(f"{file} was never flashed away again: run `prove` first, with "
                               "somebody at the board")
                self.flash(board, file)
                self.ran[board] = code
                flashed.append(board)
                if self.open(board, 40).label != want:
                    raise Stop(f"the {board} runs {self.shell[board].label} after the flash")
        self.near_setup()
        if self.stick is None:
            number = re.compile(r"device type 0x67 #(\d+)")
            devices = {}
            for w in PRESSES:
                m = number.search(self.ask(w, "eq status"))
                if m is None:
                    raise Stop(f"the {w} does not say its device number")
                devices[w] = int(m[1])
            self.stick = Displays(self.args.stick, devices)
        return flashed

    # -- what the runner asks --

    def labels(self):
        out = {}
        for b in self.boards:
            self.ask(b, "kernel uptime")
            out[b] = self.shell[b].label if self.shell.get(b) else None
        return out

    def uptime(self, board):
        def read(text):
            m = UPTIME.search(text)
            return m and int(m[1])
        return self.reading(board, "kernel uptime", read)

    def look(self, who):
        return self.reading(who, "eq gear", read_gear)

    def heard(self):
        def read(text):
            m = HEARD.search(text)
            return m and int(m[1]) + int(m[2])
        return self.reading("front", "eq gear heard", read)

    def lever_presses(self):
        def read(text):
            m = LEVER.search(text)
            return m and int(m[1])
        return self.reading("lever", "rm status", read)

    def press(self, c):
        try:
            self.open("lever").write(f"rm press {c} 80")
        except OSError:
            self.shell.pop("lever").close()

    def displays(self):
        return self.stick.take()

    def advertises(self, who):
        def read(text):
            m = ADVERTISES.search(text)
            return m and (m[2] is not None if m[1] == "on" else False)
        return self.reading(who, "eq status", read)

    def ready(self, wait=60.0):
        self.ask("rear", "eq gear wake")
        end = time.monotonic() + wait
        while time.monotonic() < end:
            if (re.search(r"member #\d+ slot \d+: ready", self.ask("rear", "eq gear")) and
                    re.search(r"every 1\r?\n", self.ask("rear", "eq status"))):
                return True
            time.sleep(1.0)
        return False


# ── Invented boards, for the dry run and the tests ───────────────────────────

class FakeSpike:
    """The neighbour's shell, archive/spikes/act_latency/src/component.c, as the real board
    answered on 2026-12-26: `act offset on|off` gets rc 21 (wrong state) while the channel is
    closed, and the setting is kept all the same. It sends as soon as it has started."""

    def __init__(self):
        self.open, self.offset, self.tx, self.stuck = True, False, 0.0, False

    def says(self, line):
        what, how = (*line.split()[1:], "")[:2]
        if self.stuck:
            return ""
        if what == "master":
            self.open = how == "on"
            return f"master {how} rc 0"
        if what == "offset":
            if how:
                self.offset = how == "on"
            return (f"offset {'on' if self.offset else 'off'} "
                    f"(rc {0 if self.open or not how else 21})")
        if what in ("devnum", "period", "freq"):
            self.open = True
            return f"{what} {how} reopen rc 0"
        if what == "status":
            return ("STATUS component r1=0 period=273 link=ri remaining=0 outstanding=0 "
                    f"tx={int(self.tx)} rx=0 closed=1 exec=0 line=0 devnum=30003 freq=57 asleep=0")
        return ""


class FakeRig(Neighbour):
    """Boards that behave as told, on a clock of their own. `faults` by code: `lose`, `twice`,
    `late` are chances for a press; `slow` ms more for each; `hit`: in how many segments the
    neighbour starts in step with the rear: the two collide if both send evenly, or both do
    not, and then `hit_lose` of the presses are lost; `dud`: the offset does nothing;
    `silent`: no advertising; `restart`: the
    chance of a restart of `board` at a press; `mute`: the lever does not press. It tests
    this script and says nothing about a gear changer."""

    def __init__(self, seed=1, off=None, on=None, commit="0123abcd", labels=None):
        self.rng = random.Random(seed)
        self.t = 1000.0
        self.does = {c: {"hit": 0.4, "hit_lose": 0.3, **(d or {})}
                     for c, d in (("off", off), ("on", on))}
        self.spike = FakeSpike()
        self.commit, self.wrong = commit, labels or {}
        self.runs = {b: None for b in BOARDS}
        self.runs["near"] = ("near", "x")
        self.born = {b: self.t - 5 for b in BOARDS}
        self.gears = {"rear": [4, 12, 0, 0], "front": [0, 2, 0, 0]}     # gear, of, shifts, refused
        self.due, self.pressed, self.flashes = [], 0, 0
        self.beacons = 0.0
        self.shown = {w: [0.0, 0] for w in PRESSES}
        self.hit = False

    def now(self):
        return self.t

    def sleep(self, s):
        self.pass_time(max(0.0, s))

    def pass_time(self, s):
        self.t += s
        self.beacons += s * SLOTS_S * (0.2 if self.hit else 0.95)
        self.spike.tx += s * SLOTS_S * self.spike.open
        for w in self.shown:
            self.shown[w][0] += s * DISPLAY_S * 0.99
        for item in [d for d in self.due if d[0] <= self.t]:
            self.due.remove(item)
            g = self.gears[item[1]]
            if 0 <= g[0] + item[2] < g[1]:
                g[0] += item[2]
                g[2] = (g[2] + 1) & 15
            else:
                g[3] = (g[3] + 1) & 255

    def prepare(self, code, radio):
        flashed = []
        for b, label in (("rear", (code, radio)), ("front", (code, radio)), ("lever", (code, "x"))):
            if self.runs[b] != label:
                self.runs[b] = label
                self.pass_time(25.0)
                self.flashes += 1
                self.born[b] = self.t
                flashed.append(b)
        self.code, self.radio = code, radio
        self.spike.stuck = False
        self.near_setup()
        self.spike.stuck = bool(self.does[code].get("stuck"))
        return flashed

    def labels(self):
        return {b: self.wrong.get(b, (*self.runs[b], self.commit)) for b in BOARDS}

    def uptime(self, board):
        self.pass_time(0.004)
        return None if self.does[self.code].get("gone") == board else 1000 * (
            self.t - self.born[board])

    def look(self, who):
        self.pass_time(0.008)
        if self.rng.random() < self.does[self.code].get("dumb", 0):
            return None
        g = self.gears[who]
        return {"gear": g[0], "count": g[1], "requested": 255, "moving": False, "shifts": g[2],
                "refused": g[3]}

    def heard(self):
        self.pass_time(0.004)
        return int(self.beacons)

    def lever_presses(self):
        return self.pressed

    def ask(self, board, line, limit=1.0, read=None):
        assert board == "near"
        self.pass_time(0.02)
        said = self.spike.says(line)
        if line.startswith("act master"):
            d = self.does[self.code]
            ours = self.code == "on" and not d.get("dud")
            self.hit = (self.spike.open and self.rng.random() < d["hit"] and
                        ours == self.spike.offset)
        return f"{line}\r\n{said}\r\nnear.x.{self.commit}:~$ "

    def advertises(self, who):
        return self.radio == "m" and not self.does[self.code].get("silent")

    def displays(self):
        return {w: (int(v[0]), v[1]) for w, v in self.shown.items()}

    def ready(self):
        return True

    def press(self, c):
        d = self.does[self.code]
        if d.get("mute"):
            return
        self.pressed += 1
        if self.rng.random() < d.get("restart", 0):
            self.born[d.get("board", "rear")] = self.t
        who = "rear" if c < 2 else "front"
        if self.rng.random() < (d.get("hit_lose", 0) if self.hit else d.get("lose", 0)):
            return
        ms = (45 if who == "rear" else 140) + self.rng.uniform(0, 9) + d.get("slow", 0)
        if self.rng.random() < d.get("late", 0):
            ms += 500
        for i in range(2 if self.rng.random() < d.get("twice", 0) else 1):
            self.due.append((self.t + ms / 1000 + 0.2 * i, who, 1 if c % 2 == 0 else -1))


def stopped(exc, n, runner):
    """What is left of a block that broke off: why, and the presses of its last segment. A gear
    changer whose own USB port goes has crashed or restarted. The other two consoles belong to
    a debug probe, which loses them now and then."""
    gone = exc.board if isinstance(exc, Gone) else None
    code = getattr(exc, "code", None)
    return {"row": "stopped", "block": n, "code": code if code in CODES else ORDER[n][1], "partial": runner.partial,
            "restart": [gone] if gone in USB else [], "silent": None if gone in USB else gone,
            "why": str(exc) or type(exc).__name__}


def fake_rows(seed=1, off=None, on=None, blocks=range(len(ORDER)), **more):
    rows, rig = [], FakeRig(seed, off, on, **more)
    runner = Runner(rig, rows.append, lambda _: None)
    try:
        for n in blocks:
            runner.block(n, seed)
            rows[[i for i, r in enumerate(rows) if r["row"] == "block"][-1]]["at"] = 300.0 * n
    except Gone as exc:
        rows.append(stopped(exc, n, runner))
    return rows


# ── Invented rows, to count how often a judgement is wrong ───────────────────

def missed(rng, n, p):
    """How many of n frames are missed, each with chance p: from gap to gap, for speed."""
    k, at = 0, rng.expovariate(1.0) / -math.log(1 - p)
    while at < n:
        k, at = k + 1, math.floor(at) + 1 + rng.expovariate(1.0) / -math.log(1 - p)
    return k


def invented_rows(rng, off, on, seed=1):
    """The rows of a whole run, made without boards. The numbers are guesses from the runs of
    2026-12-16 to 12-23: the PC asks a gear changer every 8 ms; a press waits for a beacon and
    for one more with each lost frame (5 %); one in 50 is held up by up to 0.2 s; a forwarded
    one takes about 145 ms; every flash moves the times by 0.5 ms rms. `hit` of the segments
    beside the neighbour collide: there `hit_lost` of the presses are lost, `hit_late` run 0.1
    to 0.6 s late, and the front hears a fifth of the beacons. `lost`, `late`, `twice`,
    `front_lost`: chances for any press; `slow`: ms more; `near_wait`: up to so many ms more
    beside the neighbour; `slow_mpsl`: ms more on that radio; `tail`: of the presses, 20 ms later; `miss`: of a display's frames,
    `track`: losses of track a segment. `show`: in how many segments beside the neighbour it
    covers a display's frames, with either code (the beacon a display hears is never moved),
    and `show_miss`: the share of the frames that this costs."""
    base = {"hit": 0.0, "hit_lost": 0.07, "hit_late": 0.05, "lost": 0.002, "front_lost": 0.003,
            "late": 0.002, "twice": 0.0, "tail": 0.0, "slow": 0.0, "near_wait": 4.0, "miss": 0.02,
            "track": 0.01, "loss": 0.05, "show": 0.33, "show_miss": 0.1}
    rows = []
    for n, (radio, code) in enumerate(ORDER):
        w = {**base, **(off if code == "off" else on)}
        w["slow"] += w.get("slow_mpsl", 0) if radio == "m" else 0
        shift = rng.gauss(0, 0.5)
        labels = {b: f"{code}.{radio}.00000000" for b in ("rear", "front")}
        labels.update(lever=f"{code}.x.00000000", near="near.x.00000000")
        rows.append({"row": "block", "block": n, "code": code, "radio": radio, "seed": seed,
                     "version": VERSION, "at": 300.0 * n, "commit": "00000000", "labels": labels})
        for i, seg in enumerate(plan_of(seed, n)):
            hit = seg["near"] and rng.random() < w["hit"]
            presses = []
            for _, who, _ in seg["presses"]:
                p = {"who": who, "ran": 1, "other": 0, "ms": None, "slip": 1.0, "invalid": None}
                presses.append(p)
                if rng.random() < w["lost"] + hit * w["hit_lost"] + (
                        who == "front") * w["front_lost"]:
                    p["ran"] = 0
                    continue
                p["ran"] += rng.random() < w["twice"]
                ms = 40 + shift + w["slow"] + rng.uniform(0, 8.33)
                while rng.random() < w["loss"]:
                    ms += 8.33
                ms += rng.uniform(20, 200) if rng.random() < 0.02 else 0
                ms += 20 if w["tail"] and rng.random() < w["tail"] else 0
                ms += rng.uniform(100, 600) if rng.random() < w["late"] + hit * w["hit_late"] else 0
                ms += rng.uniform(0, w["near_wait"]) if seg["near"] else 0
                ms += 95 + rng.expovariate(1 / 25) if who == "front" else 0
                p["ms"] = round(8 * -(-ms // 8) + rng.uniform(0, 1), 1)
            frames = round(seg["length"] * DISPLAY_S)
            show = {who: seg["near"] and rng.random() < w["show"] for who in PRESSES}
            rows.append({
                "row": "segment", "block": n, "seg": i, "code": code, "radio": radio,
                "near": seg["near"], "presses": presses, "restart": [], "invalid": None,
                "covered": [[round(168 * min(1.0, max(0.0, rng.gauss(0.2 if hit else 0.9, 0.08)))),
                             168] for _ in presses],
                "displays": {who: [frames - missed(rng, frames, w["miss"] + w["show_miss"] * show[who]),
                                   frames, int(rng.random() < w["track"] / 2 + 0.3 * show[who])]
                             for who in PRESSES},
                "seconds": seg["length"]})
        rows.append({"row": "end", "block": n})
    return rows


_plans = {}


def plan_of(seed, n):
    if (seed, n) not in _plans:
        _plans[seed, n] = block_plan(seed, n)
    return _plans[seed, n]


HIT = {"hit": 0.33}
CASES = [   # what, old, new, the limit it breaks (or None)
    ("good: collisions as on 2026-12-18, the offset ends them", HIT, {}, None),
    ("good, 15 % of the frames lost", {**HIT, "loss": 0.15}, {"loss": 0.15}, None),
    ("good, 0.5 ms later, the offset's mean", HIT, {"slow": 0.5}, None),
    ("good, 1 ms later, the offset's most", HIT, {"slow": 1.0}, None),
    ("equal codes, both collide", HIT, HIT, None),
    ("equal codes, 1 press in 1000 doubled by both", {**HIT, "twice": 0.001},
     {"twice": 0.001}, None),
    ("the two never meet", {}, {}, None),
    # As on 2026-12-18, arm 3 against arm 1: an even beacon and a moved one slide past each other.
    ("good, displays beside the neighbour lose track twice as often", HIT,
     {"show": 0.66, "show_miss": 0.05}, None),
    ("the new code collides twice as often", HIT, {"hit": 0.66}, "helps"),
    ("the new code loses 1 % more", HIT, {"lost": 0.012}, "lost"),
    ("the new code loses 3 % more", HIT, {"lost": 0.032}, "lost"),
    ("the new code loses 5 % more", HIT, {"lost": 0.052}, "lost"),
    ("the new code loses 8 % of the forwarded", HIT, {"front_lost": 0.08}, "forwarded"),
    ("the new code doubles 1 %", HIT, {"twice": 0.01}, "doubled"),
    ("4 ms later", HIT, {"slow": 4.0}, "p95"),
    ("6 ms later", HIT, {"slow": 6.0}, "p95"),
    ("one press in ten 20 ms later", HIT, {"tail": 0.1}, "p95"),
    ("one beacon later (8.3 ms)", HIT, {"slow": 8.33}, "p95"),
    ("one beacon later on one radio of the two", HIT, {"slow_mpsl": 8.33}, "p95"),
    ("4 % of the presses 0.1 to 0.6 s late", HIT, {"late": 0.042}, "late"),
    ("displays miss 1 point more", HIT, {"miss": 0.03}, "missed"),
    ("displays miss 3 points more", HIT, {"miss": 0.05}, "missed"),
    ("displays lose track in one segment of five", HIT, {"track": 0.2}, "track"),
]


def simulate(rounds, seed=1, cases=CASES):
    """(what, the limit it breaks, the share of each exit code, the share of runs that fail
    each limit) of every case."""
    out = []
    for what, off, on, breaks in cases:
        rng = random.Random(seed)
        codes, fails = {0: 0, 1: 0, 2: 0, 3: 0}, dict.fromkeys(LIMITS, 0)
        for _ in range(rounds):
            code, lines = judge(invented_rows(rng, off, on))
            codes[code] += 1
            for name, text in LIMITS.items():
                fails[name] += any(x.startswith("FAIL: ") and text in x for x in lines)
        out.append((what, breaks, {c: n / rounds for c, n in codes.items()},
                    {k: n / rounds for k, n in fails.items()}))
    return out


def show(results):
    return [f"{what}: pass {c[0]:.1%}, fail {c[1]:.1%}, not measured {c[2]:.1%}, not shown "
            f"{c[3]:.1%}; fails by limit: " +
            (", ".join(f"{k} {f:.1%}" for k, f in fails.items() if f) or "none") +
            (f" (it breaks {breaks})" if breaks else "") for what, breaks, c, fails in results]


# ── The command line ─────────────────────────────────────────────────────────

def load(path):
    rows = []
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            try:
                row = json.loads(line)
                if row["row"] not in ("block", "segment", "end", "stopped"):
                    raise ValueError(row["row"])
            except (ValueError, KeyError, TypeError) as exc:
                raise ValueError(f"line {n} is damaged: {exc}") from None
            rows.append(row)
    return rows


DRY = [     # what, old, new, the exit code that is right
    ("the offset ends the collisions", None, None, 0),
    ("the offset does nothing", None, {"dud": True}, 3),
    ("the two never meet", {"hit": 0}, {"hit": 0}, 2),
    ("no Bluetooth beside the radio with the new code", None, {"silent": True}, 2),
    ("the new code loses 10 %", None, {"lose": 0.1}, 1),
    ("the new code doubles 3 %", None, {"twice": 0.03}, 1),
    ("10 ms later", None, {"slow": 10}, 1),
    ("the rear restarts once in a while", None, {"restart": 0.002}, 1),
    ("the lever's console takes no press", {"mute": True}, {"mute": True}, 2),
]


def dry():
    print("INVENTED BOARDS: these numbers say nothing about a gear changer")
    wrong = 0
    for what, off, on, want in DRY:
        try:
            code, lines = judge(fake_rows(1, off, on))
        except Stop as exc:
            code, lines = 2, [f"STOPPED: {exc}"]
        print(f"\n== {what}: exit code {code}, {want} is right")
        print("\n".join(x for x in lines if want == 0 or
                        not x.startswith(("PASS", "direct ", "mpsl "))))
        wrong += code != want
    return 1 if wrong else 0


def run(args):
    path = Path(args.out)
    rows = load(path) if path.exists() else []
    n = next_block(rows)
    # A run that stopped before its first block left a row that has neither.
    head = next((r for r in rows if r["row"] == "block"), None)
    seed = head["seed"] if head else (args.seed or int(time.time()) % 1000000)
    rig = Rig(args)
    if head and head["commit"] != rig.sha:
        raise Stop(f"the file is of commit {head['commit']}, the images of {rig.sha}")
    if args.lock and not Path(args.lock).exists():
        raise Stop(f"no {args.lock}: take the bench lock first")
    with open(path, "a", encoding="utf-8", newline="\n") as f:
        def put(row):
            f.write(json.dumps(row) + "\n")
            f.flush()

        runner = Runner(rig, put)
        try:
            for k in range(n, min(len(ORDER), n + (args.blocks or len(ORDER)))):
                runner.block(k, seed)
        except (Stop, OSError, KeyboardInterrupt, subprocess.TimeoutExpired) as exc:
            put(stopped(exc, k, runner))
            raise
        finally:
            try:
                rig.neighbour(False)            # nothing stays on the air behind us
            except (Stop, OSError, KeyError):
                pass
    left = len(ORDER) - next_block(load(path))
    print(f"{left} blocks left" if left else "all blocks are there: judge the file")
    return 2 if left else 0


class NearRig(Rig):
    """The neighbour's board alone."""
    boards = ("near",)

    def __init__(self, args):
        self.args, self.shell, self.ran = args, {}, {}
        self.log = open(args.out, "ab")


def near(args, rig=None):
    """Does the neighbour obey, and send when it should? 0 if so."""
    rig = rig or NearRig(args)
    faults = []

    def check(what, ok):
        print(("ok    " if ok else "WRONG ") + what, flush=True)
        if not ok:
            faults.append(what)

    def rate(seconds=3.0):
        a, t = rig.neighbour_sent(), rig.now()
        rig.sleep(seconds)
        b, u = rig.neighbour_sent(), rig.now()
        return None if a is None or b is None else (b - a) / (u - t)

    check(f"it runs the neighbour's image ({rig.labels()['near']})",
          (rig.labels()["near"] or [None])[0] == "near")
    rig.near_setup()
    check("it is told to start and stop, its offset is off", True)
    check("the offset switch is refused while it is stopped", not rig.near_offset(False))
    for i in range(6):
        took, r = rig.neighbour(True), rate()
        check(f"start {i + 1}: {'no answer' if r is None else f'{r:.1f} beacons a second'}",
              took and r is not None and abs(r - SLOTS_S) < 2)
        took, r = rig.neighbour(False), rate(1.0)
        check(f"stop {i + 1}: {r} beacons", took and r == 0)
    return 1 if faults else 0


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run", help="the blocks that are still missing, on the boards")
    r.add_argument("--images", required=True, help="build/offset_bench/<commit>")
    r.add_argument("--lever-port", required=True, help="the console of the nRF54L15 DK")
    r.add_argument("--near-port", required=True, help="the console of the nRF5340's network core")
    r.add_argument("--lever-jlink", default="1057737173")
    r.add_argument("--stick", default="006", help="the USB serial number of the Garmin stick")
    r.add_argument("--lock", help="the bench lock, which has to be there")
    r.add_argument("--blocks", type=int, help="stop after so many")
    r.add_argument("--seed", type=int)
    r.add_argument("--out", required=True)
    n = sub.add_parser("near", help="the neighbour's board alone: does it obey?")
    n.add_argument("--near-port", required=True)
    n.add_argument("--out", default=os.devnull, help="what its console said")
    v = sub.add_parser("prove", help="flash every gear changer image, and away again")
    v.add_argument("--images", required=True)
    v.add_argument("--board", choices=sorted(USB), action="append", help="only this one")
    v.add_argument("--out", required=True, help="for the names of its two logs")
    j = sub.add_parser("judge", help="the limits, over the whole file")
    j.add_argument("file")
    sub.add_parser("dry", help="whole runs on invented boards, good and bad")
    s = sub.add_parser("simulate", help="how often good and bad codes fail")
    s.add_argument("--rounds", type=int, default=400)
    s.add_argument("--case", type=int, help="this one only, from 0")
    s.add_argument("--bare", action="store_true",
                   help="the plan's limits word for word: any worse number fails")
    args = p.parse_args(argv)
    if args.cmd == "dry":
        return dry()
    if args.cmd == "simulate":
        if args.bare:
            globals()["MORE_P"] = 1.0
        for case in CASES if args.case is None else [CASES[args.case]]:
            print("\n".join(show(simulate(args.rounds, cases=[case]))), flush=True)
        return 0
    if args.cmd in ("run", "near", "prove"):
        try:
            if args.cmd == "near":
                return near(args)
            if args.cmd == "prove":
                rig = Rig(args)
                for board in args.board or USB:
                    rig.prove(board)
                return 0
            return run(args)
        except (Stop, ValueError, OSError, KeyboardInterrupt, subprocess.TimeoutExpired) as exc:
            print(f"STOPPED: {exc or 'interrupted'}; what was measured is kept", file=sys.stderr)
            return 2
    try:
        rows = load(args.file)
    except ValueError as exc:
        print(f"NOT MEASURED: {args.file}: {exc}")
        return 2
    code, lines = judge(rows)
    print("\n".join(lines))
    return code


if __name__ == "__main__":
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(line_buffering=True)
    sys.exit(main())
