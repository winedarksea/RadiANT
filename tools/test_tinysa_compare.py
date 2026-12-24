# SPDX-License-Identifier: Apache-2.0
"""tinysa_compare.py against fakes at the serial port: no analyser, no radio.

The analyser fake answers its queries with what the real one said on
2026-12-24 (tc.RECORDED). What was not recorded, and so follows the firmware
source instead: the empty reply to a setting, and scanraw's bytes.
"""
import contextlib
import io
import os
import re
import shutil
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


def measure(d, kind="nrf-ble", world=None, ref=None, sweeps=1, redo=False, steps=None):
    """A whole session into d; returns the two fake ports."""
    sa_port, src_port = tc.fakes(kind, world)

    def work(sa, src):
        os.makedirs(d, exist_ok=True)
        tc.note_run(d, kind, ref, 0, sa)
        todo = steps or (tc.trust_steps(sweeps) if kind == "radio_test"
                         else tc.steps_for(src.payloads, sweeps))
        tc.run_steps(sa, src, todo, d, 0, redo, quiet)
        return 0
    assert tc.session(sa_port, src_port, kind, work) == 0
    return sa_port, src_port


class AnalyserTest(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.d)

    def test_every_command_of_a_session(self):
        one = [s for s in tc.steps_for(("ble", "prbs"), 1) if s.name in (
            "bw_rf57_prbs", "psd_rf57_prbs", "harm_rf57_prbs_att10")]
        sa, src = measure(self.d, steps=one)
        self.assertEqual(sa.lines[:10], ["", "version", "vbat", "status", "sweep", "rbw",
                                         "attenuate", "pause", "ultra on", "lna off"])
        self.assertEqual(sa.lines[10:18], [
            "rbw 100", "rbw", "attenuate 0", "attenuate",
            "scanraw 2455000000 2459000000 450",      # background
            "scanraw 2400000000 2483500000 450",      # the check before the source is near
            "scanraw 2455000000 2459000000 450", "rbw 3"])
        self.assertEqual(sa.lines[-5:], ["", "attenuate 0", "rbw auto",
                                         "sweep 0 5500000000 450", "resume"])
        self.assertIn("attenuate 10", sa.lines)
        self.assertIn("scanraw 4909000000 4919000000 450", sa.lines)
        known = re.compile(r"|version|vbat|status|sweep( 0 5500000000 450)?|pause|resume|ultra on|"
                           r"lna off|rbw( 3| 100| auto)?|attenuate( 0| 10)?|scanraw \d+ \d+ 450")
        for line in sa.lines:
            self.assertRegex(line, known.pattern + r"\Z")
        self.assertEqual(src.lines[-1], "stop")

    def test_refuses_what_could_harm(self):
        sa_port, _ = tc.fakes("nrf-ble")
        sa = tc.TinySA(sa_port)
        n = len(sa_port.lines)
        for line in ("output on", "mode low output", "mode high input", "saveconfig", "clearconfig",
                     "correction low 0 0 0", "level -10", "leveloffset low 1", "levelchange 1",
                     "lna on", "lna2 1", "ultra off", "ultra auto", "attenuate 31", "rbw 850",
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
        # The firmware steps by span / points: the last point is not the end.
        self.assertEqual((f[0], f[1], f[-1]), (2400e6, 2400.1e6, 2444.9e6))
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
        self.assertEqual(sa.lines[-4:], list(tc.TinySA.RESTORE))
        self.assertFalse(world.on)

    def test_too_strong_stops_and_restores(self):
        world = tc.World()
        world.loss = 5.0
        sa, src = tc.fakes("nrf-ble", world)
        with self.assertRaisesRegex(tc.Stop, "move the source away"):
            tc.session(sa, src, "nrf-ble", lambda a, s: tc.place(a, s, "prbs", 0))
        self.assert_restored(sa, world)
        # Found by the wide check, before any other sweep.
        self.assertEqual([x for x in sa.lines if x.startswith("scanraw")],
                         ["scanraw 2400000000 2483500000 450"])

    def test_interrupted_sweep_is_drained_and_restored(self):
        world = tc.World()
        sa, src = tc.fakes("nrf-ble", world)
        real = sa.read

        def read(n=1):
            if sa.lines and sa.lines[-1].startswith("scanraw") and not hasattr(sa, "hit"):
                sa.hit = True
                raise KeyboardInterrupt
            return real(n)
        sa.read = read
        with self.assertRaises(KeyboardInterrupt):
            tc.session(sa, src, "nrf-ble", lambda a, s: tc.place(a, s, "prbs", 0))
        self.assert_restored(sa, world)

    def test_restore_goes_on_after_a_failure(self):
        sa_port, src = tc.fakes("nrf-ble")
        real = sa_port.answer
        sa_port.answer = lambda line: (b"attenuate 0\r\nusage: x\r\nch> " if line == "attenuate 0"
                                       else real(line))
        with contextlib.redirect_stderr(io.StringIO()) as err:
            rc = tc.session(sa_port, src, "nrf-ble", lambda a, s: 0)
        self.assertEqual(rc, True)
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
        for port_kind, asked in (("nrf-ble", "nrf-narrow"), ("nrf-narrow", "nrf-ble")):
            with self.assertRaisesRegex(tc.Stop, "rebuild with CONFIG_RADIANT_NRF_TX_BLE_1MBIT="):
                tc.SOURCES[asked](tc.fakes(port_kind)[1])
        # The narrow build has no BLE reference: `pay` refuses, `stats` shows it.
        s = tc.SOURCES["nrf-narrow"](tc.fakes("nrf-narrow")[1])
        self.assertNotIn("ble", s.payloads)
        with self.assertRaises(tc.Stop):
            s.start(57, "ble", 0)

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

    def test_a_silent_transmitter_is_noticed(self):
        _, port = tc.fakes("nrf-ble")
        s = tc.SOURCES["nrf-ble"](port)
        s.start(57, "prbs", 0)
        real = port.answer
        port.answer = lambda line: real(line).replace(b"2985 frames/s", b"3 frames/s")
        with self.assertRaisesRegex(tc.Stop, "hardly transmitting"):
            s.status()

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
            world.on, world.width = True, want
            f = [2455e6 + 8888 * i for i in range(450)]
            w = tc.width_at(f, world.sweep(f, 100, 0))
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
        t = {"f": [0, 1, 2, 3, 4], "dbm": [-90, -60, -50, -60, -90], "bg": [-95, -95, -69, -95, -95]}
        self.assertIn("19.0 dB above", tc.lobe(t)[1])
        t["bg"][2] = -70
        self.assertIsNone(tc.lobe(t)[1])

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

    def module(self, name=RUN, kind="nrf-ble", ref=None, **per):
        world = tc.World()
        sa, src = tc.fakes(kind, world)
        for k, v in per.items():
            if isinstance(v, dict):
                world.per.update({(k, pay): x for pay, x in v.items()})
            else:
                setattr(world, k, v)
        real, tc.fakes = tc.fakes, lambda *_: (sa, src)
        try:
            return measure(os.path.join(self.out, name), kind, world, ref)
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
        for kw, why in (({"ble": 470e3}, "ble_1: 4[67]"), ({"nrf": 580e3}, "not below 550"),
                        ({"ble": 560e3, "nrf": 520e3}, "times as wide"),
                        ({"loss": 90.0}, "above the background")):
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
        self.module(width={"prbs": 540e3, "hr": 560e3, "zero": 480e3, "alt": 520e3})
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
        self.module(mixer={"prbs": -10.0})       # -66 dBm, and nothing in the reference
        verdict, detail = self.rows()[(RUN, "harm_rf57_prbs_att0")]
        self.assertEqual(verdict, "PASS", detail)
        self.assertIn("made in the analyser", detail)

    def test_too_weak_is_no_result(self):
        self.trust()
        self.module(loss=95.0)
        rows = self.rows()
        self.assertEqual(rows[(RUN, "bw_rf57_prbs")][0], "INVALID")
        self.assertEqual(rows[(RUN, "edge_rf2_prbs")][0], "INVALID")
        self.assertEqual(rows[(RUN, "psd_rf57_prbs")][0], "INVALID")

    def test_the_narrow_build_is_shown_not_judged(self):
        self.trust()
        self.module()
        self.module("n_0dBm", "nrf-narrow", RUN)
        rows = {k[1]: v for k, v in self.rows().items() if k[0] == "n_0dBm"}
        self.assertEqual({v[0] for v in rows.values()}, {"PASS", "REPORTED"})
        self.assertRegex(rows["bw_rf57_prbs"][1], r"width 4[67]\d kHz.*0.70 of the BLE")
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

    def test_resume_measures_only_what_is_missing(self):
        d = os.path.join(self.out, RUN)
        measure(d)
        os.remove(os.path.join(d, "bw_rf80_hr.csv"))
        before = {n: os.stat(os.path.join(d, n)).st_mtime_ns for n in os.listdir(d)}
        _, src = measure(d)
        self.assertEqual([x for x in src.lines if x.startswith("pay")], ["pay hr"])
        changed = {n for n in os.listdir(d)
                   if before.get(n) != os.stat(os.path.join(d, n)).st_mtime_ns}
        # Its own background, taken again beside it; the old one stays.
        self.assertEqual(changed, {"bw_rf80_hr.csv", "bg_bw_2478_2482_100k_0dB_2.csv", "run.json"})
        self.assertEqual(tc.load_trace(os.path.join(d, "bw_rf80_hr.csv"))["meta"]["bg"],
                         "bg_bw_2478_2482_100k_0dB_2.csv")
        with self.assertRaisesRegex(tc.Stop, "holds nrf-ble"):
            measure(d, "pb03f")

    def test_report(self):
        self.trust()
        self.module()
        drawn = []

        def png(path, title, traces):
            drawn.append(os.path.basename(path))
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(tc.report(self.out, [RUN], png), 0)
            self.assertEqual(tc.report(self.out, ["pb03f_0dBm"], png), 1)
        self.assertEqual(set(drawn), {p[0] + ".png" for p in tc.PLOTS})

        def broken(*_):
            raise ImportError("No module named 'matplotlib'")
        with contextlib.redirect_stdout(io.StringIO()):
            with self.assertRaisesRegex(tc.Stop, "NO PLOTS.*matplotlib"):
                tc.report(self.out, [], broken)
        self.assertTrue(os.path.exists(os.path.join(self.out, "summary.csv")))

    def test_command_line(self):
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(tc.main(["place", "--simulate", "--source", "radio_test"]), 0)
            self.assertEqual(tc.main(["measure", "--simulate", "--source", "pb03f", "--name", "p",
                                      "--dbm", "5", "--groups", "psd", "--out", self.out]), 0)
        self.assertTrue(os.path.exists(os.path.join(self.out, "p_5dBm", "psd_rf57_ble.csv")))
        for bad in (["measure", "--simulate", "--source", "nrf-narrow", "--name", "n",
                     "--out", self.out], ["trust", "--simulate", "--source", "pb03f",
                                          "--out", self.out], ["measure", "--source", "pb03f"]):
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                tc.main(bad)


if __name__ == "__main__":
    unittest.main()
