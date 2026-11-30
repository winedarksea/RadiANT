#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Tests for tools/ant_provenance_mitm.py (provenance package 7a).

    python -m unittest tools.test_ant_provenance_mitm   (from the repo root)

The transforms byte for byte, and the design's bench item 7 offline: an
honest ride on the verifier rig whose session pages pass the man in the
middle unaltered verifies, and the same ride with legacy power inflated by
10 % reads 10 % above the verified energy, which is what the race server's
comparison (12.2.7) turns into a mismatch.
"""

from __future__ import annotations

import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance_mitm as mitm  # noqa: E402
import ant_provenance_rig as rig  # noqa: E402
import ant_wire as wire  # noqa: E402


def bcast(ch, page8):
    return wire.frame(wire.MESG_BROADCAST_DATA_ID, bytes([ch]) + bytes(page8))


def ack(ch, page8):
    return wire.frame(wire.MESG_ACKNOWLEDGED_DATA_ID, bytes([ch]) + bytes(page8))


def page10(evt, acc, inst):
    return bytes([0x10, evt & 0xFF, 0xFF, 90, acc & 0xFF, (acc >> 8) & 0xFF,
                  inst & 0xFF, inst >> 8])


def page25(evt, acc, inst, status=0x3):
    return bytes([0x19, evt & 0xFF, 90, acc & 0xFF, (acc >> 8) & 0xFF,
                  inst & 0xFF, (status << 4) | (inst >> 8), 0x20])


def data_of(msg):
    un = wire.unframe(msg)
    assert un is not None, "the checksum must stay valid"
    return un[1][1:9]


class TestTransforms(unittest.TestCase):
    def test_pass_is_byte_identical(self):
        m = mitm.Mitm()
        for msg in (bcast(1, page10(1, 200, 200)), bcast(1, page25(2, 3, 4)),
                    bcast(1, b"\xf5\x01\x02\x03\x04\x05\x06\x07"),
                    ack(1, b"\xf6\x00\x51\x00\x01\x02\x03\x04"),
                    wire.frame(0x40, b"\x01\x01\x00")):
            self.assertEqual(m.from_dongle(msg), [msg])
            self.assertEqual(m.to_dongle(msg), [msg])

    def test_page_0x10_inflated_and_reaccumulated(self):
        m = mitm.Mitm(inflate_pct=10)
        acc, outs = 0, []
        for evt in range(1, 6):
            acc = (acc + 250) & 0xFFFF
            (out,) = m.from_dongle(bcast(2, page10(evt, acc, 250)))
            outs.append(data_of(out))
        insts = [d[6] | (d[7] << 8) for d in outs]
        accs = [d[4] | (d[5] << 8) for d in outs]
        self.assertEqual(insts, [275] * 5)
        # The first value is the baseline; each later increment is scaled.
        self.assertEqual([b - a for a, b in zip(accs, accs[1:])], [275] * 4)
        # Fields other than power are the device's.
        self.assertEqual([d[1] for d in outs], [1, 2, 3, 4, 5])
        self.assertEqual(outs[0][3], 90)

    def test_page_0x10_repeated_event_adds_nothing(self):
        m = mitm.Mitm(inflate_pct=10)
        a = data_of(m.from_dongle(bcast(2, page10(7, 1000, 250)))[0])
        b = data_of(m.from_dongle(bcast(2, page10(7, 1000, 250)))[0])
        self.assertEqual(a[4:6], b[4:6])

    def test_fec_page_25_inflated_status_kept_invalid_untouched(self):
        m = mitm.Mitm(inflate_pct=10)
        m.from_dongle(bcast(3, page25(1, 100, 200)))
        d = data_of(m.from_dongle(bcast(3, page25(2, 300, 200, status=0xA)))[0])
        self.assertEqual(d[5] | ((d[6] & 0x0F) << 8), 220)
        self.assertEqual(d[6] >> 4, 0xA, "the trainer status nibble")
        self.assertEqual((d[3] | (d[4] << 8)) - 100, 220)
        bad = bcast(3, page25(3, 300, mitm.FEC_INVALID_POWER))
        self.assertEqual(m.from_dongle(bad), [bad])

    def test_session_pages_never_inflated_dropped_or_flipped_on_request(self):
        sp = b"\xf5\x00\x10\x00\x11\x22\x33\x44"
        msg = bcast(1, sp)
        self.assertEqual(mitm.Mitm(inflate_pct=10).from_dongle(msg), [msg])
        self.assertEqual(mitm.Mitm(session="drop").from_dongle(msg), [])
        (f,) = mitm.Mitm(session="flip").from_dongle(msg)
        self.assertEqual(data_of(f), sp[:7] + bytes([sp[7] ^ 1]))
        req = ack(1, b"\xf6\x00\x51\x00\x01\x02\x03\x04")
        self.assertEqual(mitm.Mitm(requests="drop").to_dongle(req), [])

    def test_filter_lines(self):
        m = mitm.Mitm(inflate_pct=10)
        lines = ["# a capture", "d " + bcast(1, page10(1, 100, 100)).hex(),
                 "h " + ack(1, b"\xf6\x00\x51\x00\x01\x02\x03\x04").hex()]
        out = list(mitm.filter_lines(m, lines))
        self.assertEqual(len(out), 2)
        self.assertTrue(out[0].startswith("d "))
        self.assertEqual(out[1], lines[2])


class TestBenchItem7Offline(unittest.TestCase):
    """Unaltered passes, +10 % power fails: the session pages cross the man
    in the middle unchanged (it holds no key), so the verified energy is the
    device's; the scored power it inflates no longer agrees with it."""

    def ride(self, inflate):
        m = mitm.Mitm(inflate_pct=inflate)
        r = rig.Rig(seed=7, t_code=1, power=lambda t: 250)
        tamper_seen = []

        def through(page, at):
            msg = bcast(1, page)
            out = m.from_dongle(msg)
            tamper_seen.append(out != [msg])
            return data_of(out[0]) if out else None
        r.tamper = through
        r.open()
        r.run(240)
        s = [x for x in r.dv.sessions if x.state == "active"][0]
        r.close(s)
        r.run(90)
        # The legacy stream the scorer reads: one page 0x10 per update.
        acc, evt, scored = 0, 0, []
        for _ in range(200):
            evt += 1
            acc = (acc + 250) & 0xFFFF
            d = data_of(m.from_dongle(bcast(2, page10(evt, acc, 250)))[0])
            scored.append(d[6] | (d[7] << 8))
        return r, s, sum(scored) / len(scored), any(tamper_seen)

    def verified_avg(self, r, s):
        m0 = s.opening.manifest
        m1 = s.close.statement.manifest
        span_s = (m1.tick - m0.tick) * 2.0
        return s.ride_total() / span_s

    def test_unaltered_passes(self):
        r, s, scored, touched = self.ride(0)
        self.assertFalse(touched, "a session page changed in transit")
        self.assertEqual(s.f_used, 0)
        self.assertIsNotNone(s.close)
        ratio = scored / self.verified_avg(r, s)
        self.assertLess(abs(ratio - 1.0), 0.02, ratio)

    def test_ten_percent_inflation_fails(self):
        r, s, scored, touched = self.ride(10)
        self.assertFalse(touched, "inflation touched a session page")
        self.assertEqual(s.f_used, 0, "the session itself still verifies")
        self.assertIsNotNone(s.close)
        ratio = scored / self.verified_avg(r, s)
        self.assertGreater(ratio, 1.08, ratio)


if __name__ == "__main__":
    unittest.main()
