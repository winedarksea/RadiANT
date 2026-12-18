# SPDX-License-Identifier: Apache-2.0
"""tinysa_compare.py's analysis on synthetic spectra (--simulate): no analyser."""
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tinysa_compare as tc  # noqa: E402


class TinySACompareTest(unittest.TestCase):
    def test_width_of_a_known_lobe(self):
        sa = tc.SimSA()
        for src, want in (("ble", 670e3), ("nrf", 470e3)):
            sa.set_source(src)
            freqs, dbm = sa.scan(2455e6, 2459e6)
            w, fpk, _ = tc.width_at(freqs, dbm)
            self.assertAlmostEqual(w, want, delta=0.03 * want)
            self.assertAlmostEqual(fpk, 2457e6, delta=20e3)

    def test_trust_check(self):
        self.assertTrue(tc.trust_ok({"ble": 660e3, "nrf": 480e3})[0])
        ok, why = tc.trust_ok({"ble": 470e3, "nrf": 480e3})
        self.assertFalse(ok)
        self.assertIn("ble", why[0])
        self.assertFalse(tc.trust_ok({"nrf": 470e3})[0])

    def test_max_hold_keeps_the_highest(self):
        class Two:
            n = 0

            def scan(self, f0, f1):
                self.n += 1
                return [1, 2, 3], ([0, -50, 0] if self.n == 1 else [-50, 0, -50])
        self.assertEqual([0, 0, 0], tc.max_hold(Two(), 0, 1, 2)[1])

    def test_simulated_session_end_to_end(self):
        with tempfile.TemporaryDirectory() as d:
            ok, widths, summary = tc.run(tc.SimSA(), d, True, 2)
            self.assertTrue(ok)
            self.assertGreater(widths["radiant_ble"], widths["nrf"] * 1.3)
            for name in ("bw_ble.csv", "psd_nrf_prbs.csv", "edge_ble_rf80.csv",
                         "harm_nrf.csv", "summary.csv"):
                self.assertTrue(os.path.exists(os.path.join(d, name)), name)
            steps = {row[0] for row in summary}
            self.assertEqual({"bw", "trust", "psd", "edge", "harm"}, steps)


if __name__ == "__main__":
    unittest.main()
