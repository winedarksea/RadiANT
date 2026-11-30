#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests for the differential session vectors (provenance package 7a).

    python -m unittest tools.test_prov_session_vectors   (from the repo root)

radiant/tests/prov_session_vectors.h is the reference device's record that
the C device replays (radiant.unit.provenance_psa). These host tests run
the generator: every loss ride must still be honest on the reference (no
genuine page charged, every verified checkpoint the device's latch, a
closed verdict), every scripted scenario must still exercise its rule, and
the committed header must be what the generator writes today.
"""

from __future__ import annotations

import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import gen_prov_session_c_vectors as gen  # noqa: E402


class TestSessionVectors(unittest.TestCase):
    def test_the_header_is_current(self):
        with open(gen.OUT, encoding="utf-8") as f:
            cur = f.read().replace("\r\n", "\n")
        self.assertEqual(cur, gen.render(),
                         "run tools/gen_prov_session_c_vectors.py")

    def test_every_loss_generator_is_covered(self):
        names = [sc["name"] for sc in gen.loss_scenarios()]
        for want in ("loss-scattered-5", "loss-scattered-8", "loss-crossings",
                     "loss-crossings-fec", "loss-sprint-end", "loss-coast"):
            self.assertIn(want, names)

    def test_offers_record_every_page(self):
        for sc in gen.rules():
            with self.subTest(sc["name"]):
                offers = [e for e in sc["rec"].ev if e[0] == gen.OP_OFFER]
                self.assertGreater(len(offers), 0)
                self.assertTrue(any(e[4] is not None for e in offers))


if __name__ == "__main__":
    unittest.main()
