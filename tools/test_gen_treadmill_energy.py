#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Checks for tools/gen_treadmill_energy.py.

    C:\\ncs\\toolchains\\dcbdc366a1\\opt\\bin\\python.exe -m unittest tools\\test_gen_treadmill_energy.py

1. Each float model against the values and properties its paper states.
2. The tables, interpolated the way treadmill_energy.c interpolates them,
   against the float models over the machine range: within 1 %.
3. --check passes against the committed files.
"""

from __future__ import annotations

import math
import subprocess
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import gen_treadmill_energy as gen  # noqa: E402


def golden_min(fn, lo, hi, iters=200):
    phi = (math.sqrt(5) - 1) / 2
    a, b = lo, hi
    for _ in range(iters):
        c = b - phi * (b - a)
        d = a + phi * (b - a)
        if fn(c) < fn(d):
            b = d
        else:
            a = c
    return (a + b) / 2


class PaperValues(unittest.TestCase):
    def test_re3_vertical_km_example(self):
        # Preprint p. 11: S = 1.11 m/s, G = 0.52. Eq. 4 gives 24.13 W/kg.
        s, g_pct = 1.11, 52.0
        m = gen.re3_level(s) + s * gen.re3_grade_slope(g_pct)
        self.assertAlmostEqual(m, 24.13, delta=0.01)

    def test_htk_gives_the_other_printed_value(self):
        # Eq. 5 (HTK) at the same point gives 25.51, the value the preprint's
        # text attributes to RE3: the labels are swapped there, not Eq. 4.
        s, g = 1.11, 0.52
        sin_t = math.sin(math.atan(g))
        m = 1.44 + s * (2.01 + 1.74 * math.exp(-18.24 * sin_t) + 9.81 / 0.23 * sin_t)
        self.assertAlmostEqual(m, 25.51, delta=0.01)

    def test_lcda_standing(self):
        self.assertAlmostEqual(gen.lcda_level(0.0), 1.44, places=9)

    def test_lcda_most_economical_speed(self):
        # Looney 2019 p. 1955: walking economy is maximised near 1.39 m/s.
        best = golden_min(lambda s: gen.lcda_level(s) / s, 0.3, 2.0)
        self.assertAlmostEqual(best, 1.39, delta=0.03)

    def test_grade_terms_vanish_where_the_papers_say(self):
        # Zero on the flat; back to the level value at -d (LCDA: -32 %)
        # and at -beta4 (RE3: 100 G = -43).
        for fn in (gen.lcda_grade_slope, gen.re3_grade_slope):
            self.assertEqual(fn(0.0), 0.0)
        self.assertAlmostEqual(gen.lcda_grade_slope(-32.0), 0.0, places=9)
        self.assertAlmostEqual(gen.re3_grade_slope(-43.0), 0.0, places=9)

    def test_re3_downhill_minimum(self):
        # Preprint p. 8: running Mdot is minimal between -10 and -20 % grade.
        for s in (2.5, 3.0, 3.5):
            g = golden_min(lambda gp: s * gen.re3_grade_slope(gp), -40.0, 0.0)
            self.assertTrue(-20.0 <= g <= -10.0, "%.2f m/s minimum at %.1f %%" % (s, g))

    def test_uphill_costs_more(self):
        for fn in (gen.lcda_grade_slope, gen.re3_grade_slope):
            self.assertGreater(fn(10.0), 0.0)
            self.assertGreater(fn(20.0), fn(10.0))

    def test_mifflin_textbook(self):
        # 80 kg, 180 cm, 30 y: 800 + 1125 - 150 + 5 = 1780 kcal/day (men);
        # 60 kg, 165 cm, 40 y: 600 + 1031.25 - 200 - 161 = 1270.25 (women).
        self.assertAlmostEqual(gen.mifflin_w(80, 180, 30, True), 1780 * 4184 / 86400, places=9)
        self.assertAlmostEqual(gen.mifflin_w(60, 165, 40, False), 1270.25 * 4184 / 86400,
                               places=9)

    def test_hws_is_a_plausible_neighbour_of_lcda(self):
        # Two independent level-walking fits for a 1.75 m adult at 1.3 m/s:
        # within 20 % of each other (HWS uses the default resting rate here).
        rest = gen.STAND_W_KG / gen.STAND_PER_REST
        hws = gen.HWS_REST_MULT * rest + gen.hws_speed_term(1.3, 1.75)
        self.assertLess(abs(hws - gen.lcda_level(1.3)) / gen.lcda_level(1.3), 0.20)

    def test_default_resting_matches_measured_supine(self):
        # Ludlow & Weyand 2017 measured 3.13 ml/kg/min supine = 1.05 W/kg.
        rest = gen.STAND_W_KG / gen.STAND_PER_REST
        self.assertAlmostEqual(rest, 3.13 * gen.J_PER_ML_O2 / 60.0, delta=0.03)


def interp(table, x, x0, step):
    i = (x - x0) // step
    if i >= len(table) - 1:
        return table[-1]
    frac = (x - x0) - i * step
    return table[i] + (table[i + 1] - table[i]) * frac / step


class TableAccuracy(unittest.TestCase):
    def test_walking_within_one_percent(self):
        wl = gen.walk_level_table()
        wg = gen.grade_table(gen.lcda_grade_slope, gen.WALK_GRADE_MIN_CENTI,
                             gen.WALK_GRADE_MAX_CENTI)
        worst = 0.0
        for v in range(200, gen.WALK_SPEED_MAX_MM_S + 1, 7):
            for g in range(gen.WALK_GRADE_MIN_CENTI, gen.WALK_GRADE_MAX_CENTI + 1, 13):
                ref = gen.lcda_level(v / 1000) + v / 1000 * gen.lcda_grade_slope(g / 100)
                got = (interp(wl, v, 0, gen.WALK_SPEED_STEP_MM_S)
                       + interp(wg, g, gen.WALK_GRADE_MIN_CENTI, gen.GRADE_STEP_CENTI)
                       * v / 1000) / 1000
                worst = max(worst, abs(got - ref) / ref)
        self.assertLess(worst, 0.01, "worst walking error %.3f %%" % (worst * 100))

    def test_running_within_one_percent(self):
        rg = gen.grade_table(gen.re3_grade_slope, gen.RUN_GRADE_MIN_CENTI,
                             gen.RUN_GRADE_MAX_CENTI)
        worst = 0.0
        for v in range(1500, gen.RUN_SPEED_MAX_MM_S + 1, 11):
            for g in range(gen.RUN_GRADE_MIN_CENTI, gen.RUN_GRADE_MAX_CENTI + 1, 13):
                ref = gen.re3_level(v / 1000) + v / 1000 * gen.re3_grade_slope(g / 100)
                got = gen.re3_level(v / 1000) + interp(
                    rg, g, gen.RUN_GRADE_MIN_CENTI, gen.GRADE_STEP_CENTI) * v / 1000 / 1000
                worst = max(worst, abs(got - ref) / ref)
        self.assertLess(worst, 0.01, "worst running error %.3f %%" % (worst * 100))


class Check(unittest.TestCase):
    def test_committed_files_are_current(self):
        script = Path(gen.__file__)
        r = subprocess.run([sys.executable, str(script), "--check"],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
