#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Tests for tools/rd_display.py's session machines. No hardware.

The HR-RD and pod display machines mirror
radiant/src/profiles/radiant_profile_rd_session.c; these cases follow
radiant/tests/src/test_profile_rd_session.c's, including a handshake
against a Python model of the strap's side.
"""

from __future__ import annotations

import unittest

import ant_pages as ap
import rd_display as rdd

LEADER = 0x00ABCDEF


class Strap:
    """The HR-RD strap's side of Fig 4-5, enough to drive the display."""

    def __init__(self):
        self.open = False
        self.leader = 0
        self.freq = 0

    def on_open_cmd(self, body: bytes) -> bool:
        page = bytes([body[0] & 0x7F]) + body[1:]
        d = ap.decode_rd_open_channel(page)
        if (self.open or page[0] != ap.PAGE_RD_OPEN_CHANNEL or d["leader_id_24"] == 0
                or d["device_type"] != ap.RD_DEVICE_TYPE or d["rf_freq"] not in ap.RD_RF_FREQS
                or d["period"] != ap.RD_PERIOD_HR_RD):
            return False
        self.open, self.leader, self.freq = True, d["leader_id_24"], d["rf_freq"]
        return True

    def byte1(self) -> int:
        if not self.open:
            return 0
        return {v: k for k, v in ap.RD_RF_ENUM.items() if v}[self.freq]

    def reply_4a(self) -> bytes:
        return ap.encode_rd_open_channel_reply(self.leader if self.open else None, self.freq)


class HrrdTests(unittest.TestCase):
    def test_full_handshake_against_strap(self):
        d = rdd.HrrdDisplay(False, LEADER, 75)
        s = Strap()
        act = d.on_page4(s.byte1(), 0)
        self.assertEqual(act.kind, "SEND_OPEN_CMD")
        self.assertTrue(s.on_open_cmd(act.body))
        d.on_open_cmd_result(True, 10)
        self.assertEqual(d.state, d.WAIT_ENUM)
        act = d.on_page4(s.byte1(), 250)
        self.assertEqual((act.kind, act.rf_freq), ("OPEN_RD_SLAVE", 75))
        act = d.tick(250)
        self.assertEqual(act.kind, "REQUEST_4A")
        self.assertEqual(ap.decode_common_70(act.body)["requested_page"], 0x4A)
        # The strap's reply carries the heart-rate toggle in byte 0.
        reply = bytearray(s.reply_4a())
        reply[0] |= 0x80
        d.on_open_cmd_reply(bytes(reply))
        self.assertEqual(d.state, d.LEADER)
        d.speed_256 = 3 * 256
        # 1 Hz from the last request (250 ms): 1250, 2250, 3250, 4250.
        pings = [d.tick(t).kind for t in range(300, 5300, 100)]
        self.assertEqual(pings.count("PING"), 4)

    def test_tries_come_in_rounds(self):
        d = rdd.HrrdDisplay(False, LEADER, 39)
        sends, last = 0, 0
        for i in range(10):
            act = d.on_page4(0, i * 250)
            if act.kind == "SEND_OPEN_CMD":
                sends += 1
                last = i * 250
                d.on_open_cmd_result(False, last)
        self.assertEqual(sends, ap.RD_OPEN_CMD_TRIES)
        self.assertEqual(d.on_page4(0, last + ap.RD_OPEN_ROUND_MS - 1).kind, "NONE")
        self.assertEqual(d.on_page4(0, last + ap.RD_OPEN_ROUND_MS).kind, "SEND_OPEN_CMD")

    def test_lost_outcome_times_out(self):
        d = rdd.HrrdDisplay(False, LEADER, 39)
        self.assertEqual(d.on_page4(0, 1000).kind, "SEND_OPEN_CMD")
        d.tick(1000 + ap.RD_OPEN_WAIT_MS - 1)
        self.assertEqual(d.state, d.SENDING)
        d.tick(1000 + ap.RD_OPEN_WAIT_MS)
        self.assertEqual(d.state, d.WAIT)

    def test_another_leader_means_follow(self):
        d = rdd.HrrdDisplay(False, LEADER, 39)
        d.on_page4(2, 0)  # already open on 39: a watch leads
        self.assertEqual(d.state, d.VERIFY)
        d.on_open_cmd_reply(ap.encode_rd_open_channel(0x123456, 39))
        self.assertEqual(d.state, d.FOLLOW)
        self.assertEqual(d.tick(5000).kind, "NONE")

    def test_three_unanswered_requests_mean_follow(self):
        d = rdd.HrrdDisplay(False, LEADER, 39)
        d.on_page4(2, 0)
        kinds = [d.tick(t).kind for t in range(0, 6000, 100)]
        self.assertEqual(kinds.count("REQUEST_4A"), ap.RD_REQUEST_4A_TRIES)
        self.assertEqual(d.state, d.FOLLOW)

    def test_passive_never_transmits(self):
        d = rdd.HrrdDisplay(True)
        for t, b1 in enumerate([0, 0, 1, 1, 3, 0, 0xFF, 2]):
            act = d.on_page4(b1, t * 1000)
            self.assertIn(act.kind, ("NONE", "OPEN_RD_SLAVE", "CLOSE_RD_SLAVE"))
            for u in range(10):
                self.assertEqual(d.tick(t * 1000 + u * 100).kind, "NONE")

    def test_frequency_change_reopens(self):
        d = rdd.HrrdDisplay(True)
        self.assertEqual(d.on_page4(1, 0).rf_freq, 3)
        self.assertEqual(d.on_page4(3, 250).kind, "CLOSE_RD_SLAVE")
        act = d.on_page4(3, 500)
        self.assertEqual((act.kind, act.rf_freq), ("OPEN_RD_SLAVE", 75))

    def test_not_rd(self):
        for byte1 in (0xFF, 0xFE, 5, 0x80):
            d = rdd.HrrdDisplay(False, LEADER, 39)
            self.assertEqual(d.on_page4(byte1, 0).kind, "NONE")
            self.assertEqual(d.state, d.NOT_RD)
            for t in range(0, 40000, 500):
                self.assertEqual(d.on_page4(byte1, t).kind, "NONE")
                self.assertEqual(d.tick(t).kind, "NONE")

    def test_bad_cfg(self):
        with self.assertRaises(ValueError):
            rdd.HrrdDisplay(False, 0, 39)
        with self.assertRaises(ValueError):
            rdd.HrrdDisplay(False, LEADER, 57)
        rdd.HrrdDisplay(True, 0, 57)  # passive ignores both


class PodTests(unittest.TestCase):
    @staticmethod
    def a(bidir: bool) -> bytes:
        body = bytearray(8)
        body[0] = ap.PAGE_RD_A
        body[2] = 0x40 if bidir else 0
        return bytes(body)

    @staticmethod
    def b(leader: int) -> bytes:
        body = bytearray(8)
        body[0] = ap.PAGE_RD_B
        body[6], body[7] = leader & 0xFF, leader >> 8
        return bytes(body)

    def test_claims_then_answers_every_other(self):
        p = rdd.PodDisplay(True, 0x1234)
        leader = 0
        requests = speeds = 0
        for i in range(40):
            body = self.a(True) if i % 2 == 0 else self.b(leader)
            act = p.on_page(body)
            if act.kind == "SEND_LEADER_REQUEST":
                requests += 1
                self.assertEqual(ap.decode_rd_leader_request(act.body)["leader_id"], 0x1234)
                p.on_ack_result(True)
                leader = 0x1234
            elif act.kind == "SEND_SPEED":
                speeds += 1
        self.assertEqual(requests, 1)
        self.assertTrue(p.leader)
        self.assertEqual(speeds, 18)

    def test_respects_bidir_other_leader_and_receive_only(self):
        for p, bidir, leader in ((rdd.PodDisplay(True, 0x1234), False, 0),
                                 (rdd.PodDisplay(True, 0x1234), True, 0x0999),
                                 (rdd.PodDisplay(False), True, 0)):
            for i in range(10):
                body = self.a(bidir) if i % 2 == 0 else self.b(leader)
                self.assertEqual(p.on_page(body).kind, "NONE")
        with self.assertRaises(ValueError):
            rdd.PodDisplay(True, 0)

    def test_budget_and_reset_on_leadership(self):
        p = rdd.PodDisplay(True, 0x1234)
        requests = 0
        for i in range(200):
            act = p.on_page(self.a(True) if i % 2 == 0 else self.b(0))
            if act.kind == "SEND_LEADER_REQUEST":
                requests += 1
                p.on_ack_result(False)
        self.assertEqual(requests, ap.RD_LEADER_REQ_TRIES)
        p.on_page(self.b(0x1234))
        self.assertTrue(p.leader)
        self.assertEqual(p.tries, 0)


class HuntTests(unittest.TestCase):
    """The same cases as test_profile_rd_session.c's test_hunt_*."""

    def test_waits_for_the_device_number(self):
        h = rdd.PassiveHunt()
        self.assertIsNone(h.tick(0, devnum_known=False))
        self.assertEqual(h.tick(0, devnum_known=True), 3)

    def test_steps_then_pauses(self):
        h = rdd.PassiveHunt()
        t = 0
        for f in (3, 39, 61, 75):
            self.assertEqual(h.step(t), f)
            self.assertEqual(h.step(t + rdd.HUNT_DWELL_MS - 1), f)
            t += rdd.HUNT_DWELL_MS
        self.assertEqual(h.step(t), 0)
        self.assertEqual(h.step(t + rdd.HUNT_PAUSE_MS - 1), 0)
        self.assertEqual(h.step(t + rdd.HUNT_PAUSE_MS), 3)

    def test_stays_while_heard(self):
        h = rdd.PassiveHunt()
        self.assertEqual(h.step(0), 3)
        self.assertEqual(h.step(2500), 39)
        t = 3000
        while t < 60000:
            h.on_rd_heard(t)
            self.assertEqual(h.step(t), 39)
            t += 500
        t -= 500
        self.assertEqual(h.step(t + rdd.HUNT_LOST_MS - 1), 39)
        self.assertEqual(h.step(t + rdd.HUNT_LOST_MS), 61)

    def test_byte1_wins_and_not_rd_closes(self):
        h = rdd.PassiveHunt()
        h.step(0)
        h.on_byte1(4)  # 2461 MHz = RF 61
        self.assertEqual(h.step(100), 61)
        self.assertEqual(h.step(100000), 61)
        h.on_byte1(0)
        self.assertEqual(h.step(200000), 39)
        h.on_byte1(0xFF)
        self.assertEqual(h.step(200100), 0)
        self.assertEqual(h.step(900000), 0)

    def test_constants_match_c(self):
        import re
        import os
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "radiant",
                            "include", "radiant", "radiant_profile_rd_session.h")
        with open(path, encoding="utf-8") as fh:
            text = fh.read()
        for name, value in (("DWELL", rdd.HUNT_DWELL_MS), ("LOST", rdd.HUNT_LOST_MS),
                            ("PAUSE", rdd.HUNT_PAUSE_MS)):
            m = re.search(rf"RADIANT_PROFILE_RD_HUNT_{name}_MS\s+(\d+)u", text)
            self.assertIsNotNone(m, name)
            self.assertEqual(int(m.group(1)), value, name)


class FigureTests(unittest.TestCase):
    def test_figures_from_pages(self):
        a = ap.decode_rd_a(ap.encode_rd_a(cadence_32=88 * 32, vert_osc_quarter_mm=90 * 4,
                                          gct_ms=240, stance_quarter=35 * 4, step_count=12))
        b = ap.decode_rd_b(ap.encode_rd_b(balance_32=50 * 32, vert_ratio_32=9 * 32,
                                          step_length_mm=1000))
        f = rdd.figures(a, b)
        self.assertEqual(f["cadence_strides_min"], 88.0)
        self.assertEqual(f["gct_ms"], 240)
        self.assertEqual(f["vert_osc_mm"], 90.0)
        self.assertEqual(f["stance_pct"], 35.0)
        self.assertEqual(f["balance_left_pct"], 50.0)
        self.assertEqual(f["vert_ratio_pct"], 9.0)
        self.assertEqual(f["step_length_mm"], 1000)
        self.assertEqual(f["step_count"], 12)
        self.assertIn("cad 88.0 str/min", rdd.format_figures(f))

    def test_invalid_fields_are_none(self):
        a = ap.decode_rd_a(bytes([0, 0, 0, 0, 0, 0, 0, 0]))
        f = rdd.figures(a, None)
        self.assertIsNone(f["cadence_strides_min"])
        self.assertIsNone(f["gct_ms"])
        self.assertIn("cad -- str/min", rdd.format_figures(f))


class ArgTests(unittest.TestCase):
    def test_hrrd_needs_a_device(self):
        with self.assertRaises(SystemExit):
            rdd.parse(["--hrrd"])
        self.assertEqual(rdd.parse(["--hrrd", "--device", "42347"]).mode, "hrrd")

    def test_lead_only_for_pod(self):
        with self.assertRaises(SystemExit):
            rdd.parse(["--passive", "--lead"])

    def test_lead_needs_a_device(self):
        with self.assertRaises(SystemExit):
            rdd.parse(["--pod", "--lead"])
        self.assertTrue(rdd.parse(["--pod", "--lead", "--device", "7"]).lead)

    def test_speed_range(self):
        with self.assertRaises(SystemExit):
            rdd.parse(["--passive", "--speed", "15"])
        with self.assertRaises(SystemExit):
            rdd.parse(["--passive", "--speed", "-1"])
        self.assertEqual(rdd.parse(["--passive", "--speed", "14.9"]).speed, 14.9)


if __name__ == "__main__":
    unittest.main()
