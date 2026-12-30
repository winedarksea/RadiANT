# SPDX-License-Identifier: Apache-2.0
"""tools/flash_timing_light.py without a stick. The tool is a second
implementation and imports neither ant_pages nor LightMaster; these tests do,
to check that its frames are taken by a RadiANT secondary."""

import ast
import contextlib
import io
import json
import sys
import types
import unittest
from pathlib import Path
from unittest import mock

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

    def test_bytes(self):
        """Every page the main sends, against bytes written out by hand from
        device-profiles.md 3.21 and the spec's tables."""
        main = fl.MainLight(0x1092, [2], controller_id=0x52, mode=6)
        own = [main.own_body().hex() for _ in range(4)]
        self.assertEqual(own, ["01016000ffff1864", "02010cff48c20001",
                               "50ffff01ff000100", "51ffff0192100000"])
        main.set_mode(63)
        self.assertEqual(main.own_body().hex(), "0101600001fffc64")
        self.assertEqual(fl.settings_page(3, 7, 0x52, 6).hex(), "2203f00752101aff")
        self.assertEqual(fl.disconnect_page(0x52).hex(), "2000520000000000")
        self.assertEqual(fl.connect_page(2, 0x52, 2, 0x1092).hex(), "2102ff5258921006")
        self.assertEqual(fl.request_page(2).hex(), "0246ffffff020101")
        main = fl.MainLight(0x1092, [2], mode=6)
        main.count, main.marker_due = 0x1233, True
        self.assertEqual(main.shared_body().hex(), "00f8520106341200")

    def test_own_page_after_the_sequence_number_wraps(self):
        main = fl.MainLight(MAIN, [2])
        for _ in range(255):
            main.set_mode(6)
        self.assertEqual(main.own_body()[4], 0)

    def test_secondaries_are_relayed(self):
        main = fl.MainLight(MAIN, [2, 3], mode=6)
        two = bytes([1, 2, 0x68, 0, 1, 0xFF, 0x18, 100])
        three = bytes([1, 3, 0x68, 0, 1, 0xFF, 0x18, 100])
        main.answered(two)
        main.answered(three)
        bodies = [main.own_body() for _ in range(10)]
        self.assertEqual([b[0] for b in bodies[:5]], [1, 2, 80, 81, 1])
        self.assertEqual((bodies[4], bodies[9]), (two, three))
        # Four poll rounds unanswered: no longer relayed.
        for _ in range(2 * 2 * 5):
            main.marker_due = False
            main.shared_body()
        main.answered(three)
        self.assertEqual({bytes(main.own_body()) for _ in range(20)} & {two, three}, {three})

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

    def test_a_lost_tx_event_is_counted(self):
        main = fl.MainLight(MAIN, [2])
        main.tx_event(10.0)
        n = round(fl.LOST_AFTER_S / fl.PERIOD_S) + 2
        for k in range(3, 3 + n):               # two events never came
            main.tx_event(10.0 + k * fl.PERIOD_S)
        self.assertEqual((main.count, main.missed), (3 + n, 2))
        main.tx_event(10.0 + (3 + n) * fl.PERIOD_S)
        self.assertEqual((main.count, main.missed), (4 + n, 2))

    def test_a_stall_of_the_pc_loses_nothing(self):
        for stall in (0.35, 0.6, 0.9, 1.5, 4.0):
            main = fl.MainLight(MAIN, [2])
            for k in range(100):
                t = k * fl.PERIOD_S
                late = 5.0 <= t < 5.0 + stall
                main.tx_event(5.0 + stall + k * 1e-4 if late else max(t, 0.0))
            self.assertEqual((main.count, main.missed), (100, 0), stall)

    def test_an_event_read_late_is_one_message(self):
        # Bench, 2026-12-29: a TX event read 78 ms late, the next on time.
        main = fl.MainLight(MAIN, [2])
        for k in range(20):
            main.tx_event(k * fl.PERIOD_S + (0.078 if k in (5, 11, 12) else 0.0))
        self.assertEqual((main.count, main.missed), (20, 0))

    def test_two_stalls_in_a_row_are_put_right(self):
        # The second starts before the first is read out: taken for a loss.
        main = fl.MainLight(MAIN, [2])
        for k in range(100):
            t = k * fl.PERIOD_S
            main.tx_event(7.05 if 5.2 <= t < 7.05 else 5.6 if 5.0 <= t < 5.2 else t)
        self.assertEqual((main.count, main.missed), (100, 0))

    def test_the_two_crystals_may_differ(self):
        for ppm in (-200, 200):
            main = fl.MainLight(MAIN, [2])
            for k in range(30000):                  # an hour
                main.tx_event(k * fl.PERIOD_S * (1 + ppm / 1e6))
            self.assertEqual((main.count, main.missed), (30000, 0))

    def test_command_goes_twice_and_delays_the_marker(self):
        main = fl.MainLight(MAIN, [2], mode=1)
        for k in range(7):
            main.tx_event(k * fl.PERIOD_S)
        main.set_mode(6)
        bodies = [main.tx_event(k * fl.PERIOD_S) for k in range(7, 11)]
        self.assertEqual([b[1] for b in bodies], [0x22, 0x22, 0xF8, 0x46])


class TestSkippedSlot(unittest.TestCase):
    P = fl.PERIOD_S

    def marker(self):
        """A main whose loaded frame is the marker for message 9."""
        main = fl.MainLight(MAIN, [2])
        for k in range(8):
            body = main.tx_event(k * self.P)
        self.assertEqual((body[1], body[5], main.count), (0xF8, 9, 8))
        return main, 7 * self.P

    def test_skips_in_a_row(self):
        main, last = self.marker()
        first = main.loaded
        for k in (1, 2, 3):
            self.assertEqual(main.slot_skipped(), (8 + k, 9 + k))
            self.assertEqual(main.loaded, first[:5] + bytes([9 + k, 0]) + first[7:])
        self.assertEqual((main.count, main.missed), (8, 0))
        main.tx_event(last + 4 * self.P)
        self.assertEqual((main.count, main.missed), (12, 3))

    def test_a_skip_read_late_is_one_slot(self):
        main, last = self.marker()
        self.assertEqual(main.slot_skipped(), (9, 10))
        body = main.tx_event(last + 3.4 * self.P)      # due at 2
        self.assertEqual((main.count, main.missed), (10, 1))
        self.assertEqual(body[1], 0x46)

    def test_other_frames_are_left(self):
        main, last = self.marker()
        main.set_mode(6)
        for k in (8, 9):                    # the two copies of the command
            body = main.tx_event((2 * k - 8) * self.P)
            self.assertIsNone(main.slot_skipped())
            self.assertEqual(main.loaded, body)
        poll = main.tx_event(12 * self.P)
        self.assertEqual(poll[1], 0x46)
        self.assertIsNone(main.slot_skipped())
        self.assertEqual(main.loaded, poll)
        self.assertEqual((main.count, main.missed), (13, 2))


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


class TestLoss(unittest.TestCase):
    def test_a_silent_loss_counts(self):
        # 60 s are 481 periods; 400 heard, whatever the stick reported.
        self.assertEqual(fl.block_loss(400, 60.0)[:2], (481, 81))
        # More than was sent is shown, not cut to nothing.
        self.assertEqual(fl.block_loss(482, 60.0)[1], -1)

    def test_verdict(self):
        self.assertEqual(fl.verdict([15.0, 17.0], (2.0, 3.0))[0], 0)
        self.assertEqual(fl.verdict([15.0, 17.0], (2.0, 3.01))[0], 1)
        for arms in ([9.9, 15.0], [15.0, 30.1], [0.0, 0.0]):
            self.assertEqual(fl.verdict(arms, (0.0, 0.0))[0], 2)
        self.assertEqual(fl.verdict([15.0, 17.0], None)[0], 2)

    def loss(self, every, extra=(), console=None):
        """loss() on a made-up stick whose clock moves one period per frame
        and that hears every `every`-th one, reporting nothing else."""
        clock = [1000.0]

        class Reader:
            n = 0

            def next_frame(self, deadline):
                clock[0] += fl.PERIOD_S
                Reader.n += 1
                if Reader.n % every(clock[0]) == 0:
                    return None
                return fl.MESG_BROADCAST_DATA_ID, bytes(9)

        out = io.StringIO()
        with mock.patch.dict(sys.modules, {"serial": console} if console else {}), \
                mock.patch.object(fl, "open_stick", lambda *a: (None, Reader())), \
                mock.patch.object(fl, "open_channel", lambda *a: None), \
                mock.patch.object(fl, "close_stick", lambda *a: None), \
                mock.patch.object(fl.time, "monotonic", lambda: clock[0]), \
                contextlib.redirect_stdout(out):
            status = fl.main(["loss", "--device", "1", "--block", "10", "--settle", "0",
                              "--blocks", "4", *extra])
        return status, out.getvalue()

    def test_loss_counts_what_was_never_heard(self):
        status, out = self.loss(lambda t: 5)
        self.assertEqual(status, 3)                 # one arm: no verdict
        self.assertIn("no verdict, pilot", out)
        total = [x for x in out.splitlines() if '"total"' in x][0]
        self.assertRegex(total, r'"loss_pct": (19|20)\.')

    def switched(self, answers):
        """A switched run at 20 % loss; `answers(line, n)`: what the light's
        console says to the n-th line written."""

        class Port:
            written = []

            def __init__(self, *a, **kw):
                self.buf = b""

            def write(self, data):
                Port.written.append(data.decode().strip())
                self.buf += answers(Port.written[-1], len(Port.written)).encode()

            @property
            def in_waiting(self):
                return len(self.buf)

            def read(self, n=1):
                out, self.buf = self.buf[:n], self.buf[n:]
                return out

            def reset_input_buffer(self):
                self.buf = b""

            def close(self):
                pass

        status, out = self.loss(lambda t: 5, ("--switch", "h 0", "--switch", "h 2",
                                              "--switch-port", "x"),
                                console=types.SimpleNamespace(Serial=Port))
        return status, out, Port.written

    def test_a_confirmed_switch_is_read_back(self):
        state = [""]

        def light(line, n):
            if line != "h":
                state[0] = line
            return state[0] + "\r\n"

        status, out, written = self.switched(light)
        self.assertEqual(status, 0, out)
        self.assertEqual(written.count("h"), 4)     # once at each block's end

    def test_an_unconfirmed_switch_does_not_count(self):
        for answers in (lambda line, n: "",                      # says nothing
                        lambda line, n: "h 2\r\n",               # never switches
                        # takes it, and is back at 2 when read at the end
                        lambda line, n: "h 2\r\n" if line == "h" else line + "\r\n"):
            status, out, _ = self.switched(answers)
            self.assertEqual(status, 2, out)
            self.assertIn("switch not confirmed", out)

    def test_a_reply_without_its_line_end_does_not_confirm(self):
        class Port:
            def __init__(self, chunks):
                self.chunks = list(chunks)

            def write(self, data):
                pass

            def read(self, n=1):
                return self.chunks.pop(0).encode() if self.chunks else b""

            @property
            def in_waiting(self):
                return len(self.chunks[0]) if self.chunks else 0

        def ok(said, *chunks):
            return fl.switch_confirmed(Port(chunks), said, "h 2", "h")[0]

        self.assertTrue(ok("h 2\r\n", "h 2\r\n"))
        self.assertFalse(ok("h 2\r\n", "h 2"))
        self.assertFalse(ok("h 2", "h 2\r\n"))

    def test_switch_blocks_must_pair(self):
        for blocks in ("5", "2"):
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                fl.main(["loss", "--device", "1", "--switch", "a", "--switch", "b",
                         "--switch-port", "x", "--blocks", blocks])


class TestStick(unittest.TestCase):
    def test_a_write_that_times_out_drains_and_is_made_again(self):
        class Dev:
            waiting = 3
            written = []

            def write(self, ep, data):
                if self.waiting:
                    raise fl.USBError("libusb0-dll:err [_usb_reap_async] timeout error")
                self.written.append(data)

            def read(self, ep, n, timeout=None):
                if not self.waiting:
                    raise fl.USBError("timeout error")
                self.waiting -= 1
                return b"\x01"

        dev = Dev()
        reader = fl.FrameReader(dev)
        stick = fl.Stick(dev, reader)
        stick.write(1, b"x")
        self.assertEqual((dev.written, stick.stalls, len(reader.buf)), ([b"x"], 1, 3))


class TestLookUp(unittest.TestCase):
    def joined(self):
        m = fl.Member(3, fl.MainLight(MAIN, [3]))
        m.on_page(TestMember.page1(0), 0.0)
        m.on_page(TestMember.page1(3), 3.0)
        self.assertEqual(m.found(), "connected")
        m.heard_at = 3.0
        m.look_up()
        return m

    def test_a_quiet_light_is_not_told_to_leave(self):
        m = self.joined()
        self.assertIsNone(m.on_page(TestMember.page1(3), 20.0))
        self.assertTrue(m.connected)
        self.assertEqual(m.found(), "quiet")

    def test_a_reset_light_is_connected_again(self):
        m = self.joined()
        self.assertEqual(m.on_page(TestMember.page1(0), 20.0)[0], 0x21)

    def test_a_silence_is_not_missed_events(self):
        main = fl.MainLight(MAIN, [2])
        main.tx_event(10.0)
        main.restart()
        main.tx_event(30.0)
        main.tx_event(30.0 + fl.PERIOD_S)
        self.assertEqual((main.missed, main.count), (0, round(20 / fl.PERIOD_S) + 2))


class TestRun(unittest.TestCase):
    def run_main(self, takes_the_mode, skips=0, extra=(), air=None):
        """run() with one made-up secondary on a made-up stick. The stick
        skips each marker's slot `skips` times, keeping what is loaded; `air`
        gets (message number, frame) for every shared message it sends."""
        clock = [1000.0]
        light = {"index": 0, "mode": 1, "n": 0}
        stick = {"loaded": None, "slot": 0, "skipped": 0}

        class Dev:
            stalls = 0

            def write(self, ep, data):
                msg, body = data[2], bytes(data[4:12])
                if msg == fl.MESG_ACKNOWLEDGED_DATA_ID and body[0] == fl.PAGE_CONNECT:
                    light["index"] = body[1]
                if msg == fl.MESG_BROADCAST_DATA_ID and data[3] == fl.CH_SHARED:
                    stick["loaded"] = body
                if data[3] == fl.CH_SHARED and body[1] == fl.PAGE_SETTINGS and takes_the_mode:
                    light["mode"] = body[6] >> 2

        class Reader:
            def next_frame(self, deadline):
                clock[0] += fl.PERIOD_S / 3
                light["n"] += 1
                page1 = bytes([fl.PAGE_STATE, light["index"], 0, 0, 0xFF, 0xFF,
                               light["mode"] << 2, 100])
                which = light["n"] % 3
                if which == 0:
                    stick["slot"] += 1
                    if stick["loaded"][1] == fl.PAGE_PHASE and stick["skipped"] < skips:
                        stick["skipped"] += 1
                        return fl.MESG_RESPONSE_EVENT_ID, bytes(
                            [fl.CH_SHARED, fl.MESG_EVENT_ID, fl.EVENT_COLLISION])
                    stick["skipped"] = 0
                    if air is not None:
                        air.append((stick["slot"], stick["loaded"]))
                    return fl.MESG_RESPONSE_EVENT_ID, bytes(
                        [fl.CH_SHARED, fl.MESG_EVENT_ID, fl.EVENT_TX])
                if which == 1:
                    return fl.MESG_BROADCAST_DATA_ID, bytes([fl.CH_JOIN]) + page1
                return fl.MESG_BROADCAST_DATA_ID, bytes([fl.CH_SHARED]) + fl.shared(page1)

        out = io.StringIO()
        with mock.patch.object(fl, "open_stick", lambda *a: (Dev(), Reader())), \
                mock.patch.object(fl, "open_channel", lambda *a: None), \
                mock.patch.object(fl, "close_channel", lambda *a: None), \
                mock.patch.object(fl, "close_stick", lambda *a: None), \
                mock.patch.object(fl.time, "monotonic", lambda: clock[0]), \
                contextlib.redirect_stdout(out):
            status = fl.main(["run", "--lights", "111", "--schedule", "6:6,7:6", *extra])
        return status, out.getvalue()

    def skipped_run(self, skips, *extra):
        air = []
        status, out = self.run_main(True, skips, extra, air)
        self.assertEqual(status, 0, out)
        events = [json.loads(x) for x in out.splitlines()]
        skipped = [e for e in events if e["event"] == "marker_skipped"]
        end = events[-1]
        self.assertEqual(end.get("markers_skipped", 0), len(skipped))
        # The run can end in a skip, with no TX event left to count it.
        uncounted = end["collisions"][str(fl.CH_SHARED)] - end["missed_tx_events"]
        self.assertIn(uncounted, range(skips + 1))
        wrong = [int.from_bytes(f[5:7], "little") - n
                 for n, f in air if f[1] == fl.PAGE_PHASE]
        self.assertGreater(len(wrong), 3)
        return set(wrong), skipped

    def test_a_skipped_marker_goes_out_with_its_own_count(self):
        for skips in (1, 3):
            wrong, skipped = self.skipped_run(skips)
            self.assertEqual(wrong, {0})
            self.assertEqual({(e["new"] - e["old"], e["reloaded"]) for e in skipped},
                             {(1, True)})

    def test_no_marker_reload_shows_the_fault(self):
        wrong, skipped = self.skipped_run(1, "--no-marker-reload")
        self.assertEqual(wrong, {-1})
        self.assertEqual({(e["new"] - e["old"], e["reloaded"]) for e in skipped},
                         {(1, False)})

    def test_a_light_that_follows_passes(self):
        status, out = self.run_main(True)
        self.assertEqual(status, 0, out)
        self.assertNotIn('"stuck"', out)

    def test_a_light_in_the_old_mode_at_a_steps_end_fails(self):
        status, out = self.run_main(False)
        self.assertEqual(status, 1, out)
        self.assertIn('"event": "stuck", "mode": 6, "behind": [2]', out)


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
        self.assertAlmostEqual(upper, 3 + 6.32, places=2)
        self.assertIsNone(fl.paired_bound([1], [2]))

    def test_blocks_are_balanced_and_repeatable(self):
        order = fl.block_order(2, 16, 1)
        self.assertEqual(order, fl.block_order(2, 16, 1))
        self.assertEqual((order.count(0), order.count(1)), (8, 8))
        self.assertTrue(all(sorted(order[k:k + 2]) == [0, 1] for k in range(0, 16, 2)))


if __name__ == "__main__":
    unittest.main()
