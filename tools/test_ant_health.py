#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Decode tests for tools/ant_health.py's 0xF6 reader.

    python -m unittest discover -s tools -p "test_*.py"

Runs in the CI `host-tests` job alongside the other tools/test_*.py suites.

0xF6 follows the append-only rule: fields are only ever added at the end and an
offset is never reused, so decode() refuses a body shorter than the minimum and
reads every field it knows from a longer body. The structure version stays 1
throughout the beta; an optional field's presence is told by the body length.
"""

from __future__ import annotations

import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

try:
    import ant_health as h  # noqa: E402
except SystemExit:  # pyusb missing: ant_probe exits rather than raising
    # Same reason as test_ant_features.py; otherwise this one module takes
    # the whole discover run down with an ERROR instead of a skip.
    raise unittest.SkipTest("pyusb is not installed") from None


def _body(version: int, length: int, **fields: int) -> bytes:
    """Build a synthetic 0xF6 body: `version` at [0], zero-filled to
    `length`, with named FIELDS entries patched in as little-endian."""
    out = bytearray(length)
    out[0] = version
    field_map = {name: (off, width) for name, off, width, _d in h.FIELDS}
    for name, value in fields.items():
        off, width = field_map[name]
        out[off:off + width] = int(value).to_bytes(width, "little")
    return bytes(out)


class DecodeTest(unittest.TestCase):

    def test_a_30_byte_v1_body_decodes_every_field(self):
        # A distinct value per field, so a wrong offset or width shows up as
        # the wrong number rather than as a coincidental match.
        values = {name: (i + 1) * 3 for i, (name, _o, width, _d)
                  in enumerate(h.FIELDS)}
        body = _body(1, h.PAYLOAD_LEN, **values)
        self.assertEqual(30, h.PAYLOAD_LEN)
        got = h.decode(body)
        self.assertEqual(got["version"], 1)
        self.assertFalse(got["saturated"])
        for name, value in values.items():
            self.assertEqual(got[name], value, name)

    def test_a_29_byte_body_is_refused(self):
        with self.assertRaises(ValueError):
            h.decode(_body(1, h.PAYLOAD_LEN - 1))

    def test_a_longer_higher_version_body_decodes_the_known_fields(self):
        # A later version with extra bytes this tool has never seen: decode()
        # must not choke on the extra length, must report the version it was
        # sent, and must still read the fields it recognises.
        body = _body(2, h.PAYLOAD_LEN + 4, tx_drops=5, tx_timeout=42)
        got = h.decode(body)
        self.assertEqual(got["version"], 2)
        self.assertEqual(got["tx_drops"], 5)
        self.assertEqual(got["tx_timeout"], 42)

    def test_a_29_byte_body_is_refused_when_coverage_exists(self):
        # Same check, restated from the optional field's side: a body one
        # byte under the minimum is still an error, not a body with no
        # coverage field.
        with self.assertRaises(ValueError):
            h.decode(bytes(h.PAYLOAD_LEN - 1))

    def test_a_30_byte_v1_body_has_no_coverage_key(self):
        got = h.decode(_body(1, h.PAYLOAD_LEN))
        self.assertNotIn("sets_advanced_uncovered", got)

    def test_a_31_byte_body_leaves_the_coverage_key_absent(self):
        got = h.decode(_body(1, h.PAYLOAD_LEN + 1))
        self.assertNotIn("sets_advanced_uncovered", got)

    def test_a_32_byte_v1_body_decodes_coverage(self):
        body = bytearray(_body(1, h.PAYLOAD_LEN + 2))
        body[30] = 0x34
        body[31] = 0x12
        got = h.decode(bytes(body))
        self.assertEqual(got["version"], 1)
        self.assertEqual(got["sets_advanced_uncovered"], 0x1234)

    def test_a_flagged_reply_does_not_imply_coverage(self):
        # The flag in [1] says a counter pinned; the coverage field clamps
        # without touching it, so a saturated reply keeps its own meaning.
        body = bytearray(_body(1, h.PAYLOAD_LEN + 2))
        body[1] = 0x01
        body[30] = 0xFE
        body[31] = 0xFF
        got = h.decode(bytes(body))
        self.assertTrue(got["saturated"])
        self.assertEqual(65534, got["sets_advanced_uncovered"])

    def test_the_not_measured_sentinel_leaves_the_key_absent(self):
        body = bytearray(_body(1, h.PAYLOAD_LEN + 4))
        body[30:34] = bytes([0xFF] * 4)
        got = h.decode(bytes(body))
        self.assertNotIn("sets_advanced_uncovered", got)
        self.assertNotIn("uart_rx_overruns", got)

    def test_a_34_byte_body_decodes_uart_overruns(self):
        body = bytearray(_body(1, h.PAYLOAD_LEN + 4))
        body[30:32] = bytes([0xFF] * 2)
        body[32] = 0x07
        body[33] = 0x01
        got = h.decode(bytes(body))
        self.assertEqual(0x0107, got["uart_rx_overruns"])
        self.assertNotIn("sets_advanced_uncovered", got)

    def test_a_32_byte_body_has_no_overrun_key(self):
        got = h.decode(_body(1, h.PAYLOAD_LEN + 2))
        self.assertNotIn("uart_rx_overruns", got)

    def test_a_36_byte_body_decodes_native_keys(self):
        # [34..35] native_keys (ADR 0029): a 36-byte reply carries it.
        body = bytearray(_body(1, h.PAYLOAD_LEN + 6))
        body[34] = 0x03
        body[35] = 0x00
        got = h.decode(bytes(body))
        self.assertEqual(3, got["native_keys"])

    def test_a_36_byte_body_with_not_measured_native_keys_has_no_key(self):
        # 0xFFFF in [34..35]: this build has no health hook, so the count is
        # not measured and must not read as 0.
        body = bytearray(_body(1, h.PAYLOAD_LEN + 6))
        body[34:36] = bytes([0xFF] * 2)
        got = h.decode(bytes(body))
        self.assertNotIn("native_keys", got)

    def test_a_34_byte_body_has_no_native_keys_key(self):
        got = h.decode(_body(1, h.PAYLOAD_LEN + 4))
        self.assertNotIn("native_keys", got)

    def test_saturated_flag(self):
        body = bytearray(_body(1, h.PAYLOAD_LEN))
        body[1] = 0x01
        got = h.decode(bytes(body))
        self.assertTrue(got["saturated"])


if __name__ == "__main__":
    unittest.main()
