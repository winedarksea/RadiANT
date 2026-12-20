#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""tools/example_aero_automation.py without a broker or a radio: a fake
broker, and for the ride a stand-in for the dongle's act_ctrl driving a
reference aero panel (tools/ec_reference.py) in-process."""

from __future__ import annotations

import contextlib
import io
import json
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ant_component as A  # noqa: E402
import example_aero_automation as E  # noqa: E402

S = dict(bridge="b1", panel="00000000000000a1", speed_uuid="00000000000000b2",
         speed_field="3")


def page1(**kw):
    base = {"mode": A.MODE_MANUAL, "requested": 255, "position": 0,
            "basis": 0, "moving": 0, "fault": 0, "override": 0,
            "at_fallback": 0, "request_present": 0, "lock": A.LOCK_UNLOCKED,
            "last_state": 15, "decision_reason": 255}
    base.update(kw)
    return base


class Recording(E.FakeClient):
    def __init__(self, broker):
        super().__init__(broker)
        self.published = []

    def publish(self, topic_, payload, retain=False):
        self.published.append((topic_, payload))
        super().publish(topic_, payload, retain)


class Rig:
    """An automation on a fake broker with a hand-moved clock; the test
    plays the dongle."""

    def __init__(self, **settings):
        self.broker = E.FakeBroker()
        self.clock = A.FakeClock(0.0)
        self.client = Recording(self.broker)
        s = E.Settings(**dict(S, **settings))
        self.auto = E.AeroAutomation(self.client, s, self.clock,
                                     out=lambda *_: None)
        self.t = {n: E.topic(n, uuid=S["panel"], **S) for n in E.CONTRACT}

    def speed(self, kmh):
        self.broker.publish(self.t["speed"], f"{kmh / 3.6:.3f}")

    def state(self, kind=A.KIND_AERO, **kw):
        self.broker.publish(self.t["state"], json.dumps(
            {"kind": kind, "devnum": 1, "page1": page1(**kw), "age_ms": 0}),
            retain=True)

    def result(self, text):
        self.broker.publish(self.t["result"], text)

    def at(self, seconds, kmh=None):
        self.clock.now = seconds * 1000.0
        if kmh is not None:
            self.speed(kmh)
        return self.auto.tick()


class Contract(unittest.TestCase):
    def test_topics(self):
        t = {n: E.topic(n, uuid="u", bridge="b", speed_uuid="s",
                        speed_field="3") for n in E.CONTRACT}
        self.assertEqual(t["speed"], "radiant/b/s/3")
        self.assertEqual(t["speed_status"], "radiant/b/s/status")
        self.assertEqual(t["state"], "radiant/b/u/act/state")
        self.assertEqual(t["set"], "radiant/b/u/act/set")
        self.assertEqual(t["result"], "radiant/b/u/act/result")
        for name in t.values():
            self.assertTrue(name.startswith("radiant/b/"))

    def test_command_and_result_text(self):
        text = E.format_command("move_to", [0], 0x21, 7)
        self.assertEqual(text, "move_to 0 reason=33 id=7")
        self.assertEqual(E.parse_command(text), ("move_to", [0], 33, 7))
        self.assertEqual(E.parse_command("stop"), ("stop", [], None, None))
        for bad in ("", "12 3", "move_to x", "move_to 1 reason=300"):
            with self.assertRaises(ValueError):
                E.parse_command(bad)
        r = E.format_result("move_to", "completed", 0, 7)
        self.assertEqual(E.parse_result(r), ("move_to", "completed", 0, 7))
        self.assertEqual(E.parse_result("move_to unknown 0 id=7"),
                         ("move_to", "unknown", 0, 7))
        # unknown: sent, no answer; lost: never sent. Both end the wait.
        self.assertIn("unknown", E.TERMINAL_RESULTS)
        self.assertIn("lost", E.TERMINAL_RESULTS)
        self.assertNotIn("unknown", E.TRANSPORT_RESULTS)
        self.assertEqual(E.REASON_SPEED, 0x21)
        self.assertEqual(E.state_name(A.PARTIAL), "partial")
        self.assertEqual(set(E.RESULT_STATES[3:]) | {"accepted", "pending",
                                                     "executing"},
                         {E.state_name(s) for s in range(11)})

    def test_topic_filters(self):
        self.assertTrue(E.topic_matches("radiant/+/x/act/set",
                                        "radiant/b/x/act/set"))
        self.assertTrue(E.topic_matches("radiant/#", "radiant/b/x"))
        self.assertFalse(E.topic_matches("radiant/+/x", "radiant/b/x/y"))
        self.assertFalse(E.topic_matches("radiant/b/x/y", "radiant/b/x"))


class Decisions(unittest.TestCase):
    def test_hysteresis_and_reason(self):
        r = Rig()
        r.state(position=100)
        r.at(0, 20)                               # deployed already
        self.assertEqual(r.auto.sent, [])
        sent = r.at(1, 36)                        # above high: stow
        self.assertEqual(sent, "move_to 0 reason=33 id=1")
        r.result("move_to completed 0 id=1")
        r.state(position=0)
        for i, kmh in enumerate((34, 29, 33, 30, 34.9, 28.5)):
            self.assertIsNone(r.at(10 + i * 10, kmh))   # in between: nothing
        self.assertEqual(r.at(100, 27.9), "move_to 100 reason=33 id=2")

    def test_dwell(self):
        r = Rig(dwell_s=5)
        r.state(position=100)
        r.at(0, 40)
        r.result("move_to completed 0 id=1")
        r.state(position=0)
        self.assertIsNone(r.at(2, 20))           # within the dwell
        self.assertIsNotNone(r.at(5.5, 20))

    def test_one_at_a_time_and_result_wait(self):
        r = Rig(dwell_s=0, result_wait_s=4)
        r.state(position=100)
        r.at(0, 40)
        self.assertIsNone(r.at(1, 40))            # waiting for the result
        r.result("move_to executing 0 id=1")      # not terminal
        self.assertIsNone(r.at(2, 40))
        self.assertIsNotNone(r.at(5, 40))         # the result never came

    def test_unknown_result_absolute_may_resend(self):
        # The dongle sent it and heard nothing: it may have run. move_to is
        # absolute, so once the dwell is past it may go again.
        r = Rig(dwell_s=1)
        r.state(position=100)
        r.at(0, 40)
        r.result("move_to unknown 0 id=1")
        self.assertIsNone(r.auto.pending)
        self.assertFalse(r.auto.await_state)
        self.assertEqual(r.at(1.5, 40), "move_to 0 reason=33 id=2")

    def test_unknown_relative_waits_for_state(self):
        self.assertTrue(E.may_resend("move_to", "unknown"))
        self.assertTrue(E.may_resend("nudge", "lost"), "never sent")
        self.assertTrue(E.may_resend("nudge", "failed"))
        self.assertFalse(E.may_resend("nudge", "unknown"))
        r = Rig(dwell_s=0)
        r.state(position=100)
        r.auto.pending = (5, "nudge 1 id=5", 0.0)
        r.result("nudge unknown 0 id=5")
        self.assertIsNone(r.auto.pending)
        self.assertEqual(r.auto.hold_reason(), "speed stale")
        r.speed(40)
        self.assertEqual(r.auto.hold_reason(), "last result unknown")
        self.assertIsNone(r.at(1, 40))
        r.state(position=100)                     # read again: decide anew
        self.assertFalse(r.auto.await_state)
        self.assertIsNotNone(r.at(2, 40))

    def test_a_foreign_result_does_not_clear(self):
        r = Rig(dwell_s=0)
        r.state(position=100)
        r.at(0, 40)
        r.result("move_to completed 0 id=99")
        self.assertIsNone(r.at(1, 40))

    def test_holds(self):
        cases = {
            "locked": dict(lock=3),
            "rider override": dict(override=1),
            "fault": dict(fault=1),
            "not in manual mode": dict(mode=A.MODE_AUTOMATIC),
        }
        for why, state in cases.items():
            with self.subTest(why):
                r = Rig()
                r.state(position=100, **state)
                self.assertIsNone(r.at(0, 40))
                self.assertEqual(r.auto.hold_reason(), why)

    def test_no_state_or_offline(self):
        r = Rig()
        self.assertIsNone(r.at(0, 40))
        self.assertEqual(r.auto.hold_reason(), "panel state unknown")
        r.state(kind=A.KIND_TIRE, position=100)        # not an aero element
        self.assertIsNone(r.at(1, 40))
        r.state(position=100)
        self.broker = r.broker
        r.broker.publish(r.t["component_status"], "offline", retain=True)
        self.assertIsNone(r.at(2, 40))
        r.broker.publish(r.t["component_status"], "online", retain=True)
        self.assertIsNotNone(r.at(3, 40))

    def test_stale_speed(self):
        r = Rig(stale_s=3)
        r.state(position=100)
        r.at(0, 40)
        r.result("move_to completed 0 id=1")
        r.state(position=0)
        r.speed(20)
        self.assertIsNone(r.at(10))                    # 10 s old
        self.assertEqual(r.auto.hold_reason(), "speed stale")
        r.broker.publish(r.t["speed_status"], "offline")
        self.assertIsNone(r.at(20, 20))
        r.broker.publish(r.t["speed_status"], "online")
        self.assertIsNotNone(r.at(21, 20))

    def test_bad_payloads_are_ignored(self):
        r = Rig()
        r.broker.publish(r.t["speed"], b"\xff\xfe")
        r.broker.publish(r.t["speed"], "fast")
        r.broker.publish(r.t["state"], "{not json")
        r.result("garbage")
        self.assertIsNone(r.auto.speed_kmh)
        self.assertIsNone(r.auto.state)

    def test_inverted_and_semantic(self):
        r = Rig(above="deploy", semantic=True)
        r.state(position=0)
        self.assertEqual(r.at(0, 40), "set_position 1 reason=33 id=1")
        r.result("set_position completed 0 id=1")
        r.state(position=100)
        self.assertIsNone(r.at(10, 40))

    def test_settings_checked(self):
        for bad in (dict(low_kmh=40), dict(above="up"), dict(stow_pct=101)):
            with self.assertRaises(ValueError):
                E.Settings(**dict(S, **bad)).check()

    # Review findings D1-D7 (2026-12-19): fail closed on what it cannot read

    def test_malformed_state_fails_closed(self):
        """D1, D3: page1 not an object, a field not a number, a field the
        rules read missing: the state is unknown, nothing is sent."""
        bad_docs = [
            {"kind": A.KIND_AERO, "devnum": 1, "page1": [1, 2], "age_ms": 0},
            {"kind": A.KIND_AERO, "devnum": 1, "page1": "x", "age_ms": 0},
            {"kind": A.KIND_AERO, "devnum": 1,
             "page1": page1(position=100, lock="0"), "age_ms": 0},
            {"kind": A.KIND_AERO, "devnum": 1,
             "page1": page1(position=100, fault=None), "age_ms": 0},
            {"kind": A.KIND_AERO, "devnum": 1,
             "page1": page1(position=100, override=True), "age_ms": 0},
            [1, 2, 3],
        ]
        for missing in ("lock", "override", "fault", "mode"):
            p = page1(position=100)
            del p[missing]
            bad_docs.append({"kind": A.KIND_AERO, "devnum": 1, "page1": p,
                             "age_ms": 0})
        for doc in bad_docs:
            with self.subTest(doc=doc):
                r = Rig()
                r.state(position=100)               # a good one first
                r.broker.publish(r.t["state"], json.dumps(doc), retain=True)
                self.assertIsNone(r.at(0, 40))
                self.assertEqual(r.auto.hold_reason(), "panel state unknown")

    def test_old_page1_is_stale(self):
        """D2: a page 1 already older than --stale when act/state was sent
        is not acted on; age_ms is required."""
        r = Rig(stale_s=3)
        r.broker.publish(r.t["state"], json.dumps(
            {"kind": A.KIND_AERO, "devnum": 1, "page1": page1(position=100),
             "age_ms": 4000}), retain=True)
        self.assertIsNone(r.at(0, 40))
        self.assertEqual(r.auto.hold_reason(), "panel state stale")
        r.broker.publish(r.t["state"], json.dumps(
            {"kind": A.KIND_AERO, "devnum": 1, "page1": page1(position=100)}),
            retain=True)
        self.assertEqual(r.auto.hold_reason(), "panel state unknown")
        r.state(position=100)
        self.assertIsNotNone(r.at(1, 40))

    def test_nan_and_inf_speeds_are_no_speed(self):
        """D4."""
        for text in ("nan", "inf", "-inf", "-3"):
            with self.subTest(text):
                r = Rig(stale_s=3)
                r.state(position=100)
                r.broker.publish(r.t["speed"], text)
                self.assertIsNone(r.auto.speed_kmh)
                self.assertIsNone(r.at(0))
        r = Rig(stale_s=3)
        r.state(position=0)
        r.at(0, 20)
        r.broker.publish(r.t["speed"], "inf")
        self.assertAlmostEqual(r.auto.speed_kmh, 20, places=1)  # kept

    def test_topic_levels_checked(self):
        """D6: a wildcard or a separator in a topic level is refused."""
        for name in ("bridge", "panel", "speed_uuid", "speed_field"):
            for bad in ("+", "#", "a/b", "", "a+"):
                with self.subTest(name=name, bad=bad), \
                        self.assertRaises(ValueError):
                    E.Settings(**dict(S, **{name: bad})).check()

    def test_password_never_on_the_command_line(self):
        """D7: --password is gone; the password comes from a file or the
        environment."""
        with contextlib.redirect_stderr(io.StringIO()), \
                self.assertRaises(SystemExit):
            E.main(["--broker", "h", "--bridge", "b", "--panel", "p",
                    "--speed-uuid", "s", "--password", "x"])

    def test_it_only_publishes_commands(self):
        r = Rig()
        r.state(position=100)
        r.at(0, 40)
        self.assertEqual({t for t, _ in r.client.published}, {r.t["set"]})


class Ride(unittest.TestCase):
    def test_dry_run_ride(self):
        auto, dongle, broker = E.dry_run(out=lambda *_: None)
        texts = [t for _, t in auto.sent]
        self.assertEqual([t.split(" id=")[0] for t in texts],
                         ["move_to 100 reason=33", "move_to 0 reason=33",
                          "move_to 100 reason=33"])
        # Every command reached the panel with its command reason, and each
        # ended completed.
        results = [p.decode() for t, p, _ in broker.log
                   if t.endswith("/act/result")]
        self.assertEqual(sum(1 for x in results if " completed " in x), 3)
        self.assertEqual(dongle.c.last_proc.fields.get("reason"), 0x21)
        page33 = A.decode_page(0, dongle.c._page33(dongle.c.last_proc))
        self.assertEqual(page33["reason_class"], A.CR_AUTOMATION)
        self.assertAlmostEqual(dongle.c.position, 100, delta=1)
        # The automation published nothing but commands.
        mine = [t for t, _p, _r in broker.log if t.endswith("/act/set")]
        self.assertEqual(len(mine), 3)

    def test_short_ride_one_command(self):
        auto, dongle, _ = E.dry_run(seconds=15, out=lambda *_: None)
        self.assertEqual(len(auto.sent), 1)

    def test_stand_in_refuses_garbage(self):
        broker = E.FakeBroker()
        import ec_reference as R
        c = R.build("aero-panel", clock=A.FakeClock(1000.0))
        dongle = E.DongleStandIn(E.FakeClient(broker), "b", "u", c)
        got = []
        broker.subscribe("radiant/b/u/act/result",
                         lambda _t, p: got.append(p.decode()))
        broker.publish("radiant/b/u/act/set", "fly 3 id=9")
        broker.publish("radiant/b/u/act/set", "move_to 150 reason=33 id=4")
        dongle.step()
        self.assertEqual(got[0], "fly refused 0 id=9")
        self.assertEqual(got[-1], f"move_to rejected {A.R_OUT_OF_RANGE} id=4")

    def test_stand_in_unsent_timeout_is_lost(self):
        """Review d55671e7 finding 03: Request Control after a component
        restart answered past the command's deadline. The command never
        went, so the result is "lost" (safe to send again), not
        "unknown"; the component does not move."""
        broker = E.FakeBroker()
        import ec_reference as R
        c = R.build("aero-panel", clock=A.FakeClock(1000.0))
        dongle = E.DongleStandIn(E.FakeClient(broker), "b", "u", c)
        got = []
        broker.subscribe("radiant/b/u/act/result",
                         lambda _t, p: got.append(p.decode()))
        dongle.step()
        start = c.position
        c.power_loss()
        dongle.session.ensure_session()
        real = dongle.session.command
        dongle.session.command = \
            lambda fields, timeout_s=None, **kw: real(fields, 0.1, **kw)
        broker.publish("radiant/b/u/act/set", "move_to 70 id=6")
        dongle.step()
        self.assertEqual(got, ["move_to lost 0 id=6"])
        for _ in range(50):
            dongle.session.pump()
        self.assertAlmostEqual(c.position, start, delta=1)

    def test_main_dry_run(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = E.main(["--dry-run"])
        self.assertEqual(code, 0)
        self.assertIn("3 command(s)", out.getvalue())

    def test_main_needs_a_broker(self):
        with contextlib.redirect_stderr(io.StringIO()), \
                self.assertRaises(SystemExit):
            E.main(["--bridge", "b"])


if __name__ == "__main__":
    unittest.main()
