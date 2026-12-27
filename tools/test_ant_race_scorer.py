#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0

"""Host tests for tools/ant_race_scorer.py, the reference scorer.

The pages are packed by hand here, not with ant_pages' encoders, so a byte
order mistake shared by the scorer's decoder and an encoder cannot hide. The
independence tests at the end keep the scorer apart from the verifier side
(docs/radiant-provenance-spec.md 12.4.4: it shares no code path with the verifier),
both from the source of every module it can reach and at run time. They
guard against accidental coupling to verifier code (an import added in
passing, a helper reached through a shared module), not against an
adversarial author: they are an allow-list over plain Python, not a sandbox.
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
        kw.setdefault("accumulated_horizon_ms", None)
        self.cfg = rs.ScorerConfig(channel=channel, method=method,
                                   entrant="E1", **kw)
        self.s = rs.Scorer(self.cfg, self.out.append, clock=lambda: 0)
        self.seq = 0

    def hello(self, now=0, conn=0, **kw):
        rec = dict(HELLO, **kw)
        self.s.handle_record(rec, now=now, conn=conn)
        self.seq = 0

    def page(self, now, p, ch=None, conn=0):
        self.s.handle_record(page(self.seq, ch or self.cfg.channel, p),
                             now=now, conn=conn)
        self.seq += 1

    def samples(self):
        return [r for r in self.out if r["rec"] == "sample"]

    def triples(self):
        """(t0, dt, w, fresh), with the one-period pieces of a held or 0 W
        stretch joined back together (fresh samples are never split)."""
        out = []
        for r in self.samples():
            t = (r["t0"], r["dt"], r["w"], r["fresh"])
            if out and not t[3] and not out[-1][3] and out[-1][2] == t[2] \
                    and out[-1][0] + out[-1][1] == t[0]:
                p = out.pop()
                t = (p[0], p[1] + t[1], t[2], False)
            out.append(t)
        return out

    def energy_j(self, fresh=None):
        return sum(r["w"] * r["dt"] for r in self.samples()
                   if fresh is None or r["fresh"] == fresh) / 1000.0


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

    def test_fec_invalid_power_is_a_lost_page(self):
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
                                       (250, 250, 50, True),
                                       (500, 250, 50, False),
                                       (750, 250, 100, True)])

    def test_rebaseline_after_invalid_page_even_on_a_repeated_count(self):
        h = Harness(FEC, method="accumulated")
        h.hello()
        h.page(0, fec_page(1, 0, 0))
        h.page(250, fec_page(2, 50, 0))
        h.page(500, fec_page(2, 0, 0xFFF))
        h.page(750, fec_page(2, 7000, 0))     # same count: still the base
        h.page(1000, fec_page(3, 7100, 0))
        self.assertEqual(h.s.stats["repeated_event"], 0)
        self.assertEqual(h.triples()[-1], (750, 250, 100, True))

    def test_zero_event_delta_never_divides(self):
        # Unreachable through _page (a fresh value has a changed count), but
        # the averaging guards it: no average, so the span is held.
        h = Harness(FEC, method="accumulated")
        h.hello()
        h.page(0, fec_page(1, 0, 0))
        h.page(250, fec_page(2, 100, 0))
        h.s._fresh_accumulated(500, 2, 300, 150)
        self.assertEqual(h.triples(), [(0, 250, 100, True),
                                       (250, 250, 100, True)])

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

    def test_repeated_count_after_a_70_s_coast_stays_not_fresh(self):
        # 12.4.4: fresh means the event count changed, however long the
        # coast. A stale 800 W page after 70 s scores nothing.
        h = Harness(BP)
        h.hello()
        h.page(0, bp_page(7, 0, 800))
        t = 250
        while t <= 70_000:
            h.page(t, bp_page(7, 0, 800))
            t += 250
        h.s.finish(t)
        self.assertEqual(h.s.stats["fresh_values"], 1)
        self.assertEqual(h.energy_j(), 800 * 0.25 + 800 * 2.0)
        self.assertEqual(h.triples()[-1][2], 0)

    def test_bad_configuration_is_refused(self):
        bad = [
            dict(channel=rs.Channel(1, 0x78, 1)),
            dict(method="peak"),
            dict(fresh_ms=0),
            dict(hold_ms=0),
            dict(fresh_ms=5),
            dict(fresh_ms=60_001),
            dict(hold_ms=3_600_001),
            dict(jitter_ms=-1),
            dict(issued={TOKEN_E2: "E2"}),             # none for E1
            dict(issued={"0011": "E1"}),               # under 128 bits
            dict(issued={TOKEN + "0": "E1"}),          # odd length
            dict(issued={TOKEN: "E1", TOKEN.upper(): "E2"}),
        ]
        for kw in bad:
            args = dict(channel=BP, method="instantaneous", entrant="E1",
                        issued=ISSUED)
            args.update(kw)
            with self.subTest(kw=kw), self.assertRaises(ValueError):
                rs.ScorerConfig(**args)

    def test_clock_offset_that_makes_t0_negative_is_refused(self):
        cfg = rs.ScorerConfig(channel=BP, method="instantaneous",
                              entrant="E1", issued=ISSUED,
                              clock_offset_ms=-10)
        with self.assertRaises(ValueError):
            rs.Scorer(cfg, [].append, clock=lambda: 5)
        rs.Scorer(cfg, [].append, clock=lambda: 10)     # 0 is fine
        h = Harness(BP)
        with self.assertRaises(ValueError):
            h.s.handle_record(dict(HELLO), now=-1)


class TestHold(unittest.TestCase):
    """12.4.4, R27, R36: fresh for one period (plus jitter tolerance when the
    next value arrives), held for at most 2 s, then 0 W, still held."""

    def test_authenticated_class_selects_method_and_trainer_horizon(self):
        for channel in (BP, FEC):
            cfg = rs.ScorerConfig.for_source(channel, 1, "E1", ISSUED)
            self.assertEqual(cfg.method, "accumulated")
            self.assertEqual(cfg.accumulator_span_ms, 20_000)
        cfg = rs.ScorerConfig.for_source(BP, 2, "E1", ISSUED)
        self.assertEqual(cfg.method, "instantaneous")

    def test_rebase_uses_current_watts_for_the_next_hold(self):
        h = Harness(method="accumulated", accumulated_horizon_ms=20_000)
        h.hello()
        h.page(0, bp_page(1, 500, 500))
        h.page(500, bp_page(2, 1000, 500))
        h.page(10_500, bp_page(22, 5000, 50))
        self.assertIn((500, 10_000, 200, True), h.triples())
        h.page(31_000, bp_page(63, 5050, 0))
        h.s.finish(34_000)
        self.assertTrue(all(w == 0 for t, _, w, _ in h.triples()
                            if t >= 31_000))

    def test_R167d_no_average_spans_the_finish_line(self):
        """Across the finish line the accumulated method keeps only the
        hold horizon: a relay silence over the line is held then 0 W, never
        back-filled with an average that includes effort after the line.
        Before the line the 20 s horizon still applies."""
        def run(line):
            h = Harness(method="accumulated", accumulated_horizon_ms=20_000)
            h.hello()
            h.page(0, bp_page(1, 500, 500))
            h.page(500, bp_page(2, 1000, 500))
            if line is not None:
                h.s.finish_line(line)
            h.page(10_500, bp_page(22, 5000, 50))
            h.s.finish(12_000)
            return h.triples()
        self.assertIn((500, 10_000, 200, True), run(None))
        self.assertIn((500, 10_000, 200, True), run(20_000))
        crossed = run(1_000)
        self.assertNotIn((500, 10_000, 200, True), crossed)
        self.assertTrue(all(w in (0, 500) for t, _, w, _ in crossed
                            if t < 10_500))
        self.assertTrue(all(w == 0 for t, _, w, _ in crossed
                            if 500 + 2_250 <= t < 10_500))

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
        # the held samples carry 1,600 J.
        h = Harness(BP)
        h.hello()
        t, evt = 0, 0
        for _ in range(8):
            evt += 1
            h.page(t, bp_page(evt, 0, 800))
            t += 250
        t += 2000                               # 8 pages lost: 2 s held
        evt += 9
        for _ in range(4):
            h.page(t, bp_page(evt, 0, 250))
            evt += 1
            t += 250
        h.s.finish(t)
        held = [x for x in h.triples() if not x[3]]
        self.assertEqual([(x[1], x[2]) for x in held], [(2000, 800)])
        self.assertEqual(h.energy_j(fresh=False), 1600)

    def test_jitter_within_tolerance_continues_fresh(self):
        h = Harness(BP)                         # tolerance 62 ms
        h.hello()
        h.page(0, bp_page(1, 0, 300))
        h.page(312, bp_page(2, 0, 300))         # 62 ms late: still fresh
        h.page(625, bp_page(3, 0, 300))         # 63 ms late: held 63 ms
        h.s.finish(875)
        self.assertEqual(h.triples(), [(0, 312, 300, True),
                                       (312, 250, 300, True),
                                       (562, 63, 300, False),
                                       (625, 250, 300, True)])

    def test_jitter_tolerance_is_configuration(self):
        h = Harness(BP, jitter_ms=0)
        h.hello()
        h.page(0, bp_page(1, 0, 300))
        h.page(260, bp_page(2, 0, 300))
        self.assertEqual(h.triples(), [(0, 250, 300, True),
                                       (250, 10, 300, False)])

    def test_instantaneous_short_dropout_held_not_zero(self):
        h = Harness(BP)
        h.hello()
        h.page(0, bp_page(1, 0, 800))
        h.page(1500, bp_page(2, 0, 250))
        self.assertEqual(h.triples(), [(0, 250, 800, True),
                                       (250, 1250, 800, False)])

    def test_fec_instantaneous_scheduled_gap_is_held(self):
        # FE-C sends page 25 in slots 2 and 3 of five; across slots 4, 5 and
        # 1 an instantaneous scorer holds, with nothing lost (R27).
        h = Harness(FEC)
        h.hello()
        h.page(0, fec_page(1, 0, 300))
        h.page(1250, fec_page(2, 0, 300))
        self.assertEqual(h.triples(), [(0, 250, 300, True),
                                       (250, 1000, 300, False)])

    def test_held_and_zero_samples_flow_during_silence(self):
        h = Harness(BP)
        h.hello()
        h.page(0, bp_page(1, 0, 800))
        h.s.advance(312)                        # within the tolerance
        self.assertEqual(h.triples(), [])
        h.s.advance(313)
        self.assertEqual(h.triples(), [(0, 250, 800, True)])
        h.s.advance(499)                        # held piece [250, 500) open
        self.assertEqual(len(h.samples()), 1)
        h.s.advance(1000)
        self.assertEqual(h.samples()[-1]["t0"] + h.samples()[-1]["dt"], 1000)
        self.assertTrue(all(s["dt"] <= 250 for s in h.samples()))
        h.s.advance(3000)                       # 0 W flows with no record
        self.assertEqual(h.triples(), [(0, 250, 800, True),
                                       (250, 2000, 800, False),
                                       (2250, 750, 0, False)])

    def test_advance_without_now_uses_the_scorer_clock(self):
        now = [0]
        out = []
        cfg = rs.ScorerConfig(channel=BP, method="instantaneous",
                              entrant="E1", issued=ISSUED)
        s = rs.Scorer(cfg, out.append, clock=lambda: now[0])
        s.handle_record(dict(HELLO))
        s.handle_record(page(0, BP, bp_page(1, 0, 500)))
        now[0] = 3000
        s.advance()
        ends = [r["t0"] + r["dt"] for r in out if r["rec"] == "sample"]
        self.assertEqual(ends[-1], 3000)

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

    def test_sticky_watts_case_17_with_a_3_s_hold(self):
        # With a 3 s hold the scorer credits each 4 s cycle 3,200 J for
        # 800 J ridden: 800 J fresh, 2,400 J held, no 0 W.
        h = Harness(BP, hold_ms=3000)
        h.hello()
        evt, t = 0, 0
        cycles = 3
        for _ in range(cycles):
            for _ in range(4):
                evt += 1
                h.page(t, bp_page(evt, 0, 800))
                t += 250
            for _ in range(12):
                h.page(t, bp_page(evt, 0, 800))
                t += 250
        h.s.finish(t)
        self.assertEqual(h.energy_j(), 3200 * cycles)
        self.assertEqual(h.energy_j(fresh=True), 800 * cycles)
        self.assertNotIn(0, [s["w"] for s in h.samples()])

    def test_accumulated_dropout_within_horizon_is_back_filled_fresh(self):
        h = Harness(FEC, method="accumulated")
        h.hello()
        h.page(0, fec_page(0, 0, 0))
        h.page(250, fec_page(1, 800, 0))
        # pages 2..8 lost; arrives 2.25 s later with 9 more events at 250 W
        h.page(2500, fec_page(10, 800 + 9 * 250, 0))
        self.assertEqual(h.triples(), [(0, 250, 800, True),
                                       (250, 2250, 250, True)])

    def test_accumulated_dropout_beyond_horizon_holds_like_instantaneous(self):
        h = Harness(FEC, method="accumulated")
        h.hello()
        h.page(0, fec_page(0, 0, 0))
        h.page(250, fec_page(1, 800, 0))
        h.page(3250, fec_page(13, 4000, 0))
        h.page(3500, fec_page(14, 4250, 0))
        self.assertEqual(h.triples(), [
            (0, 250, 800, True),
            (250, 250, 800, True),       # one fresh period (R36)
            (500, 2000, 800, False),     # held for the 2 s limit
            (2500, 750, 0, False),       # then 0 W
            (3250, 250, 250, True),      # new baseline at 3250
        ])

    def test_accumulated_hold_flows_once_the_horizon_passes(self):
        h = Harness(FEC, method="accumulated")
        h.hello()
        h.page(0, fec_page(0, 0, 0))
        h.page(250, fec_page(1, 800, 0))
        h.s.advance(2500)
        self.assertEqual(len(h.triples()), 1)
        h.s.advance(2501)
        self.assertEqual(h.triples()[1:], [(250, 250, 800, True),
                                           (500, 2000, 800, False)])
        h.s.advance(4000)
        self.assertEqual(h.triples()[-1], (2500, 1500, 0, False))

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
        self.assertTrue(all(s["ch"] == BP.to_json() for s in h.samples()))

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

    def test_unknown_keys_in_the_channel_are_ignored(self):
        # R34: unknown keys are ignored at every level.
        h = Harness(BP)
        h.hello()
        rec = page(0, BP, bp_page(1, 0, 250))
        rec["ch"]["pairing"] = True
        h.s.handle_record(rec, now=0)
        self.assertEqual(h.s.stats["malformed"], 0)
        self.assertEqual(h.s.stats["fresh_values"], 1)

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
        for conn, (token, counter) in enumerate(
                ((TOKEN_UNKNOWN, "token_unknown"),
                 (TOKEN_E2, "token_other_entrant")), start=1):
            with self.subTest(token=token):
                before = h.s.stats["hello_refused"]
                h.s.handle_record(dict(HELLO, token=token), now=100,
                                  conn=conn)
                h.s.handle_record(page(0, BP, bp_page(9, 0, 999)), now=100,
                                  conn=conn)
                self.assertEqual(h.s.stats["hello_refused"], before + 1)
                self.assertEqual(h.s.stats[counter], 1)
        self.assertEqual(h.s.stats["no_connection"], 2)
        self.assertEqual(h.s.stats["fresh_values"], 1)

    def test_refused_hello_leaves_the_binding_and_its_seq_space(self):
        # R35, on another connection and on the bound one itself.
        h = Harness(BP)
        s = h.s
        s.handle_record(dict(HELLO), now=0, conn="A")
        s.handle_record(page(0, BP, bp_page(1, 0, 100)), now=0, conn="A")
        s.handle_record(dict(HELLO, token=TOKEN_UNKNOWN), now=10, conn="B")
        s.handle_record(dict(HELLO, token=TOKEN_E2), now=20, conn="A")
        s.handle_record(dict(HELLO, role="provenance"), now=30, conn="A")
        s.handle_record(page(1, BP, bp_page(2, 0, 100)), now=250, conn="A")
        self.assertEqual(s.stats["relay_lost"], 0)
        self.assertEqual(s.stats["fresh_values"], 2)
        s.handle_record(page(0, BP, bp_page(3, 0, 100)), now=300, conn="A")
        self.assertEqual(s.stats["out_of_order"], 1)
        s.handle_record(page(2, BP, bp_page(3, 0, 100)), now=300, conn="B")
        self.assertEqual(s.stats["no_connection"], 1)
        self.assertEqual(s.stats["hello_refused"], 3)

    def test_own_token_on_a_new_connection_replaces_the_old(self):
        h = Harness(BP)
        s = h.s
        s.handle_record(dict(HELLO), now=0, conn="A")
        s.handle_record(page(0, BP, bp_page(1, 0, 100)), now=0, conn="A")
        s.handle_record(dict(HELLO), now=100, conn="B")
        s.handle_record(page(1, BP, bp_page(2, 0, 100)), now=200, conn="A")
        self.assertEqual(s.stats["no_connection"], 1)
        s.handle_record(page(0, BP, bp_page(2, 0, 100)), now=250, conn="B")
        self.assertEqual(s.stats["fresh_values"], 2)
        self.assertEqual(s.stats["out_of_order"], 0)

    def test_hold_state_survives_a_reconnect_with_one_feed_record(self):
        h = Harness(BP)
        s = h.s
        s.handle_record(dict(HELLO), now=0, conn="A")
        s.handle_record(page(0, BP, bp_page(1, 0, 800)), now=0, conn="A")
        s.handle_record(dict(HELLO), now=1000, conn="B")
        s.handle_record(page(0, BP, bp_page(2, 0, 250)), now=3000, conn="B")
        s.finish(3250)
        self.assertEqual(h.triples(), [(0, 250, 800, True),
                                       (250, 2000, 800, False),
                                       (2250, 750, 0, False),
                                       (3000, 250, 250, True)])
        self.assertEqual([r["rec"] for r in h.out].count("feed"), 1)

    def test_hello_version_other_than_1_refused(self):
        h = Harness(BP)
        h.hello(v=2)
        h.page(0, bp_page(1, 0, 100))
        self.assertEqual(h.s.stats["hello_refused"], 1)
        self.assertEqual(h.s.stats["no_connection"], 1)


GOOD_CH = b'"ch":{"dev":4660,"type":11,"tt":5}'


class TestMalformed(unittest.TestCase):
    BAD = [
        b"not json",
        b"\xff\xfe{}",
        b"[1,2]",
        b'{"rec":"rx","seq":0}',
        b'{"seq":0}',
        b"[" * 3000,                                     # RecursionError
        b"[" * 2000 + b"]" * 2000,
        b'{"a":' * 700 + b"1" + b"}" * 700,
        b'{"rec":"page","seq":1,"seq":2,' + GOOD_CH +
        b',"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":1,"ch":{"dev":4660,"dev":1,"type":11,"tt":5},'
        b'"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":-1,' + GOOD_CH + b',"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":4294967296,' + GOOD_CH +
        b',"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":true,' + GOOD_CH + b',"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":1.0,' + GOOD_CH + b',"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":1,"ch":{"dev":4660,"type":139,"tt":5},'
        b'"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":1,"ch":{"dev":65536,"type":11,"tt":5},'
        b'"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":1,"ch":{"dev":4660,"type":11},'
        b'"p":"1001FF5A00000000"}',
        b'{"rec":"page","seq":1,' + GOOD_CH + b',"p":"1001FF5A000000"}',
        b'{"rec":"page","seq":1,' + GOOD_CH + b',"p":"1001FF5A000000GG"}',
        b'{"rec":"page","seq":1,' + GOOD_CH +
        b',"p":"1001FF5A00000000","rt":NaN}',
        b'{"rec":"page","seq":1,' + GOOD_CH +
        b',"p":"1001FF5A00000000","rt":"soon"}',
        b'{"rec":"page","seq":1,' + GOOD_CH +
        b',"p":"1001FF5A00000000","rt":1.5}',
        b'{"rec":"hello","v":1,"role":"legacy","relay":"x"}',
        b'{"rec":"hello","v":1,"role":"legacy","token":"xyz","relay":"x"}',
        b'{"rec":"hello","v":1,"role":"legacy","token":"001","relay":"x"}',
        b'{"rec":"hello","v":1,"token":"00112233445566778899aabbccddeeff",'
        b'"relay":"x"}',
        b'{"rec":"page","seq":1,' + GOOD_CH + b',"p":"' + b"0" * 5000 +
        b'"}',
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
        h.s.handle_line(self.BAD[11], now=0)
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

    def test_line_reader_never_holds_an_over_long_line(self):
        import io
        got = []
        stream = io.BytesIO(b"a\n" + b"x" * 20000 + b"\nb\r\n\n" +
                            b"y" * 4096 + b"\n" + b"z" * 4097)
        ticks = iter(range(100, 200))
        rs.read_lines(stream, got.append, clock=lambda: next(ticks))
        self.assertEqual([g[0] for g in got],
                         [b"a", rs._TOO_LONG, b"b", b"y" * 4096,
                          rs._TOO_LONG, rs._EOF])
        # stamped in the reader, in arrival order
        stamps = [g[1] for g in got]
        self.assertEqual(stamps, sorted(stamps))
        self.assertEqual(stamps[0], 100)


def run_cli(lines, *extra, issued=ISSUED, timeout=60):
    with tempfile.TemporaryDirectory() as d:
        path = pathlib.Path(d) / "issued.txt"
        path.write_text(issued if isinstance(issued, str)
                        else json.dumps(issued), encoding="utf-8")
        return subprocess.run(
            [sys.executable, str(TOOLS / "ant_race_scorer.py"),
             "--channel", "4660,11,5", "--method", "instantaneous",
             "--entrant", "E1", "--issued", str(path), *extra],
            input=b"".join(x + b"\n" for x in lines), capture_output=True,
            timeout=timeout)


class TestFinishLineCli(unittest.TestCase):
    def test_finish_ms_is_taken_and_checked(self):
        """R167 (d), R173 (c): the command line passes the finish to
        Scorer.finish_line(); a negative time is refused."""
        proc = run_cli([], "--finish-ms", "5000")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        proc = run_cli([], "--finish-ms", "-1")
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn(b"--finish-ms", proc.stderr)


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
        ticks = iter([100, 100, 350, 600])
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
        lines = [json.dumps(HELLO).encode()] + [
            json.dumps(page(i, BP, bp_page(i + 1, 0, 200))).encode()
            for i in range(3)]
        proc = run_cli(lines)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        out = [json.loads(x) for x in proc.stdout.decode().splitlines()]
        self.assertEqual(out[0]["rec"], "feed")
        self.assertTrue(all(r["rec"] == "sample" for r in out[1:]))
        stats = json.loads(proc.stderr.decode().splitlines()[-1])
        self.assertEqual(stats["fresh_values"], 3)

    def test_cli_survives_hostile_lines(self):
        lines = [json.dumps(HELLO).encode(), b"[" * 3000, b"{" * 100000,
                 json.dumps(page(0, BP, bp_page(1, 0, 200))).encode()]
        proc = run_cli(lines)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        stats = json.loads(proc.stderr.decode().splitlines()[-1])
        self.assertEqual(stats["malformed"], 2)
        self.assertEqual(stats["fresh_values"], 1)
        self.assertEqual(stats["errors"], 0)

    def test_cli_writes_held_samples_during_a_silence(self):
        # R36: with stdin open and nothing arriving, the idle timeout still
        # moves the feed on.
        import threading
        import time
        with tempfile.TemporaryDirectory() as d:
            path = pathlib.Path(d) / "issued.json"
            path.write_text(json.dumps(ISSUED), encoding="utf-8")
            proc = subprocess.Popen(
                [sys.executable, str(TOOLS / "ant_race_scorer.py"),
                 "--channel", "4660,11,5", "--method", "instantaneous",
                 "--entrant", "E1", "--issued", str(path)],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE)
            got = []
            reader = threading.Thread(
                target=lambda: got.extend(iter(proc.stdout.readline, b"")),
                daemon=True)
            reader.start()
            try:
                for rec in (HELLO, page(0, BP, bp_page(1, 0, 300))):
                    proc.stdin.write(json.dumps(rec).encode() + b"\n")
                proc.stdin.flush()
                deadline = time.monotonic() + 20
                held = []
                while time.monotonic() < deadline and not held:
                    time.sleep(0.1)
                    held = [json.loads(x) for x in list(got)
                            if b'"fresh":false' in x]
                self.assertTrue(held, got)
                self.assertEqual(held[0]["w"], 300)
            finally:
                proc.stdin.close()
                proc.wait(timeout=30)
                proc.stdout.close()
                proc.stderr.close()

    def test_cli_stops_reading_while_its_output_is_stalled(self):
        """A consumer that stops taking the feed: the scorer reads at
        most LINES_MAX lines ahead, and scores every page, in order, once
        the consumer goes on."""
        import io
        import threading
        import time
        from types import SimpleNamespace
        from unittest import mock
        total, limit = 1000, 50
        stream = io.BytesIO(b"".join(json.dumps(r).encode() + b"\n" for r in
                            [HELLO] + [page(i, BP, bp_page(i % 256, 0, 200))
                                       for i in range(total)]))
        read, handled, written = [0], [0], []
        stalled, go = threading.Event(), threading.Event()

        def readline(n):
            read[0] += 1
            if read[0] % 50 == 0:
                time.sleep(0.001)       # so that arrival times differ
            return stream.readline(n)

        def write(text):
            if len(written) == 1:       # the first sample
                stalled.set()
                go.wait(30)
            written.append(text)

        class Counting(rs.Scorer):
            def handle_line(self, *a, **kw):
                handled[0] += 1
                return super().handle_line(*a, **kw)

        err = io.StringIO()
        with tempfile.TemporaryDirectory() as d:
            path = pathlib.Path(d) / "issued.json"
            path.write_text(json.dumps(ISSUED), encoding="utf-8")
            fake = SimpleNamespace(
                stdin=SimpleNamespace(buffer=SimpleNamespace(
                    readline=readline)),
                stdout=SimpleNamespace(write=write, flush=lambda: None),
                stderr=err)
            with mock.patch.object(rs, "sys", fake), \
                    mock.patch.object(rs, "Scorer", Counting), \
                    mock.patch.object(rs, "LINES_MAX", limit):
                t = threading.Thread(target=rs.main, args=([
                    "--channel", "4660,11,5", "--method", "instantaneous",
                    "--entrant", "E1", "--issued", str(path)],), daemon=True)
                t.start()
                try:
                    self.assertTrue(stalled.wait(30))
                    time.sleep(1)           # time to read every line
                    ahead = read[0] - handled[0]
                finally:
                    go.set()
                    t.join(60)
        self.assertLessEqual(ahead, limit + 1)
        stats = json.loads(err.getvalue().splitlines()[-1])
        self.assertEqual(stats["pages"], total)
        self.assertEqual((stats["out_of_order"], stats["relay_lost"]), (0, 0))
        seqs = [json.loads(x)["seq"] for x in written[1:]]
        self.assertEqual(seqs, list(range(len(seqs))))

    def test_cli_refuses_a_duplicate_key_in_the_issued_file(self):
        dup = '{"%s":"E1","%s":"E2"}' % (TOKEN, TOKEN)
        proc = run_cli([], issued=dup)
        self.assertEqual(proc.returncode, 2)
        self.assertIn(b"duplicate key", proc.stderr)
        self.assertNotIn(b"Traceback", proc.stderr)


# --- independence --------------------------------------------------------
#
# An allow-list, not a deny-list: every module the scorer can reach in tools/
# is named here with the exact imports it may make, and the handful of lines
# that touch the import machinery are allowed by their exact text. It guards
# against accidental coupling to verifier code, not an adversarial author.

FORBIDDEN = ("ant_provenance", "ant_race_server", "ant_race_relay",
             "prov_spike")

# The one module the scorer shares with other tools, through ant_pages'
# telemetry check: allowed by name.
SHARED_OVERLAP = {"radiant_crypto.py"}
TOOLS_REACHABLE = {"ant_race_scorer.py", "ant_pages.py"} | SHARED_OVERLAP

ALLOWED_IMPORTS = {
    "ant_race_scorer.py": {
        "from __future__ import annotations", "import ant_pages",
        "import argparse", "import dataclasses", "import hmac",
        "import json", "import os", "import queue", "import re",
        "import sys", "import threading", "import time",
        "from typing import Callable", "from typing import Hashable",
        "from typing import Mapping", "from typing import Optional",
    },
    "ant_pages.py": {
        "from __future__ import annotations", "import dataclasses",
        "import hmac", "import importlib", "import math", "import os",
        "import sys",
    },
    "radiant_crypto.py": {
        "from __future__ import annotations", "import hmac",
    },
}

# Lines that reach the import machinery, allowed by exact (stripped) text.
ALLOWED_LINES = {
    "ant_race_scorer.py": {
        "_HERE = os.path.dirname(os.path.abspath(__file__))",
        "if _HERE not in sys.path:",
        "sys.path.insert(0, _HERE)",
    },
    "ant_pages.py": {
        "here = os.path.dirname(os.path.abspath(__file__))",
        "if here not in sys.path:",
        "sys.path.insert(0, here)",
        'rc = importlib.import_module("radiant_crypto")',
    },
}

REFERENCE_NAMES = {"exec", "eval", "compile", "__import__", "getattr",
                   "setattr", "delattr", "globals", "vars", "locals",
                   "__builtins__", "breakpoint"}
DUNDER_ATTRS = {"__import__", "__builtins__", "__dict__", "__globals__",
                "__subclasses__", "__loader__", "__spec__", "__code__"}
HOOK_ATTRS = {"path", "meta_path", "path_hooks", "modules"}
MODULE_ATTRS = {"os", "sys", "builtins", "importlib", "subprocess"}
OS_ATTRS = {"path"}
SYS_ATTRS = {"path", "stdin", "stdout", "stderr", "exit"}


def _import_texts(node):
    if isinstance(node, ast.Import):
        return [f"import {a.name}" + (f" as {a.asname}" if a.asname else "")
                for a in node.names]
    mod = "." * node.level + (node.module or "")
    return [f"from {mod} import {a.name}" +
            (f" as {a.asname}" if a.asname else "") for a in node.names]


def scan_module(path: pathlib.Path, allowed_imports=None):
    """Return (module names to follow, violations) for one module. A
    violation is (file name, source text, rule)."""
    allowed_imports = ALLOWED_IMPORTS if allowed_imports is None \
        else allowed_imports
    src = path.read_text(encoding="utf-8")
    lines = src.splitlines()
    tree = ast.parse(src, str(path))
    names, bad = set(), []
    allowed_lines = ALLOWED_LINES.get(path.name, set())

    def flag(node, rule, text=None):
        line = lines[node.lineno - 1].strip()
        if line in allowed_lines:
            return
        bad.append((path.name, text or ast.get_source_segment(src, node)
                    or line, rule))

    if path.name not in allowed_imports:
        bad.append((path.name, "", "file not allow-listed"))
    file_imports = allowed_imports.get(path.name, set())

    parent = {}
    for node in ast.walk(tree):
        for child in ast.iter_child_nodes(node):
            parent[id(child)] = node

    for node in ast.walk(tree):
        if isinstance(node, (ast.Import, ast.ImportFrom)):
            if isinstance(node, ast.Import):
                mods = [a.name for a in node.names]
            else:
                mods = [node.module or ""]
                names.update(f"{node.module}.{a.name}" for a in node.names
                             if node.module)
            names.update(mods)
            for text in _import_texts(node):
                if any(p.startswith(FORBIDDEN)
                       for m in mods for p in m.split(".")):
                    flag(node, "forbidden module", text)
                if text.endswith(" import *"):
                    flag(node, "import *", text)
                root = mods[0].split(".")[0]
                if root in ("os", "sys") and (
                        isinstance(node, ast.ImportFrom) or " as " in text):
                    flag(node, "os/sys alias", text)
                if text not in file_imports:
                    flag(node, "import not allowed", text)
        elif isinstance(node, ast.Name):
            if node.id in REFERENCE_NAMES:
                flag(node, "dynamic reference")
            elif node.id in ("os", "sys"):
                up = parent.get(id(node))
                if not (isinstance(up, ast.Attribute) and up.value is node):
                    flag(node, "os/sys alias")
        elif isinstance(node, ast.Attribute):
            if node.attr in DUNDER_ATTRS:
                flag(node, "dunder access")
            if node.attr in HOOK_ATTRS:
                flag(node, "import-hook attribute")
            if node.attr in MODULE_ATTRS:
                flag(node, "module through module")
            base = node.value
            if isinstance(base, ast.Name):
                if base.id == "os" and node.attr not in OS_ATTRS or \
                        base.id == "sys" and node.attr not in SYS_ATTRS:
                    flag(node, "os/sys use")
                if base.id == "importlib":
                    flag(node, "importlib use")
        elif isinstance(node, ast.Call):
            fn = node.func
            if isinstance(fn, ast.Attribute) and fn.attr == "import_module" \
                    and node.args and isinstance(node.args[0], ast.Constant) \
                    and isinstance(node.args[0].value, str):
                names.add(node.args[0].value)   # followed, and judged
    return names, bad


def reachable(start: pathlib.Path, tools: pathlib.Path, allowed_imports=None):
    """Walk the import graph from `start` through modules found in `tools`.
    Returns (violations, files reached)."""
    seen, todo, bad = set(), [start], []
    while todo:
        path = todo.pop()
        if path in seen:
            continue
        seen.add(path)
        names, violations = scan_module(path, allowed_imports)
        bad.extend(violations)
        for name in names:
            parts = [p for p in name.split(".") if p]
            if any(p.startswith(FORBIDDEN) for p in parts):
                bad.append((path.name, name, "forbidden module"))
                continue
            for i in range(1, len(parts) + 1):
                for c in (tools.joinpath(*parts[:i]).with_suffix(".py"),
                          tools.joinpath(*parts[:i], "__init__.py")):
                    if c.is_file():
                        todo.append(c)
    return bad, seen


def runtime_violations(loaded: dict, tools: pathlib.Path = TOOLS):
    """Module name -> file, as sys.modules held it. Any module named on the
    verifier side, or loaded from a file anywhere under tools/ (a
    subdirectory included, whatever bare name it was loaded under) other than
    the allowed three, is a violation."""
    allowed = {(tools / n).resolve() for n in TOOLS_REACHABLE}
    bad = []
    for name, f in loaded.items():
        if any(p.startswith(FORBIDDEN) for p in name.split(".")):
            bad.append(name)
        elif f:
            p = pathlib.Path(f).resolve()
            if tools.resolve() in p.parents and p not in allowed:
                bad.append(name)
    return bad


RUNTIME_DRIVER = r"""
import json, pathlib, sys
tools = pathlib.Path(sys.argv[1])
sys.path.insert(0, str(tools))
import ant_race_scorer
ant_race_scorer.main(sys.argv[3:])
loaded = {n: getattr(m, "__file__", None) for n, m in list(sys.modules.items())}
pathlib.Path(sys.argv[2]).write_text(json.dumps(loaded))
"""


class TestIndependence(unittest.TestCase):
    def test_scorer_reaches_only_allow_listed_code(self):
        bad, seen = reachable(TOOLS / "ant_race_scorer.py", TOOLS)
        self.assertEqual(bad, [])
        self.assertEqual({p.name for p in seen}, TOOLS_REACHABLE)

    def test_the_rule_is_stated_in_the_module_docstring(self):
        doc = rs.__doc__
        self.assertIn("shares no code path with the verifier", doc)
        self.assertIn("accidental coupling", doc)
        self.assertIn("radiant_crypto", doc)
        for name in FORBIDDEN:
            self.assertIn(name, doc)

    def test_at_run_time_no_verifier_side_module_is_loaded(self):
        lines = [json.dumps(HELLO)] + [
            json.dumps(page(i, BP, bp_page(i + 1, 0, 200))) for i in range(8)]
        with tempfile.TemporaryDirectory() as d:
            d = pathlib.Path(d)
            (d / "issued.json").write_text(json.dumps(ISSUED))
            report = d / "modules.json"
            proc = subprocess.run(
                [sys.executable, "-c", RUNTIME_DRIVER, str(TOOLS),
                 str(report), "--channel", "4660,11,5",
                 "--method", "accumulated", "--entrant", "E1",
                 "--issued", str(d / "issued.json")],
                input=("\n".join(lines) + "\n").encode(),
                capture_output=True, timeout=60)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            loaded = json.loads(report.read_text())
        self.assertTrue(proc.stdout.startswith(b'{"rec":"feed"'))
        stats = json.loads(proc.stderr.decode().splitlines()[-1])
        self.assertEqual(stats["fresh_values"], 8)
        self.assertEqual(runtime_violations(loaded), [])
        self.assertIn("ant_pages", loaded)

    def test_runtime_check_catches_a_bare_name_from_a_subdirectory(self):
        fake = {"json": None,
                "helper": str(TOOLS / "prov_spike" / "helper.py"),
                "codec": str(TOOLS / "vectors" / "deep" / "codec.py"),
                "ant_pages": str(TOOLS / "ant_pages.py"),
                "ant_provenance_model": None}
        self.assertEqual(sorted(runtime_violations(fake)),
                         ["ant_provenance_model", "codec", "helper"])

    def _bad(self, src, imports=("import os", "import sys",
                                 "import dataclasses")):
        with tempfile.TemporaryDirectory() as d:
            d = pathlib.Path(d)
            (d / "top.py").write_text("import middle\n")
            (d / "middle.py").write_text(src)
            allowed = {"top.py": {"import middle"},
                       "middle.py": set(imports)}
            bad, _ = reachable(d / "top.py", d, allowed)
            return bad

    def test_each_rule_catches_a_synthetic_case(self):
        cases = {
            "forbidden module": [
                "from ant_provenance_model import x\n",
                "import prov_spike.relay\n",
                "from prov_spike import relay\n",
                "import ant_race_server as s\n",
                "from ant_race_relay import Relay\n",
            ],
            "import not allowed": [
                "import importlib\n",
                "import runpy\n",
                "import subprocess\n",
                "import builtins\n",
                # reviewer routes 8 to 11
                "import pickle\npickle.loads(b)\n",
                "import pty\npty.spawn('sh')\n",
                "import asyncio\nasyncio.create_subprocess_exec('x')\n",
                "from concurrent.futures import ProcessPoolExecutor\n",
            ],
            "dynamic reference": [
                "exec('import ant_provenance')\n",
                "eval(src)\n",
                "code = compile(src, 'x', 'exec')\n",
                "m = __import__(name)\n",
                "getattr(m, 'import_module')('x')\n",
                "f = __builtins__\n",
                "vars(m)\n",
                "locals()['x']\n",
                # reviewer routes 1 and 2
                "e = exec\ne('x')\n",
                "imp = __import__\nimp('ant_race_server')\n",
                "globals()['__builtins__']\n",
            ],
            "import *": [
                # reviewer route 4
                "from os import *\nsystem('x')\n",
                "from json import *\n",
            ],
            "os/sys alias": [
                # reviewer routes 3, 5 and 6
                "import os as o\no.system('x')\n",
                "import sys as s\ns.path.insert(0, 'x')\n",
                "from sys import path\npath.insert(0, 'x')\n",
                "from os import system\n",
                "import os\nx = os\n",
                "import sys\nf(sys)\n",
            ],
            "module through module": [
                # reviewer route 7
                "import os\nos.sys.path.insert(0, 'x')\n",
                "import os\nos.sys.modules['ant_pages'] = m\n",
                "import dataclasses\ndataclasses.sys.path.append('x')\n",
            ],
            "import-hook attribute": [
                "import sys\nsys.path.insert(0, '/x')\n",
                "import sys\nsys.path = ['/x']\n",
                "import sys\nsys.meta_path.insert(0, f)\n",
                "import sys\nsys.modules['ant_pages'] = m\n",
                "import os\np = os.path\n",
                "import dataclasses\ndataclasses.sys.path_hooks\n",
            ],
            "os/sys use": [
                "import os\nos.system('python tools/ant_race_server.py')\n",
                "import os\nos.execv(p, a)\n",
                "import os\nos.popen('x')\n",
                "import sys\nsys.modules\n",
            ],
            "dunder access": [
                "x = m.__dict__\n",
                "c = ().__class__.__subclasses__()\n",
            ],
        }
        for rule, srcs in cases.items():
            for src in srcs:
                with self.subTest(rule=rule, src=src):
                    bad = self._bad(src)
                    self.assertIn(rule, [b[2] for b in bad], bad)

    def test_unlisted_file_and_unlisted_import_are_violations(self):
        with tempfile.TemporaryDirectory() as d:
            d = pathlib.Path(d)
            (d / "top.py").write_text("import json\nimport helper\n")
            (d / "helper.py").write_text("x = 1\n")
            bad, _ = reachable(d / "top.py", d, {"top.py": {"import json"}})
        self.assertIn(("top.py", "import helper", "import not allowed"), bad)
        self.assertIn(("helper.py", "", "file not allow-listed"), bad)

    def test_allowed_lines_are_per_file_and_exact(self):
        src = ('import importlib\n'
               'rc = importlib.import_module("radiant_crypto")\n')
        # in another file both lines are violations ...
        rules = {b[2] for b in self._bad(src, imports=("import importlib",))}
        self.assertIn("importlib use", rules)
        # ... and in ant_pages.py any other text is still one, and the
        # literal name is followed.
        with tempfile.TemporaryDirectory() as d:
            d = pathlib.Path(d)
            (d / "top.py").write_text("import ant_pages\n")
            (d / "ant_pages.py").write_text(
                'import importlib\n'
                'rc = importlib.import_module("ant_race_server")\n')
            bad, _ = reachable(d / "top.py", d,
                               {"top.py": {"import ant_pages"},
                                "ant_pages.py": {"import importlib"}})
        rules = [b[2] for b in bad]
        self.assertIn("importlib use", rules)
        self.assertIn("forbidden module", rules)

    def test_walker_follows_a_transitive_import(self):
        with tempfile.TemporaryDirectory() as d:
            d = pathlib.Path(d)
            (d / "top.py").write_text("import middle\n")
            (d / "middle.py").write_text("import bottom\n")
            (d / "bottom.py").write_text("import ant_provenance\n")
            allowed = {"top.py": {"import middle"},
                       "middle.py": {"import bottom"},
                       "bottom.py": {"import ant_provenance"}}
            bad, seen = reachable(d / "top.py", d, allowed)
            self.assertIn("forbidden module", [b[2] for b in bad])
            self.assertEqual(len(seen), 3)


if __name__ == "__main__":
    unittest.main()
