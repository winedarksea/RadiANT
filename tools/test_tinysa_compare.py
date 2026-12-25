# SPDX-License-Identifier: Apache-2.0
"""tinysa_compare.py against fakes at the serial port: no analyser, no radio.

The analyser fake answers its queries with what the real one said on
2026-12-24 (tc.RECORDED). What was not recorded, and so follows the firmware
source instead: the empty reply to a setting, scanraw's bytes, one reading a
point, and the lower of two with spur removal on.

Most runs here are of a source without gaps and with steady readings, to be
quick. BurstTest has real bursts and the numbers of sweeps the bench uses.
"""
import contextlib
import csv
import io
import os
import re
import shutil
import signal
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import tinysa_compare as tc  # noqa: E402

RADIANT = os.path.join(HERE, "..", "radiant")
RUN = "m_0dBm"
tc.SETTLE_S = 0.02                    # the fakes answer at once


def quiet(*_):
    pass


def steady(world):
    """No gaps between the frames, and every reading as high as the lobe."""
    world.period, world.short = world.airtime, (0.0, 0.0)
    return world


def measure(d, kind="nrf-ble", world=None, ref=None, sweeps=2, redo=False, steps=None, image=None,
            say=quiet):
    """A whole session into d; returns the two fake ports."""
    world = world or tc.World()
    sa_port, src_port = tc.fakes(kind, world)
    steady(world)

    def work(sa, src):
        os.makedirs(d, exist_ok=True)
        sid = tc.note_run(d, kind, ref, 0, sa, image)
        todo = steps or (tc.trust_steps(sweeps) if kind == "radio_test"
                         else tc.steps_for(src.payloads, sweeps))
        for x in todo:
            x.sweeps = min(x.sweeps, 2 * sweeps)
        tc.run_steps(sa, src, todo, d, 0, sid, redo, say)
        return 0
    assert tc.session(sa_port, src_port, kind, work) == 0
    return sa_port, src_port


class AnalyserTest(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.d)

    def test_every_command_of_a_session(self):
        one = [s for s in tc.steps_for(("ble", "prbs"), 2) if s.name in (
            "bw_rf57_prbs", "psd_rf57_prbs", "harm_rf57_prbs_att10")]
        sa, src = measure(self.d, steps=one)
        narrow, wide = "scanraw 2455000000 2459009050 450", "scanraw 2400000000 2483686050 450"
        self.assertEqual(sa.lines[:31], [
            "", "version", "vbat", "status", "sweep", "rbw", "attenuate", "pause", "ultra on",
            "lna off", "attenuate auto", "attenuate", "rbw 100", "rbw", "attenuate 0", "attenuate",
            "spur auto", narrow, narrow, narrow, "spur off", narrow, narrow, narrow,    # the proof
            narrow, narrow,                             # background
            wide, narrow, narrow, narrow,               # the check before anything else
            narrow])
        self.assertEqual(sa.lines[-6:], ["", "attenuate auto", "spur auto", "rbw auto",
                                         "sweep 0 5500000000 450", "resume"])
        self.assertIn("rbw 3", sa.lines)
        self.assertIn("attenuate 10", sa.lines)
        self.assertIn("scanraw 4909000000 4919022400 450", sa.lines)
        known = re.compile(r"|version|vbat|status|sweep( 0 5500000000 450)?|pause|resume|ultra on|"
                           r"lna off|spur (off|auto)|rbw( 3| 100| auto)?|attenuate( 0| 10| auto)?|scanraw \d+ \d+ 450")
        for line in sa.lines:
            self.assertRegex(line, known.pattern + r"\Z")
        self.assertEqual(src.lines[-1], "stop")

    def test_refuses_what_could_harm(self):
        sa_port, _ = tc.fakes("nrf-ble")
        sa = tc.TinySA(sa_port)
        n = len(sa_port.lines)
        for line in ("output on", "mode low output", "mode high input", "saveconfig", "clearconfig",
                     "correction low 0 0 0", "level -10", "leveloffset low 1", "levelchange 1",
                     "lna on", "lna2 1", "spur on", "ultra off", "ultra auto", "attenuate 31", "rbw 850",
                     "reset", "sweep 0 1000000000 450", "scanraw 2400000000 2483500000 450 1",
                     "scanraw 100000000 200000000 450", "rbw 100\routput on"):
            with self.assertRaises(tc.Stop, msg=line):
                sa.cmd(line)
        self.assertEqual(len(sa_port.lines), n)

    def test_scan(self):
        sa_port, _ = tc.fakes("nrf-ble")
        sa = tc.TinySA(sa_port)
        sa_port.answer = lambda line: line.encode() + b"\r\n{" + b"x\x00\x10" * 450 + b"}ch> "
        f, d = sa.scan(2400e6, 2445e6)
        self.assertEqual(set(d), {4096 / 32.0 - 174.0})
        # The firmware steps by span / points and leaves the end out, so it is
        # asked for one step more: the last point is the end.
        self.assertEqual((f[0], f[1], f[-1]), (2400e6, 2400e6 + 100223, 2400e6 + 100223 * 449))
        self.assertAlmostEqual(f[-1], 2445e6, delta=450)
        self.assertEqual(sa_port.lines[-1], "scanraw 2400000000 2445100350 450")
        for bad in (b"x\x00\x10" * 449, b"y\x00\x10" * 450):
            sa_port.answer = lambda line, b=bad: line.encode() + b"\r\n{" + b + b"}ch> "
            with self.assertRaises(tc.Stop):
                sa.scan(2400e6, 2445e6)

    def test_another_instrument_and_another_filter(self):
        sa_port, _ = tc.fakes("nrf-ble")
        real = sa_port.answer
        sa_port.answer = lambda line: b"version\r\n1.2.0\r\nch> " if line == "version" else real(line)
        with self.assertRaisesRegex(tc.Stop, "not a tinySA"):
            tc.TinySA(sa_port)
        sa_port.answer = lambda line: b"\r\n" + b"30kHz\r\nch> " if line == "rbw" else real(line)
        with self.assertRaisesRegex(tc.Stop, "30kHz"):
            tc.TinySA(sa_port).setup(100)
        sa_port.answer = real
        with self.assertRaisesRegex(tc.Stop, "usage"):
            tc.TinySA(sa_port)
            sa_port.answer = lambda line: line.encode() + b"\r\nusage: rbw 0.2..850|auto\r\nch> "
            sa = tc.TinySA.__new__(tc.TinySA)
            sa.s = sa_port
            sa.cmd("rbw 100")

    def assert_restored(self, sa, world):
        self.assertEqual(sa.lines[-5:], ["attenuate auto"] + list(tc.TinySA.RESTORE))
        self.assertFalse(world.on)

    def test_too_strong_stops_and_restores(self):
        world = tc.World()
        world.loss = 5.0
        sa, src = tc.fakes("nrf-ble", world)
        with self.assertRaisesRegex(tc.Stop, "move the source away"):
            tc.session(sa, src, "nrf-ble", lambda a, s: tc.place(a, s, "prbs", 0))
        self.assert_restored(sa, world)
        # Found by the check of the level, before any other sweep.
        after = sa.lines[len(sa.lines) - 1 - sa.lines[::-1].index("scanraw 2400000000 2483686050 450"):]
        self.assertLessEqual(len([x for x in after if x.startswith("scanraw")]), 1 + tc.PRE_NARROW)

    def test_interrupted_sweep_is_drained_and_restored(self):
        world = tc.World()
        sa, src = tc.fakes("nrf-ble", world)
        real = sa.read

        def read(n=1):
            if world.on and sa.lines[-1].startswith("scanraw") and not hasattr(sa, "hit"):
                sa.hit = True
                raise KeyboardInterrupt
            return real(n)
        sa.read = read
        with self.assertRaises(KeyboardInterrupt):
            tc.session(sa, src, "nrf-ble", lambda a, s: tc.place(a, s, "prbs", 0))
        self.assert_restored(sa, world)

    def test_a_second_ctrl_c_does_not_cut_the_restore_short(self):
        world = tc.World()
        sa, src = tc.fakes("nrf-ble", world)
        real = sa.answer

        def answer(line):
            if line == "sweep 0 5500000000 450":
                signal.raise_signal(signal.SIGINT)
            return real(line)
        sa.answer = answer

        def work(a, s):
            raise KeyboardInterrupt
        before = signal.getsignal(signal.SIGINT)
        with self.assertRaises(KeyboardInterrupt):
            tc.session(sa, src, "nrf-ble", work)
        self.assert_restored(sa, world)
        self.assertEqual(signal.getsignal(signal.SIGINT), before)

    def test_attenuation_is_left_automatic_or_not_as_it_was(self):
        for auto, last in ((True, "attenuate auto"), (False, "attenuate 0")):
            sa, src = tc.fakes("nrf-ble")
            sa.auto_att = auto
            tc.session(sa, src, "nrf-ble", lambda a, s: a.setup(100, 10))
            self.assertEqual(sa.lines[-5], last)
            self.assertEqual(sa.auto_att, auto)

    def test_unplugged_analyser_does_not_hide_a_running_source(self):
        class Gone:
            def __getattr__(self, name):
                raise OSError("unplugged")

        world = tc.World()
        port = tc.FakeTinySA(world)
        src = tc.FakeSpectrumTx(world)

        def work(sa, source):
            sa.s = Gone()
            source.stop = lambda: (_ for _ in ()).throw(OSError("no answer"))
            raise tc.Stop("the first error")

        err = io.StringIO()
        with contextlib.redirect_stderr(err), self.assertRaisesRegex(tc.Stop, "the first error"):
            tc.session(port, src, "nrf-ble", work)
        self.assertIn("SOURCE STILL ON? no answer", err.getvalue())
        self.assertIn("ANALYSER NOT RESTORED: its port: unplugged", err.getvalue())

    def test_restore_goes_on_after_a_failure(self):
        sa_port, src = tc.fakes("nrf-ble")
        real = sa_port.answer
        sa_port.answer = lambda line: (b"rbw auto\r\nusage: x\r\nch> " if line == "rbw auto"
                                       else real(line))
        with contextlib.redirect_stderr(io.StringIO()) as err:
            rc = tc.session(sa_port, src, "nrf-ble", lambda a, s: 0)
        self.assertEqual(rc, 1)
        self.assertIn("ANALYSER NOT RESTORED", err.getvalue())
        self.assertEqual(sa_port.lines[-3:], ["rbw auto", "sweep 0 5500000000 450", "resume"])


class SourceTest(unittest.TestCase):
    def test_spectrum_tx(self):
        world = tc.World()
        _, port = tc.fakes("nrf-ble", world)
        s = tc.SOURCES["nrf-ble"](port)
        s.start(80, "ble", 4)
        self.assertEqual((world.on, world.rf, world.pay, world.dbm), (True, 80, "ble", 4))
        self.assertEqual(port.lines, ["", "stats", "stop", "stop", "rf 80", "pwr 4", "pay ble",
                                      "stats reset", "start", "stats"])
        self.assertIn("Ble_1Mbit", s.status())
        world.rf = 57                       # another setting than was asked for
        with self.assertRaisesRegex(tc.Stop, "asked for"):
            s.status()
        with self.assertRaisesRegex(tc.Stop, "outside"):
            s.start(57, "prbs", 9)

    def test_the_wrong_build_is_refused(self):
        # nrf-ble is what a build that does not set the option gives (ADR 0032).
        for port_kind, asked, say in (("nrf-ble", "nrf-narrow", "n"),
                                      ("nrf-narrow", "nrf-ble", "y")):
            with self.assertRaisesRegex(
                    tc.Stop, "rebuild with CONFIG_RADIANT_NRF_TX_BLE_1MBIT=%s$" % say):
                tc.SOURCES[asked](tc.fakes(port_kind)[1])
        # The narrow build has no BLE reference: `pay` refuses, `stats` shows it.
        s = tc.SOURCES["nrf-narrow"](tc.fakes("nrf-narrow")[1])
        self.assertNotIn("ble", s.payloads)
        with self.assertRaises(tc.Stop):
            s.start(57, "ble", 0)

    def test_the_mode_register_must_be_the_mode_asked_for(self):
        # The build says Ble_1Mbit throughout; only the register differs.
        for mode, say in (("0 Nrf_1Mbit", "register is Nrf_1Mbit, not Ble_1Mbit"),
                          ("5 other", "register is other"),
                          ("", "does not report")):
            port = tc.fakes("nrf-ble")[1]
            s = tc.SOURCES["nrf-ble"](port)
            port.mode = mode
            with self.assertRaisesRegex(tc.Stop, say):
                s.start(57, "prbs", 0)
        # Before the first frame there is nothing to read; later there must be.
        port = tc.fakes("nrf-ble")[1]
        s = tc.SOURCES["nrf-ble"](port)
        port.mode = "-1 none"
        s.start(57, "prbs", 0)
        with self.assertRaisesRegex(tc.Stop, "register is none"):
            s.status()

    def test_pb03f(self):
        world = tc.World()
        _, port = tc.fakes("pb03f", world)
        s = tc.SOURCES["pb03f"](port)
        s.start(2, "ble", 5)
        self.assertEqual((world.on, world.rf, world.pay, world.dbm), (True, 2, "ble", 5))
        self.assertEqual(port.lines[-4:], ["H", "P 5", "T 2 5 0", "S"])
        with self.assertRaisesRegex(tc.Stop, "not 4"):
            s.start(2, "prbs", 4)
        s.stop()
        self.assertFalse(world.on)

    def test_radio_test(self):
        world = tc.World()
        _, port = tc.fakes("radio_test", world)
        s = tc.SOURCES["radio_test"](port)
        s.start(57, "nrf", -20)
        self.assertEqual(port.lines, ["", "cancel", "cancel", "data_rate nrf_1Mbit",
                                      "transmit_pattern pattern_random", "start_channel 57",
                                      "output_power neg20dBm", "start_tx_modulated_carrier"])
        self.assertEqual((world.on, world.dbm, world.width), (True, -20, 470e3))

    def test_a_poor_transmitter_is_noticed(self):
        for kind, rate, slow in (("nrf-ble", b"2024 frames/s", b"1600 frames/s"),
                                 ("pb03f", b"1306 frames/s", b"900 frames/s")):
            _, port = tc.fakes(kind)
            s = tc.SOURCES[kind](port)
            s.start(57, "prbs", 0)
            s.status()
            self.assertAlmostEqual(s.duty, {"nrf-ble": 0.291, "pb03f": 0.188}[kind], delta=0.001)
            real = port.answer
            for old, new, why in ((rate, slow, "frames/s"),
                                  (b"failed 0", b"failed 30", "failed or were refused"),
                                  (b"refused 0", b"refused 30", "failed or were refused")):
                port.answer = lambda line, o=old, n=new: real(line).replace(o, n)
                with self.assertRaisesRegex(tc.Stop, why):
                    s.status()

    def test_the_port_lines(self):
        class Serial:
            def __init__(self, port=None, baud=0, timeout=None):
                self.port, self.dtr, self.rts, self.opened = port, True, True, None

            def open(self):
                self.opened = (self.port, self.dtr, self.rts)
        old = sys.modules.get("serial")
        sys.modules["serial"] = type(sys)("serial")
        sys.modules["serial"].Serial = Serial
        try:
            self.assertEqual(tc.open_port("COM18", "pb03f").opened, ("COM18", False, False))
            self.assertEqual(tc.open_port("COM8", "nrf-ble").opened, ("COM8", True, True))
        finally:
            del sys.modules["serial"]
            if old:
                sys.modules["serial"] = old

    def test_the_fakes_speak_as_the_firmware_does(self):
        def src(*p):
            with open(os.path.join(RADIANT, *p), encoding="utf-8") as f:
                return f.read()
        nrf = src("samples", "spectrum_tx", "src", "main.c")
        for text in ("%s, rf %u, %d dBm, pay %s, %s | sent %u failed %u refused %u (last %d) | ",
                     "%u frames/s over %u ms", "backend range %d..%d", "rf %u (%u MHz)",
                     '"zero", "ones", "alt", "prbs", "hr", "ble"'):
            self.assertIn(text, nrf)
        pb = src("port", "phy62xx", "spectrum_tx", "main.c")
        for text in ("rf %u pattern %u power %d dBm %s | sent %u failed %u refused %u (last %d) | ",
                     "%u frames/s over %u ms", "T rf %u (%u MHz) pattern %u count %u", "P %d dBm",
                     "PAT_ZERO, PAT_ONES, PAT_ALT, PAT_PRBS, PAT_HR, PAT_BLE"):
            self.assertIn(text, pb)


class AnalysisTest(unittest.TestCase):
    def test_width_of_a_known_lobe(self):
        for want in (670e3, 470e3):
            world = tc.World()
            steady(world).width = want
            world.on = True
            f = [2455e6 + 8888 * i for i in range(450)]
            d = world.sweep(f, 100, 0)
            j = tc.judged_width(f, d)
            self.assertAlmostEqual(j["raw"], want, delta=0.01 * want)
            self.assertLess(j["least"], want)
            self.assertGreater(j["most"], want - 5e3)      # an ideal lobe widens by 7 kHz only
            w = tc.width_at(f, d)
            self.assertAlmostEqual(w["width"], want, delta=0.01 * want)
            self.assertAlmostEqual(w["centre"], 2457e6, delta=5e3)
            self.assertTrue(w["inside"])

    def test_width_past_a_dip(self):
        # Two humps with a dip of more than 6 dB between: the outermost points
        # count, and the first dip is still told.
        dbm = [-60, -40, -30, -40, -31, -40, -60]
        w = tc.width_at([0, 1, 2, 3, 4, 5, 6], dbm)
        self.assertAlmostEqual(w["width"], 4 + 5 / 9 - 1.4)
        self.assertAlmostEqual(w["to_dip"], 1.2)
        self.assertFalse(tc.width_at([0, 1, 2], [-30, -31, -60])["inside"])

    def test_lobe_needs_20_db(self):
        t = {"f": [0, 1e5, 2e5, 3e5, 4e5], "dbm": [-90, -60, -50, -60, -90],
             "bg": [-95, -95, -69, -95, -95]}
        self.assertIn("19.0 dB above", tc.lobe(t)[1])
        t["bg"][2] = -70
        self.assertIsNone(tc.lobe(t)[1])

    def test_smoothing_is_a_power_average_over_100_khz(self):
        f = [8909 * i for i in range(31)]
        one = tc.smooth(f, [-10.0 if i == 15 else -200.0 for i in range(31)])
        self.assertAlmostEqual(one[15], -10 - 10.41, delta=0.01)      # one point of 11
        self.assertAlmostEqual(one[10], one[15])
        self.assertLess(one[9], -190)
        self.assertAlmostEqual(tc.smooth(f, [-30.0] * 31)[0], -30.0)

    def test_the_average_makes_no_limit_easier(self):
        # A width on a limit's wrong side stays there, whatever the average
        # added between the least and the most of tinysa_width_sim.py.
        for raw, added in ((545e3, 10e3), (545e3, 60e3), (555e3, 60e3)):
            w = {"least": raw + added - tc.WIDENS[1], "most": raw + added - tc.WIDENS[0]}
            self.assertEqual(w["least"] >= tc.BW_MIN, raw > 550e3)
            self.assertGreaterEqual(w["most"], raw)

    def test_harmonic_parts(self):
        def verdict(hit, with10, bg10=-81.0, limit=-81.0):
            return tc.harmonic(hit, limit, with10, bg10)[0]
        # Second order. Readings good to 1 dB show that 13 dB less can be real.
        self.assertEqual(verdict(-70.0, -80.0, -95.0), "PASS")
        self.assertEqual(verdict(-60.0, -70.0), "INVALID")
        self.assertEqual(verdict(-60.0, -60.0), "FAIL")       # it did not move
        self.assertEqual(verdict(-76.0, -74.8), "FAIL")       # itself and the background
        self.assertEqual(verdict(-76.0, -80.5), "INVALID")    # with 10 dB it is background
        self.assertEqual(verdict(-60.0, -66.0), "FAIL")       # a real one 8 dB lower beside it

    def test_seen_is_point_by_point(self):
        # A Wi-Fi line in both the trace and the background is not the source's.
        self.assertIsNone(tc.seen([-50, -91], [-52, -100]))
        self.assertEqual(tc.seen([-50, -90], [-52, -100]), (-90, 1))


class RunTest(unittest.TestCase):
    """Whole runs of the fake radio, judged."""

    def setUp(self):
        self.out = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.out)

    def trust(self, ble=670e3, nrf=470e3, **kw):
        world = tc.World()
        for k, v in kw.items():
            setattr(world, k, v)
        real = tc.FakeRadioTest.answer

        def answer(port, line):
            r = real(port, line)
            if line.startswith("data_rate"):
                world.width = ble if "ble" in line else nrf
            return r
        tc.FakeRadioTest.answer = answer
        try:
            measure(os.path.join(self.out, "trust"), "radio_test", world)
        finally:
            tc.FakeRadioTest.answer = real

    def module(self, name=RUN, kind="nrf-ble", ref=None, steps=None, **per):
        world = tc.World()
        sa, src = tc.fakes(kind, world)
        for k, v in per.items():
            if isinstance(v, dict):
                world.per.update({(k, pay): x for pay, x in v.items()})
            else:
                setattr(world, k, v)
        real, tc.fakes = tc.fakes, lambda *_: (sa, src)
        try:
            return measure(os.path.join(self.out, name), kind, world, ref, steps=steps)
        finally:
            tc.fakes = real

    def rows(self, expect=()):
        return {(r[1], r[2]): r[3:] for r in tc.judge(tc.load_all(self.out), expect)}

    def test_all_good(self):
        self.trust()
        self.module()
        rows = self.rows()
        self.assertEqual(rows[("radio_test", "-")][0], "PASS")
        self.assertEqual({v[0] for v in rows.values()}, {"PASS", "REPORTED"})
        for item in ("conv_rf57_prbs", "bw_rf2_prbs", "bw_rf80_hr", "edge_rf2_prbs",
                     "edge_rf80_hr", "harm_rf57_prbs_att0"):
            self.assertEqual(rows[(RUN, item)][0], "PASS", item)
        for item in ("bw_rf57_zero", "bw_rf57_ble", "psd_rf57_alt"):
            self.assertEqual(rows[(RUN, item)][0], "REPORTED", item)
        self.assertIn("not detected", rows[(RUN, "harm_rf57_prbs_att0")][1])

    def test_trust_limits(self):
        for kw, why in (({"ble": 470e3}, "ble_1: 4[0-9]{2} to"), ({"nrf": 580e3}, "not below 550"),
                        ({"ble": 560e3, "nrf": 510e3}, "times as wide"),
                        ({"loss": 82.0}, "above the background")):
            shutil.rmtree(os.path.join(self.out, "trust"), ignore_errors=True)
            self.trust(**kw)
            verdict, detail = self.rows()[("radio_test", "-")]
            self.assertEqual(verdict, "FAIL", detail)
            self.assertRegex(detail, why)

    def test_trust_repeats_and_centre(self):
        self.trust()
        d = os.path.join(self.out, "trust")
        t = tc.load_trace(os.path.join(d, "trust_ble_2.csv"))
        mid = 2457e6
        tc.save_trace(os.path.join(d, "trust_ble_2.csv"),
                      [mid + (f - mid) * 1.1 + 150e3 for f in t["f"]], t["dbm"], t["meta"])
        detail = self.rows()[("radio_test", "-")][1]
        self.assertIn("repeats within", detail)
        self.assertRegex(detail, r"centre 1[45]\d kHz off")

    def test_no_trust_no_bandwidth(self):
        self.module()
        rows = self.rows()
        self.assertEqual(rows[("radio_test", "-")][0], "MISSING")
        self.assertEqual({v[0] for k, v in rows.items() if k[1].startswith("bw_rf")}, {"REJECTED"})
        self.assertEqual(rows[(RUN, "edge_rf2_hr")][0], "PASS")

    def test_bandwidth_limits(self):
        self.trust()
        self.module(width={"prbs": 540e3, "hr": 610e3, "zero": 480e3, "alt": 520e3, "ble": 750e3})
        rows = self.rows()
        self.assertEqual(rows[(RUN, "bw_rf57_prbs")][0], "FAIL")
        self.assertIn("below 550", rows[(RUN, "bw_rf57_prbs")][1])
        self.assertEqual(rows[(RUN, "bw_rf57_hr")][0], "FAIL")
        self.assertNotIn("below 550", rows[(RUN, "bw_rf57_hr")][1])
        self.assertIn("not within 15 %", rows[(RUN, "bw_rf57_hr")][1])
        self.assertEqual(rows[(RUN, "bw_rf57_zero")][0], "OWNER")
        self.assertEqual(rows[(RUN, "bw_rf57_alt")][0], "REPORTED")

    def test_density_edges_and_harmonic(self):
        self.trust()
        self.module(gain={"zero": 4.0, "ones": 2.0}, skirt={"prbs": -40.0, "hr": -15.0},
                    harmonic={"ble": -45.0, "prbs": -42.0, "hr": -46.0})
        rows = self.rows()
        self.assertEqual(rows[(RUN, "psd_rf57_zero")][0], "OWNER")
        self.assertEqual(rows[(RUN, "psd_rf57_ones")][0], "REPORTED")
        self.assertIn("more than 2 dB worse", rows[(RUN, "edge_rf2_prbs")][1])
        self.assertIn("not 20 dB down", rows[(RUN, "edge_rf80_hr")][1])
        self.assertEqual(rows[(RUN, "edge_rf2_ble")][0], "PASS")
        self.assertEqual(rows[(RUN, "harm_rf57_prbs_att0")][0], "FAIL")
        self.assertEqual(rows[(RUN, "harm_rf57_hr_att0")][0], "PASS")

    def test_a_harmonic_made_in_the_analyser(self):
        self.trust()
        # 10 dB over what the reference shows, nearly all of it second order.
        self.module(mixer={"prbs": -2.0, "hr": -2.0}, harmonic={"ble": -40.0, "prbs": -45.0, "hr": -36.0})
        rows = self.rows()
        verdict, detail = rows[(RUN, "harm_rf57_prbs_att0")]
        self.assertEqual(verdict, "PASS", detail)
        self.assertIn("made in the analyser", detail)
        # And with a real one 4 dB worse beside it: it must not pass.
        self.assertNotEqual(rows[(RUN, "harm_rf57_hr_att0")][0], "PASS", rows)

    def test_too_weak_is_no_result(self):
        self.trust()
        self.module(loss=81.0)
        rows = self.rows()
        self.assertEqual(rows[(RUN, "bw_rf57_prbs")][0], "INVALID")
        self.assertEqual(rows[(RUN, "edge_rf2_prbs")][0], "INVALID")
        # Not seen at all: it ends there, and does not say to move it closer.
        with self.assertRaisesRegex(tc.Stop, "Do NOT move it closer"):
            self.module("weak_0dBm", loss=100.0)

    def test_the_narrow_build_is_shown_not_judged(self):
        self.trust()
        self.module()
        self.module("n_0dBm", "nrf-narrow", RUN)
        rows = {k[1]: v for k, v in self.rows().items() if k[0] == "n_0dBm"}
        self.assertEqual({v[0] for v in rows.values()}, {"PASS", "REPORTED"})
        self.assertRegex(rows["bw_rf57_prbs"][1], r"width 4\d\d to 4\d\d kHz.* 0\.6\d to 0\.\d+ of the BLE")
        self.assertIn("another session", rows["psd_rf57_prbs"][1])
        shutil.rmtree(os.path.join(self.out, RUN))
        self.assertIn("MISSING", {v[0] for k, v in self.rows().items() if k[0] == "n_0dBm"})

    def test_missing_is_said(self):
        self.trust()
        self.module()
        os.remove(os.path.join(self.out, RUN, "bw_rf2_ble.csv"))
        os.remove(os.path.join(self.out, RUN, "harm_rf57_hr_att10.csv"))
        rows = self.rows(["pb03f_0dBm"])
        for key in ((RUN, "bw_rf2_ble"), (RUN, "bw_rf2_prbs"), (RUN, "harm_rf57_hr_att10"),
                    ("pb03f_0dBm", "-")):
            self.assertEqual(rows[key][0], "MISSING", key)
        self.assertNotIn((RUN, "harm_rf57_hr_att0"), rows)

    def test_resume_measures_whole_comparisons(self):
        d = os.path.join(self.out, RUN)
        measure(d)
        os.remove(os.path.join(d, "bw_rf80_hr.csv"))
        before = {n: os.stat(os.path.join(d, n)).st_mtime_ns for n in os.listdir(d)}
        said = []
        _, src = measure(d, say=said.append)
        self.assertEqual([x[4:] for x in src.lines if x.startswith("pay")], list(tc.PAYLOADS))
        changed = {n for n in os.listdir(d)
                   if before.get(n) != os.stat(os.path.join(d, n)).st_mtime_ns}
        # Its own background, taken again beside it; the old one stays.
        self.assertEqual(changed, {"bw_rf80_%s.csv" % p for p in tc.PAYLOADS} |
                         {"bg_bw_2478_2482_100k_0dB_2.csv", "run.json"})
        self.assertEqual(tc.load_trace(os.path.join(d, "bw_rf80_hr.csv"))["meta"]["bg"],
                         "bg_bw_2478_2482_100k_0dB_2.csv")
        self.assertRegex("\n".join(said), r"43 of 49 traces are there already\n6 traces to measure, "
                                          r"about 1 minutes")
        _, src = measure(d)
        self.assertNotIn("start", src.lines)
        with self.assertRaisesRegex(tc.Stop, "holds nrf-ble"):
            measure(d, "pb03f")

    def test_a_comparison_across_sessions_is_refused(self):
        self.trust()
        self.module()
        d = os.path.join(self.out, RUN)
        t = tc.load_trace(os.path.join(d, "psd_rf57_ble.csv"))
        tc.save_trace(os.path.join(d, "psd_rf57_ble.csv"), t["f"], t["dbm"],
                      dict(t["meta"], session="other"))
        rows = self.rows()
        self.assertEqual(rows[(RUN, "psd_rf57_prbs")][0], "INVALID")
        self.assertIn("another session", rows[(RUN, "psd_rf57_prbs")][1])
        self.assertEqual(rows[(RUN, "bw_rf57_prbs")][0], "PASS")

    def test_another_image_needs_another_directory(self):
        d, f = os.path.join(self.out, RUN), os.path.join(self.out, "a.uf2")
        with open(f, "wb") as h:
            h.write(b"one")
        steps = [s for s in tc.steps_for(("ble",), 2) if s.unit == "psd"]
        measure(d, steps=steps, image=tc.image_of(f))
        with open(os.path.join(d, "run.json"), encoding="utf-8") as h:
            self.assertRegex(h.read(), '"file": "a.uf2",\\s+"sha256": "7692c3ad')
        with open(f, "wb") as h:
            h.write(b"two")
        with self.assertRaisesRegex(tc.Stop, "another image"):
            measure(d, steps=steps, image=tc.image_of(f))

    def test_report(self):
        self.trust()
        self.module()
        drawn = []

        def png(path, title, traces):
            drawn.append(os.path.basename(path))
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(tc.report(self.out, [RUN], png), 0)
            self.assertEqual(tc.report(self.out, ["pb03f_0dBm"], png), 1)
        self.module("zero_0dBm", gain={"zero": 5.0})
        with contextlib.redirect_stdout(io.StringIO()) as said:
            self.assertEqual(tc.report(self.out, [], png), 2)
        self.assertIn("RESULT passed, but the owner must look at OWNER 1", said.getvalue())
        self.assertEqual(set(drawn), {p[0] + ".png" for p in tc.PLOTS})

        def broken(*_):
            raise ImportError("No module named 'matplotlib'")
        with contextlib.redirect_stdout(io.StringIO()):
            with self.assertRaisesRegex(tc.Stop, "NO PLOTS.*matplotlib"):
                tc.report(self.out, [], broken)
        self.assertTrue(os.path.exists(os.path.join(self.out, "summary.csv")))

    def test_command_line(self):
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(tc.main(["measure", "--simulate", "--source", "pb03f", "--name", "p",
                                      "--dbm", "5", "--groups", "psd", "--out", self.out]), 0)
        self.assertTrue(os.path.exists(os.path.join(self.out, "p_5dBm", "psd_rf57_ble.csv")))
        for bad in (["measure", "--simulate", "--source", "nrf-narrow", "--name", "n",
                     "--out", self.out], ["trust", "--simulate", "--source", "pb03f",
                                          "--out", self.out], ["measure", "--source", "pb03f"],
                    ["measure", "--source", "pb03f:COM18", "--sa", "COM19", "--name", "p",
                     "--out", self.out]):                             # no --image
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                tc.main(bad)


class BurstTest(unittest.TestCase):
    """Bursts as the sources send them, read as the analyser reads them, through
    the command line alone. Each of these fails with the tool as it was at
    89eaf0e4, given these fakes."""

    def setUp(self):
        self.out = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.out)

    def main(self, *args, world=None, deaf=(), gaps=True):
        """(exit code, what it printed, the world) of one command. gaps=False: a
        source that is on all the time, so that spur removal hides nothing."""
        world = world or tc.World()
        real = tc.fakes

        def fakes(kind, _=None):
            sa, src = real(kind, world)
            sa.deaf = deaf
            if not gaps:
                world.period = world.airtime
            return sa, src
        tc.fakes = fakes
        try:
            with contextlib.redirect_stdout(io.StringIO()) as said:
                try:
                    rc = tc.main(list(args) + ["--simulate"])
                except tc.Stop as e:
                    rc = "STOPPED"
                    print(e)
        finally:
            tc.fakes = real
        return rc, said.getvalue(), world

    def rows(self):
        with contextlib.redirect_stdout(io.StringIO()):
            tc.report(self.out, [], lambda *_: None)
        with open(os.path.join(self.out, "summary.csv"), encoding="utf-8", newline="") as f:
            return {r["item"]: r["verdict"] for r in csv.DictReader(f)}

    def test_place_sees_bursts(self):
        for kind in ("pb03f", "nrf-ble"):
            for loss, want in ((15.0, "TOO STRONG|too strong"), (28.0, "good"),
                               (50.0, "too weak")):
                world = tc.World()
                world.loss = loss
                _, said, _ = self.main("place", "--source", kind, world=world)
                self.assertRegex(said, want, (kind, loss))

    def test_place_never_says_closer_when_bursts_may_be_missed(self):
        # A strong source, and an analyser that keeps the lower of two readings
        # whatever it is told: it ends before the source is switched on.
        world = tc.World()
        world.loss = 15.0
        on = []
        real = tc.FakePb03f.answer

        def answer(port, line):
            on.append(line.startswith("T "))
            return real(port, line)
        tc.FakePb03f.answer = answer
        try:
            rc, said, _ = self.main("place", "--source", "pb03f", world=world, deaf=("spur off",))
        finally:
            tc.FakePb03f.answer = real
        self.assertEqual(rc, "STOPPED", said)
        self.assertIn("spur removal may still be on", said)
        self.assertNotIn("closer", said)
        self.assertFalse(any(on))
        # A source that is on far less than it says.
        real = tc.FakePb03f.__init__

        def init(port, world):
            real(port, world)
            world.airtime /= 4
        tc.FakePb03f.__init__ = init
        try:
            rc, said, _ = self.main("place", "--source", "pb03f")
        finally:
            tc.FakePb03f.__init__ = real
        self.assertEqual(rc, 1)
        self.assertRegex(said, "CANNOT TELL.*Do NOT move it closer")

    def test_trust_repeats(self):
        for seed in (1, 2):
            shutil.rmtree(os.path.join(self.out, "trust"), ignore_errors=True)
            self.main("trust", "--source", "radio_test", "--out", self.out, world=tc.World(seed))
            self.assertEqual(self.rows()["-"], "PASS", seed)

    def test_too_few_sweeps_judge_no_bandwidth(self):
        self.main("trust", "--source", "radio_test", "--out", self.out,
                  world=steady(tc.World()))
        go = ("measure", "--source", "pb03f", "--name", "m", "--groups", "conv,bw", "--out", self.out)
        self.main(*go, "--sweeps", "20", gaps=False)
        d = os.path.join(self.out, "m_0dBm")
        for name in os.listdir(d):
            if "_half" in name:          # as if twice the sweeps added 1 dB
                t = tc.load_trace(os.path.join(d, name))
                tc.save_trace(os.path.join(d, name), t["f"], [v - 1.0 for v in t["dbm"]], t["meta"])
        rows = self.rows()
        self.assertNotEqual(rows["conv_rf57_prbs"], "PASS")
        self.assertNotIn("PASS", {v for k, v in rows.items() if k.startswith("bw_")})
        # More sweeps, the same command: it measures again.
        self.main(*go, "--sweeps", "30", gaps=False)
        rows = self.rows()
        self.assertEqual(rows["conv_rf57_prbs"], "PASS")
        self.assertEqual({rows["bw_rf%d_%s" % (rf, p)] for rf in (2, 57, 80) for p in tc.JUDGED},
                         {"PASS"})
        self.assertEqual(tc.load_trace(os.path.join(d, "bw_rf2_hr.csv"))["meta"]["sweeps"], 30)

    def test_harmonics_near_the_raised_noise(self):
        # Second order in the analyser at -76 and -80 dBm, nothing in the
        # reference: 10 dB of attenuation hides it, and proves nothing.
        for mixer in (-20.0, -24.0):
            world = tc.World()
            world.per = {("mixer", "prbs"): mixer, ("harmonic", "hr"): -38.0}
            name = "m%d" % -mixer
            self.main("measure", "--source", "nrf-ble", "--name", name, "--groups", "harm",
                      "--out", self.out, world=world, gaps=False)
            rows = self.rows()
            self.assertNotEqual(rows["harm_rf57_prbs_att0"], "FAIL")
            self.assertEqual(rows["harm_rf57_hr_att0"], "FAIL")      # a real one at -66 dBm
            shutil.rmtree(os.path.join(self.out, name + "_0dBm"))

    def test_resume_after_the_source_was_moved(self):
        go = ("measure", "--source", "nrf-ble", "--name", "m", "--groups", "psd", "--out", self.out)
        self.main(*go)
        d = os.path.join(self.out, "m_0dBm")
        os.remove(os.path.join(d, "psd_rf57_prbs.csv"))
        world = tc.World()
        world.loss -= 6.0
        self.main(*go, world=world)
        peak = {p: max(tc.load_trace(os.path.join(d, "psd_rf57_%s.csv" % p))["dbm"])
                for p in ("ble", "prbs")}
        self.assertAlmostEqual(peak["ble"], peak["prbs"], delta=2.0)

    def test_the_band_edge_itself_is_swept(self):
        self.main("measure", "--source", "nrf-ble", "--name", "m", "--groups", "edge",
                  "--out", self.out)
        d = os.path.join(self.out, "m_0dBm")
        f = tc.load_trace(os.path.join(d, "edge_rf2_prbs.csv"))["f"]
        self.assertAlmostEqual(f[-1], 2400e6, delta=450)
        self.assertEqual(tc.load_trace(os.path.join(d, "edge_rf80_prbs.csv"))["f"][0], 2483.5e6)


if __name__ == "__main__":
    unittest.main()
