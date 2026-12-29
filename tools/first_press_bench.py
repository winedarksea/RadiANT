#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The Bluetooth lever's first press after its link has ended: how many shift, how many are
lost, whether one ever shifts twice or late, and at which step the time goes.

    first_press_bench.py model          # what the timing predicts; no board
    first_press_bench.py dry            # invented boards; no port or probe opened
    first_press_bench.py run @a old     # the old code: is the loss there, and where?
    first_press_bench.py run @a new     # 200 first presses, none lost
    first_press_bench.py run @a long    # 3 presses, each after the real 20 minutes
    first_press_bench.py judge DIR2/rows.jsonl

with @a: --images DIR --out DIR2 --lock FILE --holder TEXT, as tools/side_bench.py, whose
boards, shells and flashing these are. DIR is what scripts/build_first_press.ps1 made.

Boards: nRF54L15 DK (the lever), Feather nRF52840 (the rear gear changer with both radios).
A step that stopped goes on with the next press when it is started again by its name.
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
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import side_bench as B  # noqa: E402
from offset_bench import Stop  # noqa: E402
from two_lever_bench import percentile, ran  # noqa: E402

# ── Fixed before any run (reasons: the runbook) ──────────────────────────────

COUNT = {"old": 80, "new": 200, "long": 3}
CODE = {"old": "old", "new": "new", "long": "new"}
IDLE_S = {"old": 6, "new": 6, "long": 1200}
GAP_S = (0.3, 3.3)          # from the link's end to the press, evenly: six scan intervals
READ_S = 2.5                # from the press to the first look at the gear
LATE_MS = 1300              # a shift later than this after its press is a stale one
REPRODUCED = 3              # lost ones of the old code, at least
WINDOW_SHARE = 0.8          # of them the link came only in a later window
WINDOW_MS = 31.25           # the component's scan window (eq_ble_scan.h)
# Links are stamped after their window: 95 % of them lie within WINDOW_MS + 4 ms of each
# other (two clocks of whole ms, and the report), and that far no later than PHASE_MS after
# the scan began (the start of the first window is not known, at most some ms).
SPREAD_MS, PHASE_MS, PHASE_SHARE = 35, 45, 0.95
UNKNOWN_MOST = 4            # of `old`: presses with no known end, replaced by others
AGE_MS, SCAN_MS = 1000, 500

STEPS = tuple(COUNT)
STAGES = ("advertised", "connected", "secured", "found", "joined", "written", "answered")
for _step in STEPS:
    assert _step not in B.NEEDS         # a name of side_bench.py's own steps
    B.NEEDS[_step] = [f"rear_{CODE[_step]}", f"lever_{CODE[_step]}"]

TIMES = re.compile(r"first (\d+) at (\d+):" + "".join(rf" {s} (-|\d+)" for s in STAGES) +
                   r"; links (\d+) expired (\d+) now (\d+) ms")
LINK = re.compile(r"remote link (\d+) at (\d+) of the scan at (\d+), secured (\d+); not made (\d+) now (\d+) ms")
IDLE = re.compile(r"idle end (\d+) s until")


# ── What the timing predicts ─────────────────────────────────────────────────

def one_press(rng, interval, window, loss, rest):
    """One press at any time of the scan interval: (windows missed, ms from the press to its
    write, how far into its window the link came). The lever sends on all three channels at once here, then again after `interval` and
    0 to 10 ms more, as Bluetooth asks. The component listens on one channel for `window` ms in
    every 500. The packet and the answer to it take 0.65 ms, and have to lie inside. `loss`:
    a packet inside is not received. `rest`: from the link to the write."""
    first, t = rng.uniform(0, SCAN_MS), 0.0
    while True:
        since = t - first
        if since >= 0 and since % SCAN_MS <= window - 0.65 and rng.random() >= loss:
            return int(since // SCAN_MS), t + rest, since % SCAN_MS
        t += interval + rng.uniform(0, 10)


def predict(interval, window, loss=0.0, rest=300, n=40000, seed=1):
    """(share that misses at least one window, share lost: the write is due after the age)."""
    rng = random.Random(seed)
    got = [one_press(rng, interval, window, loss, rest) for _ in range(n)]
    return sum(m > 0 for m, _, _ in got) / n, sum(t >= AGE_MS for _, t, _ in got) / n


def model(say=print):
    say("interval window packet | a window   | lost, when the link takes this long to its first write")
    say("  ms       ms    loss  | is missed  |  150 ms    300 ms    400 ms")
    for interval, window in ((30, 30), (60, 30), (20, 30), (20, 31.25), (20, 45)):
        for loss in (0.0, 0.01, 0.03):
            miss = predict(interval, window, loss)[0]
            lost = [predict(interval, window, loss, rest)[1] for rest in (150, 300, 400)]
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
    # it ran, but nobody can say when, or whether it ran again
    return "unread" if r["ms"] is None or r.get("unsure") else "ran"


def missed(r):
    """How many whole windows went by before the link, or None when that is not known: no
    link, no stamp of it, a stamp outside any window, or a link that was made twice. The link
    comes in a window (phase() says where in it), and the ones before it were 500 ms apart:
    no need to compare two clocks."""
    into = phase(r)
    if r["at"]["connected"] is None or r["at"]["advertised"] is None or into is None:
        return None
    if into > PHASE_MS or r["links"] > 1:
        return None
    return max(0, r["at"]["connected"] - r["at"]["advertised"] - into) // SCAN_MS


def phase(r):
    """Where in the component's scan interval the link came, ms."""
    return (r["link"] - r["scan"]) % SCAN_MS if r["link"] is not None else None


def spread(rows):
    out = []
    for s in STAGES[1:]:
        ms = sorted(r["at"][s] for r in rows if r["at"][s] is not None)
        if ms:
            out.append(f"{s} {round(percentile(ms, 50))}/{round(percentile(ms, 95))}/{ms[-1]}")
    return "P50/P95/max ms after the press: " + ", ".join(out)


def close_together(at):
    """The most of these phases that lie within SPREAD_MS of each other, on the circle."""
    return max((sum((q - p) % SCAN_MS <= SPREAD_MS for q in at) for p in at), default=0)


def chain(r):
    """From the link to the first write, ms, or None."""
    a = r["at"]
    return None if a["connected"] is None or a["written"] is None else a["written"] - a["connected"]


def judge(rows, asked=()):
    """`asked`: the steps that were to run. One with nothing counted is not measured."""
    out = []
    for step in STEPS:
        mine = [r for r in rows if r["step"] == step and "steps" in r]
        # A press that was begun and has no row: the step stopped in the middle of it.
        open_ = max(0, sum(r["step"] == step and "pressing" in r for r in rows) - len(mine))
        if not mine and not open_:
            if step in asked or any(r["step"] == step for r in rows):
                out.append((f"{step}: the presses", "NOT MEASURED", "no press counted"))
            continue
        n = collections.Counter(map(fate, mine))
        unknown = n["unread"] + open_
        known = len(mine) - n["unread"]
        words = (f"{known} first presses with a known end: {n['ran']} ran, {n['lost']} lost, "
                 f"{n['twice']} twice or the wrong way, {n['late']} late; {unknown} not known")
        wrong = n["twice"] + n["late"]
        if step == "old":
            # Those not known can each be a loss: no FAIL while they could make up the number.
            verdict = ("PASS" if n["lost"] >= REPRODUCED else
                       "FAIL" if known >= COUNT[step] and n["lost"] + unknown < REPRODUCED else
                       "NOT MEASURED")
            out.append(("old: the loss is there", verdict, words))
            lost = [r for r in mine if fate(r) == "lost"]
            if len(lost) >= REPRODUCED:
                got = [missed(r) for r in lost]
                late = sum(m is not None and m > 0 for m in got)
                first = sum(m == 0 for m in got)
                out.append(("old: the lost ones were not heard in the first window",
                            "PASS" if late >= WINDOW_SHARE * len(lost) else
                            "FAIL" if first > (1 - WINDOW_SHARE) * len(lost) else "NOT MEASURED",
                            f"{late} of {len(lost)} not, {first} heard, {len(lost) - late - first} not known"))
        else:
            out.append((f"{step}: none lost, none twice, none late",
                        "FAIL" if n["lost"] or wrong else
                        "PASS" if known >= COUNT[step] and not unknown else "NOT MEASURED", words))
        at = [p for p in map(phase, mine) if p is not None]
        if len(mine) >= 20:
            near, inside = close_together(at), sum(p <= PHASE_MS for p in at)
            need = PHASE_SHARE * len(mine)
            out.append((f"{step}: links are made in a scan window",
                        "PASS" if min(near, inside) >= need else
                        "NOT MEASURED" if len(at) < need else "FAIL",
                        f"of {len(mine)}: {len(at)} stamped, {near} within {SPREAD_MS} ms of each other, "
                        f"{inside} within {PHASE_MS} ms of a window's begin"))
        out.append((f"{step}: the steps", "-", spread(mine)))
        ms = sorted(x for x in map(chain, mine) if x is not None)
        if ms:
            out.append((f"{step}: link to first write", "-",
                        f"P50/P95/max {round(percentile(ms, 50))}/{round(percentile(ms, 95))}/{ms[-1]} ms"))
        out.append((f"{step}: windows missed", "-", ", ".join(
            f"{'no link' if k is None else k}: {c}" for k, c in sorted(
                collections.Counter(map(missed, mine)).items(), key=lambda x: (x[0] is None, x[0] or 0))) +
            f"; links broken and made again: {sum(r['links'] > 1 for r in mine)}"))
    return out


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
            if m and m[1] == "idle":
                return
            self.rig.sleep(0.5)
        raise Stop(f"the lever's link does not end within {limit} s")

    def press_first(self, idle_s, gap):
        """One press with no link: (its row, the gear before, the gear after). A press the
        lever did not count is "silent": what it did is not known."""
        rig = self.rig
        # Near the end of a long rest, not every half second: the lever sleeps, as on a bike.
        if idle_s > 60:
            rig.sleep(idle_s - 10)
        self.rest(60)
        before, was = self.gear(), self.told("l15", "rm times", TIMES)
        if before is None or was is None:
            raise Stop("a board does not say how it stands")
        rig.sleep(gap)
        way = self.way(before)
        rig.put({"pressing": True})         # if the step stops now, this press is not known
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
        return {"way": way, "gap": round(gap, 3), "steps": steps, "ms": ms, "at": at, "seen": after,
                "silent": t is not None and t[0] == was[0],
                "links": t[9] if t else 0, "expired": t[10] - was[10] if t else None,
                "link": link[1] if link and at["connected"] is not None else None,
                "scan": link[2] if link else None, "not_made": link[4] if link else None}, before, after


def step(rig, name):
    lever, idle_s = First(rig, CODE[name]), IDLE_S[name]
    lever.ready(idle_s)
    if idle_s > 60:
        # Not counted: it makes the link that has to end before the first one that is. The
        # lever has just been flashed or told its time, and a press now would follow that.
        lever.press_ble()
    seed = 1000 * len(rig.of(name)) + STEPS.index(name)
    rng = random.Random(seed)
    mine = [r for r in rig.of(name) if "steps" in r]
    last = mine[-1]["seen"] if mine else None           # a step that goes on

    def check(now):
        """A shift between two looks at rest belongs to no press: the one before ran again.
        A look that does not tell leaves that press unknown."""
        n = sum("steps" in r for r in rig.of(name))
        if n:
            got = ran(last, now) if last and now else None
            if got != (0, 0):
                rig.put({"unsure" if got is None else "again": n - 1})

    while True:
        mine = [r for r in settled(rig.of(name)) if "steps" in r]
        stopped_in = max(0, sum("pressing" in r for r in rig.of(name)) - len(mine))
        unknown = sum(fate(r) == "unread" for r in mine) + stopped_in
        # For `new` and `long` one unknown press already rules out a PASS.
        if len(mine) - unknown + stopped_in >= COUNT[name] or unknown > (UNKNOWN_MOST if name == "old" else 0):
            # The last press can have run a second time as well.
            rig.sleep(GAP_S[1])
            check(lever.gear())
            return
        row, before, after = lever.press_first(idle_s, rng.uniform(*GAP_S))
        check(before)
        last = after
        rig.put(row)
        n = len(mine) + 1
        m, ms = missed(row), chain(row)
        rig.say(f"   {n}: {fate(row)}{', not counted by the lever' if row['silent'] else ''}; "
                f"window {'?' if m is None else m + 1} ({'?' if phase(row) is None else phase(row)} ms in), "
                f"link after {row['at']['connected']} ms, link to write {'?' if ms is None else ms} ms")


def settled(rows):
    """The rows of a file, with what was seen only after a press put into its row."""
    out, by = [dict(r) for r in rows], collections.defaultdict(list)
    for r in out:
        if "steps" in r:
            by[r["step"]].append(r)
        else:
            for key, mark in (("again", "after"), ("unsure", "unsure")):
                if key in r and 0 <= r[key] < len(by[r["step"]]):
                    by[r["step"]][r[key]][mark] = True
    return out


def run(rig, steps):
    try:
        for name in steps:
            rig.begin(name)
            rig.say(f"== {name}")
            try:
                step(rig, name)
                rig.put({"done": True})
            except Exception as exc:
                rig.put({"stopped": B.why(exc)})
                rig.say(f"   stopped: {B.why(exc)}")
            finally:
                rig.close()
            show(judge([r for r in settled(rig.rows) if r["step"] == name], [name]),
                 lambda x: rig.say("   " + x))
    except KeyboardInterrupt:
        rig.say("Ctrl+C: started again by its name, the step goes on")
    finally:
        rig.close()
    return judge(settled(rig.rows), steps)


# ── Invented boards ──────────────────────────────────────────────────────────

class FakeRig(B.Rig):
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
        self.pressed, self.at, self.scan = 0.0, dict.fromkeys(STAGES), 50.0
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
        old = (self.running()["l15"] or "").endswith("_old")
        slow = old and "slow" in self.bad
        fast = not old and "loss" not in self.bad or slow
        _, wait, into = one_press(self.rng, 20 if fast else 30, 31.25 if fast else 30, 0.0, 0)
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
                    f"; links 1 expired {self.expired} now {now} ms")
        if line == "eq times":
            link = self.pressed + (self.at["connected"] or 0) / 1000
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
    j.add_argument("steps", nargs="*", metavar="step", help="those that were to run")
    a = p.parse_args(argv)
    if a.do == "model":
        model()
        return 0
    if a.do == "judge":
        if set(a.steps) - set(STEPS):
            p.error(f"a step is one of {', '.join(STEPS)}")
        got = judge(settled([json.loads(x) for x in Path(a.rows).read_text().splitlines()]), a.steps)
    elif a.do == "dry":
        rig = FakeRig([b for b in a.bad.split(",") if b])
        got = run(rig, STEPS)
        print("\n".join(x for x in rig.said if "stopped" in x))
    else:
        try:
            got = run(B.Rig(a.images, a.out, a.lock, a.holder), a.steps)
        except Stop as exc:
            print(exc)
            return 2
    show(got)
    return code_of(got)


if __name__ == "__main__":
    sys.exit(main())
