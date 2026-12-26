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
lever. The images are changed between blocks, in the order of BLOCKS. A block is refused
when a lever does not run the code that `--code` names.

The limits were fixed before the first run (below, LIMITS). `judge` exits with 0 when all
are met, 1 when one is not, and 2 when too little was measured to say."""

from __future__ import annotations

import argparse
import json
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
MAX_INVALID = 0.05     # of the pairs, and of the lone presses, of each code
LONE_MS = 1.0
LIMITS = [
    "fewer presses lost with the new code than with the old",
    "no press runs twice with the new code",
    "every press that did not run is shown by its lever (new code)",
    "a lone press is no slower: P50 and P95 of each lever within 1 ms of the old code",
]

SETTLE_S = 2.0         # after a press: a press is answered or given up by then
LEVERS = ("a", "b")

# ── What the shells print ────────────────────────────────────────────────────

GEAR = re.compile(r"gear (\d+) of (\d+), requested (\d+)( moving)?, mode \d+.*?"
                  r"shifts (\d+),")
INPUTS = re.compile(r"inputs: presses (\d+) frames (\d+) failed (\d+) expired (\d+)")
ENDS = re.compile(r"presses: (\d+) confirmed, (\d+) unconfirmed, (\d+) given up")


def read_gear(text):
    m = GEAR.search(text)
    if m is None:
        return None
    return {"gear": int(m[1]), "count": int(m[2]), "requested": int(m[3]),
            "moving": m[4] is not None, "shifts": int(m[5])}


def read_lever(text):
    """The counts of `rm status`. The old code has no `presses:` line."""
    m = INPUTS.search(text)
    if m is None:
        return None
    out = dict(zip(("presses", "frames", "failed", "expired"), map(int, m.groups())))
    m = ENDS.search(text)
    out["code"] = "new" if m else "old"
    if m:
        out.update(zip(("confirmed", "unconfirmed", "given_up"), map(int, m.groups())))
    return out


# ── One row ──────────────────────────────────────────────────────────────────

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


def make_row(kind, code, pressed, before, after, was, now, times, gap_ms=None):
    """`pressed`: the levers pressed. `was`, `now`: their counts around it."""
    row = {"row": kind, "code": code, "pressed": "".join(pressed), "gap_ms": gap_ms}
    steps = ran(before, after) if before and after else None
    why = None
    if steps is None:
        why = "the gear could not be read"
    for k in pressed:
        if was.get(k) is None or now.get(k) is None:
            why = f"lever {k}: no counts"
        elif was[k]["code"] != code or now[k]["code"] != code:
            why = f"lever {k} does not run the {code} code"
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
            "unconfirmed": d.get("unconfirmed", 0),
            "given_up": d.get("given_up", 0),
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
    shown = [u["unconfirmed"] + u["given_up"] for u in use]
    return {
        "presses": len(use),
        "executed": sum(u["ran"] > 0 for u in use),
        "doubled": sum(u["ran"] > 1 for u in use),
        "lost": sum(u["ran"] == 0 for u in use),
        "expired": sum(u["expired"] for u in use),
        "unconfirmed": sum(u["unconfirmed"] for u in use),
        "given_up": sum(u["given_up"] for u in use),
        "not_shown": sum(u["ran"] == 0 and s == 0 for u, s in zip(use, shown)),
        "shown_but_ran": sum(u["ran"] > 0 and s > 0 for u, s in zip(use, shown)),
        "timed": len(ms), "p50": percentile(ms, 50), "p95": percentile(ms, 95),
    }


def not_measured(rows):
    """What is missing before anything can be said."""
    out = []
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
            if t["timed"] < (1 - MAX_INVALID) * t["presses"] or t["presses"] < LONE * (
                    1 - MAX_INVALID):
                out.append(f"{code}: lever {lever} has {t['timed']} timed lone presses")
    order = [r["code"] for r in rows]
    turns = sum(a != b for a, b in zip(order, order[1:]))
    if turns < 3:
        out.append("the blocks of old and new code do not alternate")
    return out


def judge(rows):
    """(exit code, lines)"""
    lines = []
    t = {(kind, code, k): tally(rows, kind, code, k)
         for kind in ("pair", "lone") for code in ("old", "new") for k in LEVERS}
    for (kind, code, k), v in t.items():
        lines.append(f"{kind} {code} lever {k}: " +
                     ", ".join(f"{n} {'-' if x is None else x}" for n, x in v.items()))
    missing = not_measured(rows)
    if missing:
        return 2, lines + ["NOT MEASURED: " + m for m in missing]

    def total(kind, code, field):
        return sum(t[kind, code, k][field] for k in LEVERS)

    def rate(code):
        return total("pair", code, "lost") / total("pair", code, "presses")

    slower = [t["lone", "new", k][p] - t["lone", "old", k][p] for k in LEVERS
              for p in ("p50", "p95")]
    met = [
        rate("new") < rate("old"),
        total("pair", "new", "doubled") + total("lone", "new", "doubled") == 0,
        total("pair", "new", "not_shown") + total("lone", "new", "not_shown") == 0,
        all(d <= LONE_MS for d in slower),
    ]
    lines += [f"{'PASS' if ok else 'FAIL'}: {what}" for ok, what in zip(met, LIMITS)]
    lines.append(f"lost: old {rate('old'):.1%}, new {rate('new'):.1%}; lone, new less old: " +
                 ", ".join(f"{d:+.1f}" for d in slower) + " ms (a P50, P95, b P50, P95)")
    n = total("pair", "new", "unconfirmed")
    lines.append(f"unconfirmed with the new code: {n} of {total('pair', 'new', 'presses')} "
                 f"({n / total('pair', 'new', 'presses'):.1%})")
    return (0 if all(met) else 1), lines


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


class Bench:
    """Three shells and the clock of this PC."""

    def __init__(self, a, b, gear):
        self.lever = {"a": Shell(a), "b": Shell(b)}
        self.gear_shell = Shell(gear)

    now = staticmethod(time.perf_counter)
    sleep = staticmethod(time.sleep)

    def gear(self):
        return read_gear(self.gear_shell.ask("eq gear"))

    def counts(self, k):
        return read_lever(self.lever[k].ask("rm status"))

    def press(self, k):
        self.lever[k].write(f"rm press {'ab'.index(k)} 80")


def press_row(bench, kind, code, order, gap_ms):
    """Press the levers of `order`, `gap_ms` apart, and follow the gear changer."""
    was = {k: bench.counts(k) for k in order}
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
    return make_row(kind, code, order, before, after, was, now, times, gap_ms)


def centre(bench):
    """Away from the end gears, where a press runs and nothing shifts."""
    for _ in range(12):
        g = bench.gear()
        if g is None or 3 <= g["gear"] <= g["count"] - 4:
            return
        bench.press("a" if g["gear"] < 3 else "b")
        bench.sleep(1.0)


def run_block(bench, code, pairs, lone, rng, put):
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
    for what in todo:
        centre(bench)
        bench.sleep(rng.uniform(0.0, 0.1))      # any phase of the beacon
        if what == "pair":
            order = rng.sample(LEVERS, 2)
            put(press_row(bench, "pair", code, order, round(rng.uniform(0, 10), 2)))
        else:
            put(press_row(bench, "lone", code, [what], None))


# ── Invented boards, for the dry run and the tests ───────────────────────────

class FakeBench:
    """Boards that behave as told: `lose`, `twice` and `hide` are chances for a press of a
    pair, `ms` the time of a press. It tests this script and says nothing about a lever."""

    def __init__(self, code, rng, lose=0.0, twice=0.0, hide=0.0, ms=10.0, dead=None):
        self.code, self.rng = code, rng
        self.lose, self.twice, self.hide, self.ms, self.dead = lose, twice, hide, ms, dead
        self.t = 0.0
        self.g, self.shifts = 6, 14
        self.n = {k: dict(presses=0, frames=0, failed=0, expired=0, confirmed=0,
                          unconfirmed=0, given_up=0) for k in LEVERS}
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

    def counts(self, k):
        self.t += 0.01
        n = self.n[k]
        text = ("inputs: presses {presses} frames {frames} failed {failed} expired {expired}; "
                "commands 0").format(**n)
        if self.code == "new":
            text += ("\npresses: {confirmed} confirmed, {unconfirmed} unconfirmed, "
                     "{given_up} given up").format(**n)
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
        for i in range(2 if self.rng.random() < self.twice else 1):
            at = self.t + (self.ms + self.rng.uniform(0, 8)) / 1000 + 0.15 * (i + 1)
            self.due.append((at, 1 if k == "a" else -1))


def fake_rows(seed=1, blocks=BLOCKS, pairs=BLOCK_PAIRS, lone=BLOCK_LONE, old=None, new=None):
    rng = random.Random(seed)
    rows = []
    for code in blocks:
        bench = FakeBench(code, rng, **((old if code == "old" else new) or {}))
        run_block(bench, code, pairs, lone, rng, rows.append)
    return rows


# ── The command line ─────────────────────────────────────────────────────────

def load(path):
    with open(path, encoding="utf-8") as f:
        return [json.loads(line) for line in f if line.strip()]


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run", help="one block on the boards")
    r.add_argument("--code", choices=("old", "new"), required=True)
    for port in ("--a", "--b", "--gear", "--out"):
        r.add_argument(port, required=True)
    j = sub.add_parser("judge", help="the limits, over every block")
    j.add_argument("file")
    sub.add_parser("dry", help="the whole run on invented boards")
    args = p.parse_args(argv)
    if args.cmd == "run":
        bench = Bench(args.a, args.b, args.gear)
        with open(args.out, "a", encoding="utf-8", newline="\n") as f:
            def put(row):
                f.write(json.dumps(row) + "\n")
                f.flush()
                print(row, flush=True)

            run_block(bench, args.code, BLOCK_PAIRS, BLOCK_LONE, random.Random(), put)
        return 0
    if args.cmd == "dry":
        print("INVENTED BOARDS: these numbers say nothing about a lever")
        rows = fake_rows(old={"lose": 0.3}, new={"lose": 0.1})
    else:
        rows = load(args.file)
    code, lines = judge(rows)
    print("\n".join(lines))
    return code


if __name__ == "__main__":
    sys.exit(main())
