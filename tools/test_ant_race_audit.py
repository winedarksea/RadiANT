# SPDX-License-Identifier: Apache-2.0
"""Phase B audit fix package (provenance Milestone 1, pass 2): tests of the
rulings R175-R179 and the audit LOWs taken in the fix package, against the
reference race server and relay (tools/ant_race_server.py,
tools/ant_race_relay.py), driven through the simulator where a ride is
needed.

    python -m unittest tools.test_ant_race_audit

Each test names the audit finding (H1, H2, M1, M2, M3, LOW) and the ruling.
The rides are the audit's reproducers, cut down to what the ruling decides.
"""

from __future__ import annotations

import json
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import ant_provenance as pv  # noqa: E402
import ant_race_server as srv  # noqa: E402
import ant_race_sim as sim  # noqa: E402

US = srv.US


# ── H1 / R175: one malformed page stops polling other entrants ─────────────


def _two_entrants():
    pki = sim.make_pki()
    ents = []
    for i, name in enumerate(("A", "B")):
        ch = pv.Channel(1000 + i, 0x0B, 5)
        ents.append(srv.EntrantConfig(name, bytes([i + 1]) * 16, ch,
                                      srv.FeedInput("feed-" + name)))
    out = []
    s = srv.RaceServer(srv.RaceConfig("race-1"), ents,
                       trust_ctx=pki.context(),
                       emit=lambda conn, line: out.append((conn, line)))
    now = 10 * US
    for conn, tok in (("connA", b"\x01" * 16), ("connB", b"\x02" * 16)):
        s.handle_line(conn, json.dumps({
            "rec": "hello", "v": 1, "role": "provenance",
            "token": tok.hex(), "relay": "x"}), now)
    s.poll(now)
    return s, out, now


def _rx(s, conn, seq, dev, page_hex, now):
    s.handle_line(conn, json.dumps({
        "rec": "rx", "seq": seq, "ch": {"dev": dev, "type": 0x0B, "tt": 5},
        "p": page_hex, "rt": 0}), now)


class H1MalformedFrameZero(unittest.TestCase):
    """Audit H1 (reproducers r01, r01b): a kind 0 frame 0 with header
    length 0 made Partial.count None (TypeError on every poll); length 255
    gave 43 frames and a RESEND mask that does not fit a u32
    (MalformedError); either stopped the poll loop before the entrants
    listed after the victim."""

    def _hostile(self, page_hex, polls=30):
        s, out, now = _two_entrants()
        now += US
        _rx(s, "connA", 1, 1000, page_hex, now)
        for _ in range(polls):
            now += US
            s.poll(now)                  # R175: never raises
        return s, out

    def test_R175_frame0_length_zero_is_dropped(self):
        s, _out = self._hostile("f600" + "00" * 6)
        st = s.entrants["A"]
        self.assertEqual(st.partials, {})
        self.assertEqual(st.stats["response_frame_undefined"], 1)
        self.assertEqual(st.faults, 0)

    def test_R175_frame0_length_255_is_dropped(self):
        s, _out = self._hostile("f600" + "ff" + "00" * 5)
        st = s.entrants["A"]
        self.assertEqual(st.partials, {})
        self.assertEqual(st.stats["response_frame_undefined"], 1)
        self.assertEqual(st.faults, 0)

    def test_R175_frame0_wrong_subtype_for_kind_is_dropped(self):
        # A statement header (length 118, subtype 0) under kind 0.
        s, _out = self._hostile("f600" + "7600" + "00" * 4)
        self.assertEqual(s.entrants["A"].partials, {})

    def test_R175_index_past_the_kinds_largest_object_is_dropped(self):
        # Kind 0 (certificate, 21 frames): index 25 is no object's frame.
        s, _out = self._hostile("f6%02x" % 25 + "00" * 6)
        self.assertEqual(s.entrants["A"].partials, {})

    def test_R175_a_good_frame0_is_kept(self):
        cert = sim.make_pki().device().cert_bytes
        f0 = pv.split_object(pv.KIND_CERT, 0, 0, cert)[0]
        s, _out = self._hostile(f0.hex(), polls=1)
        st = s.entrants["A"]
        self.assertEqual(list(st.partials), [(pv.KIND_CERT, 0)])
        self.assertEqual(st.partials[(pv.KIND_CERT, 0)].count(None), 21)

    def test_R175_count_guard_falls_back_to_expected(self):
        p = srv.Partial(pv.KIND_CERT, 0)
        p.parts[0] = bytes(6)            # never kept since R175; guarded
        self.assertEqual(p.count(21), 21)
        p.parts[0] = bytes([0xFF]) + bytes(5)
        self.assertEqual(p.count(21), 21)
        self.assertIsNone(p.count(None))

    def test_R175_no_resend_names_a_frame_past_31(self):
        """An object whose count exceeds what a RESEND mask can name is
        malformed and dropped, never sent as an oversized mask."""
        s, out, now = _two_entrants()
        st = s.entrants["A"]
        p = srv.Partial(pv.KIND_CERT, 0, first_seen=now, last_seen=now)
        p.parts[1] = bytes(6)
        st.partials[(pv.KIND_CERT, 0)] = p
        s._expect = lambda st_, p_: 40
        for _ in range(130):
            now += US
            s.poll(now)
        self.assertEqual(st.partials, {})
        self.assertEqual(st.faults, 0)
        self.assertGreaterEqual(st.stats["object_malformed"], 1)

    def test_R175_an_exception_fails_closed_for_that_entrant_only(self):
        s, out, now = _two_entrants()
        real = s._poll_entrant

        def broken(st, t):
            if st.cfg.id == "A":
                raise RuntimeError("injected")
            real(st, t)
        s._poll_entrant = broken
        sent_b = len([1 for c, _ in out if c == "connB"])
        for _ in range(10):
            now += US
            s.poll(now)
        self.assertEqual(s.entrants["A"].faults, 10)
        self.assertEqual(s.entrants["B"].faults, 0)
        self.assertGreater(len([1 for c, _ in out if c == "connB"]), sent_b)
        rc = s.receipt("A", now)
        self.assertFalse(rc["eligibility"]["eligible"])
        self.assertIn("server fault while serving this entrant",
                      rc["eligibility"]["race"])

    def test_R175_record_handling_is_isolated_too(self):
        s, out, now = _two_entrants()
        def broken(st, rec, t):
            raise ValueError("injected")
        s._rx = broken
        _rx(s, "connA", 1, 1000, "f600" + "00" * 6, now + US)
        self.assertEqual(s.entrants["A"].faults, 1)
        s.poll(now + 2 * US)

    def test_R175_hostile_record_in_a_race_costs_the_other_rider_nothing(self):
        """r01b: rider A's relay path injects one bad frame 0 at t = 30 s;
        rider B (listed after A) used to stop being polled, its session
        died of idle timeout and its ride was not eligible."""
        for order in ("AB", "BA"):
            pki = sim.make_pki()
            ids = {"A": pki.device(),
                   "B": pki.device(serving=pv.ChannelId(0x3345, 0x0B, 5),
                                   sibling=pv.ChannelId(0x3345, 0x11, 5),
                                   serial=0x2222)}
            w = sim.World([sim.RiderSpec(e, identity=ids[e]) for e in order],
                          seed=5, trust_ctx=pki.context())

            def hostile(w=w):
                a = w.riders["A"]
                w.server.handle_line(a.conn, json.dumps({
                    "rec": "rx", "seq": 4_000_000_000,
                    "ch": a.channel.to_obj(), "p": "f600000000000000",
                    "rt": 0}), w.now)
            w.at_time(30.0, hostile)
            w.gun_at(90)
            w.finish_at("A", 330)
            w.finish_at("B", 330)
            w.run(700)
            w.finish_feeds()
            # A's own ride is the relay path's to lose (the record's seq
            # also puts every later record of A out of order); B is not.
            self.assertEqual(w.entrant("A").faults, 0, order)
            rc = w.receipt("B")
            self.assertEqual(w.entrant("B").faults, 0, order)
            self.assertTrue(rc["eligibility"]["eligible"],
                            (order, rc["eligibility"]))
            self.assertTrue(rc["origin"]["scored_power_verified"], order)


if __name__ == "__main__":
    unittest.main()
