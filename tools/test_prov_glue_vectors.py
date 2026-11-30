# SPDX-License-Identifier: Apache-2.0
"""radiant/tests/src/prov_glue_vectors.h is what tools/gen_prov_glue_vectors.py
renders from the frozen set 1 (provenance package 6b): a stale header would
replay vectors that are no longer the frozen ones."""

import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import gen_prov_glue_vectors as gen  # noqa: E402


class GeneratedHeaderIsCurrent(unittest.TestCase):
    def test_header_matches_the_frozen_vectors(self):
        with open(gen.OUT, encoding="utf-8", newline="") as f:
            have = f.read().replace("\r\n", "\n")
        self.assertEqual(have, gen.render(),
                         "run tools/gen_prov_glue_vectors.py")

    def test_every_latch_scenario_and_energy_case_is_replayed(self):
        text = gen.render()
        for sc in gen.load("latch.json")["scenarios"]:
            self.assertIn('.name = "%s"' % sc["name"], text)
        for case in gen.load("energy.json")["cases"]:
            self.assertIn('.name = "%s"' % case["name"], text)


if __name__ == "__main__":
    unittest.main()
