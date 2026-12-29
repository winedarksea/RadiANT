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
both edges' offsets. "Lock" is the first of 8 pairs in a row with both edges
within 20 ms; the limits apply from there on. --events takes the main light's
JSON lines (tools/flash_timing_light.py): the time from 2 s before a mode
change, a silence or a light leaving until 5 s after it (or after the silence's
end or the reconnection) is left out of the offset figures, counted on their own, and
must end locked. The exit status is 0 only if every limit held.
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
# A reset light is dark before the main hears it has left.
LEFT_LEAD_US = 5_000_000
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


def analyse_pair(items: list, windows: list) -> dict:
    """One pair's figures. `windows`: (from, to) after disturbances."""
    r = {"pairs": 0, "before_lock": 0, "only_a": 0, "only_b": 0, "in_windows": 0,
         "window_bad": 0, "window_max": 0, "abs": [], "start": [], "lock_at": None,
         "relocks": [], "drift": {}}
    k = lock_from(items, 0)
    if k is None:
        r["before_lock"] = len(items)
        return r
    r["lock_at"] = items[k][0]
    r["before_lock"] = k
    t0 = items[k][0]
    for item in items[k:]:
        t, a, b = item
        if any(lo <= t < hi for lo, hi in windows):
            r["in_windows"] += 1
            r["window_bad"] += is_bad(item)
            if a and b:
                r["window_max"] = max(r["window_max"], abs(b[0] - a[0]), abs(b[1] - a[1]))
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


def slope_per_hour(points: list) -> float:
    """Least squares of (minute, median offset us) -> us per hour."""
    if len(points) < 2:
        return 0.0
    mx = sum(p[0] for p in points) / len(points)
    my = sum(p[1] for p in points) / len(points)
    d = sum((p[0] - mx) ** 2 for p in points)
    return 60.0 * sum((p[0] - mx) * (p[1] - my) for p in points) / d


def event_windows(events: list, heartbeats: list):
    """The main light's events -> [(name, from, to)] in device time."""
    if not heartbeats:
        return []
    # The least host minus device time is the least delayed line.
    def device_time(host):
        near = [h - d / 1e6 for h, d in heartbeats if abs(h - host) <= 60.0] \
            or [h - d / 1e6 for h, d in heartbeats]
        return int((host - min(near)) * 1e6)

    out = []
    silent = None
    gone = {}
    for e in events:
        t = device_time(e["t"])
        if e["event"] == "silence":
            silent = t
        elif e["event"] == "silence_end" and silent is not None:
            out.append(("silence", silent - EVENT_LEAD_US, t + LIMIT_RELOCK_US, t))
            silent = None
        elif e["event"] == "left":
            gone[e["index"]] = t - LEFT_LEAD_US
        elif e["event"] == "connected" and e["index"] in gone:
            out.append((f"reconnect of light {e['index']}", gone.pop(e["index"]),
                        t + LIMIT_RELOCK_US, t))
        elif e["event"] == "mode":
            out.append((f"mode {e['mode']}", t - EVENT_LEAD_US, t + LIMIT_RELOCK_US, t))
    return out


def analyse(log: dict, polarity: dict | None = None, events=()) -> dict:
    """The whole report: {'fail': [...], 'inputs': {...}, 'pairs': {...}}."""
    selftest = log["mode"] not in (None, "r")
    pol = dict.fromkeys(NAMES, 1) if selftest else {"d2": 0, "d3": 0, "d4": 1}
    pol.update(polarity or {})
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

    inputs = {}
    for i, name in enumerate(NAMES):
        s = segments(log, i, pol[name])
        inputs[name] = s
        if s["order"]:
            fail.append(f"{name}: {s['order']} records out of order")
    windows = event_windows(list(events), log["heartbeats"])
    spans = [(w[1], w[2]) for w in windows]
    for name, s in inputs.items():
        bad = [g for g in s["glitches"] if not any(lo <= g[0] < hi for lo, hi in spans)]
        if bad:
            fail.append(f"{name}: {len(bad)} glitches (flashes under 5 ms)")

    times = [r["t"] for r in log["records"]] + [d for _, d in log["heartbeats"]]
    used = [n for n in NAMES if inputs[n]["lit"]]
    if len(used) < 2:
        fail.append(f"fewer than two inputs flashed: {used}")
        return {"fail": fail, "inputs": inputs, "pairs": {}, "seconds": 0}
    if selftest and len(used) != 3:
        fail.append("self-test: an input saw nothing")
    lo, hi = min(times), max(times)

    pairs = {}
    for x, a in enumerate(used):
        for b in used[x + 1:]:
            name = f"{a}-{b}"
            items = pair(inputs[a]["lit"], inputs[b]["lit"], lo, hi)
            r = analyse_pair(items, spans)
            pairs[name] = r
            if r["lock_at"] is None:
                fail.append(f"{name}: never locked")
                continue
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
            for label, w_lo, w_hi, t in windows:
                took = relock_time(items, w_lo, w_hi + 25_000_000)
                # From the disturbance's end, not from the window's lead.
                if took:
                    took = max(0, took - (t - w_lo))
                r["relocks"].append((label, took))
                if took is None or took > LIMIT_RELOCK_US:
                    fail.append(f"{name}: after {label}, not locked within "
                                f"{LIMIT_RELOCK_US // 1_000_000} s")
    if selftest and log["mode"] in ("t", "T"):
        for name in used:
            starts = [s for s, _ in inputs[name]["lit"]]
            off = [b - a for a, b in zip(starts, starts[1:], strict=False)
                   if abs(b - a - SELFTEST_PERIOD_US) > LIMIT_SELFTEST_US]
            if off:
                fail.append(f"{name}: self-test period wrong {len(off)} times, e.g. {off[0]} us")
    return {"fail": fail, "inputs": inputs, "pairs": pairs, "seconds": (hi - lo) / 1e6}


def report(log: dict, r: dict, out=print) -> None:
    def ms(us):
        return "-" if us is None else f"{us / 1000.0:.3f}"

    out(f"mode {log['mode']}, {r['seconds']:.1f} s; lines: {len(log['bad'])} unreadable, "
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
        out(f"{name}: {p['pairs']} pairs, {p['before_lock']} before lock; "
            f"only first {p['only_a']}, only second {p['only_b']}")
        out(f"  |offset| ms: P50 {ms(p['p50'])}, P99 {ms(p['p99'])}, max {ms(p['max'])} "
            f"({len(p['abs'])} edges); fixed (median, second - first) {ms(p['fixed'])}")
        out(f"  left out after disturbances: {p['in_windows']} flashes, {p['window_bad']} bad, "
            f"worst {ms(p['window_max'])} ms")
        for label, took in p["relocks"]:
            out(f"  relock after {label}: "
                f"{'never' if took is None else f'{took / 1e6:.2f} s'}")
        points = [(m, statistics.median(v)) for m, v in sorted(p["drift"].items())]
        if len(points) > 1:
            values = [v for _, v in points]
            out(f"  drift of the fixed offset, per minute: first {ms(values[0])}, last "
                f"{ms(values[-1])}, range {ms(min(values))}..{ms(max(values))}, "
                f"slope {ms(slope_per_hour(points))} ms/h")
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
    r = analyse(log, polarity, events)
    report(log, r)
    return 1 if r["fail"] else 0


if __name__ == "__main__":
    sys.exit(main())
