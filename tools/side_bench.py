#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""One bench sitting for the side work of 2026-12-26: every check that one pass over the
boards can make, old code against new.

    side_bench.py dry               # invented boards; no port, USB or probe opened
    side_bench.py run @a            # all that need nobody and have not ended yet
    side_bench.py run @a strap      # one step, by name
    side_bench.py judge DIR2/rows.jsonl

with @a: --images DIR --out DIR2 --lock FILE --holder TEXT. DIR is what
scripts/build_side_bench.ps1 made, FILE the bench lock, and TEXT is in it: whose it is.

A step that cannot go on is written down as such, and the next one runs. Started again by its
name, such a step goes on with what is missing; one that had ended starts anew, and what it had
stays in all.jsonl. Exit code: 0 when no limit is broken, 1 when one is, 2 when something was
not measured. Ctrl+C ends the sitting after the flash that runs; every stick is reset first.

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
import signal
import statistics
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ant_diag  # noqa: E402
import offset_stamps as stamps  # noqa: E402
from offset_bench import UPTIME, USB, Stop, so_many  # noqa: E402
from two_lever_bench import percentile, ran, read_gear  # noqa: E402

REPO = Path(__file__).resolve().parent.parent

# ── Fixed before any run (reasons: the runbook) ──────────────────────────────

FLOOD_S, FLOOD_RATE = 15, 400       # requests a second; the line carries about 288 answers
FLOOD_LEAST = 200                   # answers a second, or the line was not full
GRID_S = 5
GRID_NEW_PPM = 60.0                 # two crystals
GRID_GAIN_PPM = {"l15": (180.0, 300.0), "feather": (80.0, 160.0), "promicro": (80.0, 160.0)}
TRACK_S, BIN_S = 60, 5
LOCK_S, LOCK_MOST_S = 5, 20         # the count begins when all senders are heard, in these limits.
#                                     One not heard by then on one board in one half counts nowhere
SLOW_LEAST = 4                      # of the 7 slow senders; fewer say nothing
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
UNREAD = 5                          # presses in a row that cannot be read: the step stops
CLOSES_S = {"gone": 10, "rejoin": 20}
HOLD_S, HOLD_CLOSED_S = 75, 66
IDLE_HFXO, IDLE_WAKES = 0.02, 1.0
BLE_ROUNDS = 3
BLE_LATE_MS, BLE_WAIT_S = 2500, 10  # a later shift is late, not lost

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
EVERYONE = [m for ms in SENDERS.values() for m in ms]
LISTENER = {"feather": "garmin", "promicro": "near"}
MASTER = {"feather": (42001, 42002), "promicro": (42003, 42004)}
GRID_DEVICE = {"feather": 43001, "promicro": 43002, "l15": 43003}
TX_DONE, TX_FAILED, GO_TO_SEARCH = 5, 6, 8

DIAG = ("rx_posted", "term_ok", "term_empty", "term_error")     # an nRF leaves others of the page out
# What each step flashes: looked for before the first one starts.
NEEDS = {
    "uart": ["l15_uart_old", "l15_uart_new"],
    "trim": ["l15_uart_new", "front_dual_feather", "front_ant_feather", "front_ant_promicro"],
    "matter": ["matter_fault"], "light": ["light_l15", "light_feather"],
    "idle": ["rear_feather", "lever_b", "lever_quiet"], "ends": ["rear_feather", "lever_b"],
    "press": ["rear_feather", *(f"lever_{a}" for a in dict.fromkeys(LEVER_ORDER))],
    "ble": ["rear_ble_feather", "lever_ble"],
    **{f"radio {k}": [f"{b}_{k}_{c}" for b in DUTS for c in ("old", "new")] for k in ("ble", "direct")},
    "ti": ["ti_old", "ti_new", "feather_direct_new"],
}
NEEDS["strap"] = NEEDS["radio direct"]
OTHERS = {}         # --no-feather: which board stands in for it with the owner


def no_feather():
    OTHERS["strap"], OTHERS["ti"] = "l15", "promicro"
    NEEDS["strap"] = [f"{b}_{c}" for b in ("l15_uart", "promicro_direct") for c in ("old", "new")]
    NEEDS["ti"] = ["ti_old", "ti_new", "promicro_direct_new"]


STICKS = (*NEEDS["radio ble"], *NEEDS["radio direct"])
WATCHDOG_S = 21                     # of the gear changers and levers: 20 s

PRESSED = re.compile(r"control \d+ pressed for \d+ ms, now (\d+) ms")
PRESSED_BLE = re.compile(r"control \d+ pressed for \d+ ms")      # that lever tells no time
BEGAN = re.compile(r"began (-?\d+) now (\d+) ms")
NUMBER = re.compile(r"#(\d+) tt 0x")
COMPONENT = re.compile(r"device type 0x67 #(\d+)")
TRIM = re.compile(r"trim (-?\d+), refused")
RADIO = re.compile(r"radio: (open|closed), opens (\d+)")
STATE = re.compile(r"state (\w+)")
FORGOTTEN = re.compile(r"pairing \d+: |forgotten")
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


def halves_of(rows, step, part):
    """[(images, what `part` holds)] of the halves of a swap that have it."""
    return [(r["images"], r[part]) for r in rows if r["step"] == step and "images" in r and part in r]


def crossed(halves, get):
    """[(old, new)] of the two halves of a swap: in each both codes ran at once."""
    out = []
    for images, got in halves:
        by = {code: get(got, board) for board, code in images.items()}
        out.append((by["old"], by["new"]))
    return out


NO_PROOF = "no harm seen, but the old code did not show the fault here either: no proof of the fix"


def judge_uart(rows):
    by = {r["code"]: r for r in rows if r["step"] == "uart" and "whole" in r}
    if len(by) == 2:
        new, old = by["new"], by["old"]
        text = (f"new {new['whole']} whole answers, {new['broken']} broken; old {old['whole']}, "
                f"{old['broken']}")
        if new["whole"] < FLOOD_LEAST * FLOOD_S:
            yield "uart", "NOT MEASURED", text + ": the line was not full"
        elif new["broken"]:
            yield "uart", "FAIL", text
        else:
            yield "uart", "PASS", text + ("" if old["broken"] else ". " + NO_PROOF)
    grid = {r["code"]: r["grid"]["l15"] for r in rows if r["step"] == "uart" and "grid" in r}
    if len(grid) == 2:
        yield grid_verdict("l15", grid["old"], grid["new"])


def grid_verdict(board, old, new):
    for g in (old, new):
        if "why" in g:
            return "grid", "NOT MEASURED", f"{board}: {g['why']}"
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


def usable(tracks):
    """({"fast", "slow": the senders that every board of every half heard before its count
    began}, the others as text). A search that takes too long is no loss of reception."""
    out = {i for t in tracks for b in t.values() for i, on in enumerate(b["heard"]) if not on}
    use = {what: [i for i, (_, p) in enumerate(EVERYONE) if i not in out and (p == FAST) == (what == "fast")]
           for what in ("fast", "slow")}
    if len(use["slow"]) < SLOW_LEAST:
        use["slow"] = []
    return use, (f"; left out, not heard within {LOCK_MOST_S} s: "
                 + ", ".join(f"#{EVERYONE[i][0]}" for i in sorted(out))) if out else ""


def shares(got, senders):
    """The share received in each BIN_S, of these senders together."""
    due = sum(BIN_S * 32768 / EVERYONE[i][1] for i in senders)
    return [sum(got[i][k] for i in senders) / due for k in range(len(got[0]))]


def judge_radio(rows, step):
    if any(r["step"] == step and "opens" in r for r in rows):
        for _, opens in halves_of(rows, step, "opens"):
            for board, n in opens.items():
                yield "opens", "PASS" if n == 10 else "FAIL", f"{step} {board}: {n} of 10" + (
                    ". No harm seen: Windows never showed the fault, so no proof of the fix" if n == 10 else "")
    grids = halves_of(rows, step, "grid")
    if len(grids) == 2:
        for board in DUTS:
            by = {images[board]: g[board] for images, g in grids}
            name, verdict, text = grid_verdict(board, by["old"], by["new"])
            yield name, verdict, f"{step} {text}"
    tracks = halves_of(rows, step, "track")
    if len(tracks) == 2:
        use, left = usable([t for _, t in tracks])
        for what, senders in use.items():
            if not senders:
                yield "track", "NOT MEASURED", f"{step} {what}: too few senders were heard" + left
                continue
            pairs = crossed(tracks, lambda t, b: shares(t[b]["got"], senders))  # noqa: B023
            # First each half bin by bin, then their mean: what the boards themselves differ by
            # has one sign in one half and the other in the other.
            got = [points(*p) for p in pairs]
            if None in got or min(statistics.fmean(p[0]) for p in pairs) < 0.5:
                yield "track", "NOT MEASURED", f"{step} {what}: too little was received" + left
                continue
            mean = sum(m for m, _ in got) / 2
            wide = sum(w * w for _, w in got) ** 0.5 / 2
            yield "track", ("FAIL" if mean < -TRACK_POINTS and mean + wide < 0 else "PASS"), (
                f"{step}, {HZ[what]}: old {100 * statistics.fmean(pairs[0][0] + pairs[1][0]):.1f} % received, "
                f"new {mean:+.2f} points, +- {wide:.2f}{left}")
        yield from judge_windows(tracks, step)
    both = halves_of(rows, step, "masters")
    if len(both) == 2:
        # A channel that its listener did not hear in one half counts in neither.
        on = {b: [ch for ch in (0, 1) if all(m[b]["heard"][ch] for _, m in both)] for b in DUTS}
        left = sum(2 - len(x) for x in on.values())
        for kind in WHAT:
            pairs = crossed(both, lambda m, b: [sum(m[b][kind][ch][i] for ch in on[b]) for i in (0, 1)])  # noqa: B023
            a, m = (sum(p[0][i] for p in pairs) for i in (0, 1))    # failed, of so many
            b, n = (sum(p[1][i] for p in pairs) for i in (0, 1))
            text = f"{step} {WHAT[kind]}: failed old {a} of {m}, new {b} of {n}" + (
                f"; {left} of 4 channels left out, not heard" if left else "")
            if min(m, n) < 60:
                yield "masters", "NOT MEASURED", text
            elif min(a / m, b / n) > 0.9:
                yield "masters", "NOT MEASURED", text + ": it works with neither code"
            else:
                worse = 100 * (b / n - a / m) > MASTERS_POINTS and so_many(b, n, a, m) < MASTERS_P
                yield "masters", "FAIL" if worse else "PASS", text


HZ = {"fast": "120 Hz", "slow": "4 Hz"}
WHAT = {"up": "acknowledged data to the master", "down": "acknowledged data from the master",
        "burst": "bursts from the master"}


def short(d):
    """Receive windows posted and not accounted for, or None."""
    if None in (d[k] for k in DIAG):
        return None
    return d["rx_posted"] - d["term_ok"] - d["term_empty"] - d["term_error"]


def judge_windows(tracks, step):
    old = [short(t[b]["diag"]) for images, t in tracks for b, code in images.items() if code == "old"]
    lost = sum(n for n in old if n is not None and abs(n) > 1)
    for images, t in tracks:
        for board, code in images.items():
            if code != "new":
                continue
            d = t[board]["diag"]
            if short(d) is None or d["rx_posted"] < 1000:
                yield "windows", "NOT MEASURED", f"{step} {board}: {d}"
                continue
            # One may be open at each of the two readings.
            good = abs(short(d)) <= 1
            yield "windows", "PASS" if good else "FAIL", (
                f"{step} {board}: {d['rx_posted']} posted, {short(d)} not accounted for; old code {lost}"
                + (". " + NO_PROOF if good and not lost else ""))


def judge_ti(rows):
    by = {r["code"]: r["track"] for r in rows if r["step"] == "ti" and "track" in r}
    if set(by) != {"old", "new"}:
        return
    use, left = usable(by.values())
    for what, senders in use.items():
        if not senders:
            yield "track", "NOT MEASURED", f"ti {what}: too few senders were heard" + left
            continue
        # Against the Feather in the same seconds: the two codes ran one after the other.
        d = {c: [100 * (a - b) for a, b in zip(shares(t["ti"]["got"], senders),
                                               shares(next(t[b] for b in t if b != "ti")["got"], senders))]
             for c, t in by.items()}
        mean = statistics.fmean(d["new"]) - statistics.fmean(d["old"])
        wide = 2.8 * (sum(statistics.variance(v) / len(v) for v in d.values())) ** 0.5
        yield "track", "FAIL" if mean < -2 * TRACK_POINTS and mean + wide < 0 else "PASS", (
            f"ti, {HZ[what]}: new {mean:+.2f} points, +- {wide:.2f}{left}")
    yield from judge_windows([({"ti": c}, t) for c, t in by.items()], "ti")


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
    rows = [r for r in rows if r["step"] == "trim"]
    after = {r["board"]: r for r in rows if "board" in r}
    for r in rows:
        for board, b in r.get("boards", {}).items():
            a = after.get(board, {})
            text = f"{board}: {b['ran']} of {TRIMS} ran"
            if b["ran"] is None or a.get("early") is None or a["before"] == 0:
                # (0 is also what a gear changer that kept nothing says)
                yield "trim", "FAIL" if b["ran"] not in (None, TRIMS) else "NOT MEASURED", (
                    text + ", and the restarts were not seen")
            else:
                good = b["ran"] == TRIMS and a["kept"] == a["before"] and a["early"] == a["held"]
                yield "trim", "PASS" if good else "FAIL", (
                    f"{text}; {a['before']} before the restart, {a['kept']} after; {a['held']} and then "
                    f"{a['sent']} at once before one, {a['early']} after")
            yield "trim gap", ("NOT MEASURED" if b["quiet"] > TRIM_GAP_MS or b["heard"] < 0.5 else
                               "FAIL" if b["gap"] > TRIM_GAP_MS else "PASS"), (
                f"{board}: longest {b['gap']:.0f} ms while trimming, {b['quiet']:.0f} at rest")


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
                f"{r['wakes']} wakes a second{' without the meter' if r.get('meter') else ''}, "
                f"estimate {r['ua'] if r['ua'] is None else round(r['ua'], 1)} uA")
        if r["step"] == "ends" and "gone" in r:
            # [last seen open, first seen closed], and the limit can fall between the two
            limits = {**CLOSES_S, "hold": HOLD_CLOSED_S}
            seen = {k: r[k] for k in limits if r[k] != "?"}
            bad = False in r["shifts"] or any(x is None or x[0] > limits[k] for k, x in seen.items())
            good = len(seen) == 3 and None not in r["shifts"] and all(x and x[1] <= limits[k] for k, x in seen.items())
            said = {k: x if x in (None, "?") else f"{x[0]} to {x[1]}" for k, x in r.items() if k in limits}
            yield "ends", "FAIL" if bad else "PASS" if good else "NOT MEASURED", (
                f"closed {said['gone']} s after a press with no gear changer, {said['rejoin']} s after one "
                f"that had just restarted went, {said['hold']} s into a held button; "
                f"presses after each shifted: {r['shifts']}"
                + (" (?: the press was not seen to open the radio)" if len(seen) < 3 else ""))
        if r["step"] == "ble" and "rounds" in r:
            # One lost press in the three is the ordinary loss of any lever.
            ms = [x["ms"] for x in r["rounds"]]
            lost, unread = ms.count(None), ms.count("?")
            late = sum(x > BLE_LATE_MS for x in ms if x not in (None, "?"))
            idle = [x["idle"] for x in r["rounds"]]
            yield "ble", ("FAIL" if False in idle or lost > 1 else
                          "NOT MEASURED" if None in idle or lost + unread > 1 else "PASS"), (
                f"link ended: {idle}; the press after it: {ms} ms: {lost} lost, {late} late"
                f"{f', {unread} not read' if unread else ''}")
    blocks = [r for r in rows if r["step"] == "press" and "ms" in r]
    if not blocks:
        return
    rng = random.Random(1)
    for a, b, name in (("a", "b", "channel open"), ("a0", "b0", "from sleep")):
        got = {k: [r["ms"] for r in blocks if r["arm"] == k and r["ms"] != "?"] for k in (a, b)}
        old, new = ([x for x in got[k] if x is not None] for k in (a, b))
        unread = sum(r["arm"] in (a, b) and r["ms"] == "?" for r in blocks)
        if min(len(got[a]), len(got[b])) < PRESSES or not old or not new:
            yield "press", "NOT MEASURED", f"{name}: {len(got[a])} and {len(got[b])} presses, {unread} not read"
            continue
        lost = [len(got[k]) - len(v) for k, v in ((a, old), (b, new))]
        text, verdict = f"{name}: lost {lost[0]} of {len(got[a])} and {lost[1]} of {len(got[b])}", "PASS"
        if unread:
            text += f", {unread} not read"
        if lost[1] > lost[0] and so_many(lost[1], len(got[b]), lost[0], len(got[a])) < LEVER_P:
            verdict = "FAIL"
        for p in (50, 95):
            d, chance = later(old, new, p, rng)
            text += f"; P{p} {percentile(old, p):.0f} and {percentile(new, p):.0f} ms (chance {chance:.3f})"
            if d > LEVER_MS and chance < LEVER_P:
                verdict = "FAIL"
        yield "press", verdict, text


def judge_strap(rows):
    halves = halves_of(rows, "strap", "searches")
    if not halves:
        return
    pairs = crossed(halves, lambda s, b: s[b])
    old, new = (sum(p[i] for p in pairs) for i in (0, 1))
    text = f"searches: old {old}, new {new}, over {len(pairs)} times {STRAP_S} s"
    heard = [x for _, h in halves_of(rows, "strap", "heard") for x in h.values()]
    if len(pairs) < 2 or old < STRAP_LEAST or min(heard) < 0.3:
        yield "strap", "NOT MEASURED", text + f"; heard {[round(h, 2) for h in heard]}"
        return
    # Equal time on the air for both: each search may as well be the other code's.
    n = old + new
    chance = sum(math.comb(n, k) for k in range(new + 1)) / 2 ** n
    yield "strap", ("FAIL" if new > STRAP_SHARE * old else "PASS" if chance < STRAP_P else "NOT MEASURED"), (
        f"{text}, by chance {chance:.4f}")


def judge(rows):
    """[(limit, verdict, words)]"""
    out = [(r["step"], "NOT MEASURED", "stopped: " + r["stopped"]) for r in rows if "stopped" in r]
    for one in (judge_uart, judge_trim, judge_matter, judge_light, judge_lever,
                lambda rows: judge_radio(rows, "radio ble"), lambda rows: judge_radio(rows, "radio direct"),
                judge_strap, judge_ti):
        try:
            out += one(rows)
        except Exception as exc:        # a row that is not as it should be costs its own result only
            out.append(("rows", "NOT MEASURED", f"cannot be judged: {type(exc).__name__}: {exc}"))
    return out


def show(verdicts, say=print):
    for name, verdict, text in verdicts:
        say(f"{verdict}: {LIMITS.get(name, name)}: {text}")
    seen = {v for _, v, _ in verdicts}
    return 1 if "FAIL" in seen else 2 if "NOT MEASURED" in seen or not seen else 0


# ── What more than one step does ─────────────────────────────────────────────

def lay(rig, images):
    """These images on the Feather and the Pro Micro. The Feather first shows of the Pro Micro's
    kind of image that it lets itself be flashed away again."""
    rig.prove(twin(images["promicro"]), images["feather"])
    for b in DUTS:
        rig.ensure(b, images[b])


def scan_grid(rig, boards):
    """{board: {ppm, rms} or {why}}: each in turn a plain 120 Hz master, the Garmin stick hears it."""
    out = {}
    for b in boards:
        port = rig.port(b)
        port.reset()
        port.master(0, GRID_DEVICE[b], FAST, 57)
        ticks = rig.port("garmin").scan(GRID_S, [GRID_DEVICE[b]])[GRID_DEVICE[b]]
        port.reset()
        if len(ticks) < 60 * GRID_S:
            out[b] = {"why": f"the stick heard {len(ticks)} of its beacons"}
            continue
        g = stamps.clean(ticks, stamps.FLAT)[0]
        out[b] = {"ppm": round(g.early_ppm, 1), "rms": round(g.rms, 1)}
    return out


def locked(rig, ears):
    """{who: [was this channel heard]} for {who: how many channels}, as soon as all were and
    LOCK_S are over, or after LOCK_MOST_S."""
    on = {who: [False] * n for who, n in ears.items()}
    start = rig.now()
    while (now := rig.now()) < start + LOCK_MOST_S and not (
            now >= start + LOCK_S and all(all(x) for x in on.values())):
        for who in ears:
            for _, what, ch, _ in rig.port(who).take(0.02):
                if what == "data" and ch < len(on[who]):
                    on[who][ch] = True
    return on


def track(rig, boards):
    """{board: {got: [of each sender of EVERYONE the messages in each BIN_S], heard: [was it
    there when the count began], diag}}, all boards at once."""
    ports = {b: rig.port(b) for b in boards}
    for s, masters in SENDERS.items():
        rig.port(s).reset()
        for ch, (device, period) in enumerate(masters):
            rig.port(s).master(ch, device, period, 57)
    before = {}
    for b, port in ports.items():
        port.reset()
        before[b] = port.diag()
        for ch, (device, period) in enumerate(EVERYONE):
            port.slave(ch, device, period, 57)
    heard = locked(rig, dict.fromkeys(boards, len(EVERYONE)))
    start = rig.now()
    bins = round(TRACK_S / BIN_S)
    got = {b: [[0] * bins for _ in EVERYONE] for b in boards}
    while rig.now() < start + TRACK_S:
        for b, port in ports.items():
            for at, what, ch, _ in port.take(0.02):
                i = math.floor((at - start) / BIN_S)
                if what == "data" and 0 <= i < bins:
                    got[b][ch][i] += 1
    out = {}
    for b, port in ports.items():
        port.reset()                    # closes every channel, so no window is open
        after = port.diag()
        out[b] = {"got": got[b], "heard": heard[b],
                  "diag": {k: None if None in (after[k], before[b][k]) else (after[k] - before[b][k]) % 2 ** 32
                           for k in DIAG}}
    for s in SENDERS:
        rig.port(s).reset()
    return out


def masters(rig):
    """{board: {up, down, burst: [[failed, of] of each channel], heard}}: each board is two
    masters at 4 Hz, one on 57 and one on 66, and a stick listens to them. On each channel in
    turn: acknowledged data to the master, from it, and a burst of 8 packets from it."""
    out, busy = {b: {k: [[0, 0], [0, 0]] for k in WHAT} for b in DUTS}, {}
    for b in DUTS:
        port, ear = rig.port(b), rig.port(LISTENER[b])
        port.reset()
        ear.reset()
        for ch, device in enumerate(MASTER[b]):
            port.master(ch, device, 8070, (57, 66)[ch])
            ear.slave(ch, device, 8070, (57, 66)[ch])
    on = locked(rig, {LISTENER[b]: 2 for b in DUTS})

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
        out[b]["heard"] = on[LISTENER[b]]
        for ch in (0, 1):
            if out[b]["heard"][ch]:
                begin(b, ch, 0)
    while busy:
        for who in ports:
            up = who not in DUTS
            for _, what, ch, code in rig.port(who).take(0.01):
                if what == "event" and code in (TX_DONE, TX_FAILED) and (who, ch, up) in busy:
                    b, kind, n, _ = busy.pop((who, ch, up))
                    out[b][kind][ch][0] += code == TX_FAILED
                    out[b][kind][ch][1] += 1
                    if rig.now() < end:
                        begin(b, ch, n + 1)
        for key, (b, kind, n, since) in list(busy.items()):
            if rig.now() > since + 4:       # no word of it: that is a failure too
                del busy[key]
                out[b][kind][key[1]][0] += 1
                out[b][kind][key[1]][1] += 1
                if rig.now() < end:
                    begin(b, key[1], n + 1)
    for p in ports:
        rig.port(p).reset()
    return out


class Lever:
    """The lever on the nRF54L15 DK and the gear changer on the Feather, over their shells. One
    answer that does not come costs one press, and no step."""

    def __init__(self, rig, ble=False):
        self.rig, self.rear = rig, "rear_ble_feather" if ble else "rear_feather"
        self.first, self.line = ("lever_ble", "rm pair") if ble else ("lever_b", "rm pair 67")

    def pair(self):
        rig = self.rig
        rig.ensure("feather", self.rear)
        rig.flash("l15", self.first, erase=True)
        for _ in (1, 2):
            rig.ask("l15", "rm forget", FORGOTTEN, limit=4.0)
            rig.ask("feather", "eq forget")
            rig.sleep(1)
            rig.ask("feather", "eq pair remote")
            rig.ask("l15", self.line)
            for _ in range(40):
                rig.sleep(1)
                m = rig.look("l15", "rm status", STATE)
                if m and m[1] == "ready":
                    rig.keep(paired=self.rear)
                    return
        raise Stop("the lever did not pair")

    def paired(self):
        """Paired with the image that the Feather runs now. `idle` did it, or it is done now."""
        self.rig.ensure("feather", self.rear)
        if self.rig.state["paired"] != self.rear:
            self.pair()

    def gear(self):
        for _ in range(5):
            g = read_gear(self.rig.ask("feather", "eq gear"))
            if g is not None and not g["moving"]:
                if g["gear"] >= g["count"]:
                    raise Stop(f"gear {g['gear']} of {g['count']}: a front image left its gear count on the "
                               "Feather. Pair ant_component_control.py as an app and set_parameter:16,12")
                return g
            self.rig.sleep(0.2)
        return None

    def ran(self, before, way):
        """True when one shift that way ran since `before`, False when none did, None when the
        gear changer does not say so clearly."""
        after = self.gear()
        steps = after and ran(before, after)
        if not steps or sum(steps) > 1 or steps[1 - way]:
            return None
        return steps[way] == 1

    def way(self, before):
        return 0 if before["gear"] < before["count"] // 2 else 1

    def began(self):
        """When the last shift began, by our clock, or None."""
        said = None
        for _ in range(4):
            said = self.rig.told("feather", "eq gear time", BEGAN) or said
        return said and self.rig.when("feather", said[0])

    def press(self, wait=1.0):
        """ms from the press to the shift by the boards' own clocks, None when nothing shifted,
        "?" when a board did not say. `rm press` is never sent twice."""
        rig, before = self.rig, self.gear()
        if before is None:
            return "?"
        way = self.way(before)
        said = rig.told("l15", f"rm press {way} 80", PRESSED, once=True)
        rig.sleep(wait)
        shifted = self.ran(before, way)
        if said is None or shifted is None:
            return "?"
        if not shifted:
            return None
        at = self.began()
        # The two answers take a few ms more or less on their way: that is in both arms alike, and
        # can make a quick shift look as if it came first.
        ms = at and round(1000 * (at - rig.when("l15", said[0])), 1)
        if ms is None or not -100 < ms < 1000 * wait + 1000:    # a board that started again: its clock too
            rig.clock.clear()
            return "?"
        return ms

    def press_ble(self):
        """The same with the Bluetooth lever, which tells no time: from its answer on, and for
        BLE_WAIT_S, so that a late shift is not taken for a lost one."""
        rig, before = self.rig, self.gear()
        if before is None:
            return "?"
        way = self.way(before)
        if not PRESSED_BLE.search(rig.ask("l15", f"rm press {way} 80", PRESSED_BLE, once=True)):
            rig.sleep(BLE_WAIT_S)
            return "?"
        start, shifted = rig.shells["l15"].at, None
        while rig.now() < start + BLE_WAIT_S and not shifted:
            rig.sleep(0.5)
            shifted = self.ran(before, way)
        at = self.began() if shifted else None
        return round(1000 * (at - start)) if at else "?" if shifted is not False else None

    def shifts(self):
        """Does it shift again? Two presses, as one alone is lost now and then. None: not read."""
        got = []
        for _ in range(4):
            got.append(self.press(2.5))
            if got[-1] not in (None, "?"):
                return True
            if got.count(None) == 2:
                return False
        return None

    def radio(self):
        """(open?, how often it was opened), or None."""
        m = self.rig.look("l15", "rm status", RADIO)
        return m and (m[1] == "open", int(m[2]))

    def rest(self):
        """How often the radio was opened, once it is closed: only then a press opens it."""
        end = self.rig.now() + 30
        while self.rig.now() < end:
            r = self.radio()
            if r and not r[0]:
                return r[1]
            self.rig.sleep(0.5)
        raise Stop("the lever's radio does not close at rest")

    def closed(self, opens, start, within):
        """[last seen open, first seen closed], in seconds from `start`, of the radio opened since
        `opens`. None: not closed within so long. "?": it was never seen to open."""
        still, opened = 0.0, False
        while self.rig.now() < start + within:
            asked = self.rig.now() - start
            r = self.radio()
            if r and r[1] > opens:
                if not r[0]:
                    return [still, round(self.rig.now() - start, 1)]
                still, opened = round(asked, 1), True
            self.rig.sleep(0.5)
        return None if opened else "?"


# ── The steps. Each leaves out what an earlier try of it has already put down. ──

def step_uart(rig):
    for code in ("old", "new"):
        if rig.has("grid", code=code) and rig.has("whole", code=code):
            continue
        rig.flash("l15", f"l15_uart_{code}")
        port = rig.port("l15")
        port.reset()
        whole, broken = port.flood(FLOOD_S, FLOOD_RATE)
        rig.put({"code": code, "whole": whole, "broken": broken})
        rig.put({"code": code, "grid": scan_grid(rig, ["l15"])})


def step_trim(rig):
    """The nRF54L15 DK as an ANT stick hears every beacon of both gear changers. The nRF5340's
    stick controls both: bursts to a 120 Hz channel have hung the Garmin stick before."""
    rig.ensure("l15", "l15_uart_new")
    lay(rig, {"feather": "front_dual_feather", "promicro": "front_ant_promicro"})
    device = {b: int(rig.find(b, "eq status", COMPONENT)[1]) for b in DUTS}

    def trim(b):
        return int(rig.find(b, "eq gear", TRIM)[1])

    if not rig.has("boards"):
        hands = rig.controllers(device)
        quiet = rig.port("l15").scan(TRIM_QUIET_S, device.values())
        ran = dict.fromkeys(DUTS, 0)

        def trims():
            for i in range(TRIMS):
                end = rig.now() + TRIM_S
                for b in DUTS:
                    ran[b] += hands[b].trim(1 if i % 2 else -1)
                while rig.now() < end:
                    for b in DUTS:
                        hands[b].listen(0.05)
        done = rig.together(trims)
        ticks = rig.port("l15").scan(TRIMS * TRIM_S, device.values())
        bad = done()
        rig.put({"boards": {b: {"ran": None if bad else ran[b], "gap": gap_ms(ticks[device[b]]),
                                "quiet": gap_ms(quiet[device[b]]),
                                "heard": round(len(ticks[device[b]]) * FAST / 32768 / (TRIMS * TRIM_S), 2)}
                            for b in DUTS}})
        if bad:
            raise Stop(f"the trims: {bad}")
    for b in DUTS:
        if rig.has("early", board=b):
            continue
        hand = rig.controllers({b: device[b]})[b]
        # Two, so that it is not where it began; stored 5 s later.
        for _ in range(2):
            hand.trim(1)
        rig.sleep(7)
        row = {"board": b, "before": trim(b)}
        if not (rig.restart(b) or rig.restart(b)):
            raise Stop(f"the {b} does not restart")
        row["kept"] = trim(b)
        for _ in range(3):
            hand = rig.controllers({b: device[b]}, pair=False)[b]
            row["held"], at = trim(b), rig.now()
            hand.trim(-1)
            row["sent"] = trim(b)
            if row["sent"] != row["held"] and rig.restart(b) and rig.went < at + 4.5:   # stored after 5 s
                row["early"] = trim(b)
                break
            rig.sleep(7)                        # what it has now is stored: once more from there
        else:
            raise Stop(f"the {b} was not restarted right after a trim")
        rig.put(row)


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
        numbers["l15"].append(rig.find("l15", "light status", NUMBER)[1])
    for _ in (1, 2):
        rig.flash("feather", "light_feather")
        numbers["feather"].append(rig.find("feather", "light status", NUMBER)[1])
    rig.put({"numbers": numbers, "obeys": {b: rig.light_obeys(n[-1]) for b, n in numbers.items()}})


def step_idle(rig):
    """P5, steps 1 and 2: the battery image without a console, seen over the debug probe."""
    Lever(rig).pair()
    rig.flash("l15", "lever_quiet")
    rig.sleep(15)
    rig.put(rig.peek("lever_quiet"))


def step_ends(rig):
    """P5, steps 3 to 5 and 7, as far as the console shows them."""
    lever, row = Lever(rig), {}
    lever.paired()
    rig.ensure("l15", "lever_b")
    lever.press(2.5)                            # it looks for the gear changer's new session
    if not lever.shifts():
        raise Stop("the paired lever does not shift, so its radio says nothing")
    shifts = [True]
    rig.off("feather")
    opens, start = lever.rest(), rig.now()
    rig.ask("l15", "rm press 0 80", once=True)
    row["gone"] = lever.closed(opens, start, 30)
    rig.flash("feather", "rear_feather")
    opens = lever.rest()
    rig.ask("l15", "rm press 0 80", once=True)  # P5 step 5: the rejoin that had no end
    rig.sleep(0.5)
    rig.off("feather")
    row["rejoin"] = lever.closed(opens, rig.went, 40)
    rig.flash("feather", "rear_feather")
    lever.press(2.5)
    shifts.append(lever.shifts())
    opens, start = lever.rest(), rig.now()
    rig.ask("l15", f"rm press 0 {HOLD_S * 1000}", once=True)
    rig.sleep(50)                               # open so long: a radio that closes before does not count
    r = lever.radio()
    row["hold"] = "?" if r is None or r[1] <= opens else lever.closed(opens, start, HOLD_S - 3) if r[0] else None
    rig.sleep(start + HOLD_S + 1 - rig.now())
    shifts.append(lever.shifts())
    rig.put({**row, "shifts": shifts})


def step_press(rig):
    """P6 with one lever: a the plain build, b the battery build, 0: every press from sleep."""
    lever = Lever(rig)
    lever.paired()
    for block, arm in enumerate(LEVER_ORDER):
        have = sum(r["step"] == rig.step and r.get("block") == block for r in rig.rows)
        if have >= PRESSES:
            continue
        rig.flash("l15", f"lever_{arm}")
        for _ in range(3):
            lever.press(2.5)
        unread = 0
        for _ in range(have, PRESSES):
            ms = lever.press()
            rig.put({"arm": arm, "block": block, "ms": ms})
            unread = unread + 1 if ms == "?" else 0
            if unread == UNREAD:
                raise Stop(f"{UNREAD} presses in a row could not be read")


def step_ble(rig):
    """P5 step 6 with the wait of 20 minutes cut to 30 s."""
    lever, rounds = Lever(rig, ble=True), []
    lever.pair()
    for _ in range(BLE_ROUNDS):
        first, idle, end = lever.press_ble(), None, rig.now() + 50
        while rig.now() < end and not idle:
            rig.sleep(1)
            m = rig.look("l15", "rm status", STATE)
            idle = idle if m is None else m[1] == "idle"
        rounds.append({"first": first, "idle": idle, "ms": lever.press_ble()})
    rig.put({"rounds": rounds})


def step_radio(rig, kind):
    for codes in (("old", "new"), ("new", "old")):
        images = dict(zip(DUTS, codes))
        parts = {"opens": lambda: {b: rig.opens(b, 10) for b in DUTS if images[b] == "new"},  # noqa: B023
                 "grid": lambda: scan_grid(rig, DUTS), "track": lambda: track(rig, DUTS),
                 "masters": lambda: masters(rig)}
        todo = [name for name in parts if not rig.has(name, images=images)]
        if todo:
            lay(rig, {b: f"{b}_{kind}_{code}" for b, code in images.items()})
        for name in todo:
            try:
                rig.put({"images": images, name: parts[name]()})
            except Exception as exc:        # the next part may work all the same
                rig.put({"stopped": f"{name}: {why(exc)}"})
                rig.close()


def step_strap(rig):
    """The owner wears the strap and the watch."""
    first = OTHERS.get("strap", "feather")
    boards, halves = (first, "promicro"), [("new", "old"), ("old", "new")]  # `radio direct` ends with the first
    if (rig.running().get(first) or "").endswith("_old"):
        halves.reverse()
    for codes in halves:
        images = dict(zip(boards, codes))
        if rig.has("searches", images=images):
            continue
        if first == "feather":
            lay(rig, {b: f"{b}_direct_{code}" for b, code in images.items()})
        else:
            rig.ensure(first, f"{first}_uart_{images[first]}")
            rig.ensure("promicro", f"promicro_direct_{images['promicro']}")
        for b in boards:
            rig.port(b).reset()
            rig.port(b).slave(0, STRAP, 8070, 57, 0x78, 0)
        rig.say(f"  the strap: {STRAP_S} s, keep the watch in its activity")
        heard, searches = dict.fromkeys(boards, 0), dict.fromkeys(boards, 0)
        end = rig.now() + STRAP_S
        while rig.now() < end:
            for b in boards:
                for _, what, _, code in rig.port(b).take(0.05):
                    heard[b] += what == "data"
                    searches[b] += what == "event" and code == GO_TO_SEARCH
        for b in boards:
            rig.port(b).reset()
        rig.put({"images": images, "searches": searches,
                 "heard": {b: round(n * 8070 / 32768 / STRAP_S, 3) for b, n in heard.items()}})


def step_ti(rig):
    """The owner has plugged in the CC26x2 LaunchPad. The Feather is the control."""
    beside = OTHERS.get("ti", "feather")
    runs = rig.running().get(beside)
    rig.ensure(beside, runs if runs in NEEDS["radio direct"] else f"{beside}_direct_new")
    for code in ("old", "new"):
        if not rig.has("track", code=code):
            rig.flash("ti", f"ti_{code}")
            rig.put({"code": code, "track": track(rig, ("ti", beside))})


STEPS = {
    "uart": step_uart, "matter": step_matter, "light": step_light,
    "idle": step_idle, "ends": step_ends, "press": step_press, "ble": step_ble,
    "trim": step_trim,      # its front image leaves the Feather a gear count of 2
    "radio ble": lambda rig: step_radio(rig, "ble"),
    "radio direct": lambda rig: step_radio(rig, "direct"),
    "strap": step_strap, "ti": step_ti,
}
OWNER = ("strap", "ti")         # `run` without a name leaves these out


def why(exc):
    return str(exc) if isinstance(exc, Stop) and str(exc) else f"{type(exc).__name__}: {exc}"


def run(rig, steps):
    """Every step ends with its ports closed and the sticks reset, whatever happened in it."""
    try:
        for name in steps:
            at = rig.now()
            rig.begin(name)
            rig.say(f"== {name}")
            try:
                STEPS[name](rig)
                if not any("stopped" in r for r in rig.of(name)):
                    rig.put({"done": True})
            except Exception as exc:
                rig.put({"stopped": why(exc)})
            except KeyboardInterrupt:
                rig.put({"stopped": "Ctrl+C"})
                raise
            finally:
                rig.close()
            rig.took[name] = rig.now() - at
            rig.say(f"   {name} took {rig.took[name] / 60:.1f} min")
            show(judge(rig.of(name)), lambda x: rig.say("   " + x))
    except KeyboardInterrupt:
        rig.say("Ctrl+C: the sitting ends here. The step goes on when it is started again by its name")
    finally:
        rig.close()
    rig.say("the boards run: " + ", ".join(f"{b} {i or '(not known, perhaps its bootloader)'}"
                                             for b, i in rig.running().items()))
    return judge(rig.rows)


# ── The boards ───────────────────────────────────────────────────────────────

@contextlib.contextmanager
def unbroken():
    """A Ctrl+C in here counts at its end: half a flash leaves a board without an image, and a
    stick that is not reset hangs. One of these in another leaves it to that one."""
    hits = []

    def late(*_):
        hits.append(1)
    if (threading.current_thread() is not threading.main_thread() or
            getattr(signal.getsignal(signal.SIGINT), "__name__", "") == late.__name__):
        yield
        return
    was = signal.signal(signal.SIGINT, late)
    try:
        yield
    finally:
        signal.signal(signal.SIGINT, was)
    if hits:
        raise KeyboardInterrupt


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
        self.scanning, self.only = False, None
        self.radiant_links = {}         # of ant_component_control: its channels on this stick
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
                self.q.append((time.perf_counter(), *got))
                self.there.set()

    def leave(self):
        """From now on only this thread may use the stick: another one stops at its next call."""
        self.only = threading.get_ident()

    def close(self, quiet=True):
        """The stick is reset first, so that nothing goes on in it. Garmin's hangs until it is
        plugged in again if a program leaves it in scan mode."""
        from ant_probe import close_device

        self.leave()
        try:
            if quiet and not self.dead:
                self._restart(1.0)
        except (Stop, OSError):
            pass                        # it is gone: nothing more can be done for it
        finally:
            self.going = False
            self.thread.join(5)
            close_device(self.dev)

    def _next(self, deadline):
        """(when, message, body) or None at the deadline."""
        while True:
            if self.only not in (None, threading.get_ident()):
                raise Stop("the stick is being closed")
            if self.held:
                return self.held.popleft()
            if self.q:
                return self.q.popleft()
            if self.dead:
                raise Stop(f"a stick is gone: {self.dead}")
            left = deadline - time.perf_counter()
            if left <= 0:
                return None
            self.there.clear()
            if not self.q:
                self.there.wait(min(left, 0.2))

    def next_frame(self, deadline):
        """For the tools, whose deadlines are of time.monotonic()."""
        got = self._next(time.perf_counter() + deadline - time.monotonic())
        return None if got is None else got[1:]

    def write(self, _endpoint, data, timeout=None):
        if self.only not in (None, threading.get_ident()):
            raise Stop("the stick is being closed")
        self.dev.write(0x01, data)

    def message(self, mid, body):
        self.write(None, self.w.frame(mid, bytes(body)))

    def cmd(self, mid, body, name):
        """A command and its answer. What else comes meanwhile is kept."""
        for again in (False, True, True):       # libusb0 can lose a short answer
            self.message(mid, body)
            end, aside = time.perf_counter() + 1.0, []
            try:
                while (got := self._next(end)) is not None:
                    _, m, b = got
                    if m == self.w.MESG_RESPONSE_EVENT_ID and len(b) >= 3 and b[1] == mid:
                        # Refused the second time as wrong now: it was done the first time.
                        if b[2] and not (again and b[2] == self.w.CHANNEL_IN_WRONG_STATE):
                            raise Stop(f"{name} refused: 0x{b[2]:02X}")
                        return
                    aside.append(got)
            finally:
                self.held.extendleft(reversed(aside))
        raise Stop(f"{name}: no answer")

    def _restart(self, wait):
        """Ends a scan by closing its channel, and all else by a reset. Did the stick say so?"""
        w = self.w
        for _ in range(3):
            self.q.clear()
            self.held.clear()
            if self.scanning:
                self.message(w.MESG_CLOSE_CHANNEL_ID, [0])
                end = time.perf_counter() + 0.5
                while (got := self._next(end)) is not None:
                    if got[1] == w.MESG_RESPONSE_EVENT_ID and bytes(got[2][:3]) == bytes(
                            [0, w.MESG_EVENT_ID, w.EVENT_CHANNEL_CLOSED]):
                        break
            self.message(w.MESG_SYSTEM_RESET_ID, [0])
            end = time.perf_counter() + wait
            while (got := self._next(end)) is not None:
                if got[1] == w.MESG_STARTUP_MESG_ID:
                    self.scanning = False
                    return True
        return False

    def reset(self):
        from ant_fec_control import ANT_PLUS_KEY

        w = self.w
        if not self._restart(2.0):
            raise Stop("a stick does not answer a reset")
        self.radiant_links.clear()
        time.sleep(0.6)                 # Garmin's stick wants half a second
        self.cmd(w.MESG_ANTLIB_CONFIG_ID, [0, w.LIB_CONFIG_ALL_EXT_FIELDS], "fields")
        self.cmd(w.MESG_NETWORK_KEY_ID, bytes([0]) + ANT_PLUS_KEY, "key")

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
        out, end, w = [], time.perf_counter() + wait, self.w
        while (got := self._next(end if not out else 0)) is not None:
            at, mid, b = got
            if mid in (w.MESG_BROADCAST_DATA_ID, w.MESG_ACKNOWLEDGED_DATA_ID) and b:
                out.append((at, "data", b[0] & 0x1F, bytes(b[1:9])))
            elif mid == w.MESG_RESPONSE_EVENT_ID and len(b) >= 3 and b[1] == w.MESG_EVENT_ID:
                out.append((at, "event", b[0] & 0x1F, b[2]))
        return out

    def scan(self, seconds, devices):
        self.reset()
        self.scanning = True            # before the command: it may count although a Ctrl+C comes
        try:
            return stamps.Scan(self).listen(seconds, list(devices))
        finally:
            with unbroken(), contextlib.suppress(Stop, OSError):    # else the Ctrl+C is forgotten
                self._restart(1.0)

    def answers(self):
        """The first request after the opening: is it answered?"""
        self.message(self.w.MESG_REQUEST_ID, [0, self.w.MESG_CAPABILITIES_ID])
        end = time.perf_counter() + 1.0
        while (got := self._next(end)) is not None:
            if got[1] == self.w.MESG_CAPABILITIES_ID:
                return True
        return False

    def diag(self):
        """0xF7 page 3. A field that this radio does not count is None."""
        return ant_diag.read_pages(self, self, [3], retries=3)["3"]["fields"]

    def flood(self, seconds, rate):
        """Asks for page 3 faster than the line can carry the answers. (whole ones, broken)"""
        w, r = self.w, self.inner
        ask = w.frame(w.MESG_REQUEST_ID, bytes([3, w.MESG_RADIANT_DIAG_ID]))
        broken = r.checksum_errors + r.discarded_bytes
        whole, start, sent = 0, time.perf_counter(), 0

        def count(end):
            n = 0
            while (got := self._next(end)) is not None:
                n += got[1] == w.MESG_RADIANT_DIAG_ID and len(got[2]) == ant_diag.BODY_LEN
            return n
        while (now := time.perf_counter()) < start + seconds:
            while sent < (now - start) * rate:
                self.write(None, ask)
                sent += 1
            whole += count(now + 0.01)
        whole += count(time.perf_counter() + 3.0)
        return whole, r.checksum_errors + r.discarded_bytes - broken


class Shell:
    """A Zephyr shell on a serial port. `at`: when the line that was wanted came."""

    def __init__(self, port, log):
        import serial

        self.s, self.log, self.at = serial.Serial(port, 115200, timeout=0.002, write_timeout=2), log, 0.0
        self.s.dtr = True

    def write(self, line):
        self.s.write(line.encode() + b"\r\n")

    def ask(self, line, want=None, limit=1.5):
        self.s.reset_input_buffer()
        self.write(line)
        got, end, text, found = b"", time.perf_counter() + limit, "", False
        while time.perf_counter() < end:
            new = self.s.read(max(1, self.s.in_waiting))
            if not new:
                continue
            got += new
            text = ANSI.sub("", got.decode("utf-8", "replace"))
            body = text.split("\n", 1)[1] if "\n" in text else ""
            if want and not found and want.search(body):
                found, self.at = True, time.perf_counter()
            if ":~$ " in body and (found or not want):
                break
        self.log.write(got)
        return text

    def close(self):
        with contextlib.suppress(Exception):
            self.s.close()


class Hand:
    """A controller of a gear changer, on a channel of a stick. Without a key it pairs."""

    def __init__(self, port, ch, device, key, window):
        import ant_component as A
        import ant_component_control as C

        self.C = C
        link = C.StickLink(port, port, ch, A.KIND_GEAR_CHANGER, device)
        self.s = C.ComponentSession(link, A.KIND_GEAR_CHANGER, key, out=lambda *_: None)
        if key is None:
            window()
            self.s.pair(A.WINDOW_REMOTE, press=False)
        self.key = self.s.key

    def trim(self, step):
        """One trim. Did it run?"""
        while self.s.link.queue:            # what came while the other channel had its turn
            self.s.pump()
        return bool(self.s.command(self.C.command_fields(self.s.kind, "trim", str(step))).ok)

    def listen(self, seconds):
        self.s.listen(seconds)


def check_lock(lock, holder):
    """The lock is ours, and no other session has one."""
    def text(p):
        return (p / "owner" if p.is_dir() else p).read_text(encoding="utf-8", errors="replace").strip()

    lock = Path(lock)
    if not lock.exists():
        raise Stop(f"no {lock}: take the bench lock first")
    if not holder.strip() or holder not in text(lock):
        raise Stop(f"the lock is not of {holder!r}: it says {text(lock)!r}")
    # <Temp>/claude/<project>/<session>/scratchpad/bench.lock, as every session has it
    if (claude := next((p for p in lock.resolve().parents if p.name == "claude"), None)):
        for other in claude.glob("*/*/scratchpad/bench.lock"):
            if other.resolve() != lock.resolve():
                raise Stop(f"another session holds the bench: {other}: {text(other)!r}")


def twin(image):
    """The image of the same kind for the Feather."""
    return image.replace("promicro", "feather")


class Rig:
    now, sleep = staticmethod(time.perf_counter), staticmethod(time.sleep)

    def __init__(self, images, out, lock, holder):
        check_lock(lock, holder)
        self.images = Path(images).resolve()
        label, file, digests, commits = {}, {}, {}, {"old": set(), "new": set()}
        for line in (self.images / "IMAGES").read_text().splitlines():
            digest, name, says = line.split()
            path = self.images / name
            if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
                raise Stop(f"{name} is not the file in IMAGES")
            stem, _, commit = says.rpartition(".")
            if stem != path.stem:
                raise Stop(f"{name} calls itself {says}: build the images again")
            label[stem], file[stem], digests[stem] = says, path, digest
            commits["old" if stem.endswith("_old") else "new"].add(commit)
        if max(map(len, commits.values())) > 1:
            raise Stop(f"the images are of more than two commits: {commits}")
        self._begin(label, file, digests, Path(out), " ".join(min(c, default="-") for c in commits.values()))

    def _begin(self, label, file, digests, out, commits):
        self.label, self.file, self.digest, self.out = label, file, digests, out
        self.ports, self.shells, self.keys, self.clock, self.jobs = {}, {}, {}, {}, []
        self.rows, self.took, self.step, self.went = [], {}, None, 0.0
        # What each board runs, by checksum, None while that is not known; the images that the
        # Feather let itself be flashed away from; which gear changer the lever is paired with.
        self.state = {"commits": commits, "runs": {}, "proven": [], "paired": None}
        self.log = io.BytesIO()
        if out is None:
            return
        out.mkdir(parents=True, exist_ok=True)
        if (out / "state.json").exists():
            self.state = json.loads((out / "state.json").read_text())
            if self.state["commits"] != commits:
                raise Stop(f"{out} is of the images {self.state['commits']}, these are {commits}: "
                           "give another --out")
        if (out / "rows.jsonl").exists():
            self.rows = [json.loads(x) for x in (out / "rows.jsonl").read_text().splitlines()]
        self.keep()
        self.log = open(out / "console.log", "ab")

    def say(self, text):
        print(time.strftime("%H:%M:%S ") + text, flush=True)

    # the rows and the state, on disk after every change

    def _save(self, name, text):
        if self.out:
            (self.out / (name + ".new")).write_text(text)
            os.replace(self.out / (name + ".new"), self.out / name)

    def of(self, step):
        return [r for r in self.rows if r["step"] == step]

    def begin(self, step):
        """What an earlier try of the step left stays, unless that had ended."""
        self.step = step
        made = {n: self.digest[n] for n in NEEDS[step] if n in self.digest}
        was = self.state.get("made", {})
        if any("done" in r for r in self.of(step)) or was.get(step, made) != made:     # or built anew
            self.rows = [r for r in self.rows if r["step"] != step]
        self.rows = [r for r in self.rows if r["step"] != step or "stopped" not in r]
        self._save("rows.jsonl", "".join(json.dumps(r) + "\n" for r in self.rows))
        self.keep(made={**was, step: made})

    def put(self, row):
        # Through JSON, so that a row is the same whether it was read back or not.
        self.rows.append(json.loads(json.dumps({"step": self.step, "at": round(time.time()), **row})))
        if self.out:
            for name in ("all.jsonl", "rows.jsonl"):
                with open(self.out / name, "a") as f:
                    f.write(json.dumps(self.rows[-1]) + "\n")

    def has(self, part, **keys):
        """Has this step already put this part down?"""
        return any(part in r and all(r.get(k) == v for k, v in keys.items()) for r in self.of(self.step))

    def keep(self, **what):
        self.state.update(what)
        self._save("state.json", json.dumps(self.state))

    def running(self):
        names = {d: n for n, d in self.digest.items()}
        return {b: names.get(d) for b, d in self.state["runs"].items()}

    def _runs(self, board, image):
        self.keep(runs={**self.state["runs"], board: image and self.digest[image]})

    # ports

    def port(self, who):
        if who not in self.ports:
            self._shut(who)
            self.ports[who] = self._open_stick(who)
        return self.ports[who]

    def _open_stick(self, who):
        from ant_probe import FrameReader, open_device

        where, baud = UART.get(who, (None, 0))
        if who == "ti":
            where = self._ti_port()
        serial = GARMIN if who == "garmin" else CONSOLE.get(who)
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                dev = open_device(False, wait_s=15, serial=serial) if where is None else \
                    open_device(False, port=where, baud=baud)
        except (SystemExit, OSError) as exc:
            raise Stop(f"the {who} is not there: {(str(exc).splitlines() or ['?'])[0]}") from None
        return Port(dev, FrameReader(dev))

    @staticmethod
    def _ti_port():
        from serial.tools import list_ports

        for p in list_ports.comports():
            if p.vid == 0x0451 and "User UART" in (p.description or ""):
                return p.device
        raise Stop("no CC26x2 LaunchPad")

    def _open_shell(self, board):
        from ant_two_master import port_of

        port = CONSOLE[board] if CONSOLE[board].startswith("COM") else port_of(CONSOLE[board])
        if not port:
            raise OSError("no port")
        return Shell(port, self.log)

    def _shell(self, board, wait=20.0):
        if board not in self.shells:
            self._shut(board)
            end, said = self.now() + wait, "no port"
            while self.now() < end:
                try:
                    s = self._open_shell(board)
                    try:
                        if any(":~$ " in s.ask("") for _ in range(3)):
                            self.shells[board] = s
                            return s
                        said = "it shows no prompt"
                    finally:
                        if board not in self.shells:
                            s.close()
                except OSError as exc:
                    said = str(exc)
                self.sleep(0.5)
            raise Stop(f"the shell of the {board}: {said}")
        return self.shells[board]

    def ask(self, board, line, want=None, limit=1.5, once=False):
        """What it says to this line, up to the prompt, or with `want` also up to that. `once`:
        the line does something, and is not sent again to a port that went."""
        for _ in (1, 2):
            try:
                return self._shell(board).ask(line, want, limit)
            except OSError:                 # the port went and came: once more
                self._shut(board)
                if once:
                    return ""
        raise Stop(f"the {board} does not answer")

    def look(self, board, line, want):
        """What `want` finds in the answer to a question, or None. One answer can be lost."""
        for _ in range(4):
            if (m := want.search(self.ask(board, line, want))):
                return m
        return None

    def find(self, board, line, want):
        if (m := self.look(board, line, want)):
            return m
        raise Stop(f"the {board}: no answer to `{line}`")

    def told(self, board, line, want, once=False):
        """The numbers of an answer that ends with the board's clock, in seconds, or None."""
        m = want.search(self.ask(board, line, want, once=once))
        if m is None:
            return None
        said = [int(x) / 1000 for x in m.groups()]
        self.clock.setdefault(board, collections.deque(maxlen=8)).append(self.shells[board].at - said[-1])
        return said

    def when(self, board, said):
        """A time of its clock, by ours. The answer that came soonest tells the clock best."""
        return said + min(self.clock[board])

    def _shut(self, board, quiet=True):
        with unbroken():
            if board in self.ports:
                with contextlib.suppress(Exception):
                    self.ports.pop(board).close(quiet)
            if board in self.shells:
                self.shells.pop(board).close()
            self.clock.pop(board, None)

    def close(self):
        """Every port, also after a Ctrl+C or an error. First what `together` started has to
        end: a thread that writes to a closed USB stick opens it again."""
        with unbroken():
            for p in self.ports.values():
                p.leave()
            for t in self.jobs:
                t.join(10)
            self.jobs.clear()
            for board in {*self.ports, *self.shells}:
                self._shut(board)

    def opens(self, board, n):
        """How often a stick opened anew answers the first request."""
        good = 0
        for _ in range(n):
            self._shut(board, quiet=False)
            good += self.port(board).answers()
        return good

    # flashing

    def _program(self, name, line, limit=240, env=None):
        """(exit code, all it said). It runs to its end, also after a Ctrl+C."""
        with unbroken(), tempfile.TemporaryFile() as f:     # a pipe hangs if a child of it lives on
            p = subprocess.Popen([str(x) for x in line], stdin=subprocess.DEVNULL, stdout=f, stderr=subprocess.STDOUT,
                                 env=env, creationflags=getattr(subprocess, "CREATE_NEW_PROCESS_GROUP", 0))
            try:
                rc, late = p.wait(limit), ""
            except subprocess.TimeoutExpired:
                subprocess.run(["taskkill", "/T", "/F", "/PID", str(p.pid)], capture_output=True)
                with contextlib.suppress(subprocess.TimeoutExpired):
                    p.wait(10)
                rc, late = -1, f"\nended after {limit} s\n"
            f.seek(0)
            text = f.read().decode("utf-8", "replace") + late
            with open(self.out / "flash.log", "a", encoding="utf-8") as log:
                log.write(f"== {name} rc {rc}\n{text}\n")
        return rc, text

    def _script(self, name, *args):
        return self._program(f"{name} {args}", ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                                                "-File", REPO / "scripts" / name, *args])

    @staticmethod
    def drive(board):
        """Is the drive of its bootloader there?"""
        import ctypes

        k, name = ctypes.windll.kernel32, ctypes.create_unicode_buffer(64)
        k.SetThreadErrorMode(1, None)       # no window about a card reader without a card
        there = k.GetLogicalDrives()
        for i in range(26):
            root = f"{chr(65 + i)}:\\"
            if there >> i & 1 and k.GetDriveTypeW(root) in (2, 3) and k.GetVolumeInformationW(
                    root, name, 64, None, None, None, None, 0) and name.value == VOLUME[board]:
                return True
        return False

    def _ask_uf2(self, board):
        """Asks it for its bootloader, as a dongle and as one with a shell."""
        import ant_probe

        with contextlib.suppress(SystemExit, OSError), contextlib.redirect_stdout(io.StringIO()):
            if ant_probe.reboot_to_bootloader(ant_probe.open_device(False, serial=CONSOLE[board])) == 0:
                return
        with contextlib.suppress(Stop, OSError):        # the port goes at the one it knows
            shell = self._shell(board, 3)
            for app in ("eq", "rm", "light", "hrm"):
                shell.write(f"{app} uf2")
                self.sleep(0.3)

    def off(self, board):
        """Into its bootloader, by its own request: for the others on the air it is switched off
        then. The drive is the proof. The image that did it, or None if the drive was there."""
        image = self.running().get(board)
        if self.drive(board):
            self.went = self.now()
            self._shut(board)
            self._runs(board, None)
            return None
        for _ in range(3):
            self._shut(board)
            self.went = self.now()
            self._ask_uf2(board)
            self._shut(board)
            end = self.now() + 15
            while self.now() < end:
                if self.drive(board):
                    self._runs(board, None)
                    return image
                self.sleep(0.3)
        raise Stop(f"the {board} does not go into its bootloader: it needs a double-tap on RESET")

    def _uf2(self, board, path):
        """Flashes it over its drive. The image that it left by itself, or None."""
        left = None
        for _ in (1, 2):
            left = self.off(board) or left
            rc, _ = self._script("flash_uf2.ps1", "-Uf2Path", path, "-VolumeLabel", VOLUME[board],
                                 "-TimeoutSeconds", 40)
            if rc == 0:
                return left
            self.say(f"  the {board} did not take it")
        raise Stop(f"the {board} was not flashed; read flash.log")

    def flash(self, board, image, erase=False):
        if image not in self.file:
            raise Stop(f"no image {image}")
        if board == "promicro" and self.digest.get(twin(image)) not in self.state["proven"]:
            raise Stop(f"the Feather has not run {twin(image)} and left it by itself yet")
        self.say(f"  {image} -> {board}{', erased first' if erase else ''}")
        path, left = self.file[image], None
        if board in VOLUME:
            left = self._uf2(board, path)
        else:
            self._shut(board)
            self._runs(board, None)
            if board == "l15":
                self._jlink(path, erase)
            elif all(self._script("flash_ti.ps1", "-HexPath", path)[0] for _ in (1, 2)):
                raise Stop("the LaunchPad was not flashed; read flash.log")
        self.sleep(2)
        if board in VOLUME and image in STICKS and left not in STICKS:
            # On an nRF52 the watchdog of the image before runs on, and resets this one once.
            self.sleep(WATCHDOG_S)
        self._is(board, image)
        # Only now: an image counts as left once the next one has said who it is.
        self._runs(board, image)
        if left and board == "feather" and self.digest[left] not in self.state["proven"]:
            self.keep(proven=[*self.state["proven"], self.digest[left]])

    def _jlink(self, path, erase):
        from ant_two_master import flash_took

        if erase:
            self.keep(paired=None)
        for _ in (1, 2):
            rc, text = self._script("flash_sim_jlink.ps1", "-HexPath", path, "-Serial", L15_JLINK,
                                    *(["-Erase"] if erase else []))
            if rc == 0 and flash_took(text):    # J-Link can exit 0 and have done nothing
                return
        raise Stop("the nRF54L15 was not flashed; read flash.log")

    def _is(self, board, image):
        """The board says which image it runs: its prompt, or the maker's name of its stick. The
        images that speak ANT over a UART only answer a reset, and one has nothing to say it with."""
        if image == "lever_quiet":
            return
        if board == "ti" or "uart" in image:
            self.port(board).reset()
            return
        got = None
        for _ in range(4):
            # A console that has just come up can lose the start of its first line.
            got = (self._maker(board) if image in STICKS else
                   next(iter(PROMPT.findall(self.ask(board, ""))), None)) or got
            if got == self.label[image]:
                return
        raise Stop(f"the {board} says {got}, not {self.label[image]}, after the flash of {image}")

    def _maker(self, board):
        import usb.util

        dev = self.port(board).dev
        with contextlib.suppress(OSError, ValueError):
            return usb.util.get_string(dev, dev.iManufacturer)

    def ensure(self, board, image):
        """Flashes it unless the board runs it, and says so."""
        if self.running().get(board) == image:
            with contextlib.suppress(Stop):
                self._is(board, image)
                return
        self.flash(board, image)

    def prove(self, image, then):
        """The Feather runs `image` and lets itself be flashed with `then`: from now on the Pro
        Micro, which cannot be brought back without hands, may have an image of that kind."""
        if self.digest.get(image) in self.state["proven"]:
            return
        self.ensure("feather", image)
        self.flash("feather", then)
        if self.digest[image] not in self.state["proven"]:
            raise Stop(f"the Feather did not leave {image} by itself")

    def restart(self, board):
        """Did it? (A value that is still there after a restart that was not one says nothing.)"""
        def up():
            return int(self.find(board, "kernel uptime", UPTIME)[1]) / 1000
        was, at = up(), self.now()
        self.went = at
        with contextlib.suppress(OSError):
            self._shell(board).write("kernel reboot cold")
        self.sleep(0.5)
        self._shut(board)
        self.sleep(1.5)
        self._shell(board, 30)
        return up() < min(was, self.now() - at) + 0.5

    def boot(self, board, image, seconds, until):
        """What the console says while and after it is flashed, erased first."""
        import serial

        self._shut(board)
        got, going = [], [True]
        port = serial.Serial(CONSOLE[board], 115200, timeout=0.1)
        port.dtr = True

        def read():
            while going[0]:
                try:
                    got.append(port.read(4096))
                except OSError:
                    time.sleep(0.1)
        t = threading.Thread(target=read, daemon=True)
        t.start()
        try:
            self.say(f"  {image} -> {board}, erased first")
            self._runs(board, None)
            self._jlink(self.file[image], True)
            self._runs(board, image)
            end = self.now() + seconds
            text = ""
            while self.now() < end and not re.search(until, text):
                time.sleep(0.5)
                text = ANSI.sub("", b"".join(got).decode("utf-8", "replace"))
        finally:
            going[0] = False
            t.join(2)
            port.close()
        self.log.write(b"".join(got))
        return text

    # the rest

    def together(self, job):
        """Starts it in a thread. The result waits for its end, and says what was wrong with it."""
        bad = []

        def go():
            try:
                job()
            except Exception as exc:
                bad.append(why(exc))
        t = threading.Thread(target=go, daemon=True)
        self.jobs.append(t)
        t.start()

        def wait():
            end = self.now() + 60
            while t.is_alive() and self.now() < end:
                t.join(0.2)             # in short pieces: Windows holds a Ctrl+C back meanwhile
            return "no end" if t.is_alive() else "; ".join(bad)
        return wait

    def controllers(self, device, pair=True):
        """{board: Hand} of {board: device number}, each on its own channel of the nRF5340's stick."""
        for last in (False, True):
            hands, port = {}, self.port("near")
            try:
                port.reset()
                for ch, (b, number) in enumerate(device.items()):
                    if pair:
                        if b == "feather":
                            self.keep(paired=None)
                        self.ask(b, "eq forget")
                        self.sleep(1)
                    hands[b] = self._hand(port, ch, b, number, None if pair else self.keys[b])
                    self.keys[b] = hands[b].key
                return hands
            except Exception:           # a lost answer is enough
                if last:
                    raise

    def _hand(self, port, ch, board, device, key):
        return Hand(port, ch, device, key, lambda: self.ask(board, "eq pair remote"))

    def light_obeys(self, device):
        self._shut("garmin")
        rc, _ = self._program("ant_light_control", [
            sys.executable, REPO / "tools/ant_light_control.py", "--device", device, "--serial", GARMIN,
            "--do", "connect,mode:6,wait:1,off,disconnect"], 120)
        self.port("garmin").reset()     # it leaves its channel open
        return rc == 0

    def peek(self, image):
        path, est = self.out / "peek.json", self.out / "power.json"
        path.unlink(missing_ok=True)
        est.unlink(missing_ok=True)
        rc, _ = self._script("jlink_peek.ps1", "-Preset", "nrf54l15", "-Serial", L15_JLINK, "-Samples", 200,
                             "-ElfPath", self.images / f"{image}.elf", "-Decode", "-Json", path)
        if rc:
            raise Stop("jlink_peek failed; read flash.log")
        self._program("ant_power_est", [sys.executable, REPO / "tools/ant_power_est.py", "--board", "nrf54l15dk",
                                        "--json", est, path], 60)
        got = json.loads(path.read_text(encoding="utf-8-sig"))
        return idle_row(got, json.loads(est.read_text())["total_ua_known"] if est.exists() else None)

    def prepare(self, near):
        """The nRF5340's network core has to be an ANT stick again, if it is not one."""
        try:
            self.port("near").reset()
            return
        except Stop:
            self._shut("near")
        if near is None:
            raise Stop("the nRF5340 is no ANT stick, and there is no --near-hex")
        self.say("  the ANT stick image -> nRF5340, network core")
        nu = [NRFUTIL / "bin" / "nrfutil.exe", "device"]
        env = {**os.environ, "NRFUTIL_HOME": str(NRFUTIL / "home")}
        for line in (["program", "--serial-number", N53_JLINK, "--core", "network", "--firmware", near,
                      "--options", "chip_erase_mode=ERASE_RANGES_TOUCHED_BY_FIRMWARE,verify=VERIFY_READ"],
                     ["reset", "--serial-number", N53_JLINK]):
            rc, text = self._program("nrfutil", nu + line, 120, env)
            if rc:
                raise Stop(f"nrfutil: {text.strip()[-300:]}")
        self.sleep(2)
        self.port("near").reset()


def idle_row(peek, ua):
    """`wakes`: of the lever alone. The counters are written once a second, which wakes it too, and
    `seq` goes up by 2 each time."""
    s = peek["samples"]
    ends = [x["fields"] for x in (peek.get("diag") or {}).get("snapshots", []) if x.get("ok")]
    wakes = meter = None
    if len(ends) > 1 and ends[-1]["uptime_ms"] > ends[0]["uptime_ms"]:
        rate = 1000 / (ends[-1]["uptime_ms"] - ends[0]["uptime_ms"])
        meter = (ends[-1]["seq"] - ends[0]["seq"]) / 2
        wakes = round(rate * (ends[-1]["idle_entries"] - ends[0]["idle_entries"] - meter), 2)
        meter = round(rate * meter, 2)
    return {"samples": s["valid"], "hfxo": s["hfxo_running"] / max(1, s["valid"]), "wakes": wakes,
            "meter": meter, "ua": ua}


# ── Invented boards ──────────────────────────────────────────────────────────

class FakePort:
    """A stick on the invented air of FakeRig."""

    def __init__(self, rig, who):
        self.rig, self.who = rig, who
        self.masters, self.slaves, self.queue, self.pending = {}, {}, [], {}
        self.windows, self.scanning = [0, 0], False

    def reset(self):
        self.rig.pass_time(0.7)
        self.masters.clear()
        self.slaves.clear()
        self.pending.clear()
        self.queue.clear()

    def leave(self):
        pass

    def close(self, quiet=True):
        if quiet:
            self.masters.clear()
            self.slaves.clear()
        if self.scanning:
            self.rig.harm.append(f"the {self.who} was left in scan mode")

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
        self.scanning = True
        try:
            self.rig.pass_time(1.5 + seconds)
            if self.rig.gone(self.who):
                raise Stop("a stick is gone")
        finally:
            self.scanning = False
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

    def answers(self):
        self.rig.pass_time(0.3)
        return "opens" not in self.rig.bad

    def diag(self):
        """The page as an nRF sends it, read as the tool reads it: two fields are not counted."""
        posted, lost = self.windows
        body = b"".join(n.to_bytes(4, "little") for n in (
            posted, 0, posted - lost, 0, 0, ant_diag.NOT_MEASURED, ant_diag.NOT_MEASURED, 0))
        return ant_diag.decode(bytes([3, 1, 1, 1]) + body)["fields"]

    def flood(self, seconds, rate):
        self.rig.pass_time(seconds + 3)
        if self.rig.gone(self.who):
            raise Stop("a stick is gone")
        return 288 * seconds, 3 if "uart" in self.rig.bad and self.rig.code("l15") == "new" else 0


class FakeShell:
    def __init__(self, rig, board):
        self.rig, self.board, self.at = rig, board, 0.0

    def write(self, line):
        self.ask(line)

    def ask(self, line, want=None, limit=1.5):
        rig = self.rig
        if rig.gone(self.board):
            raise OSError("the port is gone")
        if line and rig.lose and rig.rng.random() < rig.lose:
            if rig.rng.random() < 0.5:      # the answer is lost, not the command
                rig.answer(self.board, line)
            rig.pass_time(limit)
            return f"{line}\r\n"
        rig.pass_time(0.03 if line == "eq gear time" else 0.1)
        text = rig.answer(self.board, line)
        self.at = rig.t
        if want and not want.search(text):
            rig.pass_time(limit)
        name = rig.really.get(self.board)
        return f"{line}\r\n{text}\r\n{rig.label.get(name, 'other.00000000')}:~$ "

    def close(self):
        pass


class FakeHand:
    def __init__(self, rig, board):
        self.rig, self.board, self.key = rig, board, b""

    def trim(self, step):
        self.rig.pass_time(0.4)
        t = self.rig.trims[self.board]
        if t["at"] is not None and self.rig.t - t["at"] > 5:
            t["stored"] = t["now"]
        t["now"] += step
        if "trim" not in self.rig.bad:
            t["at"] = self.rig.t
        return True

    def listen(self, seconds):
        self.rig.pass_time(seconds)


class FakeRig(Rig):
    """Boards on a clock of their own that behave as the code should, except for what `bad`
    names. The Rig above them is the real one. It tests this script, and says nothing about a
    board. The times that a flash and an answer take are those seen on the bench on 2026-12-26.

    `bad`: a limit ("grid": the new code is still fast), or a fault of the bench: "reply" (one
    answer or command in twenty is lost), "port" (the nRF54L15's serial ports are gone from `dies`
    to the end of that step), "flash" (each board refuses its first flash), "uf2" (each request for
    the bootloader is lost once). `break_at`: Ctrl+C then. Both are (step, how many moments of it)."""

    def __init__(self, bad=(), seed=1, say=lambda _: None, dies=("press", 300), break_at=None):
        self.bad, self.rng, self.t, self.say = set(bad), random.Random(seed), 1000.0, say
        names = [n for step in NEEDS.values() for n in step]
        self._begin({n: f"{n}.12345678" for n in names}, dict.fromkeys(names, Path("none")),
                    {n: "sum of " + n for n in names}, None, "invented")
        self.dies, self.break_at, self.moments = dies, break_at, 0
        self.lose = 0.05 if "reply" in self.bad else 0.0
        self.really = {b: "another" for b in (*DUTS, "l15", "ti")}     # what a board does run
        self.drives, self.refused, self.unheard = set(), set(), collections.Counter()
        self.left, self.harm = set(), []        # images that the Feather did leave by itself
        self.air, self.n, self.radio, self.opened, self.held = [], 0, 0.0, 0, None
        self.started = dict.fromkeys(self.really, 0.0)
        self.trims = {b: {"now": 0, "at": None, "stored": 0} for b in DUTS}
        self.gears, self.due = {"gear": 5, "shifts": 0, "began": 0.0}, []       # due: the shifts to come
        self.joined, self.ble_until = False, 0.0

    def is_(self, what, board, old):
        code = self.code(board)
        return old if code == "old" or what in self.bad else 0.0

    def code(self, board):
        return "old" if self.really.get(board, "").endswith("_old") else "new"

    def gone(self, board):
        return board in self.drives or (
            board == "l15" and "port" in self.bad and self.step == self.dies[0] and self.moments > self.dies[1])

    def now(self):
        return self.t

    def sleep(self, s):
        self.pass_time(max(0.0, s))

    def start(self, port, ch):
        self.n += 1
        heapq.heappush(self.air, (self.t + self.rng.random() * port.masters[ch][1] / 32768, self.n, port, ch,
                                  port.masters[ch]))

    def begin(self, step):
        super().begin(step)
        self.moments = 0
        if self.ports or self.shells:
            self.harm.append(f"a port is still open when {step} begins")

    def pass_time(self, s):
        self.moments += 1
        if self.break_at == (self.step, self.moments):
            raise KeyboardInterrupt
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
                p = self.ports.get(b)
                if p and 0 in p.slaves:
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
                if d != device or "deaf" in self.bad and p.who == "feather" and d == 41003 and self.code(p.who) == "new":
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

    def _open_stick(self, who):
        self.pass_time(0.1)
        if self.gone(who):
            raise Stop(f"the {who} is not there")
        return FakePort(self, who)

    def _open_shell(self, board):
        self.pass_time(0.05)
        if self.gone(board):
            raise OSError("no port")
        return FakeShell(self, board)

    def _maker(self, board):
        return self.label.get(self.really[board])

    def drive(self, board):
        return board in self.drives

    def _ask_uf2(self, board):
        self.pass_time(1)
        self.unheard[board] += 1
        if "uf2" in self.bad and self.unheard[board] % 2:
            return
        if self.really[board] is not None:
            self.left.add(self.really[board])
        self.drives.add(board)

    def _script(self, name, *args):
        """The outcome of a flash: the scripts themselves run nowhere here."""
        if name == "flash_uf2.ps1":
            board = next(b for b in DUTS if VOLUME[b] == args[3])
        else:
            board = "l15" if name == "flash_sim_jlink.ps1" else "ti"
        with unbroken():
            self.t += {"l15": 11, "ti": 45}.get(board, 28)
        if board in DUTS and board not in self.drives:
            return 1, "no drive"
        if "flash" in self.bad and board not in self.refused:
            self.refused.add(board)
            return 1, "refused"
        if board == "promicro" and twin(self.next) not in self.left:
            self.harm.append(f"{self.next} -> promicro, and the Feather never left {twin(self.next)}")
        self.drives.discard(board)
        self.really[board], self.started[board] = self.next, self.t
        self.joined = self.joined and "-Erase" not in args
        self.radio, self.opened, self.held = 0.0, 0, None
        return 0, "O.K."

    def flash(self, board, image, erase=False):
        self.next = image
        super().flash(board, image, erase)

    def boot(self, board, image, seconds, until):
        self.next = image
        self._jlink(None, True)
        self._runs(board, image)
        self.pass_time(11)
        return "No Matter fabric at boot: bridge store NOT cleared (clear failed)\n" + (
            "Matter StartServer failed" if "matter" in self.bad else "Matter server started")

    def together(self, job):
        """The scan that follows takes the time; here it takes none."""
        t = self.t
        job()
        self.t = t
        return lambda: ""

    def _hand(self, port, ch, board, device, key):
        self.pass_time(8 if key is None else 2)
        return FakeHand(self, board)

    def light_obeys(self, device):
        self.pass_time(9)
        return True

    def peek(self, image):
        self.pass_time(75)
        return {"samples": 200, "hfxo": 1.0 if "idle" in self.bad else 0.0, "wakes": 0.45, "ua": 3.1}

    def answer(self, board, line):
        if line == "light status":
            return f"#{(5001 if board == 'l15' else 6002) + ('light' in self.bad) * self.rng.randrange(9)} tt 0x01: x"
        if line == "kernel uptime":
            return f"Uptime: {round(1000 * (self.t - self.started[board]))} ms"
        if line == "kernel reboot cold":
            t = self.trims[board]
            if t["at"] is not None and self.t - t["at"] > 5:
                t["stored"] = t["now"]
            t["now"], t["at"] = t["stored"], None
            self.started[board] = self.t
        if line == "eq status":
            return f"kind gear changer (7) device type 0x67 #{20431 + DUTS.index(board)}"
        g = self.gears
        while self.due and self.due[0][0] <= self.t:
            g["began"], step = self.due.pop(0)
            g["gear"] += step
            g["shifts"] += 1
        if line == "eq gear":
            return (f"gear {g['gear']} of 12, requested 255, mode 0, shifts {g['shifts'] & 15}, last state 0\r\n"
                    f"trim {self.trims[board]['now']}, refused easier 0 harder 0")
        if line == "eq gear time":
            return f"began {round(1000 * g['began'])} now {round(1000 * self.t)} ms"
        if line == "rm forget":
            self.joined = False
            return "pairing 0: there was none"
        if line.startswith("rm pair"):
            self.joined, self.ble_until = "pair" not in self.bad, self.t + 31
        elif line.startswith("rm press"):
            _, _, way, ms = line.split()
            at = self.t
            self._press(int(way), int(ms) / 1000)
            clock = "" if self.really["l15"] == "lever_ble" else f", now {round(1000 * at)} ms"
            return f"control {way} pressed for {ms} ms{clock}"
        elif line == "rm status":
            held = self.held and self.held[0] <= self.t < self.held[1]
            is_open = held and "ends" in self.bad or self.t < self.radio
            if self.really["l15"] == "lever_ble":
                state = "unpaired" if not self.joined else "idle" if self.t > self.ble_until else "ready"
                return f"state {state}; joined {self.joined:d}"
            return (f"state {'ready' if self.joined else 'unpaired'};\r\n"
                    f"radio: {'open' if is_open else 'closed'}, opens {self.opened} closes 1")
        return ""

    def _press(self, way, seconds):
        arm = self.really["l15"].partition("_")[2]
        battery, gone = arm in ("b", "b0", "ble"), "feather" in self.drives
        self.ble_until = self.t + 31
        if "shut" not in self.bad:          # else it never opens its radio
            self.opened += self.t >= self.radio
            self.radio = self.t + (0.3 if arm.endswith("0") else 9 if gone else min(seconds, 60) + 3)
        if seconds > 1:
            self.held = (self.t, self.t + seconds)
        if gone or not self.joined or self.rng.random() < (0.3 if battery and "lost" in self.bad else 0.01):
            return
        ms = self.rng.uniform(4, 14) + (8 if self.rng.random() < 0.05 else 0) + (
            6 if battery and "late" in self.bad else 0) + (3500 if arm == "ble" and "late" in self.bad else 0)
        self.due.append((self.t + ms / 1000, 1 if way == 0 else -1))


# ── Main ─────────────────────────────────────────────────────────────────────

def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="do", required=True)
    d = sub.add_parser("dry")
    d.add_argument("--bad", default="", help="what the invented boards do wrong, comma separated (FakeRig)")
    r = sub.add_parser("run")
    r.add_argument("--images", required=True)
    r.add_argument("--out", required=True)
    r.add_argument("--lock", required=True, help="the bench lock, which has to be there")
    r.add_argument("--holder", required=True, help="a text in the lock that says it is yours")
    r.add_argument("--near-hex", help="the ANT stick image for the nRF5340's network core")
    r.add_argument("--no-feather", action="store_true",
                   help="`strap` with the nRF54L15 in its place, `ti` with the Pro Micro")
    r.add_argument("steps", nargs="*", help=", ".join(STEPS))
    j = sub.add_parser("judge")
    j.add_argument("rows")
    a = p.parse_args(argv)
    if getattr(a, "no_feather", False):
        no_feather()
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
        rig = Rig(a.images, a.out, a.lock, a.holder)
        steps = steps or [s for s in STEPS if s not in OWNER and not any("done" in r for r in rig.of(s))]
        lacks = sorted({i for s in steps for i in NEEDS[s]} - set(rig.file))
        if lacks:
            raise Stop(f"no images {', '.join(lacks)}")
        if a.near_hex and not Path(a.near_hex).is_file():
            raise Stop(f"no {a.near_hex}")
        try:
            rig.prepare(a.near_hex)
        except BaseException:
            rig.close()
            raise
    except (Exception, KeyboardInterrupt) as exc:
        print(f"STOPPED: {why(exc)}")
        return 2
    verdicts = run(rig, steps)
    print()
    return show(verdicts)


if __name__ == "__main__":
    sys.exit(main())
