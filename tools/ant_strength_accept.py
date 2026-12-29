#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The sustained strength run of bench block B6 (docs/radiant-strength.md
4.6): 600 attempts at 120 a minute, and whether the sender transmitted the
head page (page 2) of every one.

    python tools/ant_strength_accept.py --port COM14 --log b6_console.log \\
        --stick 006 --received b6_received.txt

It types `eq strength accept` on the component's shell (an image with
CONFIG_EQUIPMENT_STRENGTH_ACCEPT), reads the console until the run's totals,
and judges. About 5 minutes.

The gate is what the radio transmitted, as the sender logs it from its
transmit path. What a receiver missed is radio loss: with --stick an ANT
stick listens and the loss is printed, but it never fails the run (at this
rate a page can go out only once).

    --judge FILE [--received FILE]   judge a saved console log again

Exit status: 0 pass (every attempt's page 2 was sent); 1 fail (one was not);
2 no verdict (the run did not finish, was not the stated run, or the console
log lost lines).
"""

from __future__ import annotations

import argparse
import contextlib
import re
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

# The pass limits (fixed before a counted run).
ATTEMPTS = 600
PERIOD_MS = 500
SPAN_MS = (ATTEMPTS - 1) * PERIOD_MS
SPAN_SLACK_MS = 2000

PASS, FAIL, NO_VERDICT = 0, 1, 2
RUN_TIMEOUT_S = 360.0

SENT = re.compile(r"accept: page2 sent id=(\d+) set=(\d+) n=(\d+)")
DONE = re.compile(r"accept: done attempts=(\d+) first=(\d+) last=(\d+) "
                  r"span_ms=(\d+) sends=(\d+) unique=(\d+) missing=(\d+) "
                  r"dropped=(\d+)")
ABORT = re.compile(r"accept: aborted: (.*)")
START = re.compile(r"accept: start total=(\d+) first=(\d+)")


def head_id(page):
    """The attempt ID of a live head page (page 2, stored bit clear), or
    None."""
    page = bytes(page)
    if len(page) != 8 or page[0] != 2 or page[5] & 0x40:
        return None
    return page[1] | page[2] << 8


def judge(lines, received=None, out=print) -> int:
    """The verdict on a console log; `received` is the set of attempt IDs a
    listener heard, or None for no listener."""
    start = done = abort = None
    sent = []
    for line in lines:
        if m := START.search(line):
            start, done, abort, sent = m, None, None, []
        elif m := SENT.search(line):
            sent.append((int(m.group(1)), int(m.group(3))))
        elif m := DONE.search(line):
            done = m
        elif m := ABORT.search(line):
            abort = m

    def no_verdict(why):
        out(f"NO VERDICT: {why}")
        return NO_VERDICT

    if abort:
        return no_verdict(f"the sender aborted: {abort.group(1).strip()}")
    if start is None:
        return no_verdict("no start line")
    if done is None:
        return no_verdict("no totals line: the run did not finish")
    attempts, first, last, span, sends, unique, missing, dropped = (
        int(x) for x in done.groups())
    out(f"sender: {attempts} attempts (IDs {first}-{last}) in "
        f"{span / 1000:.1f} s; page 2 transmitted {sends} times for "
        f"{unique} attempts; {missing} never; {dropped} dropped from a queue")
    if attempts != ATTEMPTS or last - first != ATTEMPTS - 1 \
            or first != int(start.group(2)):
        return no_verdict(f"not {ATTEMPTS} consecutive attempts")
    if abs(span - SPAN_MS) > SPAN_SLACK_MS:
        return no_verdict(f"not at 120 a minute: {span} ms for "
                          f"{SPAN_MS} ms")
    if unique + missing != attempts:
        return no_verdict("the sender's totals do not add up")

    logged = {i for i, _ in sent}
    want = set(range(first, last + 1))
    whole = (sorted(n for _, n in sent) == list(range(1, sends + 1))
             and len(logged) == unique and logged <= want)
    if received is not None:
        heard = received & want
        out(f"radio loss at the listener: {attempts - len(heard)} of "
            f"{attempts} attempts not heard "
            f"({100.0 * (attempts - len(heard)) / attempts:.1f} %)")
        if whole and (heard - logged):
            return no_verdict("the listener heard attempts the sender did "
                              f"not log as sent: {sorted(heard - logged)[:10]}")
    if missing:
        out(f"FAIL: {missing} attempts whose page 2 was never transmitted"
            + (f": {sorted(want - logged)[:10]}" if whole else ""))
        return FAIL
    if not whole:
        return no_verdict(f"the console log lost lines: {len(sent)} of "
                          f"{sends} transmissions, {len(logged)} of {unique} "
                          "attempts")
    out(f"PASS: page 2 of all {attempts} attempts was transmitted")
    return PASS


def run(console, listener=None, log=None, timeout_s=RUN_TIMEOUT_S,
        clock=time.monotonic):
    """Start the run on `console` (write(bytes), readline() -> bytes) and
    read until its totals. `listener` has recv() -> a page or None. Returns
    (console lines, IDs heard or None)."""
    lines, heard = [], set() if listener else None
    over = threading.Event()

    def listen():
        while not over.is_set() and not getattr(listener, "lost", False):
            got = listener.recv()
            if got is not None and (i := head_id(got[:8])) is not None:
                heard.add(i)

    thread = None
    if listener:
        thread = threading.Thread(target=listen, daemon=True)
        thread.start()
    try:
        console.write(b"\r\neq strength accept\r\n")
        deadline = clock() + timeout_s
        while clock() < deadline:
            raw = console.readline()
            if not raw:
                continue
            line = raw.decode("utf-8", "replace").rstrip()
            lines.append(line)
            if log:
                log.write(line + "\n")
                log.flush()
            if DONE.search(line) or ABORT.search(line):
                break
    finally:
        over.set()
        if thread:
            thread.join(10.0)
    return lines, heard


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--port", help="the component's console (USB CDC)")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--log", help="save the console log here")
    ap.add_argument("--stick", help="ANT stick serial number: also listen")
    ap.add_argument("--stick-port", help="or the stick's serial port")
    ap.add_argument("--device", type=int, default=0,
                    help="the component's device number (0: the first heard)")
    ap.add_argument("--received", help="with --stick, write the attempt IDs "
                    "heard here; with --judge, read them")
    ap.add_argument("--judge", help="judge this saved console log")
    args = ap.parse_args(argv)

    if args.judge:
        heard = None
        if args.received:
            heard = {int(x) for x in
                     Path(args.received).read_text().split()}
        return judge(Path(args.judge).read_text(
            encoding="utf-8", errors="replace").splitlines(), heard)
    if not args.port:
        ap.error("--port or --judge")

    import serial

    listener = dev = log = None
    try:
        if args.stick or args.stick_port:
            import ant_component as A
            import ant_component_control as C
            dev, reader = C.open_stick(args.stick, args.stick_port)
            listener = C.StickLink(dev, reader, 0, A.KIND_STRENGTH,
                                   args.device)
            print(f"listening to strength #{listener.devnum}")
        if args.log:
            log = open(args.log, "w", encoding="utf-8")
        with serial.Serial(args.port, args.baud, timeout=1.0) as console:
            console.dtr = True
            print(f"running: {ATTEMPTS} attempts, about "
                  f"{SPAN_MS / 60000:.0f} minutes")
            lines, heard = run(console, listener, log)
    except (OSError, RuntimeError) as e:
        print(f"NO VERDICT: {e}")
        return NO_VERDICT
    finally:
        if log:
            log.close()
        if listener:
            with contextlib.suppress(Exception):
                listener.close()
        if dev is not None:
            from ant_probe import close_device
            close_device(dev)
    if heard is not None and args.received:
        Path(args.received).write_text(
            "".join(f"{i}\n" for i in sorted(heard)))
    return judge(lines, heard)


if __name__ == "__main__":
    sys.exit(main())
