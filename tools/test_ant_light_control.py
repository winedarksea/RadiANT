# SPDX-License-Identifier: Apache-2.0
"""tools/ant_light_control.py without a stick: the session against
ap.LightMaster, frame for frame as the stick would deliver them."""

import time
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
                         [("connect", 0, None), ("mode", 6, None), ("off", 0, None),
                          ("wait", 3, None), ("disconnect", 0, None)])
        self.assertEqual(lc.parse_steps("mode:6@2,off@0"),
                         [("mode", 6, 2), ("off", 0, 0)])
        self.assertEqual(lc.parse_steps("sync:off,sync:on@2"),
                         [("sync", 0, None), ("sync", 1, 2)])
        self.assertEqual(
            lc.parse_steps("brake:force,brake:cancel@2,auto:on@0,auto:off"),
            [("brake", 1, None), ("brake", 2, 2), ("auto", 2, 0), ("auto", 1, None)],
            "the number is page 34's field")
        self.assertEqual(lc.parse_steps("intensity:30,intensity:0@2"),
                         [("intensity", 30, None), ("intensity", 0, 2)])
        for bad in ("intensity", "intensity:101", "intensity:x", "intensity:30@64",
                    "mode", "mode:0", "mode:64", "off:1", "dance", "wait:x",
                    "mode:6@64", "connect@1", "off@x", "wait:3@2", "sync",
                    "sync:1", "sync:on@64", "brake", "brake:on", "brake:1",
                    "brake:force@64", "auto", "auto:force", "auto:2",
                    "auto:on@x"):
            with self.assertRaises(ValueError, msg=bad):
                lc.parse_steps(bad)


class TestLightSession(unittest.TestCase):
    def setUp(self):
        self.light = ap.LightMaster(2, (1 << 1) | (1 << 6), battery=2,
                                    device_number=25738, trans_type=0x75)
        self.sent = []
        self.s = lc.LightSession(self.sent.append, 0x52, 0)
        self.s.ctl.set_light(25738, 0x75)
        self.net = lc.Lights([self.s])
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
        self.net.begin(step, self.t)
        for _ in range(limit):
            r = self.net.poll()
            if r is not None:
                return r
            self.tick()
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
        self.assertEqual(self.step(("mode", 6, None)), ap.LGT_CTRL_OK)
        self.assertEqual(self.s.ctl.sends, 3)
        self.assertEqual(self.light.mode, 6)

    def test_refusal_and_search_timeout(self):
        self.tick()
        self.net.begin(("mode", 6, None), self.t)
        self.assertIsNone(self.net.poll())
        self.s.on_frame(MESG_BROADCAST_DATA_ID, bytes([0]) + self.light.next(), 0)
        self.s.on_frame(MESG_RESPONSE_EVENT_ID,
                        bytes([0, MESG_ACKNOWLEDGED_DATA_ID, 0x1F]), 1)
        self.assertFalse(self.s.ctl.send_now, "a refusal waits confirm_ms")
        self.assertIsNone(self.s.ctl.tx)
        self.s.on_frame(MESG_RESPONSE_EVENT_ID,
                        bytes([0, MESG_EVENT_ID, EVENT_RX_SEARCH_TIMEOUT]), 2)
        self.assertTrue(self.s.lost)
        self.assertEqual(self.s.ctl.done, [(ap.LGT_CTRL_SETTINGS, ap.LGT_CTRL_LOST)])

    def test_group_sync_step(self):
        self.light = ap.LightMaster(2, (1 << 1) | (1 << 6), battery=2, device_number=25738,
                                    trans_type=0x75, group_sync=True, initial_mode=6)
        self.assertEqual(self.step(("sync", 0, None)), ap.LGT_CTRL_OK)
        self.assertEqual(self.sent[-1][:2], bytes([ap.LGT_PAGE_GROUP_CMD, 0]))
        self.assertEqual(self.light.group_role(), ap.LGT_SYNC_OFF)
        self.assertEqual(self.step(("connect", 0, None)), ap.LGT_CTRL_OK)
        self.assertEqual(self.step(("sync", 1, None)), ap.LGT_CTRL_OK)
        self.assertEqual(self.sent[-1][:2], bytes([ap.LGT_PAGE_GROUP_CMD, 1]),
                         "a main light: its own index")
        self.assertEqual(self.light.group_role(), ap.LGT_SYNC_LEAD)
        r = self.step(("sync", 1, 5))
        self.assertTrue(r.startswith("refused: "), r)

    def test_group_sync_step_fails_on_a_light_without_it(self):
        self.assertEqual(self.step(("sync", 0, None), limit=200), ap.LGT_CTRL_FAILED)
        self.assertEqual(self.s.ctl.sends, ap.LGT_CTRL_TRIES)

    def test_brake_and_auto_steps(self):
        self.light = ap.LightMaster(2, (1 << 1) | (1 << 6), battery=2, device_number=25738,
                                    trans_type=0x75, initial_mode=6, sync_brake=True,
                                    auto_intensity=True, intensity_capable=True)
        self.assertEqual(self.step(("brake", 1, None)), ap.LGT_CTRL_OK)
        b = ap.decode_lgt_settings(self.sent[-1])
        self.assertEqual((b["page"], b["light_index"], b["brake_setting"], b["auto_setting"]),
                         (ap.PAGE_LGT_SETTINGS, 0, 1, 0))
        self.assertEqual(self.sent[-1][6], 0, "mode 0, beam 0: no change")
        self.assertFalse(b["keep_focus"] or b["adjust_intensity"])
        self.assertEqual(self.light.mode, 6, "the mode stays")
        self.assertEqual(self.light.overrides(), 1 << ap.LGT_OVR_BRAKE)
        self.assertEqual(self.s.ctl.state["intensity"], ap.LGT_INTENSITY_BRAKE)
        self.assertEqual(self.step(("brake", 2, None)), ap.LGT_CTRL_OK)
        self.assertEqual(ap.decode_lgt_settings(self.sent[-1])["brake_setting"], 2)
        self.assertEqual(self.light.overrides(), 0)
        self.assertEqual(self.step(("auto", 2, None)), ap.LGT_CTRL_OK)
        b = ap.decode_lgt_settings(self.sent[-1])
        self.assertEqual((b["brake_setting"], b["auto_setting"], self.sent[-1][6]), (0, 2, 0))
        self.assertTrue(self.light.auto_on)
        self.assertEqual(self.s.ctl.state["intensity"], ap.LGT_INTENSITY_AUTO)
        self.assertEqual(self.step(("auto", 1, None)), ap.LGT_CTRL_OK)
        self.assertFalse(self.light.auto_on)
        self.assertEqual(self.light.mode, 6)
        self.assertEqual(self.step(("connect", 0, None)), ap.LGT_CTRL_OK)
        self.assertEqual(self.step(("brake", 1, None)), ap.LGT_CTRL_OK)
        self.assertEqual(self.sent[-1][1], 1, "addressed to the main light")

    def test_intensity_step(self):
        self.light = ap.LightMaster(2, (1 << 1) | (1 << 6), battery=2, device_number=25738,
                                    trans_type=0x75, initial_mode=6, intensity_capable=True)
        self.assertEqual(self.step(("intensity", 30, None)), ap.LGT_CTRL_OK)
        b = ap.decode_lgt_settings(self.sent[-1])
        self.assertEqual((b["adjust_intensity"], b["adjustment"], b["brake_setting"],
                          b["auto_setting"], self.sent[-1][6]), (True, 30, 0, 0, 0))
        self.assertEqual(self.light.mode, 6, "the mode stays")
        self.assertEqual(self.light.intensity, 30)
        self.assertEqual(self.s.ctl.state["intensity"], 30)

    def test_sends_only_after_a_broadcast(self):
        self.tick()
        self.net.begin(("mode", 6, None), self.t)
        self.assertIsNone(self.net.poll())
        self.s.on_frame(MESG_RESPONSE_EVENT_ID,
                        bytes([0, MESG_EVENT_ID, EVENT_TRANSFER_TX_COMPLETED]), 1)
        self.assertEqual(self.sent, [])


class TestNetwork(unittest.TestCase):
    """Two lights on channels 0 and 1, the Edge's pair: forming, settings
    through the main light, and the 5.2.2 refusal."""

    def setUp(self):
        self.lm = [ap.LightMaster(2, (1 << 1) | (1 << 6) | (1 << 7), battery=2,
                                  device_number=d, trans_type=t)
                   for d, t in ((25738, 0x75), (59429, 0xF5))]
        self.sent = [[], []]
        self.sessions = []
        for ch, lm in enumerate(self.lm):
            s = lc.LightSession(self.sent[ch].append, 4, 0)
            s.ctl.set_light(lm.device_number, lm.trans_type)
            self.sessions.append(s)
        self.net = lc.Lights(self.sessions)
        self.t = 0

    def tick(self):
        main, sec = self.lm
        for ch, lm in enumerate(self.lm):
            n = len(self.sent[ch])
            self.net.on_frame(MESG_BROADCAST_DATA_ID, bytes([ch]) + lm.next(), self.t)
            if len(self.sent[ch]) > n:
                lm.rx(self.sent[ch][-1])
                self.net.on_frame(MESG_RESPONSE_EVENT_ID, bytes(
                    [ch, MESG_EVENT_ID, EVENT_TRANSFER_TX_COMPLETED]), self.t + 20)
            lm.action()
        if sec.role == ap.LGT_SECONDARY:
            r = main.next_shared()
            if r is not None:
                if r[0][0] in (0, sec.index):
                    sec.rx_shared(r[0])
                if r[0][0] == sec.index:
                    reply = sec.next_shared()
                    if reply is not None:
                        main.rx_shared(reply[0])
        for lm in self.lm:
            lm.action()
            lm.tick()
        self.t += 125

    def step(self, text, limit=120):
        while not self.net.ready():
            self.tick()
        self.net.begin(lc.parse_steps(text)[0], self.t)
        for _ in range(limit):
            r = self.net.poll()
            if r is not None:
                return r
            self.tick()
        return None

    def test_form_and_command(self):
        self.assertEqual(self.step("connect"), ap.LGT_CTRL_OK)
        self.assertEqual(self.sent[0][0][:3], bytes([0x21, 1, 1]))
        self.assertEqual(self.sent[1][0], bytes.fromhex("2102FF04588A6476"))
        self.assertEqual((self.lm[0].role, self.lm[1].role, self.lm[1].index),
                         (ap.LGT_MAIN, ap.LGT_SECONDARY, 2))
        n0, n1 = len(self.sent[0]), len(self.sent[1])
        self.assertEqual(self.step("mode:6@2"), ap.LGT_CTRL_OK)
        self.assertEqual(len(self.sent[1]), n1, "through the main light only")
        self.assertGreater(len(self.sent[0]), n0)
        self.assertEqual(self.lm[1].mode, 6)
        self.assertNotEqual(self.lm[0].mode, 6)
        self.assertEqual(self.step("mode:7"), ap.LGT_CTRL_OK)
        self.assertEqual((self.lm[0].mode, self.lm[1].mode), (7, 7))
        self.assertEqual(self.step("disconnect"), ap.LGT_CTRL_OK)
        for _ in range(48):
            self.tick()
        self.assertEqual([lm.role for lm in self.lm], [ap.LGT_UNCONNECTED] * 2)

    def test_group_sync_through_the_main_and_to_a_secondary(self):
        for lm in self.lm:
            lm.group_sync = True
        self.assertEqual(self.step("connect"), ap.LGT_CTRL_OK)
        self.assertEqual(self.step("mode:6"), ap.LGT_CTRL_OK)
        for _ in range(24):
            self.tick()
        self.assertEqual([lm.group_role() for lm in self.lm],
                         [ap.LGT_SYNC_LEAD, ap.LGT_SYNC_FOLLOW])
        n1 = len(self.sent[1])
        self.assertEqual(self.step("sync:off"), ap.LGT_CTRL_OK)
        self.assertEqual(len(self.sent[1]), n1, "to the main light only")
        self.assertEqual(self.sent[0][-1][:2], bytes([ap.LGT_PAGE_GROUP_CMD, 1]))
        for _ in range(24):
            self.tick()
        self.assertEqual([lm.group_role() for lm in self.lm], [ap.LGT_SYNC_OFF] * 2,
                         "the marker carries it to the secondary")
        self.assertEqual(self.step("sync:on"), ap.LGT_CTRL_OK)
        self.assertEqual(self.step("sync:off@2"), ap.LGT_CTRL_OK)
        self.assertEqual(self.sent[1][-1][:2], bytes([ap.LGT_PAGE_GROUP_CMD, 2]),
                         "on the secondary's own channel, its index")
        self.assertTrue(self.lm[1].rider_sync_off)
        self.assertFalse(self.lm[0].rider_sync_off)

    def test_brake_through_the_main_light(self):
        self.assertEqual(self.step("connect"), ap.LGT_CTRL_OK)
        self.assertEqual(self.step("mode:6"), ap.LGT_CTRL_OK)
        n1 = len(self.sent[1])
        self.assertEqual(self.step("brake:force@2"), ap.LGT_CTRL_OK)
        self.assertEqual(len(self.sent[1]), n1, "through the main light only")
        self.assertEqual(self.sent[0][-1][:2], bytes([ap.PAGE_LGT_SETTINGS, 2]))
        self.assertEqual(ap.decode_lgt_settings(self.sent[0][-1])["brake_setting"], 1)

    def test_existing_network_is_not_reformed(self):
        self.assertEqual(self.step("connect"), ap.LGT_CTRL_OK)
        r = self.step("connect")
        self.assertTrue(r.startswith("not formed: "), r)

    def test_a_refused_command_stops_the_step(self):
        while not self.net.ready():
            self.tick()
        self.net.begin(lc.parse_steps("mode:6@2")[0], self.t)
        self.assertTrue(self.net.poll().startswith("refused: "),
                        "light 2 through a light that is no main")


class _FakeDev:
    def write(self, ep, data):
        pass


class _FakeReader:
    """next_frame() hands out `frames` one by one, then nothing (as the
    stick's silence), without busy-spinning."""

    def __init__(self, frames=()):
        self.frames = list(frames)

    def next_frame(self, until):
        if self.frames:
            return self.frames.pop(0)
        time.sleep(0.01)
        return None


class TestRun(unittest.TestCase):
    """run() against a stick that says little: it must end, and say failure
    where a light is lost or never heard (review 2026-12-11)."""

    LIGHTS = [(12345, 0x75)]

    def lost_frame(self):
        return (MESG_RESPONSE_EVENT_ID,
                bytes([0, MESG_EVENT_ID, EVENT_RX_SEARCH_TIMEOUT]))

    def test_a_wait_fails_when_the_channel_is_lost(self):
        r = _FakeReader([self.lost_frame()])
        ok = lc.run(_FakeDev(), r, [("wait", 2, None)], 0x52, self.LIGHTS)
        self.assertFalse(ok)

    def test_a_quiet_wait_is_ok(self):
        r = _FakeReader()
        self.assertTrue(lc.run(_FakeDev(), r, [("wait", 0, None)], 0x52,
                               self.LIGHTS))

    def test_the_first_page_1_wait_has_a_deadline(self):
        t0 = time.monotonic()
        ok = lc.run(_FakeDev(), _FakeReader(), [("mode", 6, None)], 0x52,
                    self.LIGHTS, ready_timeout=0.3)
        self.assertFalse(ok)
        self.assertLess(time.monotonic() - t0, 5.0)

    def test_a_loss_before_page_1_fails_at_once(self):
        t0 = time.monotonic()
        r = _FakeReader([self.lost_frame()])
        ok = lc.run(_FakeDev(), r, [("connect", 0, None)], 0x52, self.LIGHTS,
                    ready_timeout=5.0)
        self.assertFalse(ok)
        self.assertLess(time.monotonic() - t0, 2.0)


if __name__ == "__main__":
    unittest.main()
