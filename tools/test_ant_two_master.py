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
            "phase_ms": None, "valid": valid, "why": "" if valid else "made up",
            "bluetooth": m.BLUETOOTH[image]}


def made_up(**over):
    """Twenty blocks an arm, 95 % acknowledged and 5 % loss, except as given:
    over = {"ble_random": dict(acked=..., hr=..., rd=...)}."""
    out = []
    for image in m.IMAGES:
        for arm in m.ARMS:
            kw = {"acked": 19, "n": 20, "hr": (38, 40), "rd": (38, 40)}
            kw.update(over.get(f"{image}_{arm}", {}))
            out += [block(image, arm, **kw) for _ in range(20)]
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

    def test_silence_at_the_start_is_lost_slots(self):
        t = [100 + i * P for i in range(3, 20)]
        self.assertEqual(m.grid_count(t, 99.95, 100 + 19.2 * P), (17, 20))
        self.assertEqual(m.grid_count(t[-1:], 99.95, 100 + 19.2 * P), (1, 20))

    def test_a_window_that_opens_between_two_frames_loses_nothing(self):
        t = [100 + i * P + (0.02 if i % 2 else 0) for i in range(-5, 30)]
        for start in (99.9, 100.03, 100.1, 100.2):
            got, slots = m.grid_count(t, start, 100 + 19.2 * P)
            self.assertEqual(got, slots, start)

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

    def test_rd_unheard_in_both_images_is_not_no_worse(self):
        gone = {f"{i}_{a}": {"rd": (0, 40)} for i in m.IMAGES for a in ("random", "shipped")}
        j = m.judge(made_up(**gone))
        self.assertEqual(j["verdict"], "NOT VALID")
        self.assertTrue(any("0 % of RD heard" in p for p in j["problems"]), j["problems"])

    def test_the_stick_has_to_hear_80_percent_of_rd_without_bluetooth(self):
        self.assertEqual(m.judge(made_up(ant_random={"rd": (32, 40)}))["problems"], [])
        self.assertEqual(m.judge(made_up(ant_random={"rd": (31, 40)}))["verdict"], "NOT VALID")

    def test_rd_never_sent_in_the_shipped_arm_is_a_result(self):
        run = made_up(ant_shipped={"rd": (0, 40)}, ble_shipped={"rd": (0, 40)})
        j = m.judge(run)
        self.assertEqual((j["verdict"], j["problems"]), ("FAIL", []))
        self.assertEqual(j["unheard"], [("ant", "shipped"), ("ble", "shipped")])
        self.assertIn("RD opened and never heard: ant shipped, ble shipped", m.report(run))

    def test_a_block_without_evidence_of_bluetooth_spoils_the_run(self):
        for image, word in (("ble", "none"), ("ble", None), ("ant", "advertising"), ("ble", "failed")):
            run = made_up()
            next(b for b in run["blocks"] if b["image"] == image)["bluetooth"] = word
            self.assertEqual(m.judge(run)["verdict"], "NOT VALID", (image, word))

    def test_a_strap_dark_before_a_block_is_told(self):
        run = made_up()
        run["blocks"].append(dict(block("ble", "random", 0, valid=False), why=m.SILENT_BEFORE))
        self.assertEqual(m.judge(run)["verdict"], "NOT VALID")

    def test_too_few_requests_is_not_a_pass(self):
        run = made_up()
        run["blocks"] = run["blocks"][1:]
        self.assertEqual(m.judge(run)["verdict"], "NOT VALID")      # one block short
        run["blocks"] = [b for b in run["blocks"] if b["arm"] != "shipped"]
        self.assertEqual(m.judge(run)["verdict"], "NOT VALID")

    def test_a_bad_closed_arm_is_not_a_pass(self):
        run = made_up(**{f"ble_{a}": {"acked": 12} for a in m.ARMS})
        self.assertEqual(m.judge(run)["verdict"], "NOT VALID")

    def test_a_restart_of_the_strap_is_never_a_pass(self):
        for image, want in (("ble", "FAIL"), ("ant", "NOT VALID")):
            run = made_up()
            run["blocks"].append(dict(block(image, "random", 0, valid=False), why=m.RESTARTED,
                                      restarted=True))
            j = m.judge(run)
            self.assertEqual(j["verdict"], want)
            self.assertIn("restarted by itself in 1 blocks", m.report(run))

    def test_dropped_blocks_are_limited_by_cause_and_in_all(self):
        def with_dropped(image, *why):
            run = made_up()
            run["blocks"] += [dict(block(image, "shipped", 0, valid=False), why=w) for w in why]
            return m.judge(run)["verdict"]
        self.assertEqual(with_dropped("ble", m.RD_CLOSED), "PASS")
        self.assertEqual(with_dropped("ble", m.RD_CLOSED, m.RD_CLOSED), "FAIL")
        self.assertEqual(with_dropped("ant", m.RD_CLOSED, m.RD_CLOSED), "NOT VALID")
        self.assertEqual(with_dropped("ble", "RD did not open"), "PASS")
        self.assertEqual(with_dropped("ble", *["RD did not open"] * 2), "NOT VALID")
        self.assertEqual(with_dropped("ble", "a", "b"), "PASS")
        self.assertEqual(with_dropped("ble", "a", "b", "c"), "NOT VALID")

    def test_a_deficit_needs_its_interval_below_zero(self):
        """Seven points below by chance: one bad block of many."""
        run = made_up()
        mine = [b for b in run["blocks"] if (b["image"], b["arm"]) == ("ble", "shipped")]
        for b in mine[:2]:
            for r in b["requests"]:
                r["acked"] = False
        j = m.judge(run)
        self.assertLess(next(c["diff"][0] for c in j["checks"]
                             if c["what"].startswith("ble shipped: ack")), -5)
        self.assertEqual(j["verdict"], "PASS")

    def test_the_interval_is_students(self):
        for df, want in ((6, 3.707), (9, 3.250), (20, 2.845), (60, 2.660)):
            self.assertAlmostEqual(m.t_quantile(0.995, df) / want, 1, delta=0.01)
        a = [{"x": (n, 10)} for n in (9, 7, 10, 8)]
        b = [{"x": (n, 10)} for n in (10, 9, 10, 9)]
        d, lo, hi = m.difference(a, b, lambda x: x["x"])
        # Welch: 85 - 95, SEs 6.455 and 2.887, 4.15 degrees of freedom, t 4.48
        self.assertAlmostEqual(d, -10)
        self.assertAlmostEqual(hi - d, d - lo)
        self.assertAlmostEqual(hi - d, 4.48 * 7.071, delta=0.7)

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
        self.assertEqual({k: m.RUNS * v for k, v in n.items()}, dict(m.sample()))
        self.assertEqual(min(m.sample().values()), 200)
        self.assertEqual(sorted(delays["ant"]), sorted(delays["ble"]))
        for i, d in enumerate(sorted(delays["ble"])):      # one from each twentieth
            self.assertTrue(12.3 * i - 1 <= d <= 12.3 * (i + 1), (i, d))

    def test_the_seed_makes_the_order(self):
        self.assertEqual(m.schedule(7), m.schedule(7))
        self.assertNotEqual(m.schedule(7), m.schedule(8))


class DryRun(unittest.TestCase):
    def go(self, fault, seed=2, loss=0.05, runs=m.RUNS):
        run = {"blocks": []}
        for s in range(seed, seed + runs):
            rig = m.SimRig(fault, s, loss)
            m.Bench(rig, lambda *_: None).run(m.schedule(s), run["blocks"].append)
        return run, m.judge(run)

    def test_one_run_is_not_a_result(self):
        self.assertEqual(self.go("none", runs=1)[1]["verdict"], "NOT VALID")

    def test_false_alarms_are_rare_and_a_moderate_fault_is_seen(self):
        """The runbook's rates come from 400 results each; this is a guard."""
        for loss in (0.05, 0.10):
            bad = sum(self.go("none", 100 + 2 * i, loss)[1]["verdict"] != "PASS" for i in range(10))
            self.assertLessEqual(bad, 2, loss)
            seen = sum(self.go("partial", 100 + 2 * i, loss)[1]["verdict"] == "FAIL" for i in range(5))
            self.assertEqual(seen, 5, loss)

    def test_a_strap_that_crashes_or_closes_rd_does_not_pass(self):
        for fault, word in (("crash", "restarted by itself"), ("closes", m.RD_CLOSED)):
            run, j = self.go(fault)
            self.assertEqual(j["verdict"], "FAIL")
            self.assertTrue(any(word in f for f in j["faults"]), j["faults"])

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
        for seed in range(0, 12, 2):
            run, j = self.go("close", seed)
            self.assertIn(("ble", "shipped"), j["reproduced"])
            self.assertEqual(j["totals"][("ble", "shipped")]["acked"], 0)
            self.assertGreater(j["totals"][("ble", "shipped")]["rd_got"], 0)
            self.assertEqual([b["why"] for b in run["blocks"] if not b["valid"]], [])

    def test_heart_rate_gone_silent_is_a_result(self):
        rig = m.SimRig("close", 1)
        rig.flash("ble")
        bench = m.Bench(rig, lambda *_: None)
        bench.pump(rig.now() + 5)
        b = bench.block("ble", {"arm": "random", "delay_ms": 237, "n": 10})
        self.assertEqual((b["valid"], b["why"]), (True, "heart rate silent"))
        self.assertEqual((m._acked(b), b["hr"][0]), ((0, 10), 0))
        after = bench.block("ble", {"arm": "closed", "delay_ms": None, "n": 10})
        self.assertTrue(after["valid"])
        self.assertGreater(m._acked(after)[0], 6)

    def test_rd_never_sent_is_a_result(self):
        rig = m.SimRig("close", 1)
        rig.flash("ble")
        bench = m.Bench(rig, lambda *_: None)
        bench.pump(rig.now() + 5)
        b = bench.block("ble", {"arm": "random", "delay_ms": 1, "n": 10})
        self.assertEqual((b["valid"], b["rd"][0]), (True, 0))
        self.assertGreater(b["rd"][1], 15)


class Dark(unittest.TestCase):
    """The strap goes silent, or a stick does."""

    def go(self, arm, stick_dead=None):
        rig = m.SimRig("none", 1)
        rig.flash("ble")
        bench = m.Bench(rig, lambda *_: None)
        bench.pump(rig.now() + 5)
        asks = []
        send, alive = rig.send, rig.alive

        def dark_from_the_third_request(stick, body, acked):
            send(stick, body, acked)
            if body[0] == 70:
                asks.append(1)
            if len(asks) == 3:
                rig._silent = lambda _s: True
        rig.send = dark_from_the_third_request
        rig.alive = lambda s: None if s == stick_dead and len(asks) >= 3 else alive(s)
        return bench, bench.block("ble", {"arm": arm, "delay_ms": None if arm == "closed" else 100,
                                          "n": 10})

    def test_one_rule_for_every_arm(self):
        for arm in m.ARMS:
            bench, b = self.go(arm)
            self.assertEqual((b["valid"], b["why"]), (True, "strap silent"), arm)
            self.assertLessEqual(m._acked(b)[0], 3)
            self.assertEqual(len(b["requests"]), 10)
            again = bench.block("ble", {"arm": arm, "delay_ms": 100, "n": 10})
            self.assertEqual((again["valid"], again["why"]), (False, m.SILENT_BEFORE), arm)

    def test_a_dead_stick_is_not_the_strap(self):
        for arm in ("closed", "random"):
            for stick in ("hr", "rd"):
                with self.assertRaisesRegex(RuntimeError, f"the {stick} stick does not answer"):
                    self.go(arm, stick)


class Visits(unittest.TestCase):
    """What a visit starts with, and what the strap has to say."""

    def visit(self, rig, image="ble", n=1):
        out = []
        m.Bench(rig, lambda *_: None).run(
            [{"image": image, "blocks": [{"arm": "closed", "delay_ms": None, "n": 10}] * n}], out.append)
        return out

    def test_frames_from_before_the_flash_do_not_count(self):
        rig = m.SimRig("none", 1)
        flash = rig.flash

        def stale(image):
            flash(image)
            rig.out += [(rig.t - 20 + i, "hr", "page", bytes([4, 0]) + bytes(6)) for i in range(20)]
            rig.out += [(rig.t - 1, "rd", "page", bytes(8))]
            rig.hr_next = rig.t + 40.0          # the strap takes its time
        rig.flash = stale
        bench = m.Bench(rig, lambda *_: None)
        rig.flash("ble")
        up = rig.hr_next
        bench.fresh("ble")
        self.assertGreater(rig.now(), up + 2.0)
        self.assertGreaterEqual(min(bench.hr), up)
        self.assertEqual(bench.rd, [])

    def test_a_message_owed_from_before_the_flash_is_waited_for(self):
        rig = m.SimRig("none", 1)
        bench = m.Bench(rig, lambda *_: None)
        rig.out.append((rig.t, "hr", "ev", m.EV_FAILED))
        bench.owed["hr"] = True
        bench.fresh("ant")
        self.assertFalse(bench.owed["hr"])
        self.assertFalse(bench.refused)

    def test_the_wrong_bluetooth_state_stops_the_run(self):
        for image, word in (("ble", "none"), ("ble", "failed"), ("ant", "advertising")):
            rig = m.SimRig("none", 1)
            rig.status = lambda w=word: {"bluetooth": w, "starts": 1, "up_ms": 9000}
            with self.assertRaisesRegex(RuntimeError, "Bluetooth should be"):
                self.visit(rig, image)

    @staticmethod
    def says(rig, *answers):
        """rig's status: words, starts, and the ms its uptime is behind the clock."""
        it = iter(answers)

        def status():
            a = next(it)
            return a and {"bluetooth": a[0], "starts": a[1], "up_ms": int(1000 * rig.now()) - a[2]}
        rig.status = status

    def test_bluetooth_lost_in_a_visit_voids_the_block(self):
        rig = m.SimRig("none", 1)
        self.says(rig, ("advertising", 1, 0), ("idle", 1, 0), ("advertising", 1, 0))
        got = self.visit(rig)
        self.assertEqual([(b["valid"], b["why"]) for b in got], [(False, "Bluetooth idle"), (True, "")])

    def test_a_stop_inside_a_block_is_seen(self):
        rig = m.SimRig("none", 1)
        self.says(rig, ("advertising", 1, 0), ("advertising", 2, 0), ("advertising", 2, 0))
        got = self.visit(rig)
        self.assertEqual([(b["valid"], b["why"]) for b in got],
                         [(False, "Bluetooth stopped and started again"), (True, "")])

    def test_a_restart_early_in_a_long_block_is_seen(self):
        """Up for 9 s at the start, 5 s are lost, and it is up for longer than 9 s after."""
        rig = m.SimRig("none", 1)
        rig.t = 0.0
        self.says(rig, ("advertising", 1, 0), ("advertising", 1, 5000), ("advertising", 1, 5000))
        got = self.visit(rig)
        self.assertEqual([(b["restarted"], b["why"]) for b in got],
                         [(True, m.RESTARTED), (False, "")])

    def test_a_restart_while_the_strap_settles_is_seen(self):
        """After the flash and before the first block: it counts against that block."""
        class Rig(m.SimRig):
            fell = False

            def poll(self, until):
                if not self.fell and self.t - self.booted > 2.0:
                    self.fell, self.booted = True, self.t
                return super().poll(until)
        rig = Rig("none", 1)
        got = self.visit(rig)
        self.assertTrue(rig.fell)
        self.assertEqual([(b["restarted"], b["why"]) for b in got],
                         [(True, m.RESTARTED), (False, "")])

    def test_a_dead_console_stops_the_run(self):
        rig = m.SimRig("none", 1)
        self.says(rig, ("advertising", 1, 0), None)
        out = []
        with self.assertRaisesRegex(RuntimeError, "console stopped answering"):
            m.Bench(rig, lambda *_: None).run([{"image": "ble", "blocks": [
                {"arm": "closed", "delay_ms": None, "n": 10}]}], out.append)
        self.assertIsNone(out[0]["bluetooth"])


class RealRig(unittest.TestCase):
    """m.Rig with the scripts, the strap's port and the sticks played by the test."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.flashes, self.says, self.opened, self.said = [], ["O.K."], [], []
        self.answers = [{"device": 777, "bluetooth": "advertising", "starts": 1, "up_ms": 900}]
        self.ports = ["COM14"]          # what port_of() finds, the last one for ever
        self.touched = []
        self.dead = set()               # ports whose console says nothing
        test = self

        class Reader:
            def __init__(self):
                self.frames = [(w.MESG_BROADCAST_DATA_ID, bytes([0, 4, 2]) + bytes(6)),
                               (w.MESG_CAPABILITIES_ID, bytes(8)),
                               (w.MESG_RESPONSE_EVENT_ID, bytes([0, 1, 5])),
                               (w.MESG_RESPONSE_EVENT_ID, bytes([0, w.MESG_ACKNOWLEDGED_DATA_ID, 31]))]

            def next_frame(self, _deadline):
                if not self.frames:
                    raise OSError("unplugged")
                return self.frames.pop(0)

        class Radio:
            def __init__(self, serial, _verbose, port=None):
                self.name, self.reader = port or serial, Reader()
                self.ep_out, self.dev = 1, self

            def write(self, _ep, data):
                test.opened.append((self.name, "wrote", bytes(data)))

            def open_slave(self, *a):
                test.opened.append((self.name, a))

            def cmd(self, mid, payload, _name):
                test.opened.append((self.name, mid, bytes(payload)))

        class Console:
            def __init__(self, port, _path):
                self.port = port

            def say(self, line):
                test.said.append((self.port, line.strip()))

            def close(self):
                pass

            def status(self, _tries=3):
                if self.port in test.dead:
                    return None
                return test.answers.pop(0) if len(test.answers) > 1 else test.answers[0]

        def script(cmd, **_):
            self.flashes.append(cmd)
            return mock.Mock(returncode=0, stdout=self.says[min(len(self.flashes), len(self.says)) - 1],
                             stderr="")

        def port_of(_serial):
            return self.ports.pop(0) if len(self.ports) > 1 else self.ports[0]
        for p in (mock.patch.object(m.subprocess, "run", script),
                  mock.patch.object(m, "Console", Console), mock.patch.object(m, "port_of", port_of),
                  mock.patch.object(m, "touch_1200", self.touched.append),
                  mock.patch.object(m.time, "sleep", lambda _s: None),
                  mock.patch.object(rd_display, "Radio", Radio)):
            p.start()
            self.addCleanup(p.stop)

    def rig(self, *how):
        return m.Rig(m.parse(["--ant-image", "a.img", "--ble-image", "b.img", *how,
                              "--out", str(Path(self.dir.name) / "run.json")]))

    def jlink(self):
        return self.rig("--strap-jlink", "1057737173", "--log-port", "COM11")

    def test_jlink_then_both_sticks(self):
        rig = self.jlink()
        rig.flash("ble")
        self.assertEqual(self.flashes[0][-3:], [str(Path("b.img").resolve()), "-Serial", "1057737173"])
        self.assertIn("flash_sim_jlink.ps1", self.flashes[0][-5])
        self.assertEqual((rig.console.port, rig.device), ("COM11", 777))
        self.assertIn(("006", (0, 777, 0x78, 5, 57, 8070)), self.opened)
        self.assertIn(("COM5", (0, 777, 0x1E, 5, 39, 8070)), self.opened)
        self.assertIn(("006", w.MESG_CHANNEL_RADIO_TX_POWER_ID, bytes([0, 3])), self.opened)
        rig.alive("rd")
        self.assertEqual(self.opened[-1], ("COM5", "wrote", w.frame(
            w.MESG_REQUEST_ID, bytes([0, w.MESG_CAPABILITIES_ID]))))
        seen = []
        with self.assertRaisesRegex(RuntimeError, "stick is gone: unplugged"):
            while len(seen) < 20:
                seen.append(rig.poll(rig.now() + 2)[1:])
        for what in (("hr", "page", bytes([4, 2]) + bytes(6)), ("hr", "alive", b""),
                     ("hr", "ev", m.EV_ACKED), ("hr", "ev", m.EV_REFUSED)):
            self.assertIn(what, seen)

    def test_a_flash_that_did_not_take_is_tried_once_more(self):
        self.says = ["", "O.K."]
        self.jlink().flash("ant")
        self.assertEqual(len(self.flashes), 2)
        self.flashes.clear()
        self.says = [""]
        with self.assertRaisesRegex(RuntimeError, "failed twice"):
            self.jlink().flash("ant")

    def test_uf2_by_the_command(self):
        self.ports = ["COM14", None, "COM15"]
        rig = self.rig("--strap-uf2", "ABC")
        rig.flash("ble")
        self.assertEqual(self.said, [("COM14", "hrm uf2")])
        self.assertEqual(self.touched, [])
        self.assertIn("flash_uf2.ps1", self.flashes[0][5])
        self.assertIn(str(Path("b.img").resolve()), self.flashes[0])
        self.assertEqual(rig.console.port, "COM15")

    def test_a_uf2_strap_that_restarted_is_asked_again(self):
        self.ports = ["COM14", None, "COM15", "COM16"]
        rig = self.rig("--strap-uf2", "ABC")
        rig.flash("ble")
        self.dead = {"COM15"}
        self.assertEqual(rig.status()["device"], 777)
        self.assertEqual(rig.console.port, "COM16")
        self.dead = {"COM16"}
        self.ports = [None]
        clock = [0.0]
        with mock.patch.object(m.time, "monotonic", lambda: clock.__setitem__(0, clock[0] + 0.5) or clock[0]):
            with self.assertRaisesRegex(RuntimeError, "unplugged, or it crashed"):
                rig.status()

    def test_uf2_by_the_touch_when_the_shell_is_dead(self):
        clock = [0.0]
        with mock.patch.object(m.time, "monotonic", lambda: clock.__setitem__(0, clock[0] + 0.5) or clock[0]):
            rig = self.rig("--strap-uf2", "ABC")
            with mock.patch.object(m, "port_of", lambda _s: "COM14" if not self.touched or self.flashes
                                   else None):
                rig.flash("ble")
        self.assertEqual(self.touched, ["COM14"])
        self.assertEqual(len(self.flashes), 1)

    def test_a_strap_that_will_not_reboot_is_not_flashed(self):
        clock = [0.0]
        with mock.patch.object(m.time, "monotonic", lambda: clock.__setitem__(0, clock[0] + 0.5) or clock[0]):
            with self.assertRaisesRegex(RuntimeError, "would not go into its bootloader"):
                self.rig("--strap-uf2", "ABC").flash("ble")
        self.assertEqual(self.flashes, [])

    def test_an_image_that_is_not_on_the_air_stops(self):
        clock = [0.0]
        self.answers = [{"device": 0, "bluetooth": "failed", "starts": 0, "up_ms": 5000}]
        with mock.patch.object(m.time, "monotonic", lambda: clock.__setitem__(0, clock[0] + 0.5) or clock[0]):
            with self.assertRaisesRegex(RuntimeError, "not on the air"):
                self.jlink().flash("ble")

    def test_a_stick_that_is_missing_is_not_a_fail(self):
        with mock.patch.object(rd_display, "Radio", side_effect=SystemExit("No ANT device found")):
            with self.assertRaisesRegex(RuntimeError, "the hr stick: No ANT device"):
                self.jlink().flash("ble")


class ConsoleTest(unittest.TestCase):
    def test_the_answer_is_found_in_the_log(self):
        class Port:
            dtr = False

            def __init__(self, *_a, **_k):
                self.rx = [b"[00:01] <inf> hrm: BLE conn"]

            def read(self, _n):
                m.time.sleep(0.002)
                return self.rx.pop(0) if self.rx else b""

            def write(self, data):
                if b"hrm status" in data:
                    self.rx += [b"uart:~$ hrm status\r\nhrm: device #57", b"95 bluetooth adver",
                                b"tising starts 3 up 4242 ms\r\nuart:~$ "]

            def close(self):
                pass
        with tempfile.TemporaryDirectory() as d, mock.patch.dict(
                "sys.modules", {"serial": mock.Mock(Serial=Port)}):
            c = m.Console("COM1", str(Path(d) / "log"))
            want = {"device": 5795, "bluetooth": "advertising", "starts": 3, "up_ms": 4242}
            self.assertEqual(c.status(), want)
            self.assertEqual(c.status(), want)
            c.close()
            self.assertIsNone(c.status())


class Tool(unittest.TestCase):
    def saved(self, d, name, n, **over):
        """A run as a bench writes it; the blocks are the simulated strap's."""
        run = {"tool": "ant_two_master", "version": m.VERSION, "seed": n, "smoke": False,
               "dry_run": None, "images": {"ant": "a", "ble": "b"}, "device": 777,
               "setup": {"strap_uf2": "ABC"}, "blocks": []}
        m.Bench(m.SimRig("none", n), lambda *_: None).run(m.schedule(n), run["blocks"].append)
        run.update(over)
        p = Path(d) / name
        p.write_text(json.dumps(run), encoding="utf-8")
        return str(p)

    def reported(self, *files):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = m.main(["--report", *files])
        return rc, out.getvalue(), err.getvalue()

    def test_two_runs_of_one_setup_are_a_result(self):
        with tempfile.TemporaryDirectory() as d:
            one, two = self.saved(d, "1", 2), self.saved(d, "2", 3)
            rc, out, _ = self.reported(one, two)
            self.assertEqual(rc, 0, out)
            self.assertIn("RESULT: PASS", out)
            rc, out, _ = self.reported(one)
            self.assertEqual(rc, 1)
            self.assertIn("RESULT: NOT VALID", out)

    def test_what_cannot_be_pooled_is_refused(self):
        with tempfile.TemporaryDirectory() as d:
            one = self.saved(d, "1", 2)
            for over, word in (({"smoke": True}, "smoke"), ({"dry_run": "none"}, "dry run"),
                               ({"images": {"ant": "a", "ble": "c"}}, "same images"),
                               ({"setup": {"strap_uf2": "DEF"}}, "same setup"),
                               ({"device": 778}, "same device"), ({"version": 1}, "same version"),
                               ({"seed": 2}, "same seed"), ({"stopped": "x"}, "stopped early")):
                rc, out, err = self.reported(one, self.saved(d, "2", 3, **over))
                self.assertEqual((rc, out), (2, ""), over)
                self.assertIn(word, err)
            for over in ({"smoke": True}, {"dry_run": "none"}):
                self.assertEqual(self.reported(self.saved(d, "2", 3, **over))[0], 2)
            self.assertEqual(self.reported(one, self.saved(d, "2", 3), self.saved(d, "3", 4))[0], 2)

    def test_the_dry_run_shows_a_whole_result(self):
        with tempfile.TemporaryDirectory() as d:
            out = str(Path(d) / "run.json")
            for fault, rc, word in (("none", 0, "PASS"), ("starved", 1, "FAIL")):
                with contextlib.redirect_stdout(io.StringIO()) as said:
                    self.assertEqual(m.main(["--dry-run", "--seed", "4", "--fault", fault,
                                             "--out", out]), rc)
                self.assertIn(f"RESULT: {word}", said.getvalue())
            self.assertEqual(self.reported(out)[0], 2)

    def test_an_io_error_is_not_a_fail(self):
        with tempfile.TemporaryDirectory() as d:
            out = str(Path(d) / "run.json")
            for exc, rc in ((OSError("[Errno 5] pipe"), 3), (RuntimeError("no stick"), 2)):
                with mock.patch.object(m.SimRig, "send", side_effect=exc), \
                        contextlib.redirect_stdout(io.StringIO()), \
                        contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(m.main(["--dry-run", "--seed", "4", "--out", out]), rc)
                self.assertIn(str(exc), json.loads(Path(out).read_text())["stopped"])

    def test_pyusb_and_pyserial_errors_are_io_errors(self):
        import serial
        import usb.core
        self.assertTrue(issubclass(usb.core.USBError, OSError))
        self.assertTrue(issubclass(serial.SerialException, OSError))

    def test_smoke_is_short_and_never_a_result(self):
        plan = m.smoke()
        self.assertEqual([v["image"] for v in plan], ["ant", "ble"])
        self.assertEqual([b["arm"] for v in plan for b in v["blocks"]], list(m.ARMS) * 2)
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(m.main(["--dry-run", "--smoke", "--fault", "none", "--seed", "1"]), 1)
        self.assertIn("RESULT: NOT VALID", out.getvalue())

    def test_exit_code_0_is_not_enough_for_a_flash(self):
        self.assertTrue(m.flash_took("Downloading file [x.hex]...\nO.K.\nReset delay"))
        self.assertFalse(m.flash_took("Cannot connect to the probe/programmer.\n"))
        self.assertFalse(m.flash_took(""))


if __name__ == "__main__":
    unittest.main()
