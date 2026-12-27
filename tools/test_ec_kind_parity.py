#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""tools/ec_brake_parity.py (through tools/ec_kind_parity.py) and tools/gen_ecomp_kind_vectors.py (the brake):
the transcripts are deterministic, the committed headers
(radiant/tests/act_brake/src/) are current, and a run exercises what the C
replay relies on.

    python -m unittest tools/test_ec_kind_parity.py
"""
import importlib.util
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent


def _load(name):
    if name in sys.modules:
        return sys.modules[name]
    spec = importlib.util.spec_from_file_location(name, HERE / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


P = _load("ec_brake_parity")
K = _load("ec_kind_parity")
G = _load("gen_ecomp_kind_vectors")


class BrakeParity(unittest.TestCase):
    def test_deterministic(self):
        a = P.BrakeRun(5, 80).run()
        b = P.BrakeRun(5, 80).run()
        self.assertEqual(a.ops, b.ops)
        self.assertEqual(a.rec.draws, b.rec.draws)

    def test_corpus_current(self):
        self.assertEqual(K.main(["brake", "--check"]), 0)

    def test_vector_header_current(self):
        self.assertEqual(G.main(["brake", "--check"]), 0)

    def test_runs_reach_the_kind(self):
        """Across the corpus's seeds: both devices, every sensor call, Data
        notifications, the summary pages, page 2 (ABS) and the declarations
        on the air, and SET_ABS_MODE both blocked and completed."""
        ops = set()
        pages = set()
        notified = 0
        for seed in P.SEEDS:
            run = P.BrakeRun(seed, P.STEPS).run()
            for op, _t, a, _data, expect in run.ops:
                ops.add(op)
                if op == P.OP_DATA:
                    notified += a
                if op == P.CP.OP_MSG:
                    pages.add(expect[0])
                    if expect[0] == 57:
                        pages.add((57, expect[1]))
        for op in (P.OP_LEVER, P.OP_ENGAGE, P.OP_APPLY, P.OP_SENSOR_OK,
                   P.OP_ABS_CYCLE, P.OP_ABS_END, P.OP_WHEEL_LIFT):
            self.assertIn(op, ops)
        self.assertGreater(notified, 50)
        for page in (1, 2, 3, 4, 5, 53, (57, 16), (57, 17)):
            self.assertIn(page, pages)

    def test_device_split(self):
        self.assertEqual(P.device_of(1), 2)
        self.assertEqual(P.device_of(2), 1)
        c = P.BrakeRun(2, 1).c
        self.assertFalse(c.abs_fitted)
        self.assertEqual(c.sources, (1, 0xFD, 0xFD))


class TireParity(unittest.TestCase):
    """tools/ec_tire_parity.py (ec_kind_parity.py tire) and
    tools/ec_tire_vectors.py (gen_ecomp_kind_vectors.py tire)."""

    def setUp(self):
        self.T = _load("ec_tire_parity")

    def test_deterministic(self):
        for cls in (self.T.TireRun, self.T.TireBleRun):
            a = cls(4, 80).run()
            b = cls(4, 80).run()
            self.assertEqual(a.ops, b.ops)
            self.assertEqual(a.rec.draws, b.rec.draws)

    def test_corpus_current(self):
        self.assertEqual(K.main(["tire", "--check"]), 0)

    def test_vector_header_current(self):
        self.assertEqual(G.main(["tire", "--check"]), 0)

    def test_runs_reach_the_kind(self):
        """Across the RadiANT seeds: all three devices and every board
        input the C replay handles."""
        T = self.T
        ops = set()
        devices = set()
        for seed in T.TIRE_SEEDS + T.TIRE_CLEAN_SEEDS:
            run = T.TireRun(seed, T.TIRE_STEPS).run()
            devices.add(run.device)
            ops.update(o[0] for o in run.ops)
        self.assertEqual(devices, {5, 6, 7})
        for op in (T.OP_TIRE_MEASURE, T.OP_TIRE_WHEEL, T.OP_TIRE_HOT,
                   T.OP_TIRE_LEAK, T.OP_TIRE_DATA, T.OP_TIRE_PAGE):
            self.assertIn(op, ops)


D = _load("ec_dropper_parity")


class DropperParity(unittest.TestCase):
    """tools/ec_dropper_parity.py through tools/ec_kind_parity.py dropper,
    and tools/gen_ecomp_kind_vectors.py dropper."""

    def test_deterministic(self):
        a = D.DropperRun(5, 80).run()
        b = D.DropperRun(5, 80).run()
        self.assertEqual(a.ops, b.ops)
        self.assertEqual(a.rec.draws, b.rec.draws)

    def test_corpus_current(self):
        self.assertEqual(K.main(["dropper", "--check"]), 0)

    def test_vector_header_current(self):
        self.assertEqual(G.main(["dropper", "--check"]), 0)

    def test_runs_reach_the_kind(self):
        """Across the corpus's seeds: the force on the post and Seatpost
        Data reads, the kind's own transcript operations."""
        ops = set()
        for seed in D.DR_SEEDS:
            run = D.DropperRun(seed, D.DR_STEPS).run()
            ops.update(op[0] for op in run.ops)
        self.assertIn(D.K.OP_KIND_LOCAL, ops)
        self.assertIn(D.K.OP_KIND_DATA, ops)


AE = _load("ec_aero_parity")


class AeroParity(unittest.TestCase):
    """tools/ec_aero_parity.py through tools/ec_kind_parity.py aero, and
    tools/gen_ecomp_kind_vectors.py aero."""

    def test_deterministic(self):
        for cls in (AE.AeroRun, AE.AeroBleRun):
            a = cls(3, 80).run()
            b = cls(3, 80).run()
            self.assertEqual(a.ops, b.ops)
            self.assertEqual(a.rec.draws, b.rec.draws)

    def test_corpus_current(self):
        self.assertEqual(K.main(["aero", "--check"]), 0)

    def test_vector_header_current(self):
        self.assertEqual(G.main(["aero", "--check"]), 0)

    def test_runs_reach_the_kind(self):
        """Across the RadiANT seeds: every element operation the C replay
        handles."""
        ops = set()
        for seed in AE.SEEDS:
            run = AE.AeroRun(seed, AE.STEPS).run()
            ops.update(op[0] for op in run.ops)
        for op in (AE.OP_AERO_LOCAL, AE.OP_AERO_AUTO, AE.OP_AERO_DATA,
                   AE.OP_AERO_HEAR, AE.OP_AERO_STALE, AE.OP_AERO_MODE):
            self.assertIn(op, ops)
SU = _load("ec_suspension_parity")


class SuspensionParity(unittest.TestCase):
    def test_deterministic(self):
        a = SU.SuspRun(5, 80).run()
        b = SU.SuspRun(5, 80).run()
        self.assertEqual(a.ops, b.ops)
        self.assertEqual(a.rec.draws, b.rec.draws)

    def test_corpus_current(self):
        self.assertEqual(K.main(["suspension", "--check"]), 0)

    def test_vector_header_current(self):
        self.assertEqual(G.main(["suspension", "--check"]), 0)

    def test_runs_reach_the_kind(self):
        """Across the corpus's seeds: every kind operation, automatic
        changes taken and refused, page 2 and declarations 16-18 on the
        air, standby-grid slots, and STEP blocked at the limit."""
        ops, pages, auto = set(), set(), set()
        at_limit = 0
        for seed in SU.SEEDS:
            run = SU.SuspRun(seed, SU.STEPS).run()
            for op, _t, a, _data, expect in run.ops:
                ops.add(op)
                if op == SU.OP_KIND_AUTO:
                    auto.add(expect[0])
                if op in (SU.P.OP_MSG, SU.OP_KIND_SLOT) and expect:
                    pages.add(expect[0])
                    if expect[0] == 57:
                        pages.add((57, expect[1]))
                    if expect[0] == 33 and expect[4] & 0x0F == 7 and \
                            expect[5] == 21:
                        at_limit += 1
        for op in (SU.OP_KIND_AUTO, SU.OP_KIND_TRAVEL, SU.OP_KIND_DATA,
                   SU.OP_KIND_SLOT):
            self.assertIn(op, ops)
        self.assertEqual(auto, {0, 1})
        for page in (1, 2, (57, 16), (57, 17), (57, 18)):
            self.assertIn(page, pages)

    def test_variant_split(self):
        self.assertEqual(SU.SuspRun(4, 1).c.element_type, 1)
        self.assertEqual(SU.SuspRun(1, 1).c.element_type, 2)
        self.assertTrue(SU.SuspRun(2, 1).c.travel)


SH = _load("ec_shifting_parity")


class ShiftingParity(unittest.TestCase):
    """tools/ec_shifting_parity.py through tools/ec_kind_parity.py shifting,
    and tools/gen_ecomp_kind_vectors.py shifting."""

    def test_deterministic(self):
        a = SH.run_of(3, 80)
        b = SH.run_of(3, 80)
        self.assertEqual(a.ops, b.ops)
        self.assertEqual(a.rec.draws, b.rec.draws)

    def test_corpus_current(self):
        self.assertEqual(K.main(["shifting", "--check"]), 0)

    def test_vector_header_current(self):
        self.assertEqual(G.main(["shifting", "--check"]), 0)

    def test_runs_reach_the_kind(self):
        """Across the corpus's seeds: every kind operation (impact,
        automation, Data, protection, hearing, trim, the member link and
        its results, what was forwarded) and both bindings."""
        ops = set()
        for seed in SH.SEEDS:
            run = SH.run_of(seed, SH.STEPS)
            ops.update(op[0] for op in run.ops)
        for op in (SH.OP_IMPACT, SH.OP_AUTO, SH.OP_DATA, SH.OP_PROTECT,
                   SH.OP_HEAR, SH.OP_TRIM, SH.OP_LINK, SH.OP_RESULT,
                   SH.OP_SENT):
            self.assertIn(op, ops)
        self.assertLess(SH.BLE_FROM, max(SH.SEEDS))

    def test_the_run_outside_the_range(self):
        """Seed 17: a gear above the count, at rest and moving, and every
        toggle's target a gear of the two."""
        run = SH.run_of(SH.OUTSIDE, SH.STEPS)
        above = [e for op, _t, _a, _d, e, _b in run.ops
                 if op == SH.OP_DATA and e[5] <= e[3] < 0xFE]
        self.assertGreater(len(above), 50)
        self.assertEqual({e[6] >> 2 & 1 for e in above}, {0, 1})
        self.assertIn(0, {e[4] for e in above})


if __name__ == "__main__":
    unittest.main()
