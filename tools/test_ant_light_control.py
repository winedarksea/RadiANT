# SPDX-License-Identifier: Apache-2.0
"""tools/ant_light_control.py without a stick: the session against
ap.LightMaster, frame for frame as the stick would deliver them."""

import unittest

import ant_light_control as lc
import ant_pages as ap
from ant_wire import (EVENT_RX_SEARCH_TIMEOUT, EVENT_TRANSFER_TX_COMPLETED,
                      EVENT_TRANSFER_TX_FAILED, MESG_ACKNOWLEDGED_DATA_ID,
                      MESG_BROADCAST_DATA_ID, MESG_EVENT_ID,
                      MESG_RESPONSE_EVENT_ID)


class TestParseSteps(unittest.TestCase):
    def test_steps(self):
        self.assertEqual(lc.parse_steps("connect, mode:6,off,wait:3,disconnect"),
                         [("connect", 0), ("mode", 6), ("off", 0), ("wait", 3),
                          ("disconnect", 0)])
        for bad in ("mode", "mode:0", "mode:64", "off:1", "dance", "wait:x"):
            with self.assertRaises(ValueError, msg=bad):
                lc.parse_steps(bad)


class TestLightSession(unittest.TestCase):
    def setUp(self):
        self.light = ap.LightMaster(2, (1 << 1) | (1 << 6), battery=2,
                                    device_number=25738, trans_type=0x75)
        self.sent = []
        self.s = lc.LightSession(self.sent.append, 0x52, 0)
        self.s.ctl.set_light(25738, 0x75)
        self.t = 0
        self.fail_next = 0

    def tick(self):
        """One channel period: the light broadcasts; what the session sends
        reaches the light and its event comes back."""
        n = len(self.sent)
        self.s.on_frame(MESG_BROADCAST_DATA_ID, bytes([0]) + self.light.next(), self.t)
        if len(self.sent) > n:
            if self.fail_next:
                self.fail_next -= 1
                code = EVENT_TRANSFER_TX_FAILED
            else:
                self.light.rx(self.sent[-1])
                code = EVENT_TRANSFER_TX_COMPLETED
            self.s.on_frame(MESG_RESPONSE_EVENT_ID, bytes([0, MESG_EVENT_ID, code]),
                            self.t + 20)
        self.t += 125

    def step(self, step, limit=40):
        while self.s.ctl.state is None:
            self.tick()
        n = len(self.s.ctl.done)
        self.s.begin(step)
        for _ in range(limit):
            self.tick()
            if len(self.s.ctl.done) > n:
                return self.s.ctl.done[-1][1]
        return None

    def test_session(self):
        for step in lc.parse_steps("connect,mode:6,off,disconnect"):
            self.assertEqual(self.step(step), ap.LGT_CTRL_OK, step)
            if step[0] == "mode":
                self.assertEqual(self.sent[-1][1], 1, "addressed to the main light")
        self.assertEqual(self.light.role, ap.LGT_UNCONNECTED)
        self.assertEqual(self.light.mode, 0)

    def test_failed_transfers_are_retried(self):
        self.fail_next = 2
        self.assertEqual(self.step(("mode", 6)), ap.LGT_CTRL_OK)
        self.assertEqual(self.s.ctl.sends, 3)
        self.assertEqual(self.light.mode, 6)

    def test_refusal_and_search_timeout(self):
        self.tick()
        self.s.begin(("mode", 6))
        self.s.on_frame(MESG_BROADCAST_DATA_ID, bytes([0]) + self.light.next(), 0)
        self.s.on_frame(MESG_RESPONSE_EVENT_ID,
                        bytes([0, MESG_ACKNOWLEDGED_DATA_ID, 0x1F]), 1)
        self.assertFalse(self.s.ctl.send_now, "a refusal waits confirm_ms")
        self.assertIsNone(self.s.ctl.tx)
        self.s.on_frame(MESG_RESPONSE_EVENT_ID,
                        bytes([0, MESG_EVENT_ID, EVENT_RX_SEARCH_TIMEOUT]), 2)
        self.assertTrue(self.s.lost)
        self.assertEqual(self.s.ctl.done, [(ap.LGT_CTRL_SETTINGS, ap.LGT_CTRL_LOST)])

    def test_sends_only_after_a_broadcast(self):
        self.tick()
        self.s.begin(("mode", 6))
        self.s.on_frame(MESG_RESPONSE_EVENT_ID,
                        bytes([0, MESG_EVENT_ID, EVENT_TRANSFER_TX_COMPLETED]), 1)
        self.assertEqual(self.sent, [])


if __name__ == "__main__":
    unittest.main()
