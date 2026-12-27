#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Two levers pressed at the same moment, on the bench: the lever's old retry against the
new one (apps/remote/src/rm_link.c).

The boards: a rear gear changer (apps/equipment, `eq` shell) and two levers paired with it
(apps/remote, shift_lever_four_button.conf, `rm` shell). Lever A presses control 0
(harder), lever B control 1 (easier), so the gear and the shift counter together say which
press ran.

    two_lever_bench.py run --code old --a COM3 --b COM4 --gear COM5 --out r.jsonl
    two_lever_bench.py judge r.jsonl
    two_lever_bench.py dry            # invented boards, no port is opened

`run` makes one block: 50 pairs, 0 to 10 ms apart at random, and 25 lone presses of each
lever, about 4 minutes. The images are changed between blocks, in the order of BLOCKS:
twelve blocks, a little over an hour with the changes. A block is refused when a lever
does not run the code that `--code` names. One that broke off is left out by `judge`, and
is made again before the next.

`--code quiet` is the new code with CONFIG_REMOTE_QUIET_LEVER (off as shipped). It takes the
place of `new` in the order, in a file of its own with its own `old` blocks.

The limits were fixed before the first run (below, LIMITS). `judge` exits with 0 when all
are met, 1 when one is not, 2 when too little was measured to say, and 3 when no limit is
broken but the bench did not show that the new code loses fewer presses."""

from __future__ import annotations

import argparse
import itertools
import json
import math
import random
import re
import sys
import time

# ── Fixed before the first run ───────────────────────────────────────────────

BLOCKS = ["old", "new", "new", "old", "old", "new", "new", "old", "old", "new", "new",
          "old"]
PAIRS = 300            # of each code
BLOCK_PAIRS = 50
LONE = 150             # presses of each lever alone, of each code
BLOCK_LONE = 25
PAIR_S = 1800          # the two blocks of a pair start within this time
MAX_INVALID = 0.05     # of the pairs, and of the lone presses, of each code
LONE_MS = 1.0          # the margin of limit 4
LONE_P = 0.05          # ... and how rare the difference must be without any cause
BEACON_MS = 8.33       # awake. A lever can only be late by whole beacons
FEWER_P = 0.05         # limit 1: how rare so many fewer lost presses must be by chance
MORE_P = 0.01          # ... and so many more
FALSE_SIGNS = 0.02     # limit 5, of the presses that ran
LATE = 0.05            # limits 6 and 7, of the presses that ran
PAIR_LATE_MS = 150.0   # limit 6, after the P95 of the old code's lone presses that lost
LONE_LATE_MS = 50.0    # no frame; limit 7, after the same
RETRY_BEACONS = 2      # ... and for each lost frame: slot 1 lets one beacon pass by design
MORE_FRAMES = 0.10     # limit 7: so many more of the lone presses may lose a frame
LIMITS = [
    "fewer presses lost with the new code than with the old, by more than chance",
    "no press runs twice with the new code",
    "every press that did not run is shown by its lever (new code)",
    "a lone press that lost no frame is no slower: no P50 or P95 of a lever over 1 ms above "
    "the old code by more than chance",
    "at most 2 % of the presses that ran are shown as failed (new code; pairs, and lone)",
    "at most 5 % of the pair presses of a lever run over 150 ms later than 95 % of its lone "
    "presses, or without a time (new code)",
    "a lone press pays for a lost frame with its retry only: at most 5 % run over 50 ms + 2 "
    "beacons a lost frame late, and at most 10 points more of them lose one than with the old",
    "no board restarts while the levers run the new code",
]
# Limits 1 to 4 are the plan's. Changed since: 1 and 4 must be more than chance, and 5 to 8
# are new (reviews of 2026-12-26: a code that broke them passed).
#
# 1. Two equal codes that both lose 5 % passed "fewer lost" in half the runs. Now a run
#    passes it when so few of the lost presses fall to the new code in at most 5 % of the ways
#    to deal the rows out to the two codes; fails it when the new code loses more, in pairs or
#    alone, and that comes in at most 1 % of the ways; and is NOT SHOWN in between. So it is
#    when neither code loses a press: then the levers did not meet, or their signals differ,
#    and the retry was not tested. A new code that loses 10 % where the old loses 5 % fails in
#    about three runs of four and is NOT SHOWN in the fourth.
# 4. The time of a press depends on where in a beacon it falls, so the P50 and P95 of two
#    equal codes differ by more than 1 ms in most runs: a bare 1 ms fails nearly always. So it
#    must also be more than chance: the four differences are taken in each of the six pairs of
#    neighbouring blocks, the mean of each over its spread, and the largest of the four must
#    be rare among the 64 ways to swap the names old and new inside the pairs.
# 5. The rider who sees the sign presses again, and is one gear too far. The old code gives
#    no sign of a press that a lever thinks delivered, so any such sign is a new fault. In simulation a
#    lever that hears its answers shows 0 to 0.4 % of them awake and out of standby in slots 0
#    and 1, up to 10 % loss (1.4 % in the worst pair of slots); levers that spoil each other's
#    answers show 65 to 100 %. 2 % is 12 of 600: above the first, and below what a rider would
#    notice as a pattern.
# 6. The time is not compared with the old code's pairs, whose late presses are lost and have
#    no time. When the gear changer hears only the stronger lever, the other press runs with
#    its *released*, 80 ms later: with four retries of slot 1 that is under 150 ms.
# 7. A lone press that lost a frame used to be left out: a code that lost frames could be as
#    late as it liked. The room loses frames too, so 10 points more are allowed.
# 8. Such a row says nothing about the presses, and a few invalid rows are allowed: so a crash
#    passed. It is counted in every row of the file, also those of a block that broke off. A
#    lever that restarts between two rows is not seen.
# `simulate` shows how often each limit fails for good codes and for bad ones.

SETTLE_S = 2.0         # after a press: a press is answered or given up by then
LEVERS = ("a", "b")
ENDINGS = ("confirmed", "unconfirmed", "given_up", "refused")
SHOWN = ENDINGS[1:]    # the rider sees these

# ── What the shells print ────────────────────────────────────────────────────

GEAR = re.compile(r"gear (\d+) of (\d+), requested (\d+)( moving)?, mode \d+.*?"
                  r"shifts (\d+),")
INPUTS = re.compile(r"inputs: presses (\d+) frames (\d+) failed (\d+) expired (\d+)")
ENDS = re.compile(r"presses: (\d+) confirmed, (\d+) unconfirmed, (\d+) given up"
                  r"(?:, (\d+) refused)?")
SESSION = re.compile(r"session ([0-9a-f]{8})\b")


def read_gear(text):
    m = GEAR.search(text)
    if m is None:
        return None
    return {"gear": int(m[1]), "count": int(m[2]), "requested": int(m[3]),
            "moving": m[4] is not None, "shifts": int(m[5])}


def read_lever(text):
    """The counts of `rm status`. The old code has no `presses:` line, and a build from
    between the two has one without *refused*."""
    m = INPUTS.search(text)
    if m is None:
        return None
    out = dict(zip(("presses", "frames", "failed", "expired"), map(int, m.groups())))
    m = ENDS.search(text)
    out["code"] = "old" if m is None else "new" if m[4] is not None else "between"
    if out["code"] == "new":
        out.update(zip(ENDINGS, map(int, m.groups())))
        if "quiet lever:" in text:
            out["code"] = "quiet"
    return out


# ── One row ──────────────────────────────────────────────────────────────────

RESTARTED = " restarted"


def ran(before, after):
    """(steps harder, steps easier) between two readings at rest, or None when the gear
    and the counter (4 bits) do not fit."""
    if after["moving"] or before["moving"]:
        return None
    n = (after["shifts"] - before["shifts"]) & 15
    d = after["gear"] - before["gear"]
    if (n + d) % 2 or abs(d) > n:
        return None
    return (n + d) // 2, (n - d) // 2


def seen(before, now):
    """Which presses the gear changer has taken so far, from one reading under way."""
    target = now["requested"] if now["requested"] != 255 else now["gear"]
    d = target - before["gear"]
    if d > 0:
        return {"a"}
    if d < 0:
        return {"b"}
    if now["moving"] or now["shifts"] != before["shifts"]:
        return {"a", "b"}
    return set()


def make_row(kind, code, pressed, before, after, was, now, times, gap_ms=None,
             sessions=(0, 0)):
    """`pressed`: the levers pressed. `was`, `now`: their counts around it. `sessions`: the
    gear changer's before and after, a new one after each restart; None is one not read."""
    row = {"row": kind, "code": code, "pressed": "".join(pressed), "gap_ms": gap_ms}
    steps = ran(before, after) if before and after else None
    why = None
    if steps is None:
        why = "the gear could not be read"
    if None in sessions:
        why = "the gear changer: no answer to `eq status`"      # the next row tells a restart
    elif sessions[0] != sessions[1]:
        why = "the gear changer" + RESTARTED
    for k in pressed:
        if was.get(k) is None or now.get(k) is None:
            why = f"lever {k}: no counts"
        elif was[k]["code"] != code or now[k]["code"] != code:
            why = f"lever {k} does not run the {code} code"
        elif now[k]["presses"] < was[k]["presses"]:
            why = f"lever {k}" + RESTARTED
        elif now[k]["presses"] - was[k]["presses"] != 1:
            why = f"lever {k} did not press once"
    if why is None and any(steps["ab".index(k)] for k in LEVERS if k not in pressed):
        why = "a lever shifted that was not pressed"
    row["invalid"] = why
    if why is not None:
        return row
    for k in pressed:
        d = {f: now[k][f] - was[k][f] for f in was[k] if f != "code"}
        row[k] = {
            "ran": steps["ab".index(k)],
            "expired": int(d["expired"] > 0),
            "failed": d["failed"],
            **{f: d.get(f, 0) for f in SHOWN},
            "ms": times.get(k),
        }
    return row


# ── The judgement ────────────────────────────────────────────────────────────

def percentile(values, p):
    v = sorted(values)
    return v[max(0, -(-len(v) * p // 100) - 1)] if v else None


def tally(rows, kind, code, lever):
    use = [r[lever] for r in rows if r["row"] == kind and r["code"] == code and
           not r["invalid"] and lever in r["pressed"]]
    ms = [u["ms"] for u in use if u["ran"] and u["ms"] is not None]
    clean = clean_ms(rows, kind, code, lever)
    shown = [sum(u[f] for f in SHOWN) for u in use]
    return {
        "presses": len(use),
        "executed": sum(u["ran"] > 0 for u in use),
        "doubled": sum(u["ran"] > 1 for u in use),
        "lost": sum(u["ran"] == 0 for u in use),
        "expired": sum(u["expired"] for u in use),
        **{f: sum(u[f] for u in use) for f in SHOWN},
        "not_shown": sum(u["ran"] == 0 and s == 0 for u, s in zip(use, shown)),
        "shown_but_ran": sum(u["ran"] > 0 and s > 0 for u, s in zip(use, shown)),
        "timed": len(ms), "p50": percentile(ms, 50), "p95": percentile(ms, 95),
        "clean": len(clean), "clean_p50": percentile(clean, 50),
        "clean_p95": percentile(clean, 95),
    }


def clean_ms(rows, kind, code, lever):
    """The times of the presses that ran and lost no frame."""
    return [r[lever]["ms"] for r in rows if r["row"] == kind and r["code"] == code and
            not r["invalid"] and lever in r["pressed"] and r[lever]["ran"] and
            r[lever]["ms"] is not None and r[lever]["failed"] == 0]


def chance_of_fewer(old, new):
    """How often so few of the lost presses, or fewer, fall to the new code when the rows are
    dealt out to the two codes at random. `old`, `new`: the presses lost in each row (0-2).
    Both presses of a pair are often lost together, so rows are dealt and not presses."""
    every = old + new
    ones, twos = every.count(1), every.count(2)
    none = len(every) - ones - twos

    def ways(n, k):
        return math.lgamma(n + 1) - math.lgamma(k + 1) - math.lgamma(n - k + 1)

    total, p = ways(len(every), len(new)), 0.0
    for two in range(min(twos, sum(new) // 2) + 1):
        for one in range(min(ones, sum(new) - 2 * two) + 1):
            rest = len(new) - one - two
            if 0 <= rest <= none:
                p += math.exp(ways(ones, one) + ways(twos, two) + ways(none, rest) - total)
    return min(p, 1.0)


def lost_rows(rows, kind, code):
    return [sum(r[k]["ran"] == 0 for k in r["pressed"]) for r in rows
            if r["row"] == kind and r["code"] == code and not r["invalid"]]


def fewer_lost(rows):
    """(PASS, FAIL or NOT SHOWN, the chance of so few with the new code in pairs)"""
    pair = [lost_rows(rows, "pair", c) for c in ("old", "new")]
    lone = [lost_rows(rows, "lone", c) for c in ("old", "new")]
    p = chance_of_fewer(*pair)
    if min(chance_of_fewer(new, old) for old, new in (pair, lone)) <= MORE_P:
        return "FAIL", p
    return ("PASS" if sum(pair[0]) and p <= FEWER_P else "NOT SHOWN"), p


def late_presses(rows, kind, lever):
    """(late, ran) with the new code. A press that ran and has no time is late."""
    base = percentile(clean_ms(rows, "lone", "old", lever), 95)
    late = ran = 0
    for u in (r[lever] for r in rows if r["row"] == kind and r["code"] == "new" and
              not r["invalid"] and lever in r["pressed"] and r[lever]["ran"]):
        # at most the four tries that fit under PAIR_LATE_MS: `failed` counts the frames
        # after the press too
        room = PAIR_LATE_MS if kind == "pair" else (
            LONE_LATE_MS + RETRY_BEACONS * BEACON_MS * min(u["failed"], 4))
        ran += 1
        late += u["ms"] is None or u["ms"] > base + room
    return late, ran


def frames_lost(rows, code):
    """For each lone press, 1 when it lost a frame."""
    return [int(r[r["pressed"]]["failed"] > 0) for r in rows if r["row"] == "lone" and
            r["code"] == code and not r["invalid"]]


def split(rows):
    """(blocks, what was left out). A block is what one `run` wrote, in the order of the
    file. One with fewer rows than BLOCK_PAIRS and BLOCK_LONE broke off and does not
    count. A shift that came after a row was over ("late") spoils that row."""
    blocks, notes = [], []
    for _, g in itertools.groupby(rows, key=lambda r: r["block"]):
        block = []
        for r in g:
            if r["row"] != "late":
                block.append(r)
            elif block:
                block[-1] = {**block[-1], "invalid": "a shift came after it was over"}
        n = {what: sum(r["row"] == kind and what in (kind, r["pressed"]) for r in block)
             for kind, what in (("pair", "pair"), ("lone", "a"), ("lone", "b"))}
        if n["pair"] < BLOCK_PAIRS or min(n["a"], n["b"]) < BLOCK_LONE:
            notes.append(f"left out: a block of {len(block)} rows that broke off")
        else:
            blocks.append(block)
    return blocks, notes


def differences(pairs):
    """New less old, of (old times, new times) by lever and pair of blocks: P50 and P95 of
    each lever over all blocks."""
    out = []
    for lever in pairs:
        old = [x for p in lever for x in p[0]]
        new = [x for p in lever for x in p[1]]
        out += [percentile(new, q) - percentile(old, q) for q in (50, 95)]
    return out


def slower(pairs):
    """(whether the last limit fails, the four differences, the chance of the largest)"""
    each = [[percentile(new, q) - percentile(old, q) for old, new in lever]
            for lever in pairs for q in (50, 95)]
    # The spread is the same for every way. 0.3 ms: no more is made of the PC's clock.
    spread = [sum(d * d for d in ds) ** 0.5 + 0.3 * len(ds) for ds in each]
    ways = [max(sum(s * d for s, d in zip(way, ds)) / w for ds, w in zip(each, spread))
            for way in itertools.product((1, -1), repeat=len(pairs[0]))]
    p = sum(w >= ways[0] - 1e-9 for w in ways) / len(ways)
    real = differences(pairs)
    return max(real) > LONE_MS and p <= LONE_P, real, p


def one_beacon_shows(pairs):
    """Whether these times are steady enough: with their differences taken out and one
    beacon put on the new code's presses of one lever, the limit must fail."""
    d = differences(pairs)
    level = [[(old, [x - d[2 * i] for x in new]) for old, new in lever]
             for i, lever in enumerate(pairs)]
    return all(slower([[(old, [x + BEACON_MS * (i == k) for x in new]) for old, new in lever]
                       for i, lever in enumerate(level)])[0] for k in range(len(level)))


def lone_pairs(blocks):
    """Old and new times by lever and pair of neighbouring blocks."""
    by_code = [sorted(two, key=lambda b: b[0]["code"] == "new")
               for two in zip(blocks[::2], blocks[1::2])]
    return [[tuple(clean_ms(b, "lone", b[0]["code"], k) for b in two) for two in by_code]
            for k in LEVERS]


def not_measured(rows, blocks):
    """What is missing before anything can be said."""
    out = []
    order = [b[0]["code"] for b in blocks]
    if order != BLOCKS or any(len({r["code"] for r in b}) != 1 for b in blocks):
        out.append("the blocks are not in the order " + " ".join(BLOCKS) + ", but " +
                   (" ".join(order) or "none"))
    starts = [b[0]["block"] for b in blocks]
    if any(b <= a for a, b in zip(starts, starts[1:])):
        out.append("the blocks are not in the order of their time")
    if any(b - a > PAIR_S for a, b in zip(starts[::2], starts[1::2])):
        out.append(f"two blocks that are compared started over {PAIR_S // 60} minutes apart")
    for code in ("old", "new"):
        for kind, want in (("pair", PAIRS), ("lone", 2 * LONE)):
            mine = [r for r in rows if r["row"] == kind and r["code"] == code]
            bad = sum(r["invalid"] is not None for r in mine)
            if len(mine) < want:
                out.append(f"{code}: {len(mine)} of {want} {kind} rows")
            if bad > MAX_INVALID * len(mine):
                out.append(f"{code}: {bad} of {len(mine)} {kind} rows are invalid")
        for lever in LEVERS:
            t = tally(rows, "lone", code, lever)
            if t["timed"] < (1 - MAX_INVALID) * t["executed"] or t["presses"] < LONE * (
                    1 - MAX_INVALID):
                out.append(f"{code}: lever {lever} has {t['timed']} timed lone presses")
    if not out:
        pairs = lone_pairs(blocks)
        if not all(p[0] and p[1] for lever in pairs for p in lever):
            out.append("a block has no lone press that lost no frame")
        elif not one_beacon_shows(pairs):
            out.append("the times scatter too much to see one beacon of delay")
    return out


def judge(rows):
    """(exit code, lines)"""
    codes = {r["code"] for r in rows}
    if "quiet" in codes and "new" not in codes:
        rows = [{**r, "code": "new" if r["code"] == "quiet" else r["code"]} for r in rows]
    restarts = sum(r["code"] == "new" and (r.get("invalid") or "").endswith(RESTARTED)
                   for r in rows)
    blocks, lines = split(rows)
    if "quiet" in codes and "new" not in codes:
        lines.append("\"new\" is the new code with CONFIG_REMOTE_QUIET_LEVER")
    late = [r for r in rows if r["row"] == "late" and r["code"] == "new" and
            r["block"] in {b[0]["block"] for b in blocks}]
    rows = [r for b in blocks for r in b]
    for why in sorted({r["invalid"] for r in rows if r["invalid"]}):
        lines.append(f"invalid: {sum(r['invalid'] == why for r in rows)} rows, {why}")
    t = {(kind, code, k): tally(rows, kind, code, k)
         for kind in ("pair", "lone") for code in ("old", "new") for k in LEVERS}
    for (kind, code, k), v in t.items():
        lines.append(f"{kind} {code} lever {k}: " +
                     ", ".join(f"{n} {'-' if x is None else x}" for n, x in v.items()))
    missing = not_measured(rows, blocks)
    if missing:
        lines += ["NOT MEASURED: " + m for m in missing]
        return (1, lines + ["FAIL: " + LIMITS[7]]) if restarts else (2, lines)

    def total(kind, code, field):
        return sum(t[kind, code, k][field] for k in LEVERS)

    def rate(code):
        return total("pair", code, "lost") / total("pair", code, "presses")

    is_slower, diff, chance = slower(lone_pairs(blocks))
    fewer, by_chance = fewer_lost(rows)
    false = {kind: total(kind, "new", "shown_but_ran") / max(1, total(kind, "new", "executed"))
             for kind in ("pair", "lone")}
    late_by = {(kind, k): late_presses(rows, kind, k) for kind in ("pair", "lone")
               for k in LEVERS}

    def in_time(kind):
        return all(n <= LATE * ran for (what, _), (n, ran) in late_by.items() if what == kind)

    frames = [frames_lost(rows, c) for c in ("old", "new")]
    share = [sum(f) / len(f) for f in frames]
    more_frames = (share[1] - share[0] > MORE_FRAMES and
                   chance_of_fewer(frames[1], frames[0]) <= MORE_P)

    def met(ok):
        return "PASS" if ok else "FAIL"

    results = [
        fewer,
        met(total("pair", "new", "doubled") + total("lone", "new", "doubled") +
            len(late) == 0),
        met(total("pair", "new", "not_shown") + total("lone", "new", "not_shown") == 0),
        met(not is_slower),
        met(max(false.values()) <= FALSE_SIGNS),
        met(in_time("pair")),
        met(in_time("lone") and not more_frames),
        met(not restarts),
    ]
    lines += [f"{what}: {limit}" for what, limit in zip(results, LIMITS)]
    lines.append(f"so few lost by chance: {by_chance:.1%}")
    lines.append("ran and shown as failed: " +
                 ", ".join(f"{kind} {x:.1%}" for kind, x in false.items()))
    lines.append("late: " + ", ".join(f"{kind} {k} {n} of {ran}"
                                      for (kind, k), (n, ran) in late_by.items()))
    lines.append(f"lone presses that lost a frame: old {share[0]:.1%}, new {share[1]:.1%}")
    lines.append(f"lost: old {rate('old'):.1%}, new {rate('new'):.1%}")
    lines.append("lone and no frame lost, new less old: " +
                 ", ".join(f"{d:+.1f}" for d in diff) + " ms (a P50, P95, b P50, P95); "
                 f"{chance:.0%} of the swaps give as much")
    if late:
        lines.append(f"{len(late)} shifts of the new code came after their row was over: "
                     "counted as doubled")
    n = total("pair", "new", "unconfirmed")
    lines.append(f"unconfirmed with the new code: {n} of {total('pair', 'new', 'presses')} "
                 f"({n / total('pair', 'new', 'presses'):.1%})")
    return (1 if "FAIL" in results else 3 if "NOT SHOWN" in results else 0), lines


# ── The boards ───────────────────────────────────────────────────────────────

class Shell:
    """A Zephyr shell on a serial port."""

    PROMPT = b":~$ "

    def __init__(self, port):
        import serial  # only a real run needs it

        self.s = serial.Serial(port, 115200, timeout=0.002)
        self.s.dtr = True
        self.ask("")

    def write(self, line):
        self.s.write(line.encode() + b"\r\n")
        self.s.flush()

    def ask(self, line, limit=1.0):
        self.s.reset_input_buffer()
        self.write(line)
        got, end = b"", time.perf_counter() + limit
        while time.perf_counter() < end:
            got += self.s.read(max(1, self.s.in_waiting))
            body = got.split(b"\n", 1)[-1] if line else got
            if b"\n" in got and self.PROMPT in body:
                break
        return re.sub(r"\x1b\[[0-9;]*[A-Za-z]", "", got.decode("utf-8", "replace"))


def asked(read, times=3):
    """The first answer of up to `times` tries: a log line can cut one off."""
    for _ in range(times):
        got = read()
        if got is not None:
            return got
    return None


class Bench:
    """Three shells and the clock of this PC."""

    def __init__(self, a, b, gear):
        self.lever = {"a": Shell(a), "b": Shell(b)}
        self.gear_shell = Shell(gear)

    now = staticmethod(time.perf_counter)
    sleep = staticmethod(time.sleep)

    def gear(self):
        return read_gear(self.gear_shell.ask("eq gear"))

    def session(self):
        def read():
            m = SESSION.search(self.gear_shell.ask("eq status"))
            return m and m[1]
        return asked(read)

    def counts(self, k):
        return asked(lambda: read_lever(self.lever[k].ask("rm status")))

    def press(self, k):
        self.lever[k].write(f"rm press {'ab'.index(k)} 80")


def press_row(bench, kind, code, order, gap_ms, session=None):
    """Press the levers of `order`, `gap_ms` apart, and follow the gear changer. `session`: its
    last one known, so that a restart shows even when the row it came in could not read it.
    The row, the gear at its end, and the session to give to the next."""
    was = {k: bench.counts(k) for k in order}
    session = session or bench.session()
    before = bench.gear()
    at, times = {}, {}
    for n, k in enumerate(order):
        while n and bench.now() < at[order[0]] + gap_ms / 1000:
            bench.sleep(0)
        at[k] = bench.now()
        bench.press(k)
    end = at[order[0]] + SETTLE_S
    while bench.now() < end:
        g = bench.gear()
        t = bench.now()
        if g is not None and before is not None:
            for k in seen(before, g) - set(times):
                if k in at:
                    times[k] = round(1000 * (t - at[k]), 1)
        if len(times) == len(order):
            bench.sleep(max(0.0, end - bench.now()))
    after = bench.gear()
    now = {k: bench.counts(k) for k in order}
    end = bench.session()
    return make_row(kind, code, order, before, after, was, now, times, gap_ms,
                    (session, end)), after, end or session


def centre(bench):
    """Away from the end gears, where a press runs and nothing shifts."""
    for _ in range(12):
        g = bench.gear()
        if g is None or 3 <= g["gear"] <= g["count"] - 4:
            return
        bench.press("a" if g["gear"] < 3 else "b")
        bench.sleep(1.0)


def run_block(bench, code, pairs, lone, rng, put, block=0):
    for k in LEVERS:
        c = bench.counts(k)
        if c is None or c["code"] != code:
            raise SystemExit(f"lever {k}: " + ("no answer to `rm status`" if c is None else
                                               f"it runs the {c['code']} code"))
    g = bench.gear()
    if g is None or g["count"] < 8:
        raise SystemExit("the gear changer: no answer to `eq gear`, or under 8 gears")
    todo = ["pair"] * pairs + ["a", "b"] * lone
    rng.shuffle(todo)
    after = session = None
    for what in todo:
        g = bench.gear()
        if g is not None and after is not None and g["shifts"] != after["shifts"]:
            put({"block": block, "row": "late", "code": code})
        centre(bench)
        bench.sleep(rng.uniform(0.0, 0.1))      # any phase of the beacon
        if what == "pair":
            order = rng.sample(LEVERS, 2)
            row, after, session = press_row(bench, "pair", code, order,
                                            round(rng.uniform(0, 10), 2), session)
        else:
            row, after, session = press_row(bench, "lone", code, [what], None, session)
        put({"block": block, **row})


# ── Invented boards, for the dry run and the tests ───────────────────────────

class FakeBench:
    """Boards that behave as told: `lose`, `twice` and `hide` are chances for a press of a
    pair, `ms` the time of a press; `late` and `restart` are chances for a press to run
    after its row, and for the gear changer to restart during one. It tests this script and
    says nothing about a lever."""

    def __init__(self, code, rng, lose=0.0, twice=0.0, hide=0.0, ms=10.0, dead=None,
                 late=0.0, restart=0.0):
        self.code, self.rng = code, rng
        self.late, self.restart, self.id = late, restart, 1
        self.lose, self.twice, self.hide, self.ms, self.dead = lose, twice, hide, ms, dead
        self.t = 0.0
        self.g, self.shifts = 6, 14
        self.n = {k: dict(presses=0, frames=0, failed=0, expired=0,
                          **dict.fromkeys(ENDINGS, 0)) for k in LEVERS}
        self.due = []
        self.last = -9.0

    def now(self):
        return self.t

    def sleep(self, s):
        self.t += max(s, 0.0001)

    def _step(self):
        for item in sorted(self.due):
            if item[0] <= self.t:
                self.g += item[1]
                self.shifts = (self.shifts + 1) & 15
                self.due.remove(item)

    def gear(self):
        self.t += 0.004
        if self.dead == "gear":
            return read_gear("")
        self._step()
        coming = [d for t, d in self.due if t - 0.15 <= self.t]
        req = self.g + sum(coming) if coming else 255
        return read_gear(f"gear {self.g} of 12, requested {req}{' moving' if coming else ''}, "
                         f"mode 0, shifts {self.shifts}, last state 3")

    def session(self):
        self.t += 0.01
        return self.id

    def counts(self, k):
        self.t += 0.01
        n = self.n[k]
        text = ("inputs: presses {presses} frames {frames} failed {failed} expired {expired}; "
                "commands 0").format(**n)
        if self.code != "old":
            text += ("\npresses: {confirmed} confirmed, {unconfirmed} unconfirmed, "
                     "{given_up} given up, {refused} refused").format(**n)
        if self.code == "quiet":
            text += "\nquiet lever: 0 answers left to others"
        return read_lever(text)

    def press(self, k):
        if self.dead == k:
            return
        pair = self.t - self.last < 0.05
        self.last = self.t
        n = self.n[k]
        n["presses"] += 1
        if pair and self.rng.random() < self.lose:
            if self.rng.random() >= self.hide:
                n["unconfirmed"] += 1
            return
        n["confirmed"] += 1
        if self.rng.random() < self.restart:
            self.id += 1
            self.shifts = 0
        if self.rng.random() < self.late:
            self.due.append((self.t + SETTLE_S + 0.03, 1 if k == "a" else -1))
            return
        for i in range(2 if self.rng.random() < self.twice else 1):
            at = self.t + (self.ms + self.rng.uniform(0, 8)) / 1000 + 0.15 * (i + 1)
            self.due.append((at, 1 if k == "a" else -1))


def fake_rows(seed=1, blocks=BLOCKS, pairs=BLOCK_PAIRS, lone=BLOCK_LONE, old=None, new=None):
    rng = random.Random(seed)
    rows = []
    for n, code in enumerate(blocks):
        bench = FakeBench(code, rng, **((old if code == "old" else new) or {}))
        run_block(bench, code, pairs, lone, rng, rows.append, 600 * n)
    return rows


def invented_rows(rng, old, new):
    """The rows of a whole run, made without boards. A press waits for the beacon (or up to
    `period` ms); a frame is lost with `loss`, and goes again on the next beacon, with the
    new code of lever b one later; the PC asks the gear changer every 4 ms, one press in 50
    is held up by up to 0.2 s, and each block has an offset of its own (0.5 ms rms). Half
    the pairs meet: of all the pair presses `lost` do not run, of the lone ones `lone_lost`; the new
    code sends it again, or, with `capture`, runs one of them with its *released*. Of the presses that ran,
    `false` are shown as failed. `late`, `pair_late`: ms more for every press, and for those
    of pairs; `slow_lone`: a share of the lone presses loses a frame and takes 750 ms more."""
    rows = []
    for n, code in enumerate(BLOCKS):
        w = {"loss": 0.03, "lost": 0.0, "lone_lost": 0.0, "false": 0.0, "capture": False, "late": 0.0,
             "late_levers": "ab", "pair_late": 0.0, "slow_lone": 0.0, "period": BEACON_MS,
             **(old if code == "old" else new)}
        off = rng.gauss(0, 0.5)

        def press(k, kind, meets, captured):
            tries = 0
            while tries < 100 and rng.random() < w["loss"]:
                tries += 1
            tries += meets and not captured
            wait = RETRY_BEACONS if code == "new" and k == "b" else 1
            ms = 40 + off + rng.uniform(0, w["period"]) + tries * wait * BEACON_MS
            ms += 80 if captured else 0
            ms += rng.uniform(20, 200) if rng.random() < 0.02 else 0
            ms += w["late"] if k in w["late_levers"] else 0
            ms += w["pair_late"] if kind == "pair" else 0
            if kind == "lone" and rng.random() < w["slow_lone"]:
                tries, ms = tries + 1, ms + 750
            tries += sum(rng.random() < w["loss"] for _ in range(2))    # held, released
            ran = rng.random() >= (2 * w["lost"] * meets if kind == "pair" else w["lone_lost"])
            sign = code == "new" and (not ran or rng.random() < w["false"])
            return {"ran": int(ran), "expired": 0, "failed": tries, "given_up": 0,
                    "refused": 0, "unconfirmed": int(sign),
                    "ms": round(4 * -(-ms // 4) + rng.uniform(0, 0.2), 1) if ran else None}

        for kind, pressed, count in (("pair", "ab", BLOCK_PAIRS), ("lone", "a", BLOCK_LONE),
                                     ("lone", "b", BLOCK_LONE)):
            for _ in range(count):
                meets = kind == "pair" and rng.random() < 0.5
                weaker = rng.choice("ab") if meets and w["capture"] else None
                rows.append({"block": 600 * n, "row": kind, "code": code, "pressed": pressed,
                             "gap_ms": None, "invalid": None,
                             **{k: press(k, kind, meets, k == weaker) for k in pressed}})
    return rows


PAIR_LOSS = {"lost": 0.15}
CASES = [   # what, old, new, (the limit it breaks, or None)
    ("good, no frame lost", {"lost": 0.15, "loss": 0}, {"loss": 0}, None),
    ("good, 3 % of the frames lost", PAIR_LOSS, {}, None),
    ("good, 10 % of the frames lost", {"lost": 0.15, "loss": 0.1}, {"loss": 0.1}, None),
    ("good, 0.2 % shown and ran", PAIR_LOSS, {"false": 0.002}, None),
    ("good, one lever stronger", PAIR_LOSS, {"capture": True}, None),
    ("equal codes, 5 % of the presses lost", {"lost": 0.05}, {"lost": 0.05}, None),
    ("neither loses a press", {}, {}, None),
    ("the new code loses more, 5 % and 10 %", {"lost": 0.05}, {"lost": 0.1}, 0),
    ("the new code loses 4 % of the lone presses", PAIR_LOSS, {"lone_lost": 0.04}, 0),
    ("one beacon later on one lever", PAIR_LOSS, {"late": BEACON_MS, "late_levers": "a"}, 3),
    ("5 % shown and ran", PAIR_LOSS, {"false": 0.05}, 4),
    ("every press shown as failed", PAIR_LOSS, {"false": 1.0}, 4),
    ("pair presses 150 ms later", PAIR_LOSS, {"pair_late": 150}, 5),
    ("pair presses 900 ms later", PAIR_LOSS, {"pair_late": 900}, 5),
    ("60 % of lone presses lose a frame, +750 ms", PAIR_LOSS, {"slow_lone": 0.6}, 6),
    ("10 % of lone presses lose a frame, +750 ms", PAIR_LOSS, {"slow_lone": 0.1}, 6),
    ("beacons 33 ms apart", {"lost": 0.15, "period": 33}, {"period": 33}, None),
    ("beacons 250 ms apart", {"lost": 0.15, "period": 250}, {"period": 250}, None),
]


def simulate(rounds, seed=1, cases=CASES):
    """How each case of invented rows is judged, in `rounds` runs: a list of (what, the limit
    it breaks, the share of each exit code, the share of runs that fail each limit)."""
    out = []
    for what, old, new, breaks in cases:
        rng = random.Random(seed)
        codes, fails = [0] * 4, [0] * len(LIMITS)
        for _ in range(rounds):
            code, lines = judge(invented_rows(rng, old, new))
            codes[code] += 1
            for i, limit in enumerate(LIMITS):
                fails[i] += f"FAIL: {limit}" in lines
        out.append((what, breaks, [c / rounds for c in codes], [f / rounds for f in fails]))
    return out


def show(results):
    return [f"{what}: pass {c[0]:.1%}, fail {c[1]:.1%}, not measured {c[2]:.1%}, not shown "
            f"{c[3]:.1%}; fails by limit " +
            (", ".join(f"{i + 1}: {f:.1%}" for i, f in enumerate(fails) if f) or "none") +
            ("" if breaks is None else f" (it breaks {breaks + 1})")
            for what, breaks, c, fails in results]


# ── The command line ─────────────────────────────────────────────────────────

def load(path):
    with open(path, encoding="utf-8") as f:
        return [json.loads(line) for line in f if line.strip()]


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run", help="one block on the boards")
    r.add_argument("--code", choices=("old", "new", "quiet"), required=True)
    for port in ("--a", "--b", "--gear", "--out"):
        r.add_argument(port, required=True)
    j = sub.add_parser("judge", help="the limits, over every block")
    j.add_argument("file")
    sub.add_parser("dry", help="the whole run on invented boards")
    s = sub.add_parser("simulate", help="how often good and bad codes fail")
    s.add_argument("--rounds", type=int, default=1000)
    args = p.parse_args(argv)
    if args.cmd == "run":
        bench = Bench(args.a, args.b, args.gear)
        with open(args.out, "a", encoding="utf-8", newline="\n") as f:
            def put(row):
                f.write(json.dumps(row) + "\n")
                f.flush()
                print(row, flush=True)

            run_block(bench, args.code, BLOCK_PAIRS, BLOCK_LONE, random.Random(), put,
                      int(time.time()))
        return 0
    if args.cmd == "simulate":
        print("\n".join(show(simulate(args.rounds))))
        return 0
    if args.cmd == "dry":
        print("INVENTED BOARDS: these numbers say nothing about a lever")
        rows = fake_rows(old={"lose": 0.3}, new={"lose": 0.1})
    else:
        try:
            rows = load(args.file)
        except ValueError as e:
            print(f"NOT MEASURED: {args.file} is damaged: {e}")
            return 2
    code, lines = judge(rows)
    print("\n".join(lines))
    return code


if __name__ == "__main__":
    sys.exit(main())
