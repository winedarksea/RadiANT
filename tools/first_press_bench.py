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
PHASE_MS, PHASE_SHARE = 45, 0.95
UNREAD_MOST = 4             # presses a board did not tell about, of a step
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
    """What became of a counted press."""
    if r["steps"] is None:
        return "unread"
    if sum(r["steps"]) > 1 or r["steps"][1 - r["way"]] or r.get("after"):
        return "twice"
    if not r["steps"][r["way"]]:
        return "lost"
    return "late" if r["ms"] is not None and r["ms"] > LATE_MS else "ran"


def missed(r):
    """How many whole windows went by before the link, or None without one. The link comes in
    a window (phase() says where in it), and the ones before it were 500 ms apart: no need to
    compare two clocks."""
    if r["at"]["connected"] is None or r["at"]["advertised"] is None:
        return None
    into = phase(r)
    into = into if into is not None and into <= PHASE_MS else 0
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


def judge(rows):
    out = []
    for step in STEPS:
        mine = [r for r in rows if r["step"] == step and "steps" in r]
        if not mine:
            continue
        n = collections.Counter(map(fate, mine))
        read = len(mine) - n["unread"]
        words = (f"{read} first presses: {n['ran']} ran, {n['lost']} lost, {n['twice']} twice or the wrong way, "
                 f"{n['late']} late; {n['unread']} not read")
        whole = read >= COUNT[step] and n["unread"] <= UNREAD_MOST
        wrong = n["twice"] + n["late"]
        if step == "old":
            out.append(("old: the loss is there", "PASS" if n["lost"] >= REPRODUCED else
                        "FAIL" if whole else "NOT MEASURED", words))
            lost = [r for r in mine if fate(r) == "lost"]
            if len(lost) >= REPRODUCED:
                late = sum(missed(r) != 0 for r in lost)
                out.append(("old: the lost ones were not heard in the first window",
                            "PASS" if late >= WINDOW_SHARE * len(lost) else "FAIL",
                            f"{late} of {len(lost)}; of all presses {sum(missed(r) != 0 for r in mine)} missed one"))
        else:
            out.append((f"{step}: none lost, none twice, none late",
                        "FAIL" if n["lost"] or wrong else "PASS" if whole else "NOT MEASURED", words))
        at = [p for p in map(phase, mine) if p is not None]
        if len(at) >= 20:
            inside = sum(p <= PHASE_MS for p in at)
            out.append((f"{step}: links are made in a scan window",
                        "PASS" if inside >= PHASE_SHARE * len(at) else "FAIL",
                        f"{inside} of {len(at)} within {PHASE_MS} ms of a window's begin"))
        out.append((f"{step}: the steps", "-", spread(mine)))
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
        """One press with no link. The row, None when it was not made or not a first one."""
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
        rig.ask("l15", f"rm press {way} 80", B.PRESSED_BLE, once=True)
        rig.sleep(READ_S)
        rig.clock.clear()
        after = self.gear()
        t, link = self.told("l15", "rm times", TIMES), self.told("feather", "eq times", LINK)
        if t is not None and t[0] == was[0]:
            return None, before, after
        steps = ran(before, after) if after else None
        ms = None
        if t is not None and steps and sum(steps):
            began = self.began()
            if began is not None:
                ms = round(1000 * (began - rig.when("l15", t[1] / 1000)))
        at = dict(zip(STAGES, t[2:9] if t else [None] * len(STAGES)))
        if t is None or t[0] != (was[0] + 1) & 0xFFFFFFFF:
            steps = None                    # which press was it? Not one to count
        return {"way": way, "gap": round(gap, 3), "steps": steps, "ms": ms, "at": at,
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
    rng, last, silent = random.Random(seed), None, 0
    while True:
        mine = [r for r in rig.of(name) if "steps" in r]
        unread = sum(r["steps"] is None for r in mine)
        if len(mine) - unread >= COUNT[name] or unread > UNREAD_MOST:
            # The last press can have run a second time as well.
            rest = last and lever.gear()
            if rest and ran(last, rest) != (0, 0):
                rig.put({"again": len(mine) - 1})
            return
        row, before, after = lever.press_first(idle_s, rng.uniform(*GAP_S))
        # A shift between two looks at rest belongs to no press: the one before ran again.
        if last and ran(last, before) != (0, 0):
            rig.put({"again": len(mine) - 1})
        last = after
        if row is None:
            silent += 1
            if silent > 5:
                raise Stop("the lever does not take presses, or its link has not ended")
            continue
        rig.put(row)
        n = len(mine) + 1
        if n % 20 == 0 or fate(row) not in ("ran",):
            rig.say(f"   {n}: {fate(row)}, link after {row['at']['connected']} ms, "
                    f"written after {row['at']['written']} ms")


def settled(rows):
    """The rows of a file, with what was seen only after a press put into its row."""
    out, by = [dict(r) for r in rows], collections.defaultdict(list)
    for r in out:
        if "steps" in r:
            by[r["step"]].append(r)
        elif "again" in r and 0 <= r["again"] < len(by[r["step"]]):
            by[r["step"]][r["again"]]["after"] = True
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
            show(judge([r for r in settled(rig.rows) if r["step"] == name]), lambda x: rig.say("   " + x))
    except KeyboardInterrupt:
        rig.say("Ctrl+C: started again by its name, the step goes on")
    finally:
        rig.close()
    return judge(settled(rig.rows))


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
    a = p.parse_args(argv)
    if a.do == "model":
        model()
        return 0
    if a.do == "judge":
        got = judge(settled([json.loads(x) for x in Path(a.rows).read_text().splitlines()]))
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
