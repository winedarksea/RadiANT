#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""first_press_bench.py on invented boards: what it counts, and what its timing model says."""

from __future__ import annotations

import contextlib
import copy
import io
import json
import random
import re
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import first_press_bench as F  # noqa: E402
import side_bench as B  # noqa: E402


def sit(bad=(), seed=1, steps=F.STEPS):
    rig = F.FakeRig(bad, seed)
    return rig, {name: (verdict, words) for name, verdict, words in F.run(rig, steps)}


LOSS, WHERE = "old: the loss is there", "old: the lost ones were not heard in the first window"
NEW = "new: none lost, none twice, none late"


class Dry(unittest.TestCase):
    def test_good_boards(self):
        rig, got = sit()
        self.assertEqual({v for v, _ in got.values()}, {"PASS", "-"})
        self.assertEqual([sum("steps" in r for r in rig.of(s)) for s in F.STEPS], [80, 200, 3, 200])

    def test_the_code_after_a_fail(self):
        """A few lost ones are allowed there, and one that ran twice is not."""
        limit = "fix: at most 2 lost or not known, none twice, none late"
        rows = F.settled(sit(steps=("fix",))[0].rows)
        mine = [r for r in rows if "steps" in r]
        ran = [r["steps"] for r in mine]
        for r in mine[:2]:
            r["steps"] = [0, 0]
        self.assertEqual(self.verdicts(rows)[limit], "PASS")
        mine[2]["steps"] = [0, 0]
        self.assertEqual(self.verdicts(rows)[limit], "FAIL")
        mine[2]["steps"] = None             # not known: it can be a lost one
        self.assertEqual(self.verdicts(rows)[limit], "FAIL")
        for r in mine[:2]:
            r["steps"] = ran[r["nth"]]
        mine[2]["steps"] = [1, 1]
        self.assertEqual(self.verdicts(rows)[limit], "FAIL")

    def test_a_press_waits_for_the_end_of_the_link(self):
        """The lever says idle, and its link is still up."""
        rig = F.FakeRig()
        said = iter(["up", "up", "down"])
        rig.look = lambda *_: ("", "idle")
        rig.ask = lambda *_: f"link {next(said)}, the last one ended at 1, reason 0x22"
        F.First(rig, "new").rest(60)
        self.assertIsNone(next(said, None))
        times = "first 1 at 5:" + "".join(f" {s} -" for s in F.STAGES) + "; links 0 expired 0 now 9 ms"
        rig.ask = lambda *_: times                      # an image that does not say it
        F.First(rig, "new").rest(60)
        fix = F.First(rig, "new")
        fix.ends = True
        with self.assertRaisesRegex(F.Stop, "not an image"):
            fix.rest(60)
        said = iter(["", times + "\r\nlink down, the last one ended at 1, reason 0x22"])
        rig.ask = lambda *_: next(said)                 # one answer lost
        fix.rest(60)

    def test_the_step_after_a_fail_refuses_an_older_image(self):
        class Older(F.FakeRig):
            def answer(self, board, line):
                return super().answer(board, line).split("\r\nlink ")[0]

        rig = Older()
        self.assertEqual(F.code_of(F.run(rig, ("fix",))), 2)
        self.assertFalse(any("steps" in r for r in rig.rows))

    def test_a_long_wait_follows_a_link(self):
        rig, _ = sit(steps=("long",))
        self.assertEqual(rig.n, 4)      # one to make the link, and the three counted
        self.assertGreater(rig.t, 3 * 1200)

    def test_a_new_code_that_loses(self):
        self.assertEqual(sit(["loss"])[1][NEW][0], "FAIL")

    def test_a_loss_with_another_cause(self):
        got = sit(["slow"], steps=("old",))[1]
        self.assertEqual((got[LOSS][0], got[WHERE][0]), ("PASS", "FAIL"))

    def test_a_press_that_runs_again(self):
        # half of the second shifts come only after the gear was read
        rig, got = sit(["twice"], steps=("new",))
        self.assertEqual(got[NEW][0], "FAIL")
        self.assertTrue(any("again" in r for r in rig.rows))
        n = sum(F.fate(r) == "twice" for r in F.settled(rig.rows) if "steps" in r)
        self.assertEqual(rig.gears["shifts"], 200 + n)

    def test_a_stale_shift(self):
        self.assertEqual(sit(["stale"], steps=("new",))[1][NEW][0], "FAIL")

    def judged(self, step="new", count=200):
        """The rows of a good run, to spoil."""
        rows = F.settled(sit(steps=(step,))[0].rows)
        return rows, [r for r in rows if "steps" in r][:count]

    def verdicts(self, rows, asked=()):
        return {name: verdict for name, verdict, _ in F.judge(rows, asked)}

    def test_a_step_that_was_asked_for_and_counted_nothing(self):
        stopped = [{"step": "new", "stopped": "no port"}]
        for rows, asked in ((stopped, ()), ([], ("new",))):
            got = F.judge(rows, asked)
            self.assertEqual(F.code_of(got), 2, got)
        rows, _ = self.judged("old")
        self.assertEqual(F.code_of(F.judge(rows, ("old", "new"))), 2)

    def test_one_press_not_known_is_no_pass(self):
        rows, mine = self.judged()
        self.assertEqual(self.verdicts(rows)[NEW], "PASS")
        at = mine[7]["at"]
        for spoil in ({"steps": None}, {"ms": None}, {"unsure": True},
                      {"ms": -5}, {"ms": at["connected"] - 1},      # before its press, before its link
                      {"at": {**at, "advertised": None}}, {"at": {**at, "connected": None}},
                      {"at": {**at, "written": None}}, {"link": None}, {"scan": None}, {"press": None}):
            was = dict(mine[7])
            mine[7].update(spoil)
            self.assertEqual(self.verdicts(rows)[NEW], "NOT MEASURED", spoil)
            mine[7].clear()
            mine[7].update(was)
        # begun, and no row: the step stopped in the middle of it
        self.assertEqual(self.verdicts([r for r in rows if r is not mine[-1]])[NEW], "NOT MEASURED")

    def test_a_press_the_lever_did_not_count(self):
        class Deaf(F.FakeRig):
            deaf = True

            def _press(self, way):
                if self.n == 5 and self.deaf:       # it never reaches the lever
                    self.deaf = False
                else:
                    super()._press(way)

        rig = Deaf()
        got = {name: v for name, v, _ in F.run(rig, ("new",))}
        self.assertEqual(got[NEW], "NOT MEASURED")

    def test_a_gear_that_does_not_fit_is_not_a_second_shift(self):
        class Set(F.FakeRig):
            looks = 0

            def answer(self, board, line):
                if line == "eq gear" and self.n == 3:
                    self.looks += 1
                    if self.looks == 2:         # between presses 3 and 4: set by someone else
                        self.gears["gear"] += 3
                return super().answer(board, line)

        rig = Set()
        got = {name: v for name, v, _ in F.run(rig, ("new",))}
        rows = [r for r in F.settled(rig.rows) if "steps" in r]
        self.assertNotIn("twice", map(F.fate, rows))
        self.assertEqual(got[NEW], "NOT MEASURED")

    def test_a_lost_press_without_a_link_stamp_confirms_nothing(self):
        rows, mine = self.judged("old", 80)
        lost = [r for r in mine if F.fate(r) == "lost"]
        self.assertGreaterEqual(len(lost), F.REPRODUCED)
        self.assertEqual(self.verdicts(rows)[WHERE], "PASS")
        for r in lost:
            r["link"] = None
        self.assertEqual(self.verdicts(rows)[WHERE], "NOT MEASURED")
        for r in lost:
            r["at"]["connected"] = None
        self.assertEqual(self.verdicts(rows)[WHERE], "NOT MEASURED")

    def test_links_all_over_the_window_and_after(self):
        rows, mine = self.judged()
        for i, r in enumerate(mine):
            r["link"] = r["scan"] + i % 45          # each within 45 ms: the old limit
        self.assertEqual(self.verdicts(rows)["new: links are made in a scan window"], "FAIL")
        for r in mine[:30]:
            r["link"] = None
        self.assertEqual(self.verdicts(rows)["new: links are made in a scan window"], "NOT MEASURED")

    def test_links_of_windows_that_drift(self):
        name = "fix: links are made in a scan window"
        rows, mine = self.judged("fix")
        for i, r in enumerate(mine):            # 40 ms in the run, and a jump
            r["link"] = r["scan"] + i // 5 + i % 7 + (60 if i < 90 else 0)
        self.assertEqual(self.verdicts(rows)[name], "PASS")
        rng = random.Random(1)
        for r in mine:                          # at any time
            r["link"] = r["scan"] + rng.randrange(500)
        self.assertEqual(self.verdicts(rows)[name], "FAIL")

    def test_lost_answers_are_no_lost_presses(self):
        for seed in range(4):
            self.assertIn(sit(["mute"], seed, ("new",))[1][NEW][0], ("PASS", "NOT MEASURED"))

    def test_the_old_arm_needs_its_80(self):
        class Dies(F.FakeRig):
            def _press(self, way):
                if self.n == 30:
                    raise OSError("the port went")
                super()._press(way)

        rig = Dies()
        got = {name: v for name, v, _ in F.run(rig, ("old",))}
        self.assertGreaterEqual(sum("steps" in r and F.fate(r) == "lost" for r in rig.rows), F.REPRODUCED)
        self.assertEqual((got[LOSS], got[WHERE]), ("NOT MEASURED", "NOT MEASURED"))

    def test_a_press_with_a_link_up(self):
        class Up(F.FakeRig):
            """At press 5 the link is there already. The lever does not number the press."""
            up_ = False

            def _press(self, way):
                super()._press(way)
                if self.n == 5 and not self.up_:
                    self.up_, self.n = True, 4

        rig = Up()
        got = {name: v for name, v, _ in F.run(rig, ("new",))}
        self.assertTrue(rig.up_)
        self.assertEqual(got[NEW], "NOT MEASURED")

    def test_a_link_of_an_earlier_press(self):
        class Old(F.FakeRig):
            """The gear changer still tells of the link before."""
            def _press(self, way):
                super()._press(way)
                self.links -= self.n == 5

        got = {name: v for name, v, _ in F.run(Old(), ("new",))}
        self.assertEqual(got[NEW], "NOT MEASURED")

    def test_too_few(self):
        rig, _ = sit(steps=("new",))
        rows = F.settled(rig.rows)[:150]
        self.assertEqual(F.code_of(F.judge(rows)), 2)
        self.assertEqual(F.code_of([]), 2)


def line(rows):
    return "".join(json.dumps(r) + "\n" for r in rows)


class Record(unittest.TestCase):
    """Rows that are missing, double, mixed or cut never pass."""

    @classmethod
    def setUpClass(cls):
        cls.good = sit()[0].rows

    def code(self, text, steps=()):
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()) as out:
            p = Path(d) / "rows.jsonl"
            p.write_text(text)
            return F.main(["judge", str(p), *steps]), out.getvalue()

    def test_a_whole_record_passes(self):
        self.assertEqual(self.code(line(self.good))[0], 0)

    def test_a_step_that_did_not_end(self):
        # the last press was not looked at again: it can have run a second time
        last = max(i for i, r in enumerate(self.good) if r["step"] == "new")
        self.assertIn("done", self.good[last])
        self.assertEqual(self.code(line(self.good[:last] + self.good[last + 1:]))[0], 2)

    def test_a_step_that_is_not_there(self):
        self.assertEqual(self.code(line(r for r in self.good if r["step"] != "old"))[0], 2)

    def test_a_double_row_does_not_hide_a_missing_one(self):
        at = [i for i, r in enumerate(self.good) if "steps" in r and r["step"] == "new"]
        rows = copy.deepcopy(self.good)
        rows[at[9]] = dict(rows[at[8]])
        self.assertEqual(self.code(line(rows))[0], 2)
        rows[at[9]].update(i=self.good[at[9]]["i"], nth=9)      # and only the lever's number tells
        code, said = self.code(line(rows))
        self.assertEqual(code, 2)
        self.assertIn("the lever's press", said)

    def test_two_runs_mixed(self):
        other = sit(seed=2)[0].rows
        n = len(self.good) // 2
        self.assertEqual(self.code(line(self.good[:n] + other[n:]))[0], 2)
        for key, value in (("id", "x"), ("images", "x"), ("arm", "old"), ("run", 2)):
            rows = copy.deepcopy(self.good)
            i = next(i for i, r in enumerate(rows) if r["step"] == "new" and "steps" in r)
            rows[i][key] = value
            self.assertEqual(self.code(line(rows))[0], 2, key)

    def test_both_arms_with_the_same_images(self):
        self.assertEqual(self.code(line({**r, "images": "x"} for r in self.good))[0], 2)

    def test_a_line_that_is_none(self):
        text, n = line(self.good), len(self.good)
        for broken, where in ((text[:-9], n), (text + "\n", n + 1), (text + '{"step": "new"', n + 1),
                              ("\n" + text, 1), (text + "[]\n", n + 1),
                              (re.sub(r'"ms": \d+', '"ms": NaN', text, count=1), None)):
            code, said = self.code(broken)
            self.assertEqual(code, 2)
            self.assertRegex(said, rf"NOT MEASURED: .*, line {where or '[0-9]+'} of ")
        self.assertEqual(self.code("")[0], 2)
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(F.main(["judge", "no such file"]), 2)

    def test_no_line_can_be_taken_out(self):
        """Any lines gone, twice or in another place, 300 times, in a good and in a bad file:
        never a pass."""
        rng = random.Random(3)
        bad = sit(["loss"], steps=("new",))[0].rows
        for rows, steps in ((self.good, F.STEPS), (bad, ("new",))):
            for _ in range(150):
                spoilt, how = list(rows), rng.randrange(3)
                i = rng.randrange(len(rows))
                if how == 0:
                    del spoilt[i:i + rng.randint(1, 5)]
                elif how == 1:
                    spoilt.insert(rng.randrange(len(rows)), rows[i])
                else:
                    j = rng.randrange(len(rows))
                    if rows[i]["step"] != rows[j]["step"] or i == j:
                        continue
                    spoilt[i], spoilt[j] = spoilt[j], spoilt[i]
                self.assertNotEqual(F.code_of(F.judge(spoilt, steps)), 0, (how, i))


class Again(unittest.TestCase):
    """A step that is started again (the runbook, section 5)."""

    def test_a_fail_stays(self):
        for bad in ("loss", "twice", "stale"):
            rig = F.FakeRig([bad])
            F.run(rig, ("new",))
            rows = list(rig.rows)
            rig.bad = set()                     # now it would pass
            got = {name: v for name, v, _ in F.run(rig, ("new",))}
            self.assertEqual(got[NEW], "FAIL", bad)
            self.assertEqual(rig.rows, rows)    # not run, and nothing forgotten

    def test_a_fail_of_an_earlier_run_stays(self):
        lost = [r for r in sit(["loss"], steps=("new",))[0].rows]
        good = [{**r, "run": 2, "id": "x"} for r in sit(steps=("new",))[0].rows]
        got = F.judge(lost + good, ("new",))
        self.assertEqual({n: v for n, v, _ in got}[NEW], "FAIL")
        self.assertEqual(F.code_of(got), 1)

    def silent(self, times):
        class Silent(F.FakeRig):
            left = times

            def _press(self, way):
                if self.left and "steps" in self.rows[-2]:
                    self.left -= 1
                else:
                    super()._press(way)
        return Silent()

    def test_an_unknown_press_starts_again_twice_at_most(self):
        rig = self.silent(1)
        self.assertEqual({n: v for n, v, _ in F.run(rig, ("new",))}[NEW], "NOT MEASURED")
        got = F.run(rig, ("new",))
        self.assertEqual({n: v for n, v, _ in got}[NEW], "PASS")
        self.assertEqual(F.code_of(got), 0)
        self.assertEqual({r["run"] for r in rig.rows}, {1, 2})
        self.assertEqual(sum("steps" in r and r["run"] == 2 for r in rig.rows), 200)

        rig = self.silent(9)
        for _ in range(5):
            got = F.run(rig, ("new",))
        self.assertEqual({r["run"] for r in rig.rows}, {1, 2, 3})
        self.assertEqual(rig.left, 9 - F.RUNS_MOST)
        self.assertEqual(F.code_of(got), 2)

    def test_a_step_that_stopped_goes_on(self):
        class Dies(F.FakeRig):
            dies = True

            def answer(self, board, line):
                # between two presses, and no press is open
                if self.dies and line == "rm status" and self.n == 2 and "steps" in self.rows[-1]:
                    self.dies = False
                    raise RuntimeError("the port went")
                return super().answer(board, line)

        for step, presses in (("new", 200), ("long", 3)):
            rig = Dies()
            self.assertEqual(F.code_of(F.run(rig, (step,))), 2)
            self.assertFalse(rig.dies)
            got = F.run(rig, (step,))
            self.assertEqual(F.code_of(got), 0, got)
            self.assertEqual({r["run"] for r in rig.rows}, {1})
            self.assertEqual(sum("steps" in r for r in rig.rows), presses)

    def test_another_build(self):
        rig = sit(steps=("new",))[0]
        rig.digest = {n: "other" for n in rig.digest}
        rows = list(rig.rows)
        F.run(rig, ("new", "long"))
        self.assertEqual(rig.rows, rows)

    def test_the_lock_is_looked_at_again(self):
        for step, after in (("new", 100.0), ("long", 1500.0)):
            with tempfile.TemporaryDirectory() as d:
                lock = Path(d) / "bench.lock"
                lock.write_text("session A")

                class Taken(F.FakeRig):
                    def sleep(self, s):
                        super().sleep(s)
                        if self.t > after and lock.read_text() == "session A":
                            lock.write_text("session B")
                            self.taken = self.t, self.n

                rig = Taken()
                rig.lock = (lock, "session A")
                rig.taken = 0, 0
                got = F.run(rig, (step, "old"))
                self.assertEqual(F.code_of(got), 2)
                self.assertLess(rig.t, rig.taken[0] + 90)
                self.assertLessEqual(rig.n, rig.taken[1] + 1)
                self.assertEqual(rig.of("old"), [])         # nor the step after it


class Said(unittest.TestCase):
    """The two lines as main_ble.c and eq_ble_remote.c print them."""

    def test_the_formats_of_the_code(self):
        app = Path(__file__).resolve().parent.parent / "apps"
        lever = (app / "remote/src/main_ble.c").read_text(encoding="utf-8")
        for s in F.STAGES:
            self.assertIn(f'"{s}"', lever)
        self.assertIn('"first %u at %u:%s; links %u expired %u now %u ms"', lever)
        self.assertIn('"idle end %u s until the next restart"', lever)
        rear = (app / "equipment/src/eq_ble_remote.c").read_text(encoding="utf-8")
        self.assertIn('"remote link %u at %u of the scan at %u, secured %u; not made %u "', rear)

    def test_they_are_read(self):
        m = F.TIMES.search("first 3 at 1200: advertised 2 connected 731 secured 800 found - joined - "
                           "written - answered -; links 1 expired 2 now 4000 ms")
        self.assertEqual(m.groups()[2:9], ("2", "731", "800", "-", "-", "-", "-"))
        self.assertIsNotNone(F.LINK.search(
            "remote link 4 at 9000 of the scan at 1200, secured 9080; not made 0 now 9900 ms"))

    def test_a_window_is_counted_whole(self):
        r = {"at": {"advertised": 1, "connected": 505}, "link": 10015, "scan": 0, "links": 1}
        self.assertEqual((F.phase(r), F.missed(r)), (15, 0))
        r["at"]["connected"] = 520
        self.assertEqual(F.missed(r), 1)
        r["link"] = None
        self.assertIsNone(F.missed(r))

    def test_the_first_window_begins_late(self):
        """60 ms after the scan call. Presses 20 and 100 ms after it, and links in every window."""
        rows = [{"at": {"advertised": 0, "connected": 60 + 15 + 500 * k - press}, "scan": 0,
                 "link": 60 + 15 + 500 * k, "links": 1, "k": k - (press > 60), "step": "fix"}
                for press in (20, 100) for k in (1, 2)]
        rows += [{"at": {"advertised": 0, "connected": None}, "scan": 0, "link": 75, "links": 1}]
        begin = F.window_begin(rows, 12)
        self.assertEqual(begin, 75)     # of the links seen: no window begins later
        for r in rows[:4]:
            self.assertEqual(F.missed(r, begin), r["k"])


class Model(unittest.TestCase):
    def test_what_the_runbook_says(self):
        self.assertTrue(0.14 < F.predict(30, 30)[0] < 0.19)
        self.assertTrue(0.06 < F.predict(30, 30, rest=150)[1] < F.predict(30, 30, rest=400)[1] < 0.16)
        self.assertTrue(0.40 < F.predict(60, 30)[1] < 0.50)
        self.assertEqual(F.predict(20, 31.25), (0, 0))
        self.assertGreater(F.predict(20, 30)[0], 0)
        self.assertLess(F.predict(20, 31.25, loss=0.01)[1], 0.01)

    def test_lever_and_gear_changer_fit(self):
        """The advertising in main_ble.c against the window in eq_ble_scan.h."""
        app = Path(__file__).resolve().parent.parent / "apps"
        lever = (app / "remote/src/main_ble.c").read_text(encoding="utf-8")
        rear = (app / "equipment/src/eq_ble_scan.h").read_text(encoding="utf-8")
        self.assertIn("BT_LE_ADV_CONN_DIR(&peer)", lever)       # high duty, not _LOW_DUTY
        window = int(re.search(r"#define SCAN_WINDOW\s+(\d+)u", rear)[1]) * 0.625
        every = int(re.search(r"#define SCAN_INTERVAL\s+(\d+)u", rear)[1]) * 0.625
        self.assertEqual((window, every), (F.WINDOW_MS["fix"], F.SCAN_MS))
        self.assertEqual(F.predict(F.DIRECTED_MS, window, more=0)[0], 0)
        # a lever of before, which only advertises undirected: most windows go by
        self.assertGreater(F.predict(20, window)[0], 0.6)

    def test_the_steps_have_their_images(self):
        self.assertEqual(B.NEEDS["old"], ["rear_old", "lever_old"])
        self.assertEqual(B.NEEDS["long"], ["rear_new", "lever_new"])


if __name__ == "__main__":
    unittest.main()
