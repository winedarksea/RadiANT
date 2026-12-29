#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Flash timing of up to three lights: capture the edge log of
tools/flash_timing_fw (nRF5340 DK) and analyse it.

    python tools/flash_timing.py capture --port COM6 --out build/run1.log
    python tools/flash_timing.py analyse build/run1.log --events build/main.jsonl
    python tools/flash_timing.py capture --port COM6 --mode t --seconds 30 --out build/st.log
    python tools/flash_timing.py analyse build/st.log

capture asserts DTR (the DK's VCOM sends nothing without it), prefixes each
line with the host's time and stops after --seconds or Ctrl-C.

analyse pairs the lit segments of every two inputs by their start and reports
both edges' offsets. Every input in --inputs (default all three) must flash and
every pair of them must lock. "Lock" is 8 pairs in a row with both edges within
20 ms. The first lock must come within 5 s: of the main's first mode command
with --events, else of the capture's start (start it with the lights flashing).
The limits apply to every flash after it, up to the main's end.

--events takes the main light's JSON lines (tools/flash_timing_light.py). A
mode change, a silence or a light leaving is a disturbance: the flashes from
2 s before it until the pair has locked again are left out, counted and
reported. It must lock within 5 s of the change, the silence's end or the
reconnection. --resets is how many times a light was reset on purpose; any
other light leaving fails the run. A light that left is left out from 2 s
before its last answer, but never more than 20 s before it is connected again.
Without --events, --seconds states how long the capture was meant to be. The
exit status is 0 only if every limit held.
"""

from __future__ import annotations

import argparse
import json
import math
import statistics
import sys
import time

NAMES = ("d2", "d3", "d4")
# The runbook's limits (docs/evidence/bench/2026-12-29-lights-runbook.md).
LIMIT_P99_US = 10_000
LIMIT_MAX_US = 20_000
LIMIT_RELOCK_US = 5_000_000
LOCK_US = 20_000
LOCK_RUN = 8
# Self-test: one signal into all three inputs.
LIMIT_SELFTEST_US = 2
SELFTEST_PERIOD_US = 250_000

MERGE_US = 5_000          # a shorter dark gap is PWM, and part of one flash
MIN_LIT_US = 5_000        # a shorter flash is a glitch
PAIR_US = 100_000         # starts further apart are not the same flash
MAX_LATENCY_US = 200      # firmware: under half the fastest PWM period
# A flash under way at a mode change may end differently on each light.
EVENT_LEAD_US = 2_000_000
# Every mode under test flashes at least once in 2 s. A longer time without a
# flash is a light that stopped, also when all stop together.
MAX_GAP_US = 3_000_000
# The most a reset may take, from the light's last answer to its reconnection.
# The main looks a light up after 5 s without an answer, then connects it.
LEAVE_MAX_US = 20_000_000
HALF = 1 << 31


# ── Parsing ─────────────────────────────────────────────────────────────


def parse(lines) -> dict:
    """The capture's lines -> records with 64-bit times, and every count that
    says something was lost."""
    log = {"mode": None, "init": {}, "records": [], "heartbeats": [], "bad": [],
           "seq_gaps": 0, "drops": 0, "lost": 0, "max_latency": 0, "before_start": 0}
    seq = None
    now = None
    last_bad = None
    for number, line in enumerate(lines, 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split()
        try:
            host = float(parts[0])
            kind = parts[1]
            if kind == "S":
                # S <version> <mode> <gap_us>
                if log["mode"] is not None or parts[2] != "1":
                    raise ValueError("a second start, or another version")
                log["mode"] = parts[3]
                continue
            f = [int(x) for x in parts[2:]]
            want = {"I": 3, "B": 4, "E": 5, "H": 8}[kind]
            if len(f) != want:
                raise ValueError("field count")
        except (ValueError, IndexError, KeyError):
            if log["mode"] is None:
                log["before_start"] += 1
            else:
                last_bad = number
                log["bad"].append((number, line))
            continue
        if log["mode"] is None:
            log["before_start"] += 1
            continue
        if seq is not None and f[0] != seq + 1:
            log["seq_gaps"] += 1
        seq = f[0]
        if kind == "I":
            log["init"][f[1]] = f[2]
            continue
        t = f[1] if kind == "H" else f[3]
        # A burst's end is up to the burst gap late, so times may step back.
        now = t if now is None else now + ((t - now + HALF) % (1 << 32)) - HALF
        if kind == "H":
            log["drops"] = max(log["drops"], f[2])
            log["lost"] = max(log["lost"], f[3])
            log["max_latency"] = max(log["max_latency"], f[4])
            log["heartbeats"].append((host, now))
        else:
            log["records"].append({"kind": kind, "input": f[1], "level": f[2], "t": now,
                                   "edges": f[4] if kind == "E" else 0})
    # A capture stopped mid-line leaves one partial line at the very end.
    if last_bad is not None and log["bad"][-1][0] == len(lines) and not lines[-1].endswith("\n"):
        log["bad"].pop()
    return log


def segments(log: dict, i: int, active: int) -> dict:
    """Input i's lit segments [(start, end)] and what did not fit."""
    out = {"lit": [], "glitches": [], "chopped": 0, "order": 0, "edges": 0}
    raw = []
    start = None
    open_b = None
    chopped = False
    # Lit at the capture's start: the segment's start is unknown, so it is
    # not used.
    unknown = log["init"].get(i) == active
    for r in log["records"]:
        if r["input"] != i:
            continue
        if r["kind"] == "B":
            open_b = r
            if start is None and not unknown:
                if r["level"] != active:
                    out["order"] += 1
                else:
                    start = r["t"]
                    chopped = False
            continue
        if open_b is None:
            out["order"] += 1
            continue
        open_b = None
        out["edges"] += r["edges"]
        chopped = chopped or r["edges"] > 1
        if r["level"] != active:
            if unknown:
                unknown = False
            elif start is not None:
                raw.append((start, r["t"], chopped))
                start = None
    merged = []
    for s, e, c in raw:
        if merged and s - merged[-1][1] < MERGE_US:
            merged[-1] = (merged[-1][0], e, True)
        else:
            merged.append((s, e, c))
    for s, e, c in merged:
        if e - s < MIN_LIT_US:
            out["glitches"].append((s, e))
        else:
            out["lit"].append((s, e))
            out["chopped"] += c
    return out


# ── Pairing ─────────────────────────────────────────────────────────────


def pair(a: list, b: list, lo: int, hi: int) -> list:
    """Segments of two inputs, by start: [(t, seg_a or None, seg_b or None)]
    in time order, within the time both were watched. A segment with no
    partner near either end of that time is not counted against anyone."""
    a = [s for s in a if lo <= s[0] <= hi]
    b = [s for s in b if lo <= s[0] <= hi]
    out = []
    i = j = 0
    while i < len(a) or j < len(b):
        if i < len(a) and j < len(b) and abs(a[i][0] - b[j][0]) <= PAIR_US \
                and not (i + 1 < len(a) and abs(a[i + 1][0] - b[j][0]) < abs(a[i][0] - b[j][0])) \
                and not (j + 1 < len(b) and abs(b[j + 1][0] - a[i][0]) < abs(a[i][0] - b[j][0])):
            out.append((a[i][0], a[i], b[j]))
            i += 1
            j += 1
            continue
        if j >= len(b) or (i < len(a) and a[i][0] < b[j][0]):
            t, item = a[i][0], (a[i][0], a[i], None)
            i += 1
        else:
            t, item = b[j][0], (b[j][0], None, b[j])
            j += 1
        if lo + PAIR_US <= t <= hi - PAIR_US:
            out.append(item)
    return out


def good(item) -> bool:
    _, a, b = item
    return a is not None and b is not None and abs(b[0] - a[0]) <= LOCK_US \
        and abs(b[1] - a[1]) <= LOCK_US


def lock_from(items: list, begin: int):
    """Index of the first of LOCK_RUN good items in a row at or after `begin`."""
    run = 0
    for k in range(begin, len(items)):
        run = run + 1 if good(items[k]) else 0
        if run == LOCK_RUN:
            return k - LOCK_RUN + 1
    return None


def percentile(values: list, p: float):
    """Nearest rank."""
    if not values:
        return None
    s = sorted(values)
    return s[max(0, math.ceil(p / 100.0 * len(s)) - 1)]


def is_bad(item) -> bool:
    _, a, b = item
    return a is None or b is None or abs(b[0] - a[0]) > LIMIT_MAX_US \
        or abs(b[1] - a[1]) > LIMIT_MAX_US


def relock_time(items: list, since: int, until: int):
    """Time from `since` to the lock that follows the last bad item before
    `until`; 0 if none was bad, None if it never locked again."""
    bad = [k for k, it in enumerate(items) if since <= it[0] < until and is_bad(it)]
    if not bad:
        return 0
    k = lock_from(items, bad[-1] + 1)
    return None if k is None else items[k][0] - since


def merge_spans(spans: list, lo: int, hi: int) -> list:
    """The union of `spans`, cut to [lo, hi]."""
    out = []
    for a, b in sorted((max(a, lo), min(b, hi)) for a, b in spans):
        if a >= b:
            continue
        if out and a <= out[-1][1]:
            out[-1] = (out[-1][0], max(out[-1][1], b))
        else:
            out.append((a, b))
    return out


def inside(t: int, spans: list) -> bool:
    return any(a <= t < b for a, b in spans)


def first_at(items: list, t: int) -> int:
    return next((k for k, it in enumerate(items) if it[0] >= t), len(items))


def analyse_pair(items: list, ready: int, end: int, disturbances: list) -> dict:
    """One pair's figures over [ready, end]. `disturbances`: (label, from,
    reference): flashes from `from` until the pair locks again at or after
    `reference` are left out."""
    r = {"pairs": 0, "before_lock": 0, "only_a": 0, "only_b": 0, "left_out": 0,
         "left_out_bad": 0, "left_out_max": 0, "left_out_us": 0, "abs": [], "start": [],
         "lock_at": None, "first_lock": None, "relocks": [], "drift": {}, "spans": [],
         "judged": []}
    items = [it for it in items if ready <= it[0] <= end]
    k = lock_from(items, 0)
    if k is None:
        r["before_lock"] = len(items)
        return r
    r["lock_at"] = items[k][0]
    r["first_lock"] = r["lock_at"] - ready
    r["before_lock"] = k
    spans = [(ready, r["lock_at"])]
    for label, begin, ref in disturbances:
        j = lock_from(items, first_at(items, ref))
        took = None if j is None else items[j][0] - ref
        r["relocks"].append((label, took))
        ok = took is not None and took <= LIMIT_RELOCK_US
        spans.append((begin, items[j][0] if ok else ref + LIMIT_RELOCK_US))
    spans = merge_spans(spans, ready, end)
    r["spans"] = spans
    r["left_out_us"] = sum(b - a for a, b in spans)
    edges = [ready] + [x for span in spans for x in span] + [end]
    r["judged"] = [(a, b) for a, b in zip(edges[::2], edges[1::2], strict=True) if a < b]
    t0 = items[k][0]
    for item in items:
        t, a, b = item
        if inside(t, spans):
            r["left_out"] += 1
            r["left_out_bad"] += is_bad(item)
            if a and b:
                r["left_out_max"] = max(r["left_out_max"], abs(b[0] - a[0]),
                                        abs(b[1] - a[1]))
            continue
        if a is None:
            r["only_b"] += 1
        elif b is None:
            r["only_a"] += 1
        else:
            r["pairs"] += 1
            r["abs"] += [abs(b[0] - a[0]), abs(b[1] - a[1])]
            r["start"].append(b[0] - a[0])
            r["drift"].setdefault((t - t0) // 60_000_000, []).append(b[0] - a[0])
    return r


def longest_gap(lit: list, judged: list) -> int:
    """The longest time without a flash starting, within the judged spans."""
    worst = 0
    for lo, hi in judged:
        points = [lo] + [s for s, _ in lit if lo <= s <= hi] + [hi]
        worst = max(worst, max(b - a for a, b in zip(points, points[1:], strict=False)))
    return worst


def slope_per_hour(points: list) -> float:
    """Least squares of (minute, median offset us) -> us per hour."""
    if len(points) < 2:
        return 0.0
    mx = sum(p[0] for p in points) / len(points)
    my = sum(p[1] for p in points) / len(points)
    d = sum((p[0] - mx) ** 2 for p in points)
    return 60.0 * sum((p[0] - mx) * (p[1] - my) for p in points) / d


def timeline(events: list, heartbeats: list, resets: int):
    """The main light's events -> (ready, end, [(label, from, reference)],
    failures, leaves), in device time. `ready` or `end` is None if not in the
    events."""
    fail = []
    if not heartbeats:
        return None, None, [], ["no heartbeat to place the main's events"], []
    # The least host minus device time is the least delayed line.
    def device_time(host):
        near = [h - d / 1e6 for h, d in heartbeats if abs(h - host) <= 60.0] \
            or [h - d / 1e6 for h, d in heartbeats]
        return int((host - min(near)) * 1e6)

    ready = end = silent = None
    out = []
    gone = {}                 # index -> (its last answer, silent_s)
    leaves = []
    left = 0
    for e in events:
        t = device_time(e["t"])
        kind = e["event"]
        if kind == "failed":
            fail.append(f"the main gave up: {e.get('reason')}")
        elif kind == "mode":
            if ready is None:
                ready = t
            else:
                out.append((f"mode {e['mode']}", t - EVENT_LEAD_US, t))
        elif kind == "silence":
            silent = t
        elif kind == "silence_end" and silent is not None:
            out.append(("silence", silent - EVENT_LEAD_US, t))
            silent = None
        elif kind == "left":
            quiet_s = e.get("silent_s", 0)
            gone[e["index"]] = (t - int(quiet_s * 1e6), quiet_s)
            left += 1
        elif kind == "connected" and e["index"] in gone:
            last, quiet_s = gone.pop(e["index"])
            away = t - last
            if away > LEAVE_MAX_US:
                fail.append(f"light {e['index']} was away {away / 1e6:.1f} s, over "
                            f"{LEAVE_MAX_US // 1_000_000} s")
            begin = max(last - EVENT_LEAD_US, t - LEAVE_MAX_US)
            out.append((f"reconnect of light {e['index']}", begin, t))
            leaves.append({"index": e["index"], "silent_s": quiet_s,
                           "away_s": round(away / 1e6, 1),
                           "left_out_s": round((t - begin) / 1e6, 1)})
        elif kind == "stuck":
            fail.append(f"lights {e['behind']} still not in mode {e['mode']} at the "
                        "step's end")
        elif kind == "end":
            end = t
    if ready is None:
        fail.append("the main sent no mode command")
    if end is None:
        fail.append("the main did not finish (no end event)")
    if silent is not None:
        fail.append("a silence did not end")
    for index in gone:
        fail.append(f"light {index} left and did not reconnect")
    if left != resets:
        fail.append(f"a light left {left} times, {resets} resets expected")
    return ready, end, out, fail, leaves


def analyse(log: dict, polarity: dict | None = None, events=(), inputs_wanted=NAMES,
            resets: int = 0, length_s: float | None = None) -> dict:
    """The whole report: {'fail': [...], 'inputs': {...}, 'pairs': {...}}."""
    selftest = log["mode"] not in (None, "r")
    pol = dict.fromkeys(NAMES, 1) if selftest else {"d2": 0, "d3": 0, "d4": 1}
    pol.update(polarity or {})
    wanted = list(NAMES) if selftest else [n for n in NAMES if n in inputs_wanted]
    fail = []
    if log["mode"] is None:
        fail.append("no start line")
    if log["bad"]:
        fail.append(f"{len(log['bad'])} unreadable lines, first: {log['bad'][0]}")
    if log["seq_gaps"]:
        fail.append(f"{log['seq_gaps']} gaps in the line numbers")
    if log["drops"]:
        fail.append(f"the board dropped {log['drops']} records")
    if log["lost"]:
        fail.append(f"the board missed edges {log['lost']} times")
    if log["max_latency"] > MAX_LATENCY_US:
        fail.append(f"edge handling took {log['max_latency']} us")
    if not log["heartbeats"]:
        fail.append("no heartbeat: the board's counts are unknown")
    if len(wanted) < 2:
        fail.append("fewer than two inputs asked for")

    inputs = {}
    for i, name in enumerate(NAMES):
        s = segments(log, i, pol[name])
        inputs[name] = s
        if s["order"]:
            fail.append(f"{name}: {s['order']} records out of order")
    times = [r["t"] for r in log["records"]] + [d for _, d in log["heartbeats"]]
    for name in wanted:
        if not inputs[name]["lit"]:
            fail.append(f"{name}: never flashed")
    if not times:
        return {"fail": fail, "inputs": inputs, "pairs": {}, "seconds": 0}
    lo, hi = min(times), max(times)

    ready, end, disturbances, leaves = lo, hi, [], []
    # Heartbeats are a second apart.
    if length_s is not None and hi - lo < length_s * 1e6 - 1_100_000:
        fail.append(f"the capture covers {(hi - lo) / 1e6:.1f} s, under the "
                    f"{length_s:g} s stated")
    if events:
        ready, end, disturbances, more, leaves = timeline(list(events), log["heartbeats"],
                                                          resets)
        fail += more
        if ready is not None and ready < lo:
            fail.append("the capture started after the main's first mode command")
        # Heartbeats are a second apart.
        if end is not None and end > hi + 1_100_000:
            fail.append("the capture ended before the main did")
        ready = lo if ready is None else max(ready, lo)
        end = hi if end is None else min(end, hi)

    pairs = {}
    excused = {}
    for x, a in enumerate(wanted):
        for b in wanted[x + 1:]:
            name = f"{a}-{b}"
            items = pair(inputs[a]["lit"], inputs[b]["lit"], lo, hi)
            r = analyse_pair(items, ready, end, disturbances)
            pairs[name] = r
            excused.setdefault(a, []).append(r["spans"])
            excused.setdefault(b, []).append(r["spans"])
            if r["lock_at"] is None:
                fail.append(f"{name}: never locked")
                continue
            if r["first_lock"] > LIMIT_RELOCK_US:
                fail.append(f"{name}: first lock after {r['first_lock'] / 1e6:.2f} s, "
                            f"over {LIMIT_RELOCK_US // 1_000_000} s")
            if r["only_a"] or r["only_b"]:
                fail.append(f"{name}: flashes without a partner: {r['only_a']} only on {a}, "
                            f"{r['only_b']} only on {b}")
            r["p50"], r["p99"] = percentile(r["abs"], 50), percentile(r["abs"], 99)
            r["max"] = max(r["abs"], default=None)
            r["fixed"] = statistics.median(r["start"]) if r["start"] else None
            limit_p99 = LIMIT_SELFTEST_US if selftest else LIMIT_P99_US
            limit_max = LIMIT_SELFTEST_US if selftest else LIMIT_MAX_US
            if not r["abs"]:
                fail.append(f"{name}: no edges after lock")
            else:
                if r["p99"] > limit_p99:
                    fail.append(f"{name}: P99 {r['p99']} us over {limit_p99}")
                if r["max"] > limit_max:
                    fail.append(f"{name}: max {r['max']} us over {limit_max}")
            for side in (a, b):
                gap = longest_gap(inputs[side]["lit"], r["judged"])
                if gap > MAX_GAP_US:
                    fail.append(f"{name}: {side} did not flash for {gap / 1e6:.1f} s")
            for label, took in r["relocks"]:
                if took is None or took > LIMIT_RELOCK_US:
                    fail.append(f"{name}: after {label}, not locked within "
                                f"{LIMIT_RELOCK_US // 1_000_000} s")
    for name in wanted:
        # A glitch is excused only where every pair of this input leaves it out.
        bad = [g for g in inputs[name]["glitches"]
               if ready <= g[0] <= end
               and not all(inside(g[0], s) for s in excused.get(name, [[]]))]
        if bad:
            fail.append(f"{name}: {len(bad)} glitches (flashes under 5 ms)")
    if selftest and log["mode"] in ("t", "T"):
        for name in wanted:
            starts = [s for s, _ in inputs[name]["lit"]]
            off = [b - a for a, b in zip(starts, starts[1:], strict=False)
                   if abs(b - a - SELFTEST_PERIOD_US) > LIMIT_SELFTEST_US]
            if off:
                fail.append(f"{name}: self-test period wrong {len(off)} times, e.g. {off[0]} us")
    return {"fail": fail, "inputs": inputs, "pairs": pairs, "seconds": (end - ready) / 1e6,
            "leaves": leaves}


def report(log: dict, r: dict, out=print) -> None:
    def ms(us):
        return "-" if us is None else f"{us / 1000.0:.3f}"

    out(f"mode {log['mode']}, {r['seconds']:.1f} s judged or left out; lines: {len(log['bad'])} unreadable, "
        f"{log['before_start']} before start, {log['seq_gaps']} number gaps")
    out(f"board: {log['drops']} dropped, {log['lost']} missed, "
        f"longest edge handling {log['max_latency']} us")
    for name, s in r["inputs"].items():
        out(f"{name}: {len(s['lit'])} flashes ({s['chopped']} chopped), {s['edges']} edges, "
            f"{len(s['glitches'])} glitches")
    for name, p in r["pairs"].items():
        if p["lock_at"] is None:
            out(f"{name}: never locked ({p['before_lock']} flashes)")
            continue
        out(f"{name}: {p['pairs']} pairs judged; first lock after "
            f"{p['first_lock'] / 1e6:.2f} s ({p['before_lock']} flashes before it); "
            f"only first {p['only_a']}, only second {p['only_b']}")
        out(f"  |offset| ms: P50 {ms(p['p50'])}, P99 {ms(p['p99'])}, max {ms(p['max'])} "
            f"({len(p['abs'])} edges); fixed (median, second - first) {ms(p['fixed'])}")
        out(f"  left out: {p['left_out_us'] / 1e6:.1f} s, {p['left_out']} flashes, "
            f"{p['left_out_bad']} bad, worst {ms(p['left_out_max'])} ms")
        for label, took in p["relocks"]:
            out(f"  relock after {label}: "
                f"{'never' if took is None else f'{took / 1e6:.2f} s'}")
        points = [(m, statistics.median(v)) for m, v in sorted(p["drift"].items())]
        if len(points) > 1:
            values = [v for _, v in points]
            out(f"  drift of the fixed offset, per minute: first {ms(values[0])}, last "
                f"{ms(values[-1])}, range {ms(min(values))}..{ms(max(values))}, "
                f"slope {ms(slope_per_hour(points))} ms/h")
    for x in r.get("leaves", []):
        out(f"light {x['index']} left 1 time: silent {x['silent_s']:.1f} s, away "
            f"{x['away_s']:.1f} s, {x['left_out_s']:.1f} s before its return left out")
    for f in r["fail"]:
        out(f"FAIL: {f}")
    out("RESULT: " + ("FAIL" if r["fail"] else "PASS"))


# ── Capture ─────────────────────────────────────────────────────────────


def capture(args) -> int:
    import serial

    with serial.Serial(args.port, 115200, timeout=0.2) as port, \
            open(args.out, "x", encoding="ascii", newline="\n") as out:
        port.dtr = True
        time.sleep(0.5)
        port.reset_input_buffer()
        port.write(args.mode.encode("ascii"))
        # What was on its way before the board restarted is not this capture.
        first = f"S 1 {args.mode} ".encode("ascii")
        buf = b""
        deadline = time.monotonic() + 3.0
        while first not in buf:
            if time.monotonic() > deadline:
                raise SystemExit("no start line from the board: port? firmware?")
            buf += port.read(max(1, port.in_waiting))
        buf = buf[buf.index(first):]
        out.write(f"# flash_timing capture, mode {args.mode}, {time.ctime()}\n")
        end = time.monotonic() + args.seconds if args.seconds else None
        lines = 0
        try:
            while end is None or time.monotonic() < end:
                buf += port.read(max(1, port.in_waiting))
                *done, buf = buf.split(b"\n")
                for raw in done:
                    out.write(f"{time.time():.6f} {raw.decode('ascii', 'replace').strip()}\n")
                    lines += 1
                    if lines % 200 == 0 or b"H " in raw[:2]:
                        out.flush()
        except KeyboardInterrupt:
            pass
        print(f"{lines} lines in {args.out}")
    return 0 if lines else 1


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("capture")
    c.add_argument("--port", required=True)
    c.add_argument("--out", required=True, help="a new file")
    c.add_argument("--mode", default="r", choices=["r", "t", "p", "T", "P"])
    c.add_argument("--seconds", type=float, help="default: until Ctrl-C")
    a = sub.add_parser("analyse")
    a.add_argument("log")
    a.add_argument("--events", help="the main light's JSON lines")
    a.add_argument("--inputs", default=",".join(NAMES),
                   help="the inputs that have a light (default all three)")
    a.add_argument("--resets", type=int, default=0,
                   help="light resets made on purpose during the run")
    a.add_argument("--seconds", type=float,
                   help="without --events: how long the capture was meant to be")
    a.add_argument("--polarity", help="active level per input, e.g. d2=low,d4=high")
    args = ap.parse_args(argv)
    if args.cmd == "capture":
        return capture(args)
    with open(args.log, encoding="ascii", errors="replace", newline="") as f:
        log = parse(f.readlines())
    polarity = {}
    for part in filter(None, (args.polarity or "").split(",")):
        name, _, level = part.partition("=")
        if name not in NAMES or level not in ("low", "high"):
            ap.error(f"--polarity: {part}")
        polarity[name] = 1 if level == "high" else 0
    events = []
    if args.events:
        with open(args.events, encoding="utf-8") as f:
            events = [json.loads(line) for line in f if line.strip()]
    wanted = [n for n in args.inputs.split(",") if n]
    if len(set(wanted)) < 2 or any(n not in NAMES for n in wanted):
        ap.error(f"--inputs: two or three of {','.join(NAMES)}")
    r = analyse(log, polarity, events, wanted, args.resets, args.seconds)
    if not events and log["mode"] == "r" and args.seconds is None:
        r["fail"].append("without --events, state the capture's length with --seconds")
    report(log, r)
    return 1 if r["fail"] else 0


if __name__ == "__main__":
    sys.exit(main())
