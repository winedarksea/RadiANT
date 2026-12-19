#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""The multi-component pod's routing rule (tools/ec_reference.py
lever_route(), apps/remote/src/rm_multi.c rm_route_rule()).

    python -m unittest tools/test_lever_route.py

Hand cases from docs/radiant-shifting.md 3.6 (one route per control) and
the header apps/remote/tests/multi checks the C rule against being fresh.
"""

from __future__ import annotations

import importlib.util
import sys
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent


def _load(name):
    if name in sys.modules:
        return sys.modules[name]
    spec = importlib.util.spec_from_file_location(
        name, REPO / "tools" / ("%s.py" % name))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


R = _load("ec_reference")
G = _load("gen_lever_route_vectors")
GC, FRONT, UNK, NONE = R.GEAR_CHANGER, R.GC_FRONT, R.GC_UNKNOWN, R.ROUTE_NONE
DROPPER = 0x73


class LeverRoute(unittest.TestCase):
    def test_rear_and_front_split(self):
        types, gcs = [GC, GC], [0, FRONT]
        self.assertEqual(R.lever_route(0x10, types, gcs), 0)
        self.assertEqual(R.lever_route(0x11, types, gcs), 0)
        self.assertEqual(R.lever_route(0x15, types, gcs), 0)
        for fn in (0x12, 0x13, 0x14):
            self.assertEqual(R.lever_route(fn, types, gcs), 1)

    def test_front_paired_first(self):
        types, gcs = [GC, GC], [FRONT, 0]
        self.assertEqual(R.lever_route(0x12, types, gcs), 0)
        self.assertEqual(R.lever_route(0x10, types, gcs), 1)

    def test_type_unknown_takes_the_first(self):
        # before declaration 16 is heard both go to the first gear changer
        # (a primary forwards the front functions, 3.6)
        types, gcs = [GC, GC], [UNK, UNK]
        self.assertEqual(R.lever_route(0x12, types, gcs), 0)
        self.assertEqual(R.lever_route(0x10, types, gcs), 0)

    def test_lone_front(self):
        # a front alone takes the rear functions too: nowhere else to go
        self.assertEqual(R.lever_route(0x10, [0, GC], [UNK, FRONT]), 1)

    def test_generic_goes_past_gear_changers(self):
        types, gcs = [GC, DROPPER], [0, UNK]
        self.assertEqual(R.lever_route(0x09, types, gcs), 1)
        self.assertEqual(R.lever_route(0x10, types, gcs), 0)
        self.assertEqual(R.lever_route(0x09, [GC], [0]), NONE)

    def test_other_functions_take_the_first_pairing(self):
        self.assertEqual(R.lever_route(0x00, [0, DROPPER, GC], [UNK] * 3), 1)
        self.assertEqual(R.lever_route(0x01, [GC, DROPPER], [0, UNK]), 0)

    def test_empty_pod(self):
        for fn in G.FUNCTIONS:
            self.assertEqual(R.lever_route(fn, [0, 0], [UNK, UNK]), NONE)

    def test_one_route_only(self):
        # the rule answers one pairing (or none) for every vector
        for fn, types, gcs, route in G.vectors():
            self.assertTrue(route == NONE or 0 <= route < len(types))
            if route != NONE:
                self.assertNotEqual(types[route], 0)

    def test_header_fresh(self):
        self.assertEqual(G.main(["--check"]), 0)


if __name__ == "__main__":
    unittest.main()
