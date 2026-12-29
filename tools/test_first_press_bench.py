#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""first_press_bench.py on invented boards: what it counts, and what its timing model says."""

from __future__ import annotations

import re
import sys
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
        self.assertEqual([sum("steps" in r for r in rig.of(s)) for s in F.STEPS], [80, 200, 3])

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

    def test_lost_answers_are_no_lost_presses(self):
        for seed in range(4):
            self.assertIn(sit(["mute"], seed, ("new",))[1][NEW][0], ("PASS", "NOT MEASURED"))

    def test_too_few(self):
        rig, _ = sit(steps=("new",))
        rows = F.settled(rig.rows)[:150]
        self.assertEqual(F.code_of(F.judge(rows)), 2)
        self.assertEqual(F.code_of([]), 2)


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
        r = {"at": {"advertised": 1, "connected": 505}, "link": 10015, "scan": 0}
        self.assertEqual((F.phase(r), F.missed(r)), (15, 0))
        r["at"]["connected"] = 520
        self.assertEqual(F.missed(r), 1)


class Model(unittest.TestCase):
    def test_what_the_runbook_says(self):
        self.assertTrue(0.14 < F.predict(30, 30)[0] < 0.19)
        self.assertTrue(0.06 < F.predict(30, 30, rest=150)[1] < F.predict(30, 30, rest=400)[1] < 0.16)
        self.assertTrue(0.40 < F.predict(60, 30)[1] < 0.50)
        self.assertEqual(F.predict(20, 31.25), (0, 0))
        self.assertGreater(F.predict(20, 30)[0], 0)
        self.assertLess(F.predict(20, 31.25, loss=0.01)[1], 0.01)

    def test_lever_and_gear_changer_fit(self):
        """The interval in main_ble.c against the window in eq_ble_remote.c."""
        app = Path(__file__).resolve().parent.parent / "apps"
        lever = (app / "remote/src/main_ble.c").read_text(encoding="utf-8")
        rear = (app / "equipment/src/eq_ble_remote.c").read_text(encoding="utf-8")
        interval = int(re.search(r"#define RM_ADV_INTERVAL\s+(0x\w+)u", lever)[1], 16) * 0.625
        window = int(re.search(r"#define SCAN_WINDOW\s+(\d+)u", rear)[1]) * 0.625
        every = int(re.search(r"#define SCAN_INTERVAL\s+(\d+)u", rear)[1]) * 0.625
        self.assertEqual((interval, window, every), (20, 31.25, F.SCAN_MS))
        self.assertEqual(F.predict(interval, window)[0], 0)

    def test_the_steps_have_their_images(self):
        self.assertEqual(B.NEEDS["old"], ["rear_old", "lever_old"])
        self.assertEqual(B.NEEDS["long"], ["rear_new", "lever_new"])


if __name__ == "__main__":
    unittest.main()
