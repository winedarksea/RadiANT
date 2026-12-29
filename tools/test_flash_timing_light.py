# SPDX-License-Identifier: Apache-2.0
"""tools/flash_timing_light.py without a stick. The tool is a second
implementation and imports neither ant_pages nor LightMaster; these tests do,
to check that its frames are taken by a RadiANT secondary."""

import ast
import unittest
from pathlib import Path

import ant_pages as ap
import flash_timing_light as fl

MAIN = 4242


def secondary(index):
    m = ap.LightMaster(2, (1 << 1) | (1 << 6) | (1 << 7), initial_mode=1,
                       intensity_capable=True, manufacturer_id=255, serial_number=1,
                       device_number=100 + index, trans_type=0x05)
    assert m.rx(fl.connect_page(index, 0x52, 2, MAIN))
    assert m.action() == (ap.LGT_ACT_OPEN_SHARED_SLAVE, MAIN, fl.TRANS_SHARED)
    return m


class TestPages(unittest.TestCase):
    def test_independent(self):
        tree = ast.parse(Path(fl.__file__).read_text(encoding="utf-8"))
        names = {a.name for n in ast.walk(tree) if isinstance(n, ast.Import) for a in n.names}
        names |= {n.module for n in ast.walk(tree) if isinstance(n, ast.ImportFrom)}
        self.assertFalse(names & {"ant_pages", "ant_light_control", "ant_fec_control"}, names)

    def test_connect_as_the_edge_sends_it(self):
        # 3.21: 21 02 FF 04 58 8A 64 76 (the Edge's trans type was 0x76).
        self.assertEqual(fl.connect_page(2, 4, 2, 0x648A)[:7],
                         bytes([0x21, 0x02, 0xFF, 0x04, 0x58, 0x8A, 0x64]))
        self.assertEqual(fl.connect_page(2, 4, 2, 0x648A)[7], 0x06)

    def test_command_pages_decode(self):
        s = ap.decode_lgt_settings(fl.settings_page(0, 9, 0x52, 63))
        self.assertEqual((s["light_index"], s["seq"], s["mode"], s["beam"]), (0, 9, 63, 2))
        self.assertEqual(ap.decode_lgt_disconnect(fl.disconnect_page(7))["light_index"], 0)

    def test_own_pages(self):
        main = fl.MainLight(MAIN, [2], mode=6)
        pages = [main.own_body() for _ in range(8)]
        self.assertEqual([p[0] for p in pages], [1, 2, 80, 81] * 2)
        st = ap.decode_lgt_state(pages[0])
        self.assertEqual((st["light_index"], st["mode"]), (1, 6))
        ap.decode_lgt_caps(pages[1])
        main.set_mode(7)
        self.assertEqual([main.own_body()[0] for _ in range(4)], [1, 1, 1, 1])


class TestMainLight(unittest.TestCase):
    def test_rotation_polls_twice_and_marks_every_eighth(self):
        main = fl.MainLight(MAIN, [2, 3], mode=6)
        bodies = [main.tx_event(k * fl.PERIOD_S) for k in range(64)]
        markers = [b for b in bodies if b[1] == 0xF8]
        self.assertEqual(len(markers), 8)
        # The marker built after message n goes out in message n + 1.
        self.assertEqual([b[5] for b in markers], list(range(9, 72, 8)))
        polls = [b[0] for b in bodies if b[1] == 0x46]
        self.assertEqual(polls[:8], [2, 2, 3, 3, 2, 2, 3, 3])

    def test_a_missed_tx_event_is_counted(self):
        main = fl.MainLight(MAIN, [2])
        main.tx_event(10.0)
        main.tx_event(10.0 + 3 * fl.PERIOD_S)
        self.assertEqual((main.count, main.missed), (4, 2))

    def test_command_goes_twice_and_delays_the_marker(self):
        main = fl.MainLight(MAIN, [2], mode=1)
        for k in range(7):
            main.tx_event(k * fl.PERIOD_S)
        main.set_mode(6)
        bodies = [main.tx_event(k * fl.PERIOD_S) for k in range(7, 11)]
        self.assertEqual([b[1] for b in bodies], [0x22, 0x22, 0xF8, 0x46])


class TestAgainstRadiantSecondary(unittest.TestCase):
    """The main on the air, a RadiANT secondary (ap.LightMaster) hearing it."""

    def drive(self, lossy):
        main = fl.MainLight(MAIN, [2, 3], mode=1)
        lights = [secondary(2), secondary(3)]
        replies = {2: None, 3: None}
        body = main.shared_body()
        for k in range(400):
            for n, m in enumerate(lights):
                m.tick()
                if lossy and n == 1 and (k * 7) % 10 < 3:
                    continue
                m.rx_shared(body)
                if body[1] == 0x46 and body[0] == 2 + n:
                    reply = m.next_shared()[0]
                    replies[2 + n] = reply
            if k == 100:
                main.set_mode(6)
            body = main.tx_event(k * fl.PERIOD_S)
        return main, lights, replies

    def test_mode_and_phase(self):
        for lossy in (False, True):
            main, lights, replies = self.drive(lossy)
            self.assertEqual([m.mode for m in lights], [6, 6])
            phases = [(m.tick_n - m.phase_origin) & 0xFFFF for m in lights]
            self.assertEqual(phases, [main.count & 0xFFFF] * 2)
            for us in (0, 40_000, 90_000):
                self.assertEqual(lights[0].level(us), lights[1].level(us))
            for n, reply in replies.items():
                self.assertEqual(fl.state_fields(fl.shared(reply))["index"], n)


class TestMember(unittest.TestCase):
    @staticmethod
    def page1(index, mode=1):
        return bytes([1, index, 2 << 2 | 3 << 5, 0, 0xFF, 0xFF, mode << 2, 100])

    def test_connect(self):
        m = fl.Member(3, fl.MainLight(MAIN, [3]))
        self.assertEqual(m.on_page(self.page1(0), 10.0),
                         fl.connect_page(3, 0x52, 2, MAIN))
        self.assertIsNone(m.on_page(self.page1(0), 10.5))      # not yet again
        self.assertIsNotNone(m.on_page(self.page1(0), 12.5))
        self.assertIsNone(m.on_page(self.page1(3), 13.0))
        self.assertTrue(m.connected)

    def test_leaves_an_old_network_first(self):
        m = fl.Member(3, fl.MainLight(MAIN, [3]))
        self.assertEqual(m.on_page(self.page1(3), 0.0), fl.disconnect_page(0x52))
        self.assertFalse(m.connected)
        self.assertEqual(m.on_page(self.page1(0), 3.0)[0], 0x21)


class TestOrders(unittest.TestCase):
    def test_schedule(self):
        self.assertEqual(fl.parse_schedule("6:300,silence:20,63:5"),
                         [("mode", 6, 300.0), ("silence", 0, 20.0), ("mode", 63, 5.0)])
        for bad in ("6", "64:1", "silence"):
            with self.assertRaises(ValueError):
                fl.parse_schedule(bad)

    def test_paired_bound(self):
        self.assertEqual(fl.paired_bound([10, 20, 15, 25], [11, 21, 16, 26]), (1.0, 1.0))
        mean, upper = fl.paired_bound([10, 10], [12, 14])
        self.assertAlmostEqual(upper, 3 + 6.31, places=2)
        self.assertIsNone(fl.paired_bound([1], [2]))

    def test_blocks_are_balanced_and_repeatable(self):
        order = fl.block_order(2, 16, 1)
        self.assertEqual(order, fl.block_order(2, 16, 1))
        self.assertEqual((order.count(0), order.count(1)), (8, 8))
        self.assertTrue(all(sorted(order[k:k + 2]) == [0, 1] for k in range(0, 16, 2)))


if __name__ == "__main__":
    unittest.main()
