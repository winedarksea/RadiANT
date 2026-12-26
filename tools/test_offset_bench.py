#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The procedure and the judgement of offset_bench.py, on invented boards and rows."""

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

import offset_bench as B  # noqa: E402

REPO = Path(__file__).resolve().parent.parent
SHA = "0123abcd"
GOOD = B.invented_rows(random.Random(3), {"hit": 0.4}, {})


def rows():
    return copy.deepcopy(GOOD)


def failed(lines):
    return [k for k, text in B.LIMITS.items() if any(
        x.startswith("FAIL: ") and text in x for x in lines)]


def says(lines, text):
    return any(text in x for x in lines)


def segments(rs, code):
    return [r for r in rs if r["row"] == "segment" and r["code"] == code]


class Reading(unittest.TestCase):
    def test_the_name_of_an_image(self):
        self.assertEqual(B.read_label("eq gear\r\ngear 1\r\non.m.0123abcd:~$ "), ("on", "m", SHA))
        self.assertIsNone(B.read_label("eq gear\r\nuart:~$ "))

    def test_the_gear_lines(self):
        text = ("gear 5 of 12, requested 6 moving, mode 1, fault, shifts 15, last state 2\r\n"
                "trim 0, refused easier 3 harder 1, failed 0, source 1, heard gear 0\r\n")
        self.assertEqual(B.read_gear(text), {"gear": 5, "count": 12, "requested": 6,
                                             "moving": True, "shifts": 15, "refused": 4})
        self.assertIsNone(B.read_gear(text.splitlines()[0]))      # cut off: not half an answer

    def test_the_shells_print_these_lines(self):
        def src(*names):
            return re.sub(r'"\s*"', "", "".join((REPO / n).read_text(encoding="utf-8")
                                                for n in names))
        eq = src("apps/equipment/src/kind_shifting.c", "apps/equipment/src/eq_shell.c")
        for text in ('gear %u of %u, requested %u%s, mode %u%s%s, shifts %u, last state %u',
                     "refused easier %u harder %u,", "%u broadcasts, %u bursts begun,",
                     "member #%u slot %u: %s,", "period %u%s, every %u%s", "device type 0x%02x #%u"):
            self.assertIn(text, eq)
        self.assertIn("inputs: presses %u ", src("apps/remote/src/rm_shell.c"))
        near = src("archive/spikes/act_latency/src/component.c")
        for text in ("STATUS component r1=%d period=%u ", "tx=%ld", "freq=%u asleep=%d",
                     "offset %s (rc %d)", "master %s rc %d"):
            self.assertIn(text, near)

    def test_neighbour_status(self):
        m = B.NEAR.search("STATUS component r1=0 period=273 link=ri remaining=0 outstanding=0 "
                          "tx=77 rx=0 closed=1 exec=0 line=0 devnum=30003 freq=57 asleep=0")
        self.assertEqual(m.groups(), ("273", "77", "57", "0"))

    def test_the_build_script_names_the_images_so(self):
        ps = (REPO / "scripts" / "build_offset_bench.ps1").read_text(encoding="utf-8")
        self.assertIn('$t.label = "$code.$($s.radio).$sha"', ps)
        self.assertIn('label = "near.x.$sha"', ps)
        for name in ("rear_direct", "rear_mpsl", "front_direct", "front_mpsl", "lever"):
            self.assertIn(f"n = '{name}'", ps)

    def test_a_prompt_fits_the_shells_buffer(self):
        self.assertLess(len(f"near.x.{SHA}:~$ "), 20)     # CONFIG_SHELL_PROMPT_BUFF_SIZE

    def test_an_answer_that_a_log_line_cut_in_two(self):
        class Port:
            in_waiting = 0
            parts = [b"", b"eq gear heard\r\n", b"log line\r\non.d.0123abcd:~$ ",
                     b"rear found 1, lost 0; 12 broadcasts, 3 bursts begun, 3 whole\r\n",
                     b"on.d.0123abcd:~$ "]

            def read(self, _n):
                return self.parts.pop(0) if self.parts else b""

            def write(self, _b):
                pass

            def flush(self):
                pass
        shell = B.Shell.__new__(B.Shell)
        shell.s, shell.log, shell.label = Port(), io.BytesIO(), None
        self.assertIn("12 broadcasts", shell.ask("eq gear heard", 0.5, B.HEARD.search))
        self.assertEqual(shell.label, ("on", "d", SHA))


class Counting(unittest.TestCase):
    def g(self, gear, shifts, refused=0, requested=255, moving=False):
        return {"gear": gear, "count": 12, "requested": requested, "moving": moving,
                "shifts": shifts, "refused": refused}

    def test_executed(self):
        self.assertEqual(B.executed(self.g(5, 15), self.g(6, 0)), 1)      # the counter has 4 bits
        self.assertEqual(B.executed(self.g(5, 3), self.g(5, 3)), 0)
        self.assertEqual(B.executed(self.g(0, 3), self.g(1, 4, 1)), 2)    # the second at the limit

    def test_begun(self):
        self.assertFalse(B.begun(self.g(5, 3), self.g(5, 3)))
        self.assertTrue(B.begun(self.g(5, 3), self.g(5, 3, requested=6)))
        self.assertTrue(B.begun(self.g(5, 3), self.g(6, 4)))

    def test_control_keeps_away_from_the_ends(self):
        self.assertEqual([B.control("rear", 1, self.g(g, 0)) for g in (5, 9, 11)], [0, 1, 1])
        self.assertEqual([B.control("rear", -1, self.g(g, 0)) for g in (5, 2, 0)], [1, 0, 0])
        self.assertEqual([B.control("front", 1, self.g(g, 0)) for g in (0, 1)], [2, 3])

    def test_chance(self):
        self.assertAlmostEqual(B.chance([1] * 5), 1 / 32)
        self.assertEqual(B.chance([]), 1.0)
        self.assertEqual(B.chance([0, 0]), 1.0)
        self.assertAlmostEqual(B.chance([2, -1]), 0.5)
        self.assertGreater(B.chance([-3, -1]), 0.9)


class Plan(unittest.TestCase):
    def test_both_codes_get_the_same_presses(self):
        for n in range(0, len(B.ORDER), 2):
            self.assertEqual(B.block_plan(7, n), B.block_plan(7, n + 1))
            self.assertEqual({B.ORDER[n][1], B.ORDER[n + 1][1]}, {"off", "on"})
            self.assertEqual(B.ORDER[n][0], B.ORDER[n + 1][0])
        self.assertNotEqual(B.block_plan(7, 0), B.block_plan(7, 2))
        self.assertNotEqual(B.block_plan(7, 0), B.block_plan(8, 0))

    def test_a_press_has_time_to_run(self):
        """A lever gives a press up after 1000 ms."""
        for seg in B.block_plan(1, 0):
            t = [p[0] for p in seg["presses"]] + [seg["length"]]
            self.assertGreater(min(b - a for a, b in zip(t, t[1:])) - 0.08, 1.15)

    def test_the_boards_ran_that_plan(self):
        rs = B.fake_rows(blocks=[0, 1])
        for a, b in zip(segments(rs, "off"), segments(rs, "on")):
            self.assertEqual([p["who"] for p in a["presses"]], [p["who"] for p in b["presses"]])
            self.assertEqual(a["near"], b["near"])
            self.assertLess(max(abs(p["slip"]) for p in a["presses"] + b["presses"]), 20)


class Boards(unittest.TestCase):
    def test_dry_run(self):
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(B.main(["dry"]), 0)
        self.assertIn("INVENTED BOARDS", out.getvalue())

    def test_flashes_only_what_changes(self):
        rig = B.FakeRig()
        runner = B.Runner(rig, lambda r: None, lambda _: None)
        for n in range(3):
            runner.block(n, 1)
        self.assertEqual(rig.flashes, 6)

    def test_mixed_images_are_refused(self):
        for wrong in ({"front": ("off", "d", "ffffffff")}, {"lever": ("on", "x", SHA)},
                      {"front": ("off", "m", SHA)}, {"near": None}):
            with self.assertRaisesRegex(B.Stop, "mixed images"):
                B.fake_rows(blocks=[0], labels=wrong)

    def test_a_restart_of_any_board(self):
        for board in B.BOARDS:
            rs = B.fake_rows(blocks=[0, 1], on={"restart": 0.05, "board": board})
            self.assertTrue(any(board in r.get("restart", []) for r in rs), board)
            code, lines = B.judge(rs)       # two blocks: not measured, and still a FAIL
            self.assertEqual((code, failed(lines)), (1, ["restart"]))

    def test_a_restart_of_the_old_code_is_told_and_no_fault(self):
        rs = B.fake_rows(blocks=[0, 1], off={"restart": 0.05})
        code, lines = B.judge(rs)
        self.assertEqual(code, 2)
        self.assertTrue(says(lines, "restarted or gone with the off code: rear"))

    def test_a_restart_between_two_blocks(self):
        rig, out = B.FakeRig(), []
        runner = B.Runner(rig, out.append, lambda _: None)
        runner.block(0, 1)
        runner.block(1, 1)
        rig.born["rear"] = rig.t
        runner.block(2, 1)
        first = next(r for r in out if r["row"] == "segment" and r["block"] == 2)
        self.assertEqual(first["restart"], ["rear"])

    def test_a_board_that_goes_away(self):
        rs = B.fake_rows(blocks=[0, 1], on={"gone": "front"})
        self.assertEqual(rs[-1]["row"], "stopped")
        self.assertEqual(B.judge(rs)[0], 1)
        self.assertTrue(says(B.judge(rs)[1], "the front board is gone"))

    def test_the_console_of_a_probe_is_no_restart(self):
        rs = B.fake_rows(blocks=[0, 1], on={"gone": "lever"})
        code, lines = B.judge(rs)
        self.assertEqual(code, 2)
        self.assertTrue(says(lines, "look: the console of the lever went away with the on code"))

    def test_a_neighbour_that_ignores_its_command(self):
        rs = B.fake_rows(blocks=[0], off={"stuck": True})
        self.assertEqual({r["invalid"] for r in segments(rs, "off")},
                         {"the neighbour did not take its command"})

    def test_a_gear_that_cannot_be_read_is_told(self):
        rs = B.fake_rows(blocks=[0, 1], on={"dumb": 0.05})
        self.assertTrue(any(p["invalid"] for r in segments(rs, "on") for p in r["presses"]))
        code, lines = B.judge(rs)
        self.assertEqual(code, 2)
        self.assertTrue(says(lines, "presses, the gear could not be read"))


class Judging(unittest.TestCase):
    def check(self, rs, code, limits=()):
        got, lines = B.judge(rs)
        self.assertEqual((got, sorted(failed(lines))), (code, sorted(limits)), "\n".join(lines))
        return lines

    def change(self, rs, code, fn, every=1, **want):
        n = 0
        for s in segments(rs, code):
            for p in s["presses"]:
                if all(p.get(k, s.get(k)) == v for k, v in want.items()):
                    n += 1
                    if n % every == 0:
                        fn(p)

    def test_good(self):
        self.check(rows(), 0)

    def test_lost(self):
        rs = rows()
        self.change(rs, "on", lambda p: p.update(ran=0, ms=None), 12, who="rear", near=False)
        self.check(rs, 1, ["lost"])

    def test_lost_of_the_old_code_beside_the_neighbour_hides_nothing(self):
        rs = rows()
        self.change(rs, "off", lambda p: p.update(ran=0, ms=None), 4, near=True)
        self.change(rs, "on", lambda p: p.update(ran=0, ms=None), 10, who="rear", near=False)
        self.check(rs, 1, ["lost"])

    def test_doubled(self):
        rs = rows()
        self.change(rs, "on", lambda p: p.update(ran=2), 60)
        self.check(rs, 1, ["doubled"])
        rs = rows()
        self.change(rs, "on", lambda p: p.update(other=1), 60)
        self.check(rs, 1, ["doubled"])
        rs = rows()         # one more is no proof of a fault, and no PASS either
        segments(rs, "on")[0]["presses"][0].update(ran=2)
        self.assertTrue(says(self.check(rs, 3), "NOT SHOWN: direct: no more doubled"))

    def test_slower(self):
        rs = rows()
        self.change(rs, "on", lambda p: p.update(ms=p["ms"] and p["ms"] + 9), who="rear")
        self.assertIn("p95", failed(B.judge(rs)[1]))

    def test_late_also_without_a_time(self):
        for ms in (900.0, None):
            rs = rows()
            self.change(rs, "on", lambda p, m=ms: p.update(ran=1, ms=m), 12, who="rear", near=False)
            self.assertIn("late", failed(B.judge(rs)[1]))

    def test_forwarded(self):
        rs = rows()
        self.change(rs, "on", lambda p: p.update(ran=0, ms=None), 7, who="front", near=False)
        self.assertIn("forwarded", failed(B.judge(rs)[1]))

    def test_displays(self):
        rs = rows()
        for s in segments(rs, "on"):
            s["displays"]["rear"][0] -= 4
        self.check(rs, 1, ["missed"])
        rs = rows()
        for s in segments(rs, "on")[::4]:
            s["displays"]["front"][2] += 1
        self.check(rs, 1, ["track"])

    def test_the_offset_does_not_help(self):
        rs = rows()
        old, new = segments(rs, "off"), segments(rs, "on")
        for a, b in zip(old, new):
            b["presses"], b["covered"] = copy.deepcopy(a["presses"]), copy.deepcopy(a["covered"])
        lines = self.check(rs, 3)
        self.assertEqual(sum(x.startswith("NOT SHOWN: beside") for x in lines), 2)

    def test_restart_in_a_block_that_was_done_again(self):
        rs = rows()
        at = next(i for i, r in enumerate(rs) if r["row"] == "end" and r["block"] == 0) + 1
        head = {**next(r for r in rs if r["row"] == "block" and r["block"] == 1)}
        seg = {**segments(rs, "on")[0], "restart": ["front"], "invalid": "a board restarted"}
        lines = self.check(rs[:at] + [head, seg] + rs[at:], 1, ["restart"])
        self.assertTrue(says(lines, "left out: block 2 (on)"))

    def test_not_measured(self):
        def drop_last(rs):
            del rs[-3:]

        def swap(rs):
            heads = [r for r in rs if r["row"] == "block" and r["block"] < 2]
            for key in ("code", "labels"):      # each block is sound, their order is not
                heads[0][key], heads[1][key] = heads[1][key], heads[0][key]

        def other_commit(rs):
            next(r for r in rs if r["row"] == "block" and r["block"] == 3)["commit"] = "ffffffff"

        def other_label(rs):
            next(r for r in rs if r["row"] == "block" and r["block"] == 3)["labels"][
                "front"] = "on.d.ffffffff"

        def twice(rs):
            rs += [r for r in rs if r.get("block") == 15]

        def far_apart(rs):
            for r in rs:
                if r["row"] == "block" and r["block"] >= 1:
                    r["at"] += 4000

        def many_invalid(rs):
            for s in segments(rs, "on")[:5]:
                s["invalid"] = "the neighbour did not send at 120 Hz"

        def bad_room(rs):
            for s in segments(rs, "off"):
                s["presses"][0].update(ran=0, ms=None)

        def front_at_4_hz(rs):
            for r in rs:
                if r["row"] == "segment":
                    r["covered"] = [[5, 168] for _ in r["covered"]]

        def deaf_stick(rs):
            for r in rs:
                if r["row"] == "segment":
                    r["displays"]["front"][0] = 0

        def scatter(rs):
            rng = random.Random(1)
            for r in rs:
                for p in r.get("presses", []):
                    p["ms"] = p["ms"] and rng.uniform(30, 700)

        def other_presses(rs):
            segments(rs, "on")[0]["presses"].pop()

        for spoil in (drop_last, swap, other_commit, other_label, twice, far_apart, many_invalid,
                      bad_room, front_at_4_hz, deaf_stick, scatter, other_presses):
            rs = rows()
            spoil(rs)
            code, lines = B.judge(rs)
            self.assertEqual(code, 2, spoil.__name__)
            self.assertTrue(says(lines, "NOT MEASURED"), spoil.__name__)

    def test_what_is_invalid_is_told(self):
        rs = rows()
        segments(rs, "on")[0]["invalid"] = "the lever counted 13 of 14 presses"
        segments(rs, "off")[3]["presses"][2]["invalid"] = "it was not sent at its time"
        lines = B.judge(rs)[1]
        self.assertTrue(says(lines, "invalid: direct on: 14 presses, the lever counted"))
        self.assertTrue(says(lines, "invalid: direct off: 1 presses, it was not sent"))
        self.assertTrue(says(lines, "1 of 40 pairs of segments left out"))


class Files(unittest.TestCase):
    def test_damaged(self):
        with tempfile.TemporaryDirectory() as d:
            f = Path(d) / "r.jsonl"
            f.write_text("\n".join(map(json.dumps, GOOD)) + "\n", encoding="utf-8")
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(B.main(["judge", str(f)]), 0)
            f.write_text(f.read_text(encoding="utf-8")[:-9], encoding="utf-8")
            with contextlib.redirect_stdout(io.StringIO()) as out:
                self.assertEqual(B.main(["judge", str(f)]), 2)
            self.assertIn("damaged", out.getvalue())

    def test_goes_on_where_the_file_ends(self):
        self.assertEqual(B.next_block([]), 0)
        rs = B.fake_rows(blocks=[0, 1])
        self.assertEqual(B.next_block(rs), 2)
        self.assertEqual(B.next_block(rs[:-1]), 1)      # it broke off: again
        with self.assertRaises(ValueError):
            B.next_block([r for r in rs if r.get("block") == 1])
        with self.assertRaises(ValueError):
            B.next_block(rs[:3] * 4)

    def test_the_runbook_has_these_limits(self):
        page = (REPO / "docs/evidence/bench/2026-12-26-timing-offset-runbook.md").read_text(
            encoding="utf-8")
        for name in B.LIMITS:
            self.assertIn(f"`{name}`", page)


class Rates(unittest.TestCase):
    """Few rounds, so wide bounds: that the simulation finds what it is asked for. The
    runbook has the numbers of 1000."""

    def test_good_and_bad(self):
        wanted = [c for c in B.CASES if c[0].startswith("good: ") or c[3] in ("lost", "p95")
                  and ("5 %" in c[0] or "8.3 ms)" in c[0])]
        self.assertEqual(len(wanted), 3)
        for what, breaks, codes, fails in B.simulate(12, cases=wanted):
            if breaks is None:
                self.assertLessEqual(codes[1], 0.25, what)
            else:
                self.assertGreaterEqual(fails[breaks], 0.7, what)


if __name__ == "__main__":
    unittest.main()
