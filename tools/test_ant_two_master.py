#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""tools/ant_two_master.py: the counting on made-up data, the plan of a run,
and the whole procedure against the simulated strap. No hardware."""

import collections
import contextlib
import io
import json
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import ant_two_master as m
import ant_wire as w
import rd_display

P = m.PERIOD_S


def block(image, arm, acked, n=10, hr=(20, 20), rd=(20, 20), valid=True):
    return {"image": image, "arm": arm, "delay_ms": None if arm == "closed" else 0,
            "requests": [{"acked": i < acked, "answered": i < acked, "result": True}
                         for i in range(n)],
            "hr": list(hr), "rd": None if arm == "closed" else list(rd),
            "phase_ms": None, "valid": valid, "why": "" if valid else "made up"}


def made_up(**over):
    """Ten blocks an arm, 95 % acknowledged and 5 % loss, except as given:
    over = {"ble_random": dict(acked=..., hr=..., rd=...)}."""
    out = []
    for image in m.IMAGES:
        for arm in m.ARMS:
            kw = {"acked": 19, "n": 20, "hr": (38, 40), "rd": (38, 40)}
            kw.update(over.get(f"{image}_{arm}", {}))
            out += [block(image, arm, **kw) for _ in range(10)]
    return {"blocks": out}


class Counting(unittest.TestCase):
    def test_every_slot_heard(self):
        t = [100 + i * P for i in range(20)]
        self.assertEqual(m.grid_count(t, 100, 100 + 19.2 * P), (20, 20))

    def test_a_hole_in_the_middle_is_lost_slots(self):
        t = [100 + i * P for i in range(20) if i not in (5, 6, 11)]
        self.assertEqual(m.grid_count(t, 100, 100 + 19.2 * P), (17, 20))

    def test_silence_at_the_end_is_lost_slots(self):
        t = [100 + i * P for i in range(5)]
        got, slots = m.grid_count(t, 100, 100 + 20.6 * P)
        self.assertEqual((got, slots), (5, 21))

    def test_nothing_heard_is_all_lost(self):
        self.assertEqual(m.grid_count([], 100, 100 + 20.5 * P), (0, 20))

    def test_late_reads_do_not_move_a_frame_to_another_slot(self):
        t = [100 + i * P + (0.03 if i % 3 else 0) for i in range(30)]
        self.assertEqual(m.grid_count(t, 99.9, 100 + 29.2 * P), (30, 30))

    def test_two_frames_in_one_slot_count_once(self):
        t = [100, 100.01, 100 + P]
        self.assertEqual(m.grid_count(t, 99.9, 100 + 1.2 * P), (2, 2))

    def test_the_phase_either_side_of_a_whole_period(self):
        hr = [100 + i * P for i in range(20)]
        for want in (0.0039, 0.120, P - 0.002):
            rd = [x + want + (0.001 if i % 2 else -0.001) for i, x in enumerate(hr)]
            self.assertAlmostEqual(m.phase_ms(hr, rd, 99, 200), 1000 * want, delta=1.1)
        self.assertIsNone(m.phase_ms(hr, [], 99, 200))

    def test_answered_without_an_acknowledgement_is_counted_apart(self):
        b = block("ble", "random", 2, n=4)
        b["requests"][3]["answered"] = True
        t = m.totals([b])
        self.assertEqual((t["requests"], t["acked"], t["answered"], t["answered_unacked"]),
                         (4, 2, 3, 1))


class Limits(unittest.TestCase):
    def test_equal_arms_pass(self):
        j = m.judge(made_up())
        self.assertEqual((j["verdict"], j["reproduced"], j["problems"]), ("PASS", [], []))

    def test_five_points_pass_and_ten_fail(self):
        self.assertEqual(m.judge(made_up(ble_random={"acked": 18}))["verdict"], "PASS")
        self.assertEqual(m.judge(made_up(ble_random={"acked": 17}))["verdict"], "FAIL")

    def test_a_starved_arm_is_named(self):
        j = m.judge(made_up(ble_shipped={"acked": 0}))
        self.assertEqual((j["verdict"], j["reproduced"]), ("FAIL", [("ble", "shipped")]))

    def test_without_bluetooth_it_is_told_but_is_not_the_limit(self):
        j = m.judge(made_up(ant_shipped={"acked": 10}))
        self.assertEqual((j["verdict"], j["reproduced"]), ("PASS", [("ant", "shipped")]))

    def test_either_channel_losing_more_fails(self):
        for arm, ch in (("random", "hr"), ("shipped", "rd")):
            j = m.judge(made_up(**{f"ble_{arm}": {ch: (20, 40)}}))
            self.assertEqual(j["verdict"], "FAIL", (arm, ch))

    def test_too_few_requests_is_not_a_pass(self):
        run = made_up()
        run["blocks"] = [b for b in run["blocks"] if b["arm"] != "shipped"]
        self.assertEqual(m.judge(run)["verdict"], "NOT VALID")

    def test_a_bad_closed_arm_is_not_a_pass(self):
        run = made_up(**{f"ble_{a}": {"acked": 12} for a in m.ARMS})
        self.assertEqual(m.judge(run)["verdict"], "NOT VALID")

    def test_invalid_blocks_do_not_count(self):
        run = made_up()
        run["blocks"].append(block("ble", "random", 0, n=200, valid=False))
        self.assertEqual(m.judge(run)["verdict"], "PASS")
        self.assertIn("1 invalid blocks", m.report(run))


class Plan(unittest.TestCase):
    def test_requests_and_phases(self):
        plan = m.schedule(7)
        n = collections.Counter()
        delays = collections.defaultdict(list)
        for v in plan:
            for b in v["blocks"]:
                n[(v["image"], b["arm"])] += b["n"]
                if b["arm"] == "random":
                    delays[v["image"]].append(b["delay_ms"])
        self.assertEqual(len(plan), 10)
        self.assertEqual(set(n), {(i, a) for i in m.IMAGES for a in m.ARMS})
        self.assertGreaterEqual(min(n.values()), m.MIN_REQUESTS)
        self.assertEqual(sorted(delays["ant"]), sorted(delays["ble"]))
        for i, d in enumerate(sorted(delays["ble"])):      # one from each twentieth
            self.assertTrue(12.3 * i - 1 <= d <= 12.3 * (i + 1), (i, d))

    def test_the_seed_makes_the_order(self):
        self.assertEqual(m.schedule(7), m.schedule(7))
        self.assertNotEqual(m.schedule(7), m.schedule(8))


class DryRun(unittest.TestCase):
    def go(self, fault, seed=2):
        rig = m.SimRig(fault, seed)
        run = {"blocks": []}
        m.Bench(rig, lambda *_: None).run(m.schedule(seed), run["blocks"].append)
        return run, m.judge(run)

    def test_a_sound_strap_passes(self):
        run, j = self.go("none")
        self.assertEqual(j["verdict"], "PASS", m.report(run))
        self.assertTrue(all(b["valid"] for b in run["blocks"]))
        for b in run["blocks"]:
            if b["arm"] != "closed":
                want = (m.SimRig.SHIPPED_MS + b["delay_ms"]) % (1000 * P)
                self.assertAlmostEqual(b["phase_ms"], want, delta=0.2)

    def test_the_bench_fault_is_found(self):
        _, j = self.go("starved")
        self.assertEqual(j["reproduced"], [("ble", "random"), ("ble", "shipped")])
        self.assertEqual(j["totals"][("ble", "random")]["acked"], 0)

    def test_the_simulated_fault_is_found_and_no_block_is_dropped(self):
        for seed in range(6):
            run, j = self.go("close", seed)
            self.assertIn(("ble", "shipped"), j["reproduced"])
            self.assertEqual(j["totals"][("ble", "shipped")]["rd_got"], 0)
            self.assertEqual([b["why"] for b in run["blocks"] if not b["valid"]], [])

    def test_heart_rate_gone_silent_is_a_result(self):
        rig = m.SimRig("close", 1)
        rig.flash("ble")
        bench = m.Bench(rig, lambda *_: None)
        bench.pump(rig.now() + 5)
        b = bench.block("ble", {"arm": "random", "delay_ms": 240, "n": 10})
        self.assertEqual((b["valid"], b["why"]), (True, "heart rate silent"))
        self.assertEqual((m._acked(b), b["hr"][0]), ((0, 10), 0))
        after = bench.block("ble", {"arm": "closed", "delay_ms": None, "n": 10})
        self.assertTrue(after["valid"])
        self.assertGreater(m._acked(after)[0], 6)


class RealRig(unittest.TestCase):
    """m.Rig with J-Link and the sticks played by the test."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.args = m.parse(["--ant-hex", "a.hex", "--ble-hex", "b.hex", "--device", "777",
                             "--out", str(Path(self.dir.name) / "run.json")])
        self.flashes = []
        self.says = ["O.K."]
        self.opened = opened = []

        class Reader:
            def __init__(self):
                self.frames = [(w.MESG_BROADCAST_DATA_ID, bytes([0, 4, 2]) + bytes(6)),
                               (w.MESG_RESPONSE_EVENT_ID, bytes([0, 1, 5])),
                               (w.MESG_RESPONSE_EVENT_ID, bytes([0, w.MESG_ACKNOWLEDGED_DATA_ID, 31]))]

            def next_frame(self, _deadline):
                if not self.frames:
                    raise OSError("unplugged")
                return self.frames.pop(0)

        class Radio:
            def __init__(self, serial, _verbose):
                self.serial, self.reader = serial, Reader()

            def open_slave(self, *a):
                opened.append((self.serial, a))

            def cmd(self, mid, payload, _name):
                opened.append((self.serial, mid, bytes(payload)))

        def jlink(cmd, **_):
            self.flashes.append(cmd)
            return mock.Mock(returncode=0, stdout=self.says[min(len(self.flashes), len(self.says)) - 1],
                             stderr="")
        for p in (mock.patch.object(m.subprocess, "run", jlink),
                  mock.patch.object(rd_display, "Radio", Radio)):
            p.start()
            self.addCleanup(p.stop)

    def test_flash_then_both_sticks(self):
        rig = m.Rig(self.args)
        rig.flash("ble")
        self.assertEqual(self.flashes[0][-3:], [str(Path("b.hex").resolve()), "-Serial", "1057737173"])
        self.assertIn(("006", (0, 777, 0x78, 5, 57, 8070)), self.opened)
        self.assertIn(("755972D7183A6183", (0, 777, 0x1E, 5, 39, 8070)), self.opened)
        self.assertIn(("006", w.MESG_CHANNEL_RADIO_TX_POWER_ID, bytes([0, 3])), self.opened)
        seen = []
        with self.assertRaisesRegex(RuntimeError, "stick is gone: unplugged"):
            while len(seen) < 20:
                seen.append(rig.poll(rig.now() + 2)[1:])
        self.assertIn(("hr", "page", bytes([4, 2]) + bytes(6)), seen)
        self.assertIn(("hr", "ev", m.EV_ACKED), seen)
        self.assertIn(("hr", "ev", m.EV_REFUSED), seen)

    def test_a_flash_that_did_not_take_is_tried_once_more(self):
        self.says = ["", "O.K."]
        m.Rig(self.args).flash("ant")
        self.assertEqual(len(self.flashes), 2)
        self.flashes.clear()
        self.says = [""]
        with self.assertRaisesRegex(RuntimeError, "failed twice"):
            m.Rig(self.args).flash("ant")


class Tool(unittest.TestCase):
    def test_a_saved_run_reads_back_to_the_same_report(self):
        with tempfile.TemporaryDirectory() as d:
            out = str(Path(d) / "run.json")
            a, b = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(a):
                rc = m.main(["--dry-run", "--seed", "4", "--fault", "starved", "--out", out])
            with contextlib.redirect_stdout(b):
                self.assertEqual(m.main(["--report", out]), rc)
            self.assertEqual(rc, 1)
            self.assertIn(b.getvalue().strip(), a.getvalue())
            self.assertEqual(json.loads(Path(out).read_text())["seed"], 4)

    def test_exit_code_0_is_not_enough_for_a_flash(self):
        self.assertTrue(m.flash_took("Downloading file [x.hex]...\nO.K.\nReset delay"))
        self.assertFalse(m.flash_took("Cannot connect to the probe/programmer.\n"))
        self.assertFalse(m.flash_took(""))


if __name__ == "__main__":
    unittest.main()
