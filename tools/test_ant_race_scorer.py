#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Host tests for tools/ant_race_scorer.py, the reference scorer.

The pages are packed by hand here, not with ant_pages' encoders, so a byte
order mistake shared by the scorer's decoder and an encoder cannot hide. The
import-graph test at the end keeps the scorer apart from the verifier side
(docs/radiant-security.md 12.4.4: it shares no code path with the verifier).
"""

from __future__ import annotations

import ast
import json
import pathlib
import subprocess
import sys
import tempfile
import unittest

TOOLS = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))

import ant_race_scorer as rs  # noqa: E402

BP = rs.Channel(dev=4660, type=11, tt=5)
BP_OTHER = rs.Channel(dev=999, type=11, tt=5)
FEC = rs.Channel(dev=4660, type=17, tt=5)


def bp_page(evt, acc, inst):
    """Bicycle Power page 0x10: event, balance, cadence, acc LE, inst LE."""
    return bytes([0x10, evt & 0xFF, 0xFF, 90, acc & 0xFF, (acc >> 8) & 0xFF,
                  inst & 0xFF, (inst >> 8) & 0xFF]).hex().upper()


def fec_page(evt, acc, inst):
    """FE-C page 25: event, cadence, acc LE at 3..4, 12-bit inst at 5..6 low
    nibble, trainer status in 6's high nibble, flags and state in 7."""
    return bytes([0x19, evt & 0xFF, 85, acc & 0xFF, (acc >> 8) & 0xFF,
                  inst & 0xFF, ((inst >> 8) & 0x0F) | 0x30, 0x30]).hex()


def page(seq, ch, p, **extra):
    rec = {"rec": "page", "seq": seq, "ch": ch.to_json(), "p": p}
    rec.update(extra)
    return rec


TOKEN = "00112233445566778899aabbccddeeff"
TOKEN_E2 = "ff" * 16
TOKEN_UNKNOWN = "ee" * 16
ISSUED = {TOKEN: "E1", TOKEN_E2: "E2"}

HELLO = {"rec": "hello", "v": 1, "role": "legacy", "token": TOKEN,
         "relay": "test"}


class Harness:
    def __init__(self, channel=BP, method="instantaneous", **kw):
        self.out = []
        kw.setdefault("issued", ISSUED)
        self.cfg = rs.ScorerConfig(channel=channel, method=method,
                                   entrant="E1", **kw)
        self.s = rs.Scorer(self.cfg, self.out.append, clock=lambda: 0)
        self.seq = 0

    def hello(self, now=0, **kw):
        rec = dict(HELLO, **kw)
        self.s.handle_record(rec, now=now)
        self.seq = 0

    def page(self, now, p, ch=None):
        self.s.handle_record(page(self.seq, ch or self.cfg.channel, p), now=now)
        self.seq += 1

    def samples(self):
        return [r for r in self.out if r["rec"] == "sample"]

    def triples(self):
        return [(r["t0"], r["dt"], r["w"], r["fresh"]) for r in self.samples()]

    def energy_j(self):
        return sum(r["w"] * r["dt"] for r in self.samples()) / 1000.0


class TestDecoding(unittest.TestCase):
    def test_bicycle_power_0x10_instantaneous(self):
        h = Harness(BP)
        h.hello()
        h.page(1000, bp_page(1, 300, 300))
        h.page(1250, bp_page(2, 1050, 750))
        h.s.finish(1500)
        self.assertEqual(h.triples(), [(1000, 250, 300, True),
                                       (1250, 250, 750, True)])

    def test_bicycle_power_0x10_inst_is_16_bit(self):
        h = Harness(BP)
        h.hello()
        h.page(0, bp_page(1, 0, 0x0123))
        h.page(100, bp_page(2, 0, 0))
        self.assertEqual(h.triples()[0][2], 0x0123)

    def test_fec_page_25_instantaneous_12_bit_split(self):
        h = Harness(FEC)
        h.hello()
        h.page(0, fec_page(1, 0, 0x5A3))     # 1443 W across the nibble
        h.page(250, fec_page(2, 0, 200))
        self.assertEqual(h.triples(), [(0, 250, 1443, True)])

    def test_fec_page_25_accumulated_at_bytes_3_4(self):
        h = Harness(FEC, method="accumulated")
        h.hello()
        h.page(0, fec_page(10, 65000, 0))
        # 4 events, accumulator wraps: (65000 + 1000) mod 65536 = 464
        h.page(1000, fec_page(14, 464, 0))
        self.assertEqual(h.triples(), [(0, 1000, 250, True)])

    def test_bicycle_power_accumulated_with_event_wrap(self):
        h = Harness(BP, method="accumulated")
        h.hello()
        h.page(0, bp_page(254, 100, 0))
        h.page(1000, bp_page(2, 100 + 4 * 333, 0))   # 4 events across 255->0
        self.assertEqual(h.triples(), [(0, 1000, 333, True)])

    def test_accumulated_rounds_to_nearest_watt(self):
        h = Harness(BP, method="accumulated")
        h.hello()
        h.page(0, bp_page(0, 0, 0))
        h.page(750, bp_page(3, 1000, 0))   # 333.33 -> 333
        h.page(1500, bp_page(6, 2003, 0))  # 334.33 -> 334
        h.page(2250, bp_page(8, 2004, 0))  # 0.5 -> 1 (half up)
        self.assertEqual([t[2] for t in h.triples()], [333, 334, 1])

    def test_fec_invalid_power_is_not_a_value(self):
        h = Harness(FEC)
        h.hello()
        h.page(0, fec_page(1, 0, 400))
        h.page(250, fec_page(2, 0, 0xFFF))
        h.page(500, fec_page(3, 0, 100))
        self.assertEqual(h.s.stats["invalid_power"], 1)
        # The invalid page did not refresh the 400 W value: it was held.
        self.assertEqual(h.triples(), [(0, 250, 400, True),
                                       (250, 250, 400, False)])

    def test_fec_invalid_power_drops_the_accumulator_baseline(self):
        h = Harness(FEC, method="accumulated")
        h.hello()
        h.page(0, fec_page(1, 0, 0))
        h.page(250, fec_page(2, 50, 0))       # 50 W
        h.page(500, fec_page(3, 0, 0xFFF))
        h.page(750, fec_page(4, 9999, 0))
        h.page(1000, fec_page(5, 10099, 0))   # 100 W
        self.assertEqual(h.triples(), [(0, 250, 50, True),
                                       (250, 500, 50, False),
                                       (750, 250, 100, True)])

    def test_other_pages_on_the_channel_are_ignored(self):
        h = Harness(BP)
        h.hello()
        h.page(0, bp_page(1, 0, 200))
        h.page(100, "5001FFFFFF010203")      # page 0x50
        h.page(150, "F5" + "00" * 7)          # a provenance page: not scored
        h.page(200, "19" + "00" * 7)          # 0x19 means nothing on 0x0B
        h.page(250, bp_page(2, 0, 300))
        self.assertEqual(h.s.stats["other_page"], 3)
        self.assertEqual(h.triples(), [(0, 250, 200, True)])

    def test_fec_channel_ignores_page_0x10(self):
        h = Harness(FEC)
        h.hello()
        h.page(0, bp_page(1, 0, 200))
        self.assertEqual(h.s.stats["other_page"], 1)
        self.assertEqual(h.s.stats["fresh_values"], 0)

    def test_repeated_event_count_is_not_fresh(self):
        h = Harness(BP)
        h.hello()
        h.page(0, bp_page(7, 0, 500))
        h.page(250, bp_page(7, 0, 900))       # same event: nothing new
        h.page(500, bp_page(8, 0, 100))
        self.assertEqual(h.s.stats["repeated_event"], 1)
        self.assertEqual(h.triples(), [(0, 250, 500, True),
                                       (250, 250, 500, False)])

    def test_bad_configuration_is_refused(self):
        bad = [
            dict(channel=rs.Channel(1, 0x78, 1)),
            dict(method="peak"),
            dict(fresh_ms=0),
            dict(hold_ms=0),
            dict(issued={TOKEN_E2: "E2"}),             # none for E1
            dict(issued={"0011": "E1"}),               # under 128 bits
            dict(issued={TOKEN: "E1", TOKEN.upper(): "E2"}),
        ]
        for kw in bad:
            args = dict(channel=BP, method="instantaneous", entrant="E1",
                        issued=ISSUED)
            args.update(kw)
            with self.subTest(kw=kw), self.assertRaises(ValueError):
                rs.ScorerConfig(**args)


class TestHold(unittest.TestCase):
    """12.4.4: hold the last value, fresh: false, for at most 2 s, then
    0 W, still fresh: false. A value is fresh for one channel period."""

    def test_instantaneous_dropout_fresh_held_then_zero(self):
        h = Harness(BP)
        h.hello()
        h.page(0, bp_page(1, 0, 800))
        # dropout: next fresh value 3 s later
        h.page(3000, bp_page(2, 0, 250))
        h.s.finish(3250)
        self.assertEqual(h.triples(), [
            (0, 250, 800, True),          # one channel period
            (250, 2000, 800, False),      # held for the 2 s limit
            (2250, 750, 0, False),        # then 0 W, still not fresh
            (3000, 250, 250, True),
        ])

    def test_case_9_two_second_dropout_is_all_held(self):
        # 12.2.7 case 9: a 2 s dropout across a step from 800 W to 250 W;
        # the held samples carry 1,600 J and the over-credit is 1,100 J.
        h = Harness(BP)
        h.hello()
        t, evt = 0, 0
        for _ in range(8):
            evt += 1
            h.page(t, bp_page(evt, 0, 800))
            t += 250
        t += 2000                               # 8 pages lost: 2 s held
        evt += 8
        for _ in range(4):
            h.page(t, bp_page(evt, 0, 250))
            evt += 1
            t += 250
        h.s.finish(t)
        held = [s for s in h.samples() if not s["fresh"]]
        self.assertEqual([(s["dt"], s["w"]) for s in held], [(2000, 800)])
        self.assertEqual(sum(s["w"] * s["dt"] for s in held) / 1000, 1600)

    def test_instantaneous_short_dropout_held_not_zero(self):
        h = Harness(BP)
        h.hello()
        h.page(0, bp_page(1, 0, 800))
        h.page(1500, bp_page(2, 0, 250))
        self.assertEqual(h.triples(), [(0, 250, 800, True),
                                       (250, 1250, 800, False)])

    def test_fec_instantaneous_scheduled_gap_is_held(self):
        # FE-C sends page 25 in slots 2 and 3 of five; across slots 4, 5 and
        # 1 an instantaneous scorer holds, with nothing lost.
        h = Harness(FEC)
        h.hello()
        h.page(0, fec_page(1, 0, 300))
        h.page(1250, fec_page(2, 0, 300))
        self.assertEqual(h.triples(), [(0, 250, 300, True),
                                       (250, 1000, 300, False)])

    def test_held_samples_are_written_live_on_advance(self):
        h = Harness(BP)
        h.hello()
        h.page(0, bp_page(1, 0, 800))
        h.s.advance(249)
        self.assertEqual(h.triples(), [])
        h.s.advance(1000)
        self.assertEqual(h.triples(), [(0, 250, 800, True)])
        # A page on another channel moves the clock too.
        h.page(2300, bp_page(5, 0, 100), ch=BP_OTHER)
        self.assertEqual(h.triples(), [(0, 250, 800, True),
                                       (250, 2000, 800, False)])
        # The open 0 W tail waits for the next value or the end.
        h.s.finish(2600)
        self.assertEqual(h.triples()[-1], (2250, 350, 0, False))

    def test_sticky_watts_case_17_shape(self):
        # Case 17: 1 s surges at 800 W, 3 s coasts with the meter repeating
        # its last page; the scorer holds, then scores 0 W after the limit.
        h = Harness(BP)
        h.hello()
        evt, t = 0, 0
        for _ in range(3):
            for _ in range(4):                  # 1 s surge, 4 fresh pages
                evt += 1
                h.page(t, bp_page(evt, 0, 800))
                t += 250
            for _ in range(12):                 # 3 s coast, repeats
                h.page(t, bp_page(evt, 0, 800))
                t += 250
        h.s.finish(t)
        # each coast: last fresh at +750 ms; held 800 W to +3000, then 0 W
        self.assertEqual(h.triples()[3:6], [(750, 250, 800, True),
                                            (1000, 2000, 800, False),
                                            (3000, 1000, 0, False)])
        self.assertEqual(h.triples()[6][0], 4000)

    def test_accumulated_dropout_within_horizon_is_back_filled_fresh(self):
        h = Harness(FEC, method="accumulated")
        h.hello()
        h.page(0, fec_page(0, 0, 0))
        h.page(250, fec_page(1, 800, 0))
        # pages 2..8 lost; arrives 2.25 s later with 9 more events at 250 W
        h.page(2500, fec_page(10, 800 + 9 * 250, 0))
        self.assertEqual(h.triples(), [(0, 250, 800, True),
                                       (250, 2250, 250, True)])

    def test_accumulated_dropout_beyond_horizon_is_held_then_zero(self):
        h = Harness(FEC, method="accumulated")
        h.hello()
        h.page(0, fec_page(0, 0, 0))
        h.page(250, fec_page(1, 800, 0))
        h.page(3250, fec_page(13, 4000, 0))
        h.page(3500, fec_page(14, 4250, 0))
        self.assertEqual(h.triples(), [
            (0, 250, 800, True),
            (250, 2250, 800, False),     # the last average, held
            (2500, 750, 0, False),       # then 0 W
            (3250, 250, 250, True),      # new baseline at 3250
        ])

    def test_accumulated_hold_written_live_at_horizon(self):
        h = Harness(FEC, method="accumulated")
        h.hello()
        h.page(0, fec_page(0, 0, 0))
        h.page(250, fec_page(1, 800, 0))
        h.s.advance(2500)
        self.assertEqual(len(h.triples()), 1)
        h.s.advance(2501)
        self.assertEqual(h.triples()[-1], (250, 2250, 800, False))

    def test_hold_limit_is_configuration_not_on_the_feed(self):
        h = Harness(BP, hold_ms=1000)
        h.hello()
        h.page(0, bp_page(1, 0, 400))
        h.page(1500, bp_page(2, 0, 400))
        self.assertEqual(h.triples(), [(0, 250, 400, True),
                                       (250, 1000, 400, False),
                                       (1250, 250, 0, False)])
        self.assertNotIn("hold_cap_ms", h.out[0])

    def test_samples_are_contiguous_and_energy_adds_up(self):
        h = Harness(BP)
        h.hello()
        t, evt = 0, 0
        lost = 0
        for i in range(40):
            evt += 1
            if i % 7 != 3:                      # scattered loss
                h.page(t, bp_page(evt, 0, 200))
            else:
                lost += 1
            t += 250
        h.s.finish(t)
        s = h.samples()
        for a, b in zip(s, s[1:]):
            self.assertEqual(a["t0"] + a["dt"], b["t0"])
        self.assertEqual([x["seq"] for x in s], list(range(len(s))))
        self.assertAlmostEqual(h.energy_j(), 200 * 10.0)
        # each lost page is exactly one period held, nothing else is
        held = [x for x in s if not x["fresh"]]
        self.assertEqual([x["dt"] for x in held], [250] * lost)


class TestChannelSelection(unittest.TestCase):
    def _two_channel_stream(self, scorer_channel):
        h = Harness(scorer_channel)
        h.hello()
        t = 0
        for evt in range(1, 9):
            h.page(t, bp_page(evt, 0, 250), ch=BP)
            h.page(t + 10, bp_page(evt, 0, 600), ch=BP_OTHER)
            t += 250
        h.s.finish(t)
        return h

    def test_scores_only_the_configured_channel(self):
        h = self._two_channel_stream(BP)
        self.assertEqual({s["w"] for s in h.samples()}, {250})
        self.assertEqual({json.dumps(s["ch"]) for s in h.samples()},
                         {json.dumps(BP.to_json())})

    def test_can_be_told_to_score_a_different_channel(self):
        h = self._two_channel_stream(BP_OTHER)
        self.assertEqual({s["w"] for s in h.samples()}, {600})
        self.assertTrue(all(s["ch"] == BP_OTHER.to_json()
                            for s in h.samples()))
        self.assertEqual(h.s.stats["other_channel"], 8)

    def test_channel_match_needs_all_three_fields(self):
        h = Harness(BP)
        h.hello()
        h.page(0, bp_page(1, 0, 250), ch=rs.Channel(BP.dev, BP.type, 1))
        h.page(1, bp_page(1, 0, 250), ch=rs.Channel(BP.dev, 17, BP.tt))
        self.assertEqual(h.s.stats["other_channel"], 2)

    def test_stream_content_cannot_pick_the_channel_or_label(self):
        h = Harness(BP)
        hello = dict(HELLO, declared="platform aggregate", channel=99,
                     method="accumulated")
        h.s.handle_record(hello, now=0)
        rec = page(0, BP, bp_page(1, 0, 250), declared="x", entrant="E9")
        h.s.handle_record(rec, now=0)
        h.s.finish(250)
        feed = h.out[0]
        self.assertEqual(feed["declared"], "reference live scoring feed")
        self.assertEqual(feed["method"], "instantaneous")
        self.assertEqual(feed["entrant"], "E1")
        self.assertEqual(h.triples(), [(0, 250, 250, True)])


class TestSequence(unittest.TestCase):
    def test_out_of_order_dropped_and_jump_counted(self):
        h = Harness(BP)
        h.hello()
        s = h.s
        s.handle_record(page(0, BP, bp_page(1, 0, 100)), now=0)
        s.handle_record(page(3, BP, bp_page(2, 0, 200)), now=250)
        s.handle_record(page(2, BP, bp_page(3, 0, 900)), now=300)   # late
        s.handle_record(page(3, BP, bp_page(4, 0, 900)), now=310)   # dup
        s.handle_record(page(4, BP, bp_page(5, 0, 300)), now=500)
        s.finish(750)
        self.assertEqual(s.stats["out_of_order"], 2)
        self.assertEqual(s.stats["relay_lost"], 2)
        self.assertEqual([t[2] for t in h.triples()], [100, 200, 300])

    def test_hello_resets_the_sequence_space(self):
        h = Harness(BP)
        h.hello()
        s = h.s
        s.handle_record(page(0, BP, bp_page(1, 0, 100)), now=0)
        s.handle_record(page(1, BP, bp_page(2, 0, 100)), now=250)
        s.handle_record(page(2, BP, bp_page(3, 0, 100)), now=500)
        s.handle_record(dict(HELLO), now=600)
        # seq 0 again is accepted on the new connection
        s.handle_record(page(0, BP, bp_page(4, 0, 200)), now=750)
        s.finish(1000)
        self.assertEqual(s.stats["out_of_order"], 0)
        self.assertEqual(s.stats["hellos"], 2)
        # the time line carries on across the reconnect
        self.assertEqual(h.triples()[-2:], [(500, 250, 100, True),
                                            (750, 250, 200, True)])

    def test_first_seq_above_zero_is_relay_loss(self):
        h = Harness(BP)
        h.hello()
        h.s.handle_record(page(5, BP, bp_page(1, 0, 100)), now=0)
        self.assertEqual(h.s.stats["relay_lost"], 5)

    def test_pages_before_hello_are_dropped(self):
        h = Harness(BP)
        h.s.handle_record(page(0, BP, bp_page(1, 0, 100)), now=0)
        self.assertEqual(h.s.stats["no_connection"], 1)
        self.assertEqual(h.s.stats["fresh_values"], 0)

    def test_token_checked_against_the_issued_set(self):
        h = Harness(BP)
        h.hello(token=TOKEN.upper())               # same token, other case
        h.page(0, bp_page(1, 0, 100))
        self.assertEqual(h.s.stats["fresh_values"], 1)
        for token, counter in ((TOKEN_UNKNOWN, "token_unknown"),
                               (TOKEN_E2, "token_other_entrant")):
            with self.subTest(token=token):
                before = h.s.stats["hello_refused"]
                h.hello(token=token)   # a new connection replaces the old
                h.page(250, bp_page(2, 0, 100))
                self.assertEqual(h.s.stats["hello_refused"], before + 1)
                self.assertEqual(h.s.stats[counter], 1)
        self.assertEqual(h.s.stats["no_connection"], 2)
        self.assertEqual(h.s.stats["fresh_values"], 1)
        # the holder of the secret rebinds
        h.hello()
        h.page(500, bp_page(3, 0, 100))
        self.assertEqual(h.s.stats["fresh_values"], 2)

    def test_role_other_than_legacy_refused(self):
        h = Harness(BP)
        h.hello(role="provenance")
        h.page(0, bp_page(1, 0, 100))
        self.assertEqual(h.s.stats["hello_refused"], 1)
        self.assertEqual(h.s.stats["no_connection"], 1)

    def test_hello_version_other_than_1_refused(self):
        h = Harness(BP)
        h.hello(v=2)
        h.page(0, bp_page(1, 0, 100))
        self.assertEqual(h.s.stats["hello_refused"], 1)
        self.assertEqual(h.s.stats["no_connection"], 1)


class TestMalformed(unittest.TestCase):
    BAD = [
        b"not json",
        b"\xff\xfe{}",
        b"[1,2]",
        b'{"rec":"rx","seq":0}',
        b'{"seq":0}',
        b'{"rec":"page","seq":1,"seq":2,"ch":{"dev":4660,"type":11,"tt":5},'
        b'"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":-1,"ch":{"dev":4660,"type":11,"tt":5},'
        b'"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":4294967296,"ch":{"dev":4660,"type":11,"tt":5},'
        b'"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":true,"ch":{"dev":4660,"type":11,"tt":5},'
        b'"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":1.0,"ch":{"dev":4660,"type":11,"tt":5},'
        b'"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":1,"ch":{"dev":4660,"type":139,"tt":5},'
        b'"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":1,"ch":{"dev":65536,"type":11,"tt":5},'
        b'"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":1,"ch":{"dev":4660,"type":11},'
        b'"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":1,"ch":{"dev":4660,"type":11,"tt":5,"x":1},'
        b'"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":1,"ch":{"dev":4660,"type":11,"tt":5},'
        b'"p":"1001FF5A000000"}',
        b'{"rec":"page","seq":1,"ch":{"dev":4660,"type":11,"tt":5},'
        b'"p":"1001FF5A000000GG"}',
        b'{"rec":"page","seq":1,"ch":{"dev":4660,"type":11,"tt":5},'
        b'"p":"1001FF5A00000000","rt":NaN}',
        b'{"rec":"page","seq":1,"ch":{"dev":4660,"type":11,"tt":5},'
        b'"p":"1001FF5A00000000","rt":"soon"}',
        b'{"rec":"hello","v":1,"role":"legacy","relay":"x"}',
        b'{"rec":"hello","v":1,"role":"legacy","token":"xyz","relay":"x"}',
        b'{"rec":"hello","v":1,"token":"00112233445566778899aabbccddeeff",'
        b'"relay":"x"}',
        b'{"rec":"page","seq":1,"ch":{"dev":4660,"type":11,"tt":5},"p":"'
        + b"0" * 5000 + b'"}',
    ]

    def test_each_malformed_record_is_dropped_and_counted(self):
        for line in self.BAD:
            with self.subTest(line=line[:60]):
                h = Harness(BP)
                h.hello()
                h.s.handle_line(line, now=0)
                self.assertEqual(h.s.stats["malformed"], 1)
                self.assertEqual(h.s.stats["pages"], 0)
                self.assertEqual(h.samples(), [])

    def test_malformed_record_does_not_advance_seq(self):
        h = Harness(BP)
        h.hello()
        h.s.handle_line(self.BAD[7], now=0)
        good = json.dumps(page(0, BP, bp_page(1, 0, 100)))
        h.s.handle_line(good, now=0)
        self.assertEqual(h.s.stats["out_of_order"], 0)
        self.assertEqual(h.s.stats["relay_lost"], 0)
        self.assertEqual(h.s.stats["pages"], 1)

    def test_rt_is_optional_and_never_places_a_page(self):
        def run(rts):
            h = Harness(BP)
            h.hello()
            for i, (now, rt) in enumerate(zip((0, 250, 500), rts)):
                extra = {} if rt is None else {"rt": rt}
                h.s.handle_record(page(i, BP, bp_page(i + 1, 0, 100 * (i + 1)),
                                       **extra), now=now)
            h.s.finish(750)
            return h.triples()
        self.assertEqual(run((None, None, None)), run((5, 999999, 3)))


class TestOutputSchema(unittest.TestCase):
    def test_feed_record_first_then_samples(self):
        h = Harness(FEC, method="accumulated", clock_offset_ms=0)
        h.hello()
        h.page(0, fec_page(0, 0, 0))
        h.page(250, fec_page(1, 100, 0))
        self.assertEqual(h.out[0], {
            "rec": "feed", "v": 1, "declared": "reference live scoring feed",
            "method": "accumulated", "entrant": "E1",
            "clock_offset_ms": 0})
        self.assertEqual(sum(1 for r in h.out if r["rec"] == "feed"), 1)
        s = h.samples()[0]
        self.assertEqual(list(s), ["rec", "seq", "t0", "dt", "w", "fresh",
                                   "ch"])
        self.assertEqual(s["ch"], {"dev": 4660, "type": 17, "tt": 5})
        for k in ("seq", "t0", "dt", "w"):
            self.assertIs(type(s[k]), int)
        self.assertIs(type(s["fresh"]), bool)

    def test_stamped_on_the_server_clock_with_offset(self):
        ticks = iter([100, 350, 600])
        out = []
        cfg = rs.ScorerConfig(channel=BP, method="instantaneous",
                              entrant="E1", issued=ISSUED,
                              clock_offset_ms=10000)
        s = rs.Scorer(cfg, out.append, clock=lambda: next(ticks))
        s.handle_record(dict(HELLO))
        s.handle_record(page(0, BP, bp_page(1, 0, 100)))
        s.handle_record(page(1, BP, bp_page(2, 0, 100)))
        self.assertEqual(out[0]["clock_offset_ms"], 10000)
        self.assertEqual(out[1]["t0"], 10350)
        self.assertEqual(out[1]["dt"], 250)

    def test_cli_round_trip(self):
        lines = [json.dumps(HELLO)] + [
            json.dumps(page(i, BP, bp_page(i + 1, 0, 200))) for i in range(3)]
        with tempfile.TemporaryDirectory() as d:
            issued = pathlib.Path(d) / "issued.json"
            issued.write_text(json.dumps(ISSUED), encoding="utf-8")
            proc = subprocess.run(
                [sys.executable, str(TOOLS / "ant_race_scorer.py"),
                 "--channel", "4660,11,5", "--method", "instantaneous",
                 "--entrant", "E1", "--issued", str(issued)],
                input=("\n".join(lines) + "\n").encode(), capture_output=True,
                timeout=60, check=True)
        out = [json.loads(x) for x in proc.stdout.decode().splitlines()]
        self.assertEqual(out[0]["rec"], "feed")
        self.assertTrue(all(r["rec"] == "sample" for r in out[1:]))
        self.assertEqual(json.loads(proc.stderr.decode())["fresh_values"], 3)


# --- independence --------------------------------------------------------

FORBIDDEN = ("ant_provenance", "ant_race_server", "ant_race_relay",
             "prov_spike")


def _imported_names(path: pathlib.Path):
    tree = ast.parse(path.read_text(encoding="utf-8"), str(path))
    names = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            names.update(a.name for a in node.names)
        elif isinstance(node, ast.ImportFrom):
            if node.module:
                names.add(node.module)
                names.update(f"{node.module}.{a.name}" for a in node.names)
            else:
                names.update(a.name for a in node.names)
        elif isinstance(node, ast.Call):
            fn = node.func
            fname = getattr(fn, "id", None) or getattr(fn, "attr", None)
            if fname in ("__import__", "import_module", "run_path",
                         "spec_from_file_location", "exec_module"):
                # A literal module name is followed like an import; anything
                # computed cannot be checked, so it fails the test.
                arg = node.args[0] if node.args else None
                if fname in ("__import__", "import_module") and \
                        isinstance(arg, ast.Constant) and \
                        isinstance(arg.value, str):
                    names.add(arg.value)
                else:
                    names.add("<dynamic import>")
    return names


def forbidden_imports(start: pathlib.Path, tools: pathlib.Path):
    """Walk the import graph from `start` through modules found in `tools`;
    return the offending (importer, name) pairs."""
    seen, todo, bad = set(), [start], []
    while todo:
        path = todo.pop()
        if path in seen:
            continue
        seen.add(path)
        for name in _imported_names(path):
            parts = name.split(".")
            if name == "<dynamic import>" or any(
                    p.startswith(FORBIDDEN) for p in parts):
                bad.append((path.name, name))
                continue
            for i in range(1, len(parts) + 1):
                cand = tools.joinpath(*parts[:i]).with_suffix(".py")
                pkg = tools.joinpath(*parts[:i], "__init__.py")
                for c in (cand, pkg):
                    if c.is_file():
                        todo.append(c)
    return bad, seen


class TestIndependence(unittest.TestCase):
    def test_scorer_imports_nothing_from_the_verifier_side(self):
        bad, seen = forbidden_imports(TOOLS / "ant_race_scorer.py", TOOLS)
        self.assertEqual(bad, [])
        self.assertIn(TOOLS / "ant_pages.py", seen)

    def test_the_rule_is_stated_in_the_module_docstring(self):
        doc = rs.__doc__
        self.assertIn("shares no code path with the verifier", doc)
        for name in FORBIDDEN:
            self.assertIn(name, doc)

    def test_the_walker_catches_a_transitive_import(self):
        with tempfile.TemporaryDirectory() as d:
            d = pathlib.Path(d)
            (d / "top.py").write_text("import middle\n")
            (d / "middle.py").write_text(
                "from ant_provenance_model import x\n")
            bad, _ = forbidden_imports(d / "top.py", d)
            self.assertIn(("middle.py", "ant_provenance_model"), bad)
            for src in ("import prov_spike.relay\n",
                        "from prov_spike import relay\n",
                        "import ant_race_server as s\n",
                        "from ant_race_relay import Relay\n",
                        "import importlib\nimportlib.import_module(n)\n",
                        "import importlib\n"
                        "importlib.import_module('ant_race_server')\n",
                        "__import__('ant_provenance')\n"):
                (d / "middle.py").write_text(src)
                with self.subTest(src=src):
                    bad, _ = forbidden_imports(d / "top.py", d)
                    self.assertTrue(bad)


if __name__ == "__main__":
    unittest.main()
