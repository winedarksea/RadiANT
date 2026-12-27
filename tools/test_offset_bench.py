#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""The procedure and the judgement of offset_bench.py, on invented boards and rows."""

from __future__ import annotations

import contextlib
import copy
import io
import json
import os
import random
import re
import sys
import tempfile
import time
import unittest
import unittest.mock
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import offset_bench as B  # noqa: E402
import offset_stamps as T  # noqa: E402

REPO = Path(__file__).resolve().parent.parent
SHA = "0123abcd"
GOOD = B.invented_rows(random.Random(3), {}, {})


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
                     "member #%u slot %u: %s,", "BLE %s%s; period %u%s, every %u%s", ", advertising", "device type 0x%02x #%u"):
            self.assertIn(text, eq)
        self.assertIn('"began %lld now %lld ms"', eq)
        self.assertIn('"no shift since the start, now %lld ms"', eq)
        self.assertIsNone(B.BEGAN.search("no shift since the start, now 1234 ms"))
        lever = src("apps/remote/src/rm_shell.c")
        self.assertIn("inputs: presses %u ", lever)
        self.assertIn('"control %u pressed for %u ms, now %lld ms"', lever)
        near = src("archive/spikes/act_latency/src/component.c")
        for text in ("STATUS component r1=%d period=%u ", "tx=%ld", "freq=%u asleep=%d",
                     "offset %s (rc %d)", "master %s rc %d", "rate %d us"):
            self.assertIn(text, near)

    def test_neighbour_status(self):
        m = B.NEAR.search("STATUS component r1=0 period=273 link=ri remaining=0 outstanding=0 "
                          "tx=77 rx=0 closed=1 exec=0 line=0 devnum=30003 freq=57 asleep=0")
        self.assertEqual(m.groups(), ("273", "77", "57", "0"))

    def test_advertising(self):
        for ble, want in (("on, advertising", ("on", ", advertising")), ("on", ("on", None)),
                          ("off", ("off", None))):
            m = B.ADVERTISES.search(f"radios: RadiANT on, BLE {ble}; period 273 (standby grid), "
                                    "every 1")
            self.assertEqual(m.groups(), want)

    def test_the_build_script_names_the_images_so(self):
        ps = (REPO / "scripts" / "build_offset_bench.ps1").read_text(encoding="utf-8")
        self.assertIn('$t.label = "$code.$($s.radio).$sha"', ps)
        self.assertIn('label = "near.x.$sha"', ps)
        self.assertEqual(ps.count("status --porcelain --untracked-files=all"), 2)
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
                if len(self.parts) == 1:
                    time.sleep(0.03)        # the prompt comes later than the line
                return self.parts.pop(0) if self.parts else b""

            def write(self, _b):
                pass

            def flush(self):
                pass
        shell = B.Shell.__new__(B.Shell)
        shell.s, shell.log, shell.label = Port(), io.BytesIO(), None
        self.assertIn("12 broadcasts", shell.ask("eq gear heard", 0.5, B.HEARD.search))
        shell.s.parts = [b"", b"eq gear time\r\nbegan 12 now 34 m", b"s\r\n", b"on.d.0123abcd:~$ "]
        self.assertIn("now 34 ms", shell.ask("eq gear time", 0.5, B.BEGAN.search))
        self.assertGreaterEqual(time.perf_counter() - shell.at, 0.03)
        self.assertEqual(shell.label, ("on", "d", SHA))


class Clocks(unittest.TestCase):
    """The time of a shift comes from the boards' own clocks, however slow their consoles are."""

    LATE = {"lever": 0.006, "rear": 0.0015}     # the lever's line crawls over a slow port

    def rig(self, slow):
        """Two boards that started long before this PC's clock, `slow` s for each answer."""
        rng, t = random.Random(4), [100.0]
        rig = B.Rig.__new__(B.Rig)
        rig.clock, rig.shell, rig.log, rig.now = {}, {}, io.BytesIO(), lambda: t[0]
        rig.shift = 0.0         # when the last one began, on our clock
        rig.ahead = ahead = {"lever": 5000.0, "rear": 77.0}
        rig.hangs = 0.0         # s more for the next answer
        rig.t = t

        class Shell:
            at = 0.0
        for b in ahead:
            rig.shell[b] = Shell()

        def ask(board, line, limit=1.0, read=None):
            t[0] += 0.003
            now = round(1000 * (t[0] + ahead[board]))
            rig.shell[board].at = t[0] + self.LATE[board] + rng.uniform(0, 0.004) + rig.hangs
            said = (f"control 0 pressed for 80 ms, now {now} ms" if board == "lever" else
                    f"began {round(1000 * (rig.shift + ahead[board]))} now {now} ms")
            if board == "lever":
                rig.shift = t[0] + rig.takes
            t[0] += slow + rig.hangs
            rig.hangs = 0.0
            return said
        rig.ask = ask
        return rig

    def one(self, rig, takes):
        """The time of one shift that begins `takes` s after its press."""
        rig.takes = takes
        said = rig.press(0)
        return B.ms_between(rig.pressed_at(said), rig.began("rear"))

    def test_a_time_is_the_true_one_and_the_same_few_ms(self):
        less = 1000 * (self.LATE["rear"] - self.LATE["lever"])
        for slow in (0.01, 0.1):        # the second is what one whole answer took on 2026-12-26
            rig, got = self.rig(slow), []
            for i in range(40):         # what a press waits for a beacon: 1 to 9 ms
                ms, why = self.one(rig, 0.001 * (1 + i % 9))
                self.assertIsNone(why)
                got.append((ms, ms - (1 + i % 9) - less))
            self.assertLess(min(ms for ms, _ in got), 0)        # and not refused for it
            self.assertLess(max(abs(off) for _, off in got[8:]), 3)
            self.assertLess(abs(sum(off for _, off in got[8:])) / 32, 1)

    def test_the_shift_of_another_press_is_no_time(self):
        self.assertEqual(B.ms_between(5.0, 4.99), (-10.0, None))
        for press, shift in ((5.0, 5.0 - B.GAP_S[0] + 1.0), (None, 5.0), (5.0, None)):
            self.assertEqual(B.ms_between(press, shift), (None, "a time could not be read"))

    def test_a_board_that_began_again_behind_an_open_port(self):
        for board in ("lever", "rear"):
            rig = self.rig(0.01)
            for _ in range(10):
                self.one(rig, 0.005)
            rig.ahead[board] = 0.2 - rig.t[0]       # its clock starts at 0
            for _ in range(10):
                rig.t[0] += 1.6
                ms, why = self.one(rig, 0.005)
                self.assertIsNone(why)
                self.assertLess(abs(ms), 10)

    def test_a_slow_answer_is_no_restart(self):
        for board in ("lever", "rear"):
            rig = self.rig(0.01)
            for _ in range(10):
                self.one(rig, 0.005)
            rig.hangs = 0.9
            rig.told(board, *{"lever": ("rm press 0 80", B.PRESSED),
                              "rear": ("eq gear time", B.BEGAN)}[board])
            self.assertEqual(len(rig.clock[board]), B.CLOCKS)
            self.assertLess(abs(self.one(rig, 0.005)[0]), 10)

    def test_the_times_of_a_whole_block(self):
        """On the invented boards a press waits up to 9 ms, and the lever's answers take longer."""
        rs = B.fake_rows(blocks=[0, 1])
        for code in B.CODES:
            ms = [p["ms"] for r in segments(rs, code) if not r["near"] for p in r["presses"]
                  if p["who"] == "rear"]
            self.assertLess(min(ms), 0)
            self.assertGreater(min(ms), -8)
            self.assertLess(max(ms), 12)
            self.assertEqual({p["invalid"] for r in segments(rs, code) for p in r["presses"]}, {None})

    def test_a_lever_that_restarts_spoils_no_later_time(self):
        rs = B.fake_rows(blocks=[0, 1], on={"restart": 0.02, "board": "lever"})
        segs = segments(rs, "on")
        self.assertTrue(any(r["restart"] for r in segs[:-1]))
        sound = [p for r in segs if not r["invalid"] and not r["near"] for p in r["presses"]]
        self.assertTrue(sound)
        for p in sound:
            self.assertIsNone(p["invalid"])
            self.assertLess(p["ms"], 300)

    def test_no_answer_is_no_time(self):
        rig = self.rig(0.01)
        rig.ask = lambda *_: ""
        self.assertIsNone(rig.press(0))
        self.assertIsNone(rig.pressed_at(None))
        self.assertIsNone(rig.began("rear"))
        rs = B.fake_rows(blocks=[0], off={"timeless": True})
        self.assertEqual({p["invalid"] for r in segments(rs, "off") for p in r["presses"]},
                         {None, "a time could not be read"})

    def test_the_first_file_can_still_be_judged(self):
        rs = rows()
        for r in rs:
            if r["row"] == "block":
                r["version"] = 3
        self.assertEqual(B.judge(rs)[0], B.judge(rows())[0])
        rs[0]["version"] = 4            # half with one measure, half with the other
        self.assertTrue(says(B.judge(rs)[1], "another version"))


class Stamps(unittest.TestCase):
    """The arithmetic of offset_stamps.py on invented receive times."""

    def ticks(self, device=None, ppm=0.0, seconds=12.0, start=0.0, lost=0.1, seed=1):
        rng, delays = random.Random(seed), T.pattern(device, 5) if device else T.FLAT
        period = T.SLOT_US * (1 - ppm * 1e-6)
        return [round((start + k * period + delays[k % 30] + rng.gauss(0, 12)) / T.US)
                for k in range(int(seconds * 120)) if rng.random() > lost]

    def test_a_pattern_is_known_from_an_even_beat_and_from_another(self):
        for ppm in (0.0, 27.5, 147.6, 251.0, -60.0):
            moved, even = self.ticks(20431, ppm), self.ticks(None, ppm)
            fault, grid, _ = T.judge(moved, 20431, 5, True)
            self.assertIsNone(fault)
            self.assertAlmostEqual(grid.early_ppm, ppm, delta=1.0)
            self.assertIn("evenly", T.judge(moved, 20431, 5, False)[0])
            self.assertIn("pattern", T.judge(moved, 20432, 5, True)[0])
            self.assertIn("pattern", T.judge(even, 20431, 5, True)[0])
            self.assertIsNone(T.judge(even, 20431, 5, False)[0])
        self.assertIsNone(T.clean(moved, T.pattern(20431, 5))[2] or None)
        self.assertIn("only", T.judge(self.ticks(20431, seconds=1), 20431, 5, True)[0])

    def test_a_beacon_with_the_time_of_the_one_after_it(self):
        """The stick does that when another frame begins 0.45 to 0.56 ms after it (measured on
        2026-12-26: 27 of 1323 beacons, and 70 us rms where it is 15)."""
        for device in (20431, None):
            delays, good = T.pattern(20431, 5) if device else T.FLAT, self.ticks(device, 27.5)
            bad = [x + 15 if 300 < i < 420 and i % 2 else x for i, x in enumerate(good)]
            self.assertGreater(T.fit(bad, delays).rms, T.FITS_US)
            fault, grid, text = T.judge(bad, 20431, 5, bool(device))
            self.assertIsNone(fault)
            self.assertIn("60 with the time of another", text)
            self.assertAlmostEqual(T.phase(T.fit(good, delays), grid, grid.middle), 0, delta=3)
            # As late, and too many; or a stray one that is late by something else.
            many = [x + 15 * (i % 4 == 0) for i, x in enumerate(good)]
            self.assertIsNotNone(T.judge(many, 20431, 5, bool(device))[0])
            stray = [x + 7 * (i % 8 == 0) for i, x in enumerate(good)]
            self.assertIsNotNone(T.judge(stray, 20431, 5, bool(device))[0])

    def test_where_one_grid_lies_against_the_other(self):
        for first in (-4000.0, -200.0, 300.0, 4100.0):
            a = T.fit(self.ticks(20431, 20.0), T.pattern(20431, 5))
            # A whole number of beacons later, at another place of its pattern.
            b = T.fit(self.ticks(30003, start=first + 7 * T.SLOT_US, seed=2), T.pattern(30003, 5))
            rate = T.slide(a, b)
            self.assertAlmostEqual(rate, 20.0, delta=1.0)
            self.assertAlmostEqual(T.wrap(T.phase(a, b, a.middle) - first
                                          - rate * a.middle / 1e6), 0.0, delta=8.0)

    def test_one_second_is_enough_when_the_rate_is_known(self):
        whole = T.fit(self.ticks(20431, 20.0), T.pattern(20431, 5))
        part = T.fit(self.ticks(20431, 20.0, seconds=1.0, start=0.0, seed=5), T.pattern(20431, 5),
                     period=whole.period)
        self.assertLess(abs(T.phase(whole, part, part.middle)), 10)

    def test_a_press_that_meets_the_neighbour(self):
        times = [0.0, 1.4, 2.8, 4.2]
        self.assertEqual(T.meeting(-280.0, 100.0, times, 0.25), 2)      # 0 us at 2.8 s
        self.assertEqual(T.meeting(280.0, -100.0, times, 0.25), 2)
        self.assertEqual(T.meeting(T.SLOT_US - 140.0, 100.0, times, 0.25), 1)   # the next beacon
        self.assertIsNone(T.meeting(1000.0, 100.0, times, 0.25))
        self.assertIsNone(T.meeting(110.0, 100.0, [0.0], 0.25))         # over in 0.1 s
        self.assertEqual(T.meeting(110.0, -100.0, [0.0], 0.25), 0)      # it has just begun


class Counting(unittest.TestCase):
    def g(self, gear, shifts, refused=0, requested=255, moving=False):
        return {"gear": gear, "count": 12, "requested": requested, "moving": moving,
                "shifts": shifts, "refused": refused}

    def test_executed(self):
        self.assertEqual(B.executed(self.g(5, 15), self.g(6, 0)), 1)      # the counter has 4 bits
        self.assertEqual(B.executed(self.g(5, 3), self.g(5, 3)), 0)
        self.assertEqual(B.executed(self.g(0, 3), self.g(1, 4, 1)), 2)    # the second at the limit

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
            self.assertGreater(min(b - a for a, b in zip(t, t[1:])) - B.READ_S, 1.15)

    def test_slow_answers_do_not_make_the_next_press_late(self):
        """Beside Bluetooth three answers take up to 0.2 s: on 2026-12-26 half the presses were
        over 100 ms late."""
        rs = B.fake_rows(blocks=[0, 1], on={"read": 0.07}, off={"read": 0.07})
        for r in segments(rs, "off") + segments(rs, "on"):
            self.assertLess(max(p["slip"] for p in r["presses"]), 20)
            self.assertEqual({p["invalid"] for p in r["presses"]}, {None})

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

    def test_the_neighbours_offset_is_as_ours(self):
        """The real shell refuses `act offset` while the channel is closed (rc 21), and then
        keeps the setting for the next start."""
        for code in B.CODES:
            rig = B.FakeRig()
            rig.prepare(code, "d")
            self.assertEqual(rig.spike.offset, code == "on")
            self.assertFalse(rig.near_offset(code != "on"))
            self.assertFalse(rig.neighbour(True))       # it runs, and not as ours: told
            self.assertTrue(rig.near_offset(code == "on"))
            self.assertTrue(rig.neighbour(True))
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(B.near(None, rig), 0)
        self.assertNotIn("WRONG", out.getvalue())
        rs = B.fake_rows(blocks=[0, 1])
        self.assertEqual({r["invalid"] for r in rs if r["row"] == "segment"}, {None})
        self.assertFalse(rig.spike.offset)

    def test_an_offset_that_does_nothing_is_refused(self):
        for fault in ("dud", "flat"):       # as the old code; or the exact rate and no pattern
            with self.assertRaisesRegex(B.Stop, "no proof on the air: the rear: it does not send "
                                                "the pattern"):
                B.fake_rows(blocks=[0, 1], on={fault: True})
        # Were the proof blind: the first also slides at another rate than it should. The
        # second does not, and is caught by the presses.
        with self.assertRaisesRegex(B.Stop, "the two slide by (19|20)"):
            B.fake_rows(blocks=[0, 1], on={"dud": True, "blind": True})

    def test_a_pattern_in_the_old_image_is_refused(self):
        def tune(rig, really=B.FakeRig.tune):
            really(rig)
            rig.grid["rear"] = (rig.grid["rear"][0], T.pattern(rig.devices["rear"], 5))
        with unittest.mock.patch.object(B.FakeRig, "tune", tune), \
                self.assertRaisesRegex(B.Stop, "the rear: it does not send evenly"):
            B.fake_rows(blocks=[0])

    def test_the_press_that_met_the_neighbour(self):
        """At any rate that the run allows: with the old code it is lost or late, with the new one not."""
        for ppm, plain in ((20, 120), (-10, 70), (-50, 170)):
            rs = B.fake_rows(blocks=[0, 1], ppm=ppm, plain=plain)
            for code in B.CODES:
                near = [r for r in segments(rs, code) if r["near"]]
                met = [p for r in near for p in r["presses"] if p.get("met")]
                self.assertEqual({r["invalid"] for r in near}, {None})
                self.assertGreater(len(met), 2)
                for p in met:
                    self.assertEqual(p["ran"] == 0 or p["ms"] > 200, code == "off", (ppm, plain, p))

    def test_grids_that_do_not_end_where_they_should(self):
        rig, out = B.FakeRig(), []
        runner = B.Runner(rig, out.append, lambda _: None)
        watch = rig.watch

        def bump():             # the neighbour's beacons jump by 0.5 ms while the presses run
            watch()
            rig.start["near"] += 0.0005
        rig.watch = bump
        runner.block(0, 1)
        why = {r["invalid"] for r in out if r["row"] == "segment" and r["place"]}
        self.assertIn("the two grids did not end where they should", why)
        self.assertLessEqual(why, {"the two grids did not end where they should",
                                   "the two grids were not seen at the end"})

    def test_a_neighbour_too_weak_to_cover(self):
        weak = {"weak": True}
        code, lines = B.judge(B.fake_rows(off=weak, on=weak))
        self.assertEqual(code, 2)
        self.assertTrue(says(lines, "NOT MEASURED: direct: the neighbour does not cover the rear"))
        code, lines = B.judge(B.fake_rows(off=weak, on={**weak, "lose": 0.1}))
        self.assertEqual(code, 1)       # harm that needs no neighbour is a FAIL all the same

    def test_bluetooth_that_does_not_advertise(self):
        with self.assertRaisesRegex(B.Stop, "the rear does not advertise"):
            B.fake_rows(on={"silent": True})

    def test_a_neighbour_that_ignores_its_command(self):
        rs = B.fake_rows(blocks=[0], off={"stuck": True})
        self.assertEqual({r["invalid"] for r in segments(rs, "off")[1:]},
                         {"the neighbour did not take its command"})

    def test_a_gear_that_cannot_be_read_is_told(self):
        rs = B.fake_rows(blocks=[0, 1], on={"dumb": 0.05})
        self.assertTrue(any(p["invalid"] for r in segments(rs, "on") for p in r["presses"]))
        code, lines = B.judge(rs)
        self.assertEqual(code, 2)
        self.assertTrue(says(lines, "presses, the gear could not be read"))


class Port(unittest.TestCase):
    """What a port that does not open means, with the real rig and no board."""

    def rig(self, exc):
        rig = B.Rig.__new__(B.Rig)
        rig.shell, rig.ran, rig.log = {}, {}, io.BytesIO()
        rig.port = lambda board: "COM5"

        def shell(*_):
            raise OSError(exc)
        return rig, unittest.mock.patch.object(B, "Shell", shell)

    def stop(self, exc, seen):
        rig, shell = self.rig(exc)
        rig.ran = {"rear": "off"} if seen else {}
        with shell, self.assertRaises(B.Stop) as got:
            rig.open("rear", 0.01)
        return B.stopped(got.exception, 1, B.Runner(rig, None))

    # As COM5 answered on 2026-12-26 while another program had it.
    BUSY = "could not open port 'COM5': PermissionError(13, 'Access is denied.', None, 5)"
    AWAY = "could not open port 'COM5': FileNotFoundError(2, 'No such file.', None, 2)"

    def test_held_by_another_program_is_no_restart(self):
        for busy in (self.BUSY, "[Errno 16] could not open port /dev/ttyACM0: [Errno 16] busy"):
            row = self.stop(busy, True)
            self.assertEqual((row["restart"], row["silent"]), ([], None))
            self.assertIn("held by another program", row["why"])
            self.assertEqual(B.judge([row])[0], 2)

    def test_gone_is_the_fault_of_the_code_it_ran(self):
        row = self.stop(self.AWAY, True)        # block 2 is the new code's, not yet flashed
        self.assertEqual((row["restart"], row["code"]), (["rear"], "off"))
        self.assertEqual(B.judge([row])[0], 2)
        self.assertEqual(B.judge([{**row, "code": "on"}])[0], 1)

    def test_the_neighbours_port_goes_away_in_its_own_check(self):
        with unittest.mock.patch.object(B, "Stick", lambda *_: None):
            rig = B.NearRig(unittest.mock.Mock(out=os.devnull, stick="006"))
        rig.shell["near"] = unittest.mock.Mock(ask=unittest.mock.Mock(side_effect=OSError("away")))
        self.assertEqual(rig.ask("near", "act rate"), "")
        self.assertEqual(rig.shell, {})
        rig.log.close()

    def test_never_there_is_no_restart(self):
        self.assertEqual(self.stop(self.AWAY, False)["restart"], [])


class WayBack(unittest.TestCase):
    def rig(self, folder, stuck=None):
        rig = B.Rig.__new__(B.Rig)
        rig.images, rig.sha, rig.ran, rig.flashed = Path(folder), SHA, {}, []
        rig.files = {(b, c, r): f"{b}_{B.RADIOS[r]}_{c}.uf2"
                     for b in B.USB for c in B.CODES for r in B.RADIOS}
        rig.sums = {f: "sum of " + f for f in rig.files.values()}

        def flash(board, file):
            if stuck and rig.flashed and rig.flashed[-1] == stuck:
                raise B.Stop("the drive did not come")
            rig.flashed.append(file)

        def shell(board, wait=0):
            key = next(k for k, f in rig.files.items() if f == rig.flashed[-1])
            return unittest.mock.Mock(label=(*key[1:], SHA)) if rig.flashed else None
        rig.flash, rig.open = flash, shell
        return rig

    def test_every_image_is_left_once(self):
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()):
            rig = self.rig(d)
            for b in B.USB:
                rig.prove(b)
            self.assertEqual(set(rig.proven()), set(rig.sums.values()))
            self.assertEqual(rig.flashed[-1], "front_direct_off.uf2")

    def test_an_image_that_holds_the_board_is_not_proven(self):
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(io.StringIO()):
            rig = self.rig(d, "rear_mpsl_off.uf2")
            with self.assertRaises(B.Stop):
                rig.prove("rear")
            self.assertEqual(rig.proven(), ["sum of rear_direct_off.uf2",
                                            "sum of rear_direct_on.uf2"])

    def test_a_run_refuses_an_image_that_was_never_left(self):
        with tempfile.TemporaryDirectory() as d:
            rig = self.rig(d)
            rig.flashed = ["rear_direct_on.uf2"]
            with self.assertRaisesRegex(B.Stop, "rear_direct_off.uf2 was never flashed away"):
                rig.prepare("off", "d")
            self.assertEqual(rig.flashed, ["rear_direct_on.uf2"])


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
            s["displays"]["front"][0] -= 8
        self.check(rs, 1, ["missed"])
        rs = rows()
        for s in segments(rs, "on")[::4]:
            s["displays"]["front"][2] += 1
        self.check(rs, 1, ["track"])

    def test_the_offset_does_not_help(self):
        rs = rows()
        for a, b in zip(segments(rs, "off"), segments(rs, "on")):
            b["presses"], b["displays"] = copy.deepcopy(a["presses"]), copy.deepcopy(a["displays"])
        lines = self.check(rs, 3)
        self.assertEqual(sum(x.startswith("NOT SHOWN: ") and "of the shifts sent" in x
                             for x in lines), 3)

    def test_help_on_one_radio_only(self):
        rs = rows()
        for a, b in zip(segments(rs, "off"), segments(rs, "on")):
            if a["radio"] == "m":
                b["presses"] = copy.deepcopy(a["presses"])
        self.assertTrue(says(self.check(rs, 3), "NOT SHOWN: mpsl: of the shifts sent"))

    def test_the_rate_alone_is_no_help(self):
        """Both without a pattern. However fast they slide, what becomes of the press that meets
        the neighbour stays the same."""
        for off, on in ((-111.0, -60.0), (-60.0, -111.0), (111.0, 200.0)):
            rs = B.invented_rows(random.Random(5), {"rate": off}, {"rate": on, "pattern": False})
            code, lines = B.judge(rs)
            self.assertIn(code, (1, 3))
            self.assertFalse(any(x.startswith("PASS") and "of the shifts sent" in x for x in lines))

    def test_no_proof_on_the_air(self):
        for spoil in (lambda a: a["boards"]["rear"].update(fault="it does not send evenly"),
                      lambda a: a["boards"].pop("near"), lambda a: a.update(block=99)):
            rs = rows()
            spoil(next(r for r in rs if r["row"] == "air" and r["block"] == 5))
            self.assertTrue(says(self.check(rs, 2), "block 6 has no proof on the air"))

    def test_too_few_met(self):
        rs = rows()
        for s in segments(rs, "on")[:36]:
            for p in s["presses"]:
                p.pop("met", None)
        self.assertTrue(says(self.check(rs, 2), "direct: too few presses met the neighbour"))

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
            rng = random.Random(2)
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

    def test_goes_on_after_a_stop_before_the_first_block(self):
        class NoRig:
            def __init__(self, args):
                self.sha = SHA

            def prepare(self, code, radio):
                raise B.Stop("the lever was not flashed")

            def neighbour(self, on):
                return True
        with tempfile.TemporaryDirectory() as d, \
                unittest.mock.patch.object(B, "Rig", NoRig), \
                contextlib.redirect_stderr(io.StringIO()) as err:
            f = str(Path(d) / "r.jsonl")
            for _ in range(3):
                self.assertEqual(B.main(["run", "--images", ".", "--lever-port", "a",
                                         "--near-port", "b", "--out", f]), 2)
            self.assertEqual(err.getvalue().count("the lever was not flashed"), 3)
            code, lines = B.judge(B.load(f))
        self.assertEqual(code, 2)
        self.assertEqual(sum("stopped before block 1 began" in x for x in lines), 3)

    def test_two_that_slide_too_slowly_or_too_fast_stop_the_run(self):
        """Found in the first block, not after two hours; with either code."""
        for code in (0, 1):
            for ppm in (75.0, -90.0):
                with self.assertRaisesRegex(B.Stop, "the two slide by"):
                    B.fake_rows(blocks=[code], ppm=ppm)

    def test_the_neighbours_rate_is_as_ordered(self):
        rig = B.FakeRig()
        rig.prepare("off", "d")
        self.assertEqual(rig.spike.rate, B.NEAR_RATE)
        with unittest.mock.patch.object(B.FakeSpike, "says", lambda _s, line: "not found"), \
                self.assertRaisesRegex(B.Stop, "does not do as it is told"):
            rig.prepare("off", "d")

    def test_starts_of_the_neighbour(self):
        """Two so near that the stick is deaf to one, or stamps it wrongly, are not placed."""
        rs = B.fake_rows(blocks=[0, 1])
        near = [r["place"] for r in rs if r["row"] == "segment" and r["near"]]
        self.assertLess(sum(p["tries"] for p in near), 12 * len(near))
        for p in near:
            self.assertLess(abs(p["after"] - p["due"]), 40)

    def test_a_trial(self):
        """Old and new, and new beside Bluetooth; in a file of its own, which never counts."""
        class Rig(B.FakeRig):
            def __init__(self, args):
                super().__init__()
                self.sha = SHA
        with tempfile.TemporaryDirectory() as d, \
                unittest.mock.patch.object(B, "Rig", Rig), \
                contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()) as err:
            f = str(Path(d) / "t.jsonl")
            argv = ["run", "--images", ".", "--lever-port", "a", "--near-port", "b",
                    "--trial", "--out", f]
            self.assertEqual(B.main(argv), 0)
            ran = [(r["radio"], r["code"]) for r in B.load(f) if r["row"] == "block"]
            self.assertEqual(ran, [B.ORDER[k] for k in B.TRIAL])
            self.assertEqual(B.judge(B.load(f))[0], 2)
            self.assertEqual(B.main(argv), 2)
            self.assertIn("a trial needs a new file", err.getvalue())

    def test_the_runbook_says_what_a_pass_misses(self):
        page = " ".join((REPO / "docs/evidence/bench/2026-12-26-timing-offset-runbook.md").read_text(
            encoding="utf-8").replace("\n> ", " ").split())
        self.assertIn(B.PASS_MISSES, page)
        self.assertTrue(says(B.judge(rows())[1], "RESULT: PASS. " + B.PASS_MISSES))

    def test_the_runbook_has_these_limits(self):
        page = (REPO / "docs/evidence/bench/2026-12-26-timing-offset-runbook.md").read_text(
            encoding="utf-8")
        for name in B.LIMITS:
            self.assertIn(f"`{name}`", page)


class Scan(unittest.TestCase):
    def test_a_rears_shifting_beacon_is_not_one_of_its_beacons(self):
        class W:
            MESG_BROADCAST_DATA_ID = 0x4E

        def frame(ticks, kind):
            return 0x4E, bytes(9) + bytes([0xA0, 14206 & 255, 14206 >> 8, kind, 5]) + (
                ticks % 65536).to_bytes(2, "little")
        frames = [frame(273 * k, 0x67) for k in range(60)]
        frames[30:30] = [frame(273 * 29 + 142, 0x22)]
        near = [(m, b[:10] + (30003).to_bytes(2, "little") + b"\x74" + b[13:])
                for m, b in frames[31:41]]           # the neighbour's own type
        frames += near

        class Reader:
            def next_frame(self, _end):
                return frames.pop(0) if frames else None
        scan = object.__new__(B.stamps.Scan)
        scan.r = type("R", (), {"w": W, "reader": Reader()})()
        scan.last, scan.base = None, 0
        got = scan.listen(0.05, [14206, 30003])
        self.assertEqual(len(got[30003]), 10)
        got = got[14206]
        self.assertEqual({b - a for a, b in zip(got, got[1:])}, {273})
        self.assertEqual(len(got), 60)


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
