#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The counting of two_lever_bench.py, on invented boards and on written-out rows."""

from __future__ import annotations

import contextlib
import io
import itertools
import json
import random
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import two_lever_bench as B  # noqa: E402

GOOD = {"old": {"lose": 0.3}, "new": {"lose": 0.05}}


def gear(g, shifts, requested=255, moving=False):
    return {"gear": g, "count": 12, "requested": requested, "moving": moving,
            "shifts": shifts}


def counts(code="new", presses=0, **more):
    c = dict(presses=presses, frames=0, failed=0, expired=0, code=code)
    if code == "new":
        c.update(confirmed=0, unconfirmed=0, given_up=0, refused=0)
    c.update(more)
    return c


def failed(lines):
    return [x for x in lines if x.startswith("FAIL")]


class Parsing(unittest.TestCase):
    def test_gear_line(self):
        g = B.read_gear("eq gear\r\ngear 5 of 12, requested 6 moving, mode 1, fault, "
                        "shifts 15, last state 2\r\n")
        self.assertEqual(g, gear(5, 15, 6, True))
        self.assertIsNone(B.read_gear("eq gear\r\nuart:~$ "))

    def test_the_line_that_only_the_new_code_has(self):
        old = "inputs: presses 7 frames 20 failed 3 expired 2; commands 1, results 8"
        self.assertEqual(B.read_lever(old)["code"], "old")
        line = old + "\npresses: 4 confirmed, 1 unconfirmed, 2 given up"
        self.assertEqual(B.read_lever(line)["code"], "between")
        new = B.read_lever(line + ", 3 refused")
        self.assertEqual([new["code"]] + [new[f] for f in B.ENDINGS], ["new", 4, 1, 2, 3])
        self.assertEqual(B.read_lever(line + ", 3 refused\nquiet lever: 7 answers left to "
                                             "others")["code"], "quiet")
        self.assertIsNone(B.read_lever(""))

    def test_the_shells_print_these_lines(self):
        src = Path(__file__).resolve().parent.parent / "apps"
        rm = (src / "remote/src/rm_shell.c").read_text(encoding="utf-8")
        self.assertIn('"inputs: presses %u frames %u failed %u expired %u;', rm)
        self.assertIn('"presses: %u confirmed, %u unconfirmed, %u given up, %u refused"',
                      rm)
        self.assertIn('"quiet lever: %u answers left to others"', rm)
        eq = (src / "equipment/src/kind_shifting.c").read_text(encoding="utf-8")
        self.assertIn('"gear %u of %u, requested %u%s, mode %u%s%s, shifts %u, "', eq)
        eq = (src / "equipment/src/eq_shell.c").read_text(encoding="utf-8")
        self.assertIn('"session %08x%s, mode', eq)
        self.assertEqual(B.SESSION.search("session 0012ab9f, mode 1")[1], "0012ab9f")


class Steps(unittest.TestCase):
    def test_every_combination(self):
        for a in range(3):
            for b in range(3):
                self.assertEqual(B.ran(gear(6, 14), gear(6 + a - b, (14 + a + b) & 15)),
                                 (a, b))

    def test_what_does_not_fit(self):
        self.assertIsNone(B.ran(gear(6, 0), gear(7, 0)))
        self.assertIsNone(B.ran(gear(6, 0), gear(6, 1)))
        self.assertIsNone(B.ran(gear(6, 0), gear(7, 1, 7, True)))

    def test_seen_under_way(self):
        start = gear(6, 3)
        self.assertEqual(B.seen(start, gear(6, 3)), set())
        self.assertEqual(B.seen(start, gear(6, 3, 7, True)), {"a"})
        self.assertEqual(B.seen(start, gear(6, 3, 5, True)), {"b"})
        self.assertEqual(B.seen(start, gear(6, 3, 6, True)), {"a", "b"})
        self.assertEqual(B.seen(start, gear(7, 4, 6, True)), {"a", "b"})
        self.assertEqual(B.seen(start, gear(6, 5)), {"a", "b"})


class Rows(unittest.TestCase):
    def row(self, after, now, code="new", before=gear(6, 0), was=None):
        was = was or {"a": counts(code), "b": counts(code)}
        return B.make_row("pair", code, ["a", "b"], before, after, was, now, {"a": 9.0})

    def test_one_ran_and_one_was_shown(self):
        r = self.row(gear(7, 1), {"a": counts(presses=1, confirmed=1),
                                  "b": counts(presses=1, unconfirmed=1)})
        self.assertIsNone(r["invalid"])
        self.assertEqual((r["a"]["ran"], r["b"]["ran"], r["b"]["unconfirmed"]), (1, 0, 1))
        self.assertEqual((r["a"]["ms"], r["b"]["ms"]), (9.0, None))

    def test_what_makes_a_row_invalid(self):
        ok = {"a": counts(presses=1), "b": counts(presses=1)}
        for after, now in ((None, ok), (gear(7, 0), ok), (gear(6, 0), {**ok, "b": None}),
                           (gear(6, 0), {**ok, "b": counts(presses=0)}),
                           (gear(6, 0), {**ok, "b": counts(presses=2)}),
                           (gear(6, 0), {**ok, "a": counts("old", presses=1)})):
            self.assertIsNotNone(self.row(after, now)["invalid"])

    def one(self, after, now, times=None, **more):
        return B.make_row("lone", "new", ["a"], gear(6, 15), after, {"a": counts()},
                          {"a": counts(presses=1, **now)}, times or {}, **more)

    def test_a_lost_press(self):
        r = self.one(gear(6, 15), {"given_up": 1, "failed": 4})
        self.assertIsNone(r["invalid"])
        self.assertEqual((r["a"]["ran"], r["a"]["given_up"], r["a"]["ms"]), (0, 1, None))
        t = B.tally([r], "lone", "new", "a")
        self.assertEqual((t["lost"], t["not_shown"], t["timed"]), (1, 0, 0))
        t = B.tally([self.one(gear(6, 15), {"refused": 1})], "lone", "new", "a")
        self.assertEqual((t["lost"], t["refused"], t["not_shown"]), (1, 1, 0))
        t = B.tally([self.one(gear(6, 15), {"confirmed": 1})], "lone", "new", "a")
        self.assertEqual((t["lost"], t["not_shown"]), (1, 1))

    def test_a_late_press(self):
        r = self.one(gear(7, 0), {"confirmed": 1, "failed": 3}, {"a": 980.0})
        t = B.tally([r], "lone", "new", "a")
        self.assertEqual((t["executed"], t["timed"], t["p95"], t["clean"]), (1, 1, 980.0, 0))
        self.assertIsNotNone(self.one(gear(7, 0, 7, True), {})["invalid"])

    def test_a_doubled_press(self):
        t = B.tally([self.one(gear(8, 1), {"confirmed": 1})], "lone", "new", "a")
        self.assertEqual((t["executed"], t["doubled"]), (1, 1))

    def test_a_restart(self):
        """The counter starts again, and by chance the numbers fit two shifts."""
        self.assertIsNone(self.one(gear(8, 1), {})["invalid"])
        self.assertIn("restarted", self.one(gear(8, 1), {}, sessions=(1, 2))["invalid"])
        for s in ((1, None), (None, 1)):
            why = self.one(gear(8, 1), {}, sessions=s)["invalid"]
            self.assertIn("no answer", why)
            self.assertNotIn("restarted", why)
        r = B.make_row("lone", "new", ["a"], gear(6, 0), gear(7, 1),
                       {"a": counts(presses=9)}, {"a": counts(presses=1)}, {})
        self.assertEqual(r["invalid"], "lever a" + B.RESTARTED)

    def rows_with_sessions(self, answers):
        bench, rows, left = B.FakeBench("new", random.Random(1)), [], list(answers)
        bench.session = lambda: left.pop(0) if left else answers[-1]
        B.run_block(bench, "new", 2, 1, random.Random(1), rows.append)
        return [r["invalid"] for r in rows]

    def test_a_session_that_was_not_read(self):
        """One answer cut off spoils its row and is no restart; a restart behind it still shows."""
        why = self.rows_with_sessions([1, None, 1])
        self.assertIn("no answer", why[0])
        self.assertEqual(why[1:], [None] * 3)
        why = self.rows_with_sessions([1, None, 2])
        self.assertIn("no answer", why[0])
        self.assertIn("restarted", why[1])
        self.assertEqual(why[2:], [None] * 2)

    def test_an_answer_is_asked_for_again(self):
        left = [None, None, 7, 8]
        self.assertEqual(B.asked(lambda: left.pop(0)), 7)
        self.assertIsNone(B.asked(lambda: None))

    def test_a_lone_press_and_the_wrong_lever(self):
        r = B.make_row("lone", "new", ["a"], gear(6, 0), gear(5, 1), {"a": counts()},
                       {"a": counts(presses=1)}, {})
        self.assertIsNotNone(r["invalid"])


class Judgement(unittest.TestCase):
    def test_a_good_run(self):
        code, lines = B.judge(B.fake_rows(**GOOD))
        self.assertEqual(code, 0, lines)

    def test_the_counts_are_those_of_the_boards(self):
        rng = random.Random(5)
        bench = B.FakeBench("new", rng, lose=0.3, twice=0.1, hide=0.2)
        rows = []
        start = {k: dict(bench.n[k]) for k in B.LEVERS}
        real = {k: 0 for k in B.LEVERS}

        class Due(list):
            def append(self, item):
                real["a" if item[1] > 0 else "b"] += 1
                super().append(item)

        bench.due = Due()
        saved, B.centre = B.centre, lambda _bench: None
        try:
            B.run_block(bench, "new", 60, 0, rng, rows.append)
        finally:
            B.centre = saved
        self.assertTrue(all(r["invalid"] is None for r in rows))
        for k in B.LEVERS:
            t = B.tally(rows, "pair", "new", k)
            self.assertEqual(t["presses"], 60)
            self.assertEqual(sum(r[k]["ran"] for r in rows), real[k])
            self.assertEqual(t["unconfirmed"],
                             bench.n[k]["unconfirmed"] - start[k]["unconfirmed"])
            self.assertEqual(t["executed"] + t["lost"], 60)
            self.assertGreater(t["doubled"], 0)

    def test_each_limit_fails_alone(self):
        for n, new in ((0, {"lose": 0.6}), (1, {"lose": 0.05, "twice": 0.02}),
                       (2, {"lose": 0.1, "hide": 0.3}), (3, {"lose": 0.05, "ms": 13.0})):
            code, lines = B.judge(B.fake_rows(old=GOOD["old"], new=new))
            self.assertEqual(code, 1, lines)
            self.assertEqual(failed(lines), ["FAIL: " + B.LIMITS[n]])

    def test_neither_code_loses_a_press(self):
        code, lines = B.judge(B.fake_rows(old={}, new={}))
        self.assertEqual(code, 3)
        self.assertEqual(failed(lines), [])
        self.assertIn("NOT SHOWN: " + B.LIMITS[0], lines)

    def test_the_chance_of_so_few(self):
        """Against the ways to deal out a few rows, one by one."""
        for old, new in (([1, 2, 0, 1], [0, 0, 1]), ([0, 0, 0], [0, 0]), ([2, 2], [1, 0, 0]),
                         ([0, 1], [2, 1, 1]), ([1, 1, 1, 1], [0, 0, 0, 0])):
            ways = [sum(c) for c in itertools.combinations(old + new, len(new))]
            want = sum(w <= sum(new) for w in ways) / len(ways)
            self.assertAlmostEqual(B.chance_of_fewer(old, new), want, 9)

    def rows(self, **new):
        return B.invented_rows(random.Random(4), {"lost": 0.15}, new)

    def changed(self, change, rows=None):
        rows = rows or self.rows()
        for r in rows:
            for k in r["pressed"] if r["code"] == "new" else "":
                change(r, r[k])
        return B.judge(rows)

    def test_the_inputs_that_passed_before(self):
        """The review of 2026-12-26: the judge took each of these for a good run."""
        self.assertEqual(B.judge(self.rows())[0], 0)

        def all_shown(r, u):
            u["unconfirmed"] = 1

        def pairs_late(r, u):
            u["ms"] = u["ms"] and u["ms"] + 900 * (r["row"] == "pair")

        def no_time(r, u):
            u["ms"] = u["ms"] if r["row"] == "lone" else None

        turn = itertools.count()

        def lone_retries(r, u):
            if r["row"] == "lone" and next(turn) % 5 < 3:
                u["failed"], u["ms"] = 1, u["ms"] + 750

        for change, limit in ((all_shown, 4), (pairs_late, 5), (no_time, 5),
                              (lone_retries, 6)):
            code, lines = self.changed(change)
            self.assertEqual((code, failed(lines)), (1, ["FAIL: " + B.LIMITS[limit]]))

    def test_more_frames_lost_alone(self):
        """Every retry in time, but a third of the lone presses needs one."""
        turn = itertools.count()

        def some(r, u):
            if r["row"] == "lone" and next(turn) % 3 == 0:
                u["failed"], u["ms"] = u["failed"] + 1, u["ms"] + 17

        code, lines = self.changed(some)
        self.assertEqual((code, failed(lines)), (1, ["FAIL: " + B.LIMITS[6]]))

    def test_the_quiet_lever_takes_the_place_of_new(self):
        rows = [{**r, "code": r["code"].replace("new", "quiet")} for r in self.rows()]
        code, lines = B.judge(rows)
        self.assertEqual(code, 0, lines)
        self.assertTrue([x for x in lines if "CONFIG_REMOTE_QUIET_LEVER" in x])
        self.assertEqual(B.judge(rows + self.rows())[0], 2)
        some = []
        B.run_block(B.FakeBench("quiet", random.Random(1)), "quiet", 1, 1, random.Random(1),
                    some.append)
        self.assertEqual({r["code"] for r in some}, {"quiet"})
        self.assertTrue(all(r["invalid"] is None for r in some))

    def test_nothing_measured_is_never_a_pass(self):
        rows = B.fake_rows(**GOOD)
        cases = {
            "empty": [],
            "only new": [r for r in rows if r["code"] == "new"],
            "only pairs": [r for r in rows if r["row"] == "pair"],
            "half": rows[:len(rows) // 2],
            "all invalid": [{**r, "invalid": "x"} for r in rows],
            "a tenth invalid": [{**r, "invalid": "x"} if i % 10 == 0 else r
                                for i, r in enumerate(rows)],
            "no times": [{**r, **{k: {**r[k], "ms": None} for k in "ab" if k in r}}
                         for r in rows],
            "not interleaved": sorted(rows, key=lambda r: r["code"]),
            "one block missing": [r for r in rows if r["block"] != 600],
            "two blocks the wrong way round": sorted(
                rows, key=lambda r: {600: 1800, 1800: 600}.get(r["block"], r["block"])),
            "a file put in order by hand": [{**r, "block": 1 + (r["block"] * 7) % 7200}
                                            for r in rows],
            "a day between two blocks": [{**r, "block": r["block"] * 100} for r in rows],
            "scattered": [{**r, **{k: {**r[k], "ms": (i * 7919) % 1000}
                                   for k in "ab" if k in r}} for i, r in enumerate(rows)],
        }
        for name, some in cases.items():
            with self.subTest(name):
                code, lines = B.judge(some)
                self.assertEqual(code, 2)
                self.assertFalse([x for x in lines if x.startswith("PASS")])

    def test_the_old_check_of_the_order_was_too_weak(self):
        """Four long runs instead of twelve blocks."""
        rows = B.fake_rows(**GOOD)
        old, new = ([r for r in rows if r["code"] == c] for c in ("old", "new"))
        code, lines = B.judge(old[:300] + new[:300] + old[300:] + new[300:])
        self.assertEqual(code, 2, lines)

    def test_a_block_that_broke_off_is_made_again(self):
        rows = B.fake_rows(**GOOD)
        broken = [{**r, "block": 1} for r in rows[:40]]
        code, lines = B.judge(broken + [{**r, "block": r["block"] + 600} for r in rows])
        self.assertEqual(code, 0, lines)
        self.assertTrue(lines[0].startswith("left out"))

    def test_shifts_that_come_after_their_row(self):
        rows = B.fake_rows(old=GOOD["old"], new={"lose": 0.05, "late": 0.01})
        self.assertGreater(sum(r["row"] == "late" for r in rows), 0)
        code, lines = B.judge(rows)
        self.assertEqual(code, 1, lines)
        self.assertEqual(failed(lines), ["FAIL: " + B.LIMITS[1]])

    def test_restarts(self):
        few = B.fake_rows(old=GOOD["old"], new={"lose": 0.05, "restart": 0.01})
        self.assertGreater(sum(r["invalid"] is not None for r in few), 0)
        many = B.fake_rows(old=GOOD["old"], new={"lose": 0.05, "restart": 0.2})
        one = B.fake_rows(**GOOD)
        r = next(r for r in one if r["code"] == "new" and r["row"] == "pair")
        r["invalid"] = "lever a" + B.RESTARTED
        for rows in (few, many, one, few[:-1]):         # the last: a block broke off
            code, lines = B.judge(rows)
            self.assertEqual(code, 1, lines)
            self.assertIn("FAIL: " + B.LIMITS[7], lines)
        r["code"] = "old"
        self.assertNotIn("FAIL: " + B.LIMITS[7], B.judge(one)[1])

    def test_a_retry_that_waits_is_not_slower(self):
        """One lone press in ten lost its first frame, and the new code waits longer."""
        rows = B.fake_rows(**GOOD)
        for i, r in enumerate(rows):
            if r["row"] == "lone" and i % 10 == 0 and not r["invalid"]:
                u = r[r["pressed"]]
                u["failed"], u["ms"] = 1, u["ms"] + (17 if r["code"] == "new" else 8)
        self.assertEqual(B.judge(rows)[0], 0)

    def test_the_rates(self):
        """Few runs of each case; `simulate` makes many."""
        for what, breaks, codes, fails in B.simulate(20, cases=[
                c for c in B.CASES if "apart" not in c[0] and "alone" not in c[0]]):
            with self.subTest(what):
                if breaks is None:
                    self.assertLessEqual(codes[1], 0.2)
                    self.assertEqual(codes[2], 0)
                elif breaks == 0:
                    self.assertGreater(fails[0], 0.3)
                else:
                    self.assertGreaterEqual(fails[breaks], 0.9)
                if "equal" in what or "neither" in what:
                    self.assertLessEqual(codes[0], 0.2)
                    self.assertGreaterEqual(codes[3], 0.6)

    def test_a_dead_board(self):
        with self.assertRaises(SystemExit):
            B.fake_rows(old={"dead": "gear"}, new={})
        rows = B.fake_rows(old=GOOD["old"], new={"dead": "b"})
        self.assertEqual(B.judge(rows)[0], 2)

    def test_the_wrong_image_is_refused(self):
        with self.assertRaises(SystemExit):
            B.run_block(B.FakeBench("old", random.Random(1)), "new", 1, 1, random.Random(1),
                        [].append)


class Shipped(unittest.TestCase):
    def test_no_configuration_makes_a_lever_quiet(self):
        """Owner ruling 111 allows an answer filter for front gear changers only."""
        apps = Path(__file__).resolve().parent.parent / "apps"
        files = [p for p in apps.rglob("*") if p.suffix in (".conf", ".yaml") and
                 "build" not in p.parts]
        self.assertGreater(len(files), 50)
        for p in files + [apps.parent / "scripts/build_all.ps1"]:
            self.assertNotIn("REMOTE_QUIET_LEVER=y", p.read_text(encoding="utf-8"), p)
        option = (apps / "remote/Kconfig").read_text(encoding="utf-8").split(
            "config REMOTE_QUIET_LEVER")[1].split("\nconfig ")[0]
        self.assertIn("\tdefault n\n", option)


class Commands(unittest.TestCase):
    def main(self, *argv):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = B.main(argv)
        return code, out.getvalue()

    def test_dry_run_says_what_it_is(self):
        code, out = self.main("dry")
        self.assertEqual(code, 0, out)
        self.assertIn("INVENTED", out.splitlines()[0])

    def test_judge_a_file(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "r.jsonl"
            path.write_text("", encoding="utf-8")
            self.assertEqual(self.main("judge", str(path))[0], 2)
            path.write_text("".join(json.dumps(r) + "\n" for r in B.fake_rows(**GOOD)),
                            encoding="utf-8")
            self.assertEqual(self.main("judge", str(path))[0], 0)
            path.write_text(path.read_text(encoding="utf-8")[:-20], encoding="utf-8")
            code, out = self.main("judge", str(path))
            self.assertEqual(code, 2)
            self.assertIn("damaged", out)

    def test_the_blocks_make_the_numbers(self):
        for code in ("old", "new"):
            self.assertEqual(B.BLOCKS.count(code) * B.BLOCK_PAIRS, B.PAIRS)
            self.assertEqual(B.BLOCKS.count(code) * B.BLOCK_LONE, B.LONE)


if __name__ == "__main__":
    unittest.main()
