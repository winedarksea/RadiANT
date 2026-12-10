#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests for tools/radiant_mldsa.py (ADR 0030 phase 3, test tools only).

    python -m unittest tools.test_radiant_mldsa     (from the repo root)

The known answers are Oberon PSA Crypto's ML-DSA-44 digests, the same two
the board checks in radiant/tests/prov_selftest `pvpq pq`; the rest are the
FIPS 204 encoding rules a verifier must enforce (context binding, signature
and key lengths, the hint encoding's canonical form, the z bound).
"""

import hashlib
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import radiant_mldsa as m  # noqa: E402


class TestMlDsa44(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.sk = m.keygen(m.KAT_SEED)
        cls.sig = m.sign(cls.sk, m.KAT_MESSAGE)

    def test_sizes(self):
        self.assertEqual(m.PK_BYTES, 1312)
        self.assertEqual(m.SIG_BYTES, 2420)
        self.assertEqual(len(self.sk.public_key), 1312)
        self.assertEqual(len(self.sig), 2420)

    def test_kat_public_key(self):
        self.assertEqual(hashlib.shake_128(self.sk.public_key).digest(32), m.KAT_PK_SHAKE128)

    def test_kat_deterministic_signature(self):
        self.assertEqual(hashlib.shake_128(self.sig).digest(32), m.KAT_SIG_DET_SHAKE128)
        self.assertEqual(m.sign(self.sk, m.KAT_MESSAGE), self.sig)

    def test_verify_and_tamper(self):
        self.assertTrue(m.verify(self.sk.public_key, m.KAT_MESSAGE, self.sig))
        for pos in (0, 31, 32, 100, 2335):
            bad = bytearray(self.sig)
            bad[pos] ^= 0x01
            self.assertFalse(m.verify(self.sk.public_key, m.KAT_MESSAGE, bytes(bad)), pos)
        self.assertFalse(m.verify(self.sk.public_key, m.KAT_MESSAGE[:-1] + b"\x00", self.sig))

    def test_context_is_bound(self):
        sig = m.sign(self.sk, b"statement", ctx=b"radiant-test")
        self.assertTrue(m.verify(self.sk.public_key, b"statement", sig, ctx=b"radiant-test"))
        self.assertFalse(m.verify(self.sk.public_key, b"statement", sig))
        self.assertFalse(m.verify(self.sk.public_key, b"statement", sig, ctx=b"radiant-tesT"))
        with self.assertRaises(ValueError):
            m.sign(self.sk, b"x", ctx=bytes(256))

    def test_hedged_differs_and_verifies(self):
        a = m.sign(self.sk, b"m", rnd=bytes([1]) * 32)
        b = m.sign(self.sk, b"m", rnd=bytes([2]) * 32)
        self.assertNotEqual(a, b)
        self.assertTrue(m.verify(self.sk.public_key, b"m", a))
        self.assertTrue(m.verify(self.sk.public_key, b"m", b))

    def test_other_key_refused(self):
        other = m.keygen(bytes(32))
        self.assertNotEqual(other.public_key, self.sk.public_key)
        self.assertFalse(m.verify(other.public_key, m.KAT_MESSAGE, self.sig))

    def test_lengths_refused(self):
        self.assertFalse(m.verify(self.sk.public_key, m.KAT_MESSAGE, self.sig[:-1]))
        self.assertFalse(m.verify(self.sk.public_key, m.KAT_MESSAGE, self.sig + b"\x00"))
        self.assertFalse(m.verify(self.sk.public_key[:-1], m.KAT_MESSAGE, self.sig))
        with self.assertRaises(ValueError):
            m.keygen(bytes(31))

    def test_hint_encoding_canonical(self):
        hints = self.sig[-(m.OMEGA + m.K):]
        used = hints[m.OMEGA + m.K - 1]
        # Non-zero padding after the last used index.
        if used < m.OMEGA:
            bad = bytearray(self.sig)
            bad[len(bad) - (m.OMEGA + m.K) + m.OMEGA - 1] = 1
            self.assertFalse(m.verify(self.sk.public_key, m.KAT_MESSAGE, bytes(bad)))
        # A count above omega.
        bad = bytearray(self.sig)
        bad[-1] = m.OMEGA + 1
        self.assertFalse(m.verify(self.sk.public_key, m.KAT_MESSAGE, bytes(bad)))
        # The first polynomial's count above omega.
        bad = bytearray(self.sig)
        bad[-m.K] = 0xFF
        self.assertFalse(m.verify(self.sk.public_key, m.KAT_MESSAGE, bytes(bad)))
        # Indices not increasing within a polynomial.
        self.assertIsNone(m.hint_bit_unpack(bytes([5, 3] + [0] * (m.OMEGA - 2) + [2, 2, 2, 2])))
        # Cumulative counts decreasing across polynomials.
        self.assertIsNone(m.hint_bit_unpack(bytes([3, 5] + [0] * (m.OMEGA - 2) + [2, 1, 2, 2])))
        self.assertIsNotNone(m.hint_bit_unpack(bytes([3, 5] + [0] * (m.OMEGA - 2) + [2, 2, 2, 2])))

    def test_z_bound(self):
        dec = m.sig_decode(self.sig)
        c_tilde, z, h = dec
        z = [list(p) for p in z]
        z[0][0] = m.GAMMA1 - m.BETA  # just outside the bound
        forged = m.sig_encode(c_tilde, z, h)
        self.assertFalse(m.verify(self.sk.public_key, m.KAT_MESSAGE, forged))

    def test_selftest_entry(self):
        self.assertTrue(m.selftest())


if __name__ == "__main__":
    unittest.main()
