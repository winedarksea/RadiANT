#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The Bluetooth lever's first press after its link has ended: how many shift, how many are
lost, whether one ever shifts twice or late, and at which step the time goes.

    first_press_bench.py model          # what the timing predicts; no board
    first_press_bench.py dry            # invented boards; no port or probe opened
    first_press_bench.py run @a old     # the old code: is the loss there, and where?
    first_press_bench.py run @a new     # 200 first presses, none lost
    first_press_bench.py run @a long    # 3 presses, each after the real 20 minutes
    first_press_bench.py run @a fix     # 200 with the code after `new` had failed (runbook, section 8)
    first_press_bench.py judge DIR2/rows.jsonl

with @a: --images DIR --out DIR2 --lock FILE --holder TEXT, as tools/side_bench.py, whose
boards, shells and flashing these are. DIR is what scripts/build_first_press.ps1 made.

Boards: nRF54L15 DK (the lever), Feather nRF52840 (the rear gear changer with both radios).
A step that stopped goes on with the next press when it is started again by its name. One that
ended not measured begins a new run, at most 3 in all. One that passed or failed is not run
again. Every run stays in the rows, and a FAIL of any of them stays the verdict.
Exit code: 0 all limits held, 1 one broken, 2 something not measured. The limits and their
reasons: docs/evidence/bench/2026-12-29-first-press-runbook.md
"""

from __future__ import annotations

import argparse
import collections
import json
import random
import re
import sys
import uuid
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import side_bench as B  # noqa: E402
from offset_bench import Stop  # noqa: E402
from two_lever_bench import percentile, ran  # noqa: E402

# ── Fixed before any run (reasons: the runbook) ──────────────────────────────

COUNT = {"old": 80, "new": 200, "long": 3, "fix": 200}
CODE = {"old": "old", "new": "new", "long": "new", "fix": "new"}
IDLE_S = {"old": 6, "new": 6, "long": 1200, "fix": 6}
GAP_S = (0.3, 3.3)          # from the link's end to the press, evenly: six scan intervals
READ_S = 2.5                # from the press to the first look at the gear
LATE_MS = 1300              # a shift later than this after its press is a stale one
REPRODUCED = 3              # lost ones of the old code, at least
WINDOW_SHARE = 0.8          # of them the link came only in a later window
# The component's scan window (eq_ble_scan.h), and how often a lever that sends directed
# advertising at high duty does so, at least (the Core specification's 3.75 ms).
WINDOW_MS, DIRECTED_MS = {"old": 31.25, "new": 31.25, "long": 31.25, "fix": 7.5}, 3.75
# Links are stamped after their window: 95 % of them lie within WINDOW_MS + 4 ms of each
# other (two clocks of whole ms, and the report), and that far no later than PHASE_MS after
# the scan began (the start of the first window is not known, at most some ms).
SPREAD_MS, PHASE_SHARE = {"old": 35, "new": 35, "long": 35, "fix": 12}, 0.95
AGE_MS, SCAN_MS = 1000, 500
# When the first window starts after the scan call depends on the build: 30 to 90 ms later on
# 2026-12-30, so 45 was too early a guess. `fix` has only the first of the two limits.
PHASE_MS = {"old": 45, "new": 45, "long": 45, "fix": SCAN_MS}
UNKNOWN_MOST = {"old": 4, "new": 0, "long": 0, "fix": 2}     # presses with no known end, replaced by others
LOST_MOST = {"new": 0, "long": 0, "fix": 2}      # `fix`: those not known are counted in
RUNS_MOST = 3               # of a step
LOCK_S = 60                 # during a long wait the lock is looked at this often

STEPS = tuple(COUNT)
STAGES = ("advertised", "connected", "secured", "found", "joined", "written", "answered")
for _step in STEPS:
    assert _step not in B.NEEDS         # a name of side_bench.py's own steps
    B.NEEDS[_step] = [f"rear_{CODE[_step]}", f"lever_{CODE[_step]}"]

TIMES = re.compile(r"first (\d+) at (\d+):" + "".join(rf" {s} (-|\d+)" for s in STAGES) +
                   r"; links (\d+) expired (\d+) now (\d+) ms")
LINK = re.compile(r"remote link (\d+) at (\d+) of the scan at (\d+), secured (\d+); not made (\d+) now (\d+) ms")
IDLE = re.compile(r"idle end (\d+) s until")
DOWN = re.compile(r"link (up|down), the last one ended")


# ── What the timing predicts ─────────────────────────────────────────────────

def one_press(rng, interval, window, loss, rest, more=10):
    """One press at any time of the scan interval: (windows missed, ms from the press to its
    write, how far into its window the link came). The lever sends on all three channels at once here, then again after `interval` and
    0 to `more` ms, as Bluetooth asks (0 for directed advertising at high duty). The component listens on one channel for `window` ms in
    every 500. The packet and the answer to it take 0.65 ms, and have to lie inside. `loss`:
    a packet inside is not received. `rest`: from the link to the write."""
    first, t = rng.uniform(0, SCAN_MS), 0.0
    while True:
        since = t - first
        if since >= 0 and since % SCAN_MS <= window - 0.65 and rng.random() >= loss:
            return int(since // SCAN_MS), t + rest, since % SCAN_MS
        t += interval + rng.uniform(0, more)


def predict(interval, window, loss=0.0, rest=300, n=40000, seed=1, more=10):
    """(share that misses at least one window, share lost: the write is due after the age)."""
    rng = random.Random(seed)
    got = [one_press(rng, interval, window, loss, rest, more) for _ in range(n)]
    return sum(m > 0 for m, _, _ in got) / n, sum(t >= AGE_MS for _, t, _ in got) / n


def model(say=print):
    say("interval window packet | a window   | lost, when the link takes this long to its first write")
    say("  ms       ms    loss  | is missed  |  150 ms    300 ms    400 ms")
    for interval, window, more in ((30, 30, 10), (60, 30, 10), (20, 30, 10), (20, 31.25, 10), (20, 45, 10),
                                   (20, 7.5, 10), (DIRECTED_MS, 7.5, 0)):
        for loss in (0.0, 0.01, 0.03, 0.16):
            miss = predict(interval, window, loss, more=more)[0]
            lost = [predict(interval, window, loss, rest, more=more)[1] for rest in (150, 300, 400)]
            say(f"  {interval:3}    {window:5}  {loss:4.0%}  |  {miss:6.1%}    | " +
                "   ".join(f"{x:6.2%}" for x in lost))


# ── The judgement: rows in, (limit, verdict, words) out ──────────────────────

def fate(r):
    """What became of a press. "unread": not known."""
    if r["steps"] is None:
        return "unread"
    if sum(r["steps"]) > 1 or r["steps"][1 - r["way"]] or r.get("after"):
        return "twice"
    if not r["steps"][r["way"]]:
        return "lost"
    if r["ms"] is not None and r["ms"] > LATE_MS:
        return "late"
    # It ran. When, and over a link that was made for it?
    return "unread" if r["ms"] is None or r.get("unsure") or not over_new_link(r) else "ran"


def over_new_link(r):
    """The lever numbers a press only when it has no link (step_press() in main_ble.c), and
    a link clears the stamps from "connected" on. So a number with "connected" and "written"
    after it is a first press. Without one of them nothing proves that, and the press is
    not known. The gear changer has to have made a link of its own for it, and the shift
    cannot be older than the link."""
    a = r["at"]
    return (None not in (r["press"], a["advertised"], a["connected"], a["written"], r["link"], r["scan"])
            and a["connected"] <= a["written"] and r["scan"] <= r["link"] and a["connected"] <= r["ms"])


def missed(r, begin=0):
    """How many whole windows went by before the link, or None when that is not known: no
    link, no stamp of it, a stamp outside any window, or a link that was made twice. The link
    comes in a window (phase() says where in it), and the ones before it were 500 ms apart:
    no need to compare two clocks. `begin`: how long after the scan call the first window
    began (window_begin()). With 0, a press that came between the call and that is one short."""
    into = phase(r)
    if r["at"]["connected"] is None or r["at"]["advertised"] is None or into is None:
        return None
    if into > PHASE_MS[r.get("step", "new")] or r["links"] > 1:
        return None
    return max(0, r["at"]["connected"] - r["at"]["advertised"] - (into - begin) % SCAN_MS) // SCAN_MS


def window_begin(rows, spread):
    """How long after the scan call the first window began, ms: where the links of these rows
    lie closest together. For what is shown, no limit uses it. 0 with fewer than 5 links."""
    at = [p for p in map(phase, rows) if p is not None]
    if len(at) < 5:
        return 0
    return max(sorted(at), key=lambda p: sum((q - p) % SCAN_MS <= spread for q in at))


def phase(r):
    """Where in the component's scan interval the link came, ms."""
    return None if r["link"] is None or r["scan"] is None else (r["link"] - r["scan"]) % SCAN_MS


def spread(rows):
    out = []
    for s in STAGES[1:]:
        ms = sorted(r["at"][s] for r in rows if r["at"][s] is not None)
        if ms:
            out.append(f"{s} {round(percentile(ms, 50))}/{round(percentile(ms, 95))}/{ms[-1]}")
    return "P50/P95/max ms after the press: " + ", ".join(out)


def close_together(at, spread):
    """The most of these phases that lie within `spread` ms of each other, on the circle."""
    return max((sum((q - p) % SCAN_MS <= spread for q in at) for p in at), default=0)


def near_a_neighbour(at, spread):
    """How many of these phases, in the order of the presses, lie within `spread` ms of the
    one before or after. The windows' place in the scan interval drifts by some ms in an hour's
    presses and can jump (2026-12-30), so not all of a run lie together. A link made at any
    time would be near a neighbour 1 time in 10, with 12 ms."""
    def near(p, q):
        return min((p - q) % SCAN_MS, (q - p) % SCAN_MS) <= spread
    return sum(i > 0 and near(p, at[i - 1]) or i + 1 < len(at) and near(p, at[i + 1]) for i, p in enumerate(at))


def chain(r):
    """From the link to the first write, ms, or None."""
    a = r["at"]
    return None if a["connected"] is None or a["written"] is None else a["written"] - a["connected"]


def images_of(step, digest):
    """Which images a step's boards run, for its rows."""
    return " ".join(f"{n}={digest[n][:16]}" for n in B.NEEDS[step])


def flaws(step, rows):
    """What is wrong with the record of one run: words, none when it is whole. Every row is
    there once and in order, the lever's own numbers follow each other, and the step came to
    its end."""
    out = []
    if len({r.get("id") for r in rows}) != 1:
        out.append("rows of more than one run")
    if [r.get("i") for r in rows] != list(range(len(rows))):
        out.append("rows missing, double or in another order")
    if rows[-1].get("done") != sum("pressing" in r for r in rows):
        out.append("it did not come to its end")
    last, blank = None, 0           # the lever's newest number; presses since without one
    for r in rows:
        if "from" in r:
            last, blank = r["from"], 0
        elif "steps" in r and r["press"] is None:
            blank += 1
        elif "steps" in r:
            # A press without a number may or may not have been one of the lever's.
            if last is None or not 1 <= r["press"] - last <= 1 + blank:
                out.append(f"the lever's press {r['press']} follows its press {last}")
            last, blank = r["press"], 0
    return out


def mixed(rows):
    """{step: words}: rows that do not belong together."""
    out, arms = {}, collections.defaultdict(set)
    for r in rows:
        arms[CODE[r["step"]]].add(r.get("images"))
    for step in STEPS:
        mine = [r for r in rows if r["step"] == step]
        runs = [r.get("run") for r in mine]
        say = []
        if {r.get("arm") for r in mine} - {CODE[step]}:
            say.append("rows of the other arm")
        if len(arms[CODE[step]]) > 1 or arms["old"] & arms["new"]:
            say.append("rows of more than one build of this arm")
        if mine and (None in runs or runs != sorted(runs) or
                     sorted(set(runs)) != list(range(1, max(runs) + 1)) or max(runs) > RUNS_MOST):
            say.append(f"not runs 1 to at most {RUNS_MOST}, one after the other")
        if say:
            out[step] = "; ".join(say)
    return out


def judge_run(step, rows, bad):
    """One run of a step. `bad`: what is wrong with its record. Then nothing passes."""
    out = []
    mine = [r for r in rows if "steps" in r]
    # A press that was begun and has no row: the step stopped in the middle of it.
    open_ = max(0, sum("pressing" in r for r in rows) - len(mine))
    if bad:
        out.append((f"{step}: the record", "NOT MEASURED", bad))
    if not mine and not open_:
        return out + [(f"{step}: the presses", "NOT MEASURED", "no press counted")]
    n = collections.Counter(map(fate, mine))
    unknown = n["unread"] + open_
    known = len(mine) - n["unread"]
    words = (f"{known} first presses with a known end: {n['ran']} ran, {n['lost']} lost, "
             f"{n['twice']} twice or the wrong way, {n['late']} late; {unknown} not known")
    whole = not bad and known >= COUNT[step] and unknown <= UNKNOWN_MOST[step]
    if step == "old":
        # Those not known can each be a loss: no FAIL while they could make up the number.
        out.append(("old: the loss is there",
                    "NOT MEASURED" if not whole else "PASS" if n["lost"] >= REPRODUCED else
                    "FAIL" if n["lost"] + unknown < REPRODUCED else "NOT MEASURED", words))
        lost = [r for r in mine if fate(r) == "lost"]
        if len(lost) >= REPRODUCED:
            got = [missed(r) for r in lost]
            late = sum(m is not None and m > 0 for m in got)
            first = sum(m == 0 for m in got)
            out.append(("old: the lost ones were not heard in the first window",
                        "NOT MEASURED" if not whole else "PASS" if late >= WINDOW_SHARE * len(lost) else
                        "FAIL" if first > (1 - WINDOW_SHARE) * len(lost) else "NOT MEASURED",
                        f"{late} of {len(lost)} not, {first} heard, {len(lost) - late - first} not known"))
    else:
        most = LOST_MOST[step]
        # Where some may be lost, one not known counts as lost: it can be one.
        lost = n["lost"] + (unknown if most else 0)
        out.append((f"{step}: {f'at most {most} lost or not known' if most else 'none lost'}, none twice, none late",
                    "FAIL" if lost > most or n["twice"] or n["late"] else
                    "PASS" if whole else "NOT MEASURED", words))
    at = [p for p in map(phase, mine) if p is not None]
    if len(mine) >= 20:
        near = (near_a_neighbour if step == "fix" else close_together)(at, SPREAD_MS[step])
        inside = sum(p <= PHASE_MS[step] for p in at)
        need = PHASE_SHARE * len(mine)
        out.append((f"{step}: links are made in a scan window",
                    "NOT MEASURED" if len(at) < need or not whole else
                    "PASS" if min(near, inside) >= need else "FAIL",
                    f"of {len(mine)}: {len(at)} stamped, {near} within {SPREAD_MS[step]} ms of "
                    f"{'the one before or after' if step == 'fix' else 'each other'}, "
                    f"{inside} within {PHASE_MS[step]} ms of a window's begin"))
    out.append((f"{step}: the images", "-", f"{rows[0].get('images')}, as in IMAGES"))
    out.append((f"{step}: the steps", "-", spread(mine)))
    ms = sorted(x for x in map(chain, mine) if x is not None)
    if ms:
        out.append((f"{step}: link to first write", "-",
                    f"P50/P95/max {round(percentile(ms, 50))}/{round(percentile(ms, 95))}/{ms[-1]} ms"))
    begin = window_begin(mine, SPREAD_MS[step])
    out.append((f"{step}: windows missed", "-", ", ".join(
        f"{'no link' if k is None else k}: {c}" for k, c in sorted(
            collections.Counter(missed(r, begin) for r in mine).items(), key=lambda x: (x[0] is None, x[0] or 0))) +
        f"; links broken and made again: {sum(r['links'] > 1 for r in mine)}"))
    return out


def judge(rows, asked=()):
    """`asked`: the steps that were to run. One with nothing counted is not measured. The last
    run of a step gives its verdict, but a limit that an earlier run broke stays broken."""
    rows, out = settled(rows), []
    wrong = mixed(rows)
    for step in STEPS:
        mine = [r for r in rows if r["step"] == step]
        if not mine:
            if step in asked:
                out.append((f"{step}: the presses", "NOT MEASURED", "no press counted"))
            continue
        runs = {}
        for r in mine:
            runs.setdefault(r.get("run"), []).append(r)
        broken, names = {}, list(runs)
        for run, its in runs.items():
            bad = "; ".join(([wrong[step]] if step in wrong else []) + flaws(step, its))
            got = judge_run(step, its, bad)
            if run != names[-1]:
                for name, verdict, words in got:
                    if verdict == "FAIL":
                        broken[name] = f"run {run}: {words}"
                    if verdict != "-":
                        out.append((f"{name} (run {run})", "-", f"{verdict.lower()}: {words}"))
                continue
            for name, verdict, words in got:
                if name in broken:
                    verdict, words = "FAIL", f"{broken.pop(name)}. Run {run}: {words}"
                out.append((name, verdict, words))
            out += [(name, "FAIL", words) for name, words in broken.items()]
    return out


WHOLE = ("run", "links", "nth")
MAYBE = ("press", "ms", "link", "scan")         # a whole number, or null


def flaw(r):
    """Why this is not a row of this script, or None. A number that is none ("NaN") would hold
    every limit."""
    def whole(x):
        return type(x) is int
    if not isinstance(r, dict) or r.get("step") not in STEPS:
        return "no row of a step"
    if not whole(r.get("run")) or not whole(r.get("i")) or not all(isinstance(r.get(k), str) for k in ("id", "arm", "images")):
        return "it does not say its run, its arm and its images"
    kinds = [k for k in ("from", "pressing", "steps", "again", "unsure", "stopped", "done") if k in r]
    if len(kinds) != 1:
        return "not one thing that happened"
    if kinds[0] not in ("steps", "stopped") and not whole(r[kinds[0]]):
        return f"{kinds[0]} is no number"
    if kinds[0] == "steps":
        at, steps = r.get("at"), r["steps"]
        if (not all(whole(r.get(k)) for k in WHOLE) or r.get("way") not in (0, 1) or
                not all(k in r and (r[k] is None or whole(r[k])) for k in MAYBE) or
                not isinstance(at, dict) or
                not all(s in at and (at[s] is None or whole(at[s])) for s in STAGES) or
                not (steps is None or isinstance(steps, list) and len(steps) == 2 and
                     all(whole(x) and x >= 0 for x in steps))):
            return "a press with a value missing or of the wrong kind"
    return None


def load(path):
    """The rows of a file. Stop, with the number of the line, for one that is none."""
    try:
        lines = Path(path).read_bytes().split(b"\n")
    except OSError as exc:
        raise Stop(f"{path}: {exc.strerror}") from None
    if not lines[-1]:
        lines.pop()                     # what follows the last line's end
    rows = []
    for i, line in enumerate(lines, 1):
        try:
            rows.append(json.loads(line))
            wrong = flaw(rows[-1])
        except ValueError:
            wrong = "cut short, blank or not JSON"
        if wrong:
            raise Stop(f"NOT MEASURED: {path}, line {i} of {len(lines)}: {wrong}")
    return rows


def show(verdicts, say=print):
    for name, verdict, words in verdicts:
        say(f"{verdict:12} {name}: {words}")


def code_of(verdicts):
    got = {v for _, v, _ in verdicts}
    return 1 if "FAIL" in got else 2 if "NOT MEASURED" in got or not got else 0


# ── The steps ────────────────────────────────────────────────────────────────

class First(B.Lever):
    def __init__(self, rig, code):
        super().__init__(rig, ble=True)
        self.rear, self.first = f"rear_{code}", f"lever_{code}"
        self.ends = False           # the lever has to say when its link is really down

    def ready(self, idle_s):
        rig = self.rig
        if rig.state["paired"] != "first press":
            self.pair()
            rig.keep(paired="first press")
        rig.ensure("feather", self.rear)
        rig.ensure("l15", self.first)
        m = rig.look("l15", f"rm idle {idle_s}", IDLE)
        if not m or int(m[1]) != idle_s:
            raise Stop("the lever has no `rm idle`: not an image of build_first_press.ps1")

    def told(self, board, line, want):
        """The answer's numbers (None for "-"), and the board's clock against ours."""
        m = self.rig.look(board, line, want)
        if m is None:
            return None
        got = [None if x == "-" else int(x) for x in m.groups()]
        self.rig.clock.setdefault(board, collections.deque(maxlen=8)).append(
            self.rig.shells[board].at - got[-1] / 1000)
        return got

    def rest(self, limit):
        """Until the link has ended."""
        end = self.rig.now() + limit
        while self.rig.now() < end:
            m = self.rig.look("l15", "rm status", B.STATE)
            # The lever says idle as soon as it wants the link to end. When the answer to
            # that is lost, its side of the link lives on for 4 s, and a press then has
            # no link and cannot call for one. An older image does not say it: good enough
            # for `old` and `new`, but not an image of `fix`.
            if m and m[1] == "idle":
                said = self.rig.ask("l15", "rm times", DOWN)
                down = DOWN.search(said)
                if down and down[1] == "down" or not down and not self.ends:
                    return
                if not down and TIMES.search(said):
                    raise Stop("`rm times` does not say whether the link is down: not an image of the code after the FAIL")
            self.rig.sleep(0.5)
        raise Stop(f"the lever's link does not end within {limit} s")

    def press_first(self, idle_s, gap, nth, check):
        """One press with no link: (its row, the gear before, the gear after). `check` gets the
        gear before. A press the lever did not count is "silent": it had a link, or did not
        take the press, and what it did is not known."""
        rig = self.rig
        # Near the end of a long rest, not every half second: the lever sleeps, as on a bike.
        if idle_s > 60:
            rig.wait(idle_s - 10)
        self.rest(60)
        before, was = self.gear(), self.told("l15", "rm times", TIMES)
        linked = self.told("feather", "eq times", LINK)
        if before is None or was is None or linked is None:
            raise Stop("a board does not say how it stands")
        check(before)
        rig.sleep(gap)
        way = self.way(before)
        rig.held()
        rig.put({"pressing": nth})         # if the step stops now, this press is not known
        rig.ask("l15", f"rm press {way} 80", B.PRESSED_BLE, once=True)
        rig.sleep(READ_S)
        rig.clock.clear()
        after = self.gear()
        t, link = self.told("l15", "rm times", TIMES), self.told("feather", "eq times", LINK)
        steps = ran(before, after) if after else None
        ms = None
        if t is not None and steps and sum(steps):
            began = self.began()
            if began is not None:
                ms = round(1000 * (began - rig.when("l15", t[1] / 1000)))
        at = dict(zip(STAGES, t[2:9] if t else [None] * len(STAGES)))
        if t is None or t[0] != (was[0] + 1) & 0xFFFFFFFF:
            steps = None                    # which press was it, or did the lever not take it?
        silent = t is not None and t[0] == was[0]
        if link is not None and link[0] <= linked[0]:
            link = None                     # of an earlier press
        return {"nth": nth, "press": t[0] if t and not silent else None, "silent": silent,
                "way": way, "gap": round(gap, 3), "steps": steps, "ms": ms, "at": at, "seen": after,
                "links": t[9] if t else 0, "expired": t[10] - was[10] if t else None,
                "link": link[1] if link and at["connected"] is not None else None,
                "scan": link[2] if link else None, "not_made": link[4] if link else None}, before, after


def step(rig, name):
    lever, idle_s = First(rig, CODE[name]), IDLE_S[name]
    lever.ends = name == "fix"
    rig.held()
    rig.changed = frozenset()
    lever.ready(idle_s)
    rows = rig.now_run()
    begun, mine = sum("pressing" in r for r in rows), [r for r in rows if "steps" in r]
    # The gear after the newest press, None when that was not read. "?": no press to look
    # back at, or one that the step stopped in, which is not known anyway.
    last = mine[-1]["seen"] if mine and mine[-1]["nth"] == begun - 1 else "?"
    if "feather" in rig.changed and last != "?":
        last = None                     # flashed since: its count of shifts began anew

    def check(now):
        """A shift between two looks at rest belongs to no press: the one before ran again.
        A look that does not tell leaves that press unknown."""
        if last != "?":
            got = ran(last, now) if last and now else None
            if got != (0, 0):
                rig.put({"unsure" if got is None else "again": begun - 1})

    check(lever.gear() if last != "?" else None)
    last = "?"
    if idle_s > 60 or name == "fix":
        # Not counted: it makes the link that has to end before the first one that is. The
        # lever has just been flashed or told its time, and a press now would follow that. And
        # after a restart the lever looks for the component's handles, once.
        lever.press_ble()
    was = lever.told("l15", "rm times", TIMES)
    if was is None:
        raise Stop("the lever does not say its press's number")
    rig.put({"from": was[0]})
    rng = random.Random(1000 * len(rig.of(name)) + STEPS.index(name))
    while True:
        mine = [r for r in settled(rig.now_run()) if "steps" in r]
        known = sum(fate(r) != "unread" for r in mine)
        # For `new` and `long` one unknown press already rules out a PASS.
        if known >= COUNT[name] or begun - known > UNKNOWN_MOST[name]:
            # The last press can have run a second time as well.
            rig.sleep(GAP_S[1])
            check(lever.gear())
            rig.put({"done": begun})
            return
        row, before, after = lever.press_first(idle_s, rng.uniform(*GAP_S), begun, check)
        begun, last = begun + 1, after
        rig.put(row)
        m, ms = missed({**row, "step": name}, window_begin([*mine, row], SPREAD_MS[name])), chain(row)
        rig.say(f"   {begun}: {fate(row)}{', not counted by the lever' if row['silent'] else ''}; "
                f"window {'?' if m is None else m + 1} ({'?' if phase(row) is None else phase(row)} ms in), "
                f"link after {row['at']['connected']} ms, link to write {'?' if ms is None else ms} ms")


def settled(rows):
    """The rows of a file, with what was seen only after a press put into its row."""
    out, by = [dict(r) for r in rows], {}
    for r in out:
        if "steps" in r:
            by[r["step"], r.get("run"), r["nth"]] = r
        for key, mark in (("again", "after"), ("unsure", "unsure")):
            if key in r and (its := by.get((r["step"], r.get("run"), r[key]))):
                its[mark] = True
    return out


# ── The runs of a step, and the lock ─────────────────────────────────────────

class Unlocked(Stop):
    """The bench is not ours any more: nothing else may run."""


class Runs:
    """Before side_bench.py's Rig, whose begin() forgets a step that had ended. Here every run
    stays. The other steps of side_bench.py do not come here."""

    lock = None                 # (file, holder)
    this, changed = None, frozenset()

    def held(self):
        if self.lock:
            try:
                B.check_lock(*self.lock)
            except (Stop, OSError) as exc:
                raise Unlocked(f"the bench lock: {exc}") from None

    def begin(self, step):
        """The next run of a step, or one that stopped goes on. Stop when it may not run."""
        images, mine = images_of(step, self.digest), self.of(step)
        self.step = step
        if any(r["images"] != images for r in self.rows if r["arm"] == CODE[step]):
            raise Stop("the rows here are of another build: give another --out")
        number, name = 1, uuid.uuid4().hex[:12]
        if mine:
            number, name = mine[-1]["run"], mine[-1]["id"]
            if "done" in mine[-1]:
                code = code_of(judge(mine, [step]))
                if code != 2:
                    raise Stop("it has passed: it is not run again" if code == 0 else
                               "it has FAILED, and is not repeated to get a pass (runbook, section 5)")
                if number >= RUNS_MOST:
                    raise Stop(f"{RUNS_MOST} runs without a result: look for the reason first (runbook, section 5)")
                number, name = number + 1, uuid.uuid4().hex[:12]
        self.held()
        self.this = {"run": number, "id": name, "arm": CODE[step], "images": images}
        self._save("rows.jsonl", "".join(json.dumps(r) + "\n" for r in self.rows))

    def put(self, row):
        super().put({**row, **self.this, "i": len(self.now_run())})

    def now_run(self):
        """The rows of this run, so far."""
        return [r for r in self.of(self.step) if r["id"] == self.this["id"]]

    def wait(self, s):
        """A long sleep, with an eye on the lock."""
        while s > 0:
            self.held()
            self.sleep(min(s, LOCK_S))
            s -= LOCK_S

    def _runs(self, board, image):
        self.changed = self.changed | {board}
        super()._runs(board, image)


class Bench(Runs, B.Rig):
    def __init__(self, images, out, lock, holder):
        self.lock = (lock, holder)
        rows = Path(out) / "rows.jsonl"
        if rows.exists():
            load(rows)                  # says which line is broken
        super().__init__(images, out, lock, holder)


def run(rig, steps):
    try:
        for name in steps:
            try:
                rig.begin(name)
            except Stop as exc:
                rig.say(f"== {name} is not run: {exc}")
                if isinstance(exc, Unlocked):
                    break
                continue
            rig.say(f"== {name}, run {rig.this['run']}")
            gone = False
            try:
                step(rig, name)
            except Exception as exc:
                gone = isinstance(exc, Unlocked)
                rig.put({"stopped": B.why(exc)})
                rig.say(f"   stopped: {B.why(exc)}")
            finally:
                rig.close()
            show(judge(rig.of(name), [name]), lambda x: rig.say("   " + x))
            if gone:
                break
    except KeyboardInterrupt:
        rig.say("Ctrl+C: started again by its name, the step goes on")
    finally:
        rig.close()
    return judge(rig.rows, steps)


# ── Invented boards ──────────────────────────────────────────────────────────

class FakeRig(Runs, B.Rig):
    """A lever and a gear changer with the timing of one_press(), on a clock of their own. It
    tests this script and says nothing about a board. `bad`: "loss" (the new code loses as the
    old), "slow" (the old code loses, but by a slow join and not by a missed window), "twice",
    "stale", "mute" (one answer in ten is lost)."""

    def __init__(self, bad=(), seed=1):
        self.bad, self.rng, self.t, self.said = set(bad), random.Random(seed), 100.0, []
        names = [f"{b}_{c}" for b in ("rear", "lever") for c in ("old", "new")]
        self._begin({n: f"{n}.12345678" for n in names}, dict.fromkeys(names, Path("none")),
                    {n: "sum of " + n for n in names}, None, "invented")
        self.up = {"l15": 5.0, "feather": 77.0}     # when each board started, by our clock
        self.idle, self.ends, self.paired = 1200, 0.0, False
        self.n = self.expired = self.links = 0
        self.pressed, self.at, self.scan = 0.0, dict.fromkeys(STAGES), 77.0
        self.gears, self.due, self.start = {"gear": 5, "shifts": 0}, [], 0.0

    def say(self, text):
        self.said.append(text)

    def now(self):
        return self.t

    def sleep(self, s):
        self.t += max(0.0, s)
        while self.due and self.due[0][0] <= self.t:
            when, way = self.due.pop(0)
            self.gears["gear"] += 1 - 2 * way
            self.gears["shifts"] += 1
            self.start = when

    def flash(self, board, image, erase=False):
        self._runs(board, image)
        if erase:
            self.keep(paired=None)

    def _is(self, board, image):
        pass

    def _shell(self, board, wait=20.0):
        rig = self

        class Shell:
            at = 0.0

            def ask(self, line, want=None, limit=1.5):
                rig.sleep(0.03)
                text = rig.answer(board, line)
                self.at = rig.t
                return "" if "mute" in rig.bad and rig.rng.random() < 0.1 else f"{line}\r\n{text}\r\nx:~$ "

            def close(self):
                pass
        return self.shells.setdefault(board, Shell())

    def clock_of(self, board, t):
        return round(1000 * (t - self.up[board]))

    def _press(self, way):
        old, fix = (self.running()["l15"] or "").endswith("_old"), self.step == "fix"
        slow = old and "slow" in self.bad
        fast = not old and "loss" not in self.bad or slow
        _, wait, into = (one_press(self.rng, DIRECTED_MS, WINDOW_MS["fix"], 0.0, 0, 0) if fix and fast else
                         one_press(self.rng, 20 if fast else 30, 31.25 if fast else 30, 0.0, 0))
        rest = 300 + (600 if slow and self.rng.random() < 0.3 else 0)
        written = wait + rest
        self.n, self.pressed, self.links = self.n + 1, self.t, self.links + 1
        ms = dict(zip(STAGES, (1, wait, wait + 80, wait + rest - 30, wait + rest - 10, written, written + 15)))
        self.scan = self.t + (wait - into) / 1000 - 0.5 * 9
        if written >= AGE_MS:
            self.expired += 2
            ms["written"] = ms["answered"] = None
        else:
            at = self.t + written / 1000
            if "stale" in self.bad and self.rng.random() < 0.05:
                at = self.t + 1.6
            self.due.append((at, way))
            if "twice" in self.bad and self.rng.random() < 0.05:
                self.due.append((at + self.rng.choice((0.3, 4.0)), way))
        self.at = {s: None if v is None else round(v) for s, v in ms.items()}
        self.ends = self.t + self.idle

    def answer(self, board, line):
        now = self.clock_of(board, self.t)
        if line.startswith("rm press"):
            self._press(int(line.split()[2]))
            return f"control {line.split()[2]} pressed for 80 ms"
        if line.startswith("rm idle"):
            self.idle = int(line.split()[2])
            self.ends = min(self.ends, self.t + self.idle)
            return f"idle end {self.idle} s until the next restart"
        if line == "rm pair":
            self.paired, self.ends = True, self.t + self.idle
        if line == "rm status":
            return f"state {'ready' if self.paired and self.t < self.ends else 'idle'}; joined 1"
        if line == "rm times":
            return (f"first {self.n} at {self.clock_of('l15', self.pressed) if self.n else 0}:" +
                    "".join(f" {s} {'-' if v is None else v}" for s, v in self.at.items()) +
                    f"; links 1 expired {self.expired} now {now} ms\r\nlink down, the last one ended at 1, reason 0x16")
        if line == "eq times":
            link = (self.pressed or self.scan) + (self.at["connected"] or 0) / 1000
            return (f"remote link {self.links} at {self.clock_of(board, link)} of the scan at "
                    f"{self.clock_of(board, self.scan)}, secured 0; not made 0 now {now} ms")
        if line == "eq gear":
            return (f"gear {self.gears['gear']} of 12, requested 255, mode 0, shifts {self.gears['shifts'] & 15}, "
                    "last state 3")
        if line == "eq gear time":
            return f"began {self.clock_of(board, self.start)} now {now} ms"
        return "forgotten"


# ── The command line ─────────────────────────────────────────────────────────

def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    s = p.add_subparsers(dest="do", required=True)
    s.add_parser("model")
    d = s.add_parser("dry")
    d.add_argument("--bad", default="")
    r = s.add_parser("run")
    for a in ("--images", "--out", "--lock", "--holder"):
        r.add_argument(a, required=True)
    r.add_argument("steps", nargs="+", choices=STEPS)
    j = s.add_parser("judge")
    j.add_argument("rows")
    j.add_argument("steps", nargs="*", metavar="step", help="those that were to run (old new long)")
    a = p.parse_args(argv)
    if a.do == "model":
        model()
        return 0
    if a.do == "judge":
        if set(a.steps) - set(STEPS):
            p.error(f"a step is one of {', '.join(STEPS)}")
        try:
            got = judge(load(a.rows), a.steps or STEPS[:3])
        except Stop as exc:
            print(exc)
            return 2
    elif a.do == "dry":
        rig = FakeRig([b for b in a.bad.split(",") if b])
        got = run(rig, STEPS)
        print("\n".join(x for x in rig.said if "stopped" in x))
    else:
        try:
            got = run(Bench(a.images, a.out, a.lock, a.holder), a.steps)
        except Stop as exc:
            print(exc)
            return 2
    show(got)
    return code_of(got)


if __name__ == "__main__":
    sys.exit(main())
