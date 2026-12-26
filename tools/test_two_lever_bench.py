#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The counting of two_lever_bench.py, on invented boards and on written-out rows."""

from __future__ import annotations

import contextlib
import io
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
        c.update(confirmed=0, unconfirmed=0, given_up=0)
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
        new = B.read_lever(old + "\npresses: 4 confirmed, 1 unconfirmed, 2 given up")
        self.assertEqual((new["code"], new["confirmed"], new["unconfirmed"], new["given_up"]),
                         ("new", 4, 1, 2))
        self.assertIsNone(B.read_lever(""))

    def test_the_shells_print_these_lines(self):
        src = Path(__file__).resolve().parent.parent / "apps"
        rm = (src / "remote/src/rm_shell.c").read_text(encoding="utf-8")
        self.assertIn('"inputs: presses %u frames %u failed %u expired %u;', rm)
        self.assertIn('"presses: %u confirmed, %u unconfirmed, %u given up"', rm)
        eq = (src / "equipment/src/kind_shifting.c").read_text(encoding="utf-8")
        self.assertIn('"gear %u of %u, requested %u%s, mode %u%s%s, shifts %u, "', eq)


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
        for n, new in ((0, {"lose": 0.4}), (1, {"lose": 0.05, "twice": 0.02}),
                       (2, {"lose": 0.1, "hide": 0.3}), (3, {"lose": 0.05, "ms": 13.0})):
            code, lines = B.judge(B.fake_rows(old=GOOD["old"], new=new))
            self.assertEqual(code, 1, lines)
            self.assertEqual(failed(lines), ["FAIL: " + B.LIMITS[n]])

    def test_an_old_code_that_loses_nothing_gives_no_pass(self):
        code, lines = B.judge(B.fake_rows(old={}, new={}))
        self.assertEqual(code, 1)
        self.assertEqual(failed(lines), ["FAIL: " + B.LIMITS[0]])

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
        }
        for name, some in cases.items():
            with self.subTest(name):
                code, lines = B.judge(some)
                self.assertEqual(code, 2)
                self.assertFalse([x for x in lines if x.startswith("PASS")])

    def test_a_dead_board(self):
        with self.assertRaises(SystemExit):
            B.fake_rows(old={"dead": "gear"}, new={})
        rows = B.fake_rows(old=GOOD["old"], new={"dead": "b"})
        self.assertEqual(B.judge(rows)[0], 2)

    def test_the_wrong_image_is_refused(self):
        with self.assertRaises(SystemExit):
            B.run_block(B.FakeBench("old", random.Random(1)), "new", 1, 1, random.Random(1),
                        [].append)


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

    def test_the_blocks_make_the_numbers(self):
        for code in ("old", "new"):
            self.assertEqual(B.BLOCKS.count(code) * B.BLOCK_PAIRS, B.PAIRS)
            self.assertEqual(B.BLOCKS.count(code) * B.BLOCK_LONE, B.LONE)


if __name__ == "__main__":
    unittest.main()
