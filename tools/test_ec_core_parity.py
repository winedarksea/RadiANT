#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: clean-room.
"""tools/ec_core_parity.py: the transcripts are deterministic, the committed
corpus (radiant/tests/act/src/parity_corpus.h) and the common-vector header
are current, and a transcript holds what the C replay relies on.

    python -m unittest tools/test_ec_core_parity.py
"""
import importlib.util
import sys
import unittest
import unittest.mock
from pathlib import Path

HERE = Path(__file__).resolve().parent


def _load(name):
    spec = importlib.util.spec_from_file_location(name, HERE / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


P = _load("ec_core_parity")
G = _load("gen_ecomp_c_vectors")


class Parity(unittest.TestCase):
    def test_deterministic(self):
        a = P.Run(5, 80).run()
        b = P.Run(5, 80).run()
        self.assertEqual(a.ops, b.ops)
        self.assertEqual(a.rec.draws, b.rec.draws)

    def test_corpus_current(self):
        self.assertEqual(P.main(["--check"]), 0)

    def test_vector_header_current(self):
        self.assertEqual(G.header(), G.OUT and open(
            G.OUT, encoding="utf-8").read().replace("\r\n", "\n"))

    def test_transcript_shape(self):
        run = P.Run(2, 120).run()
        ops = [op for op, *_ in run.ops]
        # three slots paired first, messages sent, frames received
        self.assertEqual(ops[:3], [P.OP_PAIR] * 3)
        self.assertIn(P.OP_MSG, ops)
        self.assertIn(P.OP_RX, ops)
        # the first draw is the session id, 32 bits; X_AUTH then draws
        # K_bcast a byte at a time
        self.assertEqual(run.rec.draws[0][0], 32)
        self.assertTrue(run.x_auth)
        self.assertEqual([b for b, _ in run.rec.draws[1:17]], [8] * 16)
        # every message is one page or a page and its tag
        for op, _t, _a, _data, expect in run.ops:
            if op == P.OP_MSG:
                self.assertIn(len(expect), (8, 16))

    def test_stops_while_riding(self):
        """The corpus holds a STOP and a CANCEL that a configuration app
        sends while the component is not stationary (section 8)."""
        A, seen = P.A, set()
        command = A.Component._command

        def spy(c, slot, transport, fields, **kw):
            s, activity = c.slot_of(slot), c.activity
            role = s.role if s is not None else None
            proc = command(c, slot, transport, fields, **kw)
            if role == A.ROLE_CONFIG_APP and activity != A.STATIONARY and \
                    proc.state == A.COMPLETED:
                seen.add(proc.opcode)
            return proc

        with unittest.mock.patch.object(A.Component, "_command", spy):
            for seed in P.SEEDS[-2:]:
                P.Run(seed, P.STEPS).run()
        self.assertLessEqual({A.OP_STOP, A.OP_CANCEL}, seen)

    def test_x_auth_byte7(self):
        """A keyed run's page 1 carries a window tag byte, not 0xFF."""
        run = P.Run(6, P.STEPS).run()      # calm and keyed
        pages = [e for op, _t, _a, _d, e in run.ops
                 if op == P.OP_MSG and e[0] == 1]
        self.assertTrue(pages)
        self.assertTrue(any(p[7] != 0xFF for p in pages))


if __name__ == "__main__":
    unittest.main()
