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
master, archive/spikes/act_latency) and a Garmin stick: a 4 Hz display on the rear and on
the front, and between them the clock that says when the two fast ones send. DIR is what
scripts/build_offset_bench.ps1 made.

The neighbour's offset is on when ours is, and off when ours is: two bicycles with the new
firmware against two with the old. Its pattern alone would end the collisions
(2026-12-18, arm 3), so each block first proves on the air that OUR gear changer sends the
pattern of its number, or none. No proof, no result.

`run` flashes the boards itself, in the order of ORDER, and goes on where the file ends:
after a stop, start it again with the same --out. For each segment beside it the neighbour
is started again and again, until the stick says that the two grids will lie on one another
while a press is due: left to chance that is rare. Then the question is what becomes of
that press. How long the two stay so depends on their rates, which the offset changes too;
what becomes of one press in that time does not.

Exit code of `judge`: 0 when all limits are met, 1 when one is not, 2 when too little was
measured to say or the neighbour did not cover the rear, 3 when no limit is broken but one
was not shown to hold: the offset was not seen to help, or it doubled a shift or two. `run`
ends with 0 when all blocks are there, 2 when it stopped early.

The limits, their reasons and the bench steps:
docs/evidence/bench/2026-12-26-timing-offset-runbook.md
"""

from __future__ import annotations

import argparse
import collections
import contextlib
import hashlib
import io
import json
import math
import os
import random
import re
import subprocess
import sys
import threading
import time
import types
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import offset_stamps as stamps  # noqa: E402
from gen_fast_offset_vectors import FRAME_US, SLOTS, pattern  # noqa: E402

REPO = Path(__file__).resolve().parent.parent

# ── Fixed before the first run ───────────────────────────────────────────────

VERSION = 4             # of the files it writes
VERSIONS = (3, 4)       # of those it judges. In 3 a time was the end of the first answer that
#                         showed the shift, 97 to 230 ms; from 4 on it is the shift's own
RADIOS = {"d": "direct", "m": "mpsl"}
CODES = ("off", "on")
ORDER = [(r, c) for r in RADIOS for c in ("off", "on", "on", "off", "off", "on", "on", "off")]
TRIAL = (0, 1, 9)      # `run --trial`: old and new without Bluetooth, new beside it
NEAR_RATE = -1         # us added to each period of the neighbour, with either code
SLIDE = (60.0, 200.0)  # us a second: so fast the two have to slide past each other, either way.
#                        Slower, a segment is too short to come from where the stick hears both
#                        to where they meet; faster, a meeting is over before it does harm
SEGMENTS = {"near": 4, "alone": 6}      # of each block
PRESSES = {"rear": 8, "front": 6}      # of each segment
GAP_S = (1.55, 1.75)                    # from press to press
READ_S = 0.35                           # of it, to read the boards before the next press:
#                                         three answers take 0.2 at most beside Bluetooth,
#                                         and the times 0.1
CLOCKS = 8                              # answers from which a board's clock is known
EARLY_MS = 20.0                         # A shift may come out so long before its press. A time has the
#                                         shortest answer of the gear changer in it, less the lever's,
#                                         whose line alone takes 4 ms at 115200 baud: a few ms, either
#                                         way. The shift of the press before is over 1.5 s away
MOVED_S = 0.5                           # a clock that is so far back is that of a board that began again
RESTART_S = 0.02                        # the neighbour starts within this time: two beacons
SETTLE_S = 3.0                          # from the end of a scan to the first press
AIR_S = 12.0                            # the proof of the pattern, before each block
SCAN_S = 1.0                            # where the two grids lie: good to about 5 us
LEAST = 40                              # beacons of each in that second, or it is not known
TRIES = 40                              # starts of the neighbour for one segment: it takes
#                                         about 5
LEFT_S = 0.25                           # a press that meets the neighbour has so long to go
#                                         in it, at least: far over what counts as late here
AWAY_US = 200.0                         # the two may lie so far from where they should: the
#                                         old code's grid jumps by up to 80 us at a press
CLEAR_US = 800.0                        # the last look waits until they are so far apart
TRANSMISSION = 5
NEAR_DEVICE = 30003
PAIR_S = 45 * 60                        # the two blocks of a pair start within this time
MAX_INVALID = 0.05                      # of the presses of each code, on each radio
MAX_BROKEN = 2                          # blocks that broke off
MAX_LOST_OFF = 0.05                     # the old code with no neighbour: more is the rig
SLIP_MS = 100.0                         # a press sent later than this was not at its time

P95_MS = 3.0                            # the plan's
POINTS = 0.5                            # the plan's
MORE_P = 0.01                           # worse: so much worse by chance at most this often
FEWER_P = 0.05                          # doubled: the same
HELPS_P = 0.01                          # better beside the neighbour: the same
HELPS = 0.25                            # and at most this share of what the old code has
LATE_MS = {"rear": 50.0, "front": 150.0}    # after the P95 of the old code alone
SENSE_MS = 12.0                         # a delay of this much has to break the P95 limit
MIN_MET = 8                             # of 16: presses of each code on each radio that met
#                                         the neighbour
MIN_COVER = 0.5                         # of those with the old code, lost or late: with fewer
#                                         the neighbour does not cover the rear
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
    "helps": "of the shifts sent while the two grids lie on one another, at most a quarter as "
             "many are lost or late, by more than chance",
}

# What a PASS may not be quoted for: from `simulate --rounds 1000`, also in the runbook (section 9).
PASS_MISSES = (
    "It does not exclude a small harm: of simulated new codes that lose 1 % more shifts a run "
    "fails 32 %, of those 4 ms later 73 %, of those whose displays miss 1 point more frames "
    "56 %. Nor does it show that our offset would do alone: the neighbour had one too.")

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
PRESSED = re.compile(r"control \d+ pressed for \d+ ms, now (\d+) ms")
BEGAN = re.compile(r"began (-?\d+) now (\d+) ms")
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


WRONG = re.compile(r"(\d+) beacons, (\d+) with the time of another")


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
        out.append({"near": kind == "near", "presses": presses, "length": round(t, 4)})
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


def ms_between(press, shift):
    """(ms from the press to the shift, None), or (None, why there is no time). Below 0 is no
    fault: each board's own time to answer is in it, with either code alike (EARLY_MS)."""
    if press is None or shift is None or 1000 * (shift - press) < -EARLY_MS:
        return None, "a time could not be read"
    return round(1000 * (shift - press), 1), None


def executed(before, after):
    """How often a gear changer ran a press between two readings at rest. A step that found
    no further gear is one too: else a doubled front shift would not be seen."""
    return ((after["shifts"] - before["shifts"]) & 15) + (
        (after["refused"] - before["refused"]) & 255)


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
    heard(), uptime(board) in ms, lever_presses(), press(control) -> what pressed_at() takes,
    pressed_at() and began(who): when the lever took the press and when the last shift began, on
    the clock of now() or None, neighbour(on) (whether it said so), neighbour_sent(),
    displays() -> {who: (heard, losses of track)}, ready(): the rear is awake and the front in
    its group, advertises(who), devices: the device number of each. The stick does one of two
    things: scan(seconds) -> {who: ticks} of rear and near, or, from watch() on, the two displays."""

    def __init__(self, rig, put, say=print):
        self.rig, self.put, self.say = rig, put, say
        self.boots, self.partial, self.grids = {}, [], {}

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
        self.rng = random.Random(seed * 1000 + n)
        self.warm_up()
        self.bluetooth(radio)
        self.air(n)
        for i, seg in enumerate(block_plan(seed, n)):
            row = self.segment(seg)
            row["restart"] = early + row["restart"]
            early = []
            self.put({"row": "segment", "block": n, "seg": i, "code": code, "radio": radio, **row})
            self.partial = []
            lost = sum(p["ran"] == 0 for p in row["presses"] if not p["invalid"])
            spoiled = sum(p["invalid"] is not None for p in row["presses"])
            self.say(f"  {RADIOS[radio]} {code} block {n + 1}/{len(ORDER)} segment {i + 1} "
                     f"{'near ' if seg['near'] else 'alone'} lost {lost} of {len(row['presses'])}"
                     + self.told(row)
                     + (f" SPOILED {spoiled} presses" if spoiled else "")
                     + (f" RESTART {row['restart']}" if row["restart"] else "")
                     + (f" INVALID {row['invalid']}" if row["invalid"] else ""))
        self.bluetooth(radio)
        self.put({"row": "end", "block": n})

    @staticmethod
    def told(row):
        if not row["near"]:
            return ""
        at = next((p for p in row["presses"] if p.get("met")), None)
        return f", {row['place'] and row['place']['tries']} starts, " + (
            "no press met it" if at is None else "the press that met it: " +
            ("lost" if at["ran"] == 0 else f"{at['ms']} ms"))

    def air(self, n):
        """The proof, before any press of the block counts: does each of the two send the
        pattern of its number, or none with the old code? And how fast do they slide?"""
        want = self.code == "on"
        for _ in range(8):
            took = self.start_near()
            got = self.rig.scan(AIR_S)
            # Two that lie too near for the stick hide one another: start it again.
            if took and min(map(len, got.values())) > 0.6 * AIR_S * SLOTS_S and not any(
                    stamps.clean(t, self.delays(w))[2] > stamps.MOST_WRONG * len(t)
                    for w, t in got.items()):
                break
        if not took:
            raise Stop("the neighbour does not take its command")
        row = {"row": "air", "block": n, "boards": {}}
        for who, ticks in got.items():
            fault, grid, text = stamps.judge(ticks, self.rig.devices[who], TRANSMISSION, want)
            row["boards"][who] = {"fault": fault, "said": text,
                                  "ppm": grid and round(grid.early_ppm, 1)}
            self.grids[who] = grid
        bad = [f"the {w}: {b['fault']} ({b['said']})" for w, b in row["boards"].items()
               if b["fault"]]
        row["slide"] = None if bad else round(stamps.slide(*self.both()), 2)
        self.put(row)
        if bad:
            raise Stop("no proof on the air: " + "; ".join(bad))
        self.say(f"  on the air: {row['boards']['rear']['said']}; the neighbour slides by "
                 f"{row['slide']} us a second")
        if not SLIDE[0] <= abs(row["slide"]) <= SLIDE[1]:
            raise Stop(f"the two slide by {row['slide']} us a second, not by {SLIDE[0]:.0f} to "
                       f"{SLIDE[1]:.0f}: they would not meet as they should")

    def delays(self, who):
        return pattern(self.rig.devices[who], TRANSMISSION) if self.code == "on" else stamps.FLAT

    def both(self):
        return self.grids["rear"], self.grids["near"]

    def start_near(self):
        took = self.rig.neighbour(False)
        self.rig.sleep(self.rng.uniform(0, RESTART_S))
        return self.rig.neighbour(True) and took

    def place(self):
        """(how long after the rear's beacon the neighbour's is due, and when), without
        their patterns; or None where the stick cannot tell, as they are too near."""
        got = self.rig.scan(SCAN_S)
        at, now = {}, self.rig.now() - SCAN_S / 2
        if min(map(len, got.values())) < LEAST:
            return None, now
        for who, ticks in got.items():
            at[who], _, wrong = stamps.clean(ticks, self.delays(who), self.grids[who].period)
            if at[who].rms > stamps.FITS_US or wrong > stamps.MOST_WRONG * len(ticks):
                return None, now
        phase = stamps.phase(at["rear"], at["near"], at["rear"].middle)
        return None if abs(phase) < stamps.CLOSE_US else phase, now

    def part(self, begin, first, rate):
        """After the presses: wait until the two are CLEAR_US apart, then see where they lie.
        (where they should, where they do)"""
        due = stamps.wrap(first + rate * (self.rig.now() + SCAN_S / 2 - begin))
        ahead = due if rate < 0 else -due       # until they lie on one another; less: since
        if abs(due) < CLEAR_US:
            self.rig.sleep((ahead + CLEAR_US) / abs(rate))
        for _ in range(3):
            after, now = self.place()
            due = stamps.wrap(first + rate * (now - begin))
            if after is not None:
                return due, due + stamps.wrap(after - due), now
        return due, None, now

    def approach(self, seg):
        """Start the neighbour until a press of this segment will meet it. Both codes by the
        same rule. (it did as told, where the two grids lie at `begin`)"""
        rate = stamps.slide(*self.both())
        for n in range(1, TRIES + 1):
            took = self.start_near()
            phase, now = self.place()
            if not took:
                return False, None
            if phase is None:
                continue
            begin = now + SCAN_S / 2 + SETTLE_S
            first = stamps.wrap(phase + rate * (begin - now))
            if stamps.meeting(first, rate, [p[0] for p in seg["presses"]], LEFT_S) is not None:
                break
        else:
            return took, None
        return took, {"begin": begin, "phase": round(first, 1), "rate": round(rate, 2), "tries": n}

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
        self.rig.watch()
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
        if seg["near"]:
            took, place = self.approach(seg)
        else:
            took, place = rig.neighbour(False), None
        begin = place["begin"] if place else rig.now() + SETTLE_S
        rig.watch()
        rig.sleep(begin - 1.0 - rig.now())
        restart, why = self.restarts(), None
        lever, sent, shown = rig.lever_presses(), rig.neighbour_sent(), rig.displays()
        state = {w: rig.look(w) for w in PRESSES}
        rig.sleep(begin - rig.now())
        heard, at = rig.heard(), rig.now()
        t0 = began = rig.now()
        rows, covered = self.partial, []
        for i, (t, who, way) in enumerate(seg["presses"]):
            last = i + 1 == len(seg["presses"])
            end = t0 + (seg["length"] if last else seg["presses"][i + 1][0]) - READ_S
            rig.sleep(t0 + t - rig.now())
            row = {"who": who, "ran": None, "other": None, "ms": None, "invalid": None}
            if None in state.values():
                row["invalid"] = "the gear could not be read"
                rows.append(row)
            else:
                pressed = rig.now()
                row["slip"] = round(1000 * (pressed - t0 - t), 1)
                row["at"] = round(pressed - begin, 4)
                said = rig.press(control(who, way, state[who]))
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
                    if row["ran"]:
                        # The boards' own times, not the PC's look at a gear.
                        shift = rig.began(who)
                        row["ms"], row["invalid"] = ms_between(rig.pressed_at(said), shift)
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
        if place:
            due, after, now = self.part(begin, place["phase"], place["rate"])
            if after is None or abs(after - due) > AWAY_US:
                why = why or ("the two grids were not seen at the end" if after is None else
                              "the two grids did not end where they should")
            else:
                # Seen before and after the presses, the line between the two says when they met:
                # the rate of the old code is not the same from minute to minute.
                rate = place["rate"] + (after - due) / (now - begin)
                sent = [i for i, r in enumerate(rows) if "at" in r]
                met = stamps.meeting(place["phase"], rate, [rows[i]["at"] for i in sent], LEFT_S)
                if met is not None:
                    rows[sent[met]]["met"] = True
            place = {**{k: v for k, v in place.items() if k != "begin"},
                     "due": round(due, 1), "after": after and round(after, 1)}
        return {"near": seg["near"], "place": place, "presses": rows, "covered": covered,
                "restart": restart,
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
                   "segments": [], "air": None}
            why = None
        elif now is not None and r["row"] == "air" and r["block"] == now["n"]:
            now["air"] = r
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


def met(pairs, side):
    """The presses sent while the two grids lay on one another, at most one of a segment. How
    many more a segment has there depends on how slowly the two slide, and so on their rates.
    What becomes of one does not: it has LEFT_S and more to go."""
    return [p for pair in pairs for p in pair[side]["presses"] if p.get("met")]


def so_many(a, m, b, n):
    """How often at most b of n are bad, when a + b of m + n are and either code may as well
    have each (Fisher's exact test, one side)."""
    return sum(math.comb(n, k) * math.comb(m, a + b - k) for k in range(max(0, a + b - m), b + 1)
               ) / math.comb(m + n, a + b)


def display(seg, i, clear=False):
    """i = 1: frames missed, 2: losses of track; over both displays. `clear`: without the
    rear's beside the neighbour, which covers its beacons too."""
    of = [d for w, d in seg["displays"].items() if not (clear and seg["near"] and w == "rear")]
    if i == 1:
        return sum(max(0, want - got) for got, want, _ in of)
    return sum(d[2] for d in of)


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
    if len({r.get("version") for r in heads}) > 1 or any(r.get("version") not in VERSIONS
                                                         for r in heads):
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
        air = (b["air"] or {}).get("boards", {})
        fault = [f"{w}: {air[w]['fault'] if w in air else 'not looked at'}"
                 for w in ("rear", "near") if air.get(w, {"fault": 1})["fault"]]
        if fault:
            out.append(f"block {n + 1} has no proof on the air of what its boards send ("
                       + ", ".join(fault) + ")")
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
    for radio, name in RADIOS.items():
        for code in CODES:
            airs = [b["air"] for b in done.values() if (b["radio"], b["code"]) == (radio, code)]
            slid = [a["slide"] for a in airs]
            early = [a["boards"]["rear"]["ppm"] for a in airs]
            lines.append(f"{name} {code:3}: on the air the rear sent "
                         f"{'its pattern' if code == 'on' else 'evenly'}, {min(early):+.1f} to "
                         f"{max(early):+.1f} ppm fast; the neighbour slid past it by "
                         f"{min(slid):+.1f} to {max(slid):+.1f} us a second")
            wrong = [WRONG.match(a["boards"][w]["said"]) for a in airs for w in a["boards"]]
            wrong = [(int(m[2]), int(m[1])) for m in wrong if m]
            if wrong:
                most = max(wrong, key=lambda w: w[0] / max(w[1], 1))
                lines.append(f"{name} {code:3}: stamps left out as the stick got them wrong: "
                             f"{sum(w[0] for w in wrong)} of {sum(w[1] for w in wrong)}, at most "
                             f"{most[0]} of {most[1]} in one proof")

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
        # The old code loses what the neighbour covers, and that would hide a loss elsewhere.
        for i, what in ((1, "missed"), (2, "track")):
            said, ok = [], True
            for clear in (False, True):
                a, b, p = compare(pairs, lambda s, i=i, c=clear: display(s, i, c))
                frames = [sum(d[1] for pair in pairs for w, d in pair[side]["displays"].items()
                              if not (clear and pair[side]["near"] and w == "rear"))
                          for side in (0, 1)]
                points = 100 * (b / frames[1] - a / frames[0])
                ok = ok and (p > MORE_P or (points <= POINTS if i == 1 else b <= a))
                said.append(f"{'clear of the neighbour' if clear else 'all'}: old {a}, new {b}"
                            + (f", {points:+.2f} points" if i == 1 else "")
                            + f", by chance {p:.3f}")
            limit(what, ok, "; ".join(said), where)
    limit("restart", not new_crashed, "from every row of the file")

    blind = []
    for name, pairs in groups:
        old, new = met(pairs, 0), met(pairs, 1)
        a, b, m, n = sum(map(bad, old)), sum(map(bad, new)), len(old), len(new)
        fewer, more = so_many(a, m, b, n), so_many(b, n, a, m)
        limit("helps", "PASS" if fewer <= HELPS_P and b * m <= HELPS * a * n else
              "FAIL" if more <= MORE_P else "NOT SHOWN",
              f"old {a} of {m}, new {b} of {n}, by chance {min(fewer, more):.3f}", name + ": ")
        if min(m, n) < MIN_MET:
            blind.append(f"{name}: too few presses met the neighbour, {m} and {n}, {MIN_MET} are "
                         "the least")
        elif a < MIN_COVER * m:
            blind.append(f"{name}: the neighbour does not cover the rear: {a} of the {m} presses "
                         "of the old code that met it were lost or late")
    code = 1 if "FAIL" in results else 3 if "NOT SHOWN" in results else 0
    if code != 1 and blind:             # a FAIL stays one: the new code did harm without it
        code = 2
        lines += ["NOT MEASURED: " + x for x in blind]
    lines.append("RESULT: " + {
        0: "PASS. " + PASS_MISSES, 1: "FAIL", 2: "NOT MEASURED",
        3: "NOT SHOWN: no limit is broken, but not all of them were seen to hold"}[code])
    return code, lines


# ── The boards ───────────────────────────────────────────────────────────────

ANSI = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
USB = {"rear": ("755972D7183A6183", "FTHR840BOOT"), "front": ("EE6986854FD72803", "NICENANO")}


class Shell:
    """A Zephyr shell on a serial port; everything it says also goes to a log."""

    def __init__(self, port, log):
        import serial  # only a real run needs it

        self.s = serial.Serial(port, 115200, timeout=0.002, write_timeout=2)
        self.s.dtr = True
        self.log = log
        self.label = None
        self.at = 0.0       # when the line that `read` wanted was there, not the prompt after it

    def write(self, line):
        self.s.write(line.encode() + b"\r\n")
        self.s.flush()

    def ask(self, line, limit=1.0, read=None):
        """The answer, up to the prompt after it. A log line draws the prompt again, also in
        the middle of an answer: with `read` the text goes on until that finds what it wants."""
        self.log.write(self.s.read(self.s.in_waiting or 1))
        self.write(line)
        got, end, text = b"", time.perf_counter() + limit, ""
        found = False
        while time.perf_counter() < end:
            new = self.s.read(max(1, self.s.in_waiting))
            if new:
                got += new
                text = ANSI.sub("", got.decode("utf-8", "replace"))
                body = text.split("\n", 1)
                if read and not found and len(body) > 1 and read(body[1]) is not None:
                    found, self.at = True, time.perf_counter()
                if len(body) > 1 and LABEL.search(body[1]) and (read is None or found):
                    break
        self.log.write(got)
        self.label = read_label(text) or self.label
        return text

    def close(self):
        try:
            self.s.close()
        except Exception:
            pass


class Stick:
    """The ANT stick. It only listens: as two 4 Hz slaves, one on each gear changer, or in
    scan mode, which hears every beacon and stamps it. A reset lies between the two."""

    def __init__(self, serial, devices):
        import ant_wire as w
        from rd_display import Radio

        try:
            with contextlib.redirect_stdout(io.StringIO()):
                self.r = Radio(serial, False)
        except (SystemExit, RuntimeError) as exc:       # ant_probe's way to say "not found"
            raise Stop(f"the stick: {exc}") from None
        self.w, self.lock, self.devices = w, threading.Lock(), devices
        self.who = [k for k in PRESSES if k in devices]
        self.n = {k: [0, 0] for k in self.who}
        self.dead, self.alive, self.thread, self.going = None, 0, None, False

    def begin(self):
        from ant_fec_control import ANT_PLUS_KEY
        from ant_probe import reset_stack

        self.going = False
        if self.thread:
            self.thread.join(5)
            self.thread = None
        w = self.w
        if self.dead or not reset_stack(self.r.dev, self.r.reader):
            raise Stop(f"the stick does not answer ({self.dead})")
        self.r.cmd(w.MESG_ANTLIB_CONFIG_ID, bytes([0, w.LIB_CONFIG_ALL_EXT_FIELDS]), "fields")
        self.r.cmd(w.MESG_NETWORK_KEY_ID, bytes([0]) + ANT_PLUS_KEY, "key")

    def quietly(self, what, *args):
        """Its tools print every command. A refusal is a RuntimeError."""
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                return what(*args)
        except RuntimeError as exc:
            raise Stop(f"the stick: {exc}") from None

    def watch(self):
        def start():
            self.begin()
            for ch, k in enumerate(self.who):
                self.r.open_slave(ch, self.devices[k], 0x67, TRANSMISSION, 57, 8190)
        self.quietly(start)
        self.going = True
        self.thread = threading.Thread(target=self._read, daemon=True)
        self.thread.start()

    def scan(self, seconds):
        def start():
            self.begin()
            return stamps.Scan(self.r)
        scan = self.quietly(start)
        got = scan.listen(seconds, [self.devices[k] for k in ("rear", "near")
                                    if k in self.devices])
        return {k: got[v] for k, v in self.devices.items() if v in got}

    def _read(self):
        w = self.w
        while self.going:
            try:
                f = self.r.reader.next_frame(time.monotonic() + 0.1)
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
    """The neighbour's gear changer, over self.ask("near", line, limit, read). `near_on`:
    its offset, on when ours is. The image is the same with both codes."""

    near_on = False

    def near_took(self, line, answer):
        answer = re.compile(answer)
        return bool(answer.search(self.ask("near", line, 3.0, answer.search)))

    def near_offset(self, on):
        """The spike takes this only while its channel is open."""
        word = "on" if on else "off"
        return self.near_took(f"act offset {word}", rf"offset {word} \(rc 0\)")

    def near_setup(self, offset=False):
        for line in ("act stop", f"act rate {NEAR_RATE}", "act standby 0", "act link ri", f"act devnum {NEAR_DEVICE}",
                     "act period 273", "act freq 57"):
            self.ask("near", line, 3.0)
        if not (self.near_took("act rate", rf"rate {NEAR_RATE} us") and
                self.near_took("act master on", r"master on rc 0") and self.near_offset(offset)
                and self.neighbour(False)):
            raise Stop("the neighbour does not do as it is told")
        self.near_on = offset

    def neighbour(self, on):
        if not on:
            return self.near_took("act master off", r"master off rc 0")
        return (self.near_took("act master on", r"master on rc 0") and
                self.near_took("act offset",    # only asked
                               rf"offset {'on' if self.near_on else 'off'} \(rc 0\)"))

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


class Times:
    """When the lever took a press and when a shift began, from the boards' own clocks, over
    self.ask. self.shell[board].at: when the line it was asked for was there. self.clock: board ->
    how far its clock is behind ours, by its last answers.

    The answer that came soonest after it was written tells the clock best. What it still took
    stays in every time of that board: a time is the true one, and the gear changer's shortest
    answer more, and the lever's less. A few ms, the same with both codes, and it can be below 0."""

    def told(self, board, line, answer):
        """The numbers of its answer; the last is its clock."""
        asked = self.now()
        m = answer.search(self.ask(board, line, 1.0, answer.search))
        if m is None or not self.shell.get(board):
            return None
        said = [int(x) / 1000 for x in m.groups()]
        behind = self.clock.setdefault(board, collections.deque(maxlen=CLOCKS))
        # It wrote this after it was asked, so no slow answer looks like this: the board began
        # again, and a debug probe keeps the port open over that.
        if behind and asked - said[-1] > min(behind) + MOVED_S:
            behind.clear()
        behind.append(self.shell[board].at - said[-1])
        return said

    def press(self, c):
        said = self.told("lever", f"rm press {c} 80", PRESSED)
        return said and said[0]

    def pressed_at(self, said):
        behind = self.clock.get("lever")
        return None if said is None or not behind else said + min(behind)

    def began(self, who):
        said = None
        for _ in range(CLOCKS // 2):
            said = self.told(who, "eq gear time", BEGAN) or said
        behind = self.clock.get(who)
        return None if said is None or not behind else said[0] + min(behind)


class Rig(Neighbour, Times):
    now = staticmethod(time.perf_counter)
    boards = BOARDS

    def __init__(self, args):
        self.args = args
        self.shell, self.stick = {}, None
        self.ran = {}       # board -> the code it last said it runs: it was there
        self.clock = {}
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
            self.clock.pop(board, None)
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
            self.clock.pop(board, None)         # it starts again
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
        self.near_setup(code == "on")
        if self.stick is None:
            number = re.compile(r"device type 0x67 #(\d+)")
            devices = {"near": NEAR_DEVICE}
            for w in PRESSES:
                m = number.search(self.ask(w, "eq status"))
                if m is None:
                    raise Stop(f"the {w} does not say its device number")
                devices[w] = int(m[1])
            self.stick, self.devices = Stick(self.args.stick, devices), devices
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

    def displays(self):
        return self.stick.take()

    def watch(self):
        self.stick.watch()

    def scan(self, seconds):
        return self.stick.scan(seconds)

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

PLAIN_PPM = 120.0       # how much faster a grid runs without the offset, on the nRF5340
# How long a board's line takes to the PC at best, in seconds: 45 letters at 115200 baud and a debug
# probe, or the board's own USB. Guesses, but that the first is the longer one.
ANSWER_S = {"lever": 0.006, "rear": 0.002, "front": 0.002}
FIRST_MS = {"rear": 1.0, "front": 96.0}     # from the beacon with the press to the shift


class FakeSpike:
    """The neighbour's shell, archive/spikes/act_latency/src/component.c, as the real board
    answered on 2026-12-26: `act offset on|off` gets rc 21 (wrong state) while the channel is
    closed, and the setting is kept all the same. It sends as soon as it has started."""

    def __init__(self):
        self.open, self.offset, self.tx, self.stuck, self.rate = True, False, 0.0, False, 0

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
        if what == "rate":
            self.rate = int(how or self.rate)
            return f"rate {self.rate} us"
        if what in ("devnum", "period", "freq"):
            self.open = True
            return f"{what} {how} reopen rc 0"
        if what == "status":
            return ("STATUS component r1=0 period=273 link=ri remaining=0 outstanding=0 "
                    f"tx={int(self.tx)} rx=0 closed=1 exec=0 line=0 devnum=30003 freq=57 asleep=0")
        return ""


class FakeRig(Neighbour, Times):
    """Boards that behave as told, on a clock of their own. Two masters with a grid each: with
    the offset it is exact and each beacon late by its pattern, without it 120 ppm fast and
    even. A beacon of the rear with one of the neighbour on it is lost, a press waits for the
    next, and after a second it is given up. `faults` by code: `lose`, `twice`, `late` are
    chances for a press; `slow` ms more for each; `weak`: the neighbour covers nothing;
    `dud`: our offset does nothing; `flat`: ours changes the rate and no beacon is moved;
    `blind`: and the stick is told that all is well; `silent`: no advertising; `restart`: the
    chance of a restart of `board` at a press; `mute`: the lever does not press. The times come
    over consoles as slow as ANSWER_S says, from clocks that began with each board. `ppm`: the
    two crystals, `plain`: what the rear's grid gains without the offset. It tests this script
    and says nothing about a gear changer."""

    devices = {"rear": 20431, "front": 20432, "near": NEAR_DEVICE}

    def __init__(self, seed=1, off=None, on=None, commit="0123abcd", labels=None, ppm=20.0,
                 plain=PLAIN_PPM):
        self.rng = random.Random(seed)
        self.t = 1000.0
        self.does = {"off": off or {}, "on": on or {}}
        self.ppm, self.plain, self.code = ppm, plain, "off"
        self.spike = FakeSpike()
        self.commit, self.wrong = commit, labels or {}
        self.runs = {b: None for b in BOARDS}
        self.runs["near"] = ("near", "x")
        self.born = {b: self.t - 5 for b in BOARDS}
        self.gears = {"rear": [4, 12, 0, 0], "front": [0, 2, 0, 0]}     # gear, of, shifts, refused
        self.due, self.pressed, self.flashes = [], 0, 0
        self.beacons, self.slot = 0, 0
        self.shown = {w: [0.0, 0] for w in PRESSES}
        self.shift, self.clock = {}, {}
        self.shell = {b: types.SimpleNamespace(at=0.0) for b in ANSWER_S}
        self.start = {"rear": self.t, "near": self.t}
        self.grid = {w: (stamps.SLOT_US / 1e6, stamps.FLAT) for w in self.start}

    def sends(self, who, k):
        period, delays = self.grid[who]
        return self.start[who] + k * period + delays[k % SLOTS] / 1e6

    def covered(self, k):
        """Beacon k of the rear, by one of the neighbour's."""
        if not self.spike.open or self.does[self.code].get("weak"):
            return False
        t = self.sends("rear", k)
        near = round((t - self.start["near"]) / self.grid["near"][0])
        return near >= 0 and abs(self.sends("near", near) - t) < FRAME_US / 1e6

    def tune(self):
        """The two grids, as the code and the neighbour's switch have them."""
        d = self.does[self.code]
        ours = self.code == "on" and not d.get("dud")
        for who, on, more, crystal in (("rear", ours, self.plain, self.ppm),
                                       ("near", self.spike.offset, PLAIN_PPM,
                                        -self.spike.rate * 1e6 / stamps.SLOT_US)):
            delays = pattern(self.devices[who], TRANSMISSION) if on and not (
                who == "rear" and d.get("flat")) else stamps.FLAT
            fast = crystal + (0.0 if on else more)
            self.grid[who] = (stamps.SLOT_US * (1 - fast * 1e-6) / 1e6, delays)

    def now(self):
        return self.t

    def sleep(self, s):
        self.pass_time(max(0.0, s))

    def pass_time(self, s):
        self.t += s
        while self.sends("rear", self.slot) < self.t:
            self.beacons += not self.covered(self.slot) and self.rng.random() < 0.95
            self.slot += 1
        self.spike.tx += s * SLOTS_S * self.spike.open
        for w in self.shown:
            self.shown[w][0] += s * DISPLAY_S * 0.99
        for item in [d for d in self.due if d[0] <= self.t]:
            self.due.remove(item)
            self.shift[item[1]] = item[0]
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
                self.clock.pop(b, None)
                flashed.append(b)
        self.code, self.radio = code, radio
        if flashed:
            self.start["rear"], self.slot = self.t, 0
        self.tune()
        self.spike.stuck = False
        self.near_setup(code == "on")
        self.watched = 0
        return flashed

    def labels(self):
        return {b: self.wrong.get(b, (*self.runs[b], self.commit)) for b in BOARDS}

    def uptime(self, board):
        self.pass_time(0.004)
        return None if self.does[self.code].get("gone") == board else 1000 * (
            self.t - self.born[board])

    def look(self, who):
        self.pass_time(self.does[self.code].get("read", 0.008))
        if self.rng.random() < self.does[self.code].get("dumb", 0):
            return None
        g = self.gears[who]
        return {"gear": g[0], "count": g[1], "requested": 255, "moving": False, "shifts": g[2],
                "refused": g[3]}

    def heard(self):
        self.pass_time(0.004)
        return self.beacons

    def lever_presses(self):
        return self.pressed

    def ask(self, board, line, limit=1.0, read=None):
        if board in ANSWER_S:
            self.pass_time(0.001)
            said = self.pushed(line) if board == "lever" else self.last_shift(board)
            self.pass_time(ANSWER_S[board] + self.rng.uniform(0, 0.002))
            self.shell[board].at = self.t
            self.pass_time(0.002)
            return said
        self.pass_time(0.02)
        said = self.spike.says(line)
        if line == "act master on":
            self.start["near"] = self.t + 0.003
        self.tune()
        return f"{line}\r\n{said}\r\nnear.x.{self.commit}:~$ "

    def advertises(self, who):
        return self.radio == "m" and not self.does[self.code].get("silent")

    def displays(self):
        return {w: (int(v[0]), v[1]) for w, v in self.shown.items()}

    def ready(self):
        return True

    def watch(self):
        self.pass_time(0.2)
        self.watched += 1           # 1: the warm-up, 2: the first segment
        self.spike.stuck = self.watched > 1 and bool(self.does[self.code].get("stuck"))

    def scan(self, seconds):
        """The stick hears the first of two frames that are close together, sometimes with the
        time of the second (offset_stamps.WRONG_LATE_US), stamps to a tick, and in a `blind`
        run it sees what it should."""
        begin, k = self.t, self.slot
        self.pass_time(seconds)
        out = {"rear": [], "near": []}
        true, d = dict(self.grid), self.does[self.code]
        for who in out:
            period = self.grid[who][0]
            if d.get("blind"):
                self.grid[who] = (period, pattern(self.devices[who], TRANSMISSION))
        k = {"rear": k, "near": max(0, math.ceil((begin - self.start["near"]) /
                                                 self.grid["near"][0]))}
        sent = []
        for who in out:
            while (who == "rear" or self.spike.open) and self.sends(who, k[who]) < self.t:
                sent.append((self.sends(who, k[who]), who))
                k[who] += 1
        sent.sort()
        last = (0.0, None)
        for t, who in sent:
            apart = t - last[0]
            if last[1] and apart < (450e-6 if self.rng.random() < 0.3 else 560e-6):
                if apart > 450e-6 and self.rng.random() < 0.5 and out[last[1]]:
                    out[last[1]][-1] = round(t * 32768)
                continue
            last = (t, who)
            if self.rng.random() < 0.98:
                out[who].append(round((t + self.rng.gauss(0, 12e-6)) * 32768))
        self.grid = true
        return out

    def clock_of(self, board, t):
        return round(1000 * (t - self.born[board]))

    def last_shift(self, who):
        if self.does[self.code].get("timeless") or who not in self.shift:
            return "no shift yet"
        return (f"began {self.clock_of(who, self.shift[who])} now {self.clock_of(who, self.t)} ms")

    def pushed(self, line):
        """`rm press`: a press waits for the rear's next beacon, 0 to 9 ms."""
        c, d, at = int(line.split()[2]), self.does[self.code], self.t
        said = f"control {c} pressed for 80 ms, now {self.clock_of('lever', at)} ms"
        if d.get("mute"):
            return said
        self.pressed += 1
        if self.rng.random() < d.get("restart", 0):
            self.born[d.get("board", "rear")] = self.t
        who = "rear" if c < 2 else "front"
        k = self.slot
        while self.covered(k) and self.sends("rear", k) < at + 1:
            k += 1
        waits = self.sends("rear", k) - at
        if waits > 1 or self.rng.random() < d.get("lose", 0):
            return said
        ms = FIRST_MS[who] + 1000 * waits + d.get("slow", 0)
        if self.rng.random() < d.get("late", 0):
            ms += 500
        for i in range(2 if self.rng.random() < d.get("twice", 0) else 1):
            self.due.append((at + ms / 1000 + 0.2 * i, who, 1 if c % 2 == 0 else -1))
        return said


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


BENCH = -111.6          # us a second: how the two boards slid with the new code (2026-12-26)


def invented_rows(rng, off, on, seed=1):
    """The rows of a whole run, made without boards. The numbers are guesses from the runs of
    2026-12-16 to 12-23: a press waits for a beacon and for one more with each lost frame (5 %);
    one in 50 is held up by up to 0.2 s; a forwarded one takes about 125 ms; every flash moves
    the times by 0.5 ms rms. The two boards' own time to answer (ANSWER_S) takes 4 ms from each.

    Beside the neighbour the two grids slide past each other by `rate` microseconds a second:
    by BENCH with either code, as the two boards of 2026-12-26 did. While they lie on one another, every
    beacon is covered if both are even: a press waits for the end of that, or is given up after
    0.95 s. With a `pattern` on either side only those beacons are covered where the two delays
    are alike, 29 % at most. `fault`: what the proof on the air says. `kill`: the chance that a
    covered beacon is lost.

    `lost`, `late`, `twice`, `front_lost`: chances for any press; `slow`: ms more;
    `slow_mpsl`: ms more on that radio; `tail`: of the presses, 20 ms later; `miss`: of a
    display's frames, and 0.1 more in a segment of ten; `track`: losses of track a segment."""
    base = {"rate": BENCH, "kill": 1.0, "fault": None, "lost": 0.002, "front_lost": 0.003,
            "late": 0.002, "twice": 0.0, "tail": 0.0, "slow": 0.0, "miss": 0.02,
            "track": 0.01, "loss": 0.05}
    rows = []
    for n, (radio, code) in enumerate(ORDER):
        w = {**base, "pattern": code == "on", **(off if code == "off" else on)}
        w["slow"] += w.get("slow_mpsl", 0) if radio == "m" else 0
        shift = rng.gauss(0, 0.5)
        labels = {b: f"{code}.{radio}.00000000" for b in ("rear", "front")}
        labels.update(lever=f"{code}.x.00000000", near="near.x.00000000")
        rows.append({"row": "block", "block": n, "code": code, "radio": radio, "seed": seed,
                     "version": VERSION, "at": 300.0 * n, "commit": "00000000", "labels": labels})
        rows.append({"row": "air", "block": n, "slide": w["rate"], "boards": {
            b: {"fault": w["fault"] if b == "rear" else None, "said": "", "ppm": 0.0}
            for b in ("rear", "near")}})
        for i, seg in enumerate(plan_of(seed, n)):
            place, meets = invented_place(rng, w, seg) if seg["near"] else (None, None)
            presses, deafs, lain = [], [], 0.0
            for j, (t, who, _) in enumerate(seg["presses"]):
                held, lies = 0.0, 0.0
                if place:
                    x = stamps.wrap(place["phase"] + place["rate"] * t)
                    if w["pattern"]:
                        lies = max(0.0, 2 * FRAME_US / 1000 * (1 - abs(x) / 1000))
                        while rng.random() < lies * w["kill"]:
                            held += 8.33
                    elif abs(x) < FRAME_US and rng.random() < w["kill"]:
                        lies = 1.0
                        held = 1000 * (FRAME_US - (x if w["rate"] > 0 else -x)) / abs(w["rate"])
                lain += lies * 1.4
                deafs.append(lies)
                p = {"who": who, "ran": 1, "other": 0, "ms": None, "slip": 1.0, "invalid": None}
                presses.append(p)
                if j == meets:
                    p["met"] = True
                if held > 950 or rng.random() < w["lost"] + (who == "front") * w["front_lost"]:
                    p["ran"] = 0
                    continue
                p["ran"] += rng.random() < w["twice"]
                ms = FIRST_MS["rear"] + shift + w["slow"] + rng.uniform(0, 8.33) + held
                while rng.random() < w["loss"]:
                    ms += 8.33
                ms += rng.uniform(20, 200) if rng.random() < 0.02 else 0
                ms += 20 if w["tail"] and rng.random() < w["tail"] else 0
                ms += rng.uniform(100, 600) if rng.random() < w["late"] else 0
                ms += 95 + rng.expovariate(1 / 25) if who == "front" else 0
                ms += rng.uniform(-1, 1) + 1000 * (ANSWER_S[who] - ANSWER_S["lever"])  # the clocks
                p["ms"], p["invalid"] = ms_between(0.0, ms / 1000)
            frames = round(seg["length"] * DISPLAY_S)
            # One beacon in 30, always the same: with a pattern it is covered all that time or
            # not at all. The front's lies elsewhere in the slot.
            out = {"rear": lain if not w["pattern"] else
                   place is not None and rng.random() < 0.2 * w["kill"] and min(
                       10.0, 288 / abs(w["rate"])),
                   "front": 0.0}
            rows.append({
                "row": "segment", "block": n, "seg": i, "code": code, "radio": radio,
                "near": seg["near"], "place": place, "presses": presses, "restart": [],
                "invalid": None,
                "covered": [[round(168 * min(1.0, max(0.0, rng.gauss(0.9 * (1 - x) + 0.05 * x,
                                                                      0.05)))), 168] for x in deafs],
                "displays": {who: [max(0, frames - missed(rng, frames, w["miss"] + 0.1 * (rng.random() < 0.1)) -
                                       round(out[who] * DISPLAY_S)), frames,
                                   int(rng.random() < w["track"] / 2) + (out[who] > 2.2)]
                             for who in PRESSES},
                "seconds": seg["length"]})
        rows.append({"row": "end", "block": n})
    return rows


def invented_place(rng, w, seg):
    """As Runner.approach finds it, and the press that meets the neighbour."""
    times = [p[0] for p in seg["presses"]]
    for tries in range(1, TRIES + 1):
        at = rng.uniform(-0.5, 0.5) * stamps.SLOT_US
        if abs(at) < stamps.CLOSE_US:
            continue                    # the stick cannot tell
        first = stamps.wrap(at + w["rate"] * (SETTLE_S + SCAN_S / 2))
        meets = stamps.meeting(first, w["rate"], times, LEFT_S)
        if meets is not None:
            return {"phase": first, "rate": w["rate"], "tries": tries}, meets
    return None, None


_plans = {}


def plan_of(seed, n):
    if (seed, n) not in _plans:
        _plans[seed, n] = block_plan(seed, n)
    return _plans[seed, n]


OLD = {}
SEEN = "it does not send the pattern of its number"
FLAT = {"pattern": False}
CASES = [   # what, old, new, the limit it breaks (or None)
    ("good: the offset ends the collisions", OLD, {}, None),
    ("good, the old code's grids slide by 60", {"rate": -60.0}, {}, None),
    ("good, the new code's slide by 60", OLD, {"rate": -60.0}, None),
    ("good, 15 % of the frames lost", {"loss": 0.15}, {"loss": 0.15}, None),
    ("good, 0.5 ms later, the offset's mean", OLD, {"slow": 0.5}, None),
    ("good, 1 ms later, the offset's most", OLD, {"slow": 1.0}, None),
    ("our offset does nothing, the neighbour's works", OLD, {"rate": 8.5, "fault": SEEN}, None),
    ("the same, if nobody had looked on the air", OLD, {"rate": 8.5}, None),
    ("the offset changes only the rate, of both", OLD, {**FLAT, "fault": SEEN}, None),
    ("the same, not looked", OLD, FLAT, None),
    ("the same, not looked: the new code's slide by 60", OLD, {**FLAT, "rate": -60.0}, None),
    ("the same, not looked: by 200", OLD, {**FLAT, "rate": -200.0}, None),
    ("the neighbour is too weak to cover the rear", {"kill": 0.0}, {"kill": 0.0}, None),
    ("equal codes, 1 press in 1000 doubled by both", {"twice": 0.001}, {"twice": 0.001}, None),
    ("the new code loses 1 % more", OLD, {"lost": 0.012}, "lost"),
    ("the new code loses 3 % more", OLD, {"lost": 0.032}, "lost"),
    ("the new code loses 5 % more", OLD, {"lost": 0.052}, "lost"),
    ("the new code loses 8 % of the forwarded", OLD, {"front_lost": 0.08}, "forwarded"),
    ("the new code doubles 1 %", OLD, {"twice": 0.01}, "doubled"),
    ("4 ms later", OLD, {"slow": 4.0}, "p95"),
    ("6 ms later", OLD, {"slow": 6.0}, "p95"),
    ("one press in ten 20 ms later", OLD, {"tail": 0.1}, "p95"),
    ("one beacon later (8.3 ms)", OLD, {"slow": 8.33}, "p95"),
    ("one beacon later on one radio of the two", OLD, {"slow_mpsl": 8.33}, "p95"),
    ("4 % of the presses 0.1 to 0.6 s late", OLD, {"late": 0.042}, "late"),
    ("displays miss 1 point more", OLD, {"miss": 0.03}, "missed"),
    ("displays miss 3 points more", OLD, {"miss": 0.05}, "missed"),
    ("displays lose track in one segment of five", OLD, {"track": 0.2}, "track"),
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
                if row["row"] not in ("block", "air", "segment", "end", "stopped"):
                    raise ValueError(row["row"])
            except (ValueError, KeyError, TypeError) as exc:
                raise ValueError(f"line {n} is damaged: {exc}") from None
            rows.append(row)
    return rows


DRY = [     # what, old, new, the exit code that is right
    ("the offset ends the collisions", None, None, 0),
    ("our offset does nothing", None, {"dud": True}, 2),
    ("our offset changes only the rate", None, {"flat": True}, 2),
    ("the neighbour does not cover the rear", {"weak": True}, {"weak": True}, 2),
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
    if args.trial and rows:
        raise Stop(f"a trial needs a new file, and {path} exists")
    n = next_block(rows)
    todo = TRIAL if args.trial else range(n, min(len(ORDER), n + (args.blocks or len(ORDER))))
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
            for k in todo:
                runner.block(k, seed)
        except (Stop, OSError, KeyboardInterrupt, subprocess.TimeoutExpired) as exc:
            put(stopped(exc, k, runner))
            raise
        finally:
            try:
                rig.neighbour(False)            # nothing stays on the air behind us
            except (Stop, OSError, KeyError):
                pass
    if args.trial:
        print("the trial is over, and never counts: start the run in another file")
        return 0
    left = len(ORDER) - next_block(load(path))
    print(f"{left} blocks left" if left else "all blocks are there: judge the file")
    return 2 if left else 0


class NearRig(Rig):
    """The neighbour's board alone."""
    boards = ("near",)

    def __init__(self, args):
        self.args, self.shell, self.ran, self.clock = args, {}, {}, {}
        self.log = open(args.out, "ab")
        self.devices = {"near": NEAR_DEVICE}
        self.stick = Stick(args.stick, self.devices)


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
    for on in (False, True):
        rig.near_setup(on)
        took = rig.neighbour(True)
        fault, _, text = stamps.judge(rig.scan(AIR_S)["near"], NEAR_DEVICE, TRANSMISSION, on)
        check(f"on the air, offset {'on' if on else 'off'}: {text}" + (f", {fault}" if fault
                                                                     else ""), took and not fault)
    rig.near_setup()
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
    some = r.add_mutually_exclusive_group()
    some.add_argument("--blocks", type=int, help="stop after so many")
    some.add_argument("--trial", action="store_true",
                      help="three blocks that never count: old, new, and new beside Bluetooth")
    r.add_argument("--seed", type=int)
    r.add_argument("--out", required=True)
    n = sub.add_parser("near", help="the neighbour's board alone: does it obey?")
    n.add_argument("--near-port", required=True)
    n.add_argument("--stick", default="006", help="the USB serial number of the Garmin stick")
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
